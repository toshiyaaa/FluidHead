#pragma once
// VISCA over IP: Sony-style UDP (8-byte header, port 52381) or raw VISCA over TCP (port 5678).
// Command set as in the FoMaKo X300 platform manual (FMK20SDI), which follows Sony VISCA.
#include "drivers/CameraDriver.h"

#include <QByteArray>
#include <QHostAddress>
#include <QQueue>
#include <utility>

class QUdpSocket;
class QTcpSocket;
class QTimer;

namespace fh {

class ViscaDriver : public CameraDriver {
    Q_OBJECT
public:
    explicit ViscaDriver(const CameraConfig &cfg, QObject *parent = nullptr);
    ~ViscaDriver() override;

    void open() override;
    void close() override;

    void drivePanTilt(int pan, int tilt) override;
    void driveZoom(int level) override;
    void driveFocus(int level) override;
    void stopAll() override;
    void gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel) override;
    void gotoHome() override;
    void gotoZoom(double value) override;
    void gotoFocus(double value) override;
    void setIris(int value) override;
    void setFocusManual(bool manual) override;
    void setIrisPriority() override;
    void setWhiteBalance(WhiteBalance mode) override;
    void setLook(int ch, double value) override;
    void requestPosition(int ch) override;

    // Encodes/decodes helpers (public for the tests).
    static QByteArray nibbles16(int value);          // 0p 0q 0r 0s, two's complement
    static int fromNibbles(const QByteArray &b, int offset, bool isSigned);
    // White balance mode byte (CAM_WB, 8x 01 04 35 pq) of a color temperature, and back (0 = none).
    static int wbCodeFromKelvin(int kelvin);
    bool hasFineColorTemp() const { return m_fineTemp; }
    static int kelvinFromWbCode(int code);
    // R / B gain giving the same color as a color temperature on the FoMaKo X300 platform.
    static std::pair<int, int> gainsFromKelvin(double kelvin);
    static constexpr int kGainKelvinMin = 3000;   // below this the gains do not reach far enough

private:
    enum Inquiry { InqPanTilt, InqZoom, InqFocus, InqIris,
                   InqWb, InqRGain, InqBGain, InqSaturation, InqBrightness, InqContrast, InqVersion, InqCount };

    void sendCommand(QByteArray body);
    void sendInquiry(Inquiry q);
    void sendRaw(quint16 payloadType, const QByteArray &payload);
    void onReadyRead();
    void handleMessage(const QByteArray &msg, qint64 seq = -1);  // seq: from the UDP header, -1 = none
    void pumpInquiries();
    void onInquiryTimeout();
    bool noteLookFailure();
    void setColorTemp(double kelvin);
    char addr() const;

    QUdpSocket *m_udp = nullptr;
    QTcpSocket *m_tcp = nullptr;
    QTimer *m_inqTimer = nullptr;
    QTimer *m_aliveTimer = nullptr;
    QHostAddress m_host;
    QByteArray m_tcpBuf;
    quint32 m_seq = 0;

    QQueue<Inquiry> m_inqQueue;
    bool m_inFlight = false;
    Inquiry m_inFlightQ = InqPanTilt;
    double m_inFlightSent = 0.0;
    qint64 m_inFlightSeq = -1;
    bool m_seqEchoed = false;         // the camera answers with the number of the question
    double m_lastReply = -1.0;
    // Consecutive failures of the picture inquiries: a camera without them is not asked forever.
    std::array<int, InqCount> m_lookFail{};
    // The camera's own color temperatures are 100 K apart and not even (4000 K jumps). Where the
    // gains are known, the temperature is made with them instead, in much finer steps.
    bool m_fineTemp = false;
    int m_versionTries = 0;           // model inquiry: asked again until answered; -1 = answered
    bool m_tempByGain = false;        // the camera is in manual mode, showing our color temperature
    int m_sentR = -1, m_sentB = -1, m_sentWb = -1;
    bool m_focusDriven = false;       // a focus speed command is running
    int m_errorCount = 0;
    double m_lastErrorLog = -10.0;
};

} // namespace fh
