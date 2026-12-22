// The PL310 level 2 cache controller: its control word only (the rest is stage 2).
// docs/hardware/arm-mpcore.md.
#pragma once

#include <cstdint>

#include "core/device.h"

namespace vitaemu {

class Pl310 : public Device {  // 0x1A002000, size 0x1000
public:
    const char* name() const override { return "pl310"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t control_ = 0;
};

}  // namespace vitaemu
