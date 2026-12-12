#include "drivers/ViscaDriver.h"
#include "core/Lang.h"

#include <QHostInfo>
#include <QTcpSocket>
#include <QTimer>
#include <QUdpSocket>

#include <cmath>
#include <iterator>

namespace fh {
namespace {

constexpr quint16 kPayloadCommand = 0x0100;
constexpr quint16 kPayloadInquiry = 0x0110;
constexpr quint16 kPayloadControl = 0x0200;
constexpr int kInquiryTimeoutMs = 300;
constexpr int kLookGiveUp = 3;

// 2400 K, 2500 K, ... 7100 K (FoMaKo X300 platform manual V3.2, CAM_WBModeInq).
constexpr quint8 kWbCodes[] = {
    0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x01, 0x12, 0x13, 0x14, 0x15, 0x07, 0x16, 0x17, 0x18, 0x19,  // 2400-3900
    0x02, 0x1A, 0x1B, 0x1C, 0x1D, 0x08, 0x1E, 0x1F, 0x21, 0x22, 0x04, 0x23, 0x24, 0x25, 0x26, 0x09,  // 4000-5500
    0x27, 0x28, 0x29, 0x2A, 0x0A, 0x2B, 0x2C, 0x2D, 0x2E, 0x06, 0x2F, 0x30, 0x31, 0x32, 0x0B, 0x33,  // 5600-7100
};

// Measured on an FMK20SDI (2026-12-12): R / B gain in manual mode with the same picture color as
// the camera's own color temperature (difference below 0.5 %).
struct GainPoint { int kelvin, r, b; };
constexpr GainPoint kTempGains[] = {
    {3000, 3, 198}, {3300, 15, 169}, {3600, 28, 151}, {3900, 43, 130}, {4200, 52, 114}, {4600, 62, 96}, {5000, 72, 80},
    {5500, 89, 61}, {6000, 102, 41}, {6500, 115, 26}, {7000, 135, 12}, {7100, 137, 5},
};

QString hex(const QByteArray &b)
{
    return QString::fromLatin1(b.toHex(' ').toUpper());
}

} // namespace

ViscaDriver::ViscaDriver(const CameraConfig &cfg, QObject *parent)
    : CameraDriver(cfg, parent)
{
    m_inqTimer = new QTimer(this);
    m_inqTimer->setSingleShot(true);
    connect(m_inqTimer, &QTimer::timeout, this, &ViscaDriver::onInquiryTimeout);

    // No answer for a while means the camera is gone (UDP has no connection state).
    m_aliveTimer = new QTimer(this);
    m_aliveTimer->setInterval(1000);
    connect(m_aliveTimer, &QTimer::timeout, this, [this] {
        if (m_lastReply < 0 || nowSec() - m_lastReply > 3.0) setOnline(false);
        if (isOnline() && m_versionTries >= 0 && m_versionTries < 5) {  // the first one can get lost
            ++m_versionTries;
            m_inqQueue.enqueue(InqVersion);
        }
        if (m_inqQueue.isEmpty() && !m_inFlight) requestPosition(Pan);  // keep-alive
        else pumpInquiries();
    });
}

ViscaDriver::~ViscaDriver()
{
    close();
}

int ViscaDriver::wbCodeFromKelvin(int kelvin)
{
    const int i = std::clamp(int(std::lround((kelvin - 2400) / 100.0)), 0, int(std::size(kWbCodes)) - 1);
    return kWbCodes[i];
}

int ViscaDriver::kelvinFromWbCode(int code)
{
    for (int i = 0; i < int(std::size(kWbCodes)); ++i)
        if (kWbCodes[i] == code) return 2400 + i * 100;
    return 0;
}

std::pair<int, int> ViscaDriver::gainsFromKelvin(double kelvin)
{
    constexpr int n = int(std::size(kTempGains));
    kelvin = std::clamp(kelvin, double(kTempGains[0].kelvin), double(kTempGains[n - 1].kelvin));
    int i = 0;
    while (i + 2 < n && kelvin > kTempGains[i + 1].kelvin) ++i;
    const GainPoint &a = kTempGains[i], &b = kTempGains[i + 1];
    const double f = (kelvin - a.kelvin) / (b.kelvin - a.kelvin);
    return {int(std::lround(a.r + f * (b.r - a.r))), int(std::lround(a.b + f * (b.b - a.b)))};
}

char ViscaDriver::addr() const
{
    // Sony VISCA over IP always addresses camera 1; raw VISCA uses the configured address.
    const int a = m_cfg.protocol == Protocol::ViscaUdp ? 1 : std::clamp(m_cfg.address, 1, 7);
    return char(0x80 | a);
}

void ViscaDriver::open()
{
    close();
    QHostAddress host(m_cfg.host);
    if (host.isNull()) {
        const QHostInfo info = QHostInfo::fromName(m_cfg.host);
        if (!info.addresses().isEmpty()) host = info.addresses().first();
    }
    if (host.isNull()) {
        emit message(L("%1: address \"%2\" was not found", "%1: アドレス「%2」が見つかりません").arg(m_cfg.name, m_cfg.host));
        return;
    }
    m_host = host;
    m_seq = 0;
    m_lastReply = -1.0;
    m_lookFail.fill(0);
    m_fineTemp = m_tempByGain = false;
    m_versionTries = 0;
    m_seqEchoed = false;
    m_sentR = m_sentB = m_sentWb = -1;

    if (m_cfg.protocol == Protocol::ViscaUdp) {
        m_udp = new QUdpSocket(this);
        m_udp->bind(QHostAddress::AnyIPv4, 0);
        connect(m_udp, &QUdpSocket::readyRead, this, &ViscaDriver::onReadyRead);
        // Reset the camera's sequence number counter.
        sendRaw(kPayloadControl, QByteArray(1, char(0x01)));
    } else {
        m_tcp = new QTcpSocket(this);
        m_tcp->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        connect(m_tcp, &QTcpSocket::readyRead, this, &ViscaDriver::onReadyRead);
        connect(m_tcp, &QTcpSocket::connected, this, &ViscaDriver::pumpInquiries);
        connect(m_tcp, &QTcpSocket::errorOccurred, this, [this] {
            emit message(QStringLiteral("%1: %2").arg(m_cfg.name, m_tcp->errorString()));
            setOnline(false);
        });
        m_tcp->connectToHost(m_host, quint16(m_cfg.port));
    }
    m_aliveTimer->start();
    m_inqQueue.enqueue(InqVersion);
    requestPosition(Pan);
    requestPosition(Zoom);
    requestPosition(Focus);
    requestPosition(Iris);
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) requestPosition(ch);
}

