// A device that is only a list of 32-bit registers, for the blocks a loader sets up and
// that have no effect here: docs/hardware/interconnect.md. An offset that is not in the
// list does not exist, as in every device.
#pragma once

#include <cstdint>
#include <functional>
#include <map>

#include "core/device.h"

namespace vitaemu {

class RegisterList : public Device {
public:
    // ReadWrite gives back what was written (0 at first). WriteOnly keeps it for peek,
    // and reading it stops the run: nobody has seen what it reads as. ReadZero reads 0 and
    // writing it stops the run. Starts takes a write that starts something, which is over
    // at once: it reads 0. Refresh is Starts for bit 0, and its bit 4 asks a memory to refresh
    // itself, which bit 5 then says it does.
    enum class Kind { ReadWrite, WriteOnly, ReadZero, Starts, Refresh };

    // `name` is kept as it is given: a literal.
    RegisterList(const char* name, std::map<Addr, Kind> registers);

    const char* name() const override { return name_; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    std::function<void()> before_write;  // what goes by them is still as it was

    // What was last written, of any kind; 0 if nothing was.
    std::uint32_t peek(Addr offset) const;

private:
    Kind kind(Addr offset, unsigned size) const;  // UnmappedOffset if there is no such register

    const char* name_;
    std::map<Addr, Kind> registers_;
    std::map<Addr, std::uint32_t> values_;
};

}  // namespace vitaemu
