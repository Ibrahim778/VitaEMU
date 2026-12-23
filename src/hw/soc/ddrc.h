// The DDR controller as second_loader's memory initialisation drives it: channel
// state commands, LPDDR2 mode registers, and configuration registers that read back
// what was written. docs/hardware/ddrc.md.
#pragma once

#include <array>
#include <cstdint>
#include <map>

#include "core/device.h"

namespace vitaemu {

class Ddrc : public Device {  // 0xE6000000 and 0xE5880000, size 0x10000
public:
    // The memory part's identity, read through mode registers 5 (vendor) and 8
    // (type and density). The defaults are a part the loader accepts on four channels
    // for 1 GiB in all (docs/STANDINS.md), which MachineOptions::dram_bytes matches.
    explicit Ddrc(std::uint8_t vendor = 0x01, std::uint8_t type_density = 0x14, const char* name = "ddrc");

    const char* name() const override { return name_; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    unsigned channel_state(unsigned channel) const { return state_.at(channel); }
    // The last value written to a mode register of a channel; -1 if never written.
    int mode_register(unsigned channel, std::uint8_t index) const;

private:
    static bool is_storage(Addr offset);
    const char* name_;  // a literal
    std::uint8_t vendor_, type_density_;
    std::array<std::uint8_t, 4> state_{};
    std::array<std::uint8_t, 4> selected_{};  // mode register chosen for reading, per channel
    std::array<std::map<std::uint8_t, std::uint8_t>, 4> written_;
    std::map<Addr, std::uint32_t> regs_;
};

}  // namespace vitaemu
