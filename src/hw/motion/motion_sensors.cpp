#include "hw/motion/motion_sensors.h"

namespace vitaemu {

MotionSensors::MotionSensors(const SensorScale& scale, unsigned board_type) : scale_(scale), board_type_(board_type) {}
void MotionSensors::set_gyro_standby(bool) {}
void MotionSensors::begin_scan(const MotionPose&) {}
std::uint16_t MotionSensors::convert(unsigned) { return 0; }

Vec3 compass_axes(const Vec3& field, unsigned) { return field; }

}  // namespace vitaemu
