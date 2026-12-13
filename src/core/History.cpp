#include "core/History.h"
#include "core/Lang.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>
#include <limits>

namespace fh {
namespace {

bool sameValue(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

template <class T>
int indexOf(const QVector<T> &list, const QString &id)
{
    for (int i = 0; i < list.size(); ++i)
        if (list[i].id == id) return i;
    return -1;
}

int trackOf(const Shot &s, const QString &camera)
{
    for (int i = 0; i < s.tracks.size(); ++i)
        if (s.tracks[i].cameraId == camera) return i;
    return -1;
}

QString onOff(bool on) { return on ? L("on", "オン") : L("off", "オフ"); }
QString seconds(double t) { return L("%1 s", "%1 秒").arg(t, 0, 'f', 2); }

QString valueText(int ch, double v)
{
    return std::isfinite(v) ? QStringLiteral("%1%2").arg(std::round(v)).arg(channelUnit(ch)) : L("unknown", "不明");
}

QString pointName(const CameraTrack &t, int i)
{
    return i == 0 ? L("Start", "スタート") : i == t.keys.size() - 1 ? L("End", "エンド") : L("Point %1", "経過点 %1").arg(i);
}

QString easeText(const Ease &e)
{
    for (const auto &p : easePresets())
        if (p.ease == e) return p.name;
    return QStringLiteral("(%1, %2) (%3, %4)").arg(e.x1, 0, 'f', 2).arg(e.y1, 0, 'f', 2).arg(e.x2, 0, 'f', 2).arg(e.y2, 0, 'f', 2);
}

QString trackText(const CameraTrack &t)
{
    return L("%1 points, %2 s", "点 %1 個・%2 秒").arg(t.keys.size()).arg(t.endTime(), 0, 'f', 1);
}

QString settingsText(const CameraConfig &c)
{
    QString s = QStringLiteral("%1, %2").arg(c.name, protocolName(c.protocol));
    if (c.protocol != Protocol::Simulator) s += QStringLiteral(" %1:%2").arg(c.host).arg(c.port);
    if (c.protocol == Protocol::ViscaTcp) s += QStringLiteral(" #%1").arg(c.address);
    QStringList rev;
    if (c.reversePan) rev << channelName(Pan);
    if (c.reverseTilt) rev << channelName(Tilt);
    if (c.reverseZoom) rev << channelName(Zoom);
    if (!rev.isEmpty()) s += L(", reversed: ", "、反転：") + rev.join(L(", ", "・"));
    return s;
}

bool sameSettings(const CameraConfig &a, const CameraConfig &b)
{
    return a.name == b.name && a.protocol == b.protocol && a.host == b.host && a.port == b.port && a.address == b.address &&
           a.reversePan == b.reversePan && a.reverseTilt == b.reverseTilt && a.reverseZoom == b.reverseZoom;
}

bool sameCalibration(const CameraConfig &a, const CameraConfig &b)
{
    if (a.unsupported != b.unsupported) return false;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const auto &x = a.cal[ch], &y = b.cal[ch];
        if (x.minLevel != y.minLevel || x.speeds != y.speeds || x.inverted != y.inverted || x.measured != y.measured || x.byPosition != y.byPosition || x.delay != y.delay)
            return false;
        if (!sameValue(a.rangeMin[ch], b.rangeMin[ch]) || !sameValue(a.rangeMax[ch], b.rangeMax[ch])) return false;
    }
    return true;
}

QString calibrationText(const CameraConfig &c)
{
    bool measured = true;
    for (int ch : {Pan, Tilt, Zoom, Focus}) measured = measured && (c.cal[ch].measured || c.unsupported[ch]);
    return measured ? L("calibrated", "校正済み") : L("not calibrated", "速さ未測定");
}

// Handles next to a smooth point follow from the points: they are no change of their own.
bool sameCurve(const Ease &a, const Ease &b, bool autoFirst, bool autoSecond)
{
    return (autoFirst || (a.x1 == b.x1 && a.y1 == b.y1)) && (autoSecond || (a.x2 == b.x2 && a.y2 == b.y2));
}

void trackChanges(const CameraTrack &a, const CameraTrack &b, Change base, QVector<Change> *out)
{
    const auto add = [&](Change::Kind kind, int index, int ch, const QString &what, const QString &before, const QString &after) {
        Change c = base;
        c.kind = kind;
        c.index = index;
        c.ch = ch;
        c.what = what;
        c.before = before;
        c.after = after;
        out->push_back(c);
    };
    for (int ch = 0; ch < kChannelCount; ++ch)
        if (a.enabled[ch] != b.enabled[ch])
            add(Change::Kind::Enabled, -1, ch, L("%1 in the move", "%1 を動きに入れる").arg(channelName(ch)), onOff(a.enabled[ch]), onOff(b.enabled[ch]));
    if (a.exposure != b.exposure || a.whiteBalance != b.whiteBalance) {
        const auto text = [](const CameraTrack &t) { return L("%1 / %2", "%1／%2").arg(exposureName(t.exposure), whiteBalanceName(t.whiteBalance)); };
        add(Change::Kind::Modes, -1, -1, L("Exposure / white balance mode", "露出／ホワイトバランスのモード"), text(a), text(b));
    }
    if (a.keys.size() != b.keys.size()) {
        const bool more = b.keys.size() > a.keys.size();
        const CameraTrack &longer = more ? b : a, &shorter = more ? a : b;
        int i = 0;
        while (i < shorter.keys.size() && shorter.keys[i].t == longer.keys[i].t) ++i;
        add(Change::Kind::Track, i, -1, (more ? L("Point added at %1", "点を追加（%1）") : L("Point deleted at %1", "点を削除（%1）")).arg(seconds(longer.keys[i].t)),
            trackText(a), trackText(b));
    } else {
        for (int i = 0; i < a.keys.size(); ++i) {
            const Keyframe &x = a.keys[i], &y = b.keys[i];
            const QString name = pointName(b, i);
            if (x.t != y.t) add(Change::Kind::KeyTime, i, -1, L("%1: time", "%1：時刻").arg(name), seconds(x.t), seconds(y.t));
            for (int ch = 0; ch < kChannelCount; ++ch)
                if (!sameValue(x.v[ch], y.v[ch]))
                    add(Change::Kind::KeyValue, i, ch, L("%1: %2", "%1：%2").arg(name, channelName(ch)), valueText(ch, x.v[ch]), valueText(ch, y.v[ch]));
            if (x.smooth != y.smooth) add(Change::Kind::KeySmooth, i, -1, L("%1: pass smoothly", "%1：なめらかに通る").arg(name), onOff(x.smooth), onOff(y.smooth));
        }
        for (int s = 0; s < std::min(a.segs.size(), b.segs.size()) && s + 1 < a.keys.size(); ++s) {
            const bool first = a.keys[s].smooth || b.keys[s].smooth, second = a.keys[s + 1].smooth || b.keys[s + 1].smooth;
            QVector<int> changed;
            int used = 0;
            bool alike = true;
            for (int ch = 0; ch < kChannelCount; ++ch) {
                used += b.enabled[ch];
                if (sameCurve(a.segs[s].ease[ch], b.segs[s].ease[ch], first, second)) continue;
                if (!changed.isEmpty()) alike = alike && sameCurve(b.segs[s].ease[ch], b.segs[s].ease[changed.first()], first, second);
                changed << ch;
            }
            const QString name = L("Curve %1 → %2", "カーブ %1 → %2").arg(pointName(b, s), pointName(b, s + 1));
            // "All" sets every channel, also those outside the move.
            int usedChanged = 0;
            for (int ch : changed) usedChanged += b.enabled[ch];
            if (alike && changed.size() > 1 && (usedChanged == used || usedChanged == 0)) {
                int show = changed.first();
                for (int ch : changed)
                    if (b.enabled[ch]) {
                        show = ch;
                        break;
                    }
                add(Change::Kind::Curve, s, -1, L("%1: all", "%1：すべて").arg(name), easeText(a.segs[s].ease[show]), easeText(b.segs[s].ease[show]));
            } else {
                for (int ch : changed)
                    add(Change::Kind::Curve, s, ch, L("%1: %2", "%1：%2").arg(name, channelName(ch)), easeText(a.segs[s].ease[ch]), easeText(b.segs[s].ease[ch]));
            }
        }
    }
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (a.automation[ch] == b.automation[ch]) continue;
        const auto text = [&](const CameraTrack &t) { return t.hasAutomation(ch) ? L("recorded", "記録あり") : L("none", "なし"); };
        add(Change::Kind::Automation, -1, ch, L("Automation: %1", "オートメーション：%1").arg(channelName(ch)), text(a), text(b));
    }
}

// The same point in another state of the track: by its number, or by its time if points were
// added or deleted since.
int findKey(const CameraTrack &from, int i, const CameraTrack &to)
{
    if (i < 0 || i >= from.keys.size()) return -1;
    if (from.keys.size() == to.keys.size()) return i;
    for (int k = 0; k < to.keys.size(); ++k)
        if (std::abs(to.keys[k].t - from.keys[i].t) < 0.05) return k;
    return -1;
}

// Makes the object with this id in `to` like the one in `from`: copies, adds or removes it.
template <class T>
bool copyObject(const QVector<T> &from, QVector<T> *to, const QString &id)
{
    const int i = indexOf(from, id), k = indexOf(std::as_const(*to), id);
    if (i < 0) {
        if (k >= 0) to->removeAt(k);
        return k >= 0;
    }
    if (k >= 0) (*to)[k] = from[i];
    else to->insert(std::min<qsizetype>(i, to->size()), from[i]);
    return true;
}

QJsonObject projectJson(const Project &p) { return p.toJson(); }

} // namespace

