#include "drivers/CameraInfo.h"
#include "drivers/PanasonicHttp.h"

#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
#include <QPointer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUdpSocket>

#include <algorithm>
#include <functional>

#ifdef Q_OS_WIN
#include <winsock2.h>
#include <iphlpapi.h>
#endif

namespace fh {
namespace {

// Blocks up to some seconds if nobody is there.
QString macOf(const QString &host)
{
#ifdef Q_OS_WIN
    QHostAddress a(host);
    if (a.isNull()) {
        const auto found = QHostInfo::fromName(host).addresses();
        for (const auto &f : found)
            if (f.protocol() == QAbstractSocket::IPv4Protocol) a = f;
    }
    bool ok = false;
    const quint32 ip = a.toIPv4Address(&ok);
    if (!ok || a.isLoopback()) return {};
    quint8 mac[8] = {};
    ULONG length = sizeof(mac);
    if (SendARP(htonl(ip), 0, mac, &length) != NO_ERROR || length != 6) return {};
    QStringList parts;
    for (int i = 0; i < 6; ++i) parts << QStringLiteral("%1").arg(mac[i], 2, 16, QLatin1Char('0')).toUpper();
    return parts.join(QLatin1Char(':'));
#else
    Q_UNUSED(host)
    return {};
#endif
}

} // namespace

bool parseVersion(const QByteArray &m, CameraInfo *info)
{
    if (m.size() < 8 || quint8(m[1]) != 0x50) return false;
    const auto word = [&](int i) { return (quint8(m[i]) << 8) | quint8(m[i + 1]); };
    info->answered = true;
    static const QHash<quint32, const char *> names{
        {0x02200950, "FMK20SDI"}, {0x0001051C, "BRC-X400"}, {0x0001051D, "BRC-X401"}, {0x0001051E, "ILME-FR7"}, {0x0001051F, "BRC-AM7"},
        {0x00010617, "SRG-X400"}, {0x00010618, "SRG-X120"}, {0x0001061A, "SRG-201M2"}, {0x0001061B, "SRG-HD1M2"}, {0x0001061C, "SRG-X402"}};
    info->model = QString::fromLatin1(names.value((quint32(word(2)) << 16) | quint32(word(4))));
    if (info->model.isEmpty())
        info->model = QStringLiteral("%1%2-%3").arg(word(2) == 1 ? QStringLiteral("Sony ") : QString()).arg(word(2), 4, 16, QLatin1Char('0')).arg(word(4), 4, 16, QLatin1Char('0')).toUpper();
    info->firmware = QStringLiteral("%1").arg(word(6), 4, 16, QLatin1Char('0')).toUpper();
    return true;
}

CameraInfoReader::CameraInfoReader(const CameraConfig &camera, bool macOnly, QObject *parent)
    : QObject(parent)
{
    m_open = 1;
    const QString host = camera.host;
    // Not a child: a thread still waiting when the reader goes must not be deleted with it.
    auto *mac = new QString;
    QThread *thread = QThread::create([host, mac] { *mac = macOf(host); });
    QPointer<CameraInfoReader> self(this);
    connect(thread, &QThread::finished, thread, [thread, mac, self] {
        if (self) {
            self->m_info.mac = *mac;
            self->part();
        }
        delete mac;
        thread->deleteLater();
    });
    thread->start();

    if (macOnly || camera.protocol == Protocol::Simulator) return;
    if (camera.panasonic()) {
        askPanasonic(camera);
        return;
    }
    ++m_open;
    m_versionOpen = true;
    const bool udp = camera.protocol == Protocol::ViscaUdp;
    QByteArray ask;
    ask.append(char(0x80 | (udp ? 1 : std::clamp(camera.address, 1, 7)))).append("\x09\x00\x02\xFF", 4);
    QHostAddress to(host);
    if (udp) {
        auto *s = new QUdpSocket(this);
        s->bind();
        connect(s, &QUdpSocket::readyRead, this, [this, s, to] {
            while (s->hasPendingDatagrams()) {
                QByteArray d(int(s->pendingDatagramSize()), Qt::Uninitialized);
                QHostAddress from;
                s->readDatagram(d.data(), d.size(), &from);
                if (from.toIPv4Address() != to.toIPv4Address()) continue;
                parse(d.size() > 8 && quint8(d[0]) == 0x01 ? d.mid(8) : d);
            }
        });
        ask.prepend(QByteArray::fromHex("0110000500000001"));
        const quint16 port = quint16(camera.port);
        const auto send = [s, ask, to, port] { if (!to.isNull()) s->writeDatagram(ask, to, port); };
        send();
        for (int ms : {400, 800, 1200}) QTimer::singleShot(ms, s, send);  // one can get lost
    } else {
        auto *s = new QTcpSocket(this);
        connect(s, &QTcpSocket::connected, s, [s, ask] { s->write(ask); });
        connect(s, &QTcpSocket::readyRead, this, [this, s] { parse(s->readAll()); });
        s->connectToHost(host, quint16(camera.port));
    }
    QTimer::singleShot(2000, this, [this] {
        if (!m_versionOpen) return;
        m_versionOpen = false;
        part();
    });
}

void CameraInfoReader::askPanasonic(const CameraConfig &camera)
{
    ++m_open;
    m_versionOpen = true;
    const auto end = [this] {
        if (!m_versionOpen) return;
        m_versionOpen = false;
        part();
    };
    // The page with all settings names the model, the version has a command of its own.
    const auto get = [this, camera](const QByteArray &path, const std::function<void(const QByteArray &)> &then) {
        auto *s = new QTcpSocket(this);
        connect(s, &QTcpSocket::connected, s, [s, host = camera.host, path] { s->write(PanasonicHttp::request(host, path)); });
        connect(s, &QTcpSocket::disconnected, this, [s, then] { then(PanasonicHttp::body(s->readAll()).trimmed()); });
        s->connectToHost(camera.host, quint16(camera.port));
    };
    get("/cgi-bin/aw_cam?cmd=QID&res=1", [this, get, end](const QByteArray &id) {
        if (!id.startsWith("OID:")) return;
        m_info.answered = true;
        m_info.model = QString::fromLatin1(id.mid(4));
        get("/cgi-bin/aw_cam?cmd=QSV&res=1", [this, end](const QByteArray &v) {
            if (v.startsWith("OSV:")) m_info.firmware = QString::fromLatin1(v.mid(4));
            end();
        });
    });
    QTimer::singleShot(2500, this, end);
}

void CameraInfoReader::parse(const QByteArray &data)
{
    if (!m_versionOpen || !parseVersion(data, &m_info)) return;
    m_versionOpen = false;
    part();
}

void CameraInfoReader::part()
{
    if (--m_open > 0) return;
    emit done(m_info);
    deleteLater();
}

} // namespace fh
