#include "ui/TimelineWidget.h"
#include "core/Lang.h"

#include "ui/Style.h"

#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QHelpEvent>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace fh {
namespace {

constexpr int kHeader = 196;
constexpr int kRuler = 26;
constexpr int kRow = 98;
constexpr int kAddRow = 30;
constexpr double kMinGap = 0.1;   // seconds between two points
constexpr double kMinOffset = -0.5;
constexpr double kLastTime = 6 * 3600.0;   // the axis ends here

double niceStep(double pxPerSec)
{
    for (double s : {0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 60.0})
        if (s * pxPerSec >= 60) return s;
    return 120.0;
}

} // namespace

TimelineWidget::TimelineWidget(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    m_edge = new QTimer(this);
    m_edge->setInterval(30);
    connect(m_edge, &QTimer::timeout, this, [this] {
        const double out = m_dragX > width() - 24 ? m_dragX - (width() - 24) : m_dragX < kHeader + 8 ? m_dragX - (kHeader + 8) : 0.0;
        if (m_drag != Drag::Key || out == 0.0) return m_edge->stop();
        m_userZoomed = true;
        setOffset(m_offset + std::clamp(out / 24.0, -2.0, 2.0) * 8.0 / m_scale);
        dragKeyTo(m_dragX, m_dragFine);
    });
}

int TimelineWidget::headerWidth() { return kHeader; }

Shot *TimelineWidget::shot() const
{
    return m_project && m_shotIndex >= 0 && m_shotIndex < m_project->shots.size() ? &m_project->shots[m_shotIndex] : nullptr;
}

void TimelineWidget::setShot(Project *project, int index)
{
    m_project = project;
    m_shotIndex = index;
    m_track = m_key = m_seg = -1;
    m_drag = Drag::None;
    if (shot() && !shot()->tracks.isEmpty()) {
        m_track = 0;
        if (shot()->tracks[0].segs.size() > 0) m_seg = 0;  // show the first move in the curve editor
    }
    m_userZoomed = false;
    fitToView();
    updateMinimumHeight();
    emit selectionChanged();
}

void TimelineWidget::showShot(int index)
{
    m_shotIndex = index;
    m_drag = Drag::None;
    refresh();
    update();
}

void TimelineWidget::refresh()
{
    if (shot()) {
        if (m_track >= shot()->tracks.size()) m_track = shot()->tracks.size() - 1;
        if (m_track >= 0) {
            const auto &tr = shot()->tracks[m_track];
            if (m_key >= tr.keys.size()) m_key = -1;
            if (m_seg >= tr.segs.size()) m_seg = -1;
        } else {
            m_key = m_seg = -1;
        }
    }
    updateMinimumHeight();
    if (m_userZoomed) setOffset(m_offset);  // the length may have changed
    else fitToView();
}

void TimelineWidget::fitToView()
{
    const double dur = std::max(8.0, shot() ? shot()->duration() + 1.0 : 8.0);
    const double w = std::max(200, width() - kHeader - 20);
    m_userZoomed = false;
    m_scale = w / (dur + 0.5);
    setOffset(kMinOffset);
}

double TimelineWidget::visibleSeconds() const { return std::max(1, width() - kHeader) / m_scale; }

double TimelineWidget::maxOffset() const
{
    // Half a page of empty time behind the last point, and always half a page more than is shown
    // now: scrolling on leads to later and later times.
    const double half = 0.5 * visibleSeconds();
    const double end = std::max({8.0, shot() ? shot()->duration() : 0.0, m_userZoomed ? m_offset + 2 * half : 0.0}) + half;
    return std::max(kMinOffset, std::min(end, kLastTime) - 2 * half);
}

void TimelineWidget::setOffset(double seconds)
{
    m_offset = std::clamp(seconds, kMinOffset, maxOffset());
    const double most = maxOffset();
    // While the handle is held the bar keeps its range, or the handle would slip away from the mouse.
    if (m_bar && !m_bar->isSliderDown()) {  // milliseconds
        const QSignalBlocker b(m_bar);
        const int page = int(visibleSeconds() * 1000);
        m_bar->setRange(int(kMinOffset * 1000), int(std::ceil(most * 1000)));
        m_bar->setPageStep(page);
        m_bar->setSingleStep(std::max(1, page / 20));
        m_bar->setValue(int(std::lround(m_offset * 1000)));
    }
    update();
}

