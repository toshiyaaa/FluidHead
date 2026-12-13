#include "core/Calibrator.h"
#include "core/Lang.h"

#include "drivers/CameraDriver.h"

#include <QTimer>

#include <algorithm>
#include <cmath>
#include <memory>

namespace fh {

Calibrator::Calibrator(CameraDriver *driver, QObject *parent)
    : QObject(parent), m_drv(driver)
{
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
}

Calibrator::~Calibrator()
{
    if (m_running) cancel();
}

void Calibrator::start(const QVector<int> &channels)
{
    if (!m_drv || m_running) return;
    m_original = m_drv->config();
    m_result = m_original;
    // Measure with the raw protocol directions; the inversion is found again.
    CameraConfig raw = m_original;
    for (auto &c : raw.cal) c.inverted = false;
    raw.unsupported.fill(false);  // the camera may have been exchanged or updated
    m_result.unsupported.fill(false);
    m_drv->setConfig(raw);

    m_steps.clear();
    m_summary.clear();
    add([this](Done done) {
        if (m_drv) m_drv->requestExposure();
        done();
    });
    addWait(400);  // answers to earlier commands come in
    for (int ch = 0; ch < kChannelCount; ++ch) addProbe(ch);
    add([this, channels](Done done) {
        QStringList missing;
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (m_result.unsupported[ch]) missing << channelName(ch);
        if (missing.size() == kChannelCount) return fail(L("The camera does not answer", "カメラから返事がありません"));
        m_summary << (missing.isEmpty() ? L("The camera takes all functions", "カメラはすべての機能を受け付けました")
                                        : L("Not supported by this camera, turned off: %1", "このカメラが受け付けないので無効にした機能：%1").arg(missing.join(L(", ", "・"))));
        for (int ch : channels)
            if (!m_result.unsupported[ch]) addChannel(ch);
        m_total = std::max(1, int(m_steps.size()));
        done();
    });
    m_total = m_steps.size();
    m_running = true;
    next();
}

void Calibrator::cancel()
{
    if (!m_running) return;
    m_running = false;
    m_steps.clear();
    m_timeout->stop();
    disconnect(m_waitConn);
    if (m_drv) {
        m_drv->stopAll();
        m_drv->setConfig(m_original);
    }
    emit finished(false, L("Cancelled", "中止しました"));
}

void Calibrator::fail(const QString &why)
{
    if (!m_running) return;
    m_running = false;
    m_steps.clear();
    m_timeout->stop();
    disconnect(m_waitConn);
    if (m_drv) {
        m_drv->stopAll();
        m_drv->setConfig(m_original);
    }
    emit finished(false, why);
}

void Calibrator::next()
{
    if (!m_running) return;
    if (m_steps.isEmpty()) {
        m_running = false;
        if (m_drv) {
            m_drv->stopAll();
            m_drv->setConfig(m_result);
        }
        emit progress(L("Done", "完了"), 1.0);
        emit finished(true, m_summary.join('\n'));
        return;
    }
    Step s = m_steps.dequeue();
    // Run the step from the event loop so long chains do not grow the stack.
    QTimer::singleShot(0, this, [this, s] {
        if (m_running) s([this] { next(); });
    });
}

void Calibrator::addWait(int ms)
{
    add([this, ms](Done done) { QTimer::singleShot(ms, this, done); });
}

void Calibrator::addRead(int ch, double *value, double *time)
{
    add([this, ch, value, time](Done done) {
        if (!m_drv) return fail(L("No camera", "カメラがありません"));
        const double asked = nowSec();
        disconnect(m_waitConn);
        m_waitConn = connect(m_drv, &CameraDriver::positionReceived, this,
                             [this, ch, value, time, asked, done](int c, double v, double t) {
                                 if (c != ch || t < asked) return;
                                 disconnect(m_waitConn);
                                 m_timeout->stop();
                                 *value = v;
                                 *time = t;
                                 done();
                             });
        disconnect(m_timeout, nullptr, this, nullptr);
        connect(m_timeout, &QTimer::timeout, this,
                [this] { fail(L("The camera does not answer position requests", "カメラから位置の返事がありません")); });
        m_timeout->start(1500);
        m_drv->requestPosition(ch);
    });
}

void Calibrator::drive(int ch, int signedIndex)
{
    if (!m_drv) return;
    switch (ch) {
    case Pan: m_drv->drivePanTilt(signedIndex, 0); break;
    case Tilt: m_drv->drivePanTilt(0, signedIndex); break;
    case Zoom: m_drv->driveZoom(signedIndex); break;
    case Focus: m_drv->driveFocus(signedIndex); break;
    default: break;
    }
}

// Absolute move to *target, then waits until the value stops changing near it.
void Calibrator::addGoto(int ch, const double *target)
{
    add([this, ch, target](Done done) {
        if (!m_drv) return fail(L("No camera", "カメラがありません"));
        const auto &cal = m_drv->config().cal;
        switch (ch) {
        case Pan: m_drv->gotoPanTilt(*target, m_drv->value(Tilt), int(cal[Pan].speeds.size()), 1); break;
        case Tilt: m_drv->gotoPanTilt(m_drv->value(Pan), *target, 1, int(cal[Tilt].speeds.size())); break;
        case Zoom: m_drv->gotoZoom(*target); break;
        case Focus: m_drv->gotoFocus(*target); break;
        default: break;
        }
        waitSettled(ch, done);
    });
}

void Calibrator::addSettle(int ch)
{
    add([this, ch](Done done) { waitSettled(ch, done); });
}

// Calls done when the reported value has stopped changing.
void Calibrator::waitSettled(int ch, Done done)
{
    auto state = std::make_shared<std::pair<double, int>>(0.0, 0);  // (last value, stable count)
    const double started = nowSec();
    auto poll = std::make_shared<std::function<void()>>();
    *poll = [this, ch, state, started, done, poll] {
        if (!m_running || !m_drv) return;
        const double asked = nowSec();
        disconnect(m_waitConn);
        m_waitConn = connect(m_drv, &CameraDriver::positionReceived, this,
                             [this, ch, state, started, done, poll, asked](int c, double v, double t) {
                                 if (c != ch || t < asked) return;
                                 disconnect(m_waitConn);
                                 state->second = std::abs(v - state->first) < 1.0 ? state->second + 1 : 0;
                                 state->first = v;
                                 if (state->second >= 3 || nowSec() - started > 10.0) {
                                     *poll = nullptr;  // break the self-reference
                                     done();
                                 } else {
                                     QTimer::singleShot(100, this, *poll);
                                 }
                             });
        m_drv->requestPosition(ch);
    };
    QTimer::singleShot(150, this, *poll);
}

// Sends a drive command and asks for the position again and again: the time until it changes, in
// seconds, is added to *found. The movement is stopped as soon as it is seen.
void Calibrator::addStartDelay(int ch, int signedIndex, std::shared_ptr<QVector<double>> found)
{
    auto still = std::make_shared<double>(0.0);
    auto stillAt = std::make_shared<double>(0.0);
    addRead(ch, still.get(), stillAt.get());
    add([this, ch, signedIndex, found, still, stillAt](Done done) {
        if (!m_drv) return fail(L("No camera", "カメラがありません"));
        const double sent = nowSec();
        *stillAt = sent;
        disconnect(m_waitConn);
        drive(ch, signedIndex);
        m_waitConn = connect(m_drv, &CameraDriver::positionReceived, this, [=, this](int c, double v, double t) {
            if (c != ch || t < sent) return;
            const bool moved = std::abs(v - *still) >= 1.0;
            if (!moved && t - sent < 1.0) {
                *stillAt = t;
                QTimer::singleShot(2, this, [this, ch] { if (m_running && m_drv) m_drv->requestPosition(ch); });
                return;
            }
            disconnect(m_waitConn);
            m_timeout->stop();
            drive(ch, 0);
            if (moved) found->push_back((*stillAt + t) * 0.5 - sent);
            done();
        });
        disconnect(m_timeout, nullptr, this, nullptr);
        connect(m_timeout, &QTimer::timeout, this,
                [this] { fail(L("The camera does not answer position requests", "カメラから位置の返事がありません")); });
        m_timeout->start(2500);
        m_drv->requestPosition(ch);
    });
    addWait(500);
}

void Calibrator::addProbe(int ch)
{
    if (!channelHasSpeed(ch)) {
        // Its present value is what gets written, so read it first. Not every camera tells it.
        add([this, ch](Done done) {
            emit progress(L("Checking the functions of the camera: %1", "カメラが受け付ける機能を確かめています：%1").arg(channelName(ch)), 0.0);
            if (m_drv) m_drv->requestPosition(ch);
            QTimer::singleShot(350, this, done);
        });
    }
    add([this, ch](Done done) {
        if (!m_drv) return fail(L("No camera", "カメラがありません"));
        disconnect(m_waitConn);
        m_waitConn = connect(m_drv, &CameraDriver::probed, this, [this, ch, done](int c, bool supported) {
            if (c != ch) return;
            disconnect(m_waitConn);
            m_timeout->stop();
            m_result.unsupported[ch] = !supported;
            done();
        });
        disconnect(m_timeout, nullptr, this, nullptr);
        connect(m_timeout, &QTimer::timeout, this, [this] { fail(L("The camera does not answer", "カメラから返事がありません")); });
        m_timeout->start(5000);
        m_drv->probe(ch);
    });
}

void Calibrator::addChannel(int ch)
{
    if (!channelHasSpeed(ch) || !m_drv) return;
    const int levels = m_drv->speedLevels(ch);
    if (levels == 0) return;

    // Shared measurement state for the steps of this channel.
    struct Ctx {
        double lo = 0, hi = 0, center = 0;
        double gotoSpeed = 0;
        double v = 0, t = 0, v1 = 0, t1 = 0;
        QVector<double> speeds;
        int votesInverted = 0, votes = 0;
        bool rangeOk = true;
    };
    auto ctx = std::make_shared<Ctx>();
    ctx->speeds.resize(levels);
    ctx->lo = m_original.rangeMin[ch];
    ctx->hi = m_original.rangeMax[ch];
    if (ch == Pan || ch == Tilt) {
        // Stay well inside the mechanical range.
        const double mid = (ctx->lo + ctx->hi) * 0.5, half = (ctx->hi - ctx->lo) * 0.3;
        ctx->lo = mid - half;
        ctx->hi = mid + half;
    }
    ctx->center = (ctx->lo + ctx->hi) * 0.5;

    add([this, ch](Done done) {
        emit progress(L("Preparing %1", "%1 の準備").arg(channelName(ch)), 0.0);
        if (ch == Focus && m_drv) m_drv->setFocusManual(true);
        done();
    });

    if (ch == Zoom || ch == Focus) {
        // Find the real range: run to both ends at the fastest level.
        for (int side : {-1, 1}) {
            add([this, ch, side, levels](Done done) {
                emit progress(L("Finding the ends of %1", "%1 の端を探しています").arg(channelName(ch)), std::clamp(double(m_total - m_steps.size()) / m_total, 0.0, 0.99));
                if (!m_running) return;
                // Focus can be too slow to get there by speed commands.
                if (ch == Focus && m_drv) m_drv->gotoFocus(side < 0 ? 0 : 0x4000);
                else drive(ch, side * levels);
                done();
            });
            addWait(5000);
            if (ch == Focus) addSettle(ch);
            if (ch != Focus) add([this, ch](Done done) { drive(ch, 0); done(); });
            addWait(400);
            addRead(ch, &ctx->v, &ctx->t);
            add([ctx, side](Done done) {
                if (side < 0) ctx->lo = ctx->v; else ctx->hi = ctx->v;
                done();
            });
        }
        add([ctx](Done done) {
            if (ctx->hi < ctx->lo) std::swap(ctx->lo, ctx->hi);
            ctx->rangeOk = ctx->hi - ctx->lo > 100;
            ctx->center = (ctx->lo + ctx->hi) * 0.5;
            done();
        });
    }
    if (ch == Focus) {  // how fast does it follow position commands?
        add([this, ctx](Done done) { if (m_drv) m_drv->gotoFocus(ctx->lo); done(); });
        addWait(600);
        addRead(ch, &ctx->v1, &ctx->t1);
        addWait(700);
        addRead(ch, &ctx->v, &ctx->t);
        add([ctx](Done done) {
            if (ctx->t > ctx->t1) ctx->gotoSpeed = std::abs(ctx->v - ctx->v1) / (ctx->t - ctx->t1);
            done();
        });
    }
    addGoto(ch, &ctx->center);

    for (int k = 1; k <= levels; ++k) {
        auto dir = std::make_shared<int>(1);
        auto window = std::make_shared<int>(500);
        addRead(ch, &ctx->v, &ctx->t);
        add([this, ch, k, levels, ctx, dir, window](Done done) {
            emit progress(L("%1 speed %2 / %3", "%1 の速さ %2 / %3").arg(channelName(ch)).arg(k).arg(levels),
                          std::clamp(double(m_total - m_steps.size()) / m_total, 0.0, 0.99));
            if (!m_running) return;
            const double range = std::max(1.0, ctx->hi - ctx->lo);
            // Toward the side with more room.
            *dir = ctx->v < ctx->center ? 1 : -1;
            const auto &guess = m_original.cal[ch].speeds;
            const double est = std::max(1.0, guess[(k - 1) * guess.size() / levels]);
            *window = int(std::clamp(0.3 * range / est, 0.3, 1.5) * 1000);
            drive(ch, *dir * k);
            done();
        });
        addWait(ch == Pan || ch == Tilt ? 450 : 300);   // let it reach speed
        addRead(ch, &ctx->v1, &ctx->t1);
        add([this, window](Done done) { QTimer::singleShot(*window, this, done); });
        addRead(ch, &ctx->v, &ctx->t);
        add([this, ch, k, ctx, dir](Done done) {
            drive(ch, 0);
            const double dt = ctx->t - ctx->t1;
            const double dv = ctx->v - ctx->v1;
            if (dt > 0.05) ctx->speeds[k - 1] = std::abs(dv) / dt;
            if (std::abs(dv) > 2.0) {
                ++ctx->votes;
                if (dv * *dir < 0) ++ctx->votesInverted;
            }
            done();
        });
        addWait(300);
        // Back to the middle if it wandered toward an end.
        add([this, ch, ctx](Done done) {
            const double range = std::max(1.0, ctx->hi - ctx->lo);
            if (std::abs(ctx->v - ctx->center) > 0.3 * range) {
                // Insert a goto in front of the remaining steps.
                QQueue<Step> rest;
                std::swap(rest, m_steps);
                addGoto(ch, &ctx->center);
                while (!rest.isEmpty()) m_steps.enqueue(rest.dequeue());
            }
            done();
        });
    }

    // How long until it starts to move: the middle one of several tries, in both directions.
    auto delays = std::make_shared<QVector<double>>();
    addGoto(ch, &ctx->center);
    for (int i = 0; i < 7; ++i) addStartDelay(ch, (i % 2 ? -1 : 1) * std::max(1, levels * 2 / 3), delays);

    add([this, ch, ctx, delays](Done done) {
        auto &cal = m_result.cal[ch];
        QVector<double> s = ctx->speeds;
        // Levels must not get slower as the number goes up (measurement noise).
        for (int i = 1; i < s.size(); ++i) s[i] = std::max(s[i], s[i - 1]);
        bool usable = s.last() > 0.0;
        if (usable) {
            cal.speeds = s;
            cal.inverted = ctx->votes > 0 && ctx->votesInverted * 2 > ctx->votes;
            cal.measured = true;
            std::sort(delays->begin(), delays->end());
            cal.delay = delays->size() < 3 ? 0.0 : std::clamp((*delays)[delays->size() / 2], 0.005, 0.6);
            // All speed levels alike: follow positions instead.
            cal.byPosition = ch == Focus && s.last() < 1.3 * s.first() && ctx->gotoSpeed > s.last() ? ctx->gotoSpeed : 0.0;
            if ((ch == Zoom || ch == Focus) && ctx->rangeOk) {
                m_result.rangeMin[ch] = ctx->lo;
                m_result.rangeMax[ch] = ctx->hi;
            }
            m_summary << L("%1: slowest %2 / fastest %3 (units/s), starts after %6 ms%4%5", "%1: 最も遅い %2 ／ 最も速い %3（単位/秒）、動き出しまで %6 ミリ秒%4%5")
                             .arg(channelName(ch))
                             .arg(s.first(), 0, 'f', 1)
                             .arg(s.last(), 0, 'f', 1)
                             .arg(cal.byPosition > 0 ? L(", by position %1", "、位置指定 %1").arg(cal.byPosition, 0, 'f', 0) : QString())
                             .arg(cal.inverted ? L(", reversed", "、向きは逆") : QString())
                             .arg(cal.delay * 1000, 0, 'f', 0);
        } else {
            m_summary << L("%1: could not measure the movement", "%1: 動きを測れませんでした").arg(channelName(ch));
        }
        if (m_drv) {
            // Apply right away so the next channel's moves use the new directions only after measuring.
            CameraConfig raw = m_result;
            for (auto &c : raw.cal) c.inverted = false;
            m_drv->setConfig(raw);
        }
        done();
    });
}

} // namespace fh
