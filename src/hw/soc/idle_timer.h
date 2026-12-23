// A timer nobody has started yet: it can be cleared and nothing else. The kernel clears
// twelve of them on the ARM's bus when it starts. docs/hardware/timers.md.
#pragma once

#include <cstdint>
#include <vector>

#include "core/device.h"
#include "core/diagnostics.h"

namespace vitaemu {

class IdleTimer : public Device {
public:
    // `zeros`: the offsets that take 0. `interrupt`: the one that takes 3, which clears
    // the timer's interrupt. Another value in one of them stops the run, naming the
    // timer; nothing can be read. `name` is kept as it is given: a literal.
    IdleTimer(const char* name, Diagnostics& diag, std::vector<Addr> zeros, Addr interrupt);

    const char* name() const override { return name_; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;

private:
    const char* name_;
    Diagnostics& diag_;
    std::vector<Addr> zeros_;
    Addr interrupt_;
};

}  // namespace vitaemu
