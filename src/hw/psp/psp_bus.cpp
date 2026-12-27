#include "hw/psp/psp_bus.h"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace vitaemu {

void psp_refuse(Diagnostics& diag, const char* kind, const char* device, Addr offset, const std::string& why) {
    char at[16];
    std::snprintf(at, sizeof at, " +0x%03x: ", static_cast<unsigned>(offset));
    diag.stop(kind, device + std::string(at) + why);
    throw UnmappedOffset(device, offset);
}

class PspBus::Mirror : public Device {
public:
    Mirror(std::shared_ptr<Ram> edram, Order order, bool wide)
        : edram_(std::move(edram)), order_(std::move(order)), wide_(wide) {}
    const char* name() const override { return "video RAM"; }

    std::uint32_t read(Addr offset, unsigned size) override {
        std::uint32_t value = 0;
        std::memcpy(&value, at(offset), size);  // the host is little-endian, as the guest is
        return value;
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override { std::memcpy(at(offset), &value, size); }
    std::uint8_t* at(Addr offset) { return edram_->bytes().data() + order_(offset, wide_); }

private:
    std::shared_ptr<Ram> edram_;
    Order order_;
    bool wide_;
};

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

std::uint8_t* PspBus::ram(Addr phys, std::size_t size) {
    const Addr offset = phys - pspmap::edram;
    if (mirrors_[0] && offset < 4 * pspmap::edram_size && offset / pspmap::edram_size % 2) {
        return offset % 32 + size <= 32 ? mirrors_[offset / pspmap::edram_size / 2]->at(offset % pspmap::edram_size)
                                        : nullptr;
    }
    return bus_.ram(phys, size);
}

void PspBus::order_mirrors(const Order& order) {
    for (unsigned n = 0; n < 2; n++)
        mirrors_[n] = std::make_shared<Mirror>(edram_, order, n == 1);
    build();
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
    // The mirrors of the video RAM. On a PSP two of them give a depth buffer in the order of its rows, which it is not
    // stored in: only with order_mirrors.
    for (Addr n = 0; n < 4; n++) {
        const Addr base = pspmap::edram + n * pspmap::edram_size;
        if (n % 2 && mirrors_[0]) {
            bus_.map_device(base, pspmap::edram_size, mirrors_[n / 2]);
        } else {
            bus_.map_ram(base, edram_, 0, pspmap::edram_size, "video RAM");
        }
    }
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
            if (target < m.base ||
                std::uint64_t{target} + pspmap::bank_size > std::uint64_t{m.base} + m.ram->bytes().size())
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
