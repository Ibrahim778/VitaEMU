#include "hw/usb/rtl8152.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <string>

namespace vitaemu {

namespace {

// The two spaces of registers: the network side's and, without the bit, the USB side's.
constexpr std::uint32_t kPla = 0x10000, kUsb = 0;

// Words of four bytes; a register's own address is often inside one.
constexpr std::uint32_t kIdr0 = kPla | 0xC000, kIdr4 = kPla | 0xC004, kRcr = kPla | 0xC010, kRms = kPla | 0xC014,
                        kWake = kPla | 0xC0B4, kMar0 = kPla | 0xCD00, kMar4 = kPla | 0xCD04, kPhy = kPla | 0xDE00,
                        kTcr = kPla | 0xE610, kCr = kPla | 0xE810, kLock = kPla | 0xE81C, kConfig = kPla | 0xE820,
                        kOob = kPla | 0xE84C, kMisc = kPla | 0xE858;
constexpr std::uint32_t kThresholds = kUsb | 0xD40C;
// The memory of each side's processor for a patch, and the word with the register that switches the patch on.
constexpr std::uint32_t kPatchBegins = 0xF800, kPatchOn = 0xFC24, kPatchEnds = 0xFC38;

// RCR: which frames are let in.
constexpr std::uint32_t kAnyone = 0x1, kMine = 0x2, kMulticast = 0x4, kBroadcast = 0x8;
// CR (0xE813): reset, receive, send.
constexpr std::uint32_t kReset = 0x10000000, kReceiveOn = 0x08000000, kSendOn = 0x04000000;
constexpr std::uint32_t kGated = 0x00080000;      // received frames are not given to the USB side
constexpr std::uint32_t kKeepsThem = 0x80000000;  // the chip has the frames for itself, to be woken by one
// PHY access: bit 31 is 1 while a write goes on, and 0 while a read does.
constexpr std::uint32_t kPhyFlag = 0x80000000;
constexpr std::uint16_t kPhyReset = 0x8000, kSpeed100 = 0x2000, kAutoNegotiate = 0x1000, kPowerDown = 0x800,
                        kRestart = 0x200, kDuplex = 0x100;

constexpr std::uint32_t kRevision = 0x4C100000,
                        kRevisionBits = 0x7CF00000;  // in TCR: the later of the two the driver knows

struct Register {
    std::uint32_t at = 0, reset = 0, writable = 0;
    std::uint32_t fixed = 0;  // of `writable`: may be written, and stays
};
// A bit that is not writable stops the run when it is set.
constexpr Register kRegisters[] = {
    {kIdr0, 0, 0},
    {kIdr4, 0, 0},
    {kRcr, 0, 0x0000000F},
    {kRms, 0x05F20000, 0xFFFF0000},  // the longest frame received, with its check sequence
    {kPla | 0xC0A0, 0, 0xFFFFFFFF},  // three thresholds of the receive queue
    {kPla | 0xC0A4, 0, 0xFFFFFFFF},
    {kPla | 0xC0A8, 0, 0xFFFFFFFF},
    {kWake, 0, 0x00010000},  // wake up at a magic packet
    {kPla | 0xC0B8, 0, 0},   // read together with its neighbour
    {kMar0, 0, 0xFFFFFFFF},
    {kMar4, 0, 0xFFFFFFFF},
    {kPhy, 0, 0x801FFFFF},
    {kTcr, kRevision, 0xFFFFFFFF, kRevisionBits},
    {kPla | 0xE614, 0, 0},           // read together with its neighbour
    {kPla | 0xE618, 0, 0xFFFFFFFF},  // threshold of the send queue
    {kCr, 0, kReset | kReceiveOn | kSendOn},
    {kLock, 0, 0x000000C0},  // opens the configuration for writing
    {kConfig, 0, 0x00FF0000},
    {kOob, 0, kKeepsThem},
    {kMisc, 0, kGated},
    {kUsb | 0xC2F8, 0, 0x000000FF},  // the low power mode of a sleep that a frame may end
    {kUsb | 0xD404, 0, 0x80001E11},  // bit 0x100000 would switch off several frames in a transfer
    {kUsb | 0xD408, 0, 0x00FF0000},  // threshold of what is sent
    {kThresholds, 0, 0xFFFFFFFF},
    {kUsb | 0xD428, 0, 0x0000FF00},  // low power
    {kUsb | 0xE434, 0, 0xFFFF00FF},  // low power
};

constexpr std::size_t kControlPacket = 64, kHighBulk = 512, kFullBulk = 64;  // a bulk packet at high and at full speed
constexpr std::size_t kQueueBytes = 16 * 1024;                               // of the receive queue; ours
constexpr std::size_t kReceiveHeader = 24, kSendHeader = 8;
constexpr std::size_t kThresholdUnit = 8;  // bytes
constexpr std::size_t kLongestAccess = 512;

// As a real one's are published (docs/STANDINS.md, 274).
const Bytes kDevice = {18, 1, 0x10, 0x02, 0, 0, 0, kControlPacket, 0xDA, 0x0B, 0x52, 0x81, 0x00, 0x20, 1, 2, 3, 2};
const Bytes kQualifier = {10, 6, 0x10, 0x02, 0, 0, 0, kControlPacket, 2, 0};
const Bytes kConfiguration = {9, 2, 39,   0, 1,    1,    0,    0xA0, 50,  // bus powered, may wake the host, 100 mA
                              9, 4, 0,    0, 3,    0xFF, 0xFF, 0x00, 0,   // one interface of the vendor's class
                              7, 5, 0x81, 2, 0x00, 0x02, 0,               // bulk IN
                              7, 5, 0x02, 2, 0x00, 0x02, 0,               // bulk OUT
                              7, 5, 0x83, 3, 2,    0,    8};              // interrupt IN
// The second one is a USB class device's (CDC Ethernet). It can be read, not chosen.
const Bytes kClassConfiguration = {9, 2, 80, 0,    2,    2,    0,    0xA0, 50,   9, 4, 0,    0,  1,    2,    6,
                                   0, 5, 5,  0x24, 0,    0x10, 0x01, 5,    0x24, 6, 0, 1,    13, 0x24, 15,   3,
                                   0, 0, 0,  0,    0xEA, 0x05, 0,    0,    0,    7, 5, 0x83, 3,  16,   0,    8,
                                   9, 4, 1,  0,    0,    10,   0,    0,    0,    9, 4, 1,    1,  2,    10,   0,
                                   0, 4, 7,  5,    0x81, 2,    0x00, 0x02, 0,    7, 5, 0x02, 2,  0x00, 0x02, 0};
const Bytes kCapabilities = {5, 15, 12, 0, 1, 7, 16, 2, 2, 0, 0, 0};

std::string hexed(std::uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof text, "0x%X", value);
    return text;
}
std::string named(std::uint32_t at) { return (at & kPla ? "PLA " : "USB ") + hexed(at & 0xFFFF); }

std::size_t aligned(std::size_t size, std::size_t to) { return (size + to - 1) / to * to; }

// The bits of a received frame's header that say whom it is for.
std::uint32_t address_bits(ByteSpan frame) {
    if (to_everyone(frame))
        return 0x40000;                  // broadcast
    return frame[0] & 1 ? 0x100000 : 0;  // multicast
}

}  // namespace