void TimelineWidget::setTimeScrollBar(QScrollBar *bar)
{
    m_bar = bar;
    connect(bar, &QScrollBar::valueChanged, this, [this](int ms) {
        m_userZoomed = true;
        setOffset(ms / 1000.0);
    });
    connect(bar, &QScrollBar::sliderReleased, this, [this] { setOffset(m_offset); });
    setOffset(m_offset);
}

void TimelineWidget::resizeEvent(QResizeEvent *)
{
    updateMinimumHeight();
    if (m_userZoomed) setOffset(m_offset);
    else fitToView();
}

void TimelineWidget::updateMinimumHeight()
{
    const int rows = shot() ? shot()->tracks.size() : 0;
    setMinimumHeight(kRuler + rows * kRow + kAddRow + 4);
}

void TimelineWidget::setPlayhead(double t)
{
    const auto visible = [this] { return m_playhead >= m_offset && m_playhead <= m_offset + visibleSeconds(); };
    const bool wasVisible = visible();
    m_playhead = std::max(0.0, t);
    // Turn the page when the playhead runs out of the view, unless the user looks elsewhere.
    if (m_drag == Drag::None && wasVisible && !visible()) setOffset(m_playhead - 0.05 * visibleSeconds());
    update();
}

void TimelineWidget::select(int track, int key, int seg)
{
    m_track = track;
    m_key = key;
    m_seg = seg;
    update();
    emit selectionChanged();
}

double TimelineWidget::xOf(double t) const { return kHeader + (t - m_offset) * m_scale; }
double TimelineWidget::tOf(double x) const { return (x - kHeader) / m_scale + m_offset; }

QRectF TimelineWidget::rowRect(int track) const
{
    return {0, double(kRuler + track * kRow), double(width()), double(kRow)};
}

int TimelineWidget::rowAt(double y) const
{
    if (y < kRuler || !shot()) return -1;
    const int i = int((y - kRuler) / kRow);
    if (i < shot()->tracks.size()) return i;
    if (y < kRuler + shot()->tracks.size() * kRow + kAddRow) return shot()->tracks.size();
    return -1;
}

int TimelineWidget::keyAt(int track, double x) const
{
    if (!shot() || track < 0 || track >= shot()->tracks.size()) return -1;
    const auto &keys = shot()->tracks[track].keys;
    int best = -1;
    double bestD = 9.0;
    for (int i = 0; i < keys.size(); ++i) {
        const double d = std::abs(xOf(keys[i].t) - x);
        if (d < bestD) {
            bestD = d;
            best = i;
        }
    }
    return best;
}

QRectF TimelineWidget::chipRect(int track, int ch) const
{
    const QRectF r = rowRect(track);
    // Head and lens on the first line, picture on the other two.
    const int line = ch < ColorTemp ? 0 : ch < Gain ? 1 : 2;
    const int first = line == 0 ? int(Pan) : line == 1 ? int(ColorTemp) : int(Gain);
    return {10.0 + (ch - first) * 30, r.top() + 29 + line * 22, 26, 19};
}

QRectF TimelineWidget::removeRect(int track) const
{
    const QRectF r = rowRect(track);
    return {double(kHeader - 26), r.top() + 8, 18, 18};
}

QString TimelineWidget::alignText() const
{
    const CameraConfig *c = shot() && m_track >= 0 && m_track < shot()->tracks.size() ? m_project->camera(shot()->tracks[m_track].cameraId) : nullptr;
    return L("⇄ Align all cameras with %1", "⇄ 全カメラの動きを %1 にそろえる").arg(c ? c->name : QStringLiteral("—"));
}

QRectF TimelineWidget::alignRect() const
{
    if (!shot() || shot()->tracks.size() < 2 || m_track < 0 || !m_editable) return {};
    return {kHeader + 8.0, double(kRuler + shot()->tracks.size() * kRow + 3), fontMetrics().horizontalAdvance(alignText()) + 20.0, kAddRow - 5.0};
}

