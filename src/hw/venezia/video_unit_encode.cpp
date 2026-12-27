// The macroblock unit in its encoder's mode: the firmware's CAVLC slices are written by it.
#include <algorithm>

#include "hw/venezia/video_unit.h"

namespace vitaemu {
namespace {
constexpr unsigned kMode = 0x04, kArgument = 0x08, kRunStatus = 0x0A, kRemaining = 0x0B, kBits = 0x0D, kRowLeft = 0x40,
                   kEnable = 0x80;
constexpr std::uint32_t kModeAvcEncode = 0xF'0100;
constexpr std::uint32_t kFinish = 5, kLoad = 6, kRun = 16, kEndSlice = 18;
constexpr std::uint32_t kOverflow = 16;
}  // namespace

bool VideoUnit::encodes() const { return reg_[kMode] == kModeAvcEncode; }

bool VideoUnit::encode_command(std::uint32_t value) {
    if (!reg_[kEnable])
        return false;
    if (value == kLoad) {
        encode_load(reg_[kArgument]);
    } else if (value == kRun) {
        encode_run(reg_[kArgument]);
    } else if (value == kEndSlice) {
        writer_.end();
    } else if (value == kFinish) {
        // The bits written since the program's own.
        reg_[kBits] = static_cast<std::uint32_t>(writer_.bytes() * 8) - started_with_;
    } else if (!(value & 0xFF) && value <= 0x600) {
        // The bits the program has of the first byte.
        started_with_ = (value >> 8) + 1;
        writer_.put(reg_[kArgument], started_with_);
    } else {
        return false;
    }
    done();
    return true;
}

// One descriptor: its flags, where the stream goes on and how much room there is.
void VideoUnit::encode_load(Addr descriptor) {
    std::uint32_t word[4] = {};
    for (unsigned i = 0; i < 4; i++) {
        if (!bus_.read(descriptor + 4 * i, 4, word[i]))
            throw UnmappedOffset("a descriptor of venezia's macroblock unit", descriptor);
    }
    out_at_ = word[2];
    out_size_ = word[3];
    std::uint8_t* room = bus_.ram(out_at_, out_size_);
    const std::uint8_t* before = bus_.ram(out_at_ - 2, 2);
    if (word[0] || word[1] || !room || !before)
        throw UnmappedOffset("a descriptor of venezia's macroblock unit", descriptor);
    writer_.load({room, out_size_}, before[0], before[1]);
    started_with_ = 0;
}

void VideoUnit::encode_run(std::uint32_t count) {
    unsigned column = 0;
    unsigned row = 0;
    const unsigned width = reg_[kRowLeft];
    AvcSlice::Tables at = {};
    for (std::uint32_t left = count; left > 0; left--) {
        if (column == 0) {
            for (unsigned i = 0; i <= AvcSlice::kCr; i++) {
                const std::uint32_t base = reg_[0x42 + 2 * i];
                const std::uint32_t size = reg_[0x43 + 2 * i];
                std::uint8_t* from = size ? bus_.ram(base + row * size, size) : nullptr;
                if (!from)
                    throw UnmappedOffset("a table of venezia's macroblock unit", base);
                at[i] = {from, from + size};
            }
        }
        if (!writer_.macroblock(at))
            throw UnmappedOffset("a macroblock venezia's unit is given to code", reg_[0x42]);
        if (++column == width) {
            column = 0;
            row++;
        }
    }
    reg_[kRunStatus] = writer_.overflowed() ? kOverflow : 0;
    reg_[kRemaining] = 0;
}

}  // namespace vitaemu
