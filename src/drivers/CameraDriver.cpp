#include "drivers/CameraDriver.h"

#include <QElapsedTimer>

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

void CameraDriver::setPoint(int ch, double value)
{
    if (ch == Iris) setIris(int(std::lround(value)));
    else if (isLookChannel(ch)) setLook(ch, channelSnap(ch, value));
}

void CameraDriver::prepareModes(const ChFlags &enabled)
{
    if (enabled[Focus]) setFocusManual(true);
    if (enabled[Iris]) setIrisPriority();
    if (enabled[RGain] || enabled[BGain]) setWhiteBalance(WhiteBalance::Manual);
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

} // namespace fh
