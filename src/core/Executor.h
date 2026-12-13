#pragma once
// Runs a shot: moves every camera of the shot to its start point (cue), then follows each
// track's curves by streaming speed commands, correcting with the reported positions.
#include "core/Model.h"
#include "core/SpeedQuantizer.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <deque>
#include <limits>

class QTimer;

namespace fh {

class CameraDriver;

struct ExecutorOptions {
    int tickMs = 30;            // control loop period
    double gain = 4.0;          // position error correction (1/s)
    double integral = 4.0;      // slow correction of a steady speed mismatch (1/s^2)
    double lookahead = 0.05;    // seconds: command latency of a camera whose delay was not measured
    double positionEvery = 0.1; // seconds between two positions of a channel followed by position
    double positionLag = 0.1;   // seconds the camera is behind such a stream
    bool dither = true;         // alternate neighbouring speed levels for in-between speeds
};

// Estimate of a channel's position between two (delayed) camera reports.
class PositionPredictor {
public:
    void reset(double pos, double t);
    void advance(double t);                 // integrates the commanded speed up to t
    void measured(double value, double t);  // corrects with a report sampled at time t
    // The camera starts moving at the new speed `latency` seconds after the command.
    void setCommandSpeed(double v, double now, double latency);
    double position() const { return m_pos; }
    // Predicted position at a future time t, including commands not yet in effect.
    double positionAt(double t) const;
    bool valid() const { return m_valid; }

private:
    double m_pos = 0.0, m_lastT = 0.0, m_cmdVel = 0.0;
    bool m_valid = false;
    std::deque<std::pair<double, double>> m_pendingVel;  // (effective time, speed)
    std::deque<std::pair<double, double>> m_hist;  // (time, predicted position)
};

class Executor : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Cueing, Ready, Running, Settling, Following };
    Q_ENUM(State)

    explicit Executor(QObject *parent = nullptr);

    void setDriver(const QString &cameraId, CameraDriver *driver);
    void removeDriver(const QString &cameraId);
    void setOptions(const ExecutorOptions &o) { m_opt = o; }

    // Moves all cameras of the shot to their start points.
    void cue(const Shot &shot);
    // The cameras are at the start points already (after a run backwards): Ready without a move.
    void holdAtStart(const Shot &shot);
    // Runs the shot. If the cameras are not at the start points yet, cues first and starts when ready.
    void take(const Shot &shot);
    // take() was called and the cameras are still on their way to the start points.
    bool startsWhenReady() const { return m_state == State::Cueing && m_autoStart; }
    // Moves the cameras to where the shot has them at time t, and keeps following when t changes.
    // State Following until the cameras have arrived and followEnd() was called.
    // False if another move is going on, or no camera can move.
    bool followStart(const Shot &shot, double t);
    void followTo(double t);   // ignored unless following
    void followEnd();
    void stop();
    // The user took over a channel set by value (iris, picture): the running shot leaves it alone
    // from now on. Used while recording automation.
    void releaseChannel(CameraDriver *driver, int ch);

    State state() const { return m_state; }
    double time() const { return m_time; }
    QString shotId() const { return m_shot.id; }
    // The shot runs (or ran) from its end to its start, see Shot::reversed().
    bool backwards() const { return m_shot.backwards; }
    // Where the move is on the timeline of the shot as the user made it.
    double shotTime() const { return m_shot.backwards ? m_shot.duration() - m_time : m_time; }

    // Largest remaining distance to the target over all running cameras (diagnostics / tests).
    double maxTrackingError(int ch) const;

signals:
    void stateChanged(fh::Executor::State state);
    void timeChanged(double t);
    void message(const QString &text);
    void finished();

private:
    struct Runner {
        QPointer<CameraDriver> drv;
        CameraTrack track;
        std::array<SpeedQuantizer, kChannelCount> quant;
        std::array<PositionPredictor, kChannelCount> pred;
        int sentPan = 0, sentTilt = 0, sentZoom = 0, sentFocus = 0;
        double lastPtSend = -1, lastZoomSend = -1, lastFocusSend = -1;
        bool steady = false;       // a camera of few speeds: the driver makes each move at one of them
        int steadySeg = -1;        // the segment it was sent on
        bool oneLens = false;      // zoom and focus cannot move together: focus waits for the zoom
        bool focusSent = false;    // cue / end: the focus move was sent
        double zoomSeen = -1e9;
        int zoomStill = 0;
        double sentFocusPos = std::numeric_limits<double>::quiet_NaN();
        ChValues sentPoint;        // last value sent to the channels set by value (NaN = none)
        int nextPoint = Iris;      // whose turn it is (see sendPoints)
        ChValues maxErr{};
        ChValues integ{};
        ChValues speed{};          // following: wanted speed, changed with a limited acceleration
    };

    bool prepare(const Shot &shot, bool hints = true);
    bool isCurrent(const Shot &shot) const { return m_shot.id == shot.id && m_shot.backwards == shot.backwards; }
    double delayOf(const ChannelCalibration &c) const { return c.delay > 0 ? c.delay : m_opt.lookahead; }
    void sendCue();
    // Sends a steady camera to the values v, as slowly as `seconds` allow.
    static void sendSteady(Runner &r, const ChValues &v, double seconds);
    // Sends the changed values of iris and the look channels, at most `limit` commands.
    // True when nothing is left to send.
    static bool sendPoints(Runner &r, const ChValues &v, int limit);
    // Cue / end: sends the focus move, with a shared lens only once the zoom has arrived.
    static void sendFocus(Runner &r, const ChValues &v);
    // Slow absolute moves to the exact values, at the end of a move.
    void sendFinal(Runner &r, const ChValues &v);
    // Sends the speed steps that changed (repeats a running one now and then).
    void sendSpeeds(Runner &r, const std::array<int, kChannelCount> &idx, double now);
    void setState(State s);
    void onTick();
    void tickRunning(double t, double now);
    void tickWaiting(double now);
    void tickFollowing(double now);
    void finishRun();
    bool atTargets(const ChValues &tolerance, double t) const;  // t: time in the shot
    void onPosition(CameraDriver *drv, int ch, double value, double sampleTime);

    ExecutorOptions m_opt;
    QHash<QString, QPointer<CameraDriver>> m_drivers;
    QVector<Runner> m_runners;
    Shot m_shot;
    State m_state = State::Idle;
    QTimer *m_timer = nullptr;
    double m_startWall = 0.0;
    double m_phaseStart = 0.0;
    double m_time = 0.0;
    bool m_autoStart = false;
    // Following: the time to be at, when it last changed, and whether followEnd() is still to come.
    double m_followT = 0.0, m_followSince = 0.0;
    bool m_followHeld = false;
    enum class Follow { Moving, Final, There } m_follow = Follow::Moving;
};

} // namespace fh