void ViscaDriver::close()
{
    m_aliveTimer->stop();
    m_inqTimer->stop();
    m_inqQueue.clear();
    m_inFlight = false;
    if (m_udp) {
        m_udp->deleteLater();
        m_udp = nullptr;
    }
    if (m_tcp) {
        m_tcp->abort();
        m_tcp->deleteLater();
        m_tcp = nullptr;
    }
    m_tcpBuf.clear();
    setOnline(false);
}

void ViscaDriver::sendRaw(quint16 payloadType, const QByteArray &payload)
{
    if (m_udp) {
        QByteArray pkt;
        pkt.reserve(8 + payload.size());
        pkt.append(char(payloadType >> 8)).append(char(payloadType & 0xFF));
        pkt.append(char(payload.size() >> 8)).append(char(payload.size() & 0xFF));
        const quint32 s = m_seq++;
        pkt.append(char(s >> 24)).append(char(s >> 16)).append(char(s >> 8)).append(char(s));
        pkt.append(payload);
        m_udp->writeDatagram(pkt, m_host, quint16(m_cfg.port));
    } else if (m_tcp && m_tcp->state() == QAbstractSocket::ConnectedState) {
        m_tcp->write(payload);
    }
}

void ViscaDriver::sendCommand(QByteArray body)
{
    body.prepend(addr());
    body.append('\xFF');
    sendRaw(kPayloadCommand, body);
}

