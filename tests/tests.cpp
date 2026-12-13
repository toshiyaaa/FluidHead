// Core tests: easing math, track sampling, VISCA encoding, speed quantizing,
// and full runs against the simulated camera (calibration and a shot).
#include "core/Calibrator.h"
#include "core/Ease.h"
#include "core/Executor.h"
#include "core/History.h"
#include "core/Model.h"
#include "core/SpeedQuantizer.h"
#include "drivers/PanasonicDriver.h"
#include "drivers/PanasonicPtzDriver.h"
#include "drivers/SimDriver.h"
#include "drivers/ViscaDriver.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUdpSocket>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>

using namespace fh;

static int g_fail = 0;
#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        if (!(cond)) {                                                     \
            ++g_fail;                                                      \
            std::printf("FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond);    \
            std::printf(__VA_ARGS__);                                      \
            std::printf("\n");                                             \
        }                                                                  \
    } while (0)

static void testEase()
{
    Ease lin{0, 0, 1, 1};
    for (double x : {0.1, 0.5, 0.9}) {
        CHECK(std::abs(lin.y(x) - x) < 1e-6, "linear y(%f)=%f", x, lin.y(x));
        CHECK(std::abs(lin.slope(x) - 1.0) < 1e-3, "linear slope(%f)=%f", x, lin.slope(x));
    }
    for (const auto &p : easePresets()) {
        const Ease &e = p.ease;
        CHECK(std::abs(e.y(0)) < 1e-9 && std::abs(e.y(1) - 1) < 1e-9, "ends");
        // Integral of the slope over x must be the distance (1).
        double sum = 0;
        const int n = 4000;
        for (int i = 0; i < n; ++i) sum += e.slope((i + 0.5) / n) / n;
        CHECK(std::abs(sum - 1.0) < 0.01, "slope integral %f for %s", sum, qPrintable(p.name));
    }
    // The camera-operator preset starts and ends slowly.
    const Ease &op = easePresets().first().ease;
    CHECK(op.slope(0.02) < 0.3 && op.slope(0.98) < 0.3, "operator ends %f %f", op.slope(0.02), op.slope(0.98));
}

static CameraTrack makeTrack()
{
    CameraTrack t;
    Keyframe a, b, c;
    a.t = 0; a.v = {0, 0, 2000, 6000, 8};
    b.t = 3; b.v = {500, 100, 4000, 6000, 8};
    c.t = 6; c.v = {1000, 300, 8000, 6000, 8};
    t.insertKey(a);
    t.insertKey(c);
    t.insertKey(b);
    return t;
}

static void testTrack()
{
    CameraTrack t = makeTrack();
    CHECK(t.keys.size() == 3 && t.segs.size() == 2, "sizes %d %d", int(t.keys.size()), int(t.segs.size()));
    CHECK(t.keys[1].t == 3.0, "order");
    ChValues p, v;
    t.sample(-1, p, v);
    CHECK(p[Pan] == 0 && v[Pan] == 0, "before start");
    t.sample(3.0, p, v);
    CHECK(std::abs(p[Pan] - 500) < 1e-6, "at middle key %f", p[Pan]);
    t.sample(9, p, v);
    CHECK(p[Pan] == 1000, "after end");

    // A smooth middle key must not stop the camera there.
    t.keys[1].smooth = true;
    t.applySmoothKeys();
    t.sample(3.0 - 1e-4, p, v);
    const double before = v[Pan];
    t.sample(3.0 + 1e-4, p, v);
    CHECK(before > 100 && std::abs(before - v[Pan]) < 0.05 * before, "smooth pass speed %f vs %f", before, v[Pan]);

    t.removeKey(1);
    CHECK(t.keys.size() == 2 && t.segs.size() == 1, "remove");

    // JSON round trip.
    Shot s;
    s.id = "x";
    s.name = "test";
    s.tracks.push_back(makeTrack());
    const Shot s2 = Shot::fromJson(s.toJson());
    CHECK(s2.tracks.size() == 1 && s2.tracks[0].keys.size() == 3 && s2.duration() == 6.0, "json");

    // Look channels: unknown values survive the file, and are filled when the channel is turned on.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CameraTrack lk = makeTrack();
    for (auto &k : lk.keys) k.v[ColorTemp] = nan;
    lk.keys[1].v[ColorTemp] = 3200;
    lk = CameraTrack::fromJson(lk.toJson());
    CHECK(std::isnan(lk.keys[0].v[ColorTemp]) && lk.keys[1].v[ColorTemp] == 3200, "unknown value in json");
    ChValues cur;
    cur.fill(nan);
    CHECK(!lk.fillUnknown(cur), "channel off: nothing to fill");
    lk.setChannelEnabled(RGain, true);
    lk.setChannelEnabled(ColorTemp, true);
    CHECK(lk.enabled[ColorTemp] && !lk.enabled[RGain], "white balance modes exclude each other");
    CHECK(lk.fillUnknown(cur) && lk.keys[0].v[ColorTemp] == 3200 && lk.keys[2].v[ColorTemp] == 3200, "fill");
    lk.setChannelEnabled(GainLimit, true);
    lk.setChannelEnabled(Shutter, true);
    lk.setChannelEnabled(Gain, true);
    CHECK(lk.enabled[Gain] && lk.enabled[Shutter] && !lk.enabled[GainLimit], "exposure modes exclude each other");
    // The modes the points were stored in: only what acts there is filled and sent.
    {
        CameraTrack m = makeTrack();
        for (auto &k : m.keys) for (int ch = Iris; ch < kChannelCount; ++ch) k.v[ch] = nan;
        m.enabled = CameraTrack::allChannels();
        m.exposure = Exposure::Auto;
        m.whiteBalance = WhiteBalance::Manual;
        m.keys[2].v[RGain] = 90;
        m.fillUnknown(cur);
        CHECK(std::isnan(m.keys[0].v[Shutter]) && std::isnan(m.keys[0].v[Iris]) && m.keys[0].v[RGain] == 90, "auto exposure keeps no iris or shutter");
        m = CameraTrack::fromJson(m.toJson());
        CHECK(m.exposure == Exposure::Auto && m.whiteBalance == WhiteBalance::Manual && std::isnan(m.keys[0].v[Iris]), "modes in json");
        CameraTrack r = m.forRun({});
        CHECK(!r.enabled[Iris] && !r.enabled[Shutter] && !r.enabled[Gain] && r.enabled[RGain] && r.enabled[Pan] && r.exposure == Exposure::Auto, "only what acts");
        m.exposure = Exposure::Manual;
        m.keys[1].v[Iris] = 6;
        m.fillUnknown(cur);
        CHECK(m.keys[0].v[Iris] == 6 && m.keys[2].v[Iris] == 6 && std::isnan(m.keys[0].v[Gain]), "filled from the other points, the gain is not guessed");
        r = m.forRun({});
        CHECK(r.enabled[Iris] && r.enabled[Shutter] && !r.enabled[Gain], "unknown gain is not sent");
        m.exposure = Exposure::Auto;
        m.setChannelEnabled(Shutter, true);
        CHECK(m.exposure == Exposure::Unknown, "a channel turned on decides the mode");
        for (int ch = Iris; ch < kChannelCount; ++ch) m.enabled[ch] = false;
        m.exposure = Exposure::Auto;
        CHECK(m.forRun({}).exposure == Exposure::Unknown, "pan / tilt / zoom only: the exposure is left alone");
    }
    CameraConfig cc = makeDefaultCamera(Protocol::ViscaTcp);
    cc.unsupported[Hue] = cc.unsupported[Gain] = true;
    CHECK(CameraConfig::fromJson(cc.toJson()).unsupported == cc.unsupported, "unsupported functions in json");
    // A file from before the look channels: five values per point.
    QJsonObject old = makeTrack().toJson();
    QJsonArray ks = old["keys"].toArray();
    for (int i = 0; i < ks.size(); ++i) {
        QJsonObject k = ks[i].toObject();
        QJsonArray five = k["v"].toArray();
        while (five.size() > 5) five.removeLast();
        k["v"] = five;
        ks[i] = k;
    }
    old["keys"] = ks;
    const CameraTrack ot = CameraTrack::fromJson(old);
    QJsonObject wrong = makeTrack().toJson();  // 0.4.0: brightness on a 0-255 scale
    QJsonArray wk = wrong["keys"].toArray();
    QJsonObject w0 = wk[0].toObject();
    QJsonArray wv = w0["v"].toArray();
    wv[Brightness] = 128;
    w0["v"] = wv;
    wk[0] = w0;
    wrong["keys"] = wk;
    CHECK(std::isnan(CameraTrack::fromJson(wrong).keys[0].v[Brightness]), "0.4.0 brightness is asked for again");
    CHECK(ot.keys[2].v[Pan] == 1000 && std::isnan(ot.keys[2].v[Saturation]), "old file");
}

static void testAutomation()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CameraTrack t = makeTrack();  // 6 s
    // The user drags the color temperature from 3200 to 5600 K between 2 and 3 s, in coarse steps.
    QVector<QPointF> rec;
    for (int i = 0; i <= 8; ++i) rec.push_back({2.0 + i * 0.125, 3200.0 + i * 300.0});
    t.writeAutomation(ColorTemp, rec, 6.0, 3200.0);
    CHECK(t.enabled[ColorTemp] && t.hasAutomation(ColorTemp), "recorded channel is on");
    CHECK(std::abs(t.valuesAt(0)[ColorTemp] - 3200) < 10 && std::abs(t.valuesAt(6)[ColorTemp] - 5600) < 10, "ends");
    CHECK(std::abs(t.valuesAt(2.5)[ColorTemp] - 4250) < 250, "middle %f", t.valuesAt(2.5)[ColorTemp]);
    double step = 0;
    for (double x = 0.03; x < 6; x += 0.03) step = std::max(step, std::abs(t.valuesAt(x)[ColorTemp] - t.valuesAt(x - 0.03)[ColorTemp]));
    CHECK(step < 90, "smooth: largest change per tick %f K", step);
    CHECK(t.automation[ColorTemp].size() < 40, "thinned out: %d", int(t.automation[ColorTemp].size()));
    // A second recording from 4 s on keeps what was there before.
    t.writeAutomation(ColorTemp, {{4.0, 4000.0}}, 6.0, nan);
    CHECK(std::abs(t.valuesAt(3.4)[ColorTemp] - 5600) < 15 && std::abs(t.valuesAt(5)[ColorTemp] - 4000) < 10, "overdub");
    const CameraTrack u = CameraTrack::fromJson(t.toJson());
    CHECK(u.automation[ColorTemp] == t.automation[ColorTemp], "json");
    CHECK(std::abs(u.valuesAt(3)[Pan] - t.valuesAt(3)[Pan]) < 1e-9, "points are untouched");
    t.writeAutomation(Pan, rec, 6.0, 0);
    CHECK(!t.hasAutomation(Pan), "pan is moved by points only");
    CameraConfig c = makeDefaultCamera(Protocol::ViscaUdp);
    c.reverseTilt = true;
    const CameraConfig d = CameraConfig::fromJson(c.toJson());
    CHECK(d.reverseTilt && !d.reversePan && !d.reverseZoom, "reverse json");
    for (int ch : {Pan, Tilt, Zoom, Focus}) {
        c.cal[ch].measured = true;
        for (double &s : c.cal[ch].speeds) s *= 1.01;
    }
    c.rangeMax[Zoom] = 15030;
    const CameraConfig m = CameraConfig::fromJson(QJsonDocument(QJsonDocument::fromJson(QJsonDocument(c.toJson()).toJson())).object());
    for (int ch : {Pan, Tilt, Zoom, Focus})
        CHECK(m.cal[ch].measured && m.cal[ch].speeds == c.cal[ch].speeds && m.cal[ch].inverted == c.cal[ch].inverted && m.cal[ch].byPosition == c.cal[ch].byPosition,
              "calibration of %s is saved", channelKey(ch));
    for (double z = 0.01; z <= 1.0; z += 0.01) CHECK(angleOfView(z) < angleOfView(z - 0.01), "angle of view at %f", z);
    CHECK(std::abs(angleOfView(0) - 60.3) < 0.1 && std::abs(angleOfView(1) - 5.9) < 0.1, "angle of view at the ends");
    {
        CameraTrack lt;
        for (double at : {0.0, 5.0}) {
            Keyframe k;
            k.t = at;
            k.v = {at * 44, at * 10, at * 400};
            lt.insertKey(k);
        }
        const CameraConfig cam = makeDefaultCamera(Protocol::ViscaUdp);  // slowest: pan 11, tilt 8, zoom 780
        int ch = -1;
        CHECK(std::abs(lt.longestTime(0, cam, &ch) - 2000 / 780.0) < 1e-9 && ch == Zoom, "zoom limits: %f", lt.longestTime(0, cam));
        lt.setChannelEnabled(Zoom, false);
        CHECK(std::abs(lt.longestTime(0, cam, &ch) - 50 / 8.0) < 1e-9 && ch == Tilt, "tilt limits");
        lt.keys[1].v[Tilt] = 3;
        CHECK(std::abs(lt.longestTime(0, cam, &ch) - 20) < 1e-9 && ch == Pan, "pan limits, the tiny tilt does not");
        lt.setChannelEnabled(Pan, false);
        CHECK(std::isinf(lt.longestTime(0, cam)), "no limit");
    }
    CHECK(m.rangeMax[Zoom] == 15030, "measured range is saved");
}

