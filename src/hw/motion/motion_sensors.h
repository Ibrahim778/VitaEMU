// The analogue gyroscope, accelerometer and thermometer in front of the motion chip's
// converter: a pose in, counts of 12 bits out. The parts are ours, not Sony's.
#pragma once

#include <cstdint>

#include "hw/motion/motion_pose.h"

namespace vitaemu {

// What the sensors do and what the calibration blocks say of them: one set of numbers.
struct SensorScale {
    double gyro_zero = 1975, gyro_per_dps = 1.5;     // counts; counts per degree a second
    double accel_zero = 2048, accel_per_g = 600;     // counts; counts per g
    double ut_per_count = 0.3;                       // the compass: microtesla
    unsigned temperature = 2092;                     // about 25 degrees
};

class MotionSensors {
public:
    explicit MotionSensors(const SensorScale& scale = {}, unsigned board_type = 7);

    void set_gyro_standby(bool standby);  // each axis then gives its zero
    void begin_scan(const MotionPose& pose);
    // The converter's input `adc_channel` in this scan; std::out_of_range for one that is
    // not wired.
    std::uint16_t convert(unsigned adc_channel);

private:
    SensorScale scale_;
    unsigned board_type_;
};

// The field as the compass has its own axes on the board.
Vec3 compass_axes(const Vec3& field, unsigned board_type);

}  // namespace vitaemu