QByteArray ViscaDriver::nibbles16(int value)
{
    const quint16 v = quint16(qint16(std::clamp(value, -32768, 65535)));
    QByteArray b;
    b.append(char((v >> 12) & 0xF)).append(char((v >> 8) & 0xF)).append(char((v >> 4) & 0xF)).append(char(v & 0xF));
    return b;
}

int ViscaDriver::fromNibbles(const QByteArray &b, int offset, bool isSigned)
{
    if (offset + 4 > b.size()) return 0;
    int v = 0;
    for (int i = 0; i < 4; ++i) v = (v << 4) | (quint8(b[offset + i]) & 0xF);
    if (isSigned && v >= 0x8000) v -= 0x10000;
    return v;
}

void ViscaDriver::drivePanTilt(int pan, int tilt)
{
    const int pd = direction(Pan, pan), td = direction(Tilt, tilt);
    const char vv = char(protocolLevel(Pan, pan == 0 ? 1 : pan));
    const char ww = char(protocolLevel(Tilt, tilt == 0 ? 1 : tilt));
    const char px = pd > 0 ? 0x02 : pd < 0 ? 0x01 : 0x03;   // right / left / stop
    const char ty = td > 0 ? 0x01 : td < 0 ? 0x02 : 0x03;   // up / down / stop
    sendCommand(QByteArray("\x01\x06\x01", 3) + vv + ww + px + ty);
}

void ViscaDriver::driveZoom(int level)
{
    const int d = direction(Zoom, level);
    const char p = char(protocolLevel(Zoom, level) & 0x0F);
    const char b = d > 0 ? char(0x20 | p) : d < 0 ? char(0x30 | p) : char(0x00);  // tele / wide / stop
    sendCommand(QByteArray("\x01\x04\x07", 3) + b);
}

void ViscaDriver::driveFocus(int level)
{
    m_focusDriven = level != 0;
    const int d = direction(Focus, level);
    const char p = char(protocolLevel(Focus, level) & 0x0F);
    const char b = d > 0 ? char(0x20 | p) : d < 0 ? char(0x30 | p) : char(0x00);  // far / near / stop
    sendCommand(QByteArray("\x01\x04\x08", 3) + b);
}

void ViscaDriver::stopAll()
{
    drivePanTilt(0, 0);
    driveZoom(0);
    if (m_focusDriven) driveFocus(0);  // an error on the camera while it is in auto focus
}

void ViscaDriver::gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel)
{
    QByteArray b("\x01\x06\x02", 3);
    b.append(char(protocolLevel(Pan, std::max(1, panLevel))));
    b.append(char(protocolLevel(Tilt, std::max(1, tiltLevel))));
    b.append(nibbles16(int(std::lround(pan))));
    b.append(nibbles16(int(std::lround(tilt))));
    sendCommand(b);
}

void ViscaDriver::gotoHome()
{
    sendCommand(QByteArray("\x01\x06\x04", 3));
}

void ViscaDriver::gotoZoom(double value)
{
    sendCommand(QByteArray("\x01\x04\x47", 3) + nibbles16(std::clamp(int(std::lround(value)), 0, 0xFFFF)));
}

void ViscaDriver::gotoFocus(double value)
{
    sendCommand(QByteArray("\x01\x04\x48", 3) + nibbles16(std::clamp(int(std::lround(value)), 0, 0xFFFF)));
}

void ViscaDriver::setIris(int value)
{
    const int v = std::clamp(value, 0, m_irisMax);
    sendCommand(QByteArray("\x01\x04\x4B\x00\x00", 5) + char((v >> 4) & 0xF) + char(v & 0xF));
}

void ViscaDriver::setFocusManual(bool manual)
{
    sendCommand(QByteArray("\x01\x04\x38", 3) + char(manual ? 0x03 : 0x02));
}

void ViscaDriver::setIrisPriority()
{
    sendCommand(QByteArray("\x01\x04\x39\x0B", 4));
}

