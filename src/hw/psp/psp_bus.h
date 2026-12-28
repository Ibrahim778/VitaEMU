// The Allegrex's address space, in the physical addresses the core makes of its own: the
// scratchpad, the video RAM it shares with the ARM, main memory through four banks, the SRAM
// both sides start from, and the devices. An address with nothing behind it stops the core,
// as does a bank the ARM has left empty.
//
// Also here: what every device of this side needs from the machine.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

namespace pspmap {  // physical addresses
inline constexpr Addr scratchpad = 0x00010000, edram = 0x04000000, main = 0x08000000, protection = 0x1C000000,
                      sysreg = 0x1C100000, dividers = 0x1C200000, interrupts = 0x1C300000, lines = 0x1C300030,
                      timers = 0x1C500000, system_time = 0x1C600000, dmacplus = 0x1C800000, dmac0 = 0x1C900000,
                      dmac1 = 0x1CA00000, memory_control = 0x1D000000, ge = 0x1D400000, ge_edram = 0x1D500000,
                      kirk = 0x1DE00000, lcdc = 0x1E140000, line_timer = 0x1E740000, sram = 0x1FC00000;
inline constexpr Addr scratchpad_size = 0x4000, edram_size = 0x200000, bank_size = 0x1000000, sram_size = 0x1000;
inline constexpr unsigned banks = 4;
}  // namespace pspmap

// The time on this side. now() is exact also in the middle of a slice of the core; whatever
// is scheduled ends the slice, so that it happens on time.
class PspClock {
public:
    virtual ~PspClock() = default;
    virtual Picoseconds now() const = 0;
    virtual std::uint64_t at(Picoseconds when, std::function<void()> fn) = 0;  // an id for cancel
    virtual void cancel(std::uint64_t id) = 0;
};

// Stops the run over something a device will not guess at.
[[noreturn]] void psp_refuse(Diagnostics& diag, const char* kind, const char* device, Addr offset,
                             const std::string& why);

class PspBus {
public:
    struct Memory {  // what there is at the ARM's physical addresses
        Addr base = 0;
        std::shared_ptr<Ram> ram;
    };

    // `edram` is the on-chip video RAM, at least 2 MiB (0x1C000000 to the ARM).
    PspBus(std::shared_ptr<Ram> edram, std::vector<Memory> memory, Diagnostics& diag);

    // The core holds on to this object; a change of the banks fills it anew.
    Bus& bus() { return bus_; }
    // A device of this side, at a physical address. This is where the graphics engine's
    // registers go (pspmap::ge and pspmap::ge_edram).
    void add_device(Addr base, Addr size, std::shared_ptr<Device> device);
    void reset_devices();
    // Bank n is 16 MiB of main memory from pspmap::main + n * 16 MiB. The value is the ARM's
    // physical address of what is there, with bit 0 set; 0 empties the bank.
    void set_bank(unsigned n, std::uint32_t value);
    std::uint32_t bank(unsigned n) const { return banks_.at(n); }

    // The memory at an address, if all of it is one memory; nullptr otherwise. For what does
    // its own transfers.
    std::uint8_t* ram(Addr phys, std::size_t size);
    // Without it all four mirrors of the video RAM are alike. With it `order` says where the bytes of the second and
    // the last (`wide`) are, 32 in a row at a time: Ge::mirrored.
    using Order = std::function<std::uint32_t(std::uint32_t offset, bool wide)>;
    void order_mirrors(const Order& order);
    const std::shared_ptr<Ram>& sram() const { return sram_; }
    const std::shared_ptr<Ram>& scratchpad() const { return scratchpad_; }

private:
    class Mirror;
    void build();

    std::shared_ptr<Ram> edram_, scratchpad_, sram_;
    std::vector<Memory> memory_;
    Diagnostics& diag_;
    struct Mapping {
        Addr base, size;
        std::shared_ptr<Device> device;
    };
    std::vector<Mapping> devices_;
    std::array<std::uint32_t, pspmap::banks> banks_ = {};
    std::array<std::shared_ptr<Mirror>, 2> mirrors_;  // the second and the last, once they have an order
    Bus bus_;
};

}  // namespace vitaemu
