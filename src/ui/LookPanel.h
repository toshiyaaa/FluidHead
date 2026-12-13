#pragma once
// Values of the selected camera that are set directly, on two pages: the picture (white balance mode,
// color, sharpness ...) and the exposure (its mode, iris, gain, shutter ...).
#include "core/Types.h"
#include "drivers/CameraDriver.h"

#include <QPointer>
#include <QWidget>

class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTimer;

namespace fh {

class LookPanel : public QWidget {
    Q_OBJECT
public:
    enum class Page { Picture, Exposure };
    explicit LookPanel(Page page, QWidget *parent = nullptr);

    void setDriver(CameraDriver *driver);
    // Shows the values the camera reported. enabled = the user may change them now; modes = also
    // the white balance or exposure mode (not while recording: a change of mode makes the picture jump).
    void refresh(bool enabled, bool modes);

    // A control still gliding to its value jumps there: what is stored now is what the user set.
    void finish();

signals:
    void modeChosen(bool exposure);   // the user changed the exposure or white balance mode
    // The user is changing a value; sent for every value that goes to the camera.
    void touched(int ch, double value);

private:
    struct Row {
        QLabel *name = nullptr;
        QSlider *slider = nullptr;
        QSpinBox *spin = nullptr;
        double target = 0.0;      // where the control stands
        double sent = 0.0;        // the camera follows it smoothly
        bool gliding = false;
        double touched = -10.0;   // when the user last changed it
    };
    void change(int ch, double v);
    void show(int ch, double v);
    void flush();

    bool usable(int ch) const;
    // One push: the first click only arms the button (red), the second one measures.
    enum class OnePush { Idle, Armed, Measuring };
    void setOnePush(OnePush state);

    const Page m_page;
    QVector<int> m_channels;
    QPointer<CameraDriver> m_drv;
    QPushButton *m_mode[4] = {};
    OnePush m_onePush = OnePush::Idle;
    QTimer *m_onePushTimer = nullptr;  // back to normal if nothing happens
    Row m_rows[kChannelCount];
    QTimer *m_send = nullptr;
};

} // namespace fh
