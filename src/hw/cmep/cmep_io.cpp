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
    if (offset != 0)
        throw UnmappedOffset(name(), offset);
    return to_arm_;
}

void Mailbox::write(Addr offset, unsigned size, std::uint32_t value) {
    need_word(name(), offset, size);
    if (offset != 0)
        throw UnmappedOffset(name(), offset);
    to_arm_ = value;
    wrote_release_ = wrote_release_ || (value & 0x604) == 0x604;
    wrote_hold_ = wrote_hold_ || (value & 0x608) == 0x608;
    if (writes_.size() < 64)
        writes_.push_back(value);
}

std::uint32_t BootStatus::read(Addr offset, unsigned size) {
    need_word(name(), offset, size);
    if (offset != 4)
        throw UnmappedOffset(name(), offset);
    return value_;
}

void BootStatus::write(Addr offset, unsigned, std::uint32_t) { throw UnmappedOffset(name(), offset); }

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
    if (offset == 0x00)
        word0_ = value;
    else if (offset == 0x04)
        word4_ = value;
    else if (offset == 0x20)
        bignum_done_ &= ~value;
    else if (offset >= 0x100 && offset < 0x140)
        key_words_[(offset - 0x100) / 4] = value;
    else
        throw UnmappedOffset(name(), offset);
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
