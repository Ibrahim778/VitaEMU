#include "hw/board/hdmi_transmitter.h"

#include <algorithm>
#include <format>
#include <utility>

namespace vitaemu {

namespace {

constexpr Picoseconds kMillisecond = 1'000'000'000;
// docs/STANDINS.md, 234: the EDID's is measured, the others are not.
constexpr Picoseconds kSense = kMillisecond, kEdidTime = 70 * kMillisecond, kDdcTime = 10 * kMillisecond;
constexpr Picoseconds kAuthenticationTime = 100 * kMillisecond;  // with pretends_hdcp, after the receiver's number

// Registers of the main map.
constexpr std::uint8_t kPower = 0x41, kPlug = 0x42, kAvMute = 0x4B, kCecEnable = 0x92, kCecStatus = 0x93,
                       kEnable1 = 0x94, kEnable2 = 0x95, kStatus1 = 0x96, kStatus2 = 0x97, kPll = 0x9E, kOutputs = 0xA1,
                       kHdcp = 0xAF, kSegment = 0xC4, kDdc = 0xC8, kReread = 0xC9, kBlack = 0xD5, kCecAddress = 0xE1;
// Colours: how they are sent, the converter, and of the packet about the picture its first byte,
// the one with the range and the one with the number of the timing.
constexpr std::uint8_t kColours = 0x16, kConverter = 0x18, kPacketColours = 0x55, kPacketRange = 0x57,
                       kPacketTiming = 0x58;
constexpr std::uint8_t kPlugged = 0x40, kSensed = 0x20;                                                 // of kPlug
constexpr std::uint8_t kPlugChanged = 0x80, kSenseChanged = 0x40, kEdidReady = 0x04, kHdcpDone = 0x02;  // of kStatus1
constexpr std::uint8_t kDdcFailed = 0x80, kReceiverKnown = 0x40;                                        // of kStatus2
// With pretends_hdcp: the receiver's number, 20 bits of 40 as each has, and nobody's; and where it is said that all is
// well.
constexpr std::uint8_t kReceiver = 0xBF, kHdcpState = 0xB8, kEncrypted = 0x40, kAuthenticated = 0x04;
constexpr std::array<std::uint8_t, 5> kNobodysNumber = {0x0F, 0x0F, 0x0F, 0x0F, 0x0F};
constexpr std::uint8_t kHdcpOn = 0x80;
constexpr std::uint8_t kOutputsOff = 0x3C;
// And of the map for CEC and DSI.
constexpr std::uint8_t kHdmiOn = 0x03, kFormat = 0x25, kTest = 0x55;
// Messages over CEC: who to whom is the first byte, and how many there are.
constexpr std::uint8_t kMessage = 0x70, kMessageSize = 0x80, kTransmit = 0x81, kRetries = 0x82, kNotTaken = 0x84;
constexpr std::uint8_t kSent = 0x20, kNobody = 0x08;  // of kStatus2
constexpr std::uint8_t kToAll = 0x0F;
// CEC's own times: the start of a message, a byte with its two more bits, and the wait before it is sent again.
constexpr Picoseconds kCecStart = 4'500'000'000, kCecByte = 24 * kMillisecond, kCecAgain = 7'200'000'000;

const char* name_of(unsigned map) {
    switch (map) {
    case HdmiTransmitter::kMain: return "main";
    case HdmiTransmitter::kCec: return "CEC";
    case HdmiTransmitter::kEdid: return "EDID";
    default: return "packet";
    }
}

bool between(std::uint8_t v, unsigned first, unsigned last) { return v >= first && v <= last; }

// What holds what is written to it, and has no further effect here.
bool main_setting(std::uint8_t at) {
    return between(at, 0x01, 0x03) || between(at, 0x0A, 0x0D) || between(at, 0x15, 0x2F) || at == 0x3B || at == 0x3C ||
           at == 0x40 || at == kPower || at == 0x44 || between(at, 0x49, 0x4C) || between(at, 0x52, 0x7C) ||
           at == kCecEnable || at == kEnable1 || at == kEnable2 || at == 0x9A || at == kOutputs || at == kHdcp ||
           at == 0xBA || at == kSegment || at == 0xC7 || at == kReread || at == kBlack || at == 0xD6 || at == 0xDE ||
           at == kCecAddress || at == 0xE2 || at == 0xE4 || at == 0xE5 || at == 0xE7;
}

// Of the other side's HDCP, and of this chip's own: there is neither, and they are 0.
bool main_hdcp(std::uint8_t at) {
    return between(at, 0xB0, 0xB8) || between(at, 0xBE, 0xC3) || at == 0xCA || at == 0xCB;
}

bool cec_setting(std::uint8_t at) {
    return at == kHdmiOn || at == 0x05 || at == 0x07 || between(at, 0x10, 0x11) || between(at, 0x15, 0x17) ||
           at == 0x1C || at == 0x20 || at == 0x24 || between(at, kFormat, 0x37) || at == kTest || at == 0x57 ||
           between(at, 0x6B, 0x84) || between(at, 0xBA, 0xEE);
}

}  // namespace

// One of its addresses. The first byte after a start is where to write or read; it counts up.
struct HdmiTransmitter::Port : I2cDevice {
    Port(HdmiTransmitter& c, unsigned m) : chip(c), map(m) {}
    HdmiTransmitter& chip;
    const unsigned map;
    std::uint8_t at = 0;
    bool addressed = true;

