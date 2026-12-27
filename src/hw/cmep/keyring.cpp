#include "hw/cmep/keyring.h"

#include <algorithm>
#include <stdexcept>

namespace vitaemu {

std::uint32_t Keyring::initial_flags(std::uint32_t slot) {
    // docs/hardware/cmep-keyring.md, "Slots". Ranges not listed do not exist.
    static const struct {
        std::uint32_t first, last, flags;
    } ranges[] = {
        {0x000, 0x007, 0x04420001},
        {0x008, 0x00F, 0x049F0001},
        {0x010, 0x01F, 0x05020001},
        {0x020, 0x02F, 0x061F0001},
        {0x030, 0x07F, 0x041F0001},
        {0x100, 0x100, 0x041F0001},
        {0x101, 0x13F, 0x00000001},
        {0x140, 0x17F, 0x041F0001},
        {0x200, 0x203, 0x00020003},
        {0x204, 0x205, 0x006F0003},
        {0x206, 0x20D, 0x00AF0003},
        {0x20E, 0x20F, 0x001F0003},  // the table gives no low half for these two; a stand-in
        {0x210, 0x217, 0x001F0003},
        {0x300, 0x33F, 0x00020003},
        {0x340, 0x343, 0x012F0003},
        {0x344, 0x353, 0x022F0003},
        {0x354, 0x3FF, 0x001F0003},
        {0x400, 0x47F, 0x18000001},
        {0x500, 0x57F, 0x18000001},
        {0x600, 0x607, 0x10000003},
        {0x700, 0x77F, 0x10000003},
    };
    for (const auto& r : ranges) {
        if (slot >= r.first && slot <= r.last)
            return r.flags;
    }
    return 0;
}

class Keyring::Control : public Device {
public:
    explicit Control(Keyring& k) : k_(k) {}
    const char* name() const override { return "keyring"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        if (size != 4 || (offset & 3) || offset >= 0x30)
            throw UnmappedOffset(name(), offset);
        return offset == 0x2C ? k_.flags(k_.query_) : 0;
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        if (size != 4 || (offset & 3) || offset >= 0x30)
            throw UnmappedOffset(name(), offset);
        if (offset < 0x20) {
            k_.data_port_[offset / 4] = value;
        } else if (offset == 0x20) {
            std::array<std::uint8_t, kSlotSize> bytes{};
            for (unsigned i = 0; i < kSlotSize; i++)
                bytes[i] = static_cast<std::uint8_t>(k_.data_port_[i / 4] >> (8 * (i % 4)));
            k_.store(value & 0xFFFF, bytes, keyflag::cmep_write);
        } else if (offset == 0x24) {
            k_.command(value);
        } else if (offset == 0x28) {
            k_.query_ = value & 0xFFFF;
        }
        // 0x2C is read-only; a write does nothing.
    }

private:
    Keyring& k_;
};

class Keyring::Readout : public Device {
public:
    explicit Readout(Keyring& k) : k_(k) {}
    const char* name() const override { return "keyring read-out"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        const std::uint32_t slot = 0x400 + offset / kSlotSize;
        const std::uint32_t at = offset % kSlotSize;
        if (slot >= kSlots || at + size > kSlotSize || !(k_.slots_[slot].flags & keyflag::exists))
            throw UnmappedOffset(name(), offset);
        if (!(k_.slots_[slot].flags & keyflag::cmep_read))
            return 0;
        std::uint32_t value = 0;
        for (unsigned i = 0; i < size; i++)
            value |= static_cast<std::uint32_t>(k_.slots_[slot].value[at + i]) << (8 * i);
        return value;
    }
    void write(Addr offset, unsigned /*size*/, std::uint32_t /*value*/) override {
        throw UnmappedOffset(name(), offset);
    }

private:
    Keyring& k_;
};

Keyring::Keyring() : control_(std::make_shared<Control>(*this)), readout_(std::make_shared<Readout>(*this)) {
    power_on();
}

std::shared_ptr<Device> Keyring::control() { return control_; }
std::shared_ptr<Device> Keyring::readout() { return readout_; }

void Keyring::power_on() {
    for (std::uint32_t slot = 0; slot < kSlots; slot++) {
        slots_[slot].value.fill(0);
        // The tables give fuse and ROM slots with "holds a value" set. Here a slot says
        // so only once the host has loaded it, so a value the key file lacks is never
        // used as a key of zeros.
        slots_[slot].flags = initial_flags(slot) & ~keyflag::has_value;
    }
    data_port_.fill(0);
    query_ = 0;
    reset_since_power_on_ = false;
}

void Keyring::cmep_reset() {
    for (std::uint32_t slot = 0; slot < kSlots; slot++)
        slots_[slot].flags = (initial_flags(slot) & ~keyflag::has_value) | (slots_[slot].flags & keyflag::has_value);
    data_port_.fill(0);
    query_ = 0;
    reset_since_power_on_ = true;
}

void Keyring::load(std::uint32_t slot, ByteSpan value) {
    if (slot >= kSlots || !(slots_[slot].flags & keyflag::exists))
        throw std::invalid_argument("keyring: slot " + std::to_string(slot) + " does not exist");
    if (value.size() > kSlotSize)
        throw std::invalid_argument("keyring: a slot holds 32 bytes");
    slots_[slot].value.fill(0);
    std::ranges::copy(value, slots_[slot].value.begin());
    slots_[slot].flags |= keyflag::has_value;
}

std::uint32_t Keyring::flags(std::uint32_t slot) const {
    if (slot >= kSlots)
        return 0;
    std::uint32_t flags = slots_[slot].flags;
    // Unknown bit, seen on slot 0x501 by secure_kernel but not by second_loader: modelled
    // as "the Cmep has been reset since power-on" (STANDINS).
    if (slot == 0x501 && reset_since_power_on_)
        flags |= keyflag::unknown2;
    return flags;
}

ByteSpan Keyring::value(std::uint32_t slot) const {
    if (slot >= kSlots)
        throw std::out_of_range("keyring: no slot " + std::to_string(slot));
    return slots_[slot].value;
}

void Keyring::command(std::uint32_t word) {
    const std::uint32_t slot = word & 0xFFFF;
    if (slot < kSlots)
        slots_[slot].flags &= ~(word & keyflag::clearable);
}

bool Keyring::store(std::uint32_t slot, ByteSpan value, std::uint32_t needed_flag) {
    if (value.size() > kSlotSize)
        throw std::invalid_argument("keyring: a slot holds 32 bytes");
    if (slot >= kSlots)
        return false;
    Slot& s = slots_[slot];
    if (!(s.flags & keyflag::exists) || (s.flags & needed_flag) != needed_flag)
        return false;
    s.value.fill(0);
    std::ranges::copy(value, s.value.begin());
    s.flags |= keyflag::has_value;
    return true;
}

}  // namespace vitaemu
