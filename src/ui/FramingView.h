#pragma once
// Bird's-eye view of where a camera points: the pan/tilt range as a rectangle, the current
// picture as a box as large as the angle of view, and the points of the preset with the way between
// them. With points to show, the view closes in on them.
#include "core/Model.h"

#include <QVector>
#include <QWidget>

namespace fh {

class FramingView : public QWidget {
    Q_OBJECT
public:
    explicit FramingView(QWidget *parent = nullptr);
    QSize sizeHint() const override { return {260, 150}; }

    // mirrorPan / mirrorTilt: the camera's value gets smaller to the right / upward.
    // Values of the camera, or of one that cuts its picture out of a larger one (see crops()).
    void setCamera(const CameraConfig &camera);
    void setCurrent(const ChValues &v, const ChFlags &known);
    void setTarget(const ChValues &v, bool show);
    // For the windows with several of them: the name instead of the caption, dimmed if the camera is
    // not connected, and a frame around the camera chosen in the main window.
    void setName(const QString &name, bool online, bool chosen);
    QString name() const { return m_name; }

    // The points of the camera's track. next: the one the camera is heading for; -1 = not moving.
    struct Path {
        QVector<ChValues> points;
        QVector<ChValues> way;     // samples of the move from the first to the last point
        ChFlags moved{};           // channels that take part; the others stay as they are now
        int next = -1;
        bool backwards = false;    // on the way from the end to the start
    };
    void setPath(const Path &path);
    int nextPoint() const { return m_path.next; }
    int pointCount() const { return int(m_path.points.size()); }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    QRectF frameRect(const ChValues &v) const;   // in degrees, y down; pan not yet narrowed (see paint)
    ChValues pointValues(ChValues v) const;
    void drawPath(QPainter &p, const QVector<QRectF> &frames, const QVector<QPointF> &way) const;
    Path m_path;
    bool m_mirrorPan = false, m_mirrorTilt = false, m_crops = false;
    ChValues m_min{}, m_max{}, m_cur{}, m_target{};
    ChFlags m_known{};
    bool m_showTarget = false;
    QString m_name;
    bool m_online = true, m_chosen = false;
};

} // namespace fh
