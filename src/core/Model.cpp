#include "core/Model.h"
#include "core/Lang.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>

namespace fh {

QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString protocolName(Protocol p)
{
    switch (p) {
    case Protocol::ViscaUdp: return L("VISCA over IP (UDP)", "VISCA over IP（UDP）");
    case Protocol::ViscaTcp: return L("IP VISCA (TCP)", "IP VISCA（TCP）");
    case Protocol::Simulator: return L("Simulator", "シミュレーター");
    case Protocol::Panasonic: return L("Panasonic HTTP (AW-UE4)", "Panasonic HTTP（AW-UE4）");
    case Protocol::PanasonicPtz: return L("Panasonic HTTP (PTZ)", "Panasonic HTTP（首振り）");
    }
    return {};
}

int defaultPort(Protocol p)
{
    switch (p) {
    case Protocol::ViscaUdp: return 52381;
    case Protocol::ViscaTcp: return 5678;
    case Protocol::Simulator: return 0;
    case Protocol::Panasonic:
    case Protocol::PanasonicPtz: return 80;
    }
    return 0;
}

namespace {

// Spec-sheet estimate: speeds grow roughly geometrically from the slowest to the fastest level.
ChannelCalibration estimate(int minLevel, int count, double slowest, double fastest)
{
    ChannelCalibration c;
    c.minLevel = minLevel;
    for (int i = 0; i < count; ++i) {
        const double f = count > 1 ? double(i) / (count - 1) : 0.0;
        c.speeds.push_back(slowest * std::pow(fastest / slowest, f));
    }
    return c;
}

QJsonArray toArray(const ChValues &v)
{
    QJsonArray a;
    for (double x : v) a.append(std::isfinite(x) ? QJsonValue(x) : QJsonValue());  // unknown = null
    return a;
}

ChValues valuesFrom(const QJsonValue &j, const ChValues &fallback = {})
{
    ChValues v = fallback;
    const QJsonArray a = j.toArray();
    for (int i = 0; i < kChannelCount && i < a.size(); ++i)
        if (a[i].isDouble()) v[i] = a[i].toDouble();
    return v;
}

// Names in the file; nullptr = not written.
const char *exposureKey(Exposure mode)
{
    switch (mode) {
    case Exposure::Auto: return "auto";
    case Exposure::ShutterPriority: return "shutter";
    case Exposure::IrisPriority: return "iris";
    case Exposure::Manual: return "manual";
    default: return nullptr;
    }
}

const char *whiteBalanceKey(WhiteBalance mode)
{
    switch (mode) {
    case WhiteBalance::Auto: return "auto";
    case WhiteBalance::OnePush: return "onepush";
    case WhiteBalance::Temperature: return "temperature";
    case WhiteBalance::Manual: return "manual";
    default: return nullptr;
    }
}

// A point without values: iris and look channels are unknown (also in files from before they existed).
ChValues unknownLook()
{
    ChValues v{};
    for (int ch = Iris; ch < kChannelCount; ++ch) v[ch] = std::numeric_limits<double>::quiet_NaN();
    return v;
}

QJsonObject easeJson(const Ease &e)
{
    return {{"x1", e.x1}, {"y1", e.y1}, {"x2", e.x2}, {"y2", e.y2}};
}

Ease easeFrom(const QJsonObject &o)
{
    Ease e;
    e.x1 = o.value("x1").toDouble(e.x1);
    e.y1 = o.value("y1").toDouble(e.y1);
    e.x2 = o.value("x2").toDouble(e.x2);
    e.y2 = o.value("y2").toDouble(e.y2);
    e.clampHandles();
    return e;
}

Segment defaultSegment()
{
    Segment s;
    for (auto &e : s.ease) e = easePresets().first().ease;
    return s;
}

} // namespace

ChannelCalibration estimateSpeeds(int minLevel, int count, double slowest, double fastest)
{
    return estimate(minLevel, count, slowest, fastest);
}

double angleOfView(double zoom)
{
    // Measured on an FMK20SDI (2026-12-12): how far the picture moves for a small pan, at zoom
    // values 0, 1500, ... 12000, 13000, 14000 and 15030. Other 20x cameras are similar.
    static const double table[][2] = {{0, 60.3}, {1500, 53.0}, {3000, 46.0}, {4500, 39.2}, {6000, 32.7}, {7500, 26.4},
                                      {9000, 20.9}, {10500, 15.85}, {12000, 11.8}, {13000, 9.3}, {14000, 7.3}, {15030, 5.9}};
    const double z = std::clamp(zoom, 0.0, 1.0) * 15030.0;
    for (size_t i = 1; i < std::size(table); ++i) {
        const auto &a = table[i - 1], &b = table[i];
        if (z <= b[0]) return a[1] + (b[1] - a[1]) * (z - a[0]) / (b[0] - a[0]);
    }
    return 5.9;
}

CameraConfig makeDefaultCamera(Protocol p)
{
    CameraConfig c;
    c.id = newId();
    c.protocol = p;
    c.port = defaultPort(p);
    c.name = p == Protocol::Simulator ? L("Virtual camera", "仮想カメラ") : L("Camera", "カメラ");
    if (p == Protocol::Simulator) c.host = QStringLiteral("sim");
    // FMK20SDI: pan 1.4-40 deg/s, tilt 2.9-30 deg/s. VISCA cameras of this class report
    // about 14.4 units per degree; zoom/focus span 0..0x4000. Values are refined by calibration.
    constexpr double unitsPerDeg = kUnitsPerDegree;
    c.cal[Pan] = estimate(1, 24, 1.4 * unitsPerDeg, 40.0 * unitsPerDeg);
    c.cal[Tilt] = estimate(1, 20, 2.9 * unitsPerDeg, 30.0 * unitsPerDeg);
    c.cal[Zoom] = estimate(0, 8, 600.0, 6000.0);
    c.cal[Focus] = estimate(0, 16, 150.0, 4000.0);
    c.cal[Iris].minLevel = 0;
    if (p != Protocol::Simulator) {
        // Measured on an FMK20SDI (2026-12-12). Its pan value goes down when it turns right.
        c.cal[Pan].speeds = {11, 22, 33, 44, 55, 65, 82, 104, 126, 155, 185, 240, 253, 295, 340, 389, 440, 502, 560, 648, 735, 785, 855, 915};
        c.cal[Pan].inverted = true;
        c.cal[Tilt].speeds = {8, 15, 23, 30, 37, 45, 56, 72, 86, 105, 128, 139, 191, 210, 239, 290, 296, 350, 431, 452};
        c.cal[Zoom].speeds = {780, 966, 1266, 1771, 2011, 2451, 3159, 3492};
        c.cal[Focus].speeds.fill(61);
        c.cal[Focus].inverted = true;
        c.cal[Focus].byPosition = 480;
    }
    c.rangeMin = {-170 * unitsPerDeg, -30 * unitsPerDeg, 0, 0, 0};
    c.rangeMax = {170 * unitsPerDeg, 90 * unitsPerDeg, 16384, 16384, 12};
    if (p != Protocol::Simulator) {
        c.rangeMax[Zoom] = 14937;
        c.rangeMax[Focus] = 2157;
    }
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) {
        c.rangeMin[ch] = lookMin(ch);
        c.rangeMax[ch] = lookMax(ch);
    }
    if (p == Protocol::PanasonicPtz) {
        // Only a guess to start with: the models differ, the calibration measures them.
        c.cal[Pan] = c.cal[Tilt] = estimate(1, 24, 0.4 * unitsPerDeg, 60.0 * unitsPerDeg);
        c.cal[Zoom] = estimate(1, 24, 300.0, 5000.0);
        c.cal[Focus] = estimate(1, 12, 30.0, 900.0);
        c.rangeMin[Pan] = -175 * unitsPerDeg;
        c.rangeMax[Pan] = 175 * unitsPerDeg;
        c.rangeMax[Zoom] = 16380;
        c.rangeMax[Focus] = 2730;
        c.rangeMax[Iris] = 100;
    }
    if (p == Protocol::Panasonic) {
        // Measured on an AW-UE4 (2026-12-13): whole pixels per frame of its 3840 x 2160 picture.
        // The wide picture is 111 degrees = 1600 units wide; at the tele end the frame is half as wide.
        c.cal[Pan].speeds = {75, 225, 375};
        c.cal[Tilt].speeds = {50, 150, 250};
        c.cal[Zoom].speeds = {187.5, 3125};
        c.cal[Focus] = {};
        for (int ch : {Pan, Tilt, Zoom, Focus}) {
            c.cal[ch].minLevel = 1;
            c.cal[ch].inverted = false;
            c.cal[ch].measured = true;
            c.cal[ch].delay = 0.045;
        }
        c.rangeMin[Pan] = -400;
        c.rangeMax[Pan] = 400;
        c.rangeMin[Tilt] = -225;
        c.rangeMax[Tilt] = 225;
        c.rangeMax[Zoom] = 1000;
        for (int ch : {Focus, Iris, RGain, BGain, Hue}) c.unsupported[ch] = true;
    }
    return c;
}

