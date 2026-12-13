#pragma once
// Manual control of the selected camera (pad, zoom, focus, picture, exposure), its current values,
// and the buttons that turn the current framing into a point of the timeline.
#include "core/Model.h"
#include "drivers/CameraDriver.h"

#include <QPointer>
#include <QWidget>

class QLabel;
class QSlider;
class QPushButton;
class QTimer;

namespace fh {

class PadWidget;
class FramingView;
class LookPanel;
class QuickPanel;

class LivePanel : public QWidget {
    Q_OBJECT
public:
    explicit LivePanel(QWidget *parent = nullptr);

    void setDriver(CameraDriver *driver);
    CameraDriver *driver() const { return m_drv; }
    void finishValues();                // before they are stored, see LookPanel::finish()
    void setManualEnabled(bool on);     // off while a shot runs
    // Iris and picture can be changed although a preset runs (recording automation).
    void setRecording(bool on);
    void showPicturePage();
    void showExposurePage();
    void setPointButtonsEnabled(bool add, bool selected);
    void setTarget(const ChValues &v, bool show);
    FramingView *framing() const { return m_framing; }
    QuickPanel *quick() const { return m_quick; }
    // The same as moving the pad (-1..1) and the zoom and focus sliders (-100..100). 0 stops.
    void pushPad(double x, double y) { onPad(x, y); }
    void pushZoom(int v) { onZoom(v); }
    void pushFocus(int v) { onFocus(v); }

    // Latest reported values; false if any channel is still unknown.
    bool currentValues(ChValues *out) const;

signals:
    // Iris or a picture value was changed by the user.
    void valueTouched(int ch, double value);
    void modeChosen(bool exposure);
    void addPointRequested();
    void updatePointRequested();
    void gotoPointRequested();

private:
    void refresh();
    void onPad(double x, double y);
    void onZoom(int v);
    void onFocus(int v);

    QPointer<CameraDriver> m_drv;
    QLabel *m_title = nullptr;
    QLabel *m_state = nullptr;
    PadWidget *m_pad = nullptr;
    QPushButton *m_home = nullptr;
    QSlider *m_zoom = nullptr;
    QSlider *m_focus = nullptr;
    QPushButton *m_af = nullptr;
    QPushButton *m_mf = nullptr;
    QLabel *m_values[kChannelCount] = {};
    FramingView *m_framing = nullptr;
    LookPanel *m_look = nullptr;
    LookPanel *m_expo = nullptr;
    QuickPanel *m_quick = nullptr;
    QPushButton *m_pictureTab = nullptr;
    QPushButton *m_exposureTab = nullptr;
    bool m_recording = false;
    int m_lookPoll = ColorTemp;   // next picture value to ask for
    QPushButton *m_add = nullptr;
    QPushButton *m_update = nullptr;
    QPushButton *m_goto = nullptr;
    QTimer *m_poll = nullptr;
    int m_sentPan = 0, m_sentTilt = 0;
    bool m_manual = true;
};

} // namespace fh
