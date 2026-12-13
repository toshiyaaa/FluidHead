#include "ui/FramingView.h"
#include "core/Lang.h"

#include "ui/Style.h"

#include <QPainter>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace fh {

FramingView::FramingView(QWidget *parent)
    : QWidget(parent)
{
    setMinimumHeight(110);
}

void FramingView::setCamera(const CameraConfig &c)
{
    m_mirrorPan = c.cal[Pan].inverted;
    m_mirrorTilt = c.cal[Tilt].inverted;
    m_crops = c.crops();
    m_min = c.rangeMin;
    m_max = c.rangeMax;
    update();
}

void FramingView::setCurrent(const ChValues &v, const ChFlags &known)
{
    m_cur = v;
    m_known = known;
    update();
}

void FramingView::setTarget(const ChValues &v, bool show)
{
    m_target = v;
    m_showTarget = show;
    update();
}

void FramingView::setName(const QString &name, bool online, bool chosen)
{
    m_name = name;
    m_online = online;
    m_chosen = chosen;
    update();
}

QRectF FramingView::frameRect(const ChValues &v) const
{
    const double span = m_max[Zoom] - m_min[Zoom];
    const double zoom = span > 0 ? (v[Zoom] - m_min[Zoom]) / span : 0.0;
    const double w = m_crops ? kCropWidth * (1.0 - zoom / 2.0) : angleOfView(zoom);
    const double h = m_crops ? w * 9.0 / 16.0 : 2 * qRadiansToDegrees(std::atan(std::tan(qDegreesToRadians(w / 2)) * 9.0 / 16.0));
    const double x = (m_mirrorPan ? -v[Pan] : v[Pan]) / kUnitsPerDegree, y = (m_mirrorTilt ? v[Tilt] : -v[Tilt]) / kUnitsPerDegree;
    return {x - w / 2, y - h / 2, w, h};
}

void FramingView::setPath(const Path &path)
{
    m_path = path;
    update();
}

// A channel outside the move stays where the camera has it.
ChValues FramingView::pointValues(ChValues v) const
{
    for (int ch : {Pan, Tilt, Zoom})
        if (!m_path.moved[ch] && m_known[ch]) v[ch] = m_cur[ch];
    return v;
}

void FramingView::drawPath(QPainter &p, const QVector<QRectF> &frames, const QVector<QPointF> &way) const
{
    const int n = int(frames.size()), next = m_path.next;
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(colors::dimText(), 1, Qt::DotLine));
    p.drawPolyline(way.constData(), int(way.size()));

    const auto draw = [&](int k) {
        QColor c = k == 0 ? colors::start() : k == n - 1 ? colors::end() : colors::via();
        const bool passed = m_path.backwards ? next < n && k > next && k > 0 : next >= 0 && k < next && k < n - 1;
        if (passed) c.setAlpha(90);
        QColor fill = c;
        fill.setAlpha(50);
        p.setPen(QPen(c, k == next ? 2.5 : 1.2));
        p.setBrush(k == next ? QBrush(fill) : QBrush(Qt::NoBrush));
        p.drawRect(frames[k]);
        // Start left, points in the middle, end right: readable when the frames lie on each other.
        const QString text = k == 0 ? QStringLiteral("S") : k == n - 1 ? QStringLiteral("E") : QString::number(k);
        const QRectF at(frames[k].center().x() - 100, frames[k].top() - 15, 200, 14);
        const double half = std::max(frames[k].width() / 2, 7.0);
        const auto align = k == 0 ? Qt::AlignLeft : k == n - 1 ? Qt::AlignRight : Qt::AlignHCenter;
        p.drawText(at.adjusted(100 - half, 0, half - 100, 0), int(align | Qt::AlignVCenter) | Qt::TextDontClip, text);
    };
    for (int k = 0; k < n; ++k)
        if (k != next) draw(k);
    if (next >= 0 && next < n) draw(next);
}