QVector<Change> findChanges(const Project &a, const Project &b)
{
    QVector<Change> out;
    const auto simple = [&](Change::Kind kind, const QString &shot, const QString &camera, const QString &where, const QString &what,
                            const QString &before, const QString &after) {
        Change c;
        c.kind = kind;
        c.shot = shot;
        c.camera = camera;
        c.where = where;
        c.what = what;
        c.before = before;
        c.after = after;
        out.push_back(c);
    };
    const QString none = QStringLiteral("—");
    for (const auto &c : a.cameras) {
        const int k = indexOf(b.cameras, c.id);
        if (k < 0) {
            simple(Change::Kind::Camera, {}, c.id, c.name, L("Camera deleted", "カメラを削除"), settingsText(c), none);
            continue;
        }
        const auto &d = b.cameras[k];
        if (!sameSettings(c, d)) simple(Change::Kind::CameraSettings, {}, c.id, d.name, L("Camera settings", "カメラの設定"), settingsText(c), settingsText(d));
        if (!sameCalibration(c, d)) simple(Change::Kind::Calibration, {}, c.id, d.name, L("Calibration", "速さの校正"), calibrationText(c), calibrationText(d));
    }
    for (const auto &d : b.cameras)
        if (indexOf(a.cameras, d.id) < 0) simple(Change::Kind::Camera, {}, d.id, d.name, L("Camera added", "カメラを追加"), none, settingsText(d));

    const auto shotText = [](const Shot &s) { return L("Cameras: %1 · %2 s", "%1 台・%2 秒").arg(s.tracks.size()).arg(s.duration(), 0, 'f', 1); };
    for (const auto &s : a.shots) {
        const int k = indexOf(b.shots, s.id);
        if (k < 0) {
            simple(Change::Kind::Shot, s.id, {}, s.name, L("Preset deleted", "プリセットを削除"), shotText(s), none);
            continue;
        }
        const Shot &t = b.shots[k];
        if (s.name != t.name) simple(Change::Kind::ShotName, s.id, {}, t.name, L("Preset name", "プリセットの名前"), s.name, t.name);
        for (const auto &tr : s.tracks)
            if (trackOf(t, tr.cameraId) < 0) {
                const auto *cam = a.camera(tr.cameraId);
                simple(Change::Kind::Track, s.id, tr.cameraId, t.name, L("Camera removed from the preset: %1", "プリセットから外したカメラ：%1").arg(cam ? cam->name : QString()), trackText(tr), none);
            }
        for (const auto &tr : t.tracks) {
            const auto *cam = b.camera(tr.cameraId);
            const int old = trackOf(s, tr.cameraId);
            if (old < 0) {
                simple(Change::Kind::Track, s.id, tr.cameraId, t.name, L("Camera added to the preset: %1", "プリセットに入れたカメラ：%1").arg(cam ? cam->name : QString()), none, trackText(tr));
                continue;
            }
            Change base;
            base.shot = s.id;
            base.camera = tr.cameraId;
            base.where = cam && t.tracks.size() > 1 ? QStringLiteral("%1 / %2").arg(t.name, cam->name) : t.name;
            trackChanges(s.tracks[old], tr, base, &out);
        }
    }
    for (const auto &t : b.shots)
        if (indexOf(a.shots, t.id) < 0) simple(Change::Kind::Shot, t.id, {}, t.name, L("Preset added", "プリセットを追加"), none, shotText(t));
    return out;
}