bool TimelineWidget::event(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        auto *he = static_cast<QHelpEvent *>(e);
        if (alignRect().contains(he->pos())) {
            QToolTip::showText(he->globalPos(), L("The other cameras get the times and curves of the selected camera, so they start, move and stop together.\nIf a camera is not fast enough, all of them get more time",
                                                  "選んだカメラの点の時刻とカーブを、ほかのカメラにも使います。同時に動き出し、同じ調子で動き、同時に止まります。\n速さが足りないカメラがあれば、全カメラの時間を延ばします"), this);
            return true;
        }
        const int row = rowAt(he->pos().y());
        if (shot() && row >= 0 && row < shot()->tracks.size()) {
            for (int ch = 0; ch < kChannelCount; ++ch) {
                const QRectF c = chipRect(row, ch);
                if (!c.contains(he->pos())) continue;
                QString text = L("%1: click to include it in the move or take it out", "%1：クリックで、動きに入れる／外す").arg(channelName(ch));
                const CameraConfig *cam = m_project->camera(shot()->tracks[row].cameraId);
                if (cam && cam->unsupported[ch]) {
                    QToolTip::showText(he->globalPos(), L("%1: this camera does not support it (found by the calibration)", "%1：このカメラでは使えません（校正で確かめた結果です）").arg(channelName(ch)), this, c.toAlignedRect());
                    return true;
                }
                if (ch == Gain || ch == Shutter)
                    text += L("\nThe exposure is switched to manual. Cannot be used together with the gain limit", "\n露出は手動に切り替わります。ゲインリミットとは一緒には使えません");
                if (ch == GainLimit)
                    text += L("\nHow far the automatic exposure may raise the gain. Cannot be used together with gain and shutter", "\n自動露出がゲインをどこまで上げてよいかの上限です。ゲイン・シャッターとは一緒には使えません");
                if (ch == ColorTemp || ch == RGain || ch == BGain)
                    text += L("\nColor temperature and R / B gain cannot be used together", "\n色温度と R／B ゲインは一緒には使えません");
                if (const CameraTrack &tr = shot()->tracks[row]; tr.enabled[ch] && !tr.keys.isEmpty() && !tr.acts(ch))
                    text += modeAllows(ch, tr.exposure, tr.whiteBalance)
                                ? L("\nNo value yet: set it once on the right, then add or update a point", "\nまだ値がありません。右のパネルで一度設定してから、点を追加・更新してください")
                                : L("\nLeft to the camera: the points were stored with exposure \"%1\" and white balance \"%2\"", "\nカメラにまかせます（露出「%1」、ホワイトバランス「%2」で記憶したため）")
                                      .arg(exposureName(tr.exposure), whiteBalanceName(tr.whiteBalance));
                if (shot()->tracks[row].hasAutomation(ch))
                    text += L("\nFollows its recorded automation instead of the points. Right-click to delete it", "\n点の値ではなく、記録したオートメーションのとおりに変わります。右クリックで消せます");
                QToolTip::showText(he->globalPos(), text, this, c.toAlignedRect());
                return true;
            }
        }
        QToolTip::hideText();
        return true;
    }
    return QWidget::event(e);
}

void TimelineWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), colors::background());
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.85);

    // Ruler.
    p.fillRect(QRectF(kHeader, 0, width() - kHeader, kRuler), colors::panel());
    if (m_touch) p.fillRect(QRectF(kHeader, 0, width() - kHeader, kRuler), colors::accentFill());
    p.setFont(small);
    const double step = niceStep(m_scale);
    const double first = std::ceil(std::max(m_offset, 0.0) / step) * step;
    for (double t = first; xOf(t) < width(); t += step) {
        const double x = xOf(t);
        p.setPen(colors::grid());
        p.drawLine(QPointF(x, kRuler - 6), QPointF(x, height()));
        p.setPen(colors::dimText());
        const double ph = xOf(m_playhead);
        if (x + 3 < ph + 80 && x + 50 > ph) continue;
        p.drawText(QRectF(x + 3, 2, 60, kRuler - 6), Qt::AlignLeft | Qt::AlignVCenter,
                   step < 1.0 ? QStringLiteral("%1").arg(t, 0, 'f', 1) : L("%1 s", "%1 秒").arg(t, 0, 'f', 0));
    }

    if (!shot()) {
        p.setPen(colors::dimText());
        p.drawText(rect().adjusted(kHeader, kRuler, 0, 0), Qt::AlignCenter, L("Choose a preset on the left, or create a new one", "左の一覧でプリセットを選ぶか、新しく作ってください"));
        return;
    }

    for (int i = 0; i < shot()->tracks.size(); ++i) paintRow(p, i);

    // "Add camera" row.
    const QRectF add(0, kRuler + shot()->tracks.size() * kRow, kHeader, kAddRow);
    p.setPen(m_editable ? colors::accent() : colors::dimText());
    p.setFont(font());
    p.drawText(add.adjusted(10, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, L("+ Add camera", "＋ カメラを追加"));

    if (const QRectF align = alignRect(); !align.isEmpty()) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0x2C, 0x30, 0x38));
        p.drawRoundedRect(align, 2, 2);
        p.setBrush(Qt::NoBrush);
        p.setPen(colors::accent());
        p.drawText(align, Qt::AlignCenter, alignText());
    }

    // Header separator and playhead.
    p.setPen(QPen(colors::grid(), 1));
    p.drawLine(QPointF(kHeader, 0), QPointF(kHeader, height()));
    const double px = xOf(m_playhead);
    if (px >= kHeader) {
        p.setPen(QPen(colors::playhead(), 1.5));
        p.drawLine(QPointF(px, 0), QPointF(px, height()));
        QPainterPath tri;
        tri.moveTo(px - 6, 0);
        tri.lineTo(px + 6, 0);
        tri.lineTo(px, 9);
        tri.closeSubpath();
        p.fillPath(tri, colors::playhead());
        p.setFont(small);
        p.setPen(Qt::white);
        p.drawText(QRectF(px + 8, 0, 70, kRuler), Qt::AlignLeft | Qt::AlignVCenter, L("%1 s", "%1 秒").arg(m_playhead, 0, 'f', 2));
    }
}

