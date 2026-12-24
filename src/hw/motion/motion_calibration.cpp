#include "hw/motion/motion_calibration.h"

namespace vitaemu {

Bytes neutral_inertial_block(const SensorScale&, unsigned) { return {}; }
Bytes neutral_compass_block(const SensorScale&) { return {}; }

}  // namespace vitaemu