    void start(bool read) override { addressed = read; }
    void write(std::uint8_t byte) override {
        if (!std::exchange(addressed, true)) {
            at = byte;
        } else {
            chip.write(map, at++, byte);
        }
    }
    std::uint8_t read() override { return chip.read(map, at++); }
};

HdmiTransmitter::~HdmiTransmitter() {
    for (std::uint64_t* event : {&sensing_, &reading_, &authenticating_, &sending_})
        forget(*event);
}

void HdmiTransmitter::attach(I2c& bus) {
    for (const unsigned map : {kMain, kCec, kPackets, kEdid})
        bus.attach(map, std::make_shared<Port>(*this, map));
}

void HdmiTransmitter::power_on() {
    main_ = cec_ = packets_ = edid_ = {};
    main_[0x00] = 0x14;  // the revision
    main_[kPower] = 0x50;
    main_[kEnable1] = 0xC0;
    main_[kHdcp] = 0x14;
    main_[kReread] = 0x03;
    main_[kCecAddress] = 0x78;
    cec_[0x00] = 0x75;
    cec_[0x01] = 0x33;
    cec_[0x02] = 0x03;
    cec_[kFormat] = 0x12;
}

void HdmiTransmitter::unknown(unsigned map, std::uint8_t at, const char* what, int value) {
    const std::string written = value < 0 ? "" : std::format(" written with 0x{:02x}", value);
    diag_.stop("unknown hdmi register",
               std::format("hdmi: {} map, register 0x{:02x}{}: {}", name_of(map), at, written, what));
}

void HdmiTransmitter::later(std::uint64_t& event, Picoseconds delay, std::function<void()> what) {
    forget(event);
    event = scheduler_.schedule(delay, [&event, what = std::move(what)] {
        event = 0;
        what();
    });
    if (on_alarm_set)
        on_alarm_set();
}

void HdmiTransmitter::forget(std::uint64_t& event) {
    if (event)
        scheduler_.cancel(std::exchange(event, 0));
}

void HdmiTransmitter::line() {
    const bool level = (main_[kStatus1] & main_[kEnable1]) || (main_[kStatus2] & main_[kEnable2]) ||
                       (main_[kCecStatus] & main_[kCecEnable]);
    if (level != std::exchange(level_, level) && on_interrupt)
        on_interrupt(level);
}

void HdmiTransmitter::raise(std::uint8_t at, std::uint8_t bits) {
    main_[at] |= bits;
    line();
}

void HdmiTransmitter::plug(const Edid& monitor) {
    if (monitor_)
        return;
    monitor_ = monitor;
    raise(kStatus1, kPlugChanged);
    sense();
}

void HdmiTransmitter::unplug() {
    if (!monitor_)
        return;
    monitor_.reset();
    main_[kPower] |= 0x40;  // it switches itself off
    raise(kStatus1, kPlugChanged);
    sense();
}

// The receiver's side is felt, and its EDID read, only while the chip has its power.
void HdmiTransmitter::sense() {
    if (monitor_ && powered()) {
        if (!sensed_ && !sensing_) {
            later(sensing_, kSense, [this] {
                sensed_ = true;
                raise(kStatus1, kSenseChanged);
            });
        }
        read_edid();
        return;
    }
    forget(sensing_);
    forget(reading_);
    forget_hdcp();
    edid_.fill(0);
    if (std::exchange(sensed_, false))
        raise(kStatus1, kSenseChanged);
}

void HdmiTransmitter::read_edid() {
    if (!monitor_ || !powered())
        return;
    forget(reading_);
    if (main_[kSegment] != 0)
        return;  // the monitor has the first 256 bytes only and does not answer
    later(reading_, kEdidTime, [this] {
        edid_ = *monitor_;
        raise(kStatus1, kEdidReady);
    });
}

// The monitor has no HDCP: nobody answers at that address of the cable's bus. Unless it is to be pretended.
void HdmiTransmitter::authenticate() {
    if (!monitor_ || !powered())
        return;
    later(authenticating_, kDdcTime, [this] {
        if (pretends_hdcp) {
            std::ranges::copy(kNobodysNumber, main_.begin() + kReceiver);
            raise(kStatus2, kReceiverKnown);
            later(authenticating_, kAuthenticationTime, [this] {
                main_[kHdcpState] = kEncrypted;
                main_[kDdc] = kAuthenticated;
                raise(kStatus1, kHdcpDone);
            });
            return;
        }
        main_[kDdc] = 0x42;  // an error on the bus; idle
        raise(kStatus2, kDdcFailed);
    });
}

void HdmiTransmitter::forget_hdcp() {
    forget(authenticating_);
    main_[kDdc] = main_[kHdcpState] = 0;
    std::fill_n(main_.begin() + kReceiver, kNobodysNumber.size(), std::uint8_t{0});
}

const char* HdmiTransmitter::dark() const {
    if (!monitor_)
        return "nothing is plugged in";
    if (!powered())
        return "the transmitter is off";
    if (!(cec_[kHdmiOn] & 0x80) || (main_[kOutputs] & kOutputsOff))
        return "the transmitter's outputs are off";
    if (!locked())
        return "no picture comes to the transmitter";
    if (main_[kAvMute] & 0x40)
        return "the transmitter says there is nothing to show yet";
    if (main_[kBlack] & 1)
        return "the transmitter sends black";
    return nullptr;
}

bool HdmiTransmitter::limited() const {
    const unsigned range = main_[kPacketRange] >> 2 & 3;
    return range == 1 || (range == 0 && (main_[kPacketTiming] & 0x7F) != 1);
}

// Bit 7 of the first byte has it on, and bits 5 and 6 double what comes out once or twice. For
// red, green and blue each three factors, 4096 is 1, and what is added, in steps of a sixteenth.
std::uint32_t HdmiColours::sent(std::uint32_t pixel) const {
    if (!(converter[0] & 0x80))
        return pixel;
    const unsigned doubled = converter[0] >> 5 & 3;
    const auto number = [&](unsigned n) {  // 13 bits with a sign
        const int v = (converter[2 * n] & 0x1F) << 8 | converter[2 * n + 1];
        return v & 0x1000 ? v - 0x2000 : v;
    };
    std::uint32_t out = pixel & 0xFF000000;
    for (unsigned to = 0; to < 3; to++) {
        int sum = number(4 * to + 3) * 256;
        for (unsigned from = 0; from < 3; from++)
            sum += number(4 * to + from) * static_cast<int>(pixel >> 8 * from & 0xFF);
        out |= static_cast<std::uint32_t>(std::clamp((sum * (1 << doubled) + 2048) >> 12, 0, 255)) << 8 * to;
    }
    return out;
}

void HdmiColours::show(std::span<std::uint32_t> pixels) const {
    const auto one = [&](std::uint32_t pixel) { return limited ? hdmi_full_range(sent(pixel)) : sent(pixel); };
    // The firmware's converter does not mix the colours: then each of the three has a table.
    bool apart = true;
    for (unsigned n = 0; n < 11 && converter[0] & 0x80; n++)
        apart = apart && (n % 4 == 3 || n % 5 == 0 || !((converter[2 * n] & 0x1F) | converter[2 * n + 1]));
    if (!apart) {
        for (std::uint32_t& pixel : pixels)
            pixel = one(pixel);
        return;
    }
    std::array<std::array<std::uint32_t, 256>, 3> table{};
    for (std::uint32_t v = 0; v < 256; v++) {
        const std::uint32_t grey = one(v * 0x01'0101);
        for (unsigned c = 0; c < 3; c++)
            table[c][v] = grey & 0xFFu << 8 * c;
    }
    for (std::uint32_t& pixel : pixels) {
        pixel =
            (pixel & 0xFF00'0000) | table[0][pixel & 0xFF] | table[1][pixel >> 8 & 0xFF] | table[2][pixel >> 16 & 0xFF];
    }
}

HdmiColours HdmiTransmitter::colours() const {
    HdmiColours c;
    std::copy_n(main_.begin() + kConverter, c.converter.size(), c.converter.begin());
    c.limited = limited();
    return c;
}

std::uint8_t HdmiTransmitter::read(unsigned map, std::uint8_t at) {
    if (map == kPackets)
        return packets_[at];
    if (map == kEdid)
        return edid_[at];
    if (map == kCec) {
        if (at > 0x02 && !cec_setting(at))
            unknown(map, at, "read");
        return cec_[at];
    }
    if (at == kPlug)
        return static_cast<std::uint8_t>((monitor_ ? kPlugged : 0) | (sensed_ ? kSensed : 0));
    if (at == kPll)
        return locked() ? 0x10 : 0;
    if (at != 0 && !main_setting(at) && !main_hdcp(at) && at != kCecStatus && at != kStatus1 && at != kStatus2 &&
        at != kDdc)
        unknown(map, at, "read");
    return main_[at];
}

void HdmiTransmitter::write(unsigned map, std::uint8_t at, std::uint8_t value) {
    if (map == kPackets) {
        packets_[at] = value;
    } else if (map == kEdid) {
        unknown(map, at, "the monitor's, not to be written", value);
    } else if (map == kCec) {
        write_cec(at, value);
    } else {
        write_main(at, value);
    }
}

void HdmiTransmitter::write_cec(std::uint8_t at, std::uint8_t value) {
    if (main_[kCecAddress] != kCec << 1) {
        unknown(kCec, at, "before the map has its address", value);
        return;
    }
    if (!cec_setting(at)) {
        unknown(kCec, at, "not one that is modelled", value);
        return;
    }
    if (at == kTest && (value & 0x80)) {
        unknown(kCec, at, "a test picture of its own", value);
        return;
    }
    cec_[at] = value;
    if (at == kTransmit) {
        forget(sending_);
        if (value & 1)
            send_message();
    }
}

// The monitor has no CEC: nobody takes a message that is for one address, and nobody minds one for all.
void HdmiTransmitter::send_message() {
    const bool to_all = (cec_[kMessage] & 0x0F) == kToAll;
    const unsigned retries = to_all ? 0 : cec_[kRetries] >> 4 & 7;
    const unsigned bytes = to_all ? std::max(cec_[kMessageSize] & 0x1F, 1) : 1;  // it ends at the first not taken
    later(sending_, (retries + 1) * (kCecStart + bytes * kCecByte) + retries * kCecAgain, [this, to_all, retries] {
        cec_[kTransmit] &= 0xFE;
        cec_[kNotTaken] = static_cast<std::uint8_t>(to_all ? 0 : retries + 1);
        raise(kStatus2, to_all ? kSent : kNobody);
    });
}

void HdmiTransmitter::write_main(std::uint8_t at, std::uint8_t value) {
    if (at == kStatus1 || at == kStatus2 || at == kCecStatus) {
        main_[at] &= static_cast<std::uint8_t>(~value);
        line();
        return;
    }
    if (!main_setting(at)) {
        unknown(kMain, at, "not one that is modelled", value);
        return;
    }
    if (at == kCecAddress && value != kCec << 1) {
        unknown(kMain, at, "another address for the CEC map", value);
        return;
    }
    if ((at == kColours && (value & 0x81)) || (at == kConverter && (value & 0x60) == 0x60) ||
        (at == kPacketColours && (value & 0x60))) {
        unknown(kMain, at, "colours that are not sent as they come", value);
        return;
    }
    const std::uint8_t was = std::exchange(main_[at], value);
    const std::uint8_t rose = value & static_cast<std::uint8_t>(~was);
    if (at == kCecEnable || at == kEnable1 || at == kEnable2) {
        line();
    } else if (at == kPower && ((was ^ value) & 0x40)) {
        sense();
    } else if ((at == kSegment && was != value) || (at == kReread && (rose & 0x10))) {
        read_edid();
    } else if (at == kHdcp) {
        main_[at] |= 0x04;  // always
        if (rose & kHdcpOn) {
            authenticate();
        } else if (!(value & kHdcpOn)) {
            forget_hdcp();
        }
    }
}

}  // namespace vitaemu
