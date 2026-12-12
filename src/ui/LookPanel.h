#pragma once
// Picture controls of the selected camera: white balance mode, color temperature, R / B gain,
// saturation, brightness and contrast.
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
    explicit LookPanel(QWidget *parent = nullptr);

    void setDriver(CameraDriver *driver);
    // Shows the values the camera reported. enabled = the user may change them now; modes = also
    // the white balance mode (not while recording: a change of mode makes the color jump).
    void refresh(bool enabled, bool modes);

signals:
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

    QPointer<CameraDriver> m_drv;
    QPushButton *m_wb[4] = {};
    Row m_rows[kChannelCount];
    QTimer *m_send = nullptr;
};

} // namespace fh
