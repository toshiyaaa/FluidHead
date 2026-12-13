#include "core/Executor.h"
#include "core/Lang.h"

#include "drivers/CameraDriver.h"

#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

namespace fh {
namespace {

// Close enough to the start/end point (camera units).
const ChValues kTolerance = {4.0, 4.0, 40.0, 10.0, 0.5};
// Inside this error and with no planned motion, the channel stays still.
const ChValues kDeadband = {1.0, 1.0, 10.0, 10.0, 0.0};
constexpr double kCueTimeout = 20.0;
constexpr double kSettleTimeout = 3.0;
constexpr double kSettleTimeoutLens = 10.0;  // zoom first, then focus
// VISCA cameras queue only a few commands: spread value changes over the ticks so that
// the pan / tilt / zoom speed commands never wait behind them.
constexpr int kPointsPerTick = 2;
// Following the mouse: how fast an error is corrected (1/s), and the time to reach full speed.
// The gain must stay below 1 / time, or the camera cannot brake in time and overshoots.
constexpr double kFollowGain = 3.0;
constexpr double kFollowAccel = 0.3;
constexpr double kResend = 0.5;   // repeat a running speed command (in case a UDP packet was lost)

int fastLevel(const ChannelCalibration &c) { return std::max(1, int(c.speeds.size() * 2 / 3)); }

} // namespace

// ---------------------------------------------------------------- PositionPredictor

void PositionPredictor::reset(double pos, double t)
{
    m_pos = pos;
    m_lastT = t;
    m_cmdVel = 0.0;
    m_valid = true;
    m_pendingVel.clear();
    m_hist.clear();
    m_hist.emplace_back(t, pos);
}

void PositionPredictor::setCommandSpeed(double v, double now, double latency)
{
    const double due = now + latency;
    while (!m_pendingVel.empty() && m_pendingVel.back().first >= due) m_pendingVel.pop_back();
    const double last = m_pendingVel.empty() ? m_cmdVel : m_pendingVel.back().second;
    if (last != v) m_pendingVel.emplace_back(due, v);
}

void PositionPredictor::advance(double t)
{
    if (!m_valid || t <= m_lastT) return;
    while (!m_pendingVel.empty() && m_pendingVel.front().first <= t) {
        const auto [when, v] = m_pendingVel.front();
        m_pendingVel.pop_front();
        if (when > m_lastT) {
            m_pos += m_cmdVel * (when - m_lastT);
            m_lastT = when;
        }
        m_cmdVel = v;
    }
    m_pos += m_cmdVel * (t - m_lastT);
    m_lastT = t;
    m_hist.emplace_back(t, m_pos);
    while (m_hist.size() > 2 && m_hist.front().first < t - 2.0) m_hist.pop_front();
}

double PositionPredictor::positionAt(double t) const
{
    double pos = m_pos, last = m_lastT, vel = m_cmdVel;
    for (const auto &[when, v] : m_pendingVel) {
        if (when >= t) break;
        if (when > last) {
            pos += vel * (when - last);
            last = when;
        }
        vel = v;
    }
    return t > last ? pos + vel * (t - last) : pos;
}

void PositionPredictor::measured(double value, double t)
{
    if (!m_valid) {
        reset(value, t);
        return;
    }
    // What we predicted for the moment the camera took the sample.
    double predAtT = m_hist.front().second;
    for (size_t i = 1; i < m_hist.size(); ++i) {
        if (m_hist[i].first >= t) {
            const auto &a = m_hist[i - 1], &b = m_hist[i];
            const double f = b.first > a.first ? (t - a.first) / (b.first - a.first) : 1.0;
            predAtT = a.second + (b.second - a.second) * std::clamp(f, 0.0, 1.0);
            break;
        }
        predAtT = m_hist[i].second;
    }
    const double corr = (value - predAtT) * 0.7;
    m_pos += corr;
    for (auto &h : m_hist) h.second += corr;
}

// ---------------------------------------------------------------- Executor

Executor::Executor(QObject *parent)
    : QObject(parent)
{
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &Executor::onTick);
}

