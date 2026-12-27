#include "hw/motion/motion_sensors.h"

#include <stdexcept>
#include <string>

namespace vitaemu {

namespace {
// The inputs in the scan's order: three pairs of gyroscope value and reference, the
// accelerometer's three, the chip's thermometer.
constexpr std::array<unsigned, 10> kInputs = {15, 0, 7, 8, 9, 10, 12, 14, 6, 16};
constexpr unsigned kMost = 4095;

void check_board(unsigned board_type) {
    if (board_type != 6 && board_type != 7)
        throw std::invalid_argument("no axes for motion board type " + std::to_string(board_type));
}
}  // namespace

MotionSensors::MotionSensors(const SensorScale& scale, unsigned board_type) : scale_(scale), board_type_(board_type) {
    check_board(board_type);
    begin_scan(MotionPose{});
}

void MotionSensors::set_gyro_standby(bool standby) { standby_ = standby; }

void MotionSensors::begin_scan(const MotionPose& pose) {
    const Vec3 g = pose.gravity();
    const Vec3 w = pose.rate();
    const std::array<double, 3> turn = {-w.y, board_type_ == 6 ? w.x : -w.x, -w.z};
    const std::array<double, 3> pull = {g.y, g.x, g.z};
    for (unsigned axis = 0; axis < 3; axis++) {
        level_[2 * axis] = scale_.gyro_zero + scale_.gyro_per_dps * turn[axis];
        level_[2 * axis + 1] = scale_.gyro_zero;
        level_[6 + axis] = scale_.accel_zero + scale_.accel_per_g * pull[axis];
    }
    level_[9] = scale_.temperature;
}

std::uint16_t MotionSensors::convert(unsigned adc_channel) {
    unsigned at = 0;
    while (at < kChannels && kInputs[at] != adc_channel)
        at++;
    if (at == kChannels)
        throw std::out_of_range("converter input " + std::to_string(adc_channel) + " is not wired");
    const bool still = standby_ && at < 6;
    const double wanted = (still ? scale_.gyro_zero : level_[at]) + carry_[at];
    // Past an end there is nothing to make up for later.
    if (wanted <= 0 || wanted >= kMost) {
        carry_[at] = 0;
        return static_cast<std::uint16_t>(wanted <= 0 ? 0 : kMost);
    }
    // NOLINTNEXTLINE(bugprone-incorrect-roundings): std::lround differs just below a half, and runs repeat bit for bit
    const auto counts = static_cast<std::uint16_t>(wanted + 0.5);
    carry_[at] = wanted - counts;
    return counts;
}

Vec3 compass_axes(const Vec3& field, unsigned board_type) {
    check_board(board_type);
    return {-field.y, -field.x, -field.z};
}

}  // namespace vitaemu
