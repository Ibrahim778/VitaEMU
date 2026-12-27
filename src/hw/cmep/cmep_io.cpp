#include "hw/cmep/cmep_io.h"

namespace vitaemu {

namespace {
void need_word(const char* name, Addr offset, unsigned size) {
    if (size != 4 || (offset & 3))
        throw UnmappedOffset(name, offset);
}
}  // namespace

std::uint32_t Mailbox::read(Addr offset, unsigned size) {
    need_word(name(), offset, size);
    switch (offset) {
    case 0x00: return to_arm_;
    case 0x04: return second_to_arm_;
    case 0x10: return from_arm_;
    case 0x14: return second_from_arm_;
    default: throw UnmappedOffset(name(), offset);
    }
}

void Mailbox::write(Addr offset, unsigned size, std::uint32_t value) {
    need_word(name(), offset, size);
    switch (offset) {
    case 0x00:
        set_to_arm(value);
        wrote_release_ = wrote_release_ || (value & 0x604) == 0x604;
        wrote_hold_ = wrote_hold_ || (value & 0x608) == 0x608;
        if (writes_.size() < 64)
            writes_.push_back(value);
        break;
    case 0x04: set_second_to_arm(value); break;
    case 0x10: set_from_arm(from_arm_ & ~value); break;  // write ones to clear
    case 0x14: set_second_from_arm(second_from_arm_ & ~value); break;
    case 0x44: set_second_to_arm(second_to_arm_ & ~value); break;
    // Seen once, at secure_kernel's start, with all ones (STANDINS 46, 78). Another value
    // is something this model has not seen.
    case 0x40:
    case 0x48:
    case 0x4C:
        if (value != 0xFFFFFFFF)
            throw UnmappedOffset(name(), offset);
        if (offset == 0x40)
            set_to_arm(0);
        break;
    default: throw UnmappedOffset(name(), offset);
    }
}

void Mailbox::set_from_arm(std::uint32_t value) {
    const bool before = (from_arm_ & 1) != 0;
    const bool after = (value & 1) != 0;
    from_arm_ = value;
    if (before != after && on_request_line)
        on_request_line(after);
}

void Mailbox::set_to_arm(std::uint32_t value) {
    const bool before = to_arm_ != 0;
    const bool after = value != 0;
    to_arm_ = value;
    if (before != after && on_message_line)
        on_message_line(after);
}

void Mailbox::set_second_to_arm(std::uint32_t value) {
    const bool before = second_to_arm_ != 0;
    const bool after = value != 0;
    second_to_arm_ = value;
    if (before != after && on_second_message_line)
        on_second_message_line(after);
}

void Mailbox::set_second_from_arm(std::uint32_t value) {
    const bool before = second_from_arm_ != 0;
    const bool after = value != 0;
    second_from_arm_ = value;
    if (before != after && on_second_request_line)
        on_second_request_line(after);
}

namespace {
class ArmSide : public Device {
public:
    explicit ArmSide(Mailbox& mailbox) : mailbox_(mailbox) {}
    const char* name() const override { return "mailbox"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        need_word(name(), offset, size);
        switch (offset) {
        case 0x00: return mailbox_.to_arm();
        case 0x04: return mailbox_.second_to_arm();
        case 0x10: return mailbox_.from_arm();
        case 0x14: return mailbox_.second_from_arm();
        default: throw UnmappedOffset(name(), offset);
        }
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        need_word(name(), offset, size);
        switch (offset) {
        case 0x00: mailbox_.arm_clear(value); break;
        case 0x04: mailbox_.arm_clear_second(value); break;
        case 0x10:
            mailbox_.arm_post(value);
            if (mailbox_.on_arm_post)
                mailbox_.on_arm_post();
            break;
        case 0x14:
            mailbox_.arm_post_second(value);
            if (mailbox_.on_arm_post)
                mailbox_.on_arm_post();
            break;
        case 0x54: mailbox_.arm_withdraw_second(value); break;
        // The kernel's start on words 2 and 3, and no other value (STANDINS 78).
        case 0x18:
        case 0x1C:
        case 0x58:
        case 0x5C:
            if (value != (offset < 0x40 ? 0u : 0xFFFFFFFFu))
                throw UnmappedOffset(name(), offset);
            break;
        default: throw UnmappedOffset(name(), offset);
        }
    }

private:
    Mailbox& mailbox_;
};
}  // namespace

std::shared_ptr<Device> Mailbox::arm_side() { return std::make_shared<ArmSide>(*this); }

void Mailbox::arm_post(std::uint32_t value) { set_from_arm(from_arm_ | value); }

void Mailbox::cmep_reset() {
    set_to_arm(0);
    set_second_to_arm(0);
    writes_.clear();
    wrote_release_ = wrote_hold_ = false;
}

void Mailbox::reset() {
    cmep_reset();
    set_from_arm(0);
    set_second_from_arm(0);
}

std::uint32_t BootStatus::read(Addr offset, unsigned size) {
    need_word(name(), offset, size);
    if (offset != 4)
        throw UnmappedOffset(name(), offset);
    return value_;
}

void BootStatus::write(Addr offset, unsigned /*size*/, std::uint32_t /*value*/) {
    throw UnmappedOffset(name(), offset);
}

void StatusBlock::reset() {
    word0_ = word4_ = bignum_done_ = 0;
    key_words_.fill(0);
}

std::uint32_t StatusBlock::read(Addr offset, unsigned size) {
    need_word(name(), offset, size);
    if (offset == 0x00)
        return word0_;
    if (offset == 0x04)
        return word4_;
    if (offset == 0x20)
        return bignum_done_;
    if (offset >= 0x100 && offset < 0x140)
        return 0;  // key words cannot be read back
    throw UnmappedOffset(name(), offset);
}

void StatusBlock::write(Addr offset, unsigned size, std::uint32_t value) {
    need_word(name(), offset, size);
    if (offset == 0x00) {
        word0_ = value;
    } else if (offset == 0x04) {
        word4_ = value;
    } else if (offset == 0x20) {
        bignum_done_ &= ~value;
    } else if (offset >= 0x100 && offset < 0x140) {
        key_words_[(offset - 0x100) / 4] = value;
    } else {
        throw UnmappedOffset(name(), offset);
    }
}

std::uint32_t EmmcEngine::read(Addr offset, unsigned size) {
    need_word(name(), offset, size);
    switch (offset) {
    case 0x00: return control_;
    case 0x04: return 0;  // status: bit 0 clear is what second_loader requires (sl/boot.c:216)
    case 0x08: return key_slots_;
    case 0x14: return mode_;
    default: throw UnmappedOffset(name(), offset);
    }
}

void EmmcEngine::write(Addr offset, unsigned size, std::uint32_t value) {
    need_word(name(), offset, size);
    switch (offset) {
    case 0x00: control_ = value; return;
    case 0x08: key_slots_ = value; return;
    case 0x14: mode_ = value; return;
    default: throw UnmappedOffset(name(), offset);
    }
}

}  // namespace vitaemu