static void testHistory()
{
    Project p;
    p.cameras.push_back(makeDefaultCamera(Protocol::Simulator));
    Shot s;
    s.id = "one";
    s.name = "One";
    s.tracks.push_back(makeTrack());
    s.tracks[0].cameraId = p.cameras[0].id;
    p.shots.push_back(s);
    History h;
    h.reset(p);
    CHECK(!h.commit(p) && !h.canUndo(), "nothing changed");
    const auto state = [](const Project &x) { return QJsonDocument(x.toJson()).toJson(); };
    const QByteArray start = state(p);

    const auto t = [&]() -> CameraTrack & { return p.shots[0].tracks[0]; };  // every time anew: the history shares the data
    const double pan0 = t().keys[1].v[Pan], tilt0 = t().keys[2].v[Tilt];
    t().keys[1].v[Pan] = 123;
    CHECK(h.commit(p), "pan");
    CHECK(h.entries()[0].changes.size() == 1 && h.entries()[0].changes[0].kind == Change::Kind::KeyValue && h.entries()[0].changes[0].ch == Pan, "one value changed");
    t().keys[2].v[Tilt] = 45;
    h.commit(p);
    for (auto &e : t().segs[0].ease) e = easePresets()[4].ease;
    h.commit(p);
    CHECK(h.entries()[2].changes.size() == 1 && h.entries()[2].changes[0].ch == -1 && h.entries()[2].changes[0].after == easePresets()[4].name, "one curve for all");
    t().segs[1].ease[Zoom] = easePresets()[1].ease;
    h.commit(p);
    CHECK(h.entries()[3].changes.size() == 1 && h.entries()[3].changes[0].ch == Zoom, "curve of one channel");

    // A single old value, everything else as it is.
    Project q = p;
    CHECK(applyChange(h.entries()[0].changes[0], h.entries()[0].before, &q), "recall");
    CHECK(q.shots[0].tracks[0].keys[1].v[Pan] == pan0 && q.shots[0].tracks[0].keys[2].v[Tilt] == 45, "only the pan went back");
    CHECK(applyChange(h.entries()[1].changes[0], h.entries()[1].before, &q) && q.shots[0].tracks[0].keys[2].v[Tilt] == tilt0, "and the tilt");

    // Undo and redo leave the list alone; a new change ends the redo.
    const QByteArray end = state(p);
    Project u;
    while (h.canUndo()) u = h.undo().before;
    CHECK(state(u) == start && h.entries().size() == 4, "undone to the start, history complete");
    while (h.canRedo()) u = h.redo().after;
    CHECK(state(u) == end, "redone to the end");
    u = h.undo().before;
    u.shots[0].name = "Two";
    h.commit(u);
    CHECK(!h.canRedo() && h.entries().size() == 5 && h.entries()[4].changes[0].kind == Change::Kind::ShotName, "a new change after undo");

    // A deleted preset and a deleted camera come back.
    Project d = u;
    d.shots.clear();
    h.commit(d);
    CHECK(applyChange(h.entries()[5].changes[0], h.entries()[5].before, &d) && d.shots.size() == 1 && d.shots[0].tracks.size() == 1, "preset is back");
    Project e = u;
    e.cameras.clear();
    e.shots[0].tracks.clear();
    h.reset(u);
    h.commit(e);
    for (const Change &c : h.entries()[0].changes) CHECK(applyChange(c, u, &e), "camera and its move: %s", qPrintable(c.what));
    CHECK(state(e) == state(u), "all as before");
    CHECK(!applyChange(h.entries()[0].changes.last(), u, &d) || d.cameras.size() == 1, "no crash");

    // Values that have no place any more are refused.
    Project f;
    Change c;
    c.kind = Change::Kind::KeyValue;
    c.shot = "one";
    c.camera = u.cameras[0].id;
    c.index = 0;
    c.ch = Pan;
    CHECK(!applyChange(c, u, &f), "no such preset");

    // Saved and loaded.
    h.reset(u);
    u.shots[0].tracks[0].keys[0].v[Zoom] += 50;
    h.commit(u);
    u.shots[0].tracks[0].keys[2].t += 1;
    h.commit(u);
    History g;
    g.reset(u);
    g.entriesFromJson(h.toJson());
    CHECK(g.entries().size() == 2 && !g.canUndo() && g.entries()[1].changes.size() == 1 && g.entries()[1].changes[0].kind == Change::Kind::KeyTime
              && state(g.entries()[0].before) == state(h.entries()[0].before) && state(g.entries()[1].before) == state(h.entries()[1].before), "history from the file");
    g.entriesFromJson(QStringLiteral("nonsense"));
    CHECK(g.entries().isEmpty(), "broken history is ignored");
}

static void testReversed()
{
    Shot shot;
    shot.id = "s";
    CameraTrack t = makeTrack();
    t.keys[1].smooth = true;
    t.segs[0].ease[Zoom] = {0.1, 0.3, 0.4, 0.9};  // not symmetric
    for (int k = 0; k < 3; ++k) t.keys[k].v[Iris] = 3 + 2 * k;
    t.setChannelEnabled(Iris, true);
    t.setChannelEnabled(Saturation, true);
    t.automation[Saturation] = {{0, 100}, {2.5, 100}, {3.5, 140}, {6, 120}};
    t.applySmoothKeys();
    CameraTrack late = t;  // starts after and ends before the others
    late.cameraId = "b";
    late.removeKey(2);
    late.keys[0].t = 1;
    shot.tracks = {t, late};
    const double total = shot.duration();
    const Shot back = shot.reversed();
    CHECK(back.backwards && std::abs(back.duration() - total) < 1e-9 && back.id == shot.id, "duration %f", back.duration());
    double pos = 0, vel = 0;
    for (int i = 0; i < 2; ++i)
        for (double x = 0; x <= total; x += 0.01) {
            ChValues p, v, q, u;
            shot.tracks[i].sample(x, p, v);
            back.tracks[i].sample(total - x, q, u);
            for (int ch : {Pan, Tilt, Zoom, Iris, Saturation}) {
                const double scale = std::max(1.0, std::abs(p[ch]));
                pos = std::max(pos, std::abs(p[ch] - q[ch]) / scale);
                if (std::abs(x - t.keys[1].t) > 0.02 && x > 1.02) vel = std::max(vel, std::abs(v[ch] + u[ch]) / std::max(1.0, std::abs(v[ch])));
            }
        }
    CHECK(pos < 1e-5 && vel < 1e-3, "every place and its iris and picture at the mirrored time: %g, speed %g", pos, vel);
    const Shot twice = back.reversed();
    CHECK(!twice.backwards && std::abs(twice.tracks[0].valuesAt(1.7)[Zoom] - t.valuesAt(1.7)[Zoom]) < 1e-6, "twice is the original");
    CHECK(!back.toJson().contains("backwards"), "never saved");
}

// Forwards, then backwards: along the same way, the picture changing at the same places.
static void testReverseRun()
{
    CameraConfig cfg = makeDefaultCamera(Protocol::Simulator);
    SimDriver sim(cfg);
    sim.open();
    Executor ex;
    ex.setDriver(cfg.id, &sim);
    Shot shot;
    shot.id = "s";
    CameraTrack t = makeTrack();
    t.cameraId = cfg.id;
    t.keys[1].smooth = true;
    for (int k = 0; k < 3; ++k) t.keys[k].v[Saturation] = 80 + 30 * k;
    t.setChannelEnabled(Saturation, true);
    t.applySmoothKeys();
    shot.tracks.push_back(t);
    bool finished = false;
    double worst[kChannelCount] = {};
    QObject::connect(&ex, &Executor::finished, [&] { finished = true; });
    const auto run = [&](const Shot &s) {
        finished = false;
        ex.take(s);
        const double until = nowSec() + 40;
        double first = -1;
        while (!finished && nowSec() < until) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
            if (ex.state() != Executor::State::Running) continue;
            if (first < 0) first = ex.shotTime();
            const ChValues want = t.valuesAt(ex.shotTime());
            for (int ch : {Pan, Tilt, Zoom, Saturation}) worst[ch] = std::max(worst[ch], std::abs(sim.truePosition(ch) - want[ch]));
        }
        CHECK(finished, "run ends");
        return first;
    };
    QTimer tick;
    tick.start(5);
    CHECK(run(shot) < 0.2 && !ex.backwards(), "from the start");
    std::fill(std::begin(worst), std::end(worst), 0.0);
    const double began = nowSec();
    CHECK(run(shot.reversed()) > shot.duration() - 0.2 && ex.backwards(), "from the end");
    std::printf("backwards: %.1f s for %.1f s, pan off by at most %.1f, tilt %.1f, zoom %.0f, saturation %.1f\n",
                nowSec() - began, shot.duration(), worst[Pan], worst[Tilt], worst[Zoom], worst[Saturation]);
    CHECK(worst[Pan] < 40 && worst[Saturation] <= 12, "stays on the way");
    CHECK(std::abs(sim.truePosition(Pan) - t.keys[0].v[Pan]) < 5 && sim.truePosition(Saturation) == 80, "back at the start");
    const double at = sim.truePosition(Pan);
    ex.holdAtStart(shot);
    CHECK(ex.state() == Executor::State::Ready, "ready without a move");
    CHECK(run(shot) < 0.2 && at != sim.truePosition(Pan), "and forwards again");
}

static void testVisca()
{
    CHECK(ViscaDriver::gainsFromKelvin(3000) == std::make_pair(3, 198) && ViscaDriver::gainsFromKelvin(7100) == std::make_pair(137, 5), "gain table ends");
    for (int k = 3010; k <= 7100; k += 10) {
        const auto a = ViscaDriver::gainsFromKelvin(k - 10), b = ViscaDriver::gainsFromKelvin(k);
        CHECK(b.first >= a.first && b.first - a.first <= 2 && b.second <= a.second && a.second - b.second <= 2, "gains change evenly at %d K", k);
    }
    CHECK(ViscaDriver::nibbles16(0x1234) == QByteArray("\x01\x02\x03\x04", 4), "nibbles");
    CHECK(ViscaDriver::nibbles16(-1) == QByteArray("\x0F\x0F\x0F\x0F", 4), "negative");
    CHECK(ViscaDriver::fromNibbles(QByteArray("\x0F\x0F\x0F\x0E", 4), 0, true) == -2, "signed");
    CHECK(ViscaDriver::fromNibbles(QByteArray("\x04\x00\x00\x00", 4), 0, false) == 0x4000, "unsigned");
    CHECK(ViscaDriver::wbCodeFromKelvin(2400) == 0x0C && ViscaDriver::wbCodeFromKelvin(5000) == 0x04
          && ViscaDriver::wbCodeFromKelvin(5600) == 0x27 && ViscaDriver::wbCodeFromKelvin(7100) == 0x33, "white balance codes");
    for (int k = 2400; k <= 7100; k += 100)
        CHECK(ViscaDriver::kelvinFromWbCode(ViscaDriver::wbCodeFromKelvin(k)) == k, "white balance %d K", k);
    for (int code : {0x00, 0x03, 0x05}) CHECK(ViscaDriver::kelvinFromWbCode(code) == 0, "mode %d is no temperature", code);
}

