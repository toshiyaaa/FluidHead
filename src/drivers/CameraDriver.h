#pragma once
// Common interface of every camera protocol. Values are in the camera's own units and
// the sign convention is "positive command = value increases" (calibration fixes inverted axes).
#include "core/Model.h"

#include <QObject>

namespace fh {

// Monotonic time in seconds since the app started.
double nowSec();

enum class WhiteBalance {
    Unknown,
    Auto,
    OnePush,      // measured once on a white object, then kept
    Temperature,  // fixed color temperature (Channel::ColorTemp)
    Manual,       // R / B gain (Channel::RGain, BGain)
};

class CameraDriver : public QObject {
    Q_OBJECT
public:
    explicit CameraDriver(const CameraConfig &cfg, QObject *parent = nullptr);

    const CameraConfig &config() const { return m_cfg; }
    void setConfig(const CameraConfig &cfg) { m_cfg = cfg; }

    virtual void open() = 0;
    virtual void close() = 0;
    bool isOnline() const { return m_online; }

    // Speed commands. Signed level index: 0 = stop, +k/-k = calibration level k (1-based).
    virtual void drivePanTilt(int pan, int tilt) = 0;
    virtual void driveZoom(int level) = 0;
    virtual void driveFocus(int level) = 0;
    virtual void stopAll() = 0;

    // Absolute moves. panLevel/tiltLevel are positive level indices (1-based).
    virtual void gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel) = 0;
    // The camera's own home position (pan / tilt; the FMK20SDI zooms out as well).
    virtual void gotoHome() = 0;
    virtual void gotoZoom(double value) = 0;
    virtual void gotoFocus(double value) = 0;
    virtual void setIris(int value) = 0;
    virtual void setFocusManual(bool manual) = 0;
    virtual void setIrisPriority() = 0;

    // Picture. setLook(ColorTemp) also switches the white balance to that temperature;
    // R / B gain need WhiteBalance::Manual.
    virtual void setWhiteBalance(WhiteBalance mode) = 0;  // OnePush also starts the measurement
    virtual void setLook(int ch, double value) = 0;
    WhiteBalance whiteBalance() const { return m_wb; }

    // Iris or a look channel.
    void setPoint(int ch, double value);
    // Switches focus, exposure and white balance to the modes the enabled channels need.
    void prepareModes(const ChFlags &enabled);

    // Asks for the current value; the answer arrives as positionReceived().
    virtual void requestPosition(int ch) = 0;

    bool hasValue(int ch) const { return m_have[ch]; }
    double value(int ch) const { return m_value[ch]; }
    double valueTime(int ch) const { return m_time[ch]; }
    // Round-trip time of the last answered inquiry (seconds).
    double lastRtt() const { return m_rtt; }
    int irisMax() const { return m_irisMax; }

signals:
    void positionReceived(int ch, double value, double sampleTime);
    void onlineChanged(bool online);
    void message(const QString &text);

protected:
    void reportPosition(int ch, double value, double sampleTime);
    void setOnline(bool online);
    void setWhiteBalanceState(WhiteBalance mode);
    int protocolLevel(int ch, int signedIndex) const;  // |index| -> protocol speed value
    int direction(int ch, int signedIndex) const;      // +1 / -1 / 0 after inversion

    CameraConfig m_cfg;
    double m_rtt = 0.0;
    int m_irisMax = 17;

private:
    bool m_online = false;
    WhiteBalance m_wb = WhiteBalance::Unknown;
    ChFlags m_have{};
    ChValues m_value{};
    ChValues m_time{};
};

} // namespace fh
