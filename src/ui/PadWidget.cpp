#include "ui/PadWidget.h"
#include "core/Lang.h"

#include "ui/Style.h"

#include <QMouseEvent>
#include <QPainter>

#include <cmath>

namespace fh {

PadWidget::PadWidget(QWidget *parent)
    : QWidget(parent)
{
    setCursor(Qt::OpenHandCursor);
    setToolTip(L("Drag to pan and tilt. The further from the centre, the faster", "ドラッグしてパン・チルト。中心から離すほど速く動きます"));
}

void PadWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const double r = std::min(width(), height()) * 0.5 - 4;
    const QPointF c = rect().center();
    p.setPen(QPen(colors::grid(), 1));
    p.setBrush(colors::panel());
    p.drawEllipse(c, r, r);
    p.drawEllipse(c, r * 0.5, r * 0.5);
    p.drawLine(QPointF(c.x() - r, c.y()), QPointF(c.x() + r, c.y()));
    p.drawLine(QPointF(c.x(), c.y() - r), QPointF(c.x(), c.y() + r));
    const QPointF k(c.x() + m_pos.x() * r, c.y() - m_pos.y() * r);
    if (m_drag) {
        p.setPen(QPen(colors::accent(), 2));
        p.drawLine(c, k);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(m_drag ? colors::accent() : colors::dimText());
    p.drawEllipse(k, 12, 12);
}

void PadWidget::update(const QPointF &pt)
{
    const double r = std::min(width(), height()) * 0.5 - 4;
    const QPointF c = rect().center();
    double x = (pt.x() - c.x()) / r, y = -(pt.y() - c.y()) / r;
    const double len = std::hypot(x, y);
    if (len > 1.0) {
        x /= len;
        y /= len;
    }
    m_pos = {x, y};
    QWidget::update();
    emit moved(x, y);
}

void PadWidget::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton) return;
    m_drag = true;
    setCursor(Qt::ClosedHandCursor);
    update(e->position());
}

void PadWidget::mouseMoveEvent(QMouseEvent *e)
{
    if (m_drag) update(e->position());
}

void PadWidget::mouseReleaseEvent(QMouseEvent *)
{
    if (!m_drag) return;
    m_drag = false;
    setCursor(Qt::OpenHandCursor);
    m_pos = {};
    QWidget::update();
    emit moved(0, 0);
}

} // namespace fh
