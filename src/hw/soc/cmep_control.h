// The word through which the ARM resets the Cmep, and the Cmep's boot status beside it:
// 0xE0010000 on the ARM's bus. docs/hardware/cmep-io.md.
#pragma once

#include <functional>

#include "core/device.h"
#include "core/diagnostics.h"

namespace vitaemu {

class CmepControl : public Device {
public:
    CmepControl(Diagnostics& diag, std::function<std::uint32_t()> boot_status);

    const char* name() const override { return "cmep control"; }
    // +0x00: 1 holds the Cmep in reset, 0 lets it go; any other value stops the run.
    // +0x04: the boot status, read-only.
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override { held_ = false; }

    // Told of each write of 1 (true), and of a 0 that ends a hold (false).
    std::function<void(bool held)> on_reset;

private:
    Diagnostics& diag_;
    std::function<std::uint32_t()> boot_status_;
    bool held_ = false;
};

}  // namespace vitaemu