struct Rtl8152::State {
    // Everything that goes with the power.
    struct Chip {
        std::array<std::uint32_t, std::size(kRegisters)> registers{};
        std::array<std::uint32_t, (kPatchEnds - kPatchBegins) / 4> patch[2] = {};  // the USB side's, the network side's
        std::deque<Bytes> queue;  // received frames as they leave: header, frame, check sequence
        std::size_t queued = 0;
        Bytes transfer;  // the bulk IN transfer under way
        std::size_t sent = 0;
        bool busy = false, ends_empty = false;
        Bytes frames;  // bulk OUT: what has not been a whole frame yet
        std::size_t skip = 0;
        // The PHY.
        std::uint16_t control = kSpeed100 | kAutoNegotiate | kDuplex, advertise = 0x01E1, mask = 0;
        bool lost = false;  // the link status bit stays down until it has been read
        Chip() {
            for (std::size_t i = 0; i < registers.size(); i++)
                registers[i] = kRegisters[i].reset;
        }
    };
    // The control transfer under way.
    struct Control {
        enum class Stage { None, In, Out, Status } stage = Stage::None;
        Bytes data;  // IN: all of it; OUT: what has come
        std::size_t sent = 0, length = 0;
        unsigned at = 0, enables = 0;
    };

    Rtl8152& self;
    Diagnostics& diag;
    const Mac mac;
    bool powered = false, cable = false, was_reset = false;
    bool waiting_in = false;  // said Nak
    bool wakes = false;       // USB's remote wake-up feature
    bool full_speed = false;  // since the last bus reset
    unsigned configuration = 0;
    std::uint64_t dropped = 0;
    Chip chip;
    Control control;

