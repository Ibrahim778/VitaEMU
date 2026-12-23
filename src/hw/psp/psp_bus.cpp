#include "hw/psp/psp_bus.h"

#include <cstdio>
#include <stdexcept>
#include <utility>

namespace vitaemu {

void psp_refuse(Diagnostics& diag, const char* kind, const char* device, Addr offset, const std::string& why) {
    char at[16];
    std::snprintf(at, sizeof at, " +0x%03x: ", static_cast<unsigned>(offset));
    diag.stop(kind, device + std::string(at) + why);
    throw UnmappedOffset(device, offset);
}

PspBus::PspBus(std::shared_ptr<Ram> edram, std::vector<Memory> memory, Diagnostics& diag)
    : edram_(std::move(edram)),
      scratchpad_(std::make_shared<Ram>(pspmap::scratchpad_size)),
      sram_(std::make_shared<Ram>(pspmap::sram_size)),
      memory_(std::move(memory)),
      diag_(diag) {
    build();
}

void PspBus::add_device(Addr base, Addr size, std::shared_ptr<Device> device) {
    bus_.map_device(base, size, device);  // it throws for an overlap
    devices_.push_back({base, size, std::move(device)});
}

void PspBus::reset_devices() {
    for (const Mapping& m : devices_)
        m.device->reset();
}

void PspBus::set_bank(unsigned n, std::uint32_t value) {
    if (n >= pspmap::banks)
        throw std::out_of_range("PspBus::set_bank");
    banks_[n] = value;
    build();
}

// A Bus cannot take a mapping back, so it is made again.
void PspBus::build() {
    bus_ = Bus{};
    bus_.set_observer(&diag_);
    bus_.map_ram(pspmap::scratchpad, scratchpad_, 0, pspmap::scratchpad_size, "scratchpad");
    // The mirrors of the video RAM. On a PSP some of them give its words in another order,
    // which is the graphics engine's business and not modelled here.
    for (Addr n = 0; n < 4; n++)
        bus_.map_ram(pspmap::edram + n * pspmap::edram_size, edram_, 0, pspmap::edram_size, "video RAM");
    static constexpr const char* kBank[] = {"bank 0", "bank 1", "bank 2", "bank 3"};
    for (unsigned n = 0; n < pspmap::banks; n++) {
        const std::uint32_t value = banks_[n];
        if (!(value & 1))
            continue;
        if (value & (pspmap::bank_size - 2)) {
            diag_.stop("unknown value", std::string(kBank[n]) + " of the PSP: not on a 16 MiB boundary");
            continue;
        }
        const Addr target = value & ~1u;
        bool found = false;
        for (const Memory& m : memory_) {
            if (target < m.base || std::uint64_t{target} + pspmap::bank_size > std::uint64_t{m.base} + m.ram->bytes().size())
                continue;
            bus_.map_ram(pspmap::main + n * pspmap::bank_size, m.ram, target - m.base, pspmap::bank_size, kBank[n]);
            found = true;
            break;
        }
        if (!found)
            diag_.stop("unknown value", std::string(kBank[n]) + " of the PSP: no memory at its address");
    }
    bus_.map_ram(pspmap::sram, sram_, 0, pspmap::sram_size, "shared SRAM");
    for (const Mapping& m : devices_)
        bus_.map_device(m.base, m.size, m.device);
}

}  // namespace vitaemu