void CameraConfig::changeProtocol(Protocol p)
{
    if (p == protocol) return;
    const bool was = panasonic();
    protocol = p;
    const bool other = was || panasonic();
    if (!other) return;  // the VISCA kinds reach the same camera
    const CameraConfig d = makeDefaultCamera(p);
    cal = d.cal;
    rangeMin = d.rangeMin;
    rangeMax = d.rangeMax;
    unsupported = d.unsupported;
}

int ChannelCalibration::levelFor(double way, double seconds) const
{
    for (int k = 0; k < speeds.size(); ++k)
        if (speeds[k] * seconds >= std::abs(way) * 0.98) return k + 1;
    return std::max(1, int(speeds.size()));
}

int CameraConfig::steadyLevel(int ch, double from, double to, double seconds) const
{
    if (ch == Zoom && to > rangeMin[Zoom] && to < rangeMax[Zoom]) return 1;
    return cal[ch].levelFor(to - from, seconds);
}

QJsonObject CameraConfig::toJson() const
{
    QJsonArray calArr;
    for (const auto &c : cal) {
        QJsonArray speeds;
        for (double s : c.speeds) speeds.append(s);
        calArr.append(QJsonObject{{"minLevel", c.minLevel}, {"speeds", speeds},
                                  {"inverted", c.inverted}, {"measured", c.measured}, {"byPosition", c.byPosition}, {"delay", c.delay}});
    }
    QJsonArray missing;
    for (int ch = 0; ch < kChannelCount; ++ch)
        if (unsupported[ch]) missing.append(QString::fromLatin1(channelKey(ch)));
    QJsonArray positions;
    for (const auto &q : quick) {
        QJsonObject p{{"number", q.number}, {"name", q.name}, {"pan", q.pan}, {"tilt", q.tilt}, {"zoom", q.zoom}};
        if (std::isfinite(q.focus)) p.insert("focus", q.focus);
        positions.append(p);
    }
    return {{"id", id}, {"quick", positions}, {"unsupported", missing}, {"mac", mac}, {"model", model}, {"firmware", firmware}, {"name", name}, {"protocol", int(protocol)}, {"host", host},
            {"port", port}, {"address", address}, {"calibration", calArr},
            {"rangeMin", toArray(rangeMin)}, {"rangeMax", toArray(rangeMax)},
            {"reversePan", reversePan}, {"reverseTilt", reverseTilt}, {"reverseZoom", reverseZoom}};
}

