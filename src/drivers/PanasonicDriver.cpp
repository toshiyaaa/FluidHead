#include "drivers/PanasonicDriver.h"

#include "core/Lang.h"

#include <QTimer>

#include <algorithm>
#include <cmath>

namespace fh {
namespace {

constexpr double kLatency = 0.045;      // from sending a command until the frame follows it
constexpr double kHomeTime = 0.6;       // the jump home takes about 0.4 s
constexpr double kPoll = 1.0;           // seconds between two looks at the settings
constexpr int kFailures = 3;
constexpr int kTries = 5;               // corrections per move
constexpr int kAwbMs = 3000;
constexpr double kZoomDoubt = 60.0;
constexpr double kClose[3] = {2.0, 1.5, 6.0};  // close enough: less than the shortest step possible

// Protocol values of the speed levels (distance from 50 = stop).
constexpr int kPanTiltStep[3] = {10, 25, 49};
constexpr int kZoomStep[2] = {10, 49};

QByteArray two(int signedLevel, const int *steps, int count)
{
    const int k = std::min(std::abs(signedLevel), count);
    const int v = k == 0 ? 50 : 50 + (signedLevel > 0 ? steps[k - 1] : -steps[k - 1]);
    return QByteArray::number(v).rightJustified(2, '0');
}

} // namespace

// ---------------------------------------------------------------- CropModel

void CropModel::run(double dt)
{
    // Short steps: the edge moves while the zoom does.
    while (dt > 1e-9) {
        const double h = std::min(dt, 0.005);
        dt -= h;
        pos[2] = std::clamp(pos[2] + vel[2] * h, 0.0, 1000.0);
        if ((pos[2] <= 0.0 && vel[2] < 0.0) || (pos[2] >= 1000.0 && vel[2] > 0.0)) vel[2] = 0.0;
        for (int ch = 0; ch < 2; ++ch) {
            const double most = limit(ch);
            pos[ch] = std::clamp(pos[ch] + vel[ch] * h, -most, most);
            if ((vel[ch] > 0.0 && pos[ch] >= most) || (vel[ch] < 0.0 && pos[ch] <= -most)) {
                vel[ch] = 0.0;
                stalled[ch] = true;
            }
        }
    }
}

void CropModel::advance(double t)
{
    while (!m_due.empty() && m_due.front().t <= t) {
        const Due d = m_due.front();
        m_due.pop_front();
        if (d.t > m_t) {
            run(d.t - m_t);
            m_t = d.t;
        }
        if (d.kind == 0) {
            vel[0] = d.a;
            vel[1] = d.b;
            stalled[0] = stalled[1] = false;
        } else if (d.kind == 1) {
            vel[2] = d.a;
        } else {
            for (int i = 0; i < 3; ++i) pos[i] = vel[i] = 0.0;
        }
    }
    if (t > m_t) {
        run(t - m_t);
        m_t = t;
    }
}

// ---------------------------------------------------------------- requests

PanasonicDriver::PanasonicDriver(const CameraConfig &cfg, QObject *parent)
    : CameraDriver(cfg, parent)
{
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(5);
    connect(m_timer, &QTimer::timeout, this, &PanasonicDriver::tick);
    m_http = new PanasonicHttp(this);
    connect(m_http, &PanasonicHttp::done, this, &PanasonicDriver::finished);
}

void PanasonicDriver::open()
{
    if (m_open) return;
    m_open = true;
    m_http->setAddress(m_cfg.host, m_cfg.port);
    m_told = m_wrong = false;
    m_failures = 0;
    m_placed = false;
    m_nextPoll = 0.0;
    m_model.reset(nowSec());
    for (int i = 0; i < 3; ++i) m_want[i] = m_sent[i] = 0;
    m_timer->start();
}

void PanasonicDriver::close()
{
    if (!m_open) return;
    const bool running = m_sent[0] || m_sent[1] || m_sent[2];
    m_http->drop();
    m_kind = Kind::None;
    if (running)  // the frame must not go on by itself
        for (const char *stop : {"PTS5050", "Z50"}) m_http->getNow(PanasonicHttp::ptz(stop));
    m_open = false;
    m_timer->stop();
    m_values.clear();
    for (auto &g : m_goal) g.on = false;
    for (int i = 0; i < 3; ++i) m_want[i] = m_sent[i] = 0;
    m_wantHome = m_placed = m_again = false;
    forget({Pan, Tilt, Zoom});
    setOnline(false);
}

void PanasonicDriver::transmit(Kind kind, const QByteArray &path)
{
    m_kind = kind;
    m_sentAt = nowSec();
    m_http->get(path);
}

void PanasonicDriver::finished(int status, const QByteArray &text)
{
    const Kind kind = m_kind;
    m_kind = Kind::None;
    if (status != 200) {
        failed(kind, status);
        return;
    }
    m_failures = 0;
    m_rtt = nowSec() - m_sentAt;
    if (kind == Kind::Poll) {
        m_nextPoll = nowSec() + kPoll;
        takeState(text);
        if (!isOnline()) {
            setOnline(true);
            emit message(L("%1 cannot tell where its frame is. \"Home position\" shows the whole picture once; from then on FluidHead knows the position", "%1 は、今の切り出し位置を知らせません。「ホームに戻る」を押すと、いちど全体の画に戻り、そこから位置が分かるようになります").arg(m_cfg.name));
        }
    } else if (kind == Kind::Value && text.toUpper().startsWith("ER")) {
        emit message(L("%1 does not take this setting in its present mode (%2)", "%1 は、今のモードではこの設定を受け付けません（%2）").arg(m_cfg.name, QString::fromLatin1(text.trimmed())));
        m_nextPoll = 0.0;
    }
    if (m_open) tick();  // at once: a stop must not wait for the timer
}

void PanasonicDriver::failed(Kind kind, int status)
{
    ++m_failures;
    if (status == 401 && !m_told) {
        m_told = true;
        emit message(L("%1 asks for a user name and password. Switch the user authentication of the camera off to use it here", "%1 がユーザー名とパスワードを求めています。ここで使うには、カメラのユーザー認証をオフにしてください").arg(m_cfg.name));
    }
    // Whether it took effect is not known: send it again.
    constexpr int kAny = 99;
    if (kind == Kind::PanTilt) m_sent[0] = m_sent[1] = kAny;
    if (kind == Kind::Zoom) m_sent[2] = kAny;
    if (kind == Kind::Home) m_wantHome = true;
    if (m_failures >= kFailures) {
        for (auto &g : m_goal) g.on = false;
        for (int i = 0; i < 3; ++i) m_want[i] = 0;
        m_values.clear();
        m_wantHome = m_placed = m_again = false;
        forget({Pan, Tilt, Zoom});
        setOnline(false);
    }
    m_nextPoll = nowSec() + (m_failures >= kFailures ? 2.0 : 0.2);
}

// ---------------------------------------------------------------- movement

bool PanasonicDriver::moving() const
{
    return m_wantHome || nowSec() < m_homeUntil || goals() || m_want[0] || m_want[1] || m_want[2] || m_sent[0] || m_sent[1] || m_sent[2];
}

void PanasonicDriver::tick()
{
    const double now = nowSec();
    m_model.advance(now);
    if (!m_open || m_http->busy()) return;
    decide(now);
    send();
}

static constexpr double kEdgeRoom = 8.0;

// The signed level a channel on its way to a target should have from the next command on.
int PanasonicDriver::aim(int ch, const CropModel &then)
{
    Goal &g = m_goal[ch];
    const auto &speeds = m_cfg.cal[ch].speeds;
    if (speeds.isEmpty()) {
        g.on = false;
        return 0;
    }
    const double way = g.target - then.pos[ch], far = std::abs(way);
    const int dir = way > 0 ? 1 : -1, now = m_want[ch];
    const bool still = now == 0 && m_sent[ch] == 0 && !m_model.pending();
    // The zoom decides how far the frame can go: wait at the edge while it is on its way.
    const bool zooming = ch != 2 && (m_goal[2].on || then.vel[2] != 0.0);
    // An end of the zoom stops the camera by itself: run into it, and a little longer to be sure.
    const bool toEnd = ch == 2 && (g.target <= 0.0 || g.target >= 1000.0);
    if (toEnd && now != 0) {
        if (m_model.pos[2] != g.target) m_endSince = 0.0;
        else if (m_endSince == 0.0) m_endSince = m_model.time();
        if (m_endSince == 0.0 || m_model.time() - m_endSince < 0.04 + m_doubt / speeds[std::abs(now) - 1]) return now;
        m_doubt = 0.0;
        return 0;
    }
    const bool atEdge = ch != 2 && dir * then.pos[ch] >= then.limit(ch) - 0.5;
    if (now != 0) {
        if ((now > 0) != (dir > 0) || (atEdge && !zooming)) return 0;  // arrived; looks again when it stands still
        // It ran into the edge, and the edge has moved on since.
        if (ch != 2 && m_model.stalled[ch] && m_model.limit(ch) - std::abs(m_model.pos[ch]) > speeds[0] * 0.06) m_again = true;
    } else {
        if (!still) return 0;
        if (toEnd && far <= kClose[ch] && m_doubt > 0.0) return g.target > 0.0 ? 1 : -1;
        if (far <= kClose[ch] && !zooming) g.on = false;  // (zooming out could still push it away)
        if (atEdge && !zooming) g.on = false;
        if (far <= kClose[ch] || atEdge) return 0;
        if (g.tries++ >= kTries) g.on = false;
        if (!g.on) return 0;
    }
    // Every command takes some time, so a fast speed is no use for a short way; the rest goes slowly.
    int level = std::clamp(g.level, 1, int(speeds.size()));
    if (ch == 2 && !toEnd) level = 1;
    while (level > 1 && far < speeds[level - 1] * 0.12 + speeds[0] * 0.15) --level;
    if (now != 0) level = std::min(level, std::abs(now));  // only ever slower on the way
    if (now == 0 && zooming) {
        // The zoom moves the edge about as fast as the slow speed moves the frame. Along the edge it is
        // chance whether the camera stops there, so set out only when the way stays clear of it.
        const double edge = then.limit(ch), zoomTo = m_goal[2].on ? m_goal[2].target : then.pos[2];
        const auto clear = [&](int l) {
            const double moved = then.vel[2] * far / speeds[l - 1];
            const double zoom = then.vel[2] > 0 ? std::min(then.pos[2] + moved, std::max(zoomTo, then.pos[2])) : std::max(then.pos[2] + moved, 0.0);
            return edge - dir * then.pos[ch] > kEdgeRoom && zoom * CropModel::edgePerZoom(ch) - dir * g.target > kEdgeRoom;
        };
        while (level > 0 && !clear(level)) --level;
        if (level == 0) {
            --g.tries;  // not a try: it waits
            return 0;
        }
    }
    return dir * level;
}

void PanasonicDriver::decide(double now)
{
    if (m_wantHome || now < m_homeUntil || !goals()) return;
    CropModel then = m_model;
    then.advance(now + kLatency + 0.0025);  // half a tick: on average neither too early nor too late
    for (int ch = 2; ch >= 0; --ch)
        if (m_goal[ch].on) m_want[ch] = aim(ch, then);
}

void PanasonicDriver::send()
{
    if (!m_open || m_http->busy()) return;
    const double now = nowSec();
    m_model.advance(now);
    if (!isOnline()) {
        if (now >= m_nextPoll) transmit(Kind::Poll, PanasonicHttp::kState);
        return;
    }
    if (m_wantHome) {
        m_wantHome = false;
        m_placed = true;
        m_lastMotion = now;
        m_homeUntil = now + kHomeTime;
        m_model.reset(now);
        m_doubt = 0.0;
        m_sent[0] = m_sent[1] = m_sent[2] = 0;
        transmit(Kind::Home, PanasonicHttp::ptz("APC80008000"));
        return;
    }
    if (now < m_homeUntil) return;
    const auto speed = [this](int ch) {
        const double v = m_want[ch] ? m_cfg.cal[ch].speeds.value(std::abs(m_want[ch]) - 1) : 0.0;
        return m_want[ch] < 0 ? -v : v;
    };
    const bool zoom = m_want[2] != m_sent[2];
    const bool head = m_want[0] != m_sent[0] || m_want[1] != m_sent[1] || (m_again && (m_want[0] || m_want[1]));
    const bool headStops = head && ((m_want[0] == 0 && m_sent[0]) || (m_want[1] == 0 && m_sent[1]));
    if (zoom && !(headStops && m_want[2] != 0)) {  // of two commands the one that stops goes first
        m_sent[2] = m_want[2];
        m_lastMotion = now;
        m_endSince = 0.0;
        if (std::abs(m_want[2]) > 1) m_doubt = kZoomDoubt;
        m_model.commandZoom(now + kLatency, speed(2));
        transmit(Kind::Zoom, PanasonicHttp::ptz("Z" + two(m_want[2], kZoomStep, 2)));
        return;
    }
    if (head) {
        m_sent[0] = m_want[0];
        m_sent[1] = m_want[1];
        m_again = false;
        m_lastMotion = now;
        m_model.command(now + kLatency, speed(0), speed(1));
        transmit(Kind::PanTilt, PanasonicHttp::ptz("PTS" + two(m_want[0], kPanTiltStep, 3) + two(m_want[1], kPanTiltStep, 3)));
        return;
    }
    m_again = false;
    // Settings wait while a stop is near: they would hold it up.
    CropModel then = m_model;
    if (goals()) then.advance(now + kLatency + 0.13);
    for (int ch = 0; ch < 3; ++ch) {
        if (!m_goal[ch].on || m_want[ch] == 0) continue;
        const double left = (m_goal[ch].target - then.pos[ch]) * (m_want[ch] > 0 ? 1 : -1);
        if (left <= m_cfg.cal[ch].speeds.value(0) * 0.15) return;
    }
    if (!m_values.isEmpty()) {
        transmit(Kind::Value, PanasonicHttp::cam(m_values.takeFirst()));
        return;
    }
    if (now >= m_nextPoll && (!moving() || now - m_lastMotion > 2.0)) transmit(Kind::Poll, PanasonicHttp::kState);
}

void PanasonicDriver::drivePanTilt(int pan, int tilt)
{
    m_goal[0].on = m_goal[1].on = false;
    m_want[0] = pan;
    m_want[1] = tilt;
    send();
}

void PanasonicDriver::driveZoom(int level)
{
    m_goal[2].on = false;
    m_want[2] = level;
    send();
}

void PanasonicDriver::stopAll()
{
    m_wantHome = false;
    for (auto &g : m_goal) g.on = false;
    for (int i = 0; i < 3; ++i) m_want[i] = 0;
    send();
}

void PanasonicDriver::gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel)
{
    if (!isOnline()) return;
    if (!m_placed) gotoHome();
    const double to[2] = {pan, tilt};
    const int level[2] = {panLevel, tiltLevel};
    for (int ch = 0; ch < 2; ++ch) {
        const double target = std::clamp(to[ch], m_cfg.rangeMin[ch], m_cfg.rangeMax[ch]);
        Goal &g = m_goal[ch];
        if (g.on && g.target == target) {  // on its way there already
            g.tries = 0;
            continue;
        }
        m_want[ch] = g.on ? m_want[ch] : 0;
        if (m_want[ch] != 0 && std::abs(m_want[ch]) < level[ch]) m_want[ch] = m_want[ch] > 0 ? level[ch] : -level[ch];
        g = {true, target, level[ch], 0};
    }
}

