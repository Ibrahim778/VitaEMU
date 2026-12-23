// The board's clock generator at 0x69 on I2C bus 0: byte registers from 0x80. Its clocks always
// run here, and as fast as ever. docs/hardware/camera.md.
#pragma once

#include <array>
#include <cstdint>

#include "hw/soc/i2c.h"

namespace vitaemu {

class ClockGenerator : public I2cDevice {
public:
    static constexpr unsigned kAddress = 0x69;

    void start(bool read) override;
    void write(std::uint8_t byte) override;
    std::uint8_t read() override;

private:
    // Revision 1 of vendor 12, and what is on: the clocks of sound and motion.
    std::array<std::uint8_t, 0x80> registers_{0x1C, 0x13};
    std::uint8_t at_ = 0;
    bool addressed_ = false;
};

}  // namespace vitaemu
