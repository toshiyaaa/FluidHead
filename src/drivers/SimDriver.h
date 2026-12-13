#pragma once
// A virtual PTZ camera: speed levels whose real speeds differ from the spec estimate,
// limited acceleration, command and inquiry latency. Used to try moves without hardware
// and by the tests.
#include "drivers/CameraDriver.h"

#include <QQueue>
#include <functional>

class QTimer;

namespace fh {

class SimDriver : public CameraDriver {
    Q_OBJECT
public:
    explicit SimDriver(const CameraConfig &cfg, QObject *parent = nullptr);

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
    void setFocusManual(bool manual) override { m_focusManual = manual; }
    void setExposure(Exposure mode) override { setExposureState(mode); }
    void requestExposure() override {}
    void probe(int ch) override;
    // For the tests: a camera that does not know some channels.
    void setMissing(const ChFlags &missing) { m_missing = missing; }
    void setWhiteBalance(WhiteBalance mode) override;
    void setLook(int ch, double value) override;
    void requestPosition(int ch) override;

    // True physical state (for the tests and the framing preview of the simulator).
    double truePosition(int ch) const { return m_pos[ch]; }
    // Real speed of a protocol level (what calibration should find).
    double trueSpeed(int ch, int levelIndex) const;
    // Steps the physics by dt seconds (the tests drive time themselves).
    void step(double dt);
    void setRealtime(bool on);
    void setLatency(double seconds) { m_latency = seconds; }   // from a command to the movement

private:
    struct Pending {
        double due;
        std::function<void()> apply;
    };
    void later(std::function<void()> f);
    void tick();

    QTimer *m_timer = nullptr;
    double m_last = 0.0;
    double m_clock = 0.0;          // simulated time (follows nowSec() when realtime)
    bool m_realtime = true;
    double m_latency = 0.030;
    ChFlags m_missing{};
    ChValues m_pos{};
    ChValues m_vel{};
    ChValues m_wantVel{};
    ChFlags m_goto{};              // absolute move in progress
    ChValues m_gotoTarget{};
    ChValues m_gotoSpeed{};
    QQueue<Pending> m_pending;
    struct Reply {
        double sampleDue, replyDue;
        int ch;
        bool sampled = false;
        double pan = 0, tilt = 0, value = 0;
    };
    QQueue<Reply> m_replies;
};

} // namespace fh