static void testQuantizer()
{
    ChannelCalibration c;
    c.speeds = {10, 20, 40, 80};
    SpeedQuantizer q;
    for (double want : {5.0, 15.0, 30.0, 70.0, -25.0}) {
        q.reset();
        double sum = 0;
        for (int i = 0; i < 1000; ++i) sum += SpeedQuantizer::speedOf(q.pick(want, c), c);
        CHECK(std::abs(sum / 1000 - want) < 0.2, "average %f for %f", sum / 1000, want);
    }
    q.reset();
    CHECK(q.pick(500, c) == 4 && q.pick(-500, c) == -4, "saturate");
}

// A camera that knows only some functions, answered like a real one: acknowledge, then complete.
static void testProbe()
{
    QTcpServer server;
    server.listen(QHostAddress::LocalHost);
    QTcpSocket *peer = nullptr;
    QByteArray buf;
    const QSet<int> refused{0x4C, 0x4F}, silent{0x51}, unreadable{0x4A};
    QHash<int, int> written;
    int gainCommands = 0, overlaps = 0, shutters = 0;
    bool busy = false;
    QObject::connect(&server, &QTcpServer::newConnection, [&] {
        peer = server.nextPendingConnection();
        QObject::connect(peer, &QTcpSocket::readyRead, [&] {
            buf += peer->readAll();
            for (int i; (i = buf.indexOf('\xFF')) >= 0; buf.remove(0, i + 1)) {
                const QByteArray m = buf.left(i);
                if (m.size() < 4) continue;
                const int op = quint8(m[3]);
                if (busy) ++overlaps;
                if (op == 0x4A && m[1] == 0x01) ++shutters;
                if (op == 0x4C && m[1] == 0x01) ++gainCommands;
                if (silent.contains(op)) continue;
                if (refused.contains(op) || (m[1] == 0x09 && unreadable.contains(op))) {
                    peer->write(QByteArray::fromHex("906002FF"));
                } else if (m[1] == 0x09) {
                    if (m[2] == 0x06) peer->write(QByteArray::fromHex("90500000000000000000FF"));
                    else if (op == 0x39) peer->write(QByteArray::fromHex("90500BFF"));
                    else if (op == 0x35) peer->write(QByteArray::fromHex("905000FF"));
                    else peer->write(QByteArray::fromHex("905000000009FF"));
                } else {
                    written[op] = m.size() > 4 ? quint8(m[m.size() - 1]) : 0;
                    busy = true;
                    peer->write(QByteArray::fromHex("9041FF"));
                    // The end of the command, late: it must not count for the next one.
                    QTimer::singleShot(120, peer, [&] {
                        busy = false;
                        peer->write(QByteArray::fromHex("9051FF"));
                    });
                }
            }
        });
    });
    CameraConfig cfg = makeDefaultCamera(Protocol::ViscaTcp);
    cfg.host = "127.0.0.1";
    cfg.port = server.serverPort();
    cfg.unsupported[Contrast] = true;  // an earlier finding that is no longer true
    ViscaDriver cam(cfg);
    cam.open();
    QEventLoop loop;
    const auto wait = [&](int ms) { QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec(); };
    wait(500);
    CHECK(cam.isOnline(), "connected");
    Calibrator cal(&cam);
    bool done = false, ok = false;
    QString summary;
    QObject::connect(&cal, &Calibrator::finished, [&](bool o, const QString &s) { done = true; ok = o; summary = s; });
    cal.start({});
    for (int i = 0; i < 200 && !done; ++i) wait(100);
    CHECK(done && ok, "probe finished: %s", qPrintable(summary));
    std::printf("%s\n", summary.toUtf8().constData());
    for (int ch = 0; ch < kChannelCount; ++ch)
        CHECK(cal.result().unsupported[ch] == (ch == Gain || ch == Hue || ch == Wdr), "%s", channelKey(ch));
    CHECK(written[0x42] == 9 && written[0x35] == 0, "the camera keeps its values: %d, white balance %d", written[0x42], written[0x35]);
    CHECK(cam.exposure() == Exposure::IrisPriority, "exposure mode is read");

    // What the camera does not know is not sent.
    const int before = gainCommands;
    cam.setPoint(Gain, 5);
    cam.setPoint(Shutter, 7);
    ChFlags en{};
    en[Shutter] = true;
    cam.prepareModes(en);
    wait(200);
    CHECK(gainCommands == before && written[0x4A] == 7 && written[0x39] == 3, "shutter %d, exposure %d", written[0x4A], written[0x39]);

    // An answer asked for before a value was set does not bring the old value back.
    cam.setPoint(Iris, 3);
    wait(200);
    cam.requestPosition(Iris);
    cam.setPoint(Iris, 9);
    bool back = false;
    for (int i = 0; i < 30; ++i) {
        wait(10);
        cam.requestPosition(Iris);
        back = back || cam.value(Iris) != 9;
    }
    CHECK(!back && written[0x4B] == 9, "iris %f, written %d", cam.value(Iris), written[0x4B]);

    // A control turned quickly while the values are read: nothing is sent before the camera is done,
    // and the last value arrives.
    wait(500);
    overlaps = shutters = 0;
    for (int i = 0; i <= 48; ++i) {
        cam.setPoint(Shutter, i % 17);
        cam.setPoint(Iris, i % 12);
        for (int ch = 0; ch < kChannelCount; ++ch) cam.requestPosition(ch);
        wait(30);
    }
    wait(1500);
    CHECK(overlaps == 0, "%d messages while the camera was busy", overlaps);
    CHECK(written[0x4A] == 48 % 17 && written[0x4B] == 0 && shutters > 2 && shutters < 12, "shutter %d (%d times), iris %d", written[0x4A], shutters, written[0x4B]);
    cam.close();
}

static void testCalibration()
{
    CameraConfig cfg = makeDefaultCamera(Protocol::Simulator);
    SimDriver sim(cfg);
    sim.open();
    ChFlags missing{};
    missing[Iris] = missing[Wdr] = true;
    sim.setMissing(missing);
    Calibrator cal(&sim);
    bool done = false, ok = false;
    QString summary;
    QObject::connect(&cal, &Calibrator::finished, [&](bool o, const QString &s) { done = true; ok = o; summary = s; });
    cal.start({Pan, Zoom});
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] { if (done) loop.quit(); });
    poll.start(50);
    QTimer::singleShot(240000, &loop, &QEventLoop::quit);
    loop.exec();
    CHECK(done && ok, "calibration finished: %s", qPrintable(summary));
    if (!ok) return;
    const CameraConfig &r = cal.result();
    CHECK(r.unsupported == missing, "unsupported functions: %s", qPrintable(summary));
    double worst = 0;
    for (int ch : {Pan, Zoom}) {
        for (int k = 1; k <= r.cal[ch].speeds.size(); ++k) {
            const double truth = sim.trueSpeed(ch, k);
            const double err = std::abs(r.cal[ch].speeds[k - 1] - truth) / truth;
            // Non-decreasing fix-up can lift a level above its true speed; allow that.
            if (k == 1 || sim.trueSpeed(ch, k) >= sim.trueSpeed(ch, k - 1)) worst = std::max(worst, err);
            std::printf("  %s L%d measured %.1f true %.1f (%.1f %%)\n", fh::channelKey(ch), k, r.cal[ch].speeds[k - 1], truth, err * 100);
        }
    }
    std::printf("calibration worst speed error %.1f %%\n%s\n", worst * 100, qPrintable(summary));
    CHECK(worst < 0.10, "calibration error %f", worst);
    for (int ch : {Pan, Zoom}) std::printf("  %s delay %.0f ms (true 30, plus speeding up by one unit)\n", channelKey(ch), r.cal[ch].delay * 1000);
    CHECK(r.cal[Pan].delay > 0.03 && r.cal[Pan].delay < 0.085 && r.cal[Zoom].delay > 0.02 && r.cal[Zoom].delay < 0.07, "pan delay %f", r.cal[Pan].delay);
    CHECK(std::abs(r.rangeMax[Zoom] - 16384) < 50 && r.rangeMin[Zoom] < 50, "zoom range %f..%f", r.rangeMin[Zoom], r.rangeMax[Zoom]);
}

static void runShot(const char *label, CameraConfig cfg, bool dither)
{
    SimDriver sim(cfg);
    sim.open();
    Executor ex;
    ExecutorOptions o;
    o.dither = dither;
    ex.setOptions(o);
    ex.setDriver(cfg.id, &sim);

    Shot shot;
    shot.id = "s";
    shot.name = "test";
    CameraTrack tr = makeTrack();
    tr.cameraId = cfg.id;
    tr.keys[1].smooth = true;
    // Picture changes run along with the move.
    const double look[3][3] = {{3200, 100, 3}, {4400, 130, 11}, {5600, 80, 6}};
    for (int k = 0; k < 3; ++k) {
        tr.keys[k].v[ColorTemp] = look[k][0];
        tr.keys[k].v[Saturation] = look[k][1];
        tr.keys[k].v[Contrast] = look[k][2];
    }
    for (int ch : {ColorTemp, Saturation, Contrast}) tr.setChannelEnabled(ch, true);
    tr.applySmoothKeys();
    shot.tracks.push_back(tr);
    for (int seg = 0; seg < tr.segs.size(); ++seg)
        CHECK(tr.peakSpeed(seg, Pan) < cfg.cal[Pan].speeds.last() * 0.9, "%s: test move within camera speed (%f)", label, tr.peakSpeed(seg, Pan));

    double sumSq[kChannelCount] = {}, maxErr[kChannelCount] = {}, maxAt[kChannelCount] = {};
    int n = 0;
    QTimer sampler;
    QObject::connect(&sampler, &QTimer::timeout, [&] {
        if (ex.state() != Executor::State::Running) return;
        ChValues p, v;
        tr.sample(ex.time(), p, v);
        for (int ch : {ColorTemp, Contrast}) maxErr[ch] = std::max(maxErr[ch], std::abs(sim.truePosition(ch) - p[ch]));
        for (int ch : {Pan, Tilt, Zoom}) {
            const double e = sim.truePosition(ch) - p[ch];
            sumSq[ch] += e * e;
            if (std::abs(e) > maxErr[ch]) { maxErr[ch] = std::abs(e); maxAt[ch] = ex.time(); }
            if (ch == Pan && qEnvironmentVariableIsSet("FH_TRACE") && n % 5 == 0)
                std::printf("    t=%.2f target %.1f v=%.1f true %.1f err %+.1f\n", ex.time(), p[ch], v[ch], sim.truePosition(ch), e);
        }
        ++n;
    });
    sampler.start(10);
    bool finished = false;
    QObject::connect(&ex, &Executor::finished, [&] { finished = true; });
    ex.take(shot);
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] { if (finished) loop.quit(); });
    poll.start(20);
    QTimer::singleShot(30000, &loop, &QEventLoop::quit);
    loop.exec();
    CHECK(finished, "%s: shot finished", label);
    std::printf("%s: pan rms %.1f max %.1f | tilt rms %.1f max %.1f | zoom rms %.0f max %.0f (units)\n", label,
                std::sqrt(sumSq[Pan] / std::max(1, n)), maxErr[Pan], std::sqrt(sumSq[Tilt] / std::max(1, n)), maxErr[Tilt],
                std::sqrt(sumSq[Zoom] / std::max(1, n)), maxErr[Zoom]);
    std::printf("   max pan error at t=%.2f s, zoom at t=%.2f s\n", maxAt[Pan], maxAt[Zoom]);
    const ChValues &end = tr.keys.last().v;
    for (int ch : {ColorTemp, Saturation, Contrast})
        CHECK(sim.truePosition(ch) == end[ch], "%s: final %s %f", label, channelKey(ch), sim.truePosition(ch));
    std::printf("   color temp max error %.0f K, contrast %.1f\n", maxErr[ColorTemp], maxErr[Contrast]);
    CHECK(maxErr[ColorTemp] < 200 && maxErr[Contrast] < 1.2, "%s: look follows the curve", label);
    CHECK(std::abs(sim.truePosition(Pan) - end[Pan]) < 4, "%s: final pan %f", label, sim.truePosition(Pan));
    CHECK(std::abs(sim.truePosition(Zoom) - end[Zoom]) < 40, "%s: final zoom %f", label, sim.truePosition(Zoom));
    // Pan moves 1000 units: following within ~1.5 degrees (about 22 units) is the goal.
    CHECK(maxErr[Pan] < 30, "%s: pan tracking %f", label, maxErr[Pan]);
}