CameraConfig CameraConfig::fromJson(const QJsonObject &o)
{
    const auto proto = Protocol(o.value("protocol").toInt());
    CameraConfig c = makeDefaultCamera(proto);
    c.id = o.value("id").toString(c.id);
    c.name = o.value("name").toString(c.name);
    c.host = o.value("host").toString();
    c.port = o.value("port").toInt(c.port);
    c.address = o.value("address").toInt(1);
    c.mac = o.value("mac").toString();
    const QJsonArray positions = o.value("quick").toArray();
    for (const auto &v : positions) {
        const QJsonObject p = v.toObject();
        QuickPosition q;
        q.number = p.value("number").toInt();
        if (q.number < 1 || q.number > kQuickPositions) continue;
        q.name = p.value("name").toString();
        q.pan = p.value("pan").toDouble();
        q.tilt = p.value("tilt").toDouble();
        q.zoom = p.value("zoom").toDouble();
        q.focus = p.value("focus").toDouble(std::numeric_limits<double>::quiet_NaN());
        c.setQuickPosition(q);
    }
    c.model = o.value("model").toString();
    c.firmware = o.value("firmware").toString();
    const QJsonArray calArr = o.value("calibration").toArray();
    for (int i = 0; i < kChannelCount && i < calArr.size(); ++i) {
        const QJsonObject co = calArr[i].toObject();
        ChannelCalibration cc;
        cc.minLevel = co.value("minLevel").toInt(c.cal[i].minLevel);
        for (const auto &s : co.value("speeds").toArray()) cc.speeds.push_back(s.toDouble());
        cc.inverted = co.value("inverted").toBool();
        cc.measured = co.value("measured").toBool();
        cc.byPosition = co.value("byPosition").toDouble();
        cc.delay = std::clamp(co.value("delay").toDouble(), 0.0, 1.0);
        if (!cc.measured && channelHasSpeed(i)) continue;  // estimates: take the present ones
        if (!cc.speeds.isEmpty() || i == Iris) c.cal[i] = cc;
    }
    c.rangeMin = valuesFrom(o.value("rangeMin"), c.rangeMin);
    c.rangeMax = valuesFrom(o.value("rangeMax"), c.rangeMax);
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) {  // fixed by the protocol, not measured
        c.rangeMin[ch] = lookMin(ch);
        c.rangeMax[ch] = lookMax(ch);
    }
    const QJsonArray missing = o.value("unsupported").toArray();
    for (int ch = 0; ch < kChannelCount; ++ch) c.unsupported[ch] = missing.contains(QString::fromLatin1(channelKey(ch)));
    c.reversePan = o.value("reversePan").toBool();
    c.reverseTilt = o.value("reverseTilt").toBool();
    c.reverseZoom = o.value("reverseZoom").toBool();
    return c;
}

