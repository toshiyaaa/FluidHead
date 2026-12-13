#include "ui/CurveEditor.h"
#include "core/Lang.h"

#include "ui/Style.h"
#include "ui/Theme.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace fh {

class CurveCanvas : public QWidget {
public:
    explicit CurveCanvas(CurveEditor *ed) : QWidget(ed), m_ed(ed)
    {
        setMinimumSize(320, 180);
        setMouseTracking(true);
    }

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *) override { m_drag = 0; }

private:
    // Another channel's curve under the mouse (not where the edited curve is), -1 = none.
    int curveAt(const QPointF &pos) const
    {
        const CameraTrack *tr = m_ed->track();
        const int seg = m_ed->m_seg;
        if (!tr || seg < 0 || seg >= tr->segs.size()) return -1;
        const double x = fromPx(pos).x();
        if (x < 0 || x > 1) return -1;
        const auto away = [&](int ch) {
            double d = 1e9;  // to the curve nearby, not just straight above: it can be steep
            for (int i = -10; i <= 10; ++i) {
                const double xi = std::clamp(x + i * 0.003, 0.0, 1.0);
                d = std::min(d, QLineF(pos, toPx(xi, tr->segs[seg].ease[ch].y(xi))).length());
            }
            return d;
        };
        const int shown = m_ed->shownChannel();
        if (away(shown) < 8) return -1;
        int best = -1;
        double bestD = 8;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (ch == shown || !tr->enabled[ch]) continue;
            const double d = away(ch);
            if (d < bestD) {
                bestD = d;
                best = ch;
            }
        }
        return best;
    }
    QRectF curveArea() const
    {
        const QRectF r = QRectF(rect()).adjusted(56, 14, -16, -14);
        return {r.left(), r.top(), r.width(), std::min(r.height() * 0.62, r.height() - 76.0)};  // room for the speed below
    }
    QRectF speedArea() const
    {
        const QRectF c = curveArea();
        const QRectF r = QRectF(rect()).adjusted(56, 14, -16, -22);
        return {c.left(), c.bottom() + 40, c.width(), r.bottom() - c.bottom() - 40};
    }
    // The curve area shows y from -0.15 to 1.15 so overshooting handles stay visible.
    QPointF toPx(double x, double y) const
    {
        const QRectF a = curveArea();
        return {a.left() + x * a.width(), a.bottom() - (y + 0.15) / 1.3 * a.height()};
    }
    QPointF fromPx(const QPointF &p) const
    {
        const QRectF a = curveArea();
        return {(p.x() - a.left()) / a.width(), (a.bottom() - p.y()) / a.height() * 1.3 - 0.15};
    }

    CurveEditor *m_ed;
    int m_drag = 0;  // 1 = first handle, 2 = second handle
};