void ViscaDriver::setWhiteBalance(WhiteBalance mode)
{
    const QByteArray wb("\x01\x04\x35", 3);
    if (mode != WhiteBalance::Temperature) {
        m_tempByGain = false;
        m_sentWb = m_sentR = m_sentB = -1;
    }
    switch (mode) {
    case WhiteBalance::Auto: sendCommand(wb + char(0x00)); break;
    case WhiteBalance::OnePush:
        sendCommand(wb + char(0x03));
        sendCommand(QByteArray("\x01\x04\x10\x05", 4));
        break;
    case WhiteBalance::Manual: sendCommand(wb + char(0x05)); break;
    case WhiteBalance::Temperature:
        setLook(ColorTemp, hasValue(ColorTemp) ? value(ColorTemp) : lookDefault(ColorTemp));
        return;
    case WhiteBalance::Unknown: return;
    }
    setWhiteBalanceState(mode);
}

void ViscaDriver::setColorTemp(double kelvin)
{
    const QByteArray wb("\x01\x04\x35", 3);
    if (!m_fineTemp || kelvin < kGainKelvinMin) {
        int k = int(std::lround(kelvin / 100.0)) * 100;
        if (m_fineTemp && k == 2600) k = 2700;  // this camera's 2600 K is redder than its 2700 K
        const int code = wbCodeFromKelvin(k);
        if (code != m_sentWb || m_tempByGain) sendCommand(wb + char(code));
        m_sentWb = code;
        m_tempByGain = false;
        return;
    }
    const auto [r, b] = gainsFromKelvin(kelvin);
    if (!m_tempByGain) m_sentR = m_sentB = -1;
    if (r != m_sentR) sendCommand(QByteArray("\x01\x04\x43\x00\x00", 5) + char(r >> 4) + char(r & 0xF));
    if (b != m_sentB) sendCommand(QByteArray("\x01\x04\x44\x00\x00", 5) + char(b >> 4) + char(b & 0xF));
    m_sentR = r;
    m_sentB = b;
    // The gains are stored in any mode and take effect with the switch, so the color does not jump.
    if (!m_tempByGain) sendCommand(wb + char(0x05));
    m_tempByGain = true;
}

void ViscaDriver::setLook(int ch, double value)
{
    const int v = int(std::lround(value));
    const char hi = char((v >> 4) & 0xF), lo = char(v & 0xF);
    switch (ch) {
    case ColorTemp:
        setColorTemp(value);
        setWhiteBalanceState(WhiteBalance::Temperature);
        break;
    case RGain: sendCommand(QByteArray("\x01\x04\x43\x00\x00", 5) + hi + lo); break;
    case BGain: sendCommand(QByteArray("\x01\x04\x44\x00\x00", 5) + hi + lo); break;
    case Saturation:  // 0 = 60 %, 1 = 70 % ... E = 200 %
        sendCommand(QByteArray("\x01\x04\x49\x00\x00\x00", 6) + char(std::clamp((v - 60) / 10, 0, 14)));
        break;
    case Brightness: sendCommand(QByteArray("\x01\x04\xA1\x00\x00", 5) + hi + lo); break;
    case Contrast: sendCommand(QByteArray("\x01\x04\xA2\x00\x00", 5) + hi + lo); break;
    default: return;
    }
    // Show it at once: during a move the camera is not asked for picture values.
    reportPosition(ch, value, nowSec());
}

void ViscaDriver::requestPosition(int ch)
{
    Inquiry q = InqPanTilt;
    switch (ch) {
    case Pan:
    case Tilt: q = InqPanTilt; break;
    case Zoom: q = InqZoom; break;
    case Focus: q = InqFocus; break;
    case Iris: q = InqIris; break;
    case ColorTemp: q = InqWb; break;
    case RGain: q = InqRGain; break;
    case BGain: q = InqBGain; break;
    case Saturation: q = InqSaturation; break;
    case Brightness: q = InqBrightness; break;
    case Contrast: q = InqContrast; break;
    default: return;
    }
    if (m_lookFail[q] >= kLookGiveUp) return;
    if ((m_inFlight && m_inFlightQ == q) || m_inqQueue.contains(q)) return;
    m_inqQueue.enqueue(q);
    pumpInquiries();
}