namespace {

double laneAt(const QVector<QPointF> &lane, double t)
{
    if (t <= lane.first().x()) return lane.first().y();
    if (t >= lane.last().x()) return lane.last().y();
    const auto b = std::upper_bound(lane.begin(), lane.end(), t, [](double x, const QPointF &p) { return x < p.x(); });
    const auto a = b - 1;
    const double dt = b->x() - a->x();
    return dt > 1e-9 ? a->y() + (b->y() - a->y()) * (t - a->x()) / dt : b->y();
}

// Keeps the points needed to stay within `tol` of the curve (Douglas-Peucker).
void thinOut(const QVector<QPointF> &in, int a, int b, double tol, QVector<QPointF> *out)
{
    int worst = -1;
    double most = tol;
    for (int i = a + 1; i < b; ++i) {
        const double f = (in[i].x() - in[a].x()) / (in[b].x() - in[a].x());
        const double d = std::abs(in[i].y() - (in[a].y() + f * (in[b].y() - in[a].y())));
        if (d > most) {
            most = d;
            worst = i;
        }
    }
    if (worst < 0) {
        out->push_back(in[b]);
        return;
    }
    thinOut(in, a, worst, tol, out);
    thinOut(in, worst, b, tol, out);
}

} // namespace

ChValues CameraTrack::valuesAt(double t) const
{
    ChValues pos, vel;
    sample(t, pos, vel);
    return pos;
}

void CameraTrack::writeAutomation(int ch, const QVector<QPointF> &rec, double end, double before)
{
    if (rec.isEmpty() || channelHasSpeed(ch)) return;
    constexpr double dt = 0.05, sigma = 0.15, reach = 3 * sigma;
    const double t0 = rec.first().x();
    const bool had = enabled[ch] && std::isfinite(valuesAt(t0)[ch]);
    if (!std::isfinite(before)) before = rec.first().y();

    const int n = std::max(1, int(std::ceil(std::max(end, t0) / dt)));
    QVector<double> raw(n + 1);
    for (int i = 0, r = 0; i <= n; ++i) {
        const double t = i * dt;
        if (t < t0) {
            raw[i] = had ? valuesAt(t)[ch] : before;
            continue;
        }
        while (r + 1 < rec.size() && rec[r + 1].x() <= t) ++r;  // a control keeps its value until the next change
        raw[i] = rec[r].y();
    }
    QVector<QPointF> curve;
    const int w = int(reach / dt);
    for (int i = 0; i <= n; ++i) {
        double v = raw[i];
        if (i * dt > t0 - reach) {
            double sum = 0, weight = 0;
            for (int k = -w; k <= w; ++k) {
                const double g = std::exp(-0.5 * (k * dt / sigma) * (k * dt / sigma));
                sum += g * raw[std::clamp(i + k, 0, n)];
                weight += g;
            }
            v = sum / weight;
        }
        curve.push_back({i * dt, v});
    }
    QVector<QPointF> lane{curve.first()};
    thinOut(curve, 0, n, channelStep(ch) * 0.2, &lane);
    setChannelEnabled(ch, true);
    automation[ch] = lane;
}

void CameraTrack::sample(double t, ChValues &pos, ChValues &vel) const
{
    vel.fill(0.0);
    samplePoints(t, pos, vel);
    for (int ch = Iris; ch < kChannelCount; ++ch) {
        if (!hasAutomation(ch)) continue;
        pos[ch] = laneAt(automation[ch], t);
        vel[ch] = 0.0;
    }
}

void CameraTrack::samplePoints(double t, ChValues &pos, ChValues &vel) const
{
    if (keys.isEmpty()) {
        pos.fill(0.0);
        return;
    }
    if (t <= keys.first().t) {
        pos = keys.first().v;
        return;
    }
    if (t >= keys.last().t) {
        pos = keys.last().v;
        return;
    }
    const int i = segmentAt(t);
    const Keyframe &a = keys[i];
    const Keyframe &b = keys[i + 1];
    const double dt = b.t - a.t;
    if (dt <= 1e-9) {
        pos = b.v;
        return;
    }
    const double x = (t - a.t) / dt;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const double dv = b.v[ch] - a.v[ch];
        const Ease &e = segs[i].ease[ch];
        pos[ch] = a.v[ch] + dv * e.y(x);
        vel[ch] = dv / dt * e.slope(x);
    }
}

void CameraTrack::setChannelEnabled(int ch, bool on)
{
    enabled[ch] = on;
    if (!on) return;
    // Turned on although the stored mode does not use it: let the channels decide the mode.
    if (isExposureChannel(ch) && !modeAllows(ch, exposure, whiteBalance)) exposure = Exposure::Unknown;
    if (isWhiteBalanceChannel(ch) && !modeAllows(ch, exposure, whiteBalance)) whiteBalance = WhiteBalance::Unknown;
    if (ch == ColorTemp) enabled[RGain] = enabled[BGain] = false;
    if (ch == RGain || ch == BGain) enabled[ColorTemp] = false;
    if (ch == GainLimit) enabled[Gain] = enabled[Shutter] = false;
    if (ch == Gain || ch == Shutter) enabled[GainLimit] = false;
}