void Executor::setDriver(const QString &cameraId, CameraDriver *driver)
{
    if (m_drivers.value(cameraId) == driver) return;
    m_drivers.insert(cameraId, driver);
    connect(driver, &CameraDriver::positionReceived, this,
            [this, driver](int ch, double v, double t) { onPosition(driver, ch, v, t); });
}

void Executor::removeDriver(const QString &cameraId)
{
    if (auto d = m_drivers.take(cameraId)) disconnect(d, nullptr, this, nullptr);
}

void Executor::setState(State s)
{
    if (m_state == s) return;
    m_state = s;
    emit stateChanged(s);
}

bool Executor::prepare(const Shot &shot, bool hints)
{
    m_shot = shot;
    m_runners.clear();
    for (const auto &tr : shot.tracks) {
        if (tr.keys.isEmpty()) continue;
        CameraDriver *d = m_drivers.value(tr.cameraId);
        if (!d) {
            emit message(L("A camera used in \"%1\" was not found", "「%1」のカメラが見つかりません").arg(shot.name));
            continue;
        }
        if (!d->isOnline()) {
            emit message(L("%1 is not connected, so it will not move in this preset", "%1 につながっていないので、このプリセットでは動かしません").arg(d->config().name));
            continue;
        }
        Runner r;
        r.drv = d;
        r.steady = d->config().steady();
        r.track = tr.forRun(d->config().unsupported);
        r.sentPoint.fill(std::numeric_limits<double>::quiet_NaN());
        r.oneLens = r.track.enabled[Zoom] && r.track.enabled[Focus] && d->config().cal[Focus].byPosition > 0;
        bool both = false;
        for (int s = 0; s < tr.segs.size(); ++s) both = both || (tr.peakSpeed(s, Zoom) > 0 && tr.peakSpeed(s, Focus) > 0);
        if (hints && r.oneLens && both)
            emit message(L("%1 cannot zoom and focus at the same time. It keeps the picture in focus while zooming; the focus of the points follows when the zoom stops",
                           "%1 はズームとフォーカスを同時に動かせません。ズーム中はカメラがピントを保ち、点のフォーカスはズームが止まってから合わせます").arg(d->config().name));
        for (auto &q : r.quant) q.setDither(m_opt.dither);
        m_runners.push_back(r);
    }
    if (m_runners.isEmpty()) {
        emit message(L("There is no camera to move", "動かせるカメラがありません"));
        return false;
    }
    return true;
}

void Executor::cue(const Shot &shot)
{
    stop();
    if (!prepare(shot)) return;
    m_autoStart = false;
    sendCue();
}

void Executor::sendSteady(Runner &r, const ChValues &v, double seconds)
{
    CameraDriver *d = r.drv;
    const auto &en = r.track.enabled;
    const auto level = [&](int ch) { return d->config().steadyLevel(ch, d->value(ch), v[ch], seconds); };
    // Moved out to the edge by the zoom, the frame may be elsewhere than a point that leaves pan out says.
    if (en[Zoom]) d->gotoZoomAt(v[Zoom], level(Zoom));
    if (en[Pan] || en[Tilt]) d->gotoPanTilt(en[Pan] ? v[Pan] : d->value(Pan), en[Tilt] ? v[Tilt] : d->value(Tilt), level(Pan), level(Tilt));
}

void Executor::holdAtStart(const Shot &shot)
{
    stop();
    if (!prepare(shot, false)) return;
    m_phaseStart = nowSec();
    setState(State::Ready);
    m_timer->start(m_opt.tickMs);
}