void FramingView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), colors::panel());
    const QRectF area = QRectF(rect()).adjusted(10, 10, -10, -10);
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.85);
    p.setFont(f);

    const bool camera = m_known[Pan] && m_known[Tilt] && m_online;
    const auto edge = [&](const ChValues &a, const ChValues &b) {  // the whole range of the head
        return QRectF(QPointF((m_mirrorPan ? -a[Pan] : a[Pan]), (m_mirrorTilt ? a[Tilt] : -a[Tilt])) / kUnitsPerDegree,
                      QPointF((m_mirrorPan ? -b[Pan] : b[Pan]), (m_mirrorTilt ? b[Tilt] : -b[Tilt])) / kUnitsPerDegree).normalized();
    };
    QRectF current = frameRect(m_cur), target = frameRect(pointValues(m_target)), range = edge(m_min, m_max);
    if (m_crops) range = QRectF(-kCropWidth / 2, -kCropWidth * 9.0 / 32.0, kCropWidth, kCropWidth * 9.0 / 16.0);  // the wide picture
    QVector<QRectF> frames;
    QVector<QPointF> way;
    for (const ChValues &v : m_path.points) frames << frameRect(pointValues(v));
    for (const ChValues &v : m_path.way) way << frameRect(pointValues(v)).center();

    // With points, close in on them and the camera: over the whole range a move is a few pixels.
    QRectF room = area.adjusted(0, 8, 0, 0), box = range;
    if (!frames.isEmpty()) {
        // Pointing up or down, a degree of pan moves the picture less.
        double tilt = 0;
        for (const QRectF &r : frames) tilt += r.center().y() / double(frames.size());
        const double narrow = m_crops ? 1.0 : std::max(0.2, std::cos(qDegreesToRadians(tilt)));
        for (QRectF *r : {&current, &target}) r->moveCenter({r->center().x() * narrow, r->center().y()});
        for (QRectF &r : frames) r.moveCenter({r.center().x() * narrow, r.center().y()});
        for (QPointF &q : way) q.rx() *= narrow;
        range = QRectF(range.left() * narrow, range.top(), range.width() * narrow, range.height());
        room = area.adjusted(6, 24, -6, 0);  // below the caption and the names of the points
        box = camera ? current : frames.first();
        for (const QRectF &r : frames) box |= r;
    }
    if (box.width() <= 0 || box.height() <= 0) box = QRectF(-1, -1, 2, 2);
    const double scale = std::min(room.width() / box.width(), room.height() / box.height());
    const QPointF from = box.center(), to = room.center();
    const auto pt = [&](const QPointF &q) { return to + (q - from) * scale; };
    const auto onScreen = [&](const QRectF &r) { return QRectF(pt(r.topLeft()), r.size() * scale); };
    for (QRectF &r : frames) r = onScreen(r);
    for (QPointF &q : way) q = pt(q);
    current = onScreen(current);
    target = onScreen(target);
    range = onScreen(range);

    p.save();
    p.setClipRect(rect());
    p.setPen(QPen(colors::grid(), 1, Qt::DashLine));
    p.setBrush(Qt::NoBrush);
    p.drawRect(range);
    drawPath(p, frames, way);
    if (m_showTarget) {
        p.setPen(QPen(colors::text(), 1.2, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(target);
    }
    if (camera) {
        p.setPen(QPen(colors::accent(), 2));
        p.setBrush(colors::accentFill());
        p.drawRect(current);
        p.setBrush(colors::accent());
        p.drawEllipse(current.center(), 2.5, 2.5);
        const int next = m_path.next;
        if (next >= 0 && next < frames.size()) {
            p.setPen(QPen(colors::text(), 1.5));
            p.drawLine(current.center(), frames[next].center());
        }
    }
    p.restore();

    const QRectF caption(area.left(), 2, area.width(), 16);
    if (m_name.isEmpty()) {
        p.setPen(colors::dimText());
        p.drawText(caption, Qt::AlignLeft | Qt::AlignVCenter, m_crops ? L("Frame within the wide picture", "全体の画の中の切り出し位置") : L("Where the camera points", "カメラの向き"));
    } else {
        if (m_chosen) {
            p.setPen(QPen(colors::accent(), 2));
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(rect()).adjusted(1, 1, -1, -1));
        }
        QFont bold = f;
        bold.setBold(true);
        p.setFont(bold);
        p.setPen(m_online ? colors::text() : colors::dimText());
        const QString text = m_online ? m_name : L("%1 (offline)", "%1（未接続）").arg(m_name);
        p.drawText(caption, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, int(caption.width()) - 90));
        p.setFont(f);
    }
    const int n = int(m_path.points.size()), next = m_path.next;
    if (next >= 0 && next < n) {
        p.setPen(next == 0 ? colors::start() : next == n - 1 ? colors::end() : colors::via());
        p.drawText(caption, Qt::AlignRight | Qt::AlignVCenter,
                   L("Next: %1", "次：%1").arg(next == 0 ? L("Start", "スタート") : next == n - 1 ? L("End", "エンド") : L("Point %1", "経過点 %1").arg(next)));
    }
}

} // namespace fh