bool modeAllows(int ch, Exposure ex, WhiteBalance wb)
{
    const bool unknown = ex == Exposure::Unknown || ex == Exposure::Other;
    switch (ch) {
    case ColorTemp: return wb == WhiteBalance::Temperature || wb == WhiteBalance::Unknown;
    case RGain:
    case BGain: return wb == WhiteBalance::Manual || wb == WhiteBalance::Unknown;
    case Iris: return unknown || ex == Exposure::IrisPriority || ex == Exposure::Manual;
    case Shutter: return unknown || ex == Exposure::ShutterPriority || ex == Exposure::Manual;
    case Gain: return unknown || ex == Exposure::Manual;
    case GainLimit: return ex != Exposure::Manual;
    default: return true;
    }
}

QString exposureName(Exposure mode)
{
    switch (mode) {
    case Exposure::Auto: return L("Auto", "オート");
    case Exposure::ShutterPriority: return L("Shutter priority", "シャッター優先");
    case Exposure::IrisPriority: return L("Iris priority", "アイリス優先");
    case Exposure::Manual: return L("Manual", "手動");
    default: return L("unknown", "不明");
    }
}

QString whiteBalanceName(WhiteBalance mode)
{
    switch (mode) {
    case WhiteBalance::Auto: return L("Auto", "オート");
    case WhiteBalance::OnePush: return L("One push", "ワンプッシュ");
    case WhiteBalance::Temperature: return L("Temp", "色温度");
    case WhiteBalance::Manual: return L("Manual", "手動");
    default: return L("unknown", "不明");
    }
}

bool CameraTrack::acts(int ch) const
{
    if (!enabled[ch] || !modeAllows(ch, exposure, whiteBalance)) return false;
    if (ch < Iris || hasAutomation(ch)) return true;
    return std::any_of(keys.begin(), keys.end(), [ch](const Keyframe &k) { return std::isfinite(k.v[ch]); });
}

CameraTrack CameraTrack::forRun(const ChFlags &unsupported) const
{
    CameraTrack t = *this;
    bool ex = false, wb = false;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (unsupported[ch]) t.enabled[ch] = false;
        ex = ex || (t.enabled[ch] && isExposureChannel(ch));
        wb = wb || (t.enabled[ch] && isWhiteBalanceChannel(ch));
    }
    if (!ex) t.exposure = Exposure::Unknown;
    if (!wb) t.whiteBalance = WhiteBalance::Unknown;
    const CameraTrack known = t;
    for (int ch = 0; ch < kChannelCount; ++ch) t.enabled[ch] = known.acts(ch);
    return t;
}

bool CameraTrack::fillUnknown(const ChValues &current)
{
    bool changed = false;
    for (int ch = Iris; ch < kChannelCount; ++ch) {
        if (!enabled[ch] || !modeAllows(ch, exposure, whiteBalance)) continue;
        double first = std::numeric_limits<double>::quiet_NaN();
        for (const auto &k : keys)
            if (!std::isfinite(first)) first = k.v[ch];
        for (int i = 0; i < keys.size(); ++i) {
            if (std::isfinite(keys[i].v[ch])) continue;
            double v = std::isfinite(current[ch]) ? current[ch] : i > 0 ? keys[i - 1].v[ch] : first;
            if (!std::isfinite(v) && ch != Gain) v = lookDefault(ch);  // the lowest gain would be a dark picture
            if (!std::isfinite(v)) continue;
            keys[i].v[ch] = channelSnap(ch, v);
            changed = true;
        }
    }
    return changed;
}

int CameraTrack::segmentAt(double t) const
{
    if (keys.size() < 2 || t < keys.first().t || t > keys.last().t) return -1;
    for (int i = 0; i + 1 < keys.size(); ++i)
        if (t <= keys[i + 1].t) return i;
    return keys.size() - 2;
}

double CameraTrack::peakSpeed(int seg, int ch) const
{
    if (seg < 0 || seg + 1 >= keys.size()) return 0.0;
    const double dt = keys[seg + 1].t - keys[seg].t;
    const double dv = keys[seg + 1].v[ch] - keys[seg].v[ch];
    if (dt <= 1e-9 || std::abs(dv) < 1e-9) return 0.0;
    double peak = 0.0;
    const Ease &e = segs[seg].ease[ch];
    for (int i = 0; i <= 100; ++i) peak = std::max(peak, std::abs(e.slope(i / 100.0)));
    return peak * std::abs(dv) / dt;
}

double CameraTrack::longestTime(int seg, const CameraConfig &cam, int *channel) const
{
    double longest = std::numeric_limits<double>::infinity();
    if (seg < 0 || seg + 1 >= keys.size() || cam.steady()) return longest;  // steady: it arrives early and waits
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const ChannelCalibration &c = cam.cal[ch];
        if (!enabled[ch] || !channelHasSpeed(ch) || c.speeds.isEmpty() || c.byPosition > 0 || c.speeds.first() <= 0) continue;
        const double way = std::abs(keys[seg + 1].v[ch] - keys[seg].v[ch]);
        // A correction too small to see (under half a degree, 0.5 % of the zoom) is no limit.
        if (way < (ch == Pan || ch == Tilt ? kUnitsPerDegree / 2 : 0.005 * (cam.rangeMax[ch] - cam.rangeMin[ch]))) continue;
        if (way / c.speeds.first() < longest) {
            longest = way / c.speeds.first();
            if (channel) *channel = ch;
        }
    }
    return longest;
}

