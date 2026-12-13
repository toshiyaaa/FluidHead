#pragma once
// The connection to a Panasonic camera: one request at a time, each with a connection of its own
// (the cameras close it after every answer).
#include <QByteArray>
#include <QList>
#include <QObject>

class QTcpSocket;
class QTimer;

namespace fh {

class PanasonicHttp : public QObject {
    Q_OBJECT
public:
    explicit PanasonicHttp(QObject *parent = nullptr);

    void setAddress(const QString &host, int port);
    bool busy() const { return m_socket != nullptr; }
    void get(const QByteArray &path);
    double writtenAt() const { return m_writtenAt; }  // when the last request went out
    void drop();  // forgets the request under way
    // Sends at once and waits a moment for the answer, for a last stop before closing.
    void getNow(const QByteArray &path);

    static QByteArray ptz(const QByteArray &command) { return "/cgi-bin/aw_ptz?cmd=%23" + command + "&res=1"; }
    static QByteArray cam(const QByteArray &command) { return "/cgi-bin/aw_cam?cmd=" + command + "&res=1"; }
    static constexpr char kState[] = "/live/camdata.html";  // all settings in one text

    // Shared with the reader of the camera information.
    static QByteArray request(const QString &host, const QByteArray &path);
    static QByteArray body(const QByteArray &answer, int *status = nullptr);

signals:
    // status: 200 = answered, 0 = no answer, else the error of the web server.
    void done(int status, const QByteArray &text);

private:
    void finish(bool ok);

    QString m_host;
    quint16 m_port = 80;
    QTcpSocket *m_socket = nullptr;
    QTimer *m_giveUp = nullptr;
    QByteArray m_answer;
    double m_writtenAt = 0.0;
};

QByteArray panasonicHex(int v, int digits);
// The shutter speeds of the AW-UE4 and AW-UE20, by the frequency: 1/n, n in hexadecimal.
const QList<QByteArray> &panasonicShutters(bool hz50);

} // namespace fh