bool applyChange(const Change &c, const Project &from, Project *to)
{
    using Kind = Change::Kind;
    if (c.kind == Kind::Camera) {
        const bool gone = !from.camera(c.camera);
        if (!copyObject(from.cameras, &to->cameras, c.camera)) return false;
        if (gone)  // as when it is deleted by hand
            for (auto &s : to->shots)
                if (const int t = trackOf(s, c.camera); t >= 0) s.tracks.removeAt(t);
        return true;
    }
    if (c.kind == Kind::CameraSettings || c.kind == Kind::Calibration) {
        const CameraConfig *a = from.camera(c.camera);
        CameraConfig *b = to->camera(c.camera);
        if (!a || !b) return false;
        CameraConfig r = *a;
        const CameraConfig &other = *b;  // keeps the half that is not asked for
        if (c.kind == Kind::CameraSettings) {
            r.cal = other.cal;
            r.rangeMin = other.rangeMin;
            r.rangeMax = other.rangeMax;
            r.unsupported = other.unsupported;
        } else {
            r = other;
            r.cal = a->cal;
            r.rangeMin = a->rangeMin;
            r.rangeMax = a->rangeMax;
            r.unsupported = a->unsupported;
        }
        *b = r;
        return true;
    }
    if (c.kind == Kind::Shot) {
        if (!copyObject(from.shots, &to->shots, c.shot)) return false;
        // Cameras deleted since have no place in it.
        for (auto &s : to->shots)
            if (s.id == c.shot)
                s.tracks.removeIf([&](const CameraTrack &t) { return !std::as_const(*to).camera(t.cameraId); });
        return true;
    }
    const int fs = indexOf(from.shots, c.shot), ts = indexOf(std::as_const(to->shots), c.shot);
    if (fs < 0 || ts < 0) return false;
    const Shot &a = from.shots[fs];
    Shot &b = to->shots[ts];
    if (c.kind == Kind::ShotName) {
        b.name = a.name;
        return true;
    }
    const int ft = trackOf(a, c.camera), tt = trackOf(b, c.camera);
    if (c.kind == Kind::Track) {
        if (ft < 0 && tt < 0) return false;
        if (ft < 0) b.tracks.removeAt(tt);
        else if (!std::as_const(*to).camera(c.camera)) return false;
        else if (tt < 0) b.tracks.insert(std::min<qsizetype>(ft, b.tracks.size()), a.tracks[ft]);
        else b.tracks[tt] = a.tracks[ft];
        return true;
    }
    if (ft < 0 || tt < 0) return false;
    const CameraTrack &x = a.tracks[ft];
    CameraTrack &y = b.tracks[tt];
    switch (c.kind) {
    case Kind::Enabled: y.setChannelEnabled(c.ch, x.enabled[c.ch]); break;
    case Kind::Modes:
        y.exposure = x.exposure;
        y.whiteBalance = x.whiteBalance;
        break;
    case Kind::Automation: y.automation[c.ch] = x.automation[c.ch]; break;
    case Kind::KeyTime: {
        const int k = findKey(x, c.index, y);
        if (k < 0) return false;
        const double t = x.keys[c.index].t;
        if ((k > 0 && t <= y.keys[k - 1].t) || (k + 1 < y.keys.size() && t >= y.keys[k + 1].t)) return false;
        y.keys[k].t = t;
        break;
    }
    case Kind::KeyValue:
    case Kind::KeySmooth: {
        const int k = findKey(x, c.index, y);
        if (k < 0) return false;
        if (c.kind == Kind::KeyValue) y.keys[k].v[c.ch] = x.keys[c.index].v[c.ch];
        else y.keys[k].smooth = x.keys[c.index].smooth && k > 0 && k + 1 < y.keys.size();
        break;
    }
    case Kind::Curve: {
        const int k = findKey(x, c.index, y);
        if (k < 0 || k >= y.segs.size() || c.index >= x.segs.size()) return false;
        if (c.ch < 0) y.segs[k].ease = x.segs[c.index].ease;
        else y.segs[k].ease[c.ch] = x.segs[c.index].ease[c.ch];
        break;
    }
    default: return false;
    }
    ChValues unknown;
    unknown.fill(std::numeric_limits<double>::quiet_NaN());
    y.fillUnknown(unknown);
    y.applySmoothKeys();
    return true;
}