void Executor::take(const Shot &shot)
{
    if (m_state == State::Cueing && isCurrent(shot)) {
        // Already on the way to the start points: go on from there without stopping first.
        if (m_autoStart || !prepare(shot)) return;
        m_autoStart = true;
        sendCue();
        return;
    }
    if (m_state == State::Ready && isCurrent(shot)) {
        // Already at the start points: use the shot as edited since the cue.
        if (!prepare(shot)) return;
        m_autoStart = true;
        if (!atTargets(kTolerance, 0.0)) return sendCue();  // moved by hand, or the point was changed
        for (auto &r : m_runners) r.drv->prepareModes(r.track.enabled, r.track.exposure, r.track.whiteBalance);
        m_phaseStart = nowSec();
        setState(State::Cueing);  // one tick of position check, then starts
        if (!m_timer->isActive()) m_timer->start(m_opt.tickMs);
        return;
    }
    stop();
    if (!prepare(shot)) return;
    m_autoStart = true;
    sendCue();
}

void Executor::sendCue()
{
    for (auto &r : m_runners) {
        CameraDriver *d = r.drv;
        const ChValues v = r.track.valuesAt(0.0);
        const auto &en = r.track.enabled;
        const auto &cal = d->config().cal;
        d->prepareModes(en, r.track.exposure, r.track.whiteBalance);
        if (en[Pan] || en[Tilt]) {
            d->gotoPanTilt(en[Pan] ? v[Pan] : d->value(Pan), en[Tilt] ? v[Tilt] : d->value(Tilt),
                           fastLevel(cal[Pan]), fastLevel(cal[Tilt]));
        }
        if (en[Zoom]) d->gotoZoom(v[Zoom]);
        r.focusSent = false;
        r.zoomStill = 0;
        sendFocus(r, v);
        sendPoints(r, v, kPointsPerTick);  // the rest follows in tickWaiting()
    }
    m_phaseStart = nowSec();
    setState(State::Cueing);
    m_timer->start(m_opt.tickMs);
}

void Executor::sendFocus(Runner &r, const ChValues &v)
{
    if (!r.track.enabled[Focus] || r.focusSent) return;
    if (r.oneLens) {
        const double z = r.drv->value(Zoom);
        r.zoomStill = std::abs(z - v[Zoom]) <= kTolerance[Zoom] && z == r.zoomSeen ? r.zoomStill + 1 : 0;
        r.zoomSeen = z;
        if (r.zoomStill < 5) return;
    }
    r.drv->gotoFocus(v[Focus]);
    r.focusSent = true;
}

bool Executor::sendPoints(Runner &r, const ChValues &v, int limit)
{
    constexpr int count = kChannelCount - Iris;
    const int first = r.nextPoint;
    for (int i = 0; i < count; ++i) {
        const int ch = Iris + (first - Iris + i) % count;
        if (!r.track.enabled[ch] || !std::isfinite(v[ch])) continue;
        const double x = channelSnap(ch, v[ch]);
        if (x == r.sentPoint[ch]) continue;
        if (limit <= 0) return false;
        r.drv->setPoint(ch, x);
        r.sentPoint[ch] = x;
        r.nextPoint = Iris + (ch - Iris + 1) % count;
        --limit;
    }
    return true;
}

void Executor::releaseChannel(CameraDriver *driver, int ch)
{
    if (m_state != State::Running || channelHasSpeed(ch)) return;
    for (auto &r : m_runners)
        if (r.drv == driver) r.track.enabled[ch] = false;
}

void Executor::stop()
{
    const bool wasMoving = m_state == State::Running || m_state == State::Cueing || m_state == State::Settling ||
                           m_state == State::Following;
    for (auto &r : m_runners)
        if (r.drv && wasMoving) r.drv->stopAll();
    m_timer->stop();
    m_autoStart = false;
    setState(State::Idle);
}

bool Executor::atTargets(const ChValues &tol, double t) const
{
    for (const auto &r : m_runners) {
        if (!r.drv) continue;
        const ChValues v = r.track.valuesAt(t);
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!r.track.enabled[ch] || isLookChannel(ch)) continue;  // look values need no travel time
            // Only trust a report taken after this phase began.
            if (!r.drv->hasValue(ch) || r.drv->valueTime(ch) < m_phaseStart + 0.05) return false;
            if (std::abs(r.drv->value(ch) - v[ch]) > tol[ch]) return false;
        }
    }
    return true;
}