static void testShot()
{
    // Uncalibrated (spec estimates are off by up to 25 %): feedback has to make up for it.
    runShot("uncalibrated", makeDefaultCamera(Protocol::Simulator), true);
    // Calibrated with the true speeds.
    CameraConfig cfg = makeDefaultCamera(Protocol::Simulator);
    SimDriver probe(cfg);
    for (int ch : {Pan, Tilt, Zoom, Focus})
        for (int k = 1; k <= cfg.cal[ch].speeds.size(); ++k) cfg.cal[ch].speeds[k - 1] = probe.trueSpeed(ch, k);
    runShot("calibrated", cfg, true);
    runShot("calibrated, no dither", cfg, false);
}

// Two cameras that answer differently fast move together, when their delays are known.
static double apart(double delayA, double delayB)
{
    CameraConfig a = makeDefaultCamera(Protocol::Simulator), b = makeDefaultCamera(Protocol::Simulator);
    SimDriver probe(a);
    for (int ch : {Pan, Tilt, Zoom, Focus})
        for (int k = 1; k <= a.cal[ch].speeds.size(); ++k) a.cal[ch].speeds[k - 1] = b.cal[ch].speeds[k - 1] = probe.trueSpeed(ch, k);
    for (int ch : {Pan, Tilt, Zoom}) {
        a.cal[ch].delay = delayA;
        b.cal[ch].delay = delayB;
    }
    SimDriver sa(a), sb(b);
    sa.setLatency(0.03);
    sb.setLatency(0.25);
    sa.open();
    sb.open();
    Executor ex;
    ex.setDriver(a.id, &sa);
    ex.setDriver(b.id, &sb);
    Shot shot;
    shot.id = "two";
    for (const QString &id : {a.id, b.id}) {
        CameraTrack t;
        t.cameraId = id;
        for (double at : {0.0, 5.0}) {
            Keyframe k;
            k.t = at;
            k.v = {at * 160 - 400, at * 20, 2000 + at * 800};
            t.insertKey(k);
        }
        shot.tracks.push_back(t);
    }
    double worst = 0;
    bool done = false;
    QObject::connect(&ex, &Executor::finished, [&] { done = true; });
    ex.take(shot);
    const double end = nowSec() + 30;
    QTimer tick;
    tick.start(5);
    while (!done && nowSec() < end) {
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 5);
        if (ex.state() == Executor::State::Running) worst = std::max(worst, std::abs(sa.truePosition(Pan) - sb.truePosition(Pan)));
    }
    CHECK(done, "two cameras finish");
    return worst;
}

static void testTogether()
{
    const double without = apart(0, 0), with = apart(0.03, 0.25);
    std::printf("two cameras, 30 and 250 ms delay: pan apart by at most %.0f units, with the delays measured %.0f\n", without, with);
    CHECK(with < 12 && with < without / 2, "cameras move together: %f", with);

    // Align: times and curves of one camera for all, longer if one is too slow.
    Project p;
    for (int i = 0; i < 3; ++i) p.cameras.push_back(makeDefaultCamera(Protocol::ViscaUdp));
    Shot s;
    for (int i = 0; i < 3; ++i) {
        CameraTrack t = makeTrack();
        t.cameraId = p.cameras[i].id;
        for (auto &k : t.keys) k.t *= 4;  // slow enough for any camera
        s.tracks.push_back(t);
    }
    s.tracks[1].keys[1].t = 1.0;
    s.tracks[1].keys[2].t = 20.0;
    s.tracks[1].segs[0].ease[Pan] = easePresets()[4].ease;
    s.tracks[2].removeKey(1);
    s.tracks[2].keys[1].t = 2.0;
    Shot two = s;
    two.tracks.removeLast();
    const double length = two.tracks[0].endTime();
    Shot::Alignment r = two.alignTo(0, p);
    CHECK(r.matched == 1 && r.scaled == 0 && !r.stretched, "matched %d scaled %d", r.matched, r.scaled);
    CHECK(two.tracks[1].keys[1].t == two.tracks[0].keys[1].t && two.tracks[1].endTime() == length, "same times");
    CHECK(two.tracks[1].segs[0].ease[Pan] == two.tracks[0].segs[0].ease[Pan], "same curve");
    for (double &v : p.cameras[1].cal[Pan].speeds) v *= 0.1;  // a slow camera
    r = two.alignTo(0, p);
    CHECK(r.stretched && two.duration() > length && two.tracks[0].keys[1].t == two.tracks[1].keys[1].t && two.tracks[0].endTime() == two.tracks[1].endTime(), "longer for both: %f", two.duration());
    for (int i : {0, 1})
        for (int k : {0, 1}) CHECK(two.tracks[i].peakSpeed(k, Pan) <= p.cameras[i].cal[Pan].topSpeed() * 1.001, "now fast enough");
    r = s.alignTo(0, p);
    CHECK(r.matched == 1 && r.scaled == 1 && s.tracks[2].endTime() == s.tracks[0].endTime(), "another number of points: same end");
}

// Following the mouse on the timeline: jumps, a drag, arrival at the exact place, and no overshoot.
static void testFollow()
{
    CameraConfig cfg = makeDefaultCamera(Protocol::Simulator);
    SimDriver sim(cfg);
    sim.open();
    Executor ex;
    ex.setDriver(cfg.id, &sim);
    Shot shot;
    shot.id = "s";
    CameraTrack tr = makeTrack();
    tr.cameraId = cfg.id;
    tr.setChannelEnabled(Focus, true);
    tr.setChannelEnabled(Saturation, true);
    tr.keys[0].v[Saturation] = 100;
    tr.keys[1].v[Saturation] = 120;
    tr.keys[2].v[Saturation] = 80;
    tr.applySmoothKeys();
    shot.tracks.push_back(tr);
    const auto wait = [](double s, const std::function<bool()> &done) {
        const double end = nowSec() + s;
        QTimer tick;
        tick.start(5);
        while (nowSec() < end && !done()) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 5);
        return done();
    };
    wait(1, [] { return false; });
    const auto there = [&](double t, const char *what) {
        const ChValues v = tr.valuesAt(t);
        for (int ch : {Pan, Tilt, Zoom, Focus, Saturation})
            CHECK(std::abs(sim.truePosition(ch) - v[ch]) <= (ch == Zoom ? 40 : ch == Focus ? 10 : 4), "%s: %s at %f, wanted %f", what, channelKey(ch), sim.truePosition(ch), v[ch]);
    };
    const double end = shot.duration();
    const auto idle = [&] { return ex.state() == Executor::State::Idle; };

    // A click far away.
    const double from = sim.truePosition(Pan), target = tr.valuesAt(end)[Pan], dir = target > from ? 1 : -1;
    double over = 0;
    double t0 = nowSec();
    CHECK(ex.followStart(shot, end), "follow starts");
    ex.followEnd();
    CHECK(wait(25, [&] { over = std::max(over, dir * (sim.truePosition(Pan) - target)); return idle(); }), "click arrives");
    std::printf("follow: click, %.0f units in %.1f s, overshoot %.1f\n", std::abs(target - from), nowSec() - t0, over);
    CHECK(over < 10, "overshoot %f", over);
    there(end, "click");

    // Dragged back to the start at the speed of the preset: stays close behind the mouse.
    t0 = nowSec();
    double worst = 0;
    ex.followStart(shot, end);
    wait(end + 1, [&] {
        const double t = std::max(0.0, end - (nowSec() - t0));
        ex.followTo(t);
        worst = std::max(worst, std::abs(sim.truePosition(Pan) - tr.valuesAt(t)[Pan]));
        return t <= 0;
    });
    std::printf("follow: drag, pan at most %.0f units behind\n", worst);
    wait(15, [&] { return false; } );
    CHECK(ex.state() == Executor::State::Following, "held while the button is down");
    there(0, "drag");
    ex.followEnd();
    CHECK(wait(1, idle), "idle after the release");

    // Escape while moving; and a run is not disturbed.
    ex.followStart(shot, end);
    wait(0.6, [] { return false; });
    ex.stop();
    ex.followTo(1.0);
    wait(0.7, [] { return false; });
    const double at = sim.truePosition(Pan);
    wait(0.5, [] { return false; });
    CHECK(ex.state() == Executor::State::Idle && std::abs(sim.truePosition(Pan) - at) < 0.01, "stop ends it");
    ex.cue(shot);
    wait(0.2, [] { return false; });
    CHECK(!ex.startsWhenReady() && !ex.followStart(shot, 1.0), "not during a cue");
    ex.take(shot);
    CHECK(ex.startsWhenReady(), "run while on the way to the start");
    CHECK(wait(25, [&] { return ex.state() == Executor::State::Running; }) && !ex.followStart(shot, 1.0), "runs, and cannot be touched");
    ex.stop();
}

// `fluidhead_tests real <address> [calibration file]`: measures a real camera (it makes large
// moves!) and follows a test move around straight ahead. Brings it back to where it was.
static int testReal(const QString &host, const QString &file)
{
    CameraConfig cfg = makeDefaultCamera(Protocol::ViscaUdp);
    cfg.host = host;
    Project known;
    if (Project::load(file, &known, nullptr) && !known.cameras.isEmpty()) cfg = known.cameras[0];
    ViscaDriver cam(cfg);
    QObject::connect(&cam, &CameraDriver::message, [](const QString &m) { std::printf("! %s\n", m.toUtf8().constData()); });
    cam.open();
    const auto wait = [](double s, const std::function<bool()> &done) {
        const double end = nowSec() + s;
        while (nowSec() < end && !done()) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 5);
        }
        return done();
    };
    QTimer tick;
    tick.start(5);
    if (!wait(3, [&] { return cam.hasValue(Pan) && cam.hasValue(Zoom) && cam.hasValue(Focus); })) {
        std::printf("no answer from %s\n", qPrintable(host));
        return 1;
    }
    const double p0 = cam.value(Pan), t0 = cam.value(Tilt), z0 = cam.value(Zoom);
    if (known.cameras.isEmpty()) {
        Calibrator cal(&cam);
        bool done = false, ok = false;
        QObject::connect(&cal, &Calibrator::finished, [&](bool o, const QString &s) {
            done = true;
            ok = o;
            std::printf("%s\n", s.toUtf8().constData());
        });
        cal.start({Pan, Tilt, Zoom, Focus});
        wait(900, [&] { return done; });
        cam.setFocusManual(false);
        if (!ok) return 1;
        cfg = cal.result();
        for (int ch : {Pan, Tilt, Zoom, Focus}) {
            std::printf("%s range %.0f..%.0f inverted %d speeds", channelKey(ch), cfg.rangeMin[ch], cfg.rangeMax[ch], cfg.cal[ch].inverted);
            for (double s : cfg.cal[ch].speeds) std::printf(" %.0f", s);
            std::printf("\n");
        }
        cam.setConfig(cfg);
        Project p;
        p.cameras.push_back(cfg);
        if (!file.isEmpty()) p.save(file, nullptr);
    }
    Executor ex;
    ex.setDriver(cfg.id, &cam);
    QObject::connect(&ex, &Executor::message, [](const QString &m) { std::printf("! %s\n", m.toUtf8().constData()); });
    Shot shot;
    shot.id = "real";
    CameraTrack tr;
    tr.cameraId = cfg.id;
    const double key[3][5] = {{0, -300, 60, 2000, 500}, {4, 0, 100, 5000, 1000}, {8, 300, 60, 5000, 1500}};
    for (const auto &k : key) {
        Keyframe f;
        f.t = k[0];
        f.v = {k[1], k[2], k[3], k[4]};
        tr.insertKey(f);
    }
    tr.enabled[Focus] = true;
    tr.keys[1].smooth = true;
    tr.applySmoothKeys();
    shot.tracks.push_back(tr);
    double sq[4] = {}, worst[4] = {};
    int n[4] = {};
    QObject::connect(&cam, &CameraDriver::positionReceived, [&](int ch, double v, double at) {
        if (ex.state() != Executor::State::Running || ch > Focus) return;
        const double t = ex.time() - (nowSec() - at);
        if (t < 0 || (ch == Focus && t < 6)) return;  // the focus comes after the zoom (until 4 s)
        const double err = v - tr.valuesAt(t)[ch];
        sq[ch] += err * err;
        ++n[ch];
        worst[ch] = std::max(worst[ch], std::abs(err));
        if (qEnvironmentVariableIsSet("FH_TRACE")) std::printf("  %s %.3f %.0f %.1f\n", channelKey(ch), t, v, err);
    });
    bool finished = false;
    QObject::connect(&ex, &Executor::finished, [&] { finished = true; });
    ex.take(shot);
    wait(40, [&] { return finished; });
    for (int ch : {Pan, Tilt, Zoom, Focus})
        std::printf("%s: rms %.1f max %.1f end %+.0f (%d reports)\n", channelKey(ch), std::sqrt(sq[ch] / std::max(1, n[ch])), worst[ch],
                    cam.value(ch) - tr.keys.last().v[ch], n[ch]);
    std::printf("fine color temperature: %s\n", cam.hasFineColorTemp() ? "yes" : "no");
    std::printf("round trip %.1f ms, finished %d\n", cam.lastRtt() * 1000, finished);
    cam.setFocusManual(false);
    cam.gotoPanTilt(p0, t0, 8, 8);
    cam.gotoZoom(z0);
    wait(6, [] { return false; });
    return finished ? 0 : 1;
}

