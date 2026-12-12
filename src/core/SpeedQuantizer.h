#pragma once
// Turns a wanted speed (units/s) into one of the camera's few speed levels.
// Between two levels it alternates them (error diffusion), so on average the camera
// moves at the wanted in-between speed instead of jumping from step to step.
#include "core/Model.h"

namespace fh {

class SpeedQuantizer {
public:
    // Returns a signed level index: 0 = stop, +k / -k = speeds[k-1] in the positive / negative direction.
    int pick(double wanted, const ChannelCalibration &cal);
    // Speed (units/s, signed) the camera is expected to move at for a signed level index.
    static double speedOf(int signedIndex, const ChannelCalibration &cal);
    void reset() { m_acc = 0.0; }
    void setDither(bool on) { m_dither = on; }

private:
    double m_acc = 0.0;
    bool m_dither = true;
};

} // namespace fh
