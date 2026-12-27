#include "hw/soc/ddrc.h"

namespace vitaemu {

namespace {
constexpr Addr kCommand = 0x8000;    // one register a channel, 8 apart
constexpr Addr kStatus = 0x8020;     // one nibble a channel
constexpr Addr kModeWrite = 0x8100;  // one word a channel, 8 apart
constexpr Addr kModeRead = 0x8120;

// Channel number for a register of a group of four spaced 8 apart, or -1.
int channel_of(Addr offset, Addr base) {
    if (offset < base || offset >= base + 0x20 || ((offset - base) & 7))
        return -1;
    return static_cast<int>((offset - base) / 8);
}
}  // namespace

Ddrc::Ddrc(std::uint8_t vendor, std::uint8_t type_density, const char* name)
    : name_(name), vendor_(vendor), type_density_(type_density) {}

void Ddrc::reset() {
    state_.fill(0);
    selected_.fill(0);
    for (auto& channel : written_)
        channel.clear();
    regs_.clear();
}

// The registers second_loader's tables write (sl/ddrc.c), and 0x80A8, which only SKBL
// writes, on the second controller. Each reads back what was written; nothing else exists.
bool Ddrc::is_storage(Addr o) {
    if (o & 3)
        return false;
    if (o == 0x0000)
        return true;
    if (o >= 0x20 && o <= 0x94)
        return (o & 0xF) == 0 || (o & 0xF) == 4;
    switch (o) {
    case 0x8030:
    case 0x8038:
    case 0x8040:
    case 0x8048:
    case 0x8050:
    case 0x8058:
    case 0x8060:
    case 0x8068:
    case 0x8070:
    case 0x8088:
    case 0x8090:
    case 0x8098:
    case 0x80A8:
    case 0x80B0:
    case 0x80C8:
    case 0x80E0:
    case 0x80E8:
    case 0x80F0:
    case 0x8140:
    case 0x8150:
    case 0x8158:
    case 0x8160:
    case 0x8168:
    case 0x8178:
    case 0x8180:
    case 0x81A0:
    case 0x81A8:
    case 0x81B0:
    case 0x81B8:
    case 0x8200:
    case 0x8208:
    case 0x8210:
    case 0x8218:
    case 0x8220:
    case 0x8228:
    case 0x8230:
    case 0x8238:
    case 0x8260:
    case 0x83B0:
    case 0x83B4: return true;
    default: return false;
    }
}

int Ddrc::mode_register(unsigned channel, std::uint8_t index) const {
    const auto& map = written_.at(channel);
    const auto it = map.find(index);
    return it == map.end() ? -1 : it->second;
}

std::uint32_t Ddrc::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (offset == kStatus)
        return state_[0] | (state_[1] << 4) | (state_[2] << 8) | (state_[3] << 12);
    if (const int ch = channel_of(offset, kModeRead); ch >= 0) {
        const std::uint8_t index = selected_[ch];
        std::uint8_t value = 0;
        switch (index) {
        case 5: value = vendor_; break;
        case 8: value = type_density_; break;
        default: throw UnmappedOffset(name(), offset);  // no other mode register is known to be read
        }
        return (std::uint32_t{value} << 8) | index;
    }
    if (!is_storage(offset))
        throw UnmappedOffset(name(), offset);
    const auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
}

void Ddrc::write(Addr offset, unsigned size, std::uint32_t value) {
    if (const int ch = channel_of(offset, kCommand); ch >= 0) {
        if (size != 1 && size != 4)  // second_loader writes a byte, SKBL a word
            throw UnmappedOffset(name(), offset);
        // Commands the loader gives and the state each leads to (sl/ddrc.c:303-365).
        switch (value) {
        case 1: state_[ch] = 1; break;
        case 2: state_[ch] = 2; break;
        case 4:
        case 5: state_[ch] = 4; break;  // 4: the kernel, before the console sleeps or restarts
        default: throw UnmappedOffset(name(), offset);
        }
        return;
    }
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (const int ch = channel_of(offset, kModeWrite); ch >= 0) {
        written_[ch][static_cast<std::uint8_t>(value)] = static_cast<std::uint8_t>(value >> 8);
        return;
    }
    if (const int ch = channel_of(offset, kModeRead); ch >= 0) {
        selected_[ch] = static_cast<std::uint8_t>(value);
        return;
    }
    if (!is_storage(offset))
        throw UnmappedOffset(name(), offset);
    regs_[offset] = value;
}

}  // namespace vitaemu
