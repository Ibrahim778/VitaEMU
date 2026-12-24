// The compass on the motion chip's I2C bus, an AK8975 by its public data sheet. Not an
// I2cDevice of hw/soc/i2c.h: without power it does not answer.
#pragma once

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

    void set_power(bool on);
    bool start(std::uint8_t address_and_direction);  // true: it is there and answers
    bool write(std::uint8_t byte);                   // true: taken
    std::uint8_t read();
    void stop();
    // A register that the part does not have was asked for: the owner stops the run.
    std::function<void(std::uint8_t reg, bool write)> on_unknown;

private:
    Scheduler& scheduler_;
    std::function<Vec3()> raw_field_;
    std::function<void(bool)> ready_;
};

}  // namespace vitaemu
