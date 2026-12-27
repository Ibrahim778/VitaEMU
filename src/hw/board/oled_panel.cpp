#include "hw/board/oled_panel.h"

#include <cstdio>

namespace vitaemu {

namespace {

constexpr std::uint8_t kPowerMode = 0x0A, kSleepIn = 0x10, kSleepOut = 0x11, kOff = 0x28, kOn = 0x29, kIdentify = 0xA1;
// The AMS495QA01, by the wiki's page on the driver.
constexpr std::uint16_t kModel = 0x0805;

std::uint8_t reversed(std::uint32_t v) {
    v = (v & 0x55) << 1 | (v >> 1 & 0x55);
    v = (v & 0x33) << 2 | (v >> 2 & 0x33);
    return static_cast<std::uint8_t>(v << 4 | (v >> 4 & 0xF));
}

// Commands that set something about the picture: taken, and nothing comes of them.
bool sets_picture(std::uint8_t c) {
    switch (c) {
    case 0x13:
    case 0x26:
    case 0x36:
    case 0x3A:
    case 0xF0:
    case 0xF1: return true;
    default:
        return (c >= 0xB0 && c <= 0xB5) || (c >= 0xC0 && c <= 0xC3) || (c >= 0xC6 && c <= 0xC9) ||
               (c >= 0xD0 && c <= 0xD3) || (c >= 0xF3 && c <= 0xFA);
    }
}

}  // namespace

void OledPanel::power(bool on) {
    if (!on)
        awake_ = shown_ = false;
    powered_ = on;
}

void OledPanel::begin() {
    in_ = out_ = 0;
    bits_ = units_ = 0;
    answering_ = false;
}

// Both ways the lowest bit goes first, and the units are packed without a gap. What goes
// out beside a unit can only depend on the ones before it.
std::uint32_t OledPanel::exchange(std::uint32_t word) {
    std::uint32_t out = 0;
    for (unsigned i = 0; i < 16; i++) {
        if (bits_ == 0)
            out_ = powered_ && answering_ && units_ >= 1 ? std::uint32_t{reversed(answer(code_, units_ - 1))} << 1 : 0;
        out |= (out_ >> bits_ & 1) << i;
        in_ |= (word >> i & 1) << bits_;
        if (++bits_ == 9) {
            unit(in_);
            in_ = bits_ = 0;
        }
    }
    return out;
}

void OledPanel::unit(std::uint32_t bits) {
    const std::uint8_t byte = reversed(bits >> 1);
    // Zeroes fill the last word: a command of 0, which does nothing.
    if (bits & 1) {
        units_++;
    } else if (byte != 0) {
        command(byte);
    }
}

void OledPanel::command(std::uint8_t code) {
    if (!powered_)
        return;
    code_ = code;
    units_ = 0;
    answering_ = code == kPowerMode || code == kIdentify;
    switch (code) {
    case kPowerMode:
    case kIdentify: return;
    case kSleepIn: awake_ = false; return;
    case kSleepOut: awake_ = true; return;
    case kOff: shown_ = false; return;
    case kOn: shown_ = true; return;
    default: break;
    }
    if (sets_picture(code))
        return;
    char text[64];
    std::snprintf(text, sizeof text, "oled panel: command 0x%02x", code);
    diag_.stop("unknown panel command", text);
}

std::uint8_t OledPanel::answer(std::uint8_t code, unsigned at) const {
    if (code == kPowerMode)
        return static_cast<std::uint8_t>((awake_ ? 0x10 : 0) | 0x08 | (shown_ ? 0x04 : 0));
    static constexpr std::uint8_t kIdentity[5] = {0x00, 0x00, kModel & 0xFF, kModel >> 8, 0xFF};
    return at < sizeof kIdentity ? kIdentity[at] : 0;
}

}  // namespace vitaemu