void TimelineWidget::paintRow(QPainter &p, int i)
{
    const CameraTrack &tr = shot()->tracks[i];
    const CameraConfig *cam = m_project ? m_project->camera(tr.cameraId) : nullptr;
    const QRectF r = rowRect(i);
    p.fillRect(r, i == m_track ? colors::rowSelected() : colors::row());
    p.setPen(QPen(colors::background(), 2));
    p.drawLine(r.bottomLeft(), r.bottomRight());
    if (i == m_track) p.fillRect(QRectF(r.left(), r.top(), 3, r.height() - 1), colors::accent());

    // Header: name, channel chips, remove.
    QFont bold = font();
    bold.setBold(true);
    p.setFont(bold);
    p.setPen(colors::text());
    p.drawText(QRectF(10, r.top() + 6, kHeader - 40, 22), Qt::AlignLeft | Qt::AlignVCenter,
               cam ? cam->name : L("(deleted camera)", "（削除されたカメラ）"));
    const int nameWidth = p.fontMetrics().horizontalAdvance(cam ? cam->name : QString());
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.85);
    p.setFont(small);
    if (cam && cam->protocol != Protocol::Simulator) {  // which one it is, whatever its name
        const QRectF at(10 + nameWidth + 8, r.top() + 6, kHeader - 40 - nameWidth - 8, 22);
        p.setPen(colors::dimText());
        if (p.fontMetrics().horizontalAdvance(cam->host) <= at.width()) p.drawText(at, Qt::AlignLeft | Qt::AlignVCenter, cam->host);
    }
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const QRectF c = chipRect(i, ch);
        if (cam && cam->unsupported[ch]) {
            p.setPen(QPen(colors::grid(), 1, Qt::DotLine));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(c, 2, 2);
            p.setPen(colors::grid());
            p.drawText(c, Qt::AlignCenter, channelShort(ch));
            continue;
        }
        const bool on = tr.enabled[ch];
        // In the move, but idle: the stored mode does not use it, or no point has a value.
        const bool idle = on && !tr.keys.isEmpty() && !tr.acts(ch);
        QColor fill = channelColor(ch);
        if (idle) fill.setAlpha(110);
        p.setPen(QPen(channelColor(ch), 1));
        p.setBrush(on ? fill : Qt::NoBrush);
        p.drawRoundedRect(c, 2, 2);
        p.setPen(on ? colors::background() : channelColor(ch));
        p.drawText(c, Qt::AlignCenter, channelShort(ch));
        if (tr.hasAutomation(ch)) {  // recorded
            p.setPen(QPen(colors::background(), 1));
            p.setBrush(colors::playhead());
            p.drawEllipse(QPointF(c.right() - 1, c.top() + 1), 4, 4);
        }
    }
    p.setBrush(Qt::NoBrush);
    if (m_editable) {
        p.setPen(colors::dimText());
        p.drawText(removeRect(i), Qt::AlignCenter, QStringLiteral("✕"));
    }

    p.save();
    p.setClipRect(QRectF(kHeader, r.top(), width() - kHeader, r.height()));
    const int n = tr.keys.size();

    // Selected segment, and segments asking more than the camera can do.
    for (int s = 0; s + 1 < n; ++s) {
        const QRectF seg(xOf(tr.keys[s].t), r.top() + 4, xOf(tr.keys[s + 1].t) - xOf(tr.keys[s].t), r.height() - 8);
        if (i == m_track && s == m_seg) p.fillRect(seg, colors::accentFill());
        bool over = false;
        for (int ch = 0; cam && ch < kChannelCount; ++ch)
            over = over || tr.tooFast(s, ch, *cam);
        if (over) p.fillRect(QRectF(seg.left(), seg.bottom() - 5, seg.width(), 5), colors::warn());
    }

    paintLimits(p, i);

    // Mini curves, each channel normalized to its own range in this track.
    if (n >= 2) {
        const double y0 = r.top() + 12, y1 = r.bottom() - 12;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!tr.acts(ch)) continue;
            double lo = tr.keys[0].v[ch], hi = lo;
            for (const auto &k : tr.keys) {
                lo = std::min(lo, k.v[ch]);
                hi = std::max(hi, k.v[ch]);
            }
            if (tr.hasAutomation(ch)) {
                lo = hi = tr.automation[ch].first().y();
                for (const QPointF &a : tr.automation[ch]) {
                    lo = std::min(lo, a.y());
                    hi = std::max(hi, a.y());
                }
            }
            if (!(hi - lo >= 1e-9)) continue;  // also if a point has no value
            QPainterPath path;
            const double ta = tr.keys.first().t, tb = tr.keys.last().t;
            const int steps = std::clamp(int((xOf(tb) - xOf(ta)) / 3), 2, 600);
            for (int k = 0; k <= steps; ++k) {
                const double t = ta + (tb - ta) * k / steps;
                ChValues pos, vel;
                tr.sample(t, pos, vel);
                const QPointF pt(xOf(t), y1 - (pos[ch] - lo) / (hi - lo) * (y1 - y0));
                if (k == 0) path.moveTo(pt);
                else path.lineTo(pt);
            }
            QColor c = channelColor(ch);
            c.setAlpha(i == m_track ? 230 : 150);
            p.setPen(QPen(c, 1.6));
            p.drawPath(path);
        }
    }

    // Points.
    const double cy = r.center().y();
    for (int k = 0; k < n; ++k) {
        const QPointF c(xOf(tr.keys[k].t), cy);
        const QColor col = k == 0 ? colors::start() : k == n - 1 ? colors::end() : colors::via();
        const bool sel = i == m_track && k == m_key;
        p.setPen(QPen(sel ? Qt::white : QColor(0x10, 0x10, 0x10), sel ? 2.0 : 1.0));
        p.setBrush(col);
        if (tr.keys[k].smooth) {
            p.drawEllipse(c, 7, 7);
        } else {
            QPolygonF d;
            d << QPointF(c.x(), c.y() - 9) << QPointF(c.x() + 9, c.y()) << QPointF(c.x(), c.y() + 9) << QPointF(c.x() - 9, c.y());
            p.drawPolygon(d);
        }
        p.setPen(colors::text());
        const QString label = k == 0 ? QStringLiteral("S") : k == n - 1 ? QStringLiteral("E") : QString::number(k);
        p.drawText(QRectF(c.x() - 20, r.top() + 1, 40, 14), Qt::AlignCenter, label);
    }
    if (n == 0) {
        p.setPen(colors::dimText());
        p.drawText(r.adjusted(kHeader + 10, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   L("Frame the shot and press \"Add current position as a point\", or double-click here", "カメラを構図に合わせて「今の位置を点として追加」、またはここをダブルクリック"));
    }
    p.restore();
}