bool CameraTrack::tooFast(int seg, int ch, const CameraConfig &cam) const
{
    if (seg < 0 || seg + 1 >= keys.size() || !enabled[ch] || !channelHasSpeed(ch) || cam.cal[ch].speeds.isEmpty()) return false;
    if (!cam.steady()) return peakSpeed(seg, ch) > cam.cal[ch].topSpeed() * 1.001;
    const double from = keys[seg].v[ch], to = keys[seg + 1].v[ch], dt = keys[seg + 1].t - keys[seg].t;
    return std::abs(to - from) * 0.98 > cam.cal[ch].speeds[cam.steadyLevel(ch, from, to, dt) - 1] * dt;
}

int CameraTrack::insertKey(const Keyframe &k)
{
    int idx = 0;
    while (idx < keys.size() && keys[idx].t <= k.t) ++idx;
    keys.insert(idx, k);
    if (keys.size() >= 2) {
        // A new key splits a segment or extends the track. Copy the neighbouring segment's ease
        // so the shape the user chose is kept on both sides.
        if (segs.isEmpty())
            segs.push_back(defaultSegment());
        else if (idx == 0)
            segs.insert(0, segs.first());
        else if (idx == keys.size() - 1)
            segs.push_back(segs.last());
        else
            segs.insert(idx - 1, segs[idx - 1]);
    }
    while (segs.size() > std::max<qsizetype>(0, keys.size() - 1)) segs.removeLast();
    while (segs.size() < keys.size() - 1) segs.push_back(defaultSegment());
    return idx;
}

void CameraTrack::removeKey(int index)
{
    if (index < 0 || index >= keys.size()) return;
    keys.removeAt(index);
    if (!segs.isEmpty()) segs.removeAt(std::clamp(index == 0 ? 0 : index - 1, 0, int(segs.size()) - 1));
    while (segs.size() > std::max<qsizetype>(0, keys.size() - 1)) segs.removeLast();
    if (!keys.isEmpty()) {
        keys.first().smooth = false;
        keys.last().smooth = false;
    }
}

void CameraTrack::applySmoothKeys()
{
    for (int k = 1; k + 1 < keys.size(); ++k) {
        if (!keys[k].smooth) continue;
        const Keyframe &p = keys[k - 1], &c = keys[k], &n = keys[k + 1];
        for (int ch = 0; ch < kChannelCount; ++ch) {
            const double d1 = c.v[ch] - p.v[ch];
            const double d2 = n.v[ch] - c.v[ch];
            // Turning point (direction changes): pass the key at zero speed for this channel.
            double m = 0.0;
            if (d1 * d2 > 0.0 && n.t - p.t > 1e-9) m = (n.v[ch] - p.v[ch]) / (n.t - p.t);

            // The handle on the smooth side sits at a third of the segment's time, along the
            // through-going tangent (like a Catmull-Rom spline), so the speed has no kink there.
            Ease &in = segs[k - 1].ease[ch];
            const double dtIn = c.t - p.t;
            if (std::abs(d1) > 1e-9 && dtIn > 1e-9) {
                in.x2 = 2.0 / 3.0;
                in.y2 = 1.0 - m * (1.0 / 3.0) * dtIn / d1;
            }
            Ease &out = segs[k].ease[ch];
            const double dtOut = n.t - c.t;
            if (std::abs(d2) > 1e-9 && dtOut > 1e-9) {
                out.x1 = 1.0 / 3.0;
                out.y1 = m * (1.0 / 3.0) * dtOut / d2;
            }
            in.clampHandles();
            out.clampHandles();
        }
    }
}

CameraTrack CameraTrack::reversed(double total) const
{
    CameraTrack r = *this;
    std::reverse(r.keys.begin(), r.keys.end());
    for (auto &k : r.keys) k.t = total - k.t;
    std::reverse(r.segs.begin(), r.segs.end());
    for (auto &s : r.segs)
        for (auto &e : s.ease) e = {1.0 - e.x2, 1.0 - e.y2, 1.0 - e.x1, 1.0 - e.y1};
    for (auto &lane : r.automation) {
        std::reverse(lane.begin(), lane.end());
        for (QPointF &p : lane) p.setX(total - p.x());
    }
    return r;
}

