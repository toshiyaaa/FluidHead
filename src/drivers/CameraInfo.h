#pragma once
// Asks the device at an address who it is: its hardware (MAC) address, and model and firmware if it
// answers the VISCA version inquiry. Does not change anything in the camera.
#include "core/Model.h"

#include <QObject>

class QTimer;

namespace fh {

struct CameraInfo {
    bool answered = false;   // the camera answered over its protocol
    QString mac;             // "AA:BB:CC:DD:EE:FF"; empty = not found (another network, switched off)
    QString model;           // "FMK20SDI", or the numbers of the maker and the model
    QString firmware;
};

// Emits done() once and deletes itself.
class CameraInfoReader : public QObject {
    Q_OBJECT
public:
    // macOnly: while the camera is connected its VISCA answers must not be mixed up.
    CameraInfoReader(const CameraConfig &camera, bool macOnly, QObject *parent = nullptr);

signals:
    void done(const fh::CameraInfo &info);

private:
    void parse(const QByteArray &data);
    void askPanasonic(const CameraConfig &camera);
    void part();   // one of the two answers has come, or will not come

    CameraInfo m_info;
    int m_open = 0;
    bool m_versionOpen = false;
};

// Takes "VISCA version" bytes 90 50 .. FF.
bool parseVersion(const QByteArray &message, CameraInfo *info);

} // namespace fh