void TimelineWidget::paintLimits(QPainter &p, int i)
{
    const CameraTrack &tr = shot()->tracks[i];
    const CameraConfig *cam = m_project->camera(tr.cameraId);
    const QRectF r = rowRect(i);
    const int n = tr.keys.size();
    double taken = kHeader;  // right end of the texts so far
    for (int s = 0; cam && s + 1 < n; ++s) {
        int ch = -1;
        const double limit = tr.longestTime(s, *cam, &ch);
        if (ch < 0) continue;
        const double from = tr.keys[s].t + limit, to = tr.keys[s + 1].t;
        const bool tooLong = from < to, last = s + 2 == n;
        // Always where it is exceeded and behind the end; otherwise only for what is being edited.
        const bool edited = i == m_track && (s == m_seg || s == m_key || s + 1 == m_key);
        if (!tooLong && !last && !edited) continue;
        const double x = xOf(from), x1 = last ? double(width()) : tooLong ? xOf(to) : x;
        if (x > width() || std::max(x, x1) < kHeader) continue;
        QColor c = colors::via();
        if (x1 > x) {
            QColor fill = c;
            fill.setAlpha(tooLong ? 110 : 45);
            p.fillRect(QRectF(x, r.top() + 4, x1 - x, r.height() - 8), QBrush(fill, Qt::BDiagPattern));
        }
        p.setPen(QPen(c, 1.5, Qt::DashLine));
        p.drawLine(QPointF(x, r.top() + 2), QPointF(x, r.bottom() - 2));
        const QString text = (cam->cal[ch].measured ? L("Limit %1 s (%2)", "限界 %1 秒（%2）") : L("Limit about %1 s (%2)", "限界 約 %1 秒（%2）"))
                                 .arg(limit, 0, 'f', 1).arg(channelName(ch));
        const double w = p.fontMetrics().horizontalAdvance(text) + 8;
        const bool left = x + w > width() && x - w > kHeader;
        const QRectF box(std::max(left ? x - w : x, taken), r.bottom() - 18, w, 15);
        taken = box.right() + 2;
        p.fillRect(box, colors::background());
        p.setPen(c);
        p.drawText(box, Qt::AlignCenter, text);
    }
}