void PanasonicDriver::gotoZoomAt(double value, int level)
{
    if (!isOnline()) return;
    if (!m_placed) gotoHome();
    const double target = std::clamp(value, m_cfg.rangeMin[Zoom], m_cfg.rangeMax[Zoom]);
    Goal &g = m_goal[2];
    if (g.on && g.target == target) return;
    m_want[2] = g.on ? m_want[2] : 0;
    if (m_want[2] != 0 && std::abs(m_want[2]) < level) m_want[2] = m_want[2] > 0 ? level : -level;
    g = {true, target, level, 0};
}

void PanasonicDriver::gotoHome()
{
    if (!isOnline()) return;
    for (auto &g : m_goal) g.on = false;
    for (int i = 0; i < 3; ++i) m_want[i] = 0;
    m_wantHome = true;
    send();
}

void PanasonicDriver::requestPosition(int ch)
{
    if (ch > Zoom || !isOnline() || !m_placed) return;
    // Later, as with a camera that has to be asked: the caller may not expect an answer yet.
    QTimer::singleShot(0, this, [this, ch] {
        if (!m_placed || !isOnline()) return;
        const double now = nowSec();
        m_model.advance(now);
        if (ch == Zoom) {
            reportPosition(Zoom, m_model.pos[2], now);
        } else {
            reportPosition(Pan, m_model.pos[0], now);
            reportPosition(Tilt, m_model.pos[1], now);
        }
    });
}

