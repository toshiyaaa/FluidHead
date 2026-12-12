#include "core/SpeedQuantizer.h"

#include <cmath>

namespace fh {

double SpeedQuantizer::speedOf(int signedIndex, const ChannelCalibration &cal)
{
    if (signedIndex == 0 || cal.speeds.isEmpty()) return 0.0;
    const int k = std::min<int>(std::abs(signedIndex), cal.speeds.size());
    const double s = cal.speeds[k - 1];
    return signedIndex > 0 ? s : -s;
}

int SpeedQuantizer::pick(double wanted, const ChannelCalibration &cal)
{
    const int n = cal.speeds.size();
    if (n == 0) return 0;
    const double a = std::abs(wanted);
    const int sign = wanted >= 0 ? 1 : -1;

    // Levels with "stop" as level 0: 0, speeds[0], speeds[1], ...
    auto levelSpeed = [&](int k) { return k == 0 ? 0.0 : cal.speeds[k - 1]; };
    if (a >= levelSpeed(n)) {
        m_acc = 0.0;
        return sign * n;
    }
    int lo = 0;
    while (lo + 1 <= n && levelSpeed(lo + 1) <= a) ++lo;
    const int hi = lo + 1;
    const double span = levelSpeed(hi) - levelSpeed(lo);
    const double frac = span > 0 ? (a - levelSpeed(lo)) / span : 0.0;

    if (!m_dither) return sign * (frac >= 0.5 ? hi : lo);

    // Error diffusion: the share of time spent on the upper level equals frac.
    m_acc += frac;
    if (m_acc >= 1.0) {
        m_acc -= 1.0;
        return sign * hi;
    }
    return sign * lo;
}

} // namespace fh
