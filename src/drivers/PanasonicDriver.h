#pragma once
// Panasonic cameras that cut their picture out of a larger one (AW-UE4), over HTTP.
//
// Pan, tilt and zoom move the frame within the wide picture. The camera knows three speeds (two for
// the zoom), never tells where the frame is and takes only one absolute position: the middle of the
// wide end. So the driver keeps count of the frame itself (CropModel) and times every move.
// Measured on an AW-UE4 V01.58, 2026-12-13.
#include "drivers/CameraDriver.h"
#include "drivers/PanasonicHttp.h"

#include <QList>

#include <deque>

class QTimer;

namespace fh {

// Where the frame is, from the speeds it was given. Units: the wide picture is 1600 x 900
// (kUnitsPerDegree x its angle of view); zoom 0 = all of it, 1000 = half its width.
class CropModel {
public:
    double pos[3] = {0, 0, 0};   // Pan, Tilt, Zoom
    double vel[3] = {0, 0, 0};
    bool stalled[2] = {};        // ran into the edge: the camera stays there until the next command

    // Commands that take effect at time t.
    void command(double t, double pan, double tilt) { m_due.push_back({t, 0, pan, tilt}); }
    void commandZoom(double t, double v) { m_due.push_back({t, 1, v, 0}); }
    void commandHome(double t) { m_due.push_back({t, 2, 0, 0}); }
    void advance(double t);
    void reset(double t)
    {
        *this = CropModel();
        m_t = t;
    }
    bool pending() const { return !m_due.empty(); }
    double time() const { return m_t; }
    // How far from the middle the frame can be at the present zoom.
    double limit(int ch) const { return pos[2] * edgePerZoom(ch); }
    static double edgePerZoom(int ch) { return ch == 0 ? 0.4 : 0.225; }

private:
    struct Due {
        double t;
        int kind;
        double a, b;
    };
    void run(double dt);
    double m_t = 0.0;
    std::deque<Due> m_due;
};

class PanasonicDriver : public CameraDriver {
    Q_OBJECT
public:
    explicit PanasonicDriver(const CameraConfig &cfg, QObject *parent = nullptr);

    void open() override;
    void close() override;
    void drivePanTilt(int pan, int tilt) override;
    void driveZoom(int level) override;
    void driveFocus(int) override {}
    void stopAll() override;
    void gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel) override;
    void gotoHome() override;
    void gotoZoom(double value) override { gotoZoomAt(value, 2); }
    void gotoZoomAt(double value, int level) override;
    void gotoFocus(double) override {}
    void setIris(int) override {}
    void setFocusManual(bool) override {}
    void setExposure(Exposure mode) override;
    void requestExposure() override {}
    void setWhiteBalance(WhiteBalance mode) override;
    void setLook(int ch, double value) override;
    void probe(int ch) override;
    void requestPosition(int ch) override;
    double pointMin(int ch) const override;
    double pointMax(int ch) const override;

    // False after connecting: nobody knows where the frame is until it was sent home.
    bool positionKnown() const { return m_placed; }
    bool moving() const;

private:
    struct Goal {
        bool on = false;
        double target = 0.0;
        int level = 1;
        int tries = 0;
    };
    enum class Kind { None, PanTilt, Zoom, Home, Value, Poll };

    void tick();
    void decide(double now);
    int aim(int ch, const CropModel &then);
    bool goals() const { return m_goal[0].on || m_goal[1].on || m_goal[2].on; }
    void send();                 // the next request, if none is on its way
    void transmit(Kind kind, const QByteArray &path);
    void finished(int status, const QByteArray &text);
    void failed(Kind kind, int status);
    void setValue(const QByteArray &command);
    void takeState(const QByteArray &text);

    QTimer *m_timer = nullptr;
    PanasonicHttp *m_http = nullptr;
    Kind m_kind = Kind::None;
    double m_sentAt = 0.0, m_nextPoll = 0.0, m_lastMotion = -10.0, m_homeUntil = 0.0;
    int m_failures = 0;
    bool m_open = false, m_told = false, m_wrong = false;

    CropModel m_model;
    bool m_placed = false, m_wantHome = false;
    Goal m_goal[3];
    int m_want[3] = {0, 0, 0};   // signed speed levels
    int m_sent[3] = {0, 0, 0};
    bool m_again = false;        // repeat the pan / tilt command: the frame ran into the edge
    // The fast zoom moves by 50 - 60 a picture, so where it stops is not known better than that.
    // Running into an end settles it.
    double m_doubt = 0.0, m_endSince = 0.0;
    QList<QByteArray> m_values;  // settings on their way, the latest per command
    bool m_hz50 = false;         // the shutter steps depend on it
};

} // namespace fh
