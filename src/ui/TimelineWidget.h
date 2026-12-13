#pragma once
// Timeline of a preset: one row per camera, points (start / via / end) on a time axis.
// Click a point to select it, drag it to change its time, click between two points to
// edit that segment's curve, double-click to add a point from the camera's current position.
// In touch mode the mouse moves the cameras instead: press or drag anywhere on the time axis.
#include "core/Model.h"

#include <QWidget>

class QPainter;
class QScrollBar;
class QTimer;

namespace fh {

class TimelineWidget : public QWidget {
    Q_OBJECT
public:
    explicit TimelineWidget(QWidget *parent = nullptr);

    // The project must outlive the widget. index: of the shot, -1 = none.
    void setShot(Project *project, int index);
    void showShot(int index);          // the same preset, after the project was replaced
    // Scrolls the time axis. (The rows are scrolled by the scroll area around the widget.)
    void setTimeScrollBar(QScrollBar *bar);
    static int headerWidth();
    void refresh();                    // after the shot was changed outside
    void fitToView();

    double playhead() const { return m_playhead; }
    void setPlayhead(double t);
    // Moves the playhead to the next (dir > 0) or previous point of any camera and selects it.
    // In touch mode the cameras go there as well.
    void jumpToKey(int dir);
    void setEditable(bool on) { m_editable = on; }
    // allowed: false while the cameras are busy with something else; touching then does nothing.
    void setTouchMode(bool on, bool allowed);
    void cancelDrag() { m_drag = Drag::None; }   // the rest of the mouse movement is ignored

    int selectedTrack() const { return m_track; }
    int selectedKey() const { return m_key; }
    int selectedSegment() const { return m_seg; }
    void select(int track, int key, int seg);

    QSize sizeHint() const override { return {800, 260}; }

signals:
    void selectionChanged();
    void edited();
    void playheadMoved(double t);
    void touchStarted(double t);       // touch mode; playheadMoved comes first
    void touchMoved(double t);
    void touchEnded();
    void addKeyRequested(int track, double t);
    void updateKeyRequested(int track, int key);
    void gotoKeyRequested(int track, int key);
    void deleteKeyRequested(int track, int key);
    void addTrackRequested();
    void removeTrackRequested(int track);
    void alignRequested();             // all cameras like the selected one
    void channelTurnedOn(int track, int ch);
    void channelTurnedOff(int track, int ch);

protected:
    bool event(QEvent *e) override;  // tooltips of the channel chips
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void hideEvent(QHideEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void resizeEvent(QResizeEvent *) override;

private:
    double xOf(double t) const;
    double tOf(double x) const;
    int rowAt(double y) const;         // track index, -1 = ruler/none, size() = "add camera" row
    QRectF rowRect(int track) const;
    int keyAt(int track, double x) const;
    QRectF chipRect(int track, int ch) const;
    QRectF removeRect(int track) const;
    QRectF alignRect() const;          // empty with less than two cameras
    QString alignText() const;
    void updateMinimumHeight();
    Shot *shot() const;                // looked up every time, see CurveEditor::track()
    double visibleSeconds() const;
    double maxOffset() const;
    void setOffset(double seconds);    // clamps, and moves the scroll bar along
    void paintRow(QPainter &p, int i);
    void paintLimits(QPainter &p, int i);   // how long the segments can take at most
    void dragKeyTo(double x, bool fine);
    void touchPress(const QPointF &pos);

    Project *m_project = nullptr;
    int m_shotIndex = -1;
    QScrollBar *m_bar = nullptr;
    double m_scale = 80.0;     // pixels per second
    double m_offset = -0.5;    // seconds at the left edge of the time area
    double m_playhead = 0.0;
    int m_track = -1, m_key = -1, m_seg = -1;
    bool m_editable = true;
    bool m_touch = false, m_touchAllowed = false;
    enum class Drag { None, Key, Playhead, Touch } m_drag = Drag::None;
    double m_grab = 0.0;
    QTimer *m_edge = nullptr;    // scrolls on while a point is held at the edge
    double m_dragX = 0.0;
    bool m_dragFine = false;
    bool m_userZoomed = false;   // keep the user's zoom / scroll; otherwise fit the shot to the width
};

} // namespace fh
