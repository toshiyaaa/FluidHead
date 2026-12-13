#pragma once
#include "core/Model.h"

#include <QDialog>
#include <QPointer>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace fh {

class CameraDriver;

class CameraDialog : public QDialog {
    Q_OBJECT
public:
    // project: two cameras must not share a name or an address. driver: the camera's connection, if any.
    CameraDialog(const CameraConfig &cfg, const Project &project, CameraDriver *driver, QWidget *parent = nullptr);
    CameraConfig result() const;

public slots:
    void accept() override;

private:
    void onProtocol();
    void readInfo();
    void showInfo(const QString &problem = {});

    CameraConfig m_cfg;
    const Project &m_project;
    QPointer<CameraDriver> m_driver;
    QLabel *m_info = nullptr;
    QPushButton *m_read = nullptr;
    bool m_reading = false;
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
