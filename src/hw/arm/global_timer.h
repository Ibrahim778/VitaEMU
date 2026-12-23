// The Cortex-A9 MPCore's global timer, its counter only: docs/hardware/arm-mpcore.md.
#pragma once

#include <cstdint>
#include <functional>
#include <utility>

#include "core/device.h"
#include "core/scheduler.h"

namespace vitaemu {

class GlobalTimer : public Device {  // 0x1A000200, size 0x100
public:
    explicit GlobalTimer(std::function<Picoseconds()> now) : now_(std::move(now)) {}
    const char* name() const override { return "global timer"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint64_t count() const;

    std::function<Picoseconds()> now_;
    bool on_ = false;
    std::uint64_t counted_ = 0;  // what it held when it was last switched on or off
    Picoseconds since_ = 0;      // when it was last switched on
};

}  // namespace vitaemu
