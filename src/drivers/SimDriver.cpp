#include "drivers/SimDriver.h"

#include <QTimer>

#include <algorithm>
#include <cmath>

namespace fh {
namespace {

constexpr double kReplyLatency = 0.020;     // inquiry answer arrives 20 ms later
const ChValues kAccel = {1500.0, 1500.0, 30000.0, 30000.0, 0.0};  // units/s^2

const CameraConfig &trueModel()
{
    static const CameraConfig c = makeDefaultCamera(Protocol::Simulator);
    return c;
}

} // namespace

SimDriver::SimDriver(const CameraConfig &cfg, QObject *parent)
    : CameraDriver(cfg, parent)
{
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(5);
    connect(m_timer, &QTimer::timeout, this, &SimDriver::tick);
    m_pos = {0.0, 0.0, 2000.0, 6000.0, 8.0};
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) m_pos[ch] = lookDefault(ch);
    setWhiteBalanceState(WhiteBalance::Auto);
    setExposureState(Exposure::IrisPriority);
    m_gainMax = 20;
}

double SimDriver::trueSpeed(int ch, int levelIndex) const
{
    const auto &sp = trueModel().cal[ch].speeds;
    if (levelIndex <= 0 || sp.isEmpty()) return 0.0;
    const int k = std::min<int>(levelIndex, sp.size());
    // The real camera does not match the spec sheet (up to +-15 %), but faster levels stay faster.
    return sp[k - 1] * (1.0 + 0.15 * std::sin(0.5 * k + ch));
}

void SimDriver::open()
{
    m_last = nowSec();
    m_clock = m_last;
    m_timer->start();
    setOnline(true);
    for (int ch = 0; ch < kChannelCount; ++ch)
        if (ch != ColorTemp || whiteBalance() == WhiteBalance::Temperature) reportPosition(ch, m_pos[ch], m_clock);
}

void SimDriver::close()
{
    m_timer->stop();
    setOnline(false);
}

void SimDriver::setRealtime(bool on)
{
    m_realtime = on;
    if (on && isOnline()) m_timer->start();
    else m_timer->stop();
}

void SimDriver::later(std::function<void()> f)
{
    m_pending.enqueue({m_clock + m_latency, std::move(f)});
}

void SimDriver::drivePanTilt(int pan, int tilt)
{
    const double vp = pan == 0 ? 0.0 : std::copysign(trueSpeed(Pan, std::abs(pan)), pan);
    const double vt = tilt == 0 ? 0.0 : std::copysign(trueSpeed(Tilt, std::abs(tilt)), tilt);
    later([this, vp, vt] {
        m_goto[Pan] = m_goto[Tilt] = false;
        m_wantVel[Pan] = vp;
        m_wantVel[Tilt] = vt;
    });
}

void SimDriver::driveZoom(int level)
{
    const double v = level == 0 ? 0.0 : std::copysign(trueSpeed(Zoom, std::abs(level)), level);
    later([this, v] {
        m_goto[Zoom] = false;
        m_wantVel[Zoom] = v;
    });
}

void SimDriver::driveFocus(int level)
{
    const double v = level == 0 ? 0.0 : std::copysign(trueSpeed(Focus, std::abs(level)), level);
    later([this, v] {
        m_goto[Focus] = false;
        m_wantVel[Focus] = v;
    });
}

void SimDriver::stopAll()
{
    drivePanTilt(0, 0);
    driveZoom(0);
    driveFocus(0);
}

void SimDriver::gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel)
{
    const double sp = trueSpeed(Pan, std::max(1, panLevel)), st = trueSpeed(Tilt, std::max(1, tiltLevel));
    later([=, this] {
        m_goto[Pan] = m_goto[Tilt] = true;
        m_gotoTarget[Pan] = pan;
        m_gotoTarget[Tilt] = tilt;
        m_gotoSpeed[Pan] = sp;
        m_gotoSpeed[Tilt] = st;
    });
}

void SimDriver::gotoHome()
{
    gotoPanTilt(0.0, 0.0, 12, 12);
}

void SimDriver::gotoZoom(double value)
{
    const double sp = trueSpeed(Zoom, 8);
    later([=, this] {
        m_goto[Zoom] = true;
        m_gotoTarget[Zoom] = value;
        m_gotoSpeed[Zoom] = sp;
    });
}

void SimDriver::gotoFocus(double value)
{
    const double sp = trueSpeed(Focus, 16);
    later([=, this] {
        m_goto[Focus] = true;
        m_gotoTarget[Focus] = value;
        m_gotoSpeed[Focus] = sp;
    });
}

