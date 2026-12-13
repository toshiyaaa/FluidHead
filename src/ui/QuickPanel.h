#pragma once
// Numbered buttons, each for one remembered position of the chosen camera. They work without any
// preset: press to go there. "Store" first, then a number, remembers where the camera is now.
#include "core/Model.h"

#include <QVector>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QTimer;

namespace fh {

class CameraDriver;

class QuickPanel : public QWidget {
    Q_OBJECT
public:
    // large: for the window; the buttons have room for names and grow with it.
    QuickPanel(int count, int columns, bool large, QWidget *parent = nullptr);

    // Called regularly. driver: of the chosen camera, or null. enabled: the camera may be moved now.
    // index: its place in the list, each has a color of its own.
    void refresh(const CameraConfig *camera, int index, const CameraDriver *driver, bool enabled);
    bool armed() const { return m_armed; }
    void setArmed(bool on);
    static int speed();               // 0 slow, 1 normal, 2 fast; the same for all

signals:
    void goRequested(int number);
    void storeRequested(int number);
    void renameRequested(int number);
    void clearRequested(int number);
    void windowRequested();

private:
    void press(int number);

    const bool m_large;
    QVector<QPushButton *> m_buttons;   // number - 1
    QVector<bool> m_used;
    QLabel *m_target = nullptr;         // the camera the buttons move
    QPushButton *m_store = nullptr;
    QComboBox *m_speed = nullptr;
    QTimer *m_disarm = nullptr;
    QString m_camera;                   // id of the camera shown
    bool m_armed = false;
    bool m_enabled = false;
};

// Whether the camera stands at a remembered position.
bool isAt(const QuickPosition &q, const CameraDriver &d);

} // namespace fh
