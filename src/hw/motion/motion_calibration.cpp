#include "hw/motion/motion_calibration.h"

#include <array>
#include <bit>
#include <stdexcept>
#include <string>

namespace vitaemu {

namespace {
// A block: 12 bytes of header (format, serial number 0, count), then records of 20: which
// of two sets, sensor, axis or zero or scale, number form (0: float), a reference, x, y, z.
constexpr std::size_t kHeader = 12, kRecord = 20;
// Above 0x20 the driver does not ask for the gyroscope's references (docs/STANDINS.md).
constexpr std::uint8_t kFormat = 0x21;
constexpr std::uint8_t kAccelerometer = 0, kGyroscope = 1, kCompass = 2;
constexpr std::uint8_t kZero = 4, kScale = 6;

Bytes empty_block() {
    Bytes block(kHeader);
    block[0] = kFormat;
    return block;
}

void add(Bytes& block, std::uint8_t set, std::uint8_t sensor, std::uint8_t what, double reference,
         const std::array<double, 3>& value) {
    const std::size_t at = block.size();
    block.resize(at + kRecord);
    block[at] = static_cast<std::uint8_t>(set << 4);
    block[at + 1] = sensor;
    block[at + 2] = what;
    wr32(block, at + 4, std::bit_cast<std::uint32_t>(static_cast<float>(reference)));
    for (unsigned i = 0; i < 3; i++)
        wr32(block, at + 8 + 4 * i, std::bit_cast<std::uint32_t>(static_cast<float>(value[i])));
    wr16(block, 10, static_cast<std::uint16_t>((block.size() - kHeader) / kRecord));
}

// Each raw axis one way and the other, the two others at rest.
void add_points(Bytes& block, std::uint8_t sensor, double reference, double rest, double step) {
    for (const double sign : {1.0, -1.0}) {
        for (std::uint8_t axis = 0; axis < 3; axis++) {
            std::array<double, 3> value{rest, rest, rest};
            value[axis] += sign * step;
            add(block, 0, sensor, axis, sign * reference, value);
        }
    }
}
}  // namespace

// The records are in the sensors' own axes, which libmotion turns by the board type; the
// numbers are the same for both types.
Bytes neutral_inertial_block(const SensorScale& scale, unsigned board_type) {
    if (board_type != 6 && board_type != 7)
        throw std::invalid_argument("no calibration for motion board type " + std::to_string(board_type));
    constexpr double kTurn = 500;      // degrees a second
    constexpr double kMiddle = 32768;  // the chip gives value x 32768 / reference
    constexpr double kParts = 16;      // and the accelerometer in sixteenths of a count
    Bytes block = empty_block();
    add_points(block, kAccelerometer, 1, kParts * scale.accel_zero, kParts * scale.accel_per_g);
    add_points(block, kGyroscope, kTurn, kMiddle, kTurn * scale.gyro_per_dps * kMiddle / scale.gyro_zero);
    add(block, 0, kGyroscope, kZero, 0, {kMiddle, kMiddle, kMiddle});
    return block;
}

Bytes neutral_compass_block(const SensorScale& scale) {
    const double tenfold = 10 * scale.ut_per_count;  // libmotion divides by 10
    Bytes block = empty_block();
    for (std::uint8_t set = 0; set < 2; set++) {
        add(block, set, kCompass, kZero, 0, {0, 0, 0});
        add(block, set, kCompass, kScale, 0, {tenfold, tenfold, tenfold});
    }
    return block;
}

}  // namespace vitaemu