// ---------------------------------------------------------------- settings

double PanasonicDriver::pointMin(int ch) const
{
    return ch == ColorTemp ? 3200.0 : ch == Saturation ? 50.0 : CameraDriver::pointMin(ch);
}

double PanasonicDriver::pointMax(int ch) const
{
    switch (ch) {
    case ColorTemp: return 5600.0;
    case Saturation: return 150.0;
    case Brightness: return 8.0;
    case Contrast: return 4.0;
    case Gain: return 14.0;
    case Shutter: return 9.0;
    case GainLimit:
    case Sharpness: return 3.0;
    case Wdr: return 1.0;
    default: return CameraDriver::pointMax(ch);
    }
}

void PanasonicDriver::setValue(const QByteArray &command)
{
    if (!isOnline()) return;
    // Of one setting only the latest value counts.
    const QByteArray key = command.left(command.lastIndexOf(':') + 1);
    if (!key.isEmpty()) m_values.removeIf([&](const QByteArray &c) { return c.startsWith(key); });
    m_values.append(command);
    send();
}

void PanasonicDriver::setLook(int ch, double value)
{
    if (!isOnline() || m_cfg.unsupported[ch]) return;
    const int v = int(std::lround(value));
    switch (ch) {
    case ColorTemp: {  // the camera has these two
        const bool cold = v >= 4400;
        const double k = cold ? 5600.0 : 3200.0;
        if (whiteBalance() == WhiteBalance::Temperature && hasValue(ColorTemp) && this->value(ColorTemp) == k) return;
        setWhiteBalanceState(WhiteBalance::Temperature);
        reportPosition(ColorTemp, k, nowSec());
        setValue(cold ? "OAW:5" : "OAW:4");
        return;
    }
    case Saturation: setValue("OCG:" + panasonicHex(8 + (v - 100) / 10, 2)); break;
    case Brightness: setValue("OSD:48:" + panasonicHex(0x2E + v, 2)); break;
    case Contrast: setValue("OSD:50:" + QByteArray::number(v)); break;
    case Gain: setValue("OGU:" + panasonicHex(8 + 3 * v, 2)); break;
    case Shutter: setValue("OSJ:06:" + panasonicShutters(m_hz50).value(std::clamp(v, 0, 9))); break;
    case GainLimit: setValue("OSD:69:" + panasonicHex(4 + v, 2)); break;
    case Sharpness: setValue("ODT:" + QByteArray::number(v)); break;
    case Wdr: setValue("OSE:33:" + QByteArray::number(v)); break;
    default: return;
    }
    reportPosition(ch, v, nowSec());
}

