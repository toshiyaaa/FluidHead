#pragma once
#include "drivers/CameraDriver.h"

namespace fh {

CameraDriver *createDriver(const CameraConfig &cfg, QObject *parent);

} // namespace fh