void CurveCanvas::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), colors::background());
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.85);
    p.setFont(small);

    const CameraTrack *tr = m_ed->track();
    const CameraConfig *cam = m_ed->cam();
    const int seg = m_ed->m_seg;
    if (!tr || seg < 0 || seg + 1 >= tr->keys.size()) {
        p.setPen(colors::dimText());
        p.drawText(rect(), Qt::AlignCenter, L("Click between two points (a segment) on the timeline\nto edit how the camera moves there", "タイムラインで点と点のあいだ（区間）をクリックすると、\nその区間の動き方を編集できます"));
        return;
    }
    const QRectF a = curveArea();
    const Keyframe &k0 = tr->keys[seg], &k1 = tr->keys[seg + 1];
    const double dt = k1.t - k0.t;

    // Grid.
    p.setPen(QPen(colors::grid(), 1));
    for (int i = 0; i <= 4; ++i) {
        const double x = a.left() + a.width() * i / 4;
        p.drawLine(QPointF(x, a.top()), QPointF(x, a.bottom()));
    }
    p.drawLine(toPx(0, 0), toPx(1, 0));
    p.drawLine(toPx(0, 1), toPx(1, 1));
    p.setPen(colors::dimText());
    p.drawText(QRectF(0, toPx(0, 0).y() - 8, 52, 16), Qt::AlignRight | Qt::AlignVCenter, L("From", "始め"));
    p.drawText(QRectF(0, toPx(0, 1).y() - 8, 52, 16), Qt::AlignRight | Qt::AlignVCenter, L("To", "到着"));
    for (int i = 0; i <= 4; ++i) {
        const double x = a.left() + a.width() * i / 4;
        p.drawText(QRectF(x - 30, a.bottom() + 2, 60, 14), Qt::AlignCenter,
                   L("%1 s", "%1 秒").arg(k0.t + dt * i / 4, 0, 'f', 1));
    }

    // Curves of the other channels, faint, for reference.
    const int shown = m_ed->shownChannel();
    auto curvePath = [&](const Ease &e) {
        QPainterPath path(toPx(0, 0));
        for (int i = 1; i <= 120; ++i) {
            const double x = i / 120.0;
            path.lineTo(toPx(x, e.y(x)));
        }
        return path;
    };
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (ch == shown || !tr->enabled[ch]) continue;
        QColor c = channelColor(ch);
        c.setAlpha(120);
        p.setPen(QPen(c, 1.5));
        p.drawPath(curvePath(tr->segs[seg].ease[ch]));
    }

    const Ease e = m_ed->shownEase();
    const QColor col = channelColor(shown);
    // Handles.
    const QPointF h1 = toPx(e.x1, e.y1), h2 = toPx(e.x2, e.y2);
    p.setPen(QPen(colors::dimText(), 1, Qt::DashLine));
    p.drawLine(toPx(0, 0), h1);
    p.drawLine(toPx(1, 1), h2);
    p.setPen(QPen(col, 2.5));
    p.drawPath(curvePath(e));
    p.setPen(QPen(Qt::white, 1.5));
    p.setBrush(col);
    p.drawEllipse(h1, 6, 6);
    p.drawEllipse(h2, 6, 6);

    // Speed graph: percentage of the camera's top speed for each enabled channel.
    const QRectF s = speedArea();
    p.setPen(colors::dimText());
    p.drawText(QRectF(s.left(), s.top() - 18, s.width(), 16), Qt::AlignLeft | Qt::AlignVCenter,
               L("Speed (% of the camera's maximum)", "速さ（カメラの最高速度に対する割合）"));
    p.setPen(QPen(colors::grid(), 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(s);
    double maxPct = 100.0;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (!tr->enabled[ch] || !channelHasSpeed(ch) || !cam || cam->cal[ch].speeds.isEmpty()) continue;
        if (cam->steady()) continue;
        maxPct = std::max(maxPct, tr->peakSpeed(seg, ch) / cam->cal[ch].topSpeed() * 100.0);
    }
    const double top = maxPct > 100.0 ? maxPct * 1.05 : 100.0;
    const double y100 = s.bottom() - s.height() * 100.0 / top;
    p.setPen(QPen(colors::warn(), 1, Qt::DashLine));
    p.drawLine(QPointF(s.left(), y100), QPointF(s.right(), y100));
    p.setPen(colors::dimText());
    p.drawText(QRectF(0, y100 - 8, 52, 16), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("100%"));
    p.drawText(QRectF(0, s.bottom() - 8, 52, 16), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("0"));
    if (top > 100.0) {
        p.fillRect(QRectF(s.left(), s.top(), s.width(), y100 - s.top()), QColor(229, 57, 53, 45));
    }
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (!tr->enabled[ch] || !channelHasSpeed(ch) || !cam || cam->cal[ch].speeds.isEmpty()) continue;
        const double dv = k1.v[ch] - k0.v[ch];
        if (std::abs(dv) < 1e-9 || dt <= 0) continue;
        const double vmax = cam->cal[ch].topSpeed();
        const Ease &ce = tr->segs[seg].ease[ch];
        QPainterPath path;
        for (int i = 0; i <= 120; ++i) {
            const double x = i / 120.0;
            const double level = cam->steady() ? cam->cal[ch].speeds[cam->steadyLevel(ch, k0.v[ch], k1.v[ch], dt) - 1] : 0.0;
            const double v = !cam->steady() ? std::abs(ce.slope(x) * dv / dt) : x * dt * level < std::abs(dv) ? level : 0.0;
            const double pct = v / vmax * 100.0;
            const QPointF pt(s.left() + x * s.width(), s.bottom() - s.height() * std::min(pct, top) / top);
            if (i == 0) path.moveTo(pt);
            else path.lineTo(pt);
        }
        p.setPen(QPen(channelColor(ch), ch == shown ? 2.0 : 1.2));
        p.drawPath(path);
    }
}

