// The Cmep's small register blocks: the mailbox word, the boot status word, the
// status block and the eMMC engine's registers. docs/hardware/cmep-io.md.
#pragma once

#include <functional>
#include <vector>
#include <array>
#include <cstdint>

#include "core/device.h"

namespace vitaemu {

// 0xE0000000. The Cmep-to-ARM word (+0x00), the ARM-to-Cmep word (+0x10), which
// drives the Cmep's interrupt 8, and a write-only register at +0x40.
class Mailbox : public Device {
public:
    const char* name() const override { return "mailbox"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // +0x00, Cmep to ARM. The Cmep writes and reads it; the ARM side clears what it
    // has taken.
    std::uint32_t to_arm() const { return to_arm_; }
    void set_to_arm(std::uint32_t value) { to_arm_ = value; }  // the boot ROM's word (stage 0)
    void arm_clear(std::uint32_t bits) { to_arm_ &= ~bits; }
    // What the program wrote, in order (the first 64 writes since reset).
    const std::vector<std::uint32_t>& writes() const { return writes_; }
    // Over every write since reset, kept or not: did one carry all of these bits?
    bool wrote_release() const { return wrote_release_; }  // 0x604: second_loader releases the ARM
    bool wrote_hold() const { return wrote_hold_; }        // 0x608: it holds the ARM in reset
    // A Cmep reset: the Cmep's own word and its history go, the ARM's word stays.
    void cmep_reset();

    // +0x10, ARM to Cmep: one register. The Cmep clears bits by writing them as ones.
    // Bit 0 says the word is a request; the request line (interrupt 8) follows it.
    void arm_post(std::uint32_t value);
    std::uint32_t from_arm() const { return from_arm_; }
    std::function<void(bool)> on_request_line;

private:
    void set_from_arm(std::uint32_t value);

    std::uint32_t to_arm_ = 0, from_arm_ = 0;
    std::vector<std::uint32_t> writes_;
    bool wrote_release_ = false, wrote_hold_ = false;
};

// 0xE0010000, size 0x10. One read-only word at +4 that first_loader's ROM leaves.
class BootStatus : public Device {
public:
    const char* name() const override { return "boot status"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void set(std::uint32_t value) { value_ = value; }

private:
    std::uint32_t value_ = 0;
};

// 0xE0020000, size 0x200.
class StatusBlock : public Device {
public:
    const char* name() const override { return "status block"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;
    void set_bignum_done(std::uint32_t bits) { bignum_done_ |= bits; }
    // The sixteen key words at +0x100: write-only on the bus. For tests.
    const std::array<std::uint32_t, 16>& key_words() const { return key_words_; }

private:
    std::uint32_t word0_ = 0, word4_ = 0, bignum_done_ = 0;
    std::array<std::uint32_t, 16> key_words_{};
};

// 0xE0070000, size 0x20. The inline crypto engine in front of the eMMC: its registers
// as storage. Whether it transforms data is decided in stage 3.
class EmmcEngine : public Device {
public:
    const char* name() const override { return "emmc engine"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override { control_ = key_slots_ = mode_ = 0; }
    std::uint32_t control() const { return control_; }
    std::uint32_t key_slots() const { return key_slots_; }
    std::uint32_t mode() const { return mode_; }

private:
    std::uint32_t control_ = 0, key_slots_ = 0, mode_ = 0;
};

}  // namespace vitaemu