void TimelineWidget::setTouchMode(bool on, bool allowed)
{
    if (m_drag == Drag::Touch && !(on && allowed)) m_drag = Drag::None;
    m_touch = on;
    m_touchAllowed = allowed;
    update();
}

void TimelineWidget::touchPress(const QPointF &pos)
{
    if (!shot() || !m_touchAllowed) return;
    double t = std::clamp(tOf(pos.x()), 0.0, shot()->duration());
    const int row = rowAt(pos.y());
    if (row >= 0 && row < shot()->tracks.size()) {
        const int k = keyAt(row, pos.x());
        if (k >= 0) t = shot()->tracks[row].keys[k].t;  // exactly on the point
        select(row, k, k >= 0 ? -1 : shot()->tracks[row].segmentAt(t));
    }
    m_drag = Drag::Touch;
    setPlayhead(t);
    emit playheadMoved(m_playhead);
    emit touchStarted(m_playhead);
}

void TimelineWidget::jumpToKey(int dir)
{
    if (!shot() || m_drag != Drag::None || (m_touch && !m_touchAllowed)) return;
    constexpr double same = 1e-3;
    int track = -1, key = -1;
    double best = 0.0;
    const auto &tracks = shot()->tracks;
    for (int i = 0; i < tracks.size(); ++i) {
        for (int k = 0; k < tracks[i].keys.size(); ++k) {
            const double t = tracks[i].keys[k].t, away = (t - m_playhead) * dir;
            if (away < same) continue;
            const double d = (best - t) * dir;  // > 0: nearer than the best so far
            // Points of several cameras at the same time: stay on the selected camera.
            if (track < 0 || d > same || (d > -same && i == m_track)) {
                track = i;
                key = k;
                best = t;
            }
        }
    }
    if (track < 0) return;
    select(track, key, -1);
    setPlayhead(best);
    const double page = visibleSeconds();
    if (best < m_offset || best > m_offset + page) setOffset(best - 0.5 * page);
    emit playheadMoved(m_playhead);
    if (m_touch) {
        emit touchStarted(m_playhead);
        emit touchEnded();
    }
}

void TimelineWidget::hideEvent(QHideEvent *)
{
    if (m_drag == Drag::Touch) emit touchEnded();
    m_drag = Drag::None;
}