void SimDriver::setIris(int value)
{
    if (m_missing[Iris]) return;
    later([=, this] { m_pos[Iris] = std::clamp(value, 0, 17); });
    reportPosition(Iris, std::clamp(value, 0, 17), m_clock);
}

void SimDriver::probe(int ch)
{
    QTimer::singleShot(10, this, [this, ch] { emit probed(ch, !m_missing[ch]); });
}

void SimDriver::setWhiteBalance(WhiteBalance mode)
{
    setWhiteBalanceState(mode);
    if (mode == WhiteBalance::OnePush) QTimer::singleShot(1000, this, &CameraDriver::onePushFinished);
    if (mode == WhiteBalance::Temperature) requestPosition(ColorTemp);
}

void SimDriver::setLook(int ch, double value)
{
    if (!isLookChannel(ch) || m_missing[ch]) return;
    if ((ch == Gain || ch == Shutter) && exposure() != Exposure::Manual) return;
    if (ch == ColorTemp) setWhiteBalanceState(WhiteBalance::Temperature);
    // Like the real camera: the gains only act in manual white balance.
    if ((ch == RGain || ch == BGain) && whiteBalance() != WhiteBalance::Manual) return;
    later([=, this] { m_pos[ch] = channelSnap(ch, value); });
    reportPosition(ch, channelSnap(ch, value), m_clock);
}

void SimDriver::requestPosition(int ch)
{
    if (m_missing[ch]) return;
    if (ch == ColorTemp && whiteBalance() != WhiteBalance::Temperature) return;
    const int c = ch == Tilt ? Pan : ch;
    for (const auto &r : m_replies)
        if (r.ch == c) return;
    // The camera reads its position halfway through the round trip.
    m_replies.enqueue({m_clock + kReplyLatency * 0.5, m_clock + kReplyLatency, c});
}

void SimDriver::tick()
{
    const double now = nowSec();
    step(now - m_last);
    m_last = now;
}

void SimDriver::step(double dt)
{
    if (dt <= 0) return;
    m_clock += dt;
    while (!m_pending.isEmpty() && m_pending.head().due <= m_clock) m_pending.dequeue().apply();

    const auto &cfg = trueModel();
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (!channelHasSpeed(ch)) continue;
        double want = m_wantVel[ch];
        if (m_goto[ch]) {
            const double d = m_gotoTarget[ch] - m_pos[ch];
            // Slow down in time to stop at the target.
            const double stopSpeed = std::sqrt(2.0 * kAccel[ch] * std::abs(d));
            want = std::copysign(std::min(m_gotoSpeed[ch], stopSpeed), d);
            if (std::abs(d) < 0.5) {
                m_pos[ch] = m_gotoTarget[ch];
                m_vel[ch] = 0.0;
                m_goto[ch] = false;
                m_wantVel[ch] = 0.0;
                continue;
            }
        }
        const double maxDv = kAccel[ch] * dt;
        m_vel[ch] += std::clamp(want - m_vel[ch], -maxDv, maxDv);
        m_pos[ch] += m_vel[ch] * dt;
        if (m_pos[ch] < cfg.rangeMin[ch]) { m_pos[ch] = cfg.rangeMin[ch]; m_vel[ch] = 0.0; }
        if (m_pos[ch] > cfg.rangeMax[ch]) { m_pos[ch] = cfg.rangeMax[ch]; m_vel[ch] = 0.0; }
    }

    for (auto &r : m_replies) {
        if (!r.sampled && r.sampleDue <= m_clock) {
            r.sampled = true;
            r.pan = m_pos[Pan];
            r.tilt = m_pos[Tilt];
            r.value = m_pos[r.ch];
        }
    }
    while (!m_replies.isEmpty() && m_replies.head().replyDue <= m_clock) {
        const Reply r = m_replies.dequeue();
        const double t = m_clock - kReplyLatency * 0.5;
        m_rtt = kReplyLatency;
        // Read before a value set meanwhile arrived: it would bring the old one back.
        if (r.ch >= Iris && hasValue(r.ch) && r.sampleDue < valueTime(r.ch) + m_latency) continue;
        if (r.ch == Pan) {
            reportPosition(Pan, std::round(r.pan), t);
            reportPosition(Tilt, std::round(r.tilt), t);
        } else if (r.ch != ColorTemp || whiteBalance() == WhiteBalance::Temperature) {
            reportPosition(r.ch, std::round(r.value), t);
        }
    }
}

} // namespace fh