    State(Rtl8152& s, const Mac& m, Diagnostics& d) : self(s), diag(d), mac(m) { chip = fresh(); }

    Chip fresh() const {
        Chip out;
        out.registers[index_of(kIdr0)] = rd32(mac, 0);
        out.registers[index_of(kIdr4)] = rd16(mac, 4);
        return out;
    }

    void stop(const std::string& why) { diag.stop("usb", "rtl8152: " + why); }
    void changed() {
        if (self.on_change)
            self.on_change();
    }

    static const Register* find(std::uint32_t at) {
        return std::ranges::find_if(kRegisters, [at](const Register& r) { return r.at == at; });
    }
    static std::size_t index_of(std::uint32_t at) { return static_cast<std::size_t>(find(at) - kRegisters); }
    std::uint32_t& reg(std::uint32_t at) { return chip.registers[index_of(at)]; }
    std::uint32_t reg(std::uint32_t at) const { return chip.registers[index_of(at)]; }

    // ---- The PHY

    // Someone is at the other end, and the two have agreed.
    bool wired() const { return powered && cable && !(chip.control & kPowerDown); }
    bool link() const { return wired() && self.agreed(); }
    void negotiate(bool anew) {
        if (wired() && chip.control & kAutoNegotiate) {
            self.negotiate(anew);
        } else {
            self.stop_negotiating();
        }
    }
    void link_changed(bool was) { chip.lost |= was && !link(); }

    std::uint16_t phy_read(unsigned number) {
        const bool up = link();
        const bool negotiating = (chip.control & kAutoNegotiate) != 0;
        switch (number) {
        case 0: return chip.control;
        case 1: {
            const std::uint16_t status = 0x7809 | (up && !chip.lost ? 0x4 : 0) | (up && negotiating ? 0x20 : 0);
            chip.lost = false;
            return status;
        }
        case 4: return chip.advertise;
        case 5: return up && negotiating ? 0x41E1 : 0;  // the other end can do everything
        case 29: return 0;                              // the driver reads it and throws it away
        case 30: return chip.mask;
        default: stop("read of PHY register " + std::to_string(number)); return 0;
        }
    }

    void phy_write(unsigned number, std::uint16_t value) {
        const bool was = link();
        switch (number) {
        case 0: {
            const unsigned before = chip.control;
            if (value & kPhyReset) {
                chip.control = kSpeed100 | kAutoNegotiate | kDuplex;
                chip.advertise = 0x01E1;
                chip.mask = 0;
            } else if (value & ~(kSpeed100 | kAutoNegotiate | kPowerDown | kRestart | kDuplex)) {
                stop("PHY basic control " + hexed(value));
                return;
            } else {
                chip.control = value & static_cast<std::uint16_t>(~kRestart);  // the bit clears itself at once
            }
            if (value & (kPhyReset | kRestart) || (before ^ value) & (kAutoNegotiate | kPowerDown))
                negotiate(true);
            link_changed(was);
            break;
        }
        case 4: chip.advertise = value; break;
        case 30: chip.mask = value; break;
        default: stop("write of PHY register " + std::to_string(number)); break;
        }
    }

    // ---- Registers

    std::uint32_t read_word(std::uint32_t at) {
        const std::uint32_t inside = at & 0xFFFF;
        if (inside >= kPatchBegins && inside < kPatchEnds)
            return chip.patch[at / kPla][(inside - kPatchBegins) / 4];
        if (find(at) != std::end(kRegisters))
            return reg(at);
        stop("read of register " + named(at));
        return 0;
    }