void Executor::onPosition(CameraDriver *drv, int ch, double value, double sampleTime)
{
    if (m_state != State::Running && m_state != State::Following) return;
    for (auto &r : m_runners)
        if (r.drv == drv) r.pred[ch].measured(value, sampleTime);
}

void Executor::onTick()
{
    const double now = nowSec();
    switch (m_state) {
    case State::Running: {
        for (auto &r : m_runners)
            for (auto &p : r.pred) p.advance(now);
        const double t = now - m_startWall;  // a little below 0 at first, see tickWaiting()
        m_time = std::max(0.0, t);
        emit timeChanged(m_time);
        if (t >= m_shot.duration()) {
            finishRun();
            return;
        }
        tickRunning(t, now);
        break;
    }
    case State::Cueing:
    case State::Ready:
    case State::Settling:
        tickWaiting(now);
        break;
    case State::Following:
        tickFollowing(now);
        break;
    case State::Idle:
        break;
    }
}

void Executor::tickWaiting(double now)
{
    bool allSent = true;
    for (auto &r : m_runners) {
        if (!r.drv) continue;
        const ChValues v = r.track.valuesAt(m_state == State::Settling ? m_shot.duration() : 0.0);
        allSent = sendPoints(r, v, kPointsPerTick) && allSent;
        if (m_state != State::Ready) {
            sendFocus(r, v);
            allSent = allSent && (r.focusSent || !r.track.enabled[Focus]);
        }
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (r.track.enabled[ch] && !isLookChannel(ch)) r.drv->requestPosition(ch);
    }
    const double elapsed = now - m_phaseStart;
    const bool lens = std::any_of(m_runners.cbegin(), m_runners.cend(), [](const Runner &r) { return r.oneLens; });
    if (m_state == State::Cueing) {
        const bool ok = allSent && atTargets(kTolerance, 0.0);
        if (!ok && elapsed < kCueTimeout) return;
        if (!ok) emit message(L("A camera did not reach its start position (timed out)", "スタート位置に届かないカメラがあります（時間切れ）"));
        if (!m_autoStart) {
            setState(State::Ready);
            return;
        }
        // Start the move: predictors begin at the reported positions.
        for (auto &r : m_runners) {
            for (int ch = 0; ch < kChannelCount; ++ch) {
                r.pred[ch].reset(r.drv && r.drv->hasValue(ch) ? r.drv->value(ch) : r.track.keys.first().v[ch], now);
                r.quant[ch].reset();
            }
            r.sentPan = r.sentTilt = r.sentZoom = r.sentFocus = 0;
            r.maxErr.fill(0.0);
            r.integ.fill(0.0);
        }
        m_autoStart = false;
        // The slowest camera to answer gets its first command right now, the others later, so that
        // all of them start to move together at 0.
        double lead = 0.0;
        for (const auto &r : m_runners)
            for (int ch = 0; r.drv && ch < Iris; ++ch)
                if (r.track.enabled[ch]) {
                    const auto &c = r.drv->config().cal[ch];
                    lead = std::max(lead, c.byPosition > 0 ? m_opt.positionLag : delayOf(c));
                }
        m_startWall = now + lead;
        m_time = 0.0;
        setState(State::Running);
        tickRunning(-lead, now);
    } else if (m_state == State::Settling) {
        if ((allSent && atTargets(kTolerance, m_shot.duration())) || elapsed > (lens ? kSettleTimeoutLens : kSettleTimeout)) {
            m_timer->stop();
            setState(State::Idle);
            emit finished();
        }
    }
}

