#pragma once
// VISCA over IP: Sony-style UDP (8-byte header, port 52381) or raw VISCA over TCP (port 5678).
// Command set as in the FoMaKo X300 platform manual (FMK20SDI), which follows Sony VISCA.
//
// Sony cameras differ in some points (VISCA command lists of BRC-X400 / SRG-X400, ILME-FR7, BRC-AM7):
// - positions: pan and tilt with 4 + 4, 5 + 4 or 5 + 5 digits; the answer shows which;
// - FR7 and AM7 have the settings of a film camera: exposure by three automatics, color temperature
//   directly in kelvin, no commands for an iris, gain or shutter value.
// Their parts here follow the lists and were not tried on a camera.
#include "drivers/CameraDriver.h"

#include <QByteArray>
#include <QHash>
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
    void setExposure(Exposure mode) override;
    void requestExposure() override;
    void probe(int ch) override;
    void setWhiteBalance(WhiteBalance mode) override;
    void setLook(int ch, double value) override;
    void requestPosition(int ch) override;
    double pointMin(int ch) const override;
    double pointMax(int ch) const override;
    bool lacks(int ch) const override;
    int speedLevels(int ch) const override;
    void describe(CameraConfig &c) const override;

    // Encodes/decodes helpers (public for the tests).
    static QByteArray nibbles16(int value);          // 0p 0q 0r 0s, two's complement
    static int fromNibbles(const QByteArray &b, int offset, bool isSigned, int digits = 4);
    static QByteArray toNibbles(int value, int digits);  // two's complement
    // White balance mode byte (CAM_WB, 8x 01 04 35 pq) of a color temperature, and back (0 = none).
    static int wbCodeFromKelvin(int kelvin);
    bool hasFineColorTemp() const { return m_fineTemp; }
    static int kelvinFromWbCode(int code);
    // R / B gain giving the same color as a color temperature on the FoMaKo X300 platform.
    static std::pair<int, int> gainsFromKelvin(double kelvin);
    static constexpr int kGainKelvinMin = 3000;   // below this the gains do not reach far enough

private:
    enum Inquiry { InqPanTilt, InqZoom, InqFocus, InqIris,
                   InqWb, InqRGain, InqBGain, InqSaturation, InqBrightness, InqContrast,
                   InqGain, InqShutter, InqGainLimit, InqHue, InqSharpness, InqWdr, InqExposure,
                   InqAutoGain, InqAutoShutter, InqKelvin, InqVersion, InqCount };
    enum class Make { Other, Sony, SonyFilm };  // SonyFilm: FR7, AM7

    void sendCommand(QByteArray body);
    static Inquiry inquiryOf(int ch);
    // What the camera is asked, and the beginning of the command that sets it (empty = not a value).
    QByteArray question(Inquiry q) const;
    static QByteArray keyOf(const QByteArray &body);
    QByteArray lookBody(int ch, int value) const;   // not color temperature
    void takeVersion(const QByteArray &msg);
    void modelFound();           // or it does not tell: asks for all values
    bool modelKnown() const { return m_versionTries < 0 || m_versionTries > 2; }  // or it does not tell
    void sendProbe();
    void probeAnswered(bool supported);
    void sendInquiry(Inquiry q);
    void sendRaw(quint16 payloadType, const QByteArray &payload);
    void onReadyRead();
    void handleMessage(const QByteArray &msg, qint64 seq = -1);  // seq: from the UDP header, -1 = none
    void pumpInquiries();
    void ask(Inquiry q);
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
    // Probing a channel: nothing else is asked meanwhile, so the next answer belongs to it.
    int m_probe = -1;
    QByteArray m_probeBody;           // the command under test, empty = only ask for the value
    qint64 m_probeSeq = -1;
    int m_probeTries = 0;             // 0 = the command is not sent yet
    bool m_probeAcked = false;
    int m_wbCode = -1;                // last reported white balance code
    Make m_make = Make::Other;
    double m_panUnit = 1.0, m_focusUnit = 1.0;  // camera units per unit of FluidHead
    int m_panDigits = 4, m_tiltDigits = 4;      // as in its last answer
    int m_autos[3] = {-1, -1, -1};    // SonyFilm: automatic iris, gain, shutter; -1 = not known
    QTimer *m_probeTimer = nullptr;
    // Commands that set a value or a mode: one at a time, the next one after the camera has finished,
    // and no inquiry meanwhile. A newer value replaces one that still waits. The VISCA service of an
    // FMK20SDI stopped for good when exposure commands and inquiries came without a pause.
    void queueValue(const QByteArray &body);
    void pumpValues();
    void valueDone();
    QVector<QByteArray> m_values;
    bool m_valueBusy = false;
    QHash<QByteArray, double> m_setAt;  // when a value was last set
    QByteArray m_valueKey;            // what the last one set
    qint64 m_valueSeq = -1;
    bool m_valueTurn = false;         // an inquiry was the last one sent
    double m_valueNext = 0.0;         // not before this time
    QTimer *m_valueTimer = nullptr;   // no answer, or the pause before the next one
    bool m_focusDriven = false;       // a focus speed command is running
    int m_errorCount = 0;
    double m_lastErrorLog = -10.0;
};

} // namespace fh
