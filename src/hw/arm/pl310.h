// The PL310 level 2 cache controller as far as the boot loader sets it up. There is no
// level 2 cache here: the settings are kept and the operations have nothing to do.
// docs/hardware/arm-mpcore.md.
#pragma once

#include <cstdint>
#include <map>

#include "core/device.h"

namespace vitaemu {

class Pl310 : public Device {  // 0x1A002000, size 0x1000
public:
    const char* name() const override { return "pl310"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::map<Addr, std::uint32_t> settings_;
};

}  // namespace vitaemu