    // `enables`: a bit for each byte that is written.
    void write_word(std::uint32_t at, unsigned enables, std::uint32_t value) {
        std::uint32_t bytes = 0;
        for (unsigned i = 0; i < 4; i++)
            bytes |= enables >> i & 1 ? 0xFFu << (8 * i) : 0;
        const std::uint32_t inside = at & 0xFFFF;
        if (inside >= kPatchBegins && inside < kPatchEnds) {
            std::uint32_t& word = chip.patch[at / kPla][(inside - kPatchBegins) / 4];
            word = (word & ~bytes) | (value & bytes);
            // Its code is for the chip's own processor, which is not here (docs/STANDINS.md, 278).
            if (inside == kPatchOn && value & bytes & 0x80000000) {
                diag.event(Channel::Net, std::string("rtl8152: the patch of the ") + (at & kPla ? "network" : "USB") +
                                             " side is loaded");
            }
            return;
        }
        const Register* const r = find(at);
        if (r == std::end(kRegisters)) {
            stop("write of register " + named(at));
            return;
        }
        std::uint32_t& word = reg(at);
        const std::uint32_t next = (word & ~bytes) | (value & bytes);
        if (next & bytes & ~r->writable) {
            stop("register " + named(at) + ", bits " + hexed(next & bytes & ~r->writable));
            return;
        }
        word = (next & ~r->fixed) | (word & r->fixed);
        if (at == kPhy) {
            const unsigned number = word >> 16 & 0x1F;
            if (word & kPhyFlag) {
                phy_write(number, static_cast<std::uint16_t>(word));
                word &= ~kPhyFlag;
            } else {
                word = kPhyFlag | number << 16 | phy_read(number);
            }
        } else if (at == kCr && word & kReset) {
            // Both ways' queues, and receiving and sending are off; it is over at once.
            word = 0;
            chip.queue.clear();
            chip.queued = 0;
            chip.transfer.clear();
            chip.busy = false;
            chip.frames.clear();
            chip.skip = 0;
        }
        give();  // the gate may be open now
    }

    // Many words, the first and the last with enables of their own.
    void write(std::uint32_t at, unsigned enables, ByteSpan data) {
        const std::size_t words = data.size() / 4;
        const unsigned first = enables & 0xF;
        const unsigned last = enables >> 4;
        if (words == 1 && last && last != first) {
            stop("one word at " + named(at) + " with byte enables " + hexed(enables));
            return;
        }
        const auto enables_of = [&](std::size_t i) -> unsigned {
            if (!i)
                return first;
            return i + 1 == words ? last : 0xF;
        };
        for (std::size_t i = 0; i < words; i++)
            write_word(at + static_cast<std::uint32_t>(4 * i), enables_of(i), rd32(data, 4 * i));
    }

    // ---- Received frames

    bool wanted(ByteSpan frame) const {
        const std::uint32_t let_in = reg(kRcr);
        if (let_in & kAnyone)
            return true;
        if (to_everyone(frame))
            return let_in & kBroadcast;
        if (frame[0] & 1) {
            // The table's 64 bits lie with the high byte first.
            const unsigned index = multicast_index(frame.first(6));
            return let_in & kMulticast && reg(index & 32 ? kMar0 : kMar4) >> ((index & 31) ^ 24) & 1;
        }
        return let_in & kMine && std::equal(mac.begin(), mac.end(), frame.begin());
    }

    bool gives() const { return !chip.queue.empty() && !(reg(kMisc) & kGated); }
    void give() {
        if (waiting_in && gives()) {
            waiting_in = false;
            changed();
        }
    }

