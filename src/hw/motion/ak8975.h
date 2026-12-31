// The compass on the motion chip's I2C bus, an AK8975 by its public data sheet. Not an
// I2cDevice of hw/soc/i2c.h: without power it does not answer.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "core/scheduler.h"
#include "hw/motion/motion_pose.h"

namespace vitaemu {

class Ak8975 {
public:
    // `raw_field`: in the part's own axes, in microtesla. `ready`: its line, high while a
    // measurement waits to be read.
    Ak8975(Scheduler& scheduler, std::function<Vec3()> raw_field, std::function<void(bool)> ready);
    ~Ak8975();
    Ak8975(const Ak8975&) = delete;
    Ak8975& operator=(const Ak8975&) = delete;
    Ak8975(Ak8975&&) = delete;
    Ak8975& operator=(Ak8975&&) = delete;

    void set_power(bool on);
    bool start(std::uint8_t address_and_direction);  // true: it is there and answers
    bool write(std::uint8_t byte);                   // true: taken
    std::uint8_t read();
    void stop();
    // A register that the part does not have was asked for: the owner stops the run.
    std::function<void(std::uint8_t reg, bool write)> on_unknown;

private:
    void set_mode(std::uint8_t mode);
    void set_ready(bool ready);
    void measured();
    void unknown(bool write);

    Scheduler& scheduler_;
    std::function<Vec3()> raw_field_;
    std::function<void(bool)> ready_;
    bool powered_ = false, selected_ = false, reading_ = false, pointed_ = false, waiting_ = false;
    std::uint8_t at_ = 0, mode_ = 0, self_ = 0;
    std::array<std::uint8_t, 6> data_{};
    std::uint64_t event_ = 0;  // the measurement's end; 0: none runs
};

}  // namespace vitaemu