void ViscaDriver::pumpInquiries()
{
    if (m_inFlight || m_inqQueue.isEmpty()) return;
    if (!m_udp && !(m_tcp && m_tcp->state() == QAbstractSocket::ConnectedState)) return;
    sendInquiry(m_inqQueue.dequeue());
}

void ViscaDriver::sendInquiry(Inquiry q)
{
    QByteArray b;
    b.append(addr());
    switch (q) {
    case InqPanTilt: b.append("\x09\x06\x12", 3); break;
    case InqZoom: b.append("\x09\x04\x47", 3); break;
    case InqFocus: b.append("\x09\x04\x48", 3); break;
    case InqIris: b.append("\x09\x04\x4B", 3); break;
    case InqWb: b.append("\x09\x04\x35", 3); break;
    case InqRGain: b.append("\x09\x04\x43", 3); break;
    case InqBGain: b.append("\x09\x04\x44", 3); break;
    case InqSaturation: b.append("\x09\x04\x49", 3); break;
    case InqBrightness: b.append("\x09\x04\xA1", 3); break;
    case InqContrast: b.append("\x09\x04\xA2", 3); break;
    case InqVersion: b.append("\x09\x00\x02", 3); break;
    case InqCount: return;
    }
    b.append('\xFF');
    m_inFlight = true;
    m_inFlightQ = q;
    m_inFlightSent = nowSec();
    m_inFlightSeq = m_seq;
    sendRaw(kPayloadInquiry, b);
    m_inqTimer->start(kInquiryTimeoutMs);
}

// Counts a failed picture inquiry; false if the one in flight was not a picture inquiry.
bool ViscaDriver::noteLookFailure()
{
    if (!m_inFlight || m_inFlightQ < InqWb) return false;
    ++m_lookFail[m_inFlightQ];
    return true;
}

void ViscaDriver::onInquiryTimeout()
{
    if (isOnline()) noteLookFailure();
    m_inFlight = false;
    pumpInquiries();
}

void ViscaDriver::onReadyRead()
{
    if (m_udp) {
        while (m_udp->hasPendingDatagrams()) {
            QByteArray d(int(m_udp->pendingDatagramSize()), Qt::Uninitialized);
            m_udp->readDatagram(d.data(), d.size());
            // Sony header: type(2) length(2) seq(4). Some cameras answer without it.
            QByteArray payload = d;
            qint64 seq = -1;
            if (d.size() >= 8 && quint8(d[0]) <= 0x02 && (quint8(d[0]) == 0x01 || quint8(d[0]) == 0x02)) {
                const int len = (quint8(d[2]) << 8) | quint8(d[3]);
                payload = d.mid(8, len);
                seq = (qint64(quint8(d[4])) << 24) | (quint8(d[5]) << 16) | (quint8(d[6]) << 8) | quint8(d[7]);
                if (quint8(d[0]) == 0x02) continue;  // control reply (sequence reset ack)
            }
            int start = 0;
            for (int i = 0; i < payload.size(); ++i) {
                if (quint8(payload[i]) == 0xFF) {
                    handleMessage(payload.mid(start, i - start + 1), seq);
                    start = i + 1;
                }
            }
        }
    } else if (m_tcp) {
        m_tcpBuf.append(m_tcp->readAll());
        int idx;
        while ((idx = m_tcpBuf.indexOf('\xFF')) >= 0) {
            handleMessage(m_tcpBuf.left(idx + 1));
            m_tcpBuf.remove(0, idx + 1);
        }
    }
}

