#pragma once
// A window of its own with nothing but framing views: of all cameras side by side, or of the camera
// chosen in the main window, as large as the window.
#include "core/Types.h"

#include <QStringList>
#include <QVector>
#include <QWidget>

#include <functional>

class QTimer;

namespace fh {

class FramingView;

// What a camera tells now, for the strip below its framing.
struct CameraValues {
    ChValues v{}, lo{}, hi{};   // value and the ends of its range
    ChFlags known{};
    ChFlags missing{};          // the camera does not have it
    ChFlags idle{};             // not used in the exposure or white balance mode the camera is in
};

// All values of a camera: name, number, a bar for the place in the range. A value that changes lights up.
class ValueStrip : public QWidget {
public:
    using QWidget::QWidget;
    void setValues(const CameraValues &c);
    static int heightFor(int width);
    double shown(int ch) const { return m_c.v[ch]; }

protected:
    void paintEvent(QPaintEvent *e) override;

private:
    CameraValues m_c;
    ChValues m_changed{};       // when it changed last
};

class FramingWindow : public QWidget {
    Q_OBJECT
public:
    // cameras: the ids to show now. feed: fills a view with the state of a camera. Both are called
    // again and again while the window is open.
    using Cameras = std::function<QStringList()>;
    using Feed = std::function<void(FramingView *, const QString &)>;
    using Values = std::function<CameraValues(const QString &)>;
    // name: for the remembered size and place. values: for a strip of values below each view, or null.
    FramingWindow(const QString &name, const QString &title, Cameras cameras, Feed feed, Values values, QWidget *parent);

signals:
    void cameraClicked(const QString &id);
    void visibleChanged(bool on);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    void refresh();
    void arrange();
    void toggleFullScreen();

    const QString m_name;
    const Cameras m_cameras;
    const Feed m_feed;
    const Values m_values;
    QStringList m_ids;
    QVector<FramingView *> m_views;
    QVector<ValueStrip *> m_strips;     // one for each view, or empty
    QTimer *m_timer = nullptr;
};

} // namespace fh
