// A camera: an OmniVision OV7735 at 0x3A on its own I2C bus, byte registers behind 16-bit
// addresses. What it sees is a test card. docs/hardware/camera.md.
#pragma once

#include <cstdint>
#include <vector>

#include "core/scheduler.h"
#include "hw/soc/i2c.h"

namespace vitaemu {

struct CameraPicture {  // YCbCr, one Cb and one Cr for two pixels of a row
    unsigned width = 0, height = 0;
    std::vector<std::uint8_t> planes[3];
};

class CameraSensor : public I2cDevice {
public:
    static constexpr unsigned kAddress = 0x3A;

    explicit CameraSensor(bool front);
    void start(bool read) override;
    void write(std::uint8_t byte) override;
    std::uint8_t read() override;

    bool sends() const;          // it is on, and sends one picture after another
    Picoseconds period() const;  // from one to the next
    CameraPicture see(std::uint64_t number, unsigned width, unsigned height) const;

private:
    void clear();
    unsigned word(std::uint16_t at) const { return registers_[at] << 8 | registers_[at + 1]; }

    const bool front_;
    std::vector<std::uint8_t> registers_;
    std::uint16_t at_ = 0;
    unsigned addressed_ = 0;  // bytes of the address that have come
};

}  // namespace vitaemu