void Executor::tickRunning(double t, double now)
{
    for (auto &r : m_runners) {
        CameraDriver *d = r.drv;
        if (!d) continue;
        const auto &cal = d->config().cal;
        ChValues pos, vel;
        r.track.sample(t, pos, vel);
        if (r.steady) {
            const double ahead = t + delayOf(cal[Pan]);
            const int seg = r.track.segmentAt(ahead);
            if (seg >= 0 && seg != r.steadySeg) {
                const Keyframe &to = r.track.keys[seg + 1];
                sendSteady(r, to.v, to.t - ahead);
                r.steadySeg = seg;
            }
            sendPoints(r, pos, kPointsPerTick);
            for (int ch : {Pan, Zoom}) d->requestPosition(ch);
            continue;
        }

        std::array<int, kChannelCount> idx{};
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!r.track.enabled[ch] || !channelHasSpeed(ch) || cal[ch].speeds.isEmpty() || cal[ch].byPosition > 0) continue;
            r.maxErr[ch] = std::max(r.maxErr[ch], std::abs(pos[ch] - r.pred[ch].position()));
            // Compare where the camera will be when this command takes effect with where it should be then.
            const double ahead = delayOf(cal[ch]);
            ChValues posAhead, velAhead;
            r.track.sample(t + ahead, posAhead, velAhead);
            const double err = posAhead[ch] - r.pred[ch].positionAt(now + ahead);
            const double vmax = cal[ch].speeds.last();
            const double dt = m_opt.tickMs * 1e-3;
            double want = velAhead[ch] + m_opt.gain * err + r.integ[ch];
            if (std::abs(want) < vmax)  // no wind-up while the camera is at its limit
                r.integ[ch] = std::clamp(r.integ[ch] + m_opt.integral * err * dt, -0.3 * vmax, 0.3 * vmax);
            want = std::clamp(want, -vmax, vmax);
            if (std::abs(velAhead[ch]) < 1e-6 && std::abs(err) < kDeadband[ch]) want = 0.0;
            idx[ch] = r.quant[ch].pick(want, cal[ch]);
            r.pred[ch].setCommandSpeed(SpeedQuantizer::speedOf(idx[ch], cal[ch]), now, ahead);
        }

        sendSpeeds(r, idx, now);
        if (r.track.enabled[Focus] && cal[Focus].byPosition > 0) {
            ChValues later, laterVel;
            r.track.sample(t + 0.3, later, laterVel);
            const bool zooming = r.oneLens && (idx[Zoom] != 0 || std::abs(vel[Zoom]) > 1e-6 || std::abs(laterVel[Zoom]) > 1e-6);
            if (zooming) {
                r.sentFocusPos = std::numeric_limits<double>::quiet_NaN();
            } else if (now - r.lastFocusSend >= m_opt.positionEvery - 0.005) {
                const double f = std::round(r.track.valuesAt(t + m_opt.positionLag)[Focus]);
                if (f != r.sentFocusPos) d->gotoFocus(f);
                r.sentFocusPos = f;
                r.lastFocusSend = now;
            }
        }
        sendPoints(r, pos, kPointsPerTick);
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (r.track.enabled[ch] && channelHasSpeed(ch)) d->requestPosition(ch);
    }
}

void Executor::sendSpeeds(Runner &r, const std::array<int, kChannelCount> &idx, double now)
{
    CameraDriver *d = r.drv;
    const auto &en = r.track.enabled;
    if (en[Pan] || en[Tilt]) {
        const bool changed = idx[Pan] != r.sentPan || idx[Tilt] != r.sentTilt;
        const bool moving = idx[Pan] != 0 || idx[Tilt] != 0;
        if (changed || (moving && now - r.lastPtSend > kResend)) {
            d->drivePanTilt(idx[Pan], idx[Tilt]);
            r.sentPan = idx[Pan];
            r.sentTilt = idx[Tilt];
            r.lastPtSend = now;
        }
    }
    if (en[Zoom] && (idx[Zoom] != r.sentZoom || (idx[Zoom] != 0 && now - r.lastZoomSend > kResend))) {
        d->driveZoom(idx[Zoom]);
        r.sentZoom = idx[Zoom];
        r.lastZoomSend = now;
    }
    if (en[Focus] && d->config().cal[Focus].byPosition <= 0 &&
        (idx[Focus] != r.sentFocus || (idx[Focus] != 0 && now - r.lastFocusSend > kResend))) {
        d->driveFocus(idx[Focus]);
        r.sentFocus = idx[Focus];
        r.lastFocusSend = now;
    }
}