QString HistoryEntry::title() const
{
    if (changes.isEmpty()) return L("Change", "変更");
    const Change &c = changes.first();
    const QString text = c.where.isEmpty() ? c.what : QStringLiteral("%1 — %2").arg(c.what, c.where);
    return changes.size() > 1 ? L("%1 (+%2 more)", "%1（ほか %2 件）").arg(text).arg(changes.size() - 1) : text;
}

// ---------------------------------------------------------------- History

void History::reset(const Project &now)
{
    m_now = now;
    m_steps.clear();
    m_entries.clear();
    m_pos = 0;
}

bool History::commit(const Project &now, bool recalled)
{
    if (projectJson(now) == projectJson(m_now)) return false;
    HistoryEntry e;
    e.when = QDateTime::currentDateTime();
    e.before = m_now;
    e.after = now;
    e.changes = findChanges(m_now, now);
    e.recalled = recalled;
    m_now = now;
    m_steps.resize(m_pos);  // a new change ends the way forward
    m_steps.push_back(e);
    if (m_steps.size() > kMaxEntries) m_steps.removeFirst();
    m_pos = int(m_steps.size());
    m_entries.push_back(e);
    if (m_entries.size() > kMaxEntries) m_entries.removeFirst();
    return true;
}

HistoryEntry History::undo()
{
    if (!canUndo()) return {};
    const HistoryEntry e = m_steps[--m_pos];
    m_now = e.before;
    return e;
}