void ViscaDriver::handleMessage(const QByteArray &msg, qint64 seq)
{
    if (msg.size() < 3) return;
    const double now = nowSec();
    m_lastReply = now;
    setOnline(true);
    const quint8 kind = quint8(msg[1]) & 0xF0;

    if (kind == 0x60) {  // error
        // Not every camera knows the picture inquiries: skip them quietly.
        const bool look = (quint8(msg[1]) & 0x0F) == 0 && noteLookFailure();
        if (!look) ++m_errorCount;
        if (!look && now - m_lastErrorLog > 2.0) {
            const quint8 code = quint8(msg[2]);
            const QString what = code == 0x02 ? L("syntax error", "構文エラー") : code == 0x03 ? L("too many commands (buffer full)", "コマンドが多すぎる（バッファー満杯）")
                             : code == 0x04 ? L("cancelled", "取り消し") : code == 0x05 ? L("no socket", "ソケットなし")
                             : code == 0x41 ? L("not executable now", "今は実行できない") : L("other", "その他");
            emit message(L("%1: the camera returned an error (%2, count: %3)", "%1: カメラがエラーを返しました（%2、%3 件）")
                             .arg(m_cfg.name, what).arg(m_errorCount));
            m_lastErrorLog = now;
            m_errorCount = 0;
        }
        // An error with socket 0 can be the answer to our inquiry.
        if (m_inFlight && (quint8(msg[1]) & 0x0F) == 0) {
            m_inFlight = false;
            m_inqTimer->stop();
            pumpInquiries();
        }
        return;
    }
    if (quint8(msg[1]) != 0x50 || msg.size() <= 3 || !m_inFlight) return;  // ack / completion

    // Inquiry answer. One that comes after its timeout must not be taken for the next one's.
    if (seq >= 0 && seq == m_inFlightSeq) m_seqEchoed = true;
    else if (seq >= 0 && m_seqEchoed) return;
    m_inqTimer->stop();
    m_inFlight = false;
    m_rtt = now - m_inFlightSent;
    const double sampleTime = now - m_rtt * 0.5;
    m_lookFail[m_inFlightQ] = 0;
    const auto reportByte = [&](int ch) {
        if (msg.size() >= 7) reportPosition(ch, ((quint8(msg[4]) & 0xF) << 4) | (quint8(msg[5]) & 0xF), sampleTime);
    };
    switch (m_inFlightQ) {
    case InqPanTilt:
        if (msg.size() >= 11) {
            reportPosition(Pan, fromNibbles(msg, 2, true), sampleTime);
            reportPosition(Tilt, fromNibbles(msg, 6, true), sampleTime);
        }
        break;
    case InqZoom:
        if (msg.size() >= 7) reportPosition(Zoom, fromNibbles(msg, 2, false), sampleTime);
        break;
    case InqFocus:
        if (msg.size() >= 7) reportPosition(Focus, fromNibbles(msg, 2, false), sampleTime);
        break;
    case InqIris:
        reportByte(Iris);
        break;
    case InqWb: {
        const int code = quint8(msg[2]);
        const int kelvin = kelvinFromWbCode(code);
        if (code == 0x05 && m_tempByGain) break;  // our own color temperature
        if (code != m_sentWb) m_sentWb = -1;      // changed by someone else
        m_tempByGain = false;
        if (kelvin && m_sentWb == code && whiteBalance() == WhiteBalance::Temperature && hasValue(ColorTemp)) break;
        setWhiteBalanceState(kelvin ? WhiteBalance::Temperature : code == 0x00 ? WhiteBalance::Auto
                             : code == 0x03 ? WhiteBalance::OnePush : code == 0x05 ? WhiteBalance::Manual : WhiteBalance::Unknown);
        if (kelvin) reportPosition(ColorTemp, kelvin, sampleTime);
        break;
    }
    case InqRGain: reportByte(RGain); break;
    case InqBGain: reportByte(BGain); break;
    case InqSaturation:
        if (msg.size() >= 7) reportPosition(Saturation, 60 + 10 * std::min(quint8(msg[5]) & 0xF, 14), sampleTime);
        break;
    case InqBrightness: reportByte(Brightness); break;
    case InqContrast: reportByte(Contrast); break;
    case InqVersion:
        if (qEnvironmentVariableIsSet("FH_TRACE")) emit message(QStringLiteral("version: ") + hex(msg));
        if (msg.size() < 8) break;
        m_versionTries = -1;
        // vendor, model, ROM version, sockets
        m_fineTemp = msg.startsWith(QByteArray("\x90\x50\x02\x20\x09\x50", 6));
        if (m_fineTemp) m_irisMax = 12;
        break;
    case InqCount: break;
    }
    pumpInquiries();
}

} // namespace fh