    void receive(ByteSpan wire) {
        if (!link() || !(reg(kCr) & kReceiveOn) || reg(kOob) & kKeepsThem)
            return;
        if (wire.size() < 14 || wire.size() > kLongestFrame) {
            stop("a frame of " + std::to_string(wire.size()) + " bytes from the wire");
            return;
        }
        if (!wanted(wire))
            return;
        Bytes frame(wire.begin(), wire.end());
        frame.resize(std::max(frame.size(), kShortestFrame));  // no shorter frame is ever on a wire
        const std::size_t length = frame.size() + 4;
        if (length > reg(kRms) >> 16)
            return;
        // Of the header's six words only the first is known: length, broadcast, multicast.
        Bytes block(kReceiveHeader + length);
        wr32(block, 0, static_cast<std::uint32_t>(length) | address_bits(frame));
        std::ranges::copy(frame, block.begin() + kReceiveHeader);
        wr32(block, kReceiveHeader + frame.size(), ~ethernet_crc(frame));
        const std::size_t room = aligned(block.size(), 8);
        if (chip.queued + room > kQueueBytes) {
            dropped++;
            return;
        }
        chip.queued += room;
        chip.queue.push_back(std::move(block));
        give();
    }

    std::size_t bulk_packet() const { return full_speed ? kFullBulk : kHighBulk; }

    // Frames until the transfer is as long as the driver set.
    void start_transfer() {
        const std::size_t enough = (reg(kThresholds) & 0xFFFF) * kThresholdUnit;
        chip.transfer.clear();
        do {
            chip.transfer.resize(aligned(chip.transfer.size(), 8));
            const Bytes& block = chip.queue.front();
            chip.transfer.insert(chip.transfer.end(), block.begin(), block.end());
            chip.queued -= aligned(block.size(), 8);
            chip.queue.pop_front();
        } while (!chip.queue.empty() && chip.transfer.size() < enough);
        chip.ends_empty = chip.transfer.size() % bulk_packet() == 0;
        chip.sent = 0;
        chip.busy = true;
    }

    Answer bulk_in(Bytes& packet) {
        if (!chip.busy) {
            if (!gives()) {
                waiting_in = true;
                return Answer::Nak;
            }
            start_transfer();
        }
        const std::size_t size = std::min(bulk_packet(), chip.transfer.size() - chip.sent);
        const auto from = chip.transfer.begin() + static_cast<std::ptrdiff_t>(chip.sent);
        packet.assign(from, from + static_cast<std::ptrdiff_t>(size));
        chip.sent += size;
        chip.busy = size == bulk_packet() && (chip.sent < chip.transfer.size() || chip.ends_empty);
        return Answer::Ack;
    }

    // ---- Frames to send

