// The two I2C controllers. Software fills a FIFO and writes a command with a byte count;
// the controller makes the start, the address and the acknowledge bits. A command takes its
// time where there is a clock to take it from (take_time). docs/hardware/lowio-blocks.md.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

class I2cDevice {
public:
    virtual ~I2cDevice() = default;
    virtual void start(bool read) = 0;  // its address was sent, after a start or a repeated one
    virtual void write(std::uint8_t byte) = 0;
    virtual std::uint8_t read() = 0;
    virtual void stop() {}
};

class I2c : public Device {  // 0xE0500000 (bus 0), 0xE0510000 (bus 1); size 0x1000
public:
    I2c(unsigned bus, Diagnostics& diag) : name_("i2c " + std::to_string(bus)), diag_(diag) {}

    static constexpr Picoseconds kByte = 85'000'000;  // eight bits and the acknowledge
    static constexpr Picoseconds kEdge = kByte / 18;  // a start, a start again, a stop: half a bit

    std::function<void(bool)> on_interrupt;
    // `now` is where the machine is inside its slice, which `scheduler` learns at the end;
    // `alarm_set`: an event was scheduled. Without this all is done at once.
    void take_time(Scheduler& scheduler, std::function<Picoseconds()> now, std::function<void()> alarm_set);
    void attach(unsigned address, std::shared_ptr<I2cDevice> device);  // 7 bits

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    void command(std::uint32_t value);
    void after(Picoseconds time, std::function<void()> what);
    void give_up();
    bool address(bool read);  // false: nobody answered
    void finish(std::uint32_t status);
    void line();

    const std::string name_;
    Diagnostics& diag_;
    std::map<unsigned, std::shared_ptr<I2cDevice>> devices_;
    I2cDevice* talking_ = nullptr;
    std::deque<std::uint8_t> tx_, rx_;
    std::uint32_t address_ = 0, speed_ = 0, count_ = 0, status_ = 0, mask_ = 0x01000000;
    bool level_ = false;
    bool restarted_ = false;  // the start of what comes next has been sent

    Scheduler* scheduler_ = nullptr;
    std::function<Picoseconds()> now_;
    std::function<void()> alarm_set_;
    std::uint64_t event_ = 0;  // not 0: a command is under way
};

}  // namespace vitaemu