QJsonObject CameraTrack::toJson() const
{
    QJsonArray en;
    for (bool b : enabled) en.append(b);
    QJsonArray ks;
    for (const auto &k : keys) ks.append(QJsonObject{{"t", k.t}, {"v", toArray(k.v)}, {"smooth", k.smooth}});
    QJsonArray ss;
    for (const auto &s : segs) {
        QJsonArray es;
        for (const auto &e : s.ease) es.append(easeJson(e));
        ss.append(es);
    }
    QJsonObject au;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (!hasAutomation(ch)) continue;
        QJsonArray pts;
        for (const QPointF &p : automation[ch]) pts.append(QJsonArray{p.x(), p.y()});
        au.insert(QString::fromLatin1(channelKey(ch)), pts);
    }
    QJsonObject o{{"camera", cameraId}, {"enabled", en}, {"keys", ks}, {"segments", ss}, {"automation", au}};
    if (const char *key = exposureKey(exposure)) o.insert("exposure", QLatin1String(key));
    if (const char *key = whiteBalanceKey(whiteBalance)) o.insert("whiteBalance", QLatin1String(key));
    return o;
}

CameraTrack CameraTrack::fromJson(const QJsonObject &o)
{
    CameraTrack t;
    t.cameraId = o.value("camera").toString();
    for (int i = 0; i <= int(Exposure::Other); ++i)
        if (const char *key = exposureKey(Exposure(i)); key && o.value("exposure").toString() == QLatin1String(key)) t.exposure = Exposure(i);
    for (int i = 0; i <= int(WhiteBalance::Manual); ++i)
        if (const char *key = whiteBalanceKey(WhiteBalance(i)); key && o.value("whiteBalance").toString() == QLatin1String(key)) t.whiteBalance = WhiteBalance(i);
    const QJsonArray en = o.value("enabled").toArray();
    for (int i = 0; i < kChannelCount && i < en.size(); ++i) t.enabled[i] = en[i].toBool();
    for (const auto &kv : o.value("keys").toArray()) {
        const QJsonObject ko = kv.toObject();
        Keyframe k;
        k.t = ko.value("t").toDouble();
        k.v = valuesFrom(ko.value("v"), unknownLook());
        // 0.4.0 wrote brightness and contrast on a wrong scale (0-255): ask for them again.
        for (int ch : {Brightness, Contrast})
            if (k.v[ch] > lookMax(ch)) k.v[ch] = std::numeric_limits<double>::quiet_NaN();
        k.smooth = ko.value("smooth").toBool();
        t.keys.push_back(k);
    }
    std::stable_sort(t.keys.begin(), t.keys.end(), [](const Keyframe &a, const Keyframe &b) { return a.t < b.t; });
    const QJsonObject au = o.value("automation").toObject();
    for (int ch = Iris; ch < kChannelCount; ++ch) {
        for (const auto &pv : au.value(QLatin1String(channelKey(ch))).toArray())
            t.automation[ch].push_back({pv.toArray().at(0).toDouble(), pv.toArray().at(1).toDouble()});
        std::stable_sort(t.automation[ch].begin(), t.automation[ch].end(), [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });
    }
    for (const auto &sv : o.value("segments").toArray()) {
        Segment s = defaultSegment();
        const QJsonArray es = sv.toArray();
        for (int i = 0; i < kChannelCount && i < es.size(); ++i) s.ease[i] = easeFrom(es[i].toObject());
        t.segs.push_back(s);
    }
    while (t.segs.size() > std::max<qsizetype>(0, t.keys.size() - 1)) t.segs.removeLast();
    while (t.segs.size() < t.keys.size() - 1) t.segs.push_back(defaultSegment());
    t.applySmoothKeys();
    return t;
}

double Shot::duration() const
{
    double d = length;
    for (const auto &t : tracks) d = std::max(d, t.endTime());
    return d;
}

Shot Shot::reversed() const
{
    Shot r = *this;
    r.length = duration();
    r.backwards = !backwards;
    for (auto &t : r.tracks) t = t.reversed(r.length);
    return r;
}

CameraTrack *Shot::trackFor(const QString &cameraId)
{
    for (auto &t : tracks)
        if (t.cameraId == cameraId) return &t;
    return nullptr;
}

const CameraTrack *Shot::trackFor(const QString &cameraId) const
{
    for (const auto &t : tracks)
        if (t.cameraId == cameraId) return &t;
    return nullptr;
}

