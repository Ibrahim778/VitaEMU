// The audio codec, a Wolfson WM1803 at 0x1A on I2C bus 0: 16-bit registers behind 16-bit
// addresses, high bytes first, that keep what they are given. It plays nothing.
// docs/hardware/audio.md.
#pragma once

#include <array>
#include <cstdint>

#include "hw/soc/i2c.h"

namespace vitaemu {

class AudioCodec : public I2cDevice {
public:
    static constexpr unsigned kAddress = 0x1A;
    static constexpr std::size_t kRegisters = 0x4000;  // addresses wrap: STANDINS.md

    AudioCodec();
    void start(bool read) override;
    void write(std::uint8_t byte) override;
    std::uint8_t read() override;

private:
    void next();

    std::array<std::uint16_t, kRegisters> registers_{};
    std::uint16_t at_ = 0;
    unsigned written_ = 0;  // bytes since the address
    bool low_ = false;      // the next byte is a register's low one
    std::uint8_t high_ = 0;
};

}  // namespace vitaemu