// Only finds out what a real camera takes. Nothing moves.
static int probeReal(const QString &host, Protocol protocol)
{
    CameraConfig cfg = makeDefaultCamera(protocol);
    cfg.host = host;
    const auto cam = std::make_unique<ViscaDriver>(cfg);
    cam->open();
    QEventLoop loop;
    const auto wait = [&](int ms) { QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec(); };
    wait(1500);
    Calibrator cal(cam.get());
    bool done = false, ok = false;
    QObject::connect(&cal, &Calibrator::finished, [&](bool o, const QString &s) {
        done = true;
        ok = o;
        std::printf("%s\n", s.toUtf8().constData());
    });
    cal.start({});
    for (int i = 0; i < 900 && !done; ++i) wait(100);
    for (int ch = 0; ch < kChannelCount; ++ch)
        std::printf("%-10s %s  value %s\n", channelKey(ch), cal.result().unsupported[ch] ? "NO " : "yes",
                    cam->hasValue(ch) ? qPrintable(QString::number(cam->value(ch))) : "-");
    std::printf("exposure mode %d\n", int(cam->exposure()));
    cam->close();
    return ok ? 0 : 1;
}

// Runs the gain of a real camera up and back, then returns it to iris priority. Nothing moves.
static int gainReal(const QString &host)
{
    CameraConfig cfg = makeDefaultCamera(Protocol::ViscaUdp);
    cfg.host = host;
    const auto cam = std::make_unique<ViscaDriver>(cfg);
    cam->open();
    QEventLoop loop;
    const auto wait = [&](int ms) { QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec(); };
    wait(3000);
    Shot s;
    s.id = "gain";
    CameraTrack tr = makeTrack();
    tr.cameraId = cfg.id;
    tr.enabled.fill(false);
    const double gains[3] = {0, 12, 0};
    for (int i = 0; i < 3; ++i) {
        tr.keys[i].t = i * 4.0;
        tr.keys[i].v[Gain] = gains[i];
    }
    tr.setChannelEnabled(Gain, true);
    s.tracks = {tr};
    Executor ex;
    QObject::connect(cam.get(), &CameraDriver::positionReceived, [&](int ch, double v, double) {
        if (ch == Gain && ex.state() == Executor::State::Running) std::printf("gain %.2f %.0f\n", ex.time(), v);
    });
    ex.setDriver(cfg.id, cam.get());
    ex.cue(s);
    for (int i = 0; i < 50 && ex.state() != Executor::State::Ready; ++i) wait(100);
    wait(1000);
    std::printf("run %d\n", int(ex.state()));
    std::fflush(stdout);
    ex.take(s);
    for (int i = 0; i < 120 && ex.state() != Executor::State::Idle; ++i) wait(100);
    ex.stop();
    cam->setPoint(Gain, 0);
    cam->setExposure(Exposure::IrisPriority);
    wait(500);
    cam->close();
    return 0;
}

// Turns the gain control of a real camera quickly for some seconds, as the window does it: a value
// every 30 ms while all the others are read. Nothing moves.
static int knobReal(const QString &host, int seconds)
{
    CameraConfig cfg = makeDefaultCamera(Protocol::ViscaUdp);
    cfg.host = host;
    const auto cam = std::make_unique<ViscaDriver>(cfg);
    QObject::connect(cam.get(), &CameraDriver::message, [](const QString &m) { std::printf("! %s\n", m.toUtf8().constData()); });
    cam->open();
    QEventLoop loop;
    const auto wait = [&](int ms) { QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec(); };
    wait(3000);
    if (!cam->isOnline()) return 1;
    const double iris = cam->value(Iris), shutter = cam->value(Shutter);
    int answers = 0;
    QObject::connect(cam.get(), &CameraDriver::positionReceived, [&](int ch, double, double) { answers += ch == Zoom; });
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        for (int ch = 0; ch < kChannelCount; ++ch) cam->requestPosition(ch);
        cam->requestExposure();
    });
    poll.start(150);
    cam->setExposure(Exposure::Manual);
    const double end = nowSec() + seconds;
    double second = nowSec();
    for (int i = 0; nowSec() < end && cam->isOnline(); ++i) {
        cam->setPoint(Gain, std::abs(i % 40 - 20));
        if (i % 3 == 0) cam->setPoint(Shutter, 3 + i / 3 % 6);
        if (i % 3 == 1) cam->setPoint(Iris, 4 + i / 3 % 8);
        wait(30);
        if (nowSec() - second > 2.0) {
            second += 2.0;
            std::printf("zoom read %d times, exposure mode %d\n", answers, int(cam->exposure()));
            std::fflush(stdout);
            answers = 0;
        }
    }
    const bool ok = cam->isOnline();
    cam->setPoint(Gain, 0);
    cam->setPoint(Shutter, shutter);
    cam->setExposure(Exposure::IrisPriority);
    wait(1500);
    cam->setPoint(Iris, iris);
    wait(1500);
    std::printf(ok && cam->isOnline() ? "still answers: iris %.0f shutter %.0f\n" : "NO ANSWER %.0f %.0f\n", cam->value(Iris), cam->value(Shutter));
    cam->close();
    return 0;
}

// ---------------------------------------------------------------- Panasonic (picture cut out of a wide one)

static bool waitFor(const std::function<bool()> &done, int ms)
{
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] { if (done()) loop.quit(); });
    poll.start(5);
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    if (!done()) loop.exec();
    return done();
}

// Answers like an AW-UE4: one request per connection, 35-65 ms each, the frame follows on the way.
struct FakeUe4 : QTcpServer {
    CropModel frame;
    QHash<QByteArray, QByteArray> set{{"OSF", "0"}, {"OSD:48", "32"}, {"OSD:69", "04"}, {"OSJ:06", "003C"}, {"OGU", "08"},
                                      {"OCG", "08"}, {"OAW", "0"}, {"ODT", "2"}, {"OSD:50", "2"}, {"OSE:33", "0"}, {"OSE:77", "0"}};
    QList<QByteArray> got;
    bool mute = false;
    FakeUe4()
    {
        frame.reset(nowSec());
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = nextPendingConnection()) {
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                connect(s, &QTcpSocket::readyRead, this, [this, s] { answer(s, s->readAll()); });
            }
        });
        listen(QHostAddress::LocalHost);
    }
    static double step(int v, double a, double b, double c)
    {
        const int d = std::abs(v - 50);
        return (v < 50 ? -1 : 1) * (d == 0 ? 0 : d < 17 ? a : d < 33 ? b : c);
    }
    void answer(QTcpSocket *s, const QByteArray &ask)
    {
        if (mute) return;
        const double now = nowSec();
        frame.advance(now);
        QByteArray out;
        int wait = 17;
        const QByteArray cmd = ask.mid(ask.indexOf("cmd=") + 4, ask.indexOf("&res") - ask.indexOf("cmd=") - 4);
        if (ask.contains("camdata")) {
            out = "p1\r\nOID:AW-UE4\r\n";
            for (auto it = set.cbegin(); it != set.cend(); ++it) out += it.key() + (it.value().size() > 1 && it.key() != "OSD:69" ? ":0x" : ":") + it.value() + "\r\n";
        } else if (ask.contains("aw_ptz")) {
            wait = 35 + std::rand() % 30;
            const double at = now + 0.036 + (std::rand() % 16) * 1e-3;  // the pictures come every 17 ms
            const QByteArray c = cmd.mid(3);
            if (c.startsWith("PTS")) frame.command(at, step(c.mid(3, 2).toInt(), 75, 225, 375), step(c.mid(5, 2).toInt(), 50, 150, 250));
            else if (c.startsWith("Z")) frame.commandZoom(at, step(c.mid(1).toInt(), 187.5, 187.5, 3125));
            else if (c == "APC80008000") frame.commandHome(at + 0.3);
            got << c;
            out = c;
        } else {
            const qsizetype colon = cmd.lastIndexOf(':');
            QByteArray key = cmd.left(colon), v = cmd.mid(colon + 1);
            if (key == "XSF") set["OSF"] = QByteArray::number(v.toInt() - 1);
            else if (key == "OGU" && set["OSF"] != "2") out = "ER3:OGU";
            else set[key] = v;
            if (out.isEmpty()) out = cmd;
            got << cmd;
        }
        QTimer::singleShot(wait, s, [s, out] {
            s->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\nConnection: close\r\n\r\n" + out);
            s->disconnectFromHost();
        });
    }
    double off(const double *want) const
    {
        return std::max({std::abs(frame.pos[0] - want[0]), std::abs(frame.pos[1] - want[1]), std::abs(frame.pos[2] - want[2]) / 3.0});
    }
};

