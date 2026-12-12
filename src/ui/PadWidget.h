#pragma once
// Joystick-like pad: drag away from the centre to pan/tilt; the further, the faster.
#include <QPointF>
#include <QWidget>

namespace fh {

class PadWidget : public QWidget {
    Q_OBJECT
public:
    explicit PadWidget(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {180, 180}; }
    QSize minimumSizeHint() const override { return {120, 120}; }

signals:
    // x, y in -1..1 (right / up positive). (0, 0) when released.
    void moved(double x, double y);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;

private:
    void update(const QPointF &p);
    QPointF m_pos;  // -1..1
    bool m_drag = false;
};

} // namespace fh