// ---------------------------------------------------------------- following the timeline

bool Executor::followStart(const Shot &shot, double t)
{
    if (m_state == State::Following && m_shot.id == shot.id) {  // touched again while still moving
        m_followHeld = true;
        followTo(t);
        return true;
    }
    if (m_state != State::Idle && m_state != State::Ready) return false;
    stop();
    if (!prepare(shot, false)) return false;
    const double now = nowSec();
    m_followT = std::clamp(t, 0.0, m_shot.duration());
    m_followSince = now;
    m_followHeld = true;
    m_follow = Follow::Moving;
    for (auto &r : m_runners) {
        r.drv->prepareModes(r.track.enabled, r.track.exposure, r.track.whiteBalance);
        // A channel that has not reported yet counts as arrived, so it does not move blindly.
        const ChValues target = r.track.valuesAt(m_followT);
        for (int ch = 0; ch < kChannelCount; ++ch) r.pred[ch].reset(r.drv->hasValue(ch) ? r.drv->value(ch) : target[ch], now);
    }
    setState(State::Following);
    m_timer->start(m_opt.tickMs);
    return true;
}

void Executor::followTo(double t)
{
    if (m_state != State::Following) return;
    t = std::clamp(t, 0.0, m_shot.duration());
    if (t == m_followT) return;
    m_followT = t;
    m_followSince = nowSec();
    if (m_follow == Follow::Moving) return;
    m_follow = Follow::Moving;
    for (auto &r : m_runners) {
        r.speed.fill(0.0);
        r.sentFocusPos = std::numeric_limits<double>::quiet_NaN();
        for (auto &q : r.quant) q.reset();
    }
}

void Executor::followEnd()
{
    m_followHeld = false;  // the next tick notices
}