static void testPanasonic()
{
    FakeUe4 cam;
    CameraConfig cfg = makeDefaultCamera(Protocol::Panasonic);
    cfg.host = QStringLiteral("127.0.0.1");
    cfg.port = cam.serverPort();
    cfg = CameraConfig::fromJson(cfg.toJson());
    CHECK(cfg.steady() && cfg.cal[Pan].speeds.size() == 3 && cfg.unsupported[Iris] && !cfg.unsupported[Gain], "kept in the project file");
    CameraConfig other = makeDefaultCamera(Protocol::ViscaUdp);
    const QString id = other.id;
    other.changeProtocol(Protocol::Panasonic);
    CHECK(other.id == id && other.rangeMax[Pan] == 400 && other.unsupported[Focus], "changed from VISCA");
    other.changeProtocol(Protocol::ViscaTcp);
    CHECK(other.cal[Pan].speeds.size() == 24 && !other.unsupported[Focus], "and back");

    PanasonicDriver d(cfg);
    QStringList said;
    QObject::connect(&d, &CameraDriver::message, [&](const QString &m) { said << m; });
    d.open();
    CHECK(waitFor([&] { return d.isOnline(); }, 3000), "connected");
    CHECK(!d.hasValue(Pan) && d.hasValue(Shutter) && d.value(Shutter) == 1 && d.value(Saturation) == 100 && d.value(Brightness) == 4 &&
              d.exposure() == Exposure::Auto && d.whiteBalance() == WhiteBalance::Auto, "read: shutter %f", d.value(Shutter));
    CHECK(cam.got.isEmpty(), "connecting moved or changed something");

    // Settings.
    d.setExposure(Exposure::Manual);
    d.setPoint(Gain, 4);
    d.setPoint(Shutter, 5);
    d.setPoint(Saturation, 200);
    d.setPoint(Contrast, 9);
    d.setPoint(ColorTemp, 3000);
    waitFor([&] { return cam.got.size() >= 6; }, 2000);
    waitFor([] { return false; }, 1300);  // one more look at the settings
    CHECK(cam.set["OSF"] == "2" && cam.set["OGU"] == "14" && cam.set["OSJ:06"] == "03E8" && cam.set["OCG"] == "0D" && cam.set["OSD:50"] == "4" && cam.set["OAW"] == "4",
          "sent: %s", cam.got.join(' ').constData());
    CHECK(d.exposure() == Exposure::Manual && d.value(Gain) == 4 && d.value(Contrast) == 4 && d.value(ColorTemp) == 3200, "and read again");
    CHECK(said.filter(QStringLiteral("ER3")).isEmpty(), "refused: %s", qPrintable(said.join(' ')));

    // Absolute moves: home first, as nobody knows where the frame is.
    cam.got.clear();
    const double places[][3] = {{200, -80, 800}, {-300, 150, 1000}, {-40, 30, 400}, {395, 220, 990}, {0, 0, 0}, {60, -30, 250}, {61, -30, 250}, {390, -215, 1000}, {100, -56, 250}};
    for (const auto &p : places) {
        d.gotoPanTilt(p[0], p[1], 3, 3);
        d.gotoZoom(p[2]);
        const double t0 = nowSec();
        CHECK(waitFor([&] { return !d.moving(); }, 12000), "never arrives");
        const double took = nowSec() - t0;
        waitFor([] { return false; }, 120);
        cam.frame.advance(nowSec());
        std::printf("  to %4.0f %4.0f %4.0f: off by %.1f %.1f %.1f after %.1f s\n", p[0], p[1], p[2], cam.frame.pos[0] - p[0], cam.frame.pos[1] - p[1], cam.frame.pos[2] - p[2], took);
        // The pictures come every 17 ms: each fast move may add up to 5.6 to what is not known.
        CHECK(cam.off(p) < 12.0, "place missed by %f", cam.off(p));
    }
    CHECK(cam.got.first() == "APC80008000" && cam.got.count("APC80008000") == 1, "home once");

    // By hand, and a stop right after.
    d.gotoHome();
    waitFor([&] { return !d.moving(); }, 2000);
    d.driveZoom(1);
    waitFor([] { return false; }, 1000);
    d.drivePanTilt(1, -1);
    waitFor([] { return false; }, 400);
    d.stopAll();
    CHECK(waitFor([&] { return !d.moving(); }, 1000), "stops");
    waitFor([] { return false; }, 120);
    cam.frame.advance(nowSec());
    d.requestPosition(Pan);
    d.requestPosition(Zoom);
    waitFor([] { return false; }, 30);
    const double told[3] = {d.value(Pan), d.value(Tilt), d.value(Zoom)};
    CHECK(cam.off(told) < 6.0 && told[0] > 10 && told[1] < -5 && cam.frame.vel[0] == 0 && cam.frame.vel[2] == 0, "by hand: %f %f %f", told[0], told[1], told[2]);

    // A shot: slow pan while zooming in, then the zoom out again.
    Project project;
    project.cameras.push_back(cfg);
    Shot shot;
    shot.name = QStringLiteral("ue4");
    CameraTrack tr;
    tr.cameraId = cfg.id;
    Keyframe k;
    k.v.fill(std::numeric_limits<double>::quiet_NaN());
    k.t = 0; k.v[Pan] = 0; k.v[Tilt] = 0; k.v[Zoom] = 300; k.v[Saturation] = 60;
    tr.insertKey(k);
    k.t = 3; k.v[Pan] = 180; k.v[Tilt] = 60; k.v[Zoom] = 800; k.v[Saturation] = 140;
    tr.insertKey(k);
    k.t = 6; k.v[Pan] = 40; k.v[Tilt] = 0; k.v[Zoom] = 500;
    tr.insertKey(k);
    tr.enabled[Saturation] = true;
    shot.tracks.push_back(tr);
    CHECK(!tr.tooFast(0, Pan, cfg) && !tr.tooFast(1, Zoom, cfg) && std::isinf(tr.longestTime(0, cfg)), "limits");
    Executor exec;
    exec.setDriver(cfg.id, &d);
    bool done = false;
    QObject::connect(&exec, &Executor::finished, [&] { done = true; });
    QObject::connect(&exec, &Executor::message, [](const QString &m) { std::printf("  %s\n", qPrintable(m)); });
    exec.cue(shot);
    CHECK(waitFor([&] { return exec.state() == Executor::State::Ready; }, 8000), "cue");
    cam.frame.advance(nowSec());
    CHECK(cam.off(shot.tracks[0].keys[0].v.data()) < 6.0, "start");
    cam.got.clear();
    exec.take(shot);
    CHECK(waitFor([&] { return exec.state() == Executor::State::Running && exec.time() >= 2.95; }, 8000), "first half");
    cam.frame.advance(nowSec());
    CHECK(cam.off(shot.tracks[0].keys[1].v.data()) < 8.0, "point 1: %f %f %f", cam.frame.pos[0], cam.frame.pos[1], cam.frame.pos[2]);
    CHECK(waitFor([&] { return done; }, 9000), "finished");
    cam.frame.advance(nowSec());
    CHECK(cam.off(shot.tracks[0].keys[2].v.data()) < 6.0 && cam.set["OCG"] == "0C", "end: %f %f %f %s", cam.frame.pos[0], cam.frame.pos[1], cam.frame.pos[2], cam.set["OCG"].constData());
    QList<QByteArray> moves;
    for (const auto &c : cam.got) if (!c.startsWith("OCG")) moves << c;
    std::printf("  shot: %s\n", moves.join(' ').constData());
    CHECK(moves.size() < 24, "many small moves: %d", int(moves.size()));

    // Following the timeline.
    CHECK(exec.followStart(shot, 1.5), "follow");
    exec.followTo(3.0);
    exec.followEnd();
    CHECK(waitFor([&] { return exec.state() == Executor::State::Idle; }, 9000), "follow ends");
    cam.frame.advance(nowSec());
    CHECK(cam.off(shot.tracks[0].keys[1].v.data()) < 6.0, "followed to %f %f %f", cam.frame.pos[0], cam.frame.pos[1], cam.frame.pos[2]);

    // Nobody there any more.
    cam.mute = true;
    CHECK(waitFor([&] { return !d.isOnline(); }, 9000) && !d.hasValue(Pan), "lost");
    cam.mute = false;
    CHECK(waitFor([&] { return d.isOnline(); }, 5000) && !d.hasValue(Pan), "found again, place unknown");
    d.close();
    CHECK(!d.isOnline(), "closed");
}

// ---------------------------------------------------------------- Sony

// VISCA over IP as in Sony's command lists: the BRC-X400 (4 + 4 digits) or the BRC-AM7 (5 + 5).
struct FakeSony : QUdpSocket {
    const bool film;
    const double unit;
    double pan = 0, tilt = 0, zoom = 0, focus = 0x8000;
    QHash<QByteArray, QByteArray> set;   // by the beginning of the question
    QList<QByteArray> got;
    int deaf = 0;                        // questions for the model that get lost
    int unknown = 0;
    explicit FakeSony(bool f) : film(f), unit(f ? 1000.0 : 51.2)
    {
        if (film) {
            set = {{"0534", "02"}, {"7e0175", "02"}, {"0535", "02"}, {"0435", "04"}, {"0442", "00000007"}};
            set["054301"] = "0105070c";  // 5500 K
            set["7e044602"] = set["7e045602"] = "00030d0e";
        } else {
            set = {{"0439", "00"}, {"0435", "00"}, {"0443", "00000800"}, {"0444", "00000800"}, {"0449", "00000004"}, {"044c", "00000001"}, {"044a", "00000100"},
                   {"042c", "0b"}, {"044f", "00000007"}, {"0442", "00000007"}};
            set["044b"] = "00000100";
        }
        bind(QHostAddress::LocalHost, 0);
        connect(this, &QUdpSocket::readyRead, this, [this] {
            while (hasPendingDatagrams()) {
                QByteArray d(int(pendingDatagramSize()), Qt::Uninitialized);
                QHostAddress from;
                quint16 port = 0;
                readDatagram(d.data(), d.size(), &from, &port);
                if (d[0] == 0x02) continue;
                const QByteArray seq = d.mid(4, 4), m = d.mid(9, d.size() - 10).toHex();
                const auto reply = [&](const QByteArray &body) {
                    const QByteArray b = QByteArray::fromHex("90" + body + "ff");
                    writeDatagram(QByteArray::fromHex("0111") + '\0' + char(b.size()) + seq + b, from, port);
                };
                if (m.startsWith("09")) {
                    const QByteArray a = ask(m.mid(2));
                    if (a == "lost") continue;
                    if (a.isEmpty()) ++unknown;
                    reply(a.isEmpty() ? QByteArray("6002") : "50" + a);
                } else {
                    got << m;
                    const bool ok = take(m.mid(2));
                    if (!ok) ++unknown;
                    if (ok) reply("41");
                    reply(ok ? "51" : "6002");
                }
            }
        });
    }
    static QByteArray nib(int v, int digits) { return ViscaDriver::toNibbles(v, digits).toHex(); }
    QByteArray ask(const QByteArray &q)
    {
        if (q == "0002") return deaf-- > 0 ? "lost" : film ? "0001051f010002" : "0001051c010002";
        if (q == "0612") return film ? nib(int(std::lround(pan * unit)), 5) + nib(int(std::lround(tilt * unit)), 5) : nib(int(std::lround(pan * unit)), 4) + nib(int(std::lround(tilt * unit)), 4);
        if (q == "0447") return nib(int(zoom), 4);
        if (q == "0448") return nib(int(focus), 4);
        return set.value(q);
    }
    bool take(const QByteArray &c)
    {
        const QByteArray raw = QByteArray::fromHex(c);
        if (c.startsWith("0602")) {
            const int digits = film ? 5 : 4;
            if (raw.size() != 4 + 2 * digits || raw[2] < 1 || raw[2] > 0x18 || (!film && raw[3] != 0)) return false;
            pan = ViscaDriver::fromNibbles(raw, 4, true, digits) / unit;
            tilt = ViscaDriver::fromNibbles(raw, 4 + digits, true, digits) / unit;
            return true;
        }
        if (c.startsWith("0601")) return raw.size() == 6 && raw[2] >= 1 && raw[2] <= 0x18 && raw[3] >= 1 && raw[3] <= (film ? 0x18 : 0x17);
        if (c.startsWith("0448")) {
            focus = ViscaDriver::fromNibbles(raw, 2, false);
            return focus >= 0x1000 && focus <= 0xF000;
        }
        if (c.startsWith("0447") || c.startsWith("0438") || c.startsWith("0604") || c.startsWith("0410")) return true;
        if (c.startsWith("0407") || (film && c.startsWith("7e0417"))) return film == c.startsWith("7e") || (quint8(raw[2]) & 0xF) < 8;
        if (c.startsWith("0408")) return (quint8(raw[2]) & 0xF) < 8;
        for (auto it = set.begin(); it != set.end(); ++it) {
            if (!c.startsWith(it.key()) || c.size() != it.key().size() + it.value().size()) continue;
            *it = c.mid(it.key().size());
            return true;
        }
        return false;
    }
};