void PanasonicDriver::setExposure(Exposure mode)
{
    // Set as 1-3, told as 0-2.
    const int n = mode == Exposure::Auto ? 1 : mode == Exposure::ShutterPriority ? 2 : mode == Exposure::Manual ? 3 : 0;
    if (!n || !isOnline()) return;
    setExposureState(mode);
    setValue("XSF:" + QByteArray::number(n));
}

void PanasonicDriver::setWhiteBalance(WhiteBalance mode)
{
    if (!isOnline()) return;
    if (mode == WhiteBalance::Temperature) {
        setLook(ColorTemp, hasValue(ColorTemp) ? value(ColorTemp) : 5600.0);
    } else if (mode == WhiteBalance::Auto) {
        setWhiteBalanceState(mode);
        setValue("OAW:0");
    } else if (mode == WhiteBalance::OnePush) {
        setWhiteBalanceState(mode);
        setValue("OAW:1");
        setValue("OWS");
        QTimer::singleShot(kAwbMs, this, &CameraDriver::onePushFinished);
    }  // no R / B gain
}

void PanasonicDriver::probe(int ch)
{
    QTimer::singleShot(0, this, [this, ch] { emit probed(ch, !m_cfg.unsupported[ch]); });
}

void PanasonicDriver::takeState(const QByteArray &text)
{
    const double at = m_sentAt;
    const auto waits = [this](const QByteArray &key) {  // a newer value is on its way to the camera
        return std::any_of(m_values.cbegin(), m_values.cend(), [&](const QByteArray &c) { return c.startsWith(key); });
    };
    const auto take = [&](int ch, double v) {
        if (!m_cfg.unsupported[ch] && !(hasValue(ch) && valueTime(ch) > at)) reportPosition(ch, v, at);
    };
    for (const QByteArray &raw : text.split('\n')) {
        const QByteArray line = raw.trimmed();
        if (line.startsWith("OID:") && line != "OID:AW-UE4" && !m_wrong) {
            m_wrong = true;
            emit message(L("%1 is not an AW-UE4 but %2. Choose \"Panasonic HTTP (PTZ)\" in the camera settings", "%1 は AW-UE4 ではなく %2 です。カメラの設定で、通信方式を「Panasonic HTTP（首振り）」にしてください").arg(m_cfg.name, QString::fromLatin1(line.mid(4))));
        }
        if (line == "p0" && !m_told) {
            m_told = true;
            emit message(L("%1 is in standby. Switch it on to use it", "%1 は待機（スタンバイ）状態です。使うには電源を入れてください").arg(m_cfg.name));
        }
        const qsizetype colon = line.lastIndexOf(':');
        if (colon < 0) continue;
        const QByteArray key = line.left(colon);
        QByteArray data = line.mid(colon + 1);
        if (data.startsWith("0x")) data = data.mid(2);
        bool ok = false;
        const int v = data.toInt(&ok, 16);
        if (!ok || waits(key)) continue;
        if (key == "OSE:77") {
            m_hz50 = v == 1;
        } else if (key == "OSF") {
            if (!waits("XSF"))
                setExposureState(v == 0 ? Exposure::Auto : v == 1 ? Exposure::ShutterPriority : v == 2 ? Exposure::Manual : Exposure::Other);
        } else if (key == "OAW") {
            setWhiteBalanceState(v == 0 ? WhiteBalance::Auto : v == 4 || v == 5 ? WhiteBalance::Temperature : WhiteBalance::OnePush);
            if (v == 4 || v == 5) take(ColorTemp, v == 4 ? 3200.0 : 5600.0);
        } else if (key == "OSJ:06") {
            for (bool hz50 : {false, true}) {
                const qsizetype i = panasonicShutters(hz50).indexOf(panasonicHex(v, 4));
                if (i < 0) continue;
                take(Shutter, double(i));
                break;
            }
        } else if (key == "OSD:48") {
            take(Brightness, std::clamp(v - 0x2E, 0, 8));
        } else if (key == "OSD:69") {
            take(GainLimit, std::clamp(v - 4, 0, 3));
        } else if (key == "OSD:50") {
            take(Contrast, std::clamp(v, 0, 4));
        } else if (key == "OSE:33") {
            take(Wdr, v ? 1 : 0);
        } else if (key == "ODT") {
            take(Sharpness, std::clamp(v, 0, 3));
        } else if (key == "OCG") {
            take(Saturation, 100 + 10 * (std::clamp(v, 3, 13) - 8));
        } else if (key == "OGU") {
            take(Gain, std::clamp((v - 8) / 3, 0, 14));
        }
    }
}

} // namespace fh