    // A header of two words, the frame, and nothing up to the next multiple of 4.
    void bulk_out(ByteSpan packet) {
        Bytes& in = chip.frames;
        const auto drop = [&in](std::size_t n) { in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(n)); };
        in.insert(in.end(), packet.begin(), packet.end());
        for (;;) {
            const std::size_t skipped = std::min(chip.skip, in.size());
            drop(skipped);
            chip.skip -= skipped;
            if (in.size() < kSendHeader)
                break;
            const std::uint32_t first = rd32(in, 0);
            const std::uint32_t second = rd32(in, 4);
            const std::size_t size = first & 0x3FFFFFFF;
            const std::size_t whole = kSendHeader + size;
            if (first >> 30 != 3) {
                stop("a frame in several pieces");
            } else if (second) {  // checksums, segments and VLAN tags made by the chip
                stop("a frame to send with options " + hexed(second));
            } else if (size < 14 || size > kLongestFrame) {
                stop("a frame of " + std::to_string(size) + " bytes to send");
            } else if (!(reg(kCr) & kSendOn)) {
                stop("a frame to send while sending is off");
            } else {
                if (in.size() < whole)
                    break;
                Bytes frame(in.begin() + kSendHeader, in.begin() + static_cast<std::ptrdiff_t>(whole));
                frame.resize(std::max(frame.size(), kShortestFrame));
                drop(whole);
                chip.skip = aligned(whole, 4) - whole;
                if (link() && self.on_send)
                    self.on_send(frame);
                continue;
            }
            in.clear();
            return;
        }
        if (packet.size() < bulk_packet()) {  // the transfer is over
            if (!in.empty())
                stop("a bulk OUT transfer that ends inside a frame");
            in.clear();
            chip.skip = 0;
        }
    }

    // ---- The control pipe

    Answer refuse(const std::string& why) {
        stop(why);
        control = {};
        return Answer::Stall;
    }
    Answer reply(Bytes data, std::size_t asked) {
        data.resize(std::min(data.size(), asked));
        control.data = std::move(data);
        control.length = asked;
        control.stage = Control::Stage::In;
        return Answer::Ack;
    }
    Answer done() {
        control.stage = Control::Stage::Status;
        return Answer::Ack;
    }

    Answer access(bool reads, unsigned at, unsigned index, unsigned length) {
        if (index & ~0x1FFu || at % 4 || !length || length % 4 || length > kLongestAccess || at + length > 0x10000) {
            return refuse("register access at " + hexed(at) + ", index " + hexed(index) + ", " +
                          std::to_string(length) + " bytes");
        }
        control.at = (index & 0x100 ? kPla : kUsb) | at;
        if (reads) {
            Bytes data(length);
            for (unsigned i = 0; i < length; i += 4)
                wr32(data, i, read_word(control.at + i));
            return reply(std::move(data), length);
        }
        control.enables = index & 0xFF;
        control.length = length;
        control.stage = Control::Stage::Out;
        return Answer::Ack;
    }

    // At full speed bulk packets are smaller, and an interval counts frames: 16 ms either way.
    Bytes at_this_speed(Bytes bytes) const {
        for (std::size_t at = 0; full_speed && at < bytes.size(); at += bytes[at]) {
            if (bytes[at + 1] == 5 && bytes[at + 3] == 2) {
                bytes[at + 4] = kFullBulk;
                bytes[at + 5] = 0;
            } else if (bytes[at + 1] == 5) {
                bytes[at + 6] = 16;
            }
        }
        return bytes;
    }

    Answer descriptor(unsigned value, unsigned length) {
        switch (value) {
        case 0x100: return reply(kDevice, length);
        case 0x200: return reply(at_this_speed(kConfiguration), length);
        case 0x201: return reply(at_this_speed(kClassConfiguration), length);
        case 0x300: return reply({4, 3, 0x09, 0x04}, length);  // the strings are English (United States)
        case 0x301: return reply(usb_string("Realtek"), length);
        case 0x302: return reply(usb_string("USB 10/100 LAN"), length);
        case 0x303: {
            char text[13];
            std::snprintf(text, sizeof text, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4],
                          mac[5]);
            return reply(usb_string(text), length);
        }
        case 0x304: return reply(usb_string("Ethernet Data"), length);
        case 0x305: return reply(usb_string("CDC Communications Control"), length);
        case 0x600: return reply(kQualifier, length);
        case 0xF00: return reply(kCapabilities, length);
        default: return refuse("no descriptor " + hexed(value));
        }
    }

    Answer setup(std::span<const std::uint8_t, 8> p) {
        const unsigned type = p[0];
        const unsigned request = p[1];
        const unsigned value = rd16(p, 2);
        const unsigned index = rd16(p, 4);
        const unsigned length = rd16(p, 6);
        control = {};
        if ((type == 0xC0 || type == 0x40) && request == 5)
            return access(type == 0xC0, value, index, length);
        if (type == 0x80 && request == 6)
            return descriptor(value, length);
        if (type == 0x00 && request == 5 && value < 128)
            return done();  // the link has one device: the address decides nothing
        if (type == 0x80 && request == 8)
            return reply({static_cast<std::uint8_t>(configuration)}, length);
        if (type == 0x00 && request == 9 && value <= 1) {
            configuration = value;
            return done();
        }
        if (type == 0x01 && request == 11 && value == 0 && index == 0 && configuration)
            return done();
        if (type == 0x00 && (request == 1 || request == 3) && value == 1) {
            wakes = request == 3;
            return done();
        }
        if (type >= 0x80 && type <= 0x82 && request == 0 && value == 0) {
            return reply({static_cast<std::uint8_t>(type == 0x80 && wakes ? 2 : 0), 0},
                         length);  // no endpoint is ever halted
        }
        if (type == 0x02 && request == 1 && value == 0)
            return done();
        return refuse("request " + hexed(type) + " " + hexed(request) + ", value " + hexed(value) + ", index " +
                      hexed(index));
    }

    Answer control_in(Bytes& packet) {
        if (control.stage == Control::Stage::Status) {
            control = {};
            return Answer::Ack;
        }
        if (control.stage != Control::Stage::In)
            return Answer::Stall;
        const std::size_t size = std::min(kControlPacket, control.data.size() - control.sent);
        const auto from = control.data.begin() + static_cast<std::ptrdiff_t>(control.sent);
        packet.assign(from, from + static_cast<std::ptrdiff_t>(size));
        control.sent += size;
        return Answer::Ack;
    }

    Answer control_out(ByteSpan packet) {
        if (control.stage == Control::Stage::In && packet.empty()) {  // the status of a read
            control = {};
            return Answer::Ack;
        }
        if (control.stage != Control::Stage::Out)
            return Answer::Stall;
        control.data.insert(control.data.end(), packet.begin(), packet.end());
        if (control.data.size() > control.length ||
            (packet.size() < kControlPacket && control.data.size() < control.length))
            return refuse("register write with " + std::to_string(control.data.size()) + " bytes of data");
        if (control.data.size() < control.length)
            return Answer::Ack;
        write(control.at, control.enables, control.data);
        return done();
    }

    // What belongs to USB. The chip's registers and queue live through a bus reset.
    void forget_host() {
        was_reset = waiting_in = wakes = full_speed = false;
        configuration = 0;
        control = {};
        chip.transfer.clear();
        chip.busy = false;
        chip.frames.clear();
        chip.skip = 0;
    }
};