static void testSony()
{
    for (const bool film : {false, true}) {
        FakeSony cam(film);
        cam.pan = 20;
        cam.tilt = -10;
        cam.deaf = 1;
        CameraConfig cfg = makeDefaultCamera(Protocol::ViscaUdp);
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = cam.localPort();
        ViscaDriver d(cfg);
        int identified = 0;
        bool strange = false;
        QObject::connect(&d, &CameraDriver::identified, [&] { ++identified; });
        QObject::connect(&d, &CameraDriver::positionReceived, [&](int ch, double v, double) { strange = strange || (ch == Pan && std::abs(v - 20 * kUnitsPerDegree) > 1.0); });
        d.open();
        CHECK(waitFor([&] { return identified && d.hasValue(Pan) && d.hasValue(Focus); }, 6000), "model read");
        waitFor([] { return false; }, 800);
        CHECK(!strange, "a place in the wrong unit was shown");
        CHECK(std::abs(d.value(Pan) - 288) < 0.5 && std::abs(d.value(Tilt) + 144) < 0.5 && std::abs(d.value(Focus) - 0x800) < 1, "place: %f %f, focus %f", d.value(Pan), d.value(Tilt), d.value(Focus));
        CHECK(d.lacks(ColorTemp) != film && d.lacks(Iris) == film && d.lacks(Wdr) && !d.lacks(RGain), "what it has");
        CHECK(d.exposure() == Exposure::Auto && d.whiteBalance() == WhiteBalance::Auto && d.value(RGain) == 128, "read: %d %d %f", int(d.exposure()), int(d.whiteBalance()), d.value(RGain));
        CHECK(cam.unknown == 0, "%d questions it does not know", cam.unknown);
        // The setup is that of an FMK20SDI, which turns the other way.
        CameraConfig c2 = cfg;
        c2.cal[Tilt].measured = true;
        CHECK(d.suggest(c2) && !c2.cal[Pan].inverted && c2.cal[Pan].speeds.size() == 24 && c2.cal[Tilt].speeds == cfg.cal[Tilt].speeds && c2.unsupported[Wdr], "setup of the model");
        c2.cal[Tilt].measured = false;
        CHECK(d.suggest(c2) && c2.cal[Tilt].speeds.size() == (film ? 24 : 23) && !d.suggest(c2), "and the tilt");
        d.setConfig(c2);

        d.gotoPanTilt(-30 * kUnitsPerDegree, 15 * kUnitsPerDegree, 10, 10);
        d.gotoZoom(0x2000);
        d.gotoFocus(0x0900);
        d.drivePanTilt(24, -23);
        d.drivePanTilt(0, 0);
        d.driveZoom(8);
        d.driveZoom(0);
        d.driveFocus(-8);
        d.driveFocus(0);
        waitFor([] { return false; }, 200);
        CHECK(std::abs(cam.pan + 30) < 0.02 && std::abs(cam.tilt - 15) < 0.02 && cam.focus == 0x9000, "went to %f %f %f", cam.pan, cam.tilt, cam.focus);
        CHECK(cam.got.contains("01040827") && cam.got.contains("01060118170202") && cam.got.contains(film ? "017e04170000000000" : "01040700"), "%s", cam.got.join(' ').constData());

        d.setExposure(Exposure::Manual);
        if (!film) {
            d.setPoint(Iris, 2);
            d.setPoint(Gain, 30);
            d.setPoint(Shutter, 20);
            d.setPoint(GainLimit, 9);
            d.setPoint(Saturation, 120);
            d.setPoint(Hue, 3);
        } else {
            d.setWhiteBalance(WhiteBalance::Temperature);
            d.setPoint(ColorTemp, 3456);
        }
        d.setPoint(RGain, 255);
        d.setPoint(BGain, 0);
        d.setPoint(Sharpness, 5);
        waitFor([] { return false; }, 1500);
        if (film) {
            CHECK(cam.set["0534"] == "03" && cam.set["7e0175"] == "03" && cam.set["0535"] == "03" && cam.set["0435"] == "0a" && cam.set["054301"] == FakeSony::nib(3460, 4)
                      && cam.set["7e045602"] == FakeSony::nib(0, 4) && cam.set["0442"] == "00000005", "%s", cam.got.join(' ').constData());
            for (int ch : {ColorTemp, RGain, BGain}) d.requestPosition(ch);
            d.requestExposure();
            waitFor([] { return false; }, 500);
            CHECK(d.value(ColorTemp) == 3460 && d.value(RGain) == 255 && d.value(BGain) == 0 && d.exposure() == Exposure::Manual && d.whiteBalance() == WhiteBalance::Temperature,
                  "read again: %f %f %f", d.value(ColorTemp), d.value(RGain), d.value(BGain));
        } else {
            CHECK(cam.set["0439"] == "03" && cam.set["044b"] == "00000005" && cam.set["044c"] == "00000101" && cam.set["044a"] == "00000104" && cam.set["042c"] == "09"
                      && cam.set["0449"] == "00000006" && cam.set["044f"] == "00000003" && cam.set["0443"] == "00000f0f", "%s", cam.got.join(' ').constData());
        }
        CHECK(cam.unknown == 0, "%d commands it does not know: %s", cam.unknown, cam.got.join(' ').constData());
        d.close();
    }
}

// ---------------------------------------------------------------- Panasonic, cameras that turn

// An AW-UE80 (old = false) or an AW-HE50 (old = true), after the interface specification.
struct FakePana : QTcpServer {
    const bool old;
    double pos[3] = {0, 0, 0};           // degrees (up and right are more), zoom 0 - 2730
    double vel[3] = {0, 0, 0};
    double goal[3] = {0, 0, 0};
    bool going[3] = {};
    double last = nowSec(), lastCommand = 0, closest = 10;
    int focus = 0x800, iris = 0xFFF, unknown = 0;
    bool autoFocus = false, mute = false;
    QHash<QByteArray, QByteArray> set;
    QList<QByteArray> got;
    QSet<QByteArray> hexed{"OGU", "OSH", "OSD:48", "OSJ:06", "OCG", "OSJ:0B"};

    explicit FakePana(bool o) : old(o)
    {
        if (old) set = {{"OID", "AW-HE50"}, {"ORS", "1"}, {"OGU", "80"}, {"OSH", "0"}, {"OAW", "0"}, {"ORI", "096"}, {"OBI", "096"}, {"OSD:B0", "03"}, {"OSD:48", "32"}, {"ODT", "1"}, {"OSE:33", "0"}, {"OSD:69", "01"}};
        else set = {{"OID", "AW-UE80"}, {"ORS", "1"}, {"OGU", "80"}, {"OSJ:03", "0"}, {"OSJ:06", "003C"}, {"OSH", "0"}, {"OAW", "0"}, {"OSG:39", "800"}, {"OSG:3A", "800"}, {"OSI:20", "015E0:0"},
                    {"OSD:B0", "80"}, {"OSD:48", "32"}, {"OSJ:0B", "80"}, {"ODT", "1"}, {"OSE:33", "0"}, {"OSD:69", "01"}, {"OSE:77", "0"}};
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = nextPendingConnection()) {
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                connect(s, &QTcpSocket::readyRead, this, [this, s] { answer(s, s->readAll()); });
            }
        });
        listen(QHostAddress::LocalHost);
    }
    static double speedOf(int v, double most) { return v == 50 ? 0 : (v > 50 ? 1 : -1) * most * std::pow(std::abs(v - 50) / 49.0, 1.6); }
    void advance()
    {
        const double now = nowSec(), dt = now - last;
        last = now;
        const double lo[3] = {-175, -30, 0}, hi[3] = {175, 90, 2730}, fast[3] = {60, 60, 1200};
        for (int i = 0; i < 3; ++i) {
            if (going[i]) {
                const double way = goal[i] - pos[i], step = fast[i] * dt;
                pos[i] = std::abs(way) <= step ? goal[i] : pos[i] + (way > 0 ? step : -step);
                going[i] = pos[i] != goal[i];
            } else {
                pos[i] = std::clamp(pos[i] + vel[i] * dt, lo[i], hi[i]);
            }
        }
    }
    static QByteArray h(double v, int digits) { return QByteArray::number(int(std::lround(v)), 16).toUpper().rightJustified(digits, '0'); }
    QByteArray place() const { return h(0x8000 + pos[0] * 3600 / 29.7, 4) + h(0x8000 - pos[1] * 3600 / 29.7, 4); }
    QByteArray lens() const { return h(0x555 + pos[2], 3) + h(focus, 3) + h(iris, 3); }
    QByteArray head(const QByteArray &c)
    {
        bool ok = false;
        const int v = c.mid(c.startsWith("AX") ? 3 : 1).toInt(&ok, c.startsWith("AX") ? 16 : 10);
        if (c == "PTV") return old ? QByteArray("eR1:PTV") : "pTV" + place() + lens();
        if (c == "APC") return "aPC" + place();
        if (c == "LPI") return "lPI" + lens();
        if (c.startsWith("APS") && old) return "eR1:APS";
        if (c.startsWith("APC") || c.startsWith("APS")) {
            if (c.size() != (c.startsWith("APS") ? 14 : 11))
                return "eR3:AP";
            goal[0] = (c.mid(3, 4).toInt(&ok, 16) - 0x8000) * 29.7 / 3600;
            goal[1] = (0x8000 - c.mid(7, 4).toInt(&ok, 16)) * 29.7 / 3600;
            going[0] = going[1] = true;
            vel[0] = vel[1] = 0;
            return "a" + c.mid(1);
        }
        if (c.startsWith("PTS") && c.size() == 7) {
            vel[0] = speedOf(c.mid(3, 2).toInt(), 60);
            vel[1] = speedOf(c.mid(5, 2).toInt(), 60);
            going[0] = going[1] = false;
            return "p" + c.mid(1);
        }
        if (c.startsWith("AXZ") && ok) return goal[2] = v - 0x555, going[2] = true, vel[2] = 0, "a" + c.mid(1);
        if (c.startsWith("AXF") && ok) return autoFocus ? QByteArray("eR3:AXF") : (focus = v, "a" + c.mid(1));
        if (c.startsWith("AXI") && ok) return iris = v, "a" + c.mid(1);
        if (c == "D10" || c == "D11") return autoFocus = c == "D11", "d" + c.mid(1);
        if (c.startsWith("Z") && c.size() == 3) return vel[2] = speedOf(v, 1000), going[2] = false, "z" + c.mid(1);
        if (c.startsWith("F") && c.size() == 3) return "f" + c.mid(1);
        return {};
    }
    void answer(QTcpSocket *s, const QByteArray &ask)
    {
        if (mute) return;
        advance();
        QByteArray out, cmd = ask.mid(ask.indexOf("cmd=") + 4, ask.indexOf("&res") - ask.indexOf("cmd=") - 4);
        if (ask.contains("camdata")) {
            out = "p1\r\nsWZ0\r\n";
            for (auto it = set.cbegin(); it != set.cend(); ++it) out += it.key() + (hexed.contains(it.key()) ? ":0x" : ":") + it.value() + "\r\n";
        } else {
            closest = std::min(closest, last - lastCommand);
            lastCommand = last;
            if (cmd.startsWith("%23")) {
                cmd = cmd.mid(3);
                out = head(cmd);
            } else {
                const qsizetype colon = cmd.lastIndexOf(':');
                const QByteArray key = cmd.left(colon), v = cmd.mid(colon + 1);
                if (cmd == "OWS") out = cmd;
                else if (colon > 0 && set.contains(key) && v.size() == set[key].left(5).size()) set[key] = v + (key == "OSI:20" ? ":0" : ""), out = cmd;
                else out = "ER1:" + key;
            }
            if (out.isEmpty() || (out.startsWith("ER"))) ++unknown;
            if (cmd != "PTV" && cmd != "APC" && cmd != "LPI") got << cmd;
        }
        QTimer::singleShot(8 + std::rand() % 10, s, [s, out] {
            s->write("HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\n" + out);
            s->disconnectFromHost();
        });
    }
};

