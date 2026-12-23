#include "hw/venezia/video_unit.h"

#include <algorithm>
#include <string>

namespace vitaemu {
namespace {
// Registers, by word.
constexpr unsigned kReset = 0x00, kThird = 0x03, kMode = 0x04, kCommand = 0x07, kArgument = 0x08, kRunStatus = 0x0A,
                   kRemaining = 0x0B, kBits = 0x0D, kInterrupt = 0x14, kRowLeft = 0x40, kTables = 0x42, kEnable = 0x80,
                   kPicture = 0x83, kTransform = 0x84, kSlice = 0x85, kColumn = 0x86;
constexpr std::uint32_t kModeAvc = 0xF'0000, kModeAvcEncode = 0xF'0100;
constexpr std::uint32_t kLoad = 6, kRun = 16;
constexpr std::uint32_t kLastDescriptor = 2;
constexpr std::uint32_t kGoesOn = 0, kEndedWithin = 1, kEndedAtLast = 3, kBroken = 129;
constexpr std::size_t kMostStream = 0x40'0000;
}  // namespace

void VideoUnit::reset() {
    reg_ = {};
    stream_.clear();
    slice_ = {};
    begins_ = false;
}

std::uint32_t VideoUnit::read(Addr offset, unsigned size) {
    const unsigned r = offset / 4;
    if (size != 4 || offset % 4 || (r != kRunStatus && r != kRemaining && r != kBits && r != kInterrupt))
        throw UnmappedOffset(name(), offset);
    return reg_[r];
}

void VideoUnit::write(Addr offset, unsigned size, std::uint32_t value) {
    const unsigned r = offset / 4;
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    const bool table = r >= kTables && r < kTables + 2 * AvcSlice::kTables;
    switch (r) {
    case kReset:
        if (value != 1)
            break;
        return reset();
    case kThird:
        reg_[r] = value;  // the codec's version: the encoder's side tells it one, the decoder's 0
        return;
    case kMode:
        if (value != kModeAvcEncode && (value != kModeAvc || reg_[kThird] != 0))
            break;
        reg_[r] = value;
        return;
    case kEnable:
        if (value != 1)
            break;
        reg_[r] = value;
        return;
    case kTransform:
        if (value != 0)  // the 8x8 transform's coefficients: their order in the tables is not known
            break;
        return;
    case kInterrupt:
    case kBits:
        if (value != 0)
            break;
        reg_[r] = 0;
        if (r == kInterrupt)
            interrupt_(false);
        return;
    case kArgument:
    case kRowLeft:
    case kPicture:
    case kSlice:
        reg_[r] = value;
        return;
    case kColumn:
        reg_[r] = value;
        begins_ = true;
        if (encodes()) {
            const std::uint32_t type = reg_[kSlice] >> 24 & 3;
            if (value != 0 || (type != AvcSlice::kP && type != AvcSlice::kI))
                break;
            writer_.begin(type == AvcSlice::kP, (reg_[kPicture] >> 8 & 0x7F) + 1);
        }
        return;
    case kCommand:
        if (encodes()) {
            if (encode_command(value))
                return;
            break;
        }
        if (value == kLoad)
            return load(reg_[kArgument]);
        if (value == kRun)
            return run(reg_[kArgument]);
        if (value & 0xFF || value > 0xFF00 || !begins_ || !reg_[kEnable])
            break;
        {
            const std::uint32_t type = reg_[kSlice] >> 24 & 3, width = (reg_[kPicture] >> 8 & 0x7F) + 1;
            const AvcSlice::Setup setup{static_cast<AvcSlice::Type>(type), {reg_[kSlice] >> 8 & 3, reg_[kSlice] & 3}, width, reg_[kColumn] >> 16 & 0x7F};
            if (type > AvcSlice::kI || setup.column >= width)
                break;
            slice_.begin(setup, StreamBits(stream_, true));
            begins_ = false;
            slice_.bits().skip((value >> 8) + 1);
        }
        return done();
    default:
        if (!table)
            break;
        reg_[r] = value;
        return;
    }
    throw UnmappedOffset(name(), offset);
}

void VideoUnit::load(Addr descriptor) {
    stream_.clear();
    for (bool last = false; !last;) {
        std::uint32_t word[4] = {};  // the next one's address, flags, where, how much
        for (unsigned i = 0; i < 4; i++)
            if (!bus_.read(descriptor + 4 * i, 4, word[i]))
                throw UnmappedOffset("a descriptor of venezia's macroblock unit", descriptor);
        const std::size_t had = stream_.size();
        const std::uint8_t* from = word[3] <= kMostStream - had ? bus_.ram(word[2], word[3]) : nullptr;
        if (!from || (word[1] & ~kLastDescriptor))
            throw UnmappedOffset("a descriptor of venezia's macroblock unit", descriptor);
        stream_.insert(stream_.end(), from, from + word[3]);
        last = word[1] == kLastDescriptor;
        descriptor = word[0];
    }
    done();
}

void VideoUnit::run(std::uint32_t count) {
    std::uint32_t status = kGoesOn, left = count;
    unsigned row = 0;
    const std::size_t began = slice_.bits().position();
    AvcSlice::Tables at = tables(row);
    while (left > 0 && status == kGoesOn) {
        const AvcSlice::State state = slice_.macroblock(at);
        if (state == AvcSlice::State::Broken) {
            status = kBroken;
            break;
        }
        left--;
        if (state == AvcSlice::State::Ended)
            status = left ? kEndedWithin : kEndedAtLast;
        else if (left && slice_.column() == 0)
            at = tables(++row);
    }
    reg_[kRunStatus] = status;
    reg_[kRemaining] = left;
    reg_[kBits] += static_cast<std::uint32_t>(slice_.bits().position() - began);
    done();
}

AvcSlice::Tables VideoUnit::tables(unsigned row) {
    AvcSlice::Tables result;
    for (unsigned i = 0; i < AvcSlice::kTables; i++) {
        const std::uint32_t base = reg_[kTables + 2 * i], size = reg_[kTables + 2 * i + 1];
        std::uint8_t* at = size ? bus_.ram(base + row * size, size) : nullptr;
        if (!at)
            throw UnmappedOffset("a table of venezia's macroblock unit", base);
        result[i] = {at, at + size};
    }
    return result;
}

void VideoUnit::done() {
    reg_[kInterrupt] = 1;
    interrupt_(true);
}

}  // namespace vitaemu
