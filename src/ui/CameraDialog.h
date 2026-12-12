#pragma once
#include "core/Model.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;

namespace fh {

class CameraDialog : public QDialog {
    Q_OBJECT
public:
    CameraDialog(const CameraConfig &cfg, QWidget *parent = nullptr);
    CameraConfig result() const;

private:
    void onProtocol();

    CameraConfig m_cfg;
    QLineEdit *m_name = nullptr;
    QComboBox *m_protocol = nullptr;
    QLineEdit *m_host = nullptr;
    QSpinBox *m_port = nullptr;
    QSpinBox *m_address = nullptr;
    QCheckBox *m_revPan = nullptr;
    QCheckBox *m_revTilt = nullptr;
    QCheckBox *m_revZoom = nullptr;
};

} // namespace fh
