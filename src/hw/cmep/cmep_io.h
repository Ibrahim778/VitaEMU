// The Cmep's small register blocks: the mailbox word, the boot status word, the
// status block and the eMMC engine's registers. docs/hardware/cmep-io.md.
#pragma once

#include <vector>
#include <array>
#include <cstdint>

#include "core/device.h"

namespace vitaemu {

// 0xE0000000, size 0x20. Only the Cmep-to-ARM word exists so far; the ARM-to-Cmep
// words and the interrupt are milestone 3 stage 4.
class Mailbox : public Device {
public:
    const char* name() const override { return "mailbox"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override {
        to_arm_ = 0;
        writes_.clear();
        wrote_release_ = wrote_hold_ = false;
    }
    std::uint32_t to_arm() const { return to_arm_; }
    // What the program wrote, in order (the first 64 writes since reset).
    const std::vector<std::uint32_t>& writes() const { return writes_; }
    // Over every write since reset, kept or not: did one carry all of these bits?
    bool wrote_release() const { return wrote_release_; }  // 0x604: second_loader releases the ARM
    bool wrote_hold() const { return wrote_hold_; }        // 0x608: it holds the ARM in reset
    void set_to_arm(std::uint32_t value) { to_arm_ = value; }

private:
    std::uint32_t to_arm_ = 0;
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