static void testPanasonicPtz(bool calibrate)
{
    for (const bool old : {false, true}) {
        FakePana cam(old);
        cam.pos[0] = 12;
        cam.pos[1] = 20;
        CameraConfig cfg = makeDefaultCamera(Protocol::ViscaUdp);
        cfg.changeProtocol(Protocol::PanasonicPtz);
        CHECK(!cfg.steady() && !cfg.crops() && cfg.panasonic() && cfg.cal[Pan].speeds.size() == 24 && !cfg.unsupported[Focus], "settings");
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = cam.serverPort();
        cfg = CameraConfig::fromJson(cfg.toJson());
        CHECK(cfg.protocol == Protocol::PanasonicPtz, "kept in the project file");
        PanasonicPtzDriver d(cfg);
        QStringList said;
        bool identified = false;
        QObject::connect(&d, &CameraDriver::message, [&](const QString &m) { said << m; });
        QObject::connect(&d, &CameraDriver::identified, [&] { identified = true; });
        d.open();
        CHECK(waitFor([&] { return d.isOnline() && identified; }, 3000), "connected");
        const auto look = [&](int ms) {
            for (int i = 0; i < ms / 150; ++i) {
                d.requestPosition(Pan);
                d.requestPosition(Zoom);
                waitFor([] { return false; }, 150);
            }
        };
        look(1200);
        CHECK(std::abs(d.value(Pan) - 12 * kUnitsPerDegree) < 0.5 && std::abs(d.value(Tilt) - 20 * kUnitsPerDegree) < 0.5 && d.value(Zoom) == 0 && d.value(Focus) == 0x800 - 0x555 && d.value(Iris) == 100,
              "place: %f %f %f %f %f", d.value(Pan), d.value(Tilt), d.value(Zoom), d.value(Focus), d.value(Iris));
        CHECK(d.exposure() == Exposure::Auto && d.whiteBalance() == WhiteBalance::Auto && d.value(Saturation) == 100 && d.value(Brightness) == 50 && d.value(RGain) == 128, "settings read");
        CHECK(d.lacks(ColorTemp) == old && d.lacks(Hue) == old && d.lacks(Contrast) && !d.lacks(Wdr) && d.pointMax(Gain) == (old ? 18 : 42), "what it has");
        CHECK(cam.got.isEmpty(), "connecting changed something: %s", cam.got.join(' ').constData());

        // Absolute, with a speed where the camera has one.
        d.gotoPanTilt(-40 * kUnitsPerDegree, 35 * kUnitsPerDegree, 24, 24);
        d.gotoZoom(8190);
        d.gotoFocus(1000);
        d.setPoint(Iris, 50);
        look(2400);
        CHECK(std::abs(cam.pos[0] + 40) < 0.02 && std::abs(cam.pos[1] - 35) < 0.02 && std::abs(cam.pos[2] - 1365) < 1 && cam.focus == 0x555 + 1000 && cam.iris == 0x555 + 1365,
              "went to %f %f %f, focus %d, iris %d", cam.pos[0], cam.pos[1], cam.pos[2], cam.focus, cam.iris);
        CHECK(std::abs(d.value(Pan) + 40 * kUnitsPerDegree) < 0.5 && std::abs(d.value(Zoom) - 8190) < 7, "read %f %f", d.value(Pan), d.value(Zoom));

        // By hand: right and up; the stop overtakes what waits.
        d.drivePanTilt(12, 12);
        d.driveZoom(12);
        look(600);
        CHECK(cam.vel[0] > 0 && cam.vel[1] > 0 && cam.vel[2] > 0, "directions %f %f %f", cam.vel[0], cam.vel[1], cam.vel[2]);
        for (int i = 0; i < 10; ++i) d.setPoint(i % 2 ? Sharpness : Wdr, i % 3);
        const double asked = nowSec();
        d.stopAll();
        CHECK(waitFor([&] { return cam.vel[0] == 0 && cam.vel[1] == 0 && cam.vel[2] == 0; }, 2000), "stops");
        const double took = nowSec() - asked;
        std::printf("  %s: stopped after %.0f ms, commands at least %.0f ms apart\n", qPrintable(d.model()), took * 1000, cam.closest * 1000);
        CHECK(took < (old ? 0.45 : 0.20), "stop took %f", took);
        waitFor([] { return false; }, 1200);

        // Settings.
        cam.got.clear();
        d.setExposure(Exposure::Manual);
        d.setPoint(Gain, 10);
        d.setPoint(Shutter, 5);
        d.setPoint(Saturation, 120);
        d.setPoint(RGain, 255);
        d.setPoint(BGain, 0);
        d.setPoint(Brightness, 60);
        for (int k = 3000; k <= 4500; k += 10) d.setPoint(ColorTemp, k);  // a control turned: the last one counts
        d.setFocusManual(false);
        waitFor([] { return false; }, 4200);
        CHECK(cam.got.size() < 18, "%d commands", int(cam.got.size()));
        CHECK(cam.set["ORS"] == "0" && cam.set["OGU"] == (old ? "11" : "12") && cam.set["OSD:B0"] == (old ? "05" : "94") && cam.set["OSD:48"] == "3C" && cam.autoFocus, "%s", cam.got.join(' ').constData());
        if (old) CHECK(cam.set["OSH"] == "8" && cam.set["ORI"] == "12C" && cam.set["OBI"] == "000", "%s", cam.got.join(' ').constData());
        else CHECK(cam.set["OSJ:03"] == "1" && cam.set["OSJ:06"] == "03E8" && cam.set["OSG:39"] == "8C8" && cam.set["OSG:3A"] == "738" && cam.set["OAW"] == "9" && cam.set["OSI:20"] == "01194:0",
                   "%s", cam.got.join(' ').constData());
        CHECK(d.exposure() == Exposure::Manual && d.value(Gain) == (old ? 9 : 10) && d.value(Shutter) == 5 && d.value(Saturation) == 120 && d.value(RGain) == 255 && d.value(BGain) == 0, "read again: gain %f shutter %f", d.value(Gain), d.value(Shutter));
        CHECK(d.whiteBalance() == (old ? WhiteBalance::Auto : WhiteBalance::Temperature) && (old || d.value(ColorTemp) == 4500), "white balance");
        d.setExposure(Exposure::Auto);
        waitFor([] { return false; }, 2300);
        CHECK(cam.set["ORS"] == "1" && cam.set["OGU"] == "80" && cam.set[old ? "OSH" : "OSJ:03"] == "0" && d.exposure() == Exposure::Auto, "automatic again");
        CHECK(cam.unknown == 0 && said.filter(QStringLiteral("ER")).isEmpty(), "%d refused: %s", cam.unknown, qPrintable(said.join(' ')));
        CHECK(cam.closest > (old ? 0.125 : 0.036), "commands only %f s apart", cam.closest);

        if (calibrate) {
            Calibrator cal(&d);
            bool done = false, ok = false;
            QString summary;
            QObject::connect(&cal, &Calibrator::finished, [&](bool o, const QString &s) { done = true; ok = o; summary = s; });
            const double t0 = nowSec();
            cal.start({Pan, Tilt, Zoom});
            waitFor([&] { return done; }, 900000);
            std::printf("  calibration %.0f s: %s\n", nowSec() - t0, qPrintable(summary));
            CHECK(done && ok, "calibration: %s", qPrintable(summary));
            const CameraConfig &r = cal.result();
            CHECK(!r.cal[Pan].inverted && !r.cal[Tilt].inverted && !r.cal[Zoom].inverted && r.unsupported[ColorTemp] == old, "directions");
            for (int ch : {Pan, Tilt, Zoom}) {
                const int n = int(r.cal[ch].speeds.size());
                double worst = 0;
                for (int k = n / 4; k < n; ++k) {
                    const int v = 51 + int(std::lround(48.0 * k / (n - 1)));
                    const double truth = FakePana::speedOf(v, ch == Zoom ? 1000 : 60) * (ch == Zoom ? 6.0 : kUnitsPerDegree);
                    worst = std::max(worst, std::abs(r.cal[ch].speeds[k] - truth) / truth);
                }
                std::printf("  %s: worst %.1f %%, delay %.0f ms, range %.0f - %.0f\n", channelKey(ch), worst * 100, r.cal[ch].delay * 1000, r.rangeMin[ch], r.rangeMax[ch]);
                CHECK(worst < 0.10, "calibration error %f", worst);
            }
        }
        cam.mute = true;
        CHECK(waitFor([&] { return !d.isOnline(); }, 9000), "lost");
        cam.mute = false;
        CHECK(waitFor([&] { return d.isOnline(); }, 5000), "found again");
        d.close();
    }
}

// Leads a real AW-UE4 from place to place and says when it is there, for a comparison with its picture.
// Ends at the home position; settings are not changed.
static int placesReal(const QString &host, const QList<QByteArray> &places)
{
    CameraConfig cfg = makeDefaultCamera(Protocol::Panasonic);
    cfg.host = host;
    PanasonicDriver d(cfg);
    QObject::connect(&d, &CameraDriver::message, [](const QString &m) { std::fprintf(stderr, "%s\n", m.toUtf8().constData()); });
    d.open();
    if (!waitFor([&] { return d.isOnline(); }, 5000)) return 1;
    bool ok = true;
    const auto pause = [](int ms) { waitFor([] { return false; }, ms); };
    for (const QByteArray &place : places) {
        const QList<QByteArray> p = place.split(',');
        const double t0 = nowSec();
        if (place == "home" || p.size() < 3) {
            d.gotoHome();
        } else {
            d.gotoPanTilt(p[0].toDouble(), p[1].toDouble(), 3, 3);
            d.gotoZoom(p[2].toDouble());
        }
        ok = waitFor([&] { return !d.moving(); }, 12000);
        const double took = nowSec() - t0;
        d.requestPosition(Pan);
        d.requestPosition(Zoom);
        pause(700);
        std::printf("at %s %.1f %.1f %.1f %.2f\n", place.constData(), d.value(Pan), d.value(Tilt), d.value(Zoom), took);
        std::fflush(stdout);
        pause(300);
        if (!ok || !d.isOnline()) break;
    }
    d.stopAll();
    d.gotoHome();
    waitFor([&] { return !d.moving(); }, 3000);
    d.close();
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QByteArray mode = argc > 1 ? QByteArray(argv[1]) : QByteArray();
    const bool quick = mode == "quick";
    if (mode == "real" && argc > 2) return testReal(QString::fromLocal8Bit(argv[2]), argc > 3 ? QString::fromLocal8Bit(argv[3]) : QString());
    if (mode == "probe" && argc > 2) return probeReal(QString::fromLocal8Bit(argv[2]), argc > 3 ? Protocol::ViscaTcp : Protocol::ViscaUdp);
    if (mode == "places" && argc > 3) {
        QList<QByteArray> places;
        for (int i = 3; i < argc; ++i) places << argv[i];
        return placesReal(QString::fromLocal8Bit(argv[2]), places);
    }
    if (mode == "gain" && argc > 2) return gainReal(QString::fromLocal8Bit(argv[2]));
    if (mode == "knob" && argc > 2) return knobReal(QString::fromLocal8Bit(argv[2]), argc > 3 ? atoi(argv[3]) : 6);
    if (mode.isEmpty() || quick || mode == "makers" || mode == "panacal") {
        testSony();
        testPanasonicPtz(mode == "panacal");
    }
    if (mode == "makers" || mode == "panacal") return std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail), g_fail ? 1 : 0;
    testEase();
    testTrack();
    testAutomation();
    testHistory();
    testReversed();
    testVisca();
    testProbe();
    testQuantizer();
    if (mode.isEmpty() || quick || mode == "ue4") testPanasonic();
    if (mode == "ue4") return std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail), g_fail ? 1 : 0;
    if (!quick && mode != "cal" && mode != "follow" && mode != "together" && mode != "reverse") testShot();
    if (!quick && (mode.isEmpty() || mode == "reverse")) testReverseRun();
    if (!quick && mode != "cal" && mode != "shot" && mode != "together" && mode != "reverse") testFollow();
    if (!quick && (mode.isEmpty() || mode == "together")) testTogether();
    if (!quick && mode != "shot" && mode != "follow" && mode != "together" && mode != "reverse") testCalibration();
    std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
