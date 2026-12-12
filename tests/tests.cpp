// Core tests: easing math, track sampling, VISCA encoding, speed quantizing,
// and full runs against the simulated camera (calibration and a shot).
#include "core/Calibrator.h"
#include "core/Ease.h"
#include "core/Executor.h"
#include "core/History.h"
#include "core/Model.h"
#include "core/SpeedQuantizer.h"
#include "drivers/SimDriver.h"
#include "drivers/ViscaDriver.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>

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
    CHECK(lk.fillUnknown(cur) && lk.keys[0].v[ColorTemp] == 5600 && lk.keys[2].v[ColorTemp] == 3200, "fill");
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

static void testCalibration()
{
    CameraConfig cfg = makeDefaultCamera(Protocol::Simulator);
    SimDriver sim(cfg);
    sim.open();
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

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QByteArray mode = argc > 1 ? QByteArray(argv[1]) : QByteArray();
    const bool quick = mode == "quick";
    if (mode == "real" && argc > 2) return testReal(QString::fromLocal8Bit(argv[2]), argc > 3 ? QString::fromLocal8Bit(argv[3]) : QString());
    testEase();
    testTrack();
    testAutomation();
    testHistory();
    testVisca();
    testQuantizer();
    if (!quick && mode != "cal" && mode != "follow" && mode != "together") testShot();
    if (!quick && mode != "cal" && mode != "shot" && mode != "together") testFollow();
    if (!quick && (mode.isEmpty() || mode == "together")) testTogether();
    if (!quick && mode != "shot" && mode != "follow" && mode != "together") testCalibration();
    std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
