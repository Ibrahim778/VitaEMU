#include "cpu/mep/bin_writer.h"

namespace vitaemu {
namespace {
constexpr std::uint16_t kPut = 0x0000, kEnd = 0x0001, kSwap = 0x4000, kRead = 0x8000, kWrite = 0x9000;
}

bool BinWriter::execute(std::uint16_t code, std::uint32_t& rn, std::uint32_t rm) {
    switch (code) {
    case kPut: {
        // The last `rm` bits of rn, the highest first. rn says whether that filled a word.
        if (rm > 32)
            return false;
        const std::uint64_t bits = rn & ((std::uint64_t{1} << rm) - 1);
        const std::uint32_t free = reg_[kFree];
        if (rm < free) {
            reg_[kFilling] = static_cast<std::uint32_t>(std::uint64_t{reg_[kFilling]} << rm | bits);
            reg_[kFree] = free - rm;
            rn = 0;
            return true;
        }
        const std::uint32_t left = rm - free;
        reg_[kWord] = static_cast<std::uint32_t>(std::uint64_t{reg_[kFilling]} << free | bits >> left);
        reg_[kFilling] = static_cast<std::uint32_t>(bits & ((std::uint64_t{1} << left) - 1));
        reg_[kFree] = 32 - left;
        rn = 1;
        return true;
    }
    case kEnd:  // what there is of the word, with zeros behind it
        reg_[kWord] = static_cast<std::uint32_t>(std::uint64_t{reg_[kFilling]} << reg_[kFree]);
        reg_[kFilling] = 0;
        reg_[kFree] = 32;
        return true;
    case kSwap:
        rn = rm << 24 | (rm & 0xFF00) << 8 | (rm >> 8 & 0xFF00) | rm >> 24;
        return true;
    default:
        break;
    }
    const unsigned which = code & 0xF;
    if (which >= kRegisters)
        return false;
    if ((code & 0xFFF0) == kRead) {
        rn = reg_[which];
        return true;
    }
    if ((code & 0xFFF0) == kWrite && (which != kFree || (rn >= 1 && rn <= 32))) {
        reg_[which] = rn;
        return true;
    }
    return false;
}

}  // namespace vitaemu
