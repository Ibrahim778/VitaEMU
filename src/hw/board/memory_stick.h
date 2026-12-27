// An ordinary Memory Stick PRO, with a file behind it: what it says when the host's packets
// (TPCs) come. It has no certificate of a Vita memory card and says so to whoever asks for one.
// The slot takes an SD card too: then the same packets reach that card's sectors.
// docs/hardware/msif.md.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "common/bytes.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "crypto/crypto.h"
#include "hw/board/card_auth.h"
#include "storage/block_device.h"

namespace vitaemu {

namespace tpc {  // the kinds of packets
inline constexpr unsigned read_long_data = 0x2, read_short_data = 0x3, read_register = 0x4, get_interrupt = 0x7,
                          set_registers = 0x8, long_command = 0x9, write_register = 0xB, write_short_data = 0xC,
                          write_long_data = 0xD, command = 0xE;
}

class MemoryStick {
public:
    // The bits of its interrupt register.
    static constexpr std::uint8_t kDone = 0x80, kError = 0x40, kData = 0x20, kRefused = 0x01;
    // From its supply to being ready, from a command to its first data, to a refusal, and from
    // one sector to the next.
    static constexpr Picoseconds kStart = 5'000'000'000, kAccess = 200'000'000, kThink = 10'000'000, kGap = 3'000'000;

    // Throws FormatError for a size that no stick can have; the text says what would do. With
    // `card` it is a Vita memory card: it answers the console's challenge (commands 0x48-0x4A), and
    // presents its certificate at 0x4B, or refuses that if it has none.
    MemoryStick(std::shared_ptr<BlockDevice> storage, Diagnostics& diag, std::optional<CardAuth> card = std::nullopt);
    // An ordinary SD card instead, of up to 2 TB less a block. No real slot takes one: the adapter
    // that would be between them is part of this. It has no proof either.
    struct SdCard {};
    MemoryStick(const std::shared_ptr<BlockDevice>& storage, Diagnostics& diag, SdCard /*unused*/);

    void set_power(bool on);  // it begins anew with each supply: on the serial bus
    bool powered() const { return power_; }
    unsigned bus_width() const { return width_; }  // 1 or 4

    // A packet to the stick, and one from it. False: it does not answer.
    bool take(unsigned packet, ByteSpan data);
    bool give(unsigned packet, std::span<std::uint8_t> out);
    // What the last packet (or the supply) began: how long until its interrupt register changes.
    // Whoever has asked calls `finish` then. True: the stick calls the host.
    std::optional<Picoseconds> begun();
    bool finish();
    std::uint8_t interrupt() const { return interrupt_; }

private:
    MemoryStick(std::shared_ptr<BlockDevice> storage, Diagnostics& diag, Bytes attributes);
    void run(unsigned command, std::uint32_t count, std::uint32_t address);
    void later(std::uint8_t interrupt, Picoseconds time);
    void not_modelled(const std::string& what);

    std::shared_ptr<BlockDevice> storage_;
    Diagnostics& diag_;
    Bytes attributes_;
    std::array<std::uint8_t, 0x18> registers_{};
    std::array<std::uint8_t, 4> window_{};  // where packets read registers and how many, and where they write
    bool power_ = false, starts_ = false;
    unsigned width_ = 1;
    std::uint8_t interrupt_ = 0, next_ = 0;
    std::optional<Picoseconds> begun_;
    bool attribute_ = false;  // what is read: that area, or the sectors
    bool writing_ = false;    // the sectors come from the console
    std::uint32_t at_ = 0, left_ = 0;
    std::optional<CardAuth> auth_;  // of a Vita memory card
    std::optional<Random> rng_;     // for its challenges: the same in every run
    unsigned auth_command_ = 0;     // the one of 0x48 to 0x4B whose data are still to pass, or 0
    bool challenged_ = false;       // the console's challenge came since the supply did
};

}  // namespace vitaemu