HistoryEntry History::redo()
{
    if (!canRedo()) return {};
    const HistoryEntry e = m_steps[m_pos++];
    m_now = e.after;
    return e;
}

QJsonValue History::toJson() const
{
    QJsonArray list;
    QJsonObject last;
    for (const auto &e : m_entries) {
        QJsonObject o{{"time", e.when.toString(Qt::ISODate)}, {"after", projectJson(e.after)}};
        const QJsonObject before = projectJson(e.before);
        if (before != last) o.insert("before", before);  // usually the state the entry before ended with
        if (e.recalled) o.insert("recalled", true);
        last = projectJson(e.after);
        list.append(o);
    }
    return QString::fromLatin1(qCompress(QJsonDocument(list).toJson(QJsonDocument::Compact), 9).toBase64());
}

void History::entriesFromJson(const QJsonValue &v)
{
    m_entries.clear();
    const QByteArray packed = QByteArray::fromBase64(v.toString().toLatin1());
    if (packed.size() < 5) return;
    const QJsonArray list = QJsonDocument::fromJson(qUncompress(packed)).array();
    Project last;
    for (const auto &item : list) {
        const QJsonObject o = item.toObject();
        HistoryEntry e;
        e.when = QDateTime::fromString(o.value("time").toString(), Qt::ISODate);
        e.before = o.contains("before") ? Project::fromJson(o.value("before").toObject()) : last;
        e.after = Project::fromJson(o.value("after").toObject());
        e.recalled = o.value("recalled").toBool();
        e.changes = findChanges(e.before, e.after);
        last = e.after;
        m_entries.push_back(e);
    }
}

} // namespace fh
