#pragma once
// Panasonic pan-tilt-zoom cameras (AW-HE and AW-UE series), over HTTP. Written after the interface
// specifications "HD/4K Integrated Camera" (common 1.12, AW-UE20, UE80/50/40/30, UE100, UE150, UE160);
// not tried on a camera yet. The AW-UE4, which cuts its picture out of a larger one, has a driver
// of its own (PanasonicDriver.h).
//
// The models differ in their settings. All of them list what they have in one text (camdata.html),
// so the commands are chosen by what is in there rather than by the name of the model.
#include "drivers/CameraDriver.h"
#include "drivers/PanasonicHttp.h"

#include <QList>
#include <QSet>

class QTimer;

namespace fh {

class PanasonicPtzDriver : public CameraDriver {
    Q_OBJECT
public:
    explicit PanasonicPtzDriver(const CameraConfig &cfg, QObject *parent = nullptr);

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
    void setWhiteBalance(WhiteBalance mode) override;
    void setLook(int ch, double value) override;
    void probe(int ch) override;
    void requestPosition(int ch) override;
    double pointMin(int ch) const override;
    double pointMax(int ch) const override;
    bool lacks(int ch) const override;

    QString model() const { return m_model; }

private:
    // What waits to be sent; a newer command of a kind takes the place of the older one.
    enum class Kind { None, Head, Zoom, Focus, FocusMode, Iris, AskAll, AskHead, AskLens, Value, Poll };
    struct Job {
        Kind kind;
        QByteArray command;   // Value: aw_cam, the others: aw_ptz
    };

    void add(Kind kind, const QByteArray &command, bool first = false);
    void addValue(const QByteArray &command);
    void pump();
    void finished(int status, const QByteArray &text);
    void takeState(const QByteArray &text);
    void takeModel(const QByteArray &text);
    bool has(const char *key) const { return m_keys.contains(key); }
    bool is(const char *part) const { return m_model.contains(QLatin1String(part)); }
    bool small() const { return has("OCG") && has("OSJ:06"); }   // AW-UE20 / HE20: the settings of the AW-UE4
    bool modern() const { return has("OSJ:06") && !has("OCG"); } // AW-UE30 to UE160
    bool he130() const { return is("HE130") || is("HR140") || is("HN130"); }
    double gainSpan() const;
    static QByteArray speed(int signedLevel, int levels);
    void shutterStep(int v);

    QTimer *m_timer = nullptr;
    PanasonicHttp *m_http = nullptr;
    QList<Job> m_jobs;
    Job m_now{Kind::None, {}};
    double m_sentAt = 0.0, m_notBefore = 0.0, m_nextPoll = 0.0, m_lastPoll = -10.0, m_lastMotion = -10.0;
    int m_failures = 0;
    bool m_open = false, m_toldAuth = false, m_toldStandby = false, m_toldSlow = false;

    QString m_model;
    QSet<QByteArray> m_keys;     // the settings it has
    double m_gap = 0.135;        // seconds between two commands
    bool m_askAll = true, m_askLens = true, m_speedGoto = true;  // until it refuses them
    int m_driven[4] = {0, 0, 0, 0};
    int m_gain = 0;              // dB, the last one that was not automatic
    bool m_autoIris = false, m_autoGain = false;
    int m_shutterMode = -1;      // 0 off, 1 step, 2 synchro, 3 automatic
    bool m_onePush = false;      // the white balance memory was measured here, not set by its gains
    bool m_hz50 = false;
};

} // namespace fh
