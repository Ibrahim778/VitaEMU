// The Cmep's keyring: 0x800 slots of 32 bytes with permission flags.
// docs/hardware/cmep-keyring.md has the tables and the model's rules.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "common/bytes.h"
#include "core/device.h"

namespace vitaemu {

namespace keyflag {
inline constexpr std::uint32_t exists = 1, has_value = 2, unknown2 = 4;
inline constexpr std::uint32_t encrypt = 1u << 16, decrypt = 1u << 17, hmac = 1u << 18, cmac = 1u << 19;
inline constexpr std::uint32_t master_to_memory = 1u << 20, master = 1u << 21, groups = 0xFu << 22;
inline constexpr std::uint32_t bigmac_write = 1u << 26, cmep_write = 1u << 27, cmep_read = 1u << 28;
inline constexpr std::uint32_t clearable = 0x1C1F0000;
}  // namespace keyflag

class Keyring {
public:
    static constexpr std::uint32_t kSlots = 0x800, kSlotSize = 32;

    Keyring();
    ~Keyring() = default;
    Keyring(const Keyring&) = delete;
    Keyring& operator=(const Keyring&) = delete;
    Keyring(Keyring&&) = delete;
    Keyring& operator=(Keyring&&) = delete;

    // The flags a slot has after a reset, by slot range; 0 for a slot that does not exist.
    static std::uint32_t initial_flags(std::uint32_t slot);

    void power_on();    // contents zero, flags initial but for "holds a value", which load() sets
    void cmep_reset();  // flags initial, contents kept; slot 0x501 then reports flag bit 2

    // Fuses and ROM: the host fills a slot. Ignores flags; the slot then holds a value.
    void load(std::uint32_t slot, ByteSpan value);

    std::uint32_t flags(std::uint32_t slot) const;
    // 32 bytes: the path Bigmac uses, which is not on the bus. Also for tests.
    ByteSpan value(std::uint32_t slot) const;

    // (mask << 16) | slot: clears those flag bits. Only the clearable ones can go.
    void command(std::uint32_t word);

    // Stores up to 32 bytes, zero-padded, if the slot exists and has `needed_flag`.
    bool store(std::uint32_t slot, ByteSpan value, std::uint32_t needed_flag);

    std::shared_ptr<Device> control();  // 0xE0030000, size 0x30
    std::shared_ptr<Device> readout();  // 0xE0060000, size 0x8000: slots 0x400-0x7FF

private:
    class Control;
    class Readout;

    struct Slot {
        std::array<std::uint8_t, kSlotSize> value{};
        std::uint32_t flags = 0;
    };
    std::array<Slot, kSlots> slots_;
    std::array<std::uint32_t, 8> data_port_{};
    std::uint32_t query_ = 0;
    bool reset_since_power_on_ = false;
    std::shared_ptr<Device> control_, readout_;
};

}  // namespace vitaemu
