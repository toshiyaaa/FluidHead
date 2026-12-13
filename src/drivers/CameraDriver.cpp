#include "drivers/CameraDriver.h"

#include <QElapsedTimer>

#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace fh {

double nowSec()
{
    static QElapsedTimer timer = [] {
        QElapsedTimer t;
        t.start();
        return t;
    }();
    return timer.nsecsElapsed() * 1e-9;
}

CameraDriver::CameraDriver(const CameraConfig &cfg, QObject *parent)
    : QObject(parent), m_cfg(cfg)
{
}

void CameraDriver::reportPosition(int ch, double value, double sampleTime)
{
    m_have[ch] = true;
    m_value[ch] = value;
    m_time[ch] = sampleTime;
    emit positionReceived(ch, value, sampleTime);
}

void CameraDriver::setWhiteBalanceState(WhiteBalance mode)
{
    m_wb = mode;
    // In the other modes there is no fixed color temperature to show or to store in a point.
    if (mode != WhiteBalance::Temperature) m_have[ColorTemp] = false;
}

double CameraDriver::pointMax(int ch) const
{
    switch (ch) {
    case Iris: return m_irisMax;
    case Gain: return m_gainMax;
    case ColorTemp: return 7100.0;
    case Shutter: return 16.0;
    case Brightness:
    case Hue: return 14.0;
    default: return lookMax(ch);
    }
}

void CameraDriver::setPoint(int ch, double value)
{
    if (m_cfg.unsupported[ch]) return;
    if (ch == Iris) setIris(int(std::lround(value)));
    else if (isLookChannel(ch)) setLook(ch, std::clamp(channelSnap(ch, value), pointMin(ch), pointMax(ch)));
}

void CameraDriver::prepareModes(const ChFlags &enabled, Exposure exposure, WhiteBalance wb)
{
    if (enabled[Focus]) setFocusManual(true);
    if (exposure != Exposure::Unknown && exposure != Exposure::Other) {
        if (m_exposure != exposure) setExposure(exposure);
    } else if (enabled[Gain] || enabled[Shutter]) {
        // Gain and shutter need manual exposure; the iris works there as well, so a camera the user
        // has put into manual exposure stays in it.
        if (m_exposure != Exposure::Manual) setExposure(Exposure::Manual);
    } else if (enabled[Iris] && m_exposure != Exposure::Manual) {
        setExposure(Exposure::IrisPriority);
    } else if (enabled[Iris] && enabled[GainLimit]) {
        setExposure(Exposure::IrisPriority);  // the limit has no effect in manual exposure
    }
    if (enabled[RGain] || enabled[BGain]) setWhiteBalance(WhiteBalance::Manual);
    else if (wb == WhiteBalance::Auto && m_wb != WhiteBalance::Auto) setWhiteBalance(WhiteBalance::Auto);
    // One push is left alone: selecting it would measure again, on whatever is in front of the camera.
    // Color temperature: every setLook(ColorTemp) selects its mode by itself.
}

void CameraDriver::setOnline(bool online)
{
    if (m_online == online) return;
    m_online = online;
    emit onlineChanged(online);
}

int CameraDriver::protocolLevel(int ch, int signedIndex) const
{
    const auto &cal = m_cfg.cal[ch];
    const int n = std::max<int>(1, cal.speeds.size());
    const int k = std::clamp(std::abs(signedIndex), 1, n);
    return cal.minLevel + k - 1;
}

int CameraDriver::direction(int ch, int signedIndex) const
{
    if (signedIndex == 0) return 0;
    const int d = signedIndex > 0 ? 1 : -1;
    return m_cfg.cal[ch].inverted ? -d : d;
}

bool CameraDriver::suggest(CameraConfig &c) const
{
    const QJsonObject before = c.toJson();
    CameraConfig d = c;
    describe(d);
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (lacks(ch)) c.unsupported[ch] = true;
        if (!channelHasSpeed(ch) || c.cal[ch].measured) continue;
        c.cal[ch] = d.cal[ch];
        c.rangeMin[ch] = d.rangeMin[ch];
        c.rangeMax[ch] = d.rangeMax[ch];
    }
    return c.toJson() != before;
}

} // namespace fh
