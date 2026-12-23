// The Cmep's small register blocks: the mailbox word, the boot status word, the
// status block and the eMMC engine's registers. docs/hardware/cmep-io.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "core/device.h"

namespace vitaemu {

// 0xE0000000, as the Cmep has it. Two words from the Cmep to the ARM (+0x00, +0x04) and
// two back (+0x10, +0x14), each with a line that says it is waiting, and the registers
// with which a side takes back its own words (+0x40 the Cmep's, +0x50 the ARM's).
class Mailbox : public Device {
public:
    const char* name() const override { return "mailbox"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // +0x00, Cmep to ARM. The Cmep writes and reads it; the ARM side clears what it
    // has taken.
    std::uint32_t to_arm() const { return to_arm_; }
    void set_to_arm(std::uint32_t value);  // the boot ROM's word (stage 0)
    void arm_clear(std::uint32_t bits) { set_to_arm(to_arm_ & ~bits); }
    std::function<void(bool)> on_message_line;  // high while the word is not 0
    // What the program wrote, in order (the first 64 writes since reset).
    const std::vector<std::uint32_t>& writes() const { return writes_; }
    // Over every write since reset, kept or not: did one carry all of these bits?
    bool wrote_release() const { return wrote_release_; }  // 0x604: second_loader releases the ARM
    bool wrote_hold() const { return wrote_hold_; }        // 0x608: it holds the ARM in reset
    // A Cmep reset: the Cmep's own words and word 0's history go, the ARM's words stay.
    void cmep_reset();

    // +0x10, ARM to Cmep: one register. The ARM's writes set bits, and the Cmep clears
    // bits by writing them as ones. Bit 0 says the word is a request; the request line
    // (interrupt 8) follows it.
    void arm_post(std::uint32_t value);
    std::uint32_t from_arm() const { return from_arm_; }
    std::function<void(bool)> on_request_line;

    // Word 1, a second channel beside word 0: +0x04 to the ARM, +0x14 to the Cmep. The
    // rules are word 0's, except that any bit of +0x14 asks, not only bit 0.
    std::uint32_t second_to_arm() const { return second_to_arm_; }
    std::uint32_t second_from_arm() const { return second_from_arm_; }
    void arm_clear_second(std::uint32_t bits) { set_second_to_arm(second_to_arm_ & ~bits); }
    void arm_post_second(std::uint32_t bits) { set_second_from_arm(second_from_arm_ | bits); }
    void arm_withdraw_second(std::uint32_t bits) { set_second_from_arm(second_from_arm_ & ~bits); }
    std::function<void(bool)> on_second_message_line;  // high while +0x04 is not 0
    std::function<void(bool)> on_second_request_line;  // high while +0x14 is not 0

    // The words on the ARM's bus: reads as they are; the ARM clears the Cmep's words and
    // adds to its own (arm_clear, arm_post). It must not outlive the mailbox.
    std::shared_ptr<Device> arm_side();
    std::function<void()> on_arm_post;  // after each write of the ARM's to +0x10 or +0x14

private:
    void set_from_arm(std::uint32_t value);
    void set_second_to_arm(std::uint32_t value);
    void set_second_from_arm(std::uint32_t value);

    std::uint32_t to_arm_ = 0, from_arm_ = 0, second_to_arm_ = 0, second_from_arm_ = 0;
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
    std::uint32_t value() const { return value_; }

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