void CurveCanvas::mousePressEvent(QMouseEvent *e)
{
    if (!m_ed->track() || m_ed->m_seg < 0) return;
    const Ease ease = m_ed->shownEase();
    const QPointF pos = e->position();
    auto near = [&](const QPointF &h) { return QLineF(pos, h).length() < 12; };
    if (near(toPx(ease.x1, ease.y1))) m_drag = 1;
    else if (near(toPx(ease.x2, ease.y2))) m_drag = 2;
    else if (const int ch = curveAt(pos); ch >= 0) m_ed->selectChannel(ch);
}

void CurveCanvas::mouseMoveEvent(QMouseEvent *e)
{
    if (!m_drag) {
        if (!m_ed->track() || m_ed->m_seg < 0) return;
        const Ease ease = m_ed->shownEase();
        const QPointF pos = e->position();
        const bool over = QLineF(pos, toPx(ease.x1, ease.y1)).length() < 12 || QLineF(pos, toPx(ease.x2, ease.y2)).length() < 12;
        setCursor(over ? Qt::OpenHandCursor : curveAt(pos) >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        return;
    }
    Ease ease = m_ed->shownEase();
    const QPointF v = fromPx(e->position());
    if (m_drag == 1) {
        ease.x1 = v.x();
        ease.y1 = v.y();
    } else {
        ease.x2 = v.x();
        ease.y2 = v.y();
    }
    ease.clampHandles();
    m_ed->setEase(ease);
}

// ------------------------------------------------------------------------- CurveEditor

CurveEditor::CurveEditor(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 4, 0, 0);
    auto *top = new QHBoxLayout;
    top->addWidget(makeSection(L("Segment motion", "区間の動き方"), this, &m_title), 1);
    lay->addLayout(top);

    // Whose curve is edited: all together, or one channel.
    auto *tabs = new QHBoxLayout;
    tabs->setSpacing(3);
    const auto tab = [&](const QString &text, int ch) {
        auto *b = new QPushButton(text, this);
        b->setProperty("kind", QStringLiteral("compact"));
        b->setCheckable(true);
        connect(b, &QPushButton::clicked, this, [this, ch] { selectChannel(ch); });
        tabs->addWidget(b);
        return b;
    };
    m_all = tab(L("All", "すべて"), -1);
    m_all->setToolTip(L("Gives every channel the same curve: pan, tilt, zoom and the rest start and stop at the same time", "すべての項目を同じカーブにします。パン・チルト・ズームなどが同時に動き出して同時に止まります"));
    for (int ch = 0; ch < kChannelCount; ++ch) {
        m_tabs[ch] = tab(channelName(ch), ch);
        const QString c = channelColor(ch).name();
        m_tabs[ch]->setStyleSheet(QStringLiteral("QPushButton:enabled { color: %1; } QPushButton:checked { color: #121417; background: %1; border-color: %1; }").arg(c));
    }
    tabs->addStretch();
    lay->addLayout(tabs);

    m_presetBar = new QWidget(this);
    auto *pl = new QHBoxLayout(m_presetBar);
    pl->setContentsMargins(0, 0, 0, 0);
    for (const auto &pr : easePresets()) {
        auto *b = new QPushButton(pr.name, m_presetBar);
        b->setToolTip(pr.hint);
        const Ease e = pr.ease;
        connect(b, &QPushButton::clicked, this, [this, e] { applyPreset(e); });
        pl->addWidget(b);
    }
    pl->addStretch();
    lay->addWidget(m_presetBar);

    m_canvas = new CurveCanvas(this);
    lay->addWidget(m_canvas, 1);
    m_info = new QLabel(this);
    m_info->setWordWrap(true);
    lay->addWidget(m_info);
    refresh();
}

void CurveEditor::setSegment(int shot, int track, int seg)
{
    m_shot = shot;
    m_trackIndex = track;
    m_seg = seg;
    refresh();
}

const CameraTrack *CurveEditor::track() const
{
    const Project *p = m_project;
    if (!p || m_shot < 0 || m_shot >= p->shots.size()) return nullptr;
    const Shot &s = p->shots[m_shot];
    return m_trackIndex >= 0 && m_trackIndex < s.tracks.size() ? &s.tracks[m_trackIndex] : nullptr;
}

CameraTrack *CurveEditor::editTrack()
{
    return track() ? &m_project->shots[m_shot].tracks[m_trackIndex] : nullptr;
}

const CameraConfig *CurveEditor::cam() const
{
    const CameraTrack *t = track();
    return t ? std::as_const(*m_project).camera(t->cameraId) : nullptr;
}