void Executor::tickFollowing(double now)
{
    for (auto &r : m_runners)
        for (auto &p : r.pred) p.advance(now);

    if (m_follow != Follow::Moving) {
        bool allSent = true;
        for (auto &r : m_runners) {
            if (!r.drv) continue;
            const ChValues v = r.track.valuesAt(m_followT);
            allSent = sendPoints(r, v, kPointsPerTick) && allSent;
            sendFocus(r, v);
            allSent = allSent && (r.focusSent || !r.track.enabled[Focus]);
            for (int ch = 0; ch < kChannelCount; ++ch)
                if (r.track.enabled[ch] && !isLookChannel(ch)) r.drv->requestPosition(ch);
        }
        if (m_follow == Follow::Final) {
            const bool ok = allSent && atTargets(kTolerance, m_followT);
            if (!ok && now - m_phaseStart < kSettleTimeoutLens) return;
            if (!ok) emit message(L("A camera did not reach this position of the timeline (timed out)", "タイムラインの位置に届かないカメラがあります（時間切れ）"));
            m_follow = Follow::There;
        }
        if (m_followHeld) return;
        m_timer->stop();
        setState(State::Idle);
        return;
    }

    const double dt = m_opt.tickMs * 1e-3;
    bool arrived = true;
    for (auto &r : m_runners) {
        CameraDriver *d = r.drv;
        if (!d) continue;
        const auto &cal = d->config().cal;
        const ChValues v = r.track.valuesAt(m_followT);
        if (r.steady) {
            sendSteady(r, v, 0.5);
            for (int ch : {Pan, Tilt, Zoom})
                if (r.track.enabled[ch]) arrived = arrived && std::abs(v[ch] - d->value(ch)) <= kTolerance[ch];
            sendPoints(r, v, kPointsPerTick);
            for (int ch : {Pan, Zoom}) d->requestPosition(ch);
            continue;
        }
        std::array<int, kChannelCount> idx{};
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!r.track.enabled[ch] || !channelHasSpeed(ch) || cal[ch].speeds.isEmpty() || cal[ch].byPosition > 0) continue;
            const double err = v[ch] - r.pred[ch].positionAt(now + delayOf(cal[ch]));
            const double most = cal[ch].speeds[fastLevel(cal[ch]) - 1];
            const double step = most / kFollowAccel * dt;
            const double want = std::abs(err) < kDeadband[ch] ? 0.0 : std::clamp(kFollowGain * err, -most, most);
            r.speed[ch] += std::clamp(want - r.speed[ch], -step, step);
            idx[ch] = r.quant[ch].pick(r.speed[ch], cal[ch]);
            r.pred[ch].setCommandSpeed(SpeedQuantizer::speedOf(idx[ch], cal[ch]), now, delayOf(cal[ch]));
            arrived = arrived && std::abs(err) <= kTolerance[ch] && std::abs(r.speed[ch]) <= 2 * kFollowGain * kTolerance[ch];
        }
        sendSpeeds(r, idx, now);
        if (r.track.enabled[Focus] && cal[Focus].byPosition > 0) {
            // With a shared lens the zoom goes first: a focus command would stop it.
            const bool zooming = r.oneLens && (idx[Zoom] != 0 || std::abs(v[Zoom] - r.pred[Zoom].position()) > kTolerance[Zoom]);
            const double f = std::round(v[Focus]);
            if (zooming) {
                r.sentFocusPos = std::numeric_limits<double>::quiet_NaN();
            } else if (f != r.sentFocusPos && now - r.lastFocusSend >= m_opt.positionEvery - 0.005) {
                d->gotoFocus(f);
                r.sentFocusPos = f;
                r.lastFocusSend = now;
            }
        }
        sendPoints(r, v, kPointsPerTick);
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (r.track.enabled[ch] && channelHasSpeed(ch)) d->requestPosition(ch);
    }
    // Close enough and the mouse rests: the last small step is a slow move to the exact position.
    const double still = now - m_followSince;
    if ((!arrived || still < 0.15) && still < kCueTimeout) return;
    for (auto &r : m_runners) {
        if (!r.drv) continue;
        if (r.steady) continue;
        r.drv->stopAll();
        r.sentPan = r.sentTilt = r.sentZoom = r.sentFocus = 0;
        for (auto &p : r.pred) p.setCommandSpeed(0.0, now, m_opt.lookahead);
        sendFinal(r, r.track.valuesAt(m_followT));
    }
    m_follow = Follow::Final;
    m_phaseStart = now;
}

void Executor::sendFinal(Runner &r, const ChValues &v)
{
    CameraDriver *d = r.drv;
    const auto &en = r.track.enabled;
    // (The last report may be a little old, so the move is always sent; near the target it is tiny.)
    if (en[Pan] || en[Tilt])
        d->gotoPanTilt(en[Pan] ? v[Pan] : d->value(Pan), en[Tilt] ? v[Tilt] : d->value(Tilt), 3, 3);
    if (en[Zoom]) d->gotoZoom(v[Zoom]);
    r.focusSent = false;
    r.zoomStill = 0;
    sendFocus(r, v);
}

void Executor::finishRun()
{
    for (auto &r : m_runners) {
        CameraDriver *d = r.drv;
        if (!d) continue;
        if (!r.steady || !m_shot.finalSettle) d->stopAll();  // a steady one is on its last steps
        const ChValues v = r.track.valuesAt(m_shot.duration());
        sendPoints(r, v, m_shot.finalSettle ? kPointsPerTick : kChannelCount);  // exactly the end values
        if (!m_shot.finalSettle) continue;
        sendFinal(r, v);  // corrects the small remaining error
    }
    m_time = m_shot.duration();
    emit timeChanged(m_time);
    m_phaseStart = nowSec();
    if (m_shot.finalSettle) {
        setState(State::Settling);
    } else {
        m_timer->stop();
        setState(State::Idle);
        emit finished();
    }
}

double Executor::maxTrackingError(int ch) const
{
    double m = 0.0;
    for (const auto &r : m_runners) m = std::max(m, r.maxErr[ch]);
    return m;
}

} // namespace fh
