#include "hw/vip/vip_scanner.h"

#include "core/device.h"

#include <bit>
#include <stdexcept>

namespace vitaemu {

namespace {

constexpr std::uint32_t kCopy = 2, kFind = 5, kFindCopy = 7, kSearch = 0x30, kSearchCopy = 0x32, kFindEnd = 0x34;
constexpr std::uint32_t kStopped = 1, kZeros = 0x10, kPrefix = 0x20;
// Register 9011, as fw2 reads it: bits 0-4 the state (3: a prefix was found and the byte after it is
// awaited), bits 9 and up the zero bytes seen. fw1 clears both when it restarts past a find.
constexpr std::uint32_t kState = 0x1f, kZeroCount = 0x3e00;
constexpr std::uint32_t kStateNone = 0x10, kStateAwait = 3;
constexpr unsigned kZeroShift = 9;
constexpr std::uint32_t kCoreTakes = 4;  // the most bytes the core reads itself after a find

}  // namespace

VipScanner::VipScanner(std::span<std::uint8_t> window, std::function<void()> finished, std::uint32_t base)
    : window_(window), finished_(std::move(finished)), base_(base),
      mask_(static_cast<std::uint32_t>(window.size() - 1)) {
    if (window.size() < 8 || !std::has_single_bit(window.size()))
        throw std::invalid_argument("VipScanner: a window's size is a power of two");
}

void VipScanner::reset() {
    mode_ = read_ = end_ = write_ = stop_after_ = pattern_ = pattern_mask_ = status_ = config_ = 0;
    zeros_ = 0;
    prefix_ = found_ = false;
}

// A place after `place`: it wraps inside the window.
std::uint32_t VipScanner::next(std::uint32_t place) const {
    return (place & ~mask_) | ((place + 1) & mask_);
}

void VipScanner::see(std::uint8_t byte) {
    zeros_ = byte ? 0 : zeros_ < 2 ? zeros_ + 1 : 2;
}

// After a find the core reads the bytes that follow itself and moves the read place past them:
// they are part of what came before, so that 00 00 00 00 01 is still found and 00 00 00 01 01
// is one start code.
void VipScanner::catch_up() {
    if (!found_)
        return;
    const std::uint32_t taken = (read_ - stopped_) & mask_;
    if (taken == 0 || taken > kCoreTakes)
        return;
    for (std::uint32_t i = 0; i < taken; i++)
        see(at(stopped_ + i));
    stopped_ = read_;
}

void VipScanner::run() {
    const bool copy = mode_ == kCopy || mode_ == kSearchCopy || mode_ == kFindCopy;
    const bool find = mode_ == kFind || mode_ == kFindCopy;
    if (mode_ != kCopy && mode_ != kSearch && mode_ != kSearchCopy && !find && mode_ != kFindEnd)
        throw UnmappedOffset("VipScanner: mode", mode_);
    // Only fw2's use of these is known.
    if (find && (stop_after_ != 1 || pattern_mask_ != 0xff))
        throw UnmappedOffset("VipScanner: stop or mask", 0x9006);
    catch_up();
    found_ = false;
    status_ = kStopped;
    while ((read_ - end_) & mask_) {
        const std::uint8_t byte = at(read_);
        read_ = next(read_);
        if (copy) {
            at(write_) = byte;
            write_ = next(write_);
        }
        if (mode_ == kCopy)
            continue;
        if (prefix_ && find) {
            prefix_ = false;
            see(byte);
            status_ |= kPrefix;
            break;
        }
        const bool code = zeros_ == 2 && byte <= 1;
        see(byte);
        if (!code)
            continue;
        if (find) {
            prefix_ = byte == 1;
        } else {
            status_ |= byte ? kPrefix : kZeros;
            // fw2 then finds (mode 5) the byte after this prefix.
            if (mode_ == kFindEnd)
                prefix_ = byte == 1;
            break;
        }
    }
    found_ = status_ != kStopped;
    stopped_ = read_;
    if (finished_)
        finished_();
}

std::uint32_t VipScanner::read(unsigned reg) {
    switch (reg) {
    case 0x9000: return enable_;
    case 0x9001: return 0;
    case 0x9002: return mode_;
    case 0x9003: return read_;
    case 0x9004: return end_;
    case 0x9005: return write_;
    case 0x9006: return stop_after_;
    case 0x9007: return pattern_;
    case 0x9008: return pattern_mask_;
    case 0x9010: return status_;
    case 0x9011:
        catch_up();
        return config_ | zeros_ << kZeroShift | (prefix_ ? kStateAwait : kStateNone);
    default: throw UnmappedOffset("VipScanner", reg);
    }
}

void VipScanner::write(unsigned reg, std::uint32_t value) {
    switch (reg) {
    case 0x9000:
        if (value > 1)
            throw UnmappedOffset("VipScanner: enable", value);
        if (!value)
            reset();
        enable_ = value;
        break;
    case 0x9001:
        if (value != 1 || !enable_)
            throw UnmappedOffset("VipScanner: start", value);
        run();
        break;
    case 0x9002: mode_ = value; break;
    case 0x9003: read_ = value; break;
    case 0x9004: end_ = value; break;
    case 0x9005: write_ = value; break;
    case 0x9006: stop_after_ = value; break;
    case 0x9007: pattern_ = value; break;
    case 0x9008: pattern_mask_ = value; break;
    case 0x9011:
        config_ = value & ~(kState | kZeroCount);
        zeros_ = (value & kZeroCount) >> kZeroShift;
        prefix_ = (value & kState) == kStateAwait;
        if (zeros_ > 2 || (!prefix_ && (value & kState) != kStateNone && (value & kState) != 0))
            throw UnmappedOffset("VipScanner: match", value);
        found_ = false;
        break;
    default: throw UnmappedOffset("VipScanner", reg);
    }
}

}  // namespace vitaemu
