// The two calibration blocks the console's driver wants of the motion chip's flash. They say
// what our own sensors do (SensorScale) and are nobody's factory data: serial number 0.
#pragma once

#include "common/bytes.h"
#include "hw/motion/motion_sensors.h"

namespace vitaemu {

Bytes neutral_inertial_block(const SensorScale& scale, unsigned board_type = 7);  // block 0
Bytes neutral_compass_block(const SensorScale& scale);                            // block 1

}  // namespace vitaemu