void TimelineWidget::mousePressEvent(QMouseEvent *e)
{
    setFocus();
    const QPointF pos = e->position();
    if (m_drag == Drag::Touch) return;  // another button
    if (alignRect().contains(pos)) {
        if (e->button() == Qt::LeftButton) emit alignRequested();
        return;
    }
    if (m_touch && pos.x() >= kHeader) {
        if (e->button() == Qt::LeftButton) touchPress(pos);
        return;
    }
    if (pos.y() < kRuler && pos.x() >= kHeader) {
        m_drag = Drag::Playhead;
        setPlayhead(tOf(pos.x()));
        emit playheadMoved(m_playhead);
        return;
    }
    const int row = rowAt(pos.y());
    if (!shot() || row < 0) return;
    if (row == shot()->tracks.size()) {
        if (pos.x() < kHeader && m_editable && e->button() == Qt::LeftButton) emit addTrackRequested();
        return;
    }
    if (pos.x() < kHeader) {
        if (m_editable && e->button() == Qt::LeftButton) {
            for (int ch = 0; ch < kChannelCount; ++ch) {
                if (chipRect(row, ch).contains(pos)) {
                    CameraTrack &tr = shot()->tracks[row];
                    const CameraConfig *cam = m_project->camera(tr.cameraId);
                    if (cam && cam->unsupported[ch]) return;
                    tr.setChannelEnabled(ch, !tr.enabled[ch]);
                    if (tr.enabled[ch]) emit channelTurnedOn(row, ch);
                    else emit channelTurnedOff(row, ch);
                    update();
                    emit edited();
                    return;
                }
            }
            if (removeRect(row).contains(pos)) {
                emit removeTrackRequested(row);
                return;
            }
        }
        select(row, -1, -1);
        return;
    }
    const auto &tr = shot()->tracks[row];
    const int k = keyAt(row, pos.x());
    if (k >= 0) {
        select(row, k, -1);
        if (m_editable && e->button() == Qt::LeftButton) {
            m_drag = Drag::Key;
            m_grab = tOf(pos.x()) - tr.keys[k].t;
        }
        return;
    }
    const int seg = tr.segmentAt(tOf(pos.x()));
    select(row, -1, seg);
}

void TimelineWidget::mouseMoveEvent(QMouseEvent *e)
{
    const QPointF pos = e->position();
    if (m_drag == Drag::Playhead) {
        setPlayhead(tOf(pos.x()));
        emit playheadMoved(m_playhead);
        return;
    }
    if (m_drag == Drag::Touch) {
        if (!shot()) return;
        const double t = std::clamp(tOf(pos.x()), 0.0, shot()->duration());
        if (t == m_playhead) return;
        setPlayhead(t);
        emit playheadMoved(m_playhead);
        emit touchMoved(m_playhead);
        return;
    }
    if (m_drag == Drag::Key && shot() && m_track >= 0 && m_key >= 0) {
        m_dragX = pos.x();
        m_dragFine = e->modifiers() & Qt::ShiftModifier;
        dragKeyTo(m_dragX, m_dragFine);
        if (!m_edge->isActive() && (m_dragX > width() - 24 || m_dragX < kHeader + 8)) m_edge->start();
        return;
    }
    if (alignRect().contains(pos)) return setCursor(Qt::PointingHandCursor);
    if (m_touch && pos.x() > kHeader) return setCursor(m_touchAllowed ? Qt::PointingHandCursor : Qt::ForbiddenCursor);
    const int row = rowAt(pos.y());
    const bool overKey = shot() && row >= 0 && row < shot()->tracks.size() && pos.x() > kHeader && keyAt(row, pos.x()) >= 0;
    setCursor(overKey && m_editable ? Qt::SizeHorCursor : Qt::ArrowCursor);
}

void TimelineWidget::dragKeyTo(double x, bool fine)
{
    if (!shot() || m_track < 0 || m_track >= shot()->tracks.size()) return;
    auto &tr = shot()->tracks[m_track];
    if (m_key < 0 || m_key >= tr.keys.size()) return;
    double t = tOf(std::clamp(x, double(kHeader), double(width()))) - m_grab;
    if (!fine) t = std::round(t * 20.0) / 20.0;  // 0.05 s steps
    const double lo = m_key > 0 ? tr.keys[m_key - 1].t + kMinGap : 0.0;
    const double hi = m_key + 1 < tr.keys.size() ? tr.keys[m_key + 1].t - kMinGap : kLastTime;
    t = std::clamp(t, lo, std::max(lo, hi));
    if (t == tr.keys[m_key].t) return;
    tr.keys[m_key].t = t;
    tr.applySmoothKeys();
    update();
    emit edited();
}

void TimelineWidget::mouseReleaseEvent(QMouseEvent *e)
{
    if (m_drag == Drag::Touch) {
        if (e->button() != Qt::LeftButton) return;
        emit touchEnded();
    }
    m_drag = Drag::None;
    setOffset(m_offset);  // a dragged point may have changed the length
}