Shot::Alignment Shot::alignTo(int ref, const Project &project)
{
    Alignment r;
    if (ref < 0 || ref >= tracks.size() || tracks[ref].keys.size() < 2) return r;
    const CameraTrack model = tracks[ref];
    QVector<int> same{ref}, group{ref};
    for (int i = 0; i < tracks.size(); ++i) {
        CameraTrack &t = tracks[i];
        if (i == ref || t.keys.size() < 2) continue;
        group << i;
        if (t.keys.size() == model.keys.size()) {
            for (int k = 0; k < t.keys.size(); ++k) {
                t.keys[k].t = model.keys[k].t;
                t.keys[k].smooth = model.keys[k].smooth;
            }
            t.segs = model.segs;
            same << i;
            ++r.matched;
        } else {
            const double from = t.startTime(), len = t.endTime() - from, len2 = model.endTime() - model.startTime();
            for (auto &k : t.keys) k.t = model.startTime() + (len > 0 ? (k.t - from) / len * len2 : 0.0);
            ++r.scaled;
        }
        t.applySmoothKeys();
    }
    if (group.size() < 2) return r;

    // How much longer a segment has to be for the slowest camera.
    const auto need = [&](const CameraTrack &t, int s) {
        const CameraConfig *cam = project.camera(t.cameraId);
        double f = 1.0;
        for (int ch = 0; cam && ch < kChannelCount; ++ch)
            if (t.enabled[ch] && channelHasSpeed(ch) && cam->cal[ch].topSpeed() > 0) f = std::max(f, t.peakSpeed(s, ch) / cam->cal[ch].topSpeed());
        return f;
    };
    // Smooth points change the peak speed with the times: repeat until it fits.
    for (int round = 0; round < 8; ++round) {
        bool changed = false;
        if (r.scaled == 0) {
            for (int s = 0; s + 1 < model.keys.size(); ++s) {
                double f = 1.0;
                for (int i : same) f = std::max(f, need(tracks[i], s));
                if (f <= 1.0) continue;
                const double more = (tracks[ref].keys[s + 1].t - tracks[ref].keys[s].t) * (f * 1.01 - 1.0);
                for (int i : same)
                    for (int k = s + 1; k < tracks[i].keys.size(); ++k) tracks[i].keys[k].t += more;
                changed = true;
            }
        } else {
            double f = 1.0;
            for (int i : group)
                for (int s = 0; s + 1 < tracks[i].keys.size(); ++s) f = std::max(f, need(tracks[i], s));
            if (f > 1.0) {
                const double from = model.startTime();
                for (int i : group)
                    for (auto &k : tracks[i].keys) k.t = from + (k.t - from) * f * 1.01;
                changed = true;
            }
        }
        if (!changed) break;
        r.stretched = true;
        for (int i : group) tracks[i].applySmoothKeys();
    }
    return r;
}

QJsonObject Shot::toJson() const
{
    QJsonArray ts;
    for (const auto &t : tracks) ts.append(t.toJson());
    return {{"id", id}, {"name", name}, {"tracks", ts}, {"finalSettle", finalSettle}};
}

Shot Shot::fromJson(const QJsonObject &o)
{
    Shot s;
    s.id = o.value("id").toString(newId());
    s.name = o.value("name").toString();
    s.finalSettle = o.value("finalSettle").toBool(true);
    for (const auto &tv : o.value("tracks").toArray()) s.tracks.push_back(CameraTrack::fromJson(tv.toObject()));
    return s;
}

const QuickPosition *CameraConfig::quickPosition(int number) const
{
    for (const auto &q : quick)
        if (q.number == number) return &q;
    return nullptr;
}

void CameraConfig::setQuickPosition(const QuickPosition &q)
{
    const QuickPosition copy = q;  // may be one of the list
    clearQuickPosition(copy.number);
    quick << copy;
}

void CameraConfig::clearQuickPosition(int number)
{
    quick.removeIf([&](const QuickPosition &q) { return q.number == number; });
}

ChFlags CameraTrack::allChannels()
{
    ChFlags f;
    f.fill(true);
    f[ColorTemp] = f[GainLimit] = false;
    return f;
}

const CameraConfig *Project::camera(const QString &id) const
{
    for (const auto &c : cameras)
        if (c.id == id) return &c;
    return nullptr;
}

CameraConfig *Project::camera(const QString &id)
{
    for (auto &c : cameras)
        if (c.id == id) return &c;
    return nullptr;
}

QJsonObject Project::toJson() const
{
    QJsonArray cs, ss;
    for (const auto &c : cameras) cs.append(c.toJson());
    for (const auto &s : shots) ss.append(s.toJson());
    return {{"format", "fluidhead-project"}, {"version", 1}, {"cameras", cs}, {"shots", ss}};
}

Project Project::fromJson(const QJsonObject &o)
{
    Project p;
    for (const auto &cv : o.value("cameras").toArray()) p.cameras.push_back(CameraConfig::fromJson(cv.toObject()));
    for (const auto &sv : o.value("shots").toArray()) p.shots.push_back(Shot::fromJson(sv.toObject()));
    return p;
}

bool Project::save(const QString &path, QString *error, const QJsonValue &history) const
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    QJsonObject all = toJson();
    if (history.isString()) all.insert(QStringLiteral("history"), history);
    f.write(QJsonDocument(all).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        if (error) *error = f.errorString();
        return false;
    }
    return true;
}

bool Project::load(const QString &path, Project *out, QString *error, QJsonValue *history)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (doc.isNull() || doc.object().value("format").toString() != QLatin1String("fluidhead-project")) {
        if (error) *error = pe.error != QJsonParseError::NoError ? pe.errorString()
                                                                 : L("This is not a FluidHead project file", "FluidHead のプロジェクトファイルではありません");
        return false;
    }
    *out = fromJson(doc.object());
    if (history) *history = doc.object().value("history");
    return true;
}

} // namespace fh