Rtl8152::Rtl8152(const Mac& mac, Diagnostics& diag) : s_(std::make_unique<State>(*this, mac, diag)) {}
Rtl8152::~Rtl8152() = default;

void Rtl8152::set_powered(bool on) {
    State& s = *s_;
    if (on == s.powered)
        return;
    s.powered = on;
    s.dropped = 0;
    s.chip = s.fresh();
    s.negotiate(true);
    s.forget_host();
    s.changed();
}

void Rtl8152::set_cable(bool in) {
    const bool was = s_->link();
    if (in == s_->cable)
        return;
    s_->cable = in;
    s_->negotiate(false);
    s_->link_changed(was);
}

void Rtl8152::have_agreed() {}  // its driver asks

void Rtl8152::receive(ByteSpan frame) { s_->receive(frame); }
std::uint64_t Rtl8152::dropped() const { return s_->dropped; }
bool Rtl8152::pulled_up() const { return s_->powered; }
void Rtl8152::begin_bus_reset() { s_->forget_host(); }
bool Rtl8152::fall_back() { return s_->full_speed = true; }
void Rtl8152::end_bus_reset() { s_->was_reset = s_->powered; }

UsbLink::Answer Rtl8152::setup(std::span<const std::uint8_t, 8> packet) {
    return s_->was_reset ? s_->setup(packet) : Answer::Stall;
}

UsbLink::Answer Rtl8152::in(unsigned endpoint, Bytes& packet) {
    State& s = *s_;
    packet.clear();
    if (!s.was_reset)
        return Answer::Stall;
    if (endpoint == 0)
        return s.control_in(packet);
    if (!s.configuration || endpoint != 1) {  // nobody has asked for the interrupt pipe, 3, yet
        s.stop("IN on endpoint " + std::to_string(endpoint) + (s.configuration ? "" : " before a configuration"));
        return Answer::Stall;
    }
    return s.bulk_in(packet);
}

UsbLink::Answer Rtl8152::out(unsigned endpoint, ByteSpan packet) {
    State& s = *s_;
    if (!s.was_reset)
        return Answer::Stall;
    if (endpoint == 0)
        return s.control_out(packet);
    if (!s.configuration || endpoint != 2 || packet.size() > s.bulk_packet()) {
        s.stop("OUT of " + std::to_string(packet.size()) + " bytes on endpoint " + std::to_string(endpoint) +
               (s.configuration ? "" : " before a configuration"));
        return Answer::Stall;
    }
    s.bulk_out(packet);
    return Answer::Ack;
}

}  // namespace vitaemu