void TimelineWidget::mouseDoubleClickEvent(QMouseEvent *e)
{
    const QPointF pos = e->position();
    if (alignRect().contains(pos)) return;
    if (m_touch && pos.x() >= kHeader) return mousePressEvent(e);  // just the second of two quick touches
    if (pos.y() < kRuler && pos.x() >= kHeader) return fitToView();
    const int row = rowAt(pos.y());
    if (!shot() || !m_editable || row < 0 || row >= shot()->tracks.size() || pos.x() < kHeader) return;
    if (keyAt(row, pos.x()) >= 0) return;
    emit addKeyRequested(row, std::max(0.0, std::round(tOf(pos.x()) * 20.0) / 20.0));
}

void TimelineWidget::wheelEvent(QWheelEvent *e)
{
    // Over the camera names the wheel scrolls the rows (the scroll area does that).
    if (e->position().x() < kHeader && !(e->modifiers() & Qt::ControlModifier)) {
        e->ignore();
        return;
    }
    const double steps = (e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x()) / 120.0;
    m_userZoomed = true;
    if (e->modifiers() & Qt::ControlModifier) {
        const double tAt = tOf(e->position().x());
        m_scale = std::clamp(m_scale * std::pow(1.2, steps), 5.0, 2000.0);
        setOffset(tAt - (e->position().x() - kHeader) / m_scale);
    } else {
        setOffset(m_offset - steps * 60.0 / m_scale);
    }
}

void TimelineWidget::contextMenuEvent(QContextMenuEvent *e)
{
    const QPointF pos = e->pos();
    const int row = rowAt(pos.y());
    if (m_drag == Drag::Touch) return;
    if (!shot() || row < 0 || row >= shot()->tracks.size()) return;
    if (pos.x() < kHeader) {
        for (int ch = 0; ch < kChannelCount && m_editable; ++ch) {
            if (!chipRect(row, ch).contains(pos) || !shot()->tracks[row].hasAutomation(ch)) continue;
            QMenu menu(this);
            menu.addAction(L("Delete the recorded automation of \"%1\"", "「%1」の記録したオートメーションを消す").arg(channelName(ch)), this, [this, row, ch] {
                shot()->tracks[row].automation[ch].clear();
                emit channelTurnedOn(row, ch);
                update();
                emit edited();
            });
            menu.exec(e->globalPos());
            return;
        }
        return;
    }
    auto &tr = shot()->tracks[row];
    const int k = keyAt(row, pos.x());
    QMenu menu(this);
    if (k >= 0) {
        select(row, k, -1);
        menu.addAction(L("Move the camera to this point", "カメラをこの点へ動かす"), this, [this, row, k] { emit gotoKeyRequested(row, k); });
        if (m_editable) {
            menu.addAction(L("Set this point to the camera's current position", "この点をカメラの今の位置にする"), this, [this, row, k] { emit updateKeyRequested(row, k); });
            if (k > 0 && k + 1 < tr.keys.size()) {
                QAction *a = menu.addAction(L("Pass through smoothly without stopping", "止まらずになめらかに通る"));
                a->setCheckable(true);
                a->setChecked(tr.keys[k].smooth);
                connect(a, &QAction::toggled, this, [this, row, k](bool on) {
                    auto &t = shot()->tracks[row];
                    t.keys[k].smooth = on;
                    t.applySmoothKeys();
                    update();
                    emit edited();
                });
            }
            menu.addSeparator();
            menu.addAction(L("Delete this point", "この点を削除"), this, [this, row, k] { emit deleteKeyRequested(row, k); });
        }
    } else if (m_editable) {
        const double t = std::max(0.0, std::round(tOf(pos.x()) * 20.0) / 20.0);
        menu.addAction(L("Add a point here (%1 s) at the camera's current position", "ここ（%1 秒）にカメラの今の位置で点を追加").arg(t, 0, 'f', 2), this,
                       [this, row, t] { emit addKeyRequested(row, t); });
    }
    if (!menu.isEmpty()) menu.exec(e->globalPos());
}

void TimelineWidget::keyPressEvent(QKeyEvent *e)
{
    if ((e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) && m_editable && m_track >= 0 && m_key >= 0) {
        emit deleteKeyRequested(m_track, m_key);
        return;
    }
    QWidget::keyPressEvent(e);
}

} // namespace fh
