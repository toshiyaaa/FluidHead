#include "drivers/PanasonicHttp.h"
#include "drivers/CameraDriver.h"

#include <QTcpSocket>
#include <QTimer>

namespace fh {
namespace {
constexpr int kAnswerMs = 1500;
}

QByteArray panasonicHex(int v, int digits)
{
    return QByteArray::number(v, 16).toUpper().rightJustified(digits, '0');
}

const QList<QByteArray> &panasonicShutters(bool hz50)
{
    static const QList<QByteArray> at60{"001E", "003C", "0078", "00F0", "01E0", "03E8", "07D0", "0FA0", "1F40", "3E80"};
    static const QList<QByteArray> at50{"0019", "0032", "0064", "00FA", "01F4", "03E8", "07D0", "0FA0", "1F40", "3E80"};
    return hz50 ? at50 : at60;
}

PanasonicHttp::PanasonicHttp(QObject *parent)
    : QObject(parent)
{
    m_giveUp = new QTimer(this);
    m_giveUp->setSingleShot(true);
    m_giveUp->setInterval(kAnswerMs);
    connect(m_giveUp, &QTimer::timeout, this, [this] { finish(false); });
}

void PanasonicHttp::setAddress(const QString &host, int port)
{
    m_host = host;
    m_port = quint16(port);
}

QByteArray PanasonicHttp::request(const QString &host, const QByteArray &path)
{
    return "GET " + path + " HTTP/1.1\r\nHost: " + host.toLatin1() + "\r\nConnection: close\r\n\r\n";
}

QByteArray PanasonicHttp::body(const QByteArray &answer, int *status)
{
    if (status) *status = answer.startsWith("HTTP/") ? answer.mid(answer.indexOf(' ') + 1, 3).toInt() : 0;
    const qsizetype at = answer.indexOf("\r\n\r\n");
    return at < 0 ? QByteArray() : answer.mid(at + 4);
}

void PanasonicHttp::drop()
{
    m_giveUp->stop();
    if (!m_socket) return;
    m_socket->disconnect();
    m_socket->abort();
    m_socket->deleteLater();
    m_socket = nullptr;
}

void PanasonicHttp::get(const QByteArray &path)
{
    drop();
    m_answer.clear();
    auto *s = new QTcpSocket(this);
    m_socket = s;
    const QByteArray text = request(m_host, path);
    connect(s, &QTcpSocket::connected, this, [this, s, text] {
        m_writtenAt = nowSec();
        s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        s->write(text);
    });
    connect(s, &QTcpSocket::readyRead, this, [this, s] {
        m_answer += s->readAll();
        const qsizetype head = m_answer.indexOf("\r\n\r\n"), at = m_answer.toLower().indexOf("content-length:");
        if (head < 0 || at < 0 || at > head) return;  // then it ends with the connection
        if (m_answer.size() >= head + 4 + m_answer.mid(at + 15, m_answer.indexOf("\r\n", at) - at - 15).trimmed().toInt()) finish(true);
    });
    connect(s, &QTcpSocket::disconnected, this, [this] { finish(true); });
    connect(s, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
        if (e != QAbstractSocket::RemoteHostClosedError) finish(false);
    });
    m_giveUp->start();
    s->connectToHost(m_host, m_port);
}

void PanasonicHttp::getNow(const QByteArray &path)
{
    QTcpSocket s;
    s.connectToHost(m_host, m_port);
    if (!s.waitForConnected(300)) return;
    s.write(request(m_host, path));
    s.waitForReadyRead(300);
}

void PanasonicHttp::finish(bool ok)
{
    if (!m_socket) return;
    drop();
    int status = 0;
    const QByteArray text = body(m_answer, &status);
    emit done(ok ? status : 0, text);
}

} // namespace fh
