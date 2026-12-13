#include "drivers/DriverFactory.h"

#include "drivers/PanasonicDriver.h"
#include "drivers/PanasonicPtzDriver.h"
#include "drivers/SimDriver.h"
#include "drivers/ViscaDriver.h"

namespace fh {

CameraDriver *createDriver(const CameraConfig &cfg, QObject *parent)
{
    switch (cfg.protocol) {
    case Protocol::ViscaUdp:
    case Protocol::ViscaTcp:
        return new ViscaDriver(cfg, parent);
    case Protocol::Panasonic:
        return new PanasonicDriver(cfg, parent);
    case Protocol::PanasonicPtz:
        return new PanasonicPtzDriver(cfg, parent);
    case Protocol::Simulator:
        return new SimDriver(cfg, parent);
    }
    return nullptr;
}

} // namespace fh