void CurveEditor::refresh()
{
    const CameraTrack *tr = track();
    const CameraConfig *cam = this->cam();
    const bool ok = tr && m_seg >= 0 && m_seg + 1 < tr->keys.size();
    m_presetBar->setEnabled(ok);
    if (m_selected >= 0 && tr && !tr->enabled[m_selected]) m_selected = -1;
    m_all->setEnabled(ok);
    m_all->setChecked(m_selected < 0);
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const bool used = ok && tr->enabled[ch];
        m_tabs[ch]->setEnabled(used);
        m_tabs[ch]->setVisible(used || !isLookChannel(ch));  // all of them would not fit
        m_tabs[ch]->setChecked(m_selected == ch);
        m_tabs[ch]->setToolTip(used || !ok ? L("Edits the curve of %1 only", "%1 のカーブだけを調整します").arg(channelName(ch))
                                           : L("%1 is not part of this move. Turn it on with \"%2\" at the left of the timeline", "%1 は動きに入っていません。タイムラインの左の「%2」で入れてください").arg(channelName(ch), channelShort(ch)));
    }
    if (ok) {
        const int n = tr->keys.size();
        auto keyName = [&](int i) {
            return i == 0 ? L("Start", "スタート") : i == n - 1 ? L("End", "エンド") : L("Point %1", "経過点 %1").arg(i);
        };
        m_title->setText(L("Segment motion: %1 → %2%3", "区間の動き方：%1 → %2%3")
                             .arg(keyName(m_seg), keyName(m_seg + 1), cam ? L(" (%1)", "（%1）").arg(cam->name) : QString()));
    } else {
        m_title->setText(L("Segment motion", "区間の動き方"));
    }
    updateInfo();
    m_canvas->update();
}

void CurveEditor::selectChannel(int ch)
{
    m_selected = ch;
    refresh();
}

bool CurveEditor::curvesDiffer() const
{
    const CameraTrack *tr = track();
    if (!tr || m_seg < 0 || m_seg + 1 >= tr->keys.size()) return false;
    const Ease &a = tr->segs[m_seg].ease[shownChannel()];
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (!tr->enabled[ch]) continue;
        const Ease &b = tr->segs[m_seg].ease[ch];
        if (!tr->keys[m_seg].smooth && (a.x1 != b.x1 || a.y1 != b.y1)) return true;
        if (!tr->keys[m_seg + 1].smooth && (a.x2 != b.x2 || a.y2 != b.y2)) return true;
    }
    return false;
}

int CurveEditor::shownChannel() const
{
    const CameraTrack *tr = track();
    if (m_selected >= 0) return m_selected;
    if (tr)
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (tr->enabled[ch]) return ch;
    return Pan;
}

Ease CurveEditor::shownEase() const
{
    const CameraTrack *tr = track();
    if (!tr || m_seg < 0 || m_seg >= tr->segs.size()) return {};
    return tr->segs[m_seg].ease[shownChannel()];
}

QVector<int> CurveEditor::editedChannels() const
{
    if (m_selected >= 0) return {m_selected};
    QVector<int> all;
    for (int ch = 0; ch < kChannelCount; ++ch) all.push_back(ch);
    return all;
}

void CurveEditor::setEase(const Ease &e)
{
    CameraTrack *tr = editTrack();
    if (!tr || m_seg < 0 || m_seg >= tr->segs.size()) return;
    for (int ch : editedChannels()) tr->segs[m_seg].ease[ch] = e;
    tr->applySmoothKeys();
    updateInfo();
    m_canvas->update();
    emit edited();
}

void CurveEditor::applyPreset(const Ease &e)
{
    setEase(e);
}

