#pragma once
// Common interface of every camera protocol. Values are in the camera's own units and
// the sign convention is "positive command = value increases" (calibration fixes inverted axes).
#include "core/Model.h"

#include <QObject>

#include <algorithm>

namespace fh {

// Monotonic time in seconds since the app started.
double nowSec();

class CameraDriver : public QObject {
    Q_OBJECT
public:
    explicit CameraDriver(const CameraConfig &cfg, QObject *parent = nullptr);

    const CameraConfig &config() const { return m_cfg; }
    // The camera's answer to the VISCA version inquiry (see drivers/CameraInfo.h); empty = none yet.
    QByteArray versionAnswer() const { return m_versionAnswer; }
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
    // At a speed level, for the cameras that have one for it.
    virtual void gotoZoomAt(double value, int level) { Q_UNUSED(level) gotoZoom(value); }
    virtual void gotoFocus(double value) = 0;
    virtual void setIris(int value) = 0;
    virtual void setFocusManual(bool manual) = 0;
    bool focusIsManual() const { return m_focusManual; }  // as we set it; false until then
    virtual void setExposure(Exposure mode) = 0;
    virtual void requestExposure() = 0;
    Exposure exposure() const { return m_exposure; }  // as the camera last told, or as we set it

    // Picture. setLook(ColorTemp) also switches the white balance to that temperature;
    // R / B gain need WhiteBalance::Manual.
    virtual void setWhiteBalance(WhiteBalance mode) = 0;  // OnePush also starts the measurement
    virtual void setLook(int ch, double value) = 0;
    WhiteBalance whiteBalance() const { return m_wb; }

    // Whether the camera takes commands for a channel: for pan to focus it has to tell the position,
    // the others are set to the value they have already (a channel that cannot be read, like the
    // gain of the FMK20SDI, to its neutral value). Answers with probed(). One at a time.
    virtual void probe(int ch) = 0;

    // Iris or a look channel.
    void setPoint(int ch, double value);
    // Switches focus, exposure and white balance to the modes the enabled channels need.
    // `exposure` and `wb`: the modes the move was stored in; Unknown = derived from the channels.
    void prepareModes(const ChFlags &enabled, Exposure exposure = Exposure::Unknown, WhiteBalance wb = WhiteBalance::Unknown);

    // Asks for the current value; the answer arrives as positionReceived().
    virtual void requestPosition(int ch) = 0;

    bool hasValue(int ch) const { return m_have[ch]; }
    double value(int ch) const { return m_value[ch]; }
    double valueTime(int ch) const { return m_time[ch]; }
    // Round-trip time of the last answered inquiry (seconds).
    double lastRtt() const { return m_rtt; }
    // Lowest and highest value of a channel set by value.
    // FMK20SDI: 2400-7100 K, saturation 60-200 % (manual V3.2); the others were tried on the camera,
    // which refuses larger values.
    virtual double pointMin(int ch) const { return ch == ColorTemp ? 2400.0 : ch == Saturation ? 60.0 : 0.0; }
    virtual double pointMax(int ch) const;
    // The value for a channel whose own one is not known.
    virtual double pointDefault(int ch) const { return std::clamp(lookDefault(ch), pointMin(ch), pointMax(ch)); }
    // Fills in what the model tells (see identified()): what it lacks, and for channels that were not
    // calibrated its directions, speeds and ranges. False if there was nothing to change.
    bool suggest(CameraConfig &c) const;
    // True for what this model does not have, as far as its make and model tell (see identified()).
    virtual bool lacks(int ch) const { Q_UNUSED(ch) return false; }
    // The directions, speeds and ranges as the maker states them.
    virtual void describe(CameraConfig &) const {}
    // Speed levels to measure; a calibration can so give a channel more of them than it had.
    virtual int speedLevels(int ch) const { return int(m_cfg.cal[ch].speeds.size()); }

signals:
    void identified();        // the model is known now: lacks() and the ranges are final
    void positionReceived(int ch, double value, double sampleTime);
    void onlineChanged(bool online);
    void probed(int ch, bool supported);
    void onePushFinished();   // the white balance asked for with WhiteBalance::OnePush is measured
    void message(const QString &text);

protected:
    void reportPosition(int ch, double value, double sampleTime);
    void setOnline(bool online);
    void forget(std::initializer_list<int> channels) { for (int ch : channels) m_have[ch] = false; }
    void setWhiteBalanceState(WhiteBalance mode);
    void setExposureState(Exposure mode) { m_exposure = mode; }
    int protocolLevel(int ch, int signedIndex) const;  // |index| -> protocol speed value
    int direction(int ch, int signedIndex) const;      // +1 / -1 / 0 after inversion

    CameraConfig m_cfg;
    QByteArray m_versionAnswer;
    bool m_focusManual = false;
    double m_rtt = 0.0;
    int m_irisMax = 17;
    int m_gainMax = 15;        // Sony: 0-15

private:
    bool m_online = false;
    WhiteBalance m_wb = WhiteBalance::Unknown;
    Exposure m_exposure = Exposure::Unknown;
    ChFlags m_have{};
    ChValues m_value{};
    ChValues m_time{};
};

} // namespace fh
