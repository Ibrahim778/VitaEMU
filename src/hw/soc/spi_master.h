// SPI controllers 1 and 2, which clock the bus themselves. A word written while the
// controller runs goes out at once, and the word that came in the meantime is in the
// receive FIFO. docs/hardware/lowio-blocks.md. Controller 0 is spi.h: the syscon clocks it.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>

#include "core/device.h"
#include "core/diagnostics.h"

namespace vitaemu {

class SpiDevice {
public:
    virtual ~SpiDevice() = default;
    virtual void begin() {}  // the controller was started
    virtual std::uint32_t exchange(std::uint32_t word) = 0;
    virtual void end() {}
};

class SpiMaster : public Device {  // 0xE0A10000 (1), 0xE0A20000 (2); size 0x100
public:
    // `bits` of a word: 8 for the motion sensor, 16 for a panel.
    SpiMaster(unsigned number, unsigned bits, Diagnostics& diag)
        : name_("spi " + std::to_string(number)), bits_(bits), diag_(diag) {}

    std::function<void(bool)> on_interrupt;
    void attach(std::shared_ptr<SpiDevice> device) { device_ = std::move(device); }

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    void send();
    void line();
    std::uint32_t status() const;

    const std::string name_;
    const unsigned bits_;
    Diagnostics& diag_;
    std::shared_ptr<SpiDevice> device_;
    std::deque<std::uint32_t> tx_, rx_;
    std::uint32_t control_ = 0, divider_ = 0, format_ = 0, trigger_ = 0, enabled_ = 0, latched_ = 0;
    bool running_ = false, level_ = false;
};

}  // namespace vitaemu
