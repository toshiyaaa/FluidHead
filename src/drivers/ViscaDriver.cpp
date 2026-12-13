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
// Waiting for the end of a value command, and the pause after one that changes the exposure.
constexpr int kValueTimeoutMs = 500, kAckTimeoutMs = 250;  // not every camera reports the end
constexpr double kExposurePause = 0.10;
constexpr int kOnePushMs = 1000;
constexpr int kProbeTries = 4, kProbeTimeoutMs = 600;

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

constexpr quint8 kPresetWhite = 0x0A;   // SonyFilm: white balance by color temperature

struct SonyModel { int code; bool film; double unitsPerDegree; };
constexpr SonyModel kSony[] = {
    {0x051C, false, 51.2}, {0x051D, false, 51.2}, {0x0617, false, 51.2}, {0x0618, false, 51.2},
    {0x061A, false, 51.2}, {0x061B, false, 51.2}, {0x061C, false, 51.2},  // BRC-X400 class: 170 deg = 2200h
    {0x051E, true, 235.9},    // ILME-FR7: 170 deg = 9CA7h
    {0x051F, true, 1000.0},   // BRC-AM7: 175 deg = 2AB98h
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

    m_valueTimer = new QTimer(this);
    m_valueTimer->setSingleShot(true);
    connect(m_valueTimer, &QTimer::timeout, this, [this] {
        if (m_valueBusy) valueDone();
        else pumpValues();
    });

    m_probeTimer = new QTimer(this);
    m_probeTimer->setSingleShot(true);
    connect(m_probeTimer, &QTimer::timeout, this, [this] {
        if (m_probeAcked) probeAnswered(true);
        else sendProbe();
    });

    // No answer for a while means the camera is gone (UDP has no connection state).
    m_aliveTimer = new QTimer(this);
    m_aliveTimer->setInterval(1000);
    connect(m_aliveTimer, &QTimer::timeout, this, [this] {
        if (m_lastReply < 0 || nowSec() - m_lastReply > 3.0) setOnline(false);
        if (isOnline() && m_versionTries >= 0 && m_versionTries < 5) {  // the first one can get lost
            ++m_versionTries;
            m_inqQueue.enqueue(InqVersion);
            if (m_versionTries == 3) modelFound();  // it does not tell: as any other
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
    m_make = Make::Other;
    m_panUnit = m_focusUnit = 1.0;
    m_panDigits = m_tiltDigits = 4;
    for (int &a : m_autos) a = -1;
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
    requestPosition(Focus);  // the rest once the model is known
}

void ViscaDriver::modelFound()
{
    requestExposure();
    for (int ch = 0; ch < kChannelCount; ++ch) requestPosition(ch);
}

void ViscaDriver::close()
{
    m_aliveTimer->stop();
    m_inqTimer->stop();
    m_valueTimer->stop();
    m_values.clear();
    m_valueBusy = false;
    m_valueNext = 0.0;
    m_probeTimer->stop();
    m_probe = -1;
    m_wbCode = -1;
    setExposureState(Exposure::Unknown);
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

void ViscaDriver::queueValue(const QByteArray &body)
{
    // A mode goes to the end: it belongs after what was set before.
    const QByteArray key = keyOf(body);
    m_setAt[key] = nowSec();
    const bool mode = key == "\x04\x35" || key == "\x04\x39" || key == "\x05\x34" || key == "\x05\x35" || key == "\x7E\x01\x75";
    int at = -1;
    for (int i = 0; i < m_values.size(); ++i)
        if (keyOf(m_values[i]) == key) at = i;
    if (at >= 0 && !mode) {
        m_values[at] = body;
    } else {
        if (at >= 0) m_values.removeAt(at);
        m_values.push_back(body);
    }
    pumpValues();
}

void ViscaDriver::pumpValues()
{
    if (m_valueBusy || m_values.isEmpty() || m_inFlight || m_probe >= 0) return;
    if (!m_udp && !(m_tcp && m_tcp->state() == QAbstractSocket::ConnectedState)) return;
    const double left = m_valueNext - nowSec();
    if (left > 0.0) {
        if (!m_valueTimer->isActive()) m_valueTimer->start(int(left * 1000) + 1);
        return;
    }
    const QByteArray body = m_values.takeFirst();
    const quint8 op = body[1] == 0x04 ? quint8(body[2]) : 0;
    const bool exposure = op == 0x39 || op == 0x4A || op == 0x4B || op == 0x4C || op == 0x2C || op == 0x51;
    m_valueNext = nowSec() + (exposure ? kExposurePause : 0.0);
    m_valueBusy = true;
    m_valueKey = keyOf(body);
    m_valueTurn = false;
    m_valueSeq = m_seq;
    sendCommand(body);
    m_valueTimer->start(kValueTimeoutMs);
}

void ViscaDriver::valueDone()
{
    m_valueBusy = false;
    if (m_setAt.contains(m_valueKey)) m_setAt[m_valueKey] = nowSec();
    // The camera does not tell when it has measured; an FMK20SDI needs half a second after this.
    if (m_valueKey == "\x04\x10") QTimer::singleShot(kOnePushMs, this, &CameraDriver::onePushFinished);
    m_valueTimer->stop();
    pumpInquiries();  // in turn, so that neither keeps the other waiting
    pumpValues();
}

QByteArray ViscaDriver::toNibbles(int value, int digits)
{
    QByteArray b;
    for (int i = digits - 1; i >= 0; --i) b.append(char((quint32(value) >> (4 * i)) & 0xF));
    return b;
}

QByteArray ViscaDriver::nibbles16(int value)
{
    return toNibbles(std::clamp(value, -32768, 65535), 4);
}

int ViscaDriver::fromNibbles(const QByteArray &b, int offset, bool isSigned, int digits)
{
    if (offset + digits > b.size()) return 0;
    int v = 0;
    for (int i = 0; i < digits; ++i) v = (v << 4) | (quint8(b[offset + i]) & 0xF);
    if (isSigned && v >= (8 << (4 * (digits - 1)))) v -= 16 << (4 * (digits - 1));
    return v;
}

// What a value command sets: group and number, for 7E the two after it, 05 4x with its register.
QByteArray ViscaDriver::keyOf(const QByteArray &body)
{
    return body.mid(1, body[1] == 0x7E ? 3 : 2);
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
    if (m_make == Make::SonyFilm) {
        // Its fine speeds, 0 - 7FFEh: each level faster than the last by the same factor.
        const int n = std::max(2, int(m_cfg.cal[Zoom].speeds.size())), k = std::clamp(std::abs(level), 1, n);
        const int v = d == 0 ? 0 : int(std::lround(0x100 * std::pow(double(0x7FFE) / 0x100, double(k - 1) / (n - 1))));
        sendCommand(QByteArray("\x01\x7E\x04\x17", 4) + char(d > 0 ? 2 : d < 0 ? 3 : 0) + toNibbles(v, 4));
        return;
    }
    const char p = char(protocolLevel(Zoom, level) & 0x0F);
    const char b = d > 0 ? char(0x20 | p) : d < 0 ? char(0x30 | p) : char(0x00);  // tele / wide / stop
    sendCommand(QByteArray("\x01\x04\x07", 3) + b);
}

void ViscaDriver::driveFocus(int level)
{
    m_focusDriven = level != 0;
    const int d = direction(Focus, level);
    const char p = char(std::min(protocolLevel(Focus, level), m_make == Make::Other ? 0x0F : 0x07));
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
    // The BRC-X400 class has one speed for both and wants 00 here.
    b.append(char(m_make == Make::Sony ? 0 : protocolLevel(Tilt, std::max(1, tiltLevel))));
    b.append(toNibbles(int(std::lround(pan * m_panUnit)), m_panDigits));
    b.append(toNibbles(int(std::lround(tilt * m_panUnit)), m_tiltDigits));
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
    // BRC-X400 class: 1000h - F000h.
    const bool sony = m_make == Make::Sony;
    sendCommand(QByteArray("\x01\x04\x48", 3) + nibbles16(std::clamp(int(std::lround(value * m_focusUnit)), sony ? 0x1000 : 0, sony ? 0xF000 : 0xFFFF)));
}

void ViscaDriver::setIris(int value)
{
    if (m_make == Make::SonyFilm) return;
    int v = std::clamp(value, 0, m_irisMax);
    if (m_make == Make::Sony && v > 0) v = std::max(v, 5);  // 0 = closed, 5 = the smallest opening
    queueValue(QByteArray("\x01\x04\x4B\x00\x00", 5) + char((v >> 4) & 0xF) + char(v & 0xF));
    reportPosition(Iris, v, nowSec());
}

void ViscaDriver::setFocusManual(bool manual)
{
    m_focusManual = manual;
    sendCommand(QByteArray("\x01\x04\x38", 3) + char(manual ? 0x03 : 0x02));
}

void ViscaDriver::setExposure(Exposure mode)
{
    if (m_make == Make::SonyFilm) {
        if (mode == Exposure::Other || mode == Exposure::Unknown) return;
        // Each of the three by itself, automatic or not.
        const bool iris = mode == Exposure::Auto || mode == Exposure::ShutterPriority, gain = mode != Exposure::Manual,
                   shutter = mode == Exposure::Auto || mode == Exposure::IrisPriority;
        queueValue(QByteArray("\x01\x05\x34", 3) + char(iris ? 2 : 3));
        queueValue(QByteArray("\x01\x7E\x01\x75", 4) + char(gain ? 2 : 3));
        queueValue(QByteArray("\x01\x05\x35", 3) + char(shutter ? 2 : 3));
        m_autos[0] = iris;
        m_autos[1] = gain;
        m_autos[2] = shutter;
        setExposureState(mode);
        return;
    }
    char code = 0x00;
    switch (mode) {
    case Exposure::Auto: code = 0x00; break;
    case Exposure::Manual: code = 0x03; break;
    case Exposure::ShutterPriority: code = 0x0A; break;
    case Exposure::IrisPriority: code = 0x0B; break;
    case Exposure::Other:
    case Exposure::Unknown: return;
    }
    queueValue(QByteArray("\x01\x04\x39", 3) + code);
    setExposureState(mode);
}

void ViscaDriver::requestExposure()
{
    if (!modelKnown()) return;
    ask(InqExposure);
    if (m_make != Make::SonyFilm) return;
    ask(InqAutoGain);
    ask(InqAutoShutter);
}

void ViscaDriver::setWhiteBalance(WhiteBalance mode)
{
    const QByteArray wb("\x01\x04\x35", 3);
    if (mode != WhiteBalance::Temperature) {
        m_tempByGain = false;
        m_sentWb = m_sentR = m_sentB = -1;
    }
    switch (mode) {
    case WhiteBalance::Auto: queueValue(wb + char(m_make == Make::SonyFilm ? 0x04 : 0x00)); break;
    case WhiteBalance::OnePush:
        queueValue(wb + char(m_make == Make::SonyFilm ? 0x05 : 0x03));
        queueValue(QByteArray("\x01\x04\x10\x05", 4));
        break;
    case WhiteBalance::Manual: queueValue(wb + char(0x05)); break;
    case WhiteBalance::Temperature:
        setLook(ColorTemp, hasValue(ColorTemp) ? value(ColorTemp) : pointDefault(ColorTemp));
        return;
    case WhiteBalance::Unknown: return;
    }
    setWhiteBalanceState(mode);
}

void ViscaDriver::setColorTemp(double kelvin)
{
    const QByteArray wb("\x01\x04\x35", 3);
    if (m_make == Make::SonyFilm) {
        queueValue(QByteArray("\x01\x05\x43\x01", 4) + toNibbles(int(std::lround(kelvin)), 4));
        if (whiteBalance() != WhiteBalance::Temperature) queueValue(wb + char(kPresetWhite));
        return;
    }
    if (!m_fineTemp || kelvin < kGainKelvinMin) {
        int k = int(std::lround(kelvin / 100.0)) * 100;
        if (m_fineTemp && k == 2600) k = 2700;  // this camera's 2600 K is redder than its 2700 K
        const int code = wbCodeFromKelvin(k);
        if (code != m_sentWb || m_tempByGain) queueValue(wb + char(code));
        m_sentWb = code;
        m_tempByGain = false;
        return;
    }
    const auto [r, b] = gainsFromKelvin(kelvin);
    if (!m_tempByGain) m_sentR = m_sentB = -1;
    if (r != m_sentR) queueValue(QByteArray("\x01\x04\x43\x00\x00", 5) + char(r >> 4) + char(r & 0xF));
    if (b != m_sentB) queueValue(QByteArray("\x01\x04\x44\x00\x00", 5) + char(b >> 4) + char(b & 0xF));
    m_sentR = r;
    m_sentB = b;
    // The gains are stored in any mode and take effect with the switch, so the color does not jump.
    if (!m_tempByGain) queueValue(wb + char(0x05));
    m_tempByGain = true;
}

bool ViscaDriver::lacks(int ch) const
{
    switch (m_make) {
    case Make::Other: return false;  // the calibration finds out
    case Make::Sony: return ch == ColorTemp || ch == Brightness || ch == Contrast || ch == Wdr;
    case Make::SonyFilm: return ch == Iris || (isLookChannel(ch) && ch != ColorTemp && ch != RGain && ch != BGain && ch != Sharpness);
    }
    return false;
}

int ViscaDriver::speedLevels(int ch) const
{
    if (m_make == Make::Other || (ch == Focus && m_cfg.cal[ch].speeds.isEmpty())) return CameraDriver::speedLevels(ch);
    switch (ch) {
    case Pan: return 24;
    case Tilt: return m_make == Make::Sony ? 23 : 24;
    case Zoom: return m_make == Make::Sony ? 8 : 24;
    case Focus: return 8;
    default: return 0;
    }
}

void ViscaDriver::describe(CameraConfig &c) const
{
    if (m_make == Make::Other) return;
    const bool film = m_make == Make::SonyFilm;
    // Degrees per second of the BRC-X400 class (its command list, PAN/TILT SLOW = OFF). The others
    // do not state theirs.
    static const double speeds[] = {1.1, 1.3, 1.6, 2.2, 2.9, 6.7, 11, 23, 24, 27, 41, 43, 47, 49, 54, 57, 62, 64, 69, 72, 80, 84, 91, 101};
    ChannelCalibration head = estimateSpeeds(1, 24, 0.5 * kUnitsPerDegree, 60.0 * kUnitsPerDegree);
    if (!film) {
        head.speeds.clear();
        for (double v : speeds) head.speeds.push_back(v * kUnitsPerDegree);
    }
    c.cal[Pan] = c.cal[Tilt] = head;   // right and up are more
    if (!film) {
        c.cal[Tilt].speeds.removeLast();
        c.cal[Tilt].speeds.last() = 91.0 * kUnitsPerDegree;
    }
    c.cal[Zoom] = estimateSpeeds(0, film ? 24 : 8, film ? 60.0 : 600.0, 6000.0);
    c.cal[Focus] = estimateSpeeds(0, 8, 100.0, 1500.0);
    c.cal[Focus].inverted = true;      // far is less
    c.rangeMin[Pan] = -170 * kUnitsPerDegree;
    c.rangeMax[Pan] = 170 * kUnitsPerDegree;
    c.rangeMin[Tilt] = (film ? -30 : -20) * kUnitsPerDegree;
    c.rangeMax[Tilt] = (film ? 195 : 90) * kUnitsPerDegree;
    c.rangeMin[Zoom] = 0;
    c.rangeMax[Zoom] = 0x4000;
    c.rangeMin[Focus] = film ? 0 : 0x100;
    c.rangeMax[Focus] = film ? 0xF7F : 0xF00;
}

double ViscaDriver::pointMin(int ch) const
{
    if (m_make == Make::SonyFilm && ch == ColorTemp) return 2000.0;
    if (m_make == Make::Sony && ch == Gain) return 1.0;
    if (m_make == Make::Sony && ch == GainLimit) return 4.0;
    return CameraDriver::pointMin(ch);
}

double ViscaDriver::pointMax(int ch) const
{
    if (m_make == Make::SonyFilm && ch == ColorTemp) return 15000.0;
    if (m_make == Make::Sony && ch == Shutter) return 32.0;
    if (m_make == Make::Sony && ch == GainLimit) return 13.0;
    if (m_make == Make::SonyFilm && ch == Sharpness) return 14.0;
    return CameraDriver::pointMax(ch);
}

QByteArray ViscaDriver::lookBody(int ch, int v) const
{
    if (lacks(ch)) return {};
    if (m_make == Make::SonyFilm && (ch == RGain || ch == BGain)) {
        // Memory A: 0 - 7BCh, 3DEh = neutral.
        const int raw = std::clamp(int(std::lround(0x3DE + (v - 128) * 0x3DE / 128.0)), 0, 0x7BC);
        return QByteArray("\x01\x7E\x04", 3) + (ch == RGain ? '\x46' : '\x56') + '\x02' + toNibbles(raw, 4);
    }
    const char hi = char((v >> 4) & 0xF), lo = char(v & 0xF);
    const auto byte = [&](const char *op) { return QByteArray("\x01\x04", 2) + op + QByteArray(2, '\0') + hi + lo; };
    switch (ch) {
    case Iris: return byte("\x4B");
    case RGain: return byte("\x43");
    case BGain: return byte("\x44");
    case Saturation:  // 0 = 60 %, 1 = 70 % ... E = 200 %
        return QByteArray("\x01\x04\x49\x00\x00\x00", 6) + char(std::clamp((v - 60) / 10, 0, 14));
    case Brightness: return byte("\xA1");
    case Contrast: return byte("\xA2");
    // Not in the manual of the FMK20SDI, which takes it all the same but does not tell its value.
    case Gain: return byte("\x4C");
    case Shutter: return byte("\x4A");
    case GainLimit: return QByteArray("\x01\x04\x2C", 3) + lo;
    case Hue: return QByteArray("\x01\x04\x4F\x00\x00\x00", 6) + lo;
    case Sharpness: return byte("\x42");
    case Wdr: return QByteArray("\x01\x04\x51\x00\x00\x00", 6) + lo;
    default: return {};
    }
}

void ViscaDriver::setLook(int ch, double value)
{
    if (ch == ColorTemp) {
        setColorTemp(value);
        setWhiteBalanceState(WhiteBalance::Temperature);
    } else {
        const QByteArray body = isLookChannel(ch) ? lookBody(ch, int(std::lround(value))) : QByteArray();
        if (body.isEmpty()) return;
        queueValue(body);
    }
    // Show it at once: during a move the camera is not asked for picture values.
    reportPosition(ch, value, nowSec());
}

ViscaDriver::Inquiry ViscaDriver::inquiryOf(int ch)
{
    switch (ch) {
    case Pan:
    case Tilt: return InqPanTilt;
    case Zoom: return InqZoom;
    case Focus: return InqFocus;
    case Iris: return InqIris;
    case ColorTemp: return InqWb;
    case RGain: return InqRGain;
    case BGain: return InqBGain;
    case Saturation: return InqSaturation;
    case Brightness: return InqBrightness;
    case Contrast: return InqContrast;
    case Gain: return InqGain;
    case Shutter: return InqShutter;
    case GainLimit: return InqGainLimit;
    case Hue: return InqHue;
    case Sharpness: return InqSharpness;
    case Wdr: return InqWdr;
    default: return InqCount;
    }
}

QByteArray ViscaDriver::question(Inquiry q) const
{
    const bool film = m_make == Make::SonyFilm;
    switch (q) {
    case InqPanTilt: return QByteArray("\x06\x12", 2);
    case InqZoom: return QByteArray("\x04\x47", 2);
    case InqFocus: return QByteArray("\x04\x48", 2);
    case InqIris: return QByteArray("\x04\x4B", 2);
    case InqWb: return QByteArray("\x04\x35", 2);
    case InqKelvin: return QByteArray("\x05\x43\x01", 3);
    case InqRGain: return film ? QByteArray("\x7E\x04\x46\x02", 4) : QByteArray("\x04\x43", 2);
    case InqBGain: return film ? QByteArray("\x7E\x04\x56\x02", 4) : QByteArray("\x04\x44", 2);
    case InqSaturation: return QByteArray("\x04\x49", 2);
    case InqBrightness: return QByteArray("\x04\xA1", 2);
    case InqContrast: return QByteArray("\x04\xA2", 2);
    case InqGain: return QByteArray("\x04\x4C", 2);
    case InqShutter: return QByteArray("\x04\x4A", 2);
    case InqGainLimit: return QByteArray("\x04\x2C", 2);
    case InqHue: return QByteArray("\x04\x4F", 2);
    case InqSharpness: return QByteArray("\x04\x42", 2);
    case InqWdr: return QByteArray("\x04\x51", 2);
    case InqExposure: return film ? QByteArray("\x05\x34", 2) : QByteArray("\x04\x39", 2);
    case InqAutoGain: return QByteArray("\x7E\x01\x75", 3);
    case InqAutoShutter: return QByteArray("\x05\x35", 2);
    case InqVersion: return QByteArray("\x00\x02", 2);
    case InqCount: break;
    }
    return {};
}

void ViscaDriver::requestPosition(int ch)
{
    if (ch < 0 || ch >= kChannelCount) return;
    if (ch != ColorTemp && (m_cfg.unsupported[ch] || lacks(ch))) return;  // ColorTemp: the mode of the white balance
    if (ch > Focus && !modelKnown()) return;  // the makers ask for them in different ways
    ask(inquiryOf(ch));
    if (ch == ColorTemp && m_make == Make::SonyFilm) ask(InqKelvin);
}

void ViscaDriver::ask(Inquiry q)
{
    if (q == InqCount || m_lookFail[q] >= kLookGiveUp) return;
    if ((m_inFlight && m_inFlightQ == q) || m_inqQueue.contains(q)) return;
    m_inqQueue.enqueue(q);
    pumpInquiries();
}

// ---------------------------------------------------------------- what the camera can do

void ViscaDriver::probe(int ch)
{
    if (m_probe >= 0) return;
    if (lacks(ch)) {
        QTimer::singleShot(0, this, [this, ch] { emit probed(ch, false); });
        return;
    }
    m_probe = ch;
    m_probeTries = 0;
    m_probeAcked = false;
    m_probeBody.clear();
    if (ch == ColorTemp && m_make == Make::SonyFilm) {  // its temperature, without selecting it
        m_probeBody = QByteArray("\x01\x05\x43\x01", 4) + toNibbles(int(hasValue(ch) ? value(ch) : 5600.0), 4);
    } else if (ch == ColorTemp) {
        m_probeBody = QByteArray("\x01\x04\x35", 3) + char(wbCodeFromKelvin(5600));
    } else if (!channelHasSpeed(ch)) {
        // The value it has already, so that the picture does not change.
        const double v = hasValue(ch) ? value(ch) : pointDefault(ch);
        m_probeBody = lookBody(ch, int(std::lround(v)));
    }
    // Let an answer on its way come in first.
    m_probeTimer->start(m_inFlight ? kInquiryTimeoutMs + 50 : 60);
}

void ViscaDriver::sendProbe()
{
    if (m_probe < 0) return;
    if (m_probeTries++ >= kProbeTries) return probeAnswered(false);
    m_inFlight = false;
    m_inqTimer->stop();
    if (m_probeBody.isEmpty()) {
        sendInquiry(inquiryOf(m_probe));  // a camera that cannot say where it is cannot be led
    } else {
        m_probeSeq = m_seq;
        sendCommand(m_probeBody);
    }
    m_probeTimer->start(kProbeTimeoutMs);
}

void ViscaDriver::probeAnswered(bool supported)
{
    const int ch = m_probe;
    if (ch < 0) return;
    m_probeTimer->stop();
    m_probe = -1;
    if (ch == ColorTemp && m_wbCode >= 0) {  // back to the mode it had
        sendCommand(QByteArray("\x01\x04\x35", 3) + char(m_wbCode));
    } else if (supported && !channelHasSpeed(ch) && ch != Iris && !hasValue(ch)) {
        reportPosition(ch, pointDefault(ch), nowSec());  // now it is known
    }
    emit probed(ch, supported);
    if (m_probe < 0) pumpInquiries();
}

void ViscaDriver::pumpInquiries()
{
    if (m_inFlight || m_valueBusy || m_probe >= 0) return;
    if (m_inqQueue.isEmpty() || (m_valueTurn && !m_values.isEmpty() && nowSec() >= m_valueNext)) return pumpValues();
    if (!m_udp && !(m_tcp && m_tcp->state() == QAbstractSocket::ConnectedState)) return;
    sendInquiry(m_inqQueue.dequeue());
}

void ViscaDriver::sendInquiry(Inquiry q)
{
    QByteArray b;
    b.append(addr());
    b.append('\x09').append(question(q));
    b.append('\xFF');
    m_inFlight = true;
    m_inFlightQ = q;
    m_inFlightSent = nowSec();
    m_inFlightSeq = m_seq;
    m_valueTurn = true;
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
    if (m_probe >= 0 && m_probeTries > 0 && !m_probeBody.isEmpty()) {
        if (m_seqEchoed && seq >= 0 && seq != m_probeSeq) return;  // of an earlier command
        // Refused for good: syntax error. "Not executable now" (0x41) means the camera knows it.
        // A full buffer or a lost socket says nothing: the timer tries again.
        if (kind == 0x40) {
            // Wait for the end of the command, or its completion is taken for the next one's.
            m_probeAcked = true;
            m_probeTimer->start(kInquiryTimeoutMs);
        } else if (kind == 0x50 && msg.size() == 3) {
            probeAnswered(true);
        } else if (kind == 0x60 && quint8(msg[2]) == 0x02) {
            probeAnswered(false);
        } else if (kind == 0x60 && quint8(msg[2]) == 0x41) {
            probeAnswered(true);
        }
        return;
    }

    // The end of a value command. Without numbers in the answers any end will do.
    if (m_valueBusy && (kind == 0x60 || (kind == 0x50 && msg.size() == 3)) && (!m_seqEchoed || seq < 0 || seq == m_valueSeq)) {
        if (kind == 0x50) return valueDone();
        QTimer::singleShot(0, this, [this] { if (m_valueBusy) valueDone(); });
    }

    if (m_valueBusy && kind == 0x40 && (!m_seqEchoed || seq < 0 || seq == m_valueSeq)) m_valueTimer->start(kAckTimeoutMs);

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
            if (m_inFlightQ == InqVersion && m_versionTries >= 0) {
                m_versionTries = -1;
                modelFound();
            }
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
    // Asked before a value was set that is newer than this answer: it would bring the old one back.
    // (A key is as long as keyOf() makes it; the position of the head is none.)
    const QByteArray asked = QByteArray(1, '\x01') + question(m_inFlightQ);
    if (m_inFlightQ >= InqIris && m_inFlightSent < m_setAt.value(keyOf(asked), -1.0)) {
        pumpInquiries();
        return;
    }
    const auto reportByte = [&](int ch) {
        if (msg.size() >= 7) reportPosition(ch, ((quint8(msg[4]) & 0xF) << 4) | (quint8(msg[5]) & 0xF), sampleTime);
    };
    const auto reportNibble = [&](int ch) { reportPosition(ch, quint8(msg[msg.size() - 2]) & 0xF, sampleTime); };  // the last digit
    switch (m_inFlightQ) {
    case InqPanTilt:
        if (msg.size() >= 11 && modelKnown()) {
            m_panDigits = msg.size() >= 12 ? 5 : 4;
            m_tiltDigits = msg.size() >= 13 ? 5 : 4;
            reportPosition(Pan, fromNibbles(msg, 2, true, m_panDigits) / m_panUnit, sampleTime);
            reportPosition(Tilt, fromNibbles(msg, 2 + m_panDigits, true, m_tiltDigits) / m_panUnit, sampleTime);
        }
        break;
    case InqZoom:
        if (msg.size() >= 7) reportPosition(Zoom, fromNibbles(msg, 2, false), sampleTime);
        break;
    case InqFocus:
        if (msg.size() >= 7 && modelKnown()) reportPosition(Focus, fromNibbles(msg, 2, false) / m_focusUnit, sampleTime);
        break;
    case InqIris:
        reportByte(Iris);
        break;
    case InqWb: {
        const int code = quint8(msg[2]);
        m_wbCode = code;
        if (m_make != Make::Other) {
            // Memory A is both: measured once, and R / B gain on top of it.
            setWhiteBalanceState(code == kPresetWhite && m_make == Make::SonyFilm ? WhiteBalance::Temperature : code == 0x00 || code == 0x04 ? WhiteBalance::Auto
                                 : code == 0x03 ? WhiteBalance::OnePush : code == 0x05 ? WhiteBalance::Manual : WhiteBalance::Unknown);
            break;
        }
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
    case InqRGain:
    case InqBGain: {
        const int ch = m_inFlightQ == InqRGain ? RGain : BGain;
        if (m_make != Make::SonyFilm) reportByte(ch);
        else if (msg.size() >= 7) reportPosition(ch, std::clamp(std::round(128 + (fromNibbles(msg, 2, false) - 0x3DE) * 128.0 / 0x3DE), 0.0, 255.0), sampleTime);
        break;
    }
    case InqKelvin:
        if (msg.size() >= 7 && whiteBalance() == WhiteBalance::Temperature) reportPosition(ColorTemp, fromNibbles(msg, 2, false), sampleTime);
        break;
    case InqSaturation:
        if (msg.size() >= 7) reportPosition(Saturation, 60 + 10 * std::min(quint8(msg[5]) & 0xF, 14), sampleTime);
        break;
    case InqBrightness: reportByte(Brightness); break;
    case InqContrast: reportByte(Contrast); break;
    case InqGain: reportByte(Gain); break;
    case InqShutter: reportByte(Shutter); break;
    case InqSharpness: reportByte(Sharpness); break;
    case InqGainLimit: reportNibble(GainLimit); break;
    case InqHue: reportNibble(Hue); break;
    case InqWdr: reportNibble(Wdr); break;
    case InqAutoGain:
    case InqAutoShutter:
    case InqExposure:
        if (m_make == Make::SonyFilm) {
            m_autos[m_inFlightQ == InqExposure ? 0 : m_inFlightQ == InqAutoGain ? 1 : 2] = quint8(msg[2]) == 0x02;
            const auto [iris, gain, shutter] = m_autos;
            if (iris < 0 || gain < 0 || shutter < 0) break;
            setExposureState(iris && gain && shutter ? Exposure::Auto : iris && gain ? Exposure::ShutterPriority : !iris && gain && shutter ? Exposure::IrisPriority
                             : !iris && !gain && !shutter ? Exposure::Manual : Exposure::Other);
            break;
        }
        switch (quint8(msg[2])) {
        case 0x00: setExposureState(Exposure::Auto); break;
        case 0x03: setExposureState(Exposure::Manual); break;
        case 0x0A: setExposureState(Exposure::ShutterPriority); break;
        case 0x0B: setExposureState(Exposure::IrisPriority); break;
        default: setExposureState(Exposure::Other); break;
        }
        break;
    case InqVersion:
        if (qEnvironmentVariableIsSet("FH_TRACE")) emit message(QStringLiteral("version: ") + hex(msg));
        if (msg.size() >= 8) {
            takeVersion(msg);
        } else if (m_versionTries >= 0) {
            m_versionTries = -1;
            modelFound();
        }
        break;
    case InqCount: break;
    }
    if (m_probe >= 0 && m_probeBody.isEmpty() && inquiryOf(m_probe) == m_inFlightQ) probeAnswered(true);
    pumpInquiries();
}

void ViscaDriver::takeVersion(const QByteArray &msg)
{
    m_versionTries = -1;
    m_versionAnswer = msg;
    // vendor, model, ROM version, sockets
    const auto word = [&](int i) { return (quint8(msg[i]) << 8) | quint8(msg[i + 1]); };
    const int vendor = word(2), model = word(4);
    m_fineTemp = vendor == 0x0220 && model == 0x0950;  // FMK20SDI
    if (m_fineTemp) {
        m_irisMax = 12;
        m_gainMax = 20;
        m_lookFail[InqGain] = kLookGiveUp;  // it does not tell its gain: do not ask
    } else if (vendor == 0x0001) {
        m_make = Make::Sony;
        for (const auto &m : kSony) {
            if (m.code != model) continue;
            if (m.film) m_make = Make::SonyFilm;
            m_panUnit = m.unitsPerDegree / kUnitsPerDegree;
        }
        m_focusUnit = 16.0;
        m_irisMax = 25;
        m_gainMax = 17;
        forget({Pan, Tilt, Focus, Iris, ColorTemp});  // read as if it were another make
        setWhiteBalanceState(WhiteBalance::Unknown);
        m_lookFail.fill(0);
    }
    modelFound();
    emit identified();
}

} // namespace fh