void CurveEditor::updateInfo()
{
    const CameraTrack *tr = track();
    const CameraConfig *cam = this->cam();
    if (!tr || m_seg < 0 || m_seg + 1 >= tr->keys.size()) {
        m_info->clear();
        return;
    }
    QStringList parts;
    const double dt = tr->keys[m_seg + 1].t - tr->keys[m_seg].t;
    parts << L("This segment: %1 s", "この区間は %1 秒").arg(dt, 0, 'f', 2);
    int slowest = -1;
    const double longest = cam ? tr->longestTime(m_seg, *cam, &slowest) : 0.0;
    if (slowest >= 0)
        parts << (cam->cal[slowest].measured ? L("at most %1 s (%2)", "最長 %1 秒（%2）") : L("at most about %1 s (%2)", "最長 約 %1 秒（%2）"))
                     .arg(longest, 0, 'f', 1).arg(channelName(slowest));
    bool over = false;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (!tr->enabled[ch] || !channelHasSpeed(ch) || !cam || cam->steady() || cam->cal[ch].speeds.isEmpty()) continue;
        const double pct = tr->peakSpeed(m_seg, ch) / cam->cal[ch].topSpeed() * 100.0;
        if (pct < 0.5) continue;
        parts << L("%1 max %2%", "%1 最大 %2%").arg(channelName(ch)).arg(pct, 0, 'f', 0);
        over = over || pct > 100.0;
    }
    if (cam && cam->steady()) {
        for (int ch : {Pan, Tilt, Zoom}) {
            const double way = std::abs(tr->keys[m_seg + 1].v[ch] - tr->keys[m_seg].v[ch]);
            if (!tr->enabled[ch] || way < 1.0) continue;
            const auto &speeds = cam->cal[ch].speeds;
            const int level = cam->steadyLevel(ch, tr->keys[m_seg].v[ch], tr->keys[m_seg + 1].v[ch], dt);
            parts << L("%1: speed %2 of %3, there after %4 s", "%1：速さ %2／%3、%4 秒で到着").arg(channelName(ch)).arg(level).arg(speeds.size()).arg(way / speeds[level - 1], 0, 'f', 1);
            over = over || tr->tooFast(m_seg, ch, *cam);
        }
        QString text = parts.join(QStringLiteral("　"));
        text += L("<br><span style='color:#FDD663'>This camera has only a few fixed speeds. It moves at the slowest one that is in time and then waits; the curve is not used for pan, tilt and zoom.</span>",
                  "<br><span style='color:#FDD663'>このカメラの速さは数段階だけです。時間に間に合ういちばん遅い速さで動き、着いたら待ちます。パン・チルト・ズームにカーブは使いません。</span>");
        if (over) text += L("<br><span style='color:#F28B82'>Too short: the camera does not get there in time. Make the segment longer.</span>", "<br><span style='color:#F28B82'>時間が足りず、カメラが間に合いません。この区間を長くしてください。</span>");
        m_info->setText(text);
        return;
    }
    QString text = parts.join(QStringLiteral("　"));
    if (over)
        text += L("<br><span style='color:#F28B82'>This is faster than the camera can move. Make the segment longer or the curve gentler.</span>", "<br><span style='color:#F28B82'>カメラの最高速度を超えています。この区間の時間を長くするか、動き方をなだらかにしてください。</span>");
    if (slowest >= 0 && dt > longest)
        text += L("<br><span style='color:#FDD663'>Too long: %1 would have to move slower than its slowest speed, so it stops and goes. Shorten the segment or make the move larger.</span>",
                  "<br><span style='color:#FDD663'>長すぎます。%1 がカメラのいちばん遅い速さより遅くなり、止まったり動いたりします。時間を短くするか、動く量を大きくしてください。</span>").arg(channelName(slowest));
    if (tr->keys[m_seg].smooth || tr->keys[m_seg + 1].smooth)
        text += L("<br><span style='color:#8E9099'>Next to a smooth pass-through point, the handle height is set automatically so the speed stays continuous.</span>", "<br><span style='color:#8E9099'>「なめらかに通る」点の側のハンドルの高さは、速さが途切れないように自動で決まります。</span>");
    const QString note = QStringLiteral("<br><span style='color:#FDD663'>%1</span>");
    if (m_selected < 0 && curvesDiffer()) {
        text += note.arg(L("The channels have different curves here. Changing the curve under \"All\" makes them the same again.", "この区間は項目ごとにカーブが違います。「すべて」で変えると、全部が同じカーブになります。"));
    } else if (m_selected >= 0 && tr->hasAutomation(m_selected)) {
        text += note.arg(L("%1 follows its recorded automation, so this curve has no effect.", "%1 は記録したオートメーションのとおりに変わるので、このカーブは使われません。").arg(channelName(m_selected)));
    } else if (m_selected >= 0 && tr->keys[m_seg].v[m_selected] == tr->keys[m_seg + 1].v[m_selected]) {
        text += note.arg(L("%1 has the same value at both points, so it does not move in this segment.", "%1 は両方の点で同じ値なので、この区間では動きません。").arg(channelName(m_selected)));
    }
    m_info->setText(text);
}

} // namespace fh
