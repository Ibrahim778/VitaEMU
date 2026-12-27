#include "hw/usb/lan9500.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <string>

namespace vitaemu {

namespace {

// Registers, behind vendor requests.
constexpr unsigned kIdRev = 0x00, kIntSts = 0x08, kRxCfg = 0x0C, kTxCfg = 0x10, kHwCfg = 0x14, kPmCtrl = 0x20,
                   kLedGpio = 0x24, kGpio = 0x28, kAfc = 0x2C, kE2pCmd = 0x30, kE2pData = 0x34, kBurstCap = 0x38,
                   kIntEpCtl = 0x68, kBulkInDelay = 0x6C, kMacCr = 0x100, kAddrH = 0x104, kAddrL = 0x108,
                   kHashH = 0x10C, kHashL = 0x110, kMiiAddr = 0x114, kMiiData = 0x118, kFlow = 0x11C, kVlan1 = 0x120,
                   kCoeCr = 0x130;
// HW_CFG
constexpr std::uint32_t kSoftReset = 0x1, kBurstCapOn = 0x2, kExternalPhy = 0x4, kLiteReset = 0x8, kManyFrames = 0x20,
                        kDataOffset = 0x600, kEmptyNak = 0x1000, kHwCfgBits = 0x17FF;
// INT_STS
constexpr std::uint32_t kDroppedFrame = 1u << 11, kPhyInterrupt = 1u << 15, kRxStopped = 1u << 16,
                        kTxStopped = 1u << 17;
// MAC_CR
constexpr std::uint32_t kReceiveOn = 0x4, kSendOn = 0x8, kNoBroadcast = 0x800, kHashPerfect = 0x2000,
                        kHashOnly = 0x8000, kPromiscuous = 0x40000, kAllMulticast = 0x80000, kFullDuplex = 0x100000,
                        kNoOwn = 0x800000, kReceiveAll = 0x80000000;
constexpr std::uint32_t kMacCrBits = kReceiveOn | kSendOn | kNoBroadcast | kHashPerfect | kHashOnly | kPromiscuous |
                                     kAllMulticast | kFullDuplex | kNoOwn | kReceiveAll;
// COE_CR: checksums of received and of sent frames; bit 1 picks a receive mode we have not got.
constexpr std::uint32_t kCheckReceived = 0x1, kCheckSent = 0x10000;
// PHY basic control, and the sources of the PHY's interrupt.
constexpr std::uint16_t kPhyReset = 0x8000, kSpeed100 = 0x2000, kAutoNegotiate = 0x1000, kPowerDown = 0x800,
                        kRestart = 0x200, kDuplex = 0x100;
constexpr std::uint16_t kEnergyOn = 0x80, kNegotiated = 0x40, kLinkDown = 0x10;

constexpr std::size_t kControlPacket = 64, kHighBulk = 512, kFullBulk = 64;  // a bulk packet at high and at full speed
constexpr std::size_t kQueueBytes = 20 * 1024;                               // of the receive queue; ours

// Strings, release number and power are ours to assume: no real adapter's have been read.
const Bytes kDevice = {18,   1,    0x00, 0x02, 0xFF, 0x00, 0xFF, kControlPacket, 0x24, 0x04, 0x00,
                       0x95, 0x00, 0x02, 1,    2,    0,    1};
const Bytes kQualifier = {10, 6, 0x00, 0x02, 0xFF, 0x00, 0xFF, kControlPacket, 1, 0};
const Bytes kConfiguration = {9, 2, 39,   0, 1,    1,    0,    0x80, 125,  // bus powered, 250 mA
                              9, 4, 0,    0, 3,    0xFF, 0x00, 0xFF, 0,    // one interface of the vendor's class
                              7, 5, 0x81, 2, 0x00, 0x02, 0,                // bulk IN
                              7, 5, 0x02, 2, 0x00, 0x02, 0,                // bulk OUT
                              7, 5, 0x83, 3, 16,   0,    4};               // interrupt IN

std::string hexed(std::uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof text, "0x%X", value);
    return text;
}

// The internet checksum's sum: big-endian words, carries added back, not inverted.
std::uint16_t ones_sum(ByteSpan data) {
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < data.size(); i++)
        sum += i & 1 ? data[i] : data[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<std::uint16_t>(sum);
}

std::size_t aligned(std::size_t size) { return (size + 3) & ~std::size_t{3}; }

// PHY register 31's speed field: the best of what was advertised.
unsigned speed_field(unsigned both) {
    if (both & 0x100)
        return 6;  // 100 Mbit/s, full duplex
    if (both & 0x80)
        return 2;  // 100 Mbit/s, half
    if (both & 0x40)
        return 5;  // 10 Mbit/s, full
    return both & 0x20 ? 1 : 0;
}

}  // namespace

struct Lan9500::State {
    // Everything a reset of the chip clears.
    struct Chip {
        std::uint32_t int_sts = 0, hw_cfg = 0, led_gpio = 0, gpio = 0, afc = 0, e2p_cmd = 0x200, burst_cap = 0,
                      int_ep_ctl = 0, bulk_in_delay = 0, mac_cr = 0, addr_h = 0, addr_l = 0, hash_h = 0, hash_l = 0,
                      mii_addr = 0, flow = 0, vlan1 = 0, coe_cr = 0;
        std::uint8_t e2p_data = 0;
        std::uint16_t mii_data = 0;
        bool sending_on = false;  // TX_CFG
        std::deque<Bytes> queue;  // received frames as they leave: status, padding, frame, check sequence, checksum
        std::size_t queued = 0;
        Bytes transfer;  // the bulk IN transfer under way
        std::size_t sent = 0;
        bool busy = false, ends_empty = false;
        Bytes commands;  // bulk OUT: what has not been a whole command yet
        std::size_t skip = 0;
    };
    struct Phy {
        std::uint16_t control = kSpeed100 | kAutoNegotiate | kDuplex, advertise = 0x01E1, source = 0, mask = 0;
        bool lost = false;  // the link status bit stays down until it has been read
    };
    // The control transfer under way.
    struct Control {
        enum class Stage { None, In, Out, Status } stage = Stage::None;
        Bytes data;  // IN: what is left to send
        unsigned reg = 0;
    };

    Lan9500& self;
    Diagnostics& diag;
    std::array<std::uint8_t, 512> eeprom{};
    bool powered = false, cable = false, was_reset = false;
    bool waiting_in = false, waiting_interrupt = false;  // said Nak
    bool full_speed = false;                             // since the last bus reset
    unsigned configuration = 0;
    std::uint64_t dropped = 0;
    Chip chip;
    Phy phy;
    Control control;

    State(Lan9500& s, const Mac& mac, Diagnostics& d) : self(s), diag(d) {
        eeprom.fill(0xFF);
        eeprom[0] = 0xA5;  // the mark of a programmed EEPROM
        std::ranges::copy(mac, eeprom.begin() + 1);
    }

    void stop(const std::string& why) { diag.stop("usb", "lan9500: " + why); }
    void changed() {
        if (self.on_change)
            self.on_change();
    }

    void raise(std::uint32_t bits) {
        chip.int_sts |= bits;
        if (waiting_interrupt && (chip.int_sts & chip.int_ep_ctl)) {
            waiting_interrupt = false;
            changed();
        }
    }

    void reset_chip() {
        chip = {};
        chip.addr_l = rd32(eeprom, 1);
        chip.addr_h = rd16(eeprom, 5);
        waiting_in = waiting_interrupt = false;
    }

    // Someone is at the other end, and the two have agreed.
    bool wired() const { return powered && cable && !(phy.control & kPowerDown); }
    bool link() const { return wired() && self.agreed(); }
    void negotiate(bool anew) {
        if (wired() && phy.control & kAutoNegotiate) {
            self.negotiate(anew);
        } else {
            self.stop_negotiating();
        }
    }

    void phy_event(std::uint16_t sources) {
        phy.source |= sources;
        if (phy.source & phy.mask)
            raise(kPhyInterrupt);
    }
    void link_changed(bool was) {
        if (link() == was)
            return;
        if (was) {
            phy.lost = true;
            phy_event(kLinkDown);
        } else if (phy.control & kAutoNegotiate) {
            phy_event(kEnergyOn | kNegotiated);
        } else {
            phy_event(kEnergyOn);
        }
    }
    void reset_phy() {
        phy = {};
        negotiate(true);
        if (link())
            phy_event(kEnergyOn | kNegotiated);
    }

    std::uint16_t phy_read(unsigned reg) {
        const bool up = link();
        const bool negotiating = (phy.control & kAutoNegotiate) != 0;
        switch (reg) {
        case 0: return phy.control;
        case 1: {
            const std::uint16_t status = 0x7809 | (up && !phy.lost ? 0x4 : 0) | (up && negotiating ? 0x20 : 0);
            phy.lost = false;
            return status;
        }
        case 4: return phy.advertise;
        case 5: return up && negotiating ? 0x41E1 : 0;  // the other end can do everything
        case 29: {
            const std::uint16_t source = phy.source;
            phy.source = 0;
            return source;
        }
        case 30: return phy.mask;
        case 31: {  // bits 4:2: the speed in use; bit 12: negotiation done
            if (!up)
                return 0;
            if (!negotiating) {
                return static_cast<std::uint16_t>((phy.control & kSpeed100 ? 2 : 1) << 2 |
                                                  (phy.control & kDuplex ? 0x10 : 0));
            }
            return static_cast<std::uint16_t>(0x1000 | speed_field(phy.advertise) << 2);
        }
        default: stop("read of PHY register " + std::to_string(reg)); return 0;
        }
    }

    void phy_write(unsigned reg, std::uint16_t value) {
        switch (reg) {
        case 0: {
            if (value & kPhyReset) {
                reset_phy();
                return;
            }
            if (value & ~(kSpeed100 | kAutoNegotiate | kPowerDown | kRestart | kDuplex)) {
                stop("PHY basic control " + hexed(value));
                return;
            }
            const bool was = link();
            const unsigned before = phy.control;
            phy.control = value & static_cast<std::uint16_t>(~kRestart);  // the bit clears itself at once
            if (value & kRestart || (before ^ value) & (kAutoNegotiate | kPowerDown))
                negotiate(true);
            link_changed(was);
            if (link() && (value & kRestart))
                phy_event(kNegotiated);
            break;
        }
        case 4: phy.advertise = value; break;
        case 30: phy.mask = value; break;
        default: stop("write of PHY register " + std::to_string(reg)); break;
        }
    }

    // Writing the address register starts the access, with or without the busy bit: the console's driver never sets it.
    void mii(std::uint32_t value) {
        chip.mii_addr = value & ~1u;
        if (value & ~0xFFC3u) {
            stop("MII address " + hexed(value));
            return;
        }
        if ((value >> 11 & 0x1F) != 1) {
            stop("access to a PHY at address " + std::to_string(value >> 11 & 0x1F));
            return;
        }
        const unsigned reg = value >> 6 & 0x1F;
        if (value & 2) {
            phy_write(reg, chip.mii_data);
        } else {
            chip.mii_data = phy_read(reg);
        }
    }

    void eeprom_command(std::uint32_t value) {
        if (!(value & 0x80000000))
            return;  // only the timeout bit is cleared by writing, and there is never a timeout
        const unsigned command = value >> 28 & 7;
        chip.e2p_cmd = (value & 0x700001FF) | 0x200;
        if (command == 0) {
            chip.e2p_data = eeprom[value & 0x1FF];
        } else if (command != 7) {  // reload: it is loaded already
            stop("EEPROM command " + std::to_string(command));
        }
    }

    std::uint32_t read_register(unsigned reg) {
        switch (reg) {
        case kIdRev: return 0x95000000;
        case kIntSts: return chip.int_sts;
        case kRxCfg: return 0;  // the flush is over
        case kTxCfg: return chip.sending_on ? 0x4 : 0;
        case kHwCfg: return chip.hw_cfg;
        case kPmCtrl: return 0x80;  // ready
        case kLedGpio: return chip.led_gpio;
        case kGpio: return chip.gpio;
        case kAfc: return chip.afc;
        case kE2pCmd: return chip.e2p_cmd;
        case kE2pData: return chip.e2p_data;
        case kBurstCap: return chip.burst_cap;
        case kIntEpCtl: return chip.int_ep_ctl;
        case kBulkInDelay: return chip.bulk_in_delay;
        case kMacCr: return chip.mac_cr;
        case kAddrH: return chip.addr_h;
        case kAddrL: return chip.addr_l;
        case kHashH: return chip.hash_h;
        case kHashL: return chip.hash_l;
        case kMiiAddr: return chip.mii_addr;
        case kMiiData: return chip.mii_data;
        case kFlow: return chip.flow;
        case kVlan1: return chip.vlan1;
        case kCoeCr: return chip.coe_cr;
        default: stop("read of register " + hexed(reg)); return 0;
        }
    }

    void write_register(unsigned reg, std::uint32_t value) {
        const auto allow = [&](std::uint32_t bits, const char* name) {
            if (value & ~bits)
                stop(std::string(name) + " bits " + hexed(value & ~bits));
        };
        switch (reg) {
        case kIntSts: chip.int_sts &= ~value; break;
        case kRxCfg:
            allow(0x1, "RX_CFG");
            if (value & 1) {
                chip.queue.clear();
                chip.queued = 0;
                chip.transfer.clear();
                chip.busy = false;
            }
            break;
        case kTxCfg:
            allow(0x7, "TX_CFG");
            if (value & 1) {
                chip.commands.clear();
                chip.skip = 0;
            }
            if (value & 2) {
                chip.sending_on = false;
                raise(kTxStopped);
            }
            if (value & 4)
                chip.sending_on = true;
            break;
        case kHwCfg:
            allow(kHwCfgBits, "HW_CFG");
            if (value & kExternalPhy)
                stop("an external PHY");
            if (value & (kLiteReset | kSoftReset)) {
                reset_chip();
                if (value & kSoftReset)
                    reset_phy();
            }
            chip.hw_cfg = value & ~(kLiteReset | kSoftReset);
            break;
        case kPmCtrl:  // ready and the two wake status bits may be written back; wake-up and suspend are not modelled
            allow(0x93, "PM_CTRL");
            if (value & 0x10)
                reset_phy();
            break;
        case kLedGpio: chip.led_gpio = value; break;
        case kGpio: chip.gpio = value; break;
        case kAfc: chip.afc = value; break;
        case kE2pCmd: eeprom_command(value); break;
        case kE2pData: chip.e2p_data = static_cast<std::uint8_t>(value); break;
        case kBurstCap: chip.burst_cap = value; break;
        case kIntEpCtl: chip.int_ep_ctl = value; break;
        case kBulkInDelay: chip.bulk_in_delay = value; break;
        case kMacCr:
            allow(kMacCrBits, "MAC_CR");
            if ((chip.mac_cr & kReceiveOn) && !(value & kReceiveOn))
                raise(kRxStopped);
            chip.mac_cr = value;
            break;
        case kAddrH: chip.addr_h = value & 0xFFFF; break;
        case kAddrL: chip.addr_l = value; break;
        case kHashH: chip.hash_h = value; break;
        case kHashL: chip.hash_l = value; break;
        case kMiiAddr: mii(value); break;
        case kMiiData: chip.mii_data = static_cast<std::uint16_t>(value); break;
        case kFlow: chip.flow = value; break;
        case kVlan1: chip.vlan1 = value; break;
        case kCoeCr:
            allow(kCheckReceived | kCheckSent, "COE_CR");
            chip.coe_cr = value;
            break;
        default: stop("write of register " + hexed(reg)); break;
        }
    }

    bool hashed(ByteSpan destination) const {
        const unsigned index = multicast_index(destination);
        return ((index & 32 ? chip.hash_h : chip.hash_l) >> (index & 31)) & 1;
    }
    // The address filter.
    bool wanted(ByteSpan frame) const {
        const ByteSpan destination = frame.first(6);
        if (to_everyone(destination))
            return !(chip.mac_cr & kNoBroadcast);
        if (destination[0] & 1)
            return (chip.mac_cr & kAllMulticast) || ((chip.mac_cr & (kHashPerfect | kHashOnly)) && hashed(destination));
        if (chip.mac_cr & kHashOnly)
            return hashed(destination);
        return rd32(destination, 0) == chip.addr_l && rd16(destination, 4) == chip.addr_h;
    }

    void receive(ByteSpan wire) {
        if (!link() || !(chip.mac_cr & kReceiveOn))
            return;
        if (wire.size() < 14 || wire.size() > kLongestFrame) {
            stop("a frame of " + std::to_string(wire.size()) + " bytes from the wire");
            return;
        }
        const bool passes = wanted(wire);
        if (!passes && !(chip.mac_cr & (kPromiscuous | kReceiveAll)))
            return;
        Bytes frame(wire.begin(), wire.end());
        frame.resize(std::max(frame.size(), kShortestFrame));  // no shorter frame is ever on a wire

        const bool checked = chip.coe_cr & kCheckReceived;
        const std::size_t offset = (chip.hw_cfg & kDataOffset) >> 9;
        const std::size_t length = frame.size() + 4 + (checked ? 2 : 0);
        std::uint32_t status = static_cast<std::uint32_t>(length) << 16;
        status |= passes || (chip.mac_cr & kPromiscuous) ? 0 : 1u << 30;  // only "receive all" reports a failure
        if (to_everyone(frame)) {
            status |= 1u << 13;
        } else if (frame[0] & 1) {
            status |= 1u << 10;
        }
        status |= (frame[12] << 8 | frame[13]) >= 0x600 ? 1u << 5 : 0;

        Bytes block(4 + offset + length);
        wr32(block, 0, status);
        std::ranges::copy(frame, block.begin() + static_cast<std::ptrdiff_t>(4 + offset));
        wr32(block, 4 + offset + frame.size(), ~ethernet_crc(frame));
        if (checked) {
            const std::uint16_t sum = ones_sum(ByteSpan(frame).subspan(14));
            block[block.size() - 2] = static_cast<std::uint8_t>(sum >> 8);
            block[block.size() - 1] = static_cast<std::uint8_t>(sum);
        }
        if (chip.queued + aligned(block.size()) > kQueueBytes) {
            dropped++;
            raise(kDroppedFrame);
            return;
        }
        chip.queued += aligned(block.size());
        chip.queue.push_back(std::move(block));
        if (waiting_in) {
            waiting_in = false;
            changed();
        }
    }

    std::size_t bulk_packet() const { return full_speed ? kFullBulk : kHighBulk; }
    // The interrupt endpoint's interval counts microframes in powers of two at high speed, else frames.
    Bytes configuration_descriptor() const {
        Bytes out = kConfiguration;
        if (full_speed) {
            for (const std::size_t endpoint : {18, 25}) {
                out[endpoint + 4] = kFullBulk;
                out[endpoint + 5] = 0;
            }
            out[38] = 1;
        }
        return out;
    }

    // As many frames as one bulk IN transfer may hold. The cap counts packets.
    void start_transfer() {
        const bool capped = chip.hw_cfg & kBurstCapOn;
        const std::size_t cap = std::size_t{chip.burst_cap} * bulk_packet();
        chip.transfer.clear();
        do {
            chip.transfer.resize(aligned(chip.transfer.size()));
            const Bytes& block = chip.queue.front();
            chip.transfer.insert(chip.transfer.end(), block.begin(), block.end());
            chip.queued -= aligned(block.size());
            chip.queue.pop_front();
        } while ((chip.hw_cfg & kManyFrames) && !chip.queue.empty() &&
                 (!capped || aligned(chip.transfer.size()) + chip.queue.front().size() <= cap));
        // A transfer that fills the burst needs nothing behind it to be over.
        chip.ends_empty = chip.transfer.size() % bulk_packet() == 0 && !(capped && chip.transfer.size() == cap);
        chip.sent = 0;
        chip.busy = true;
    }

    Answer bulk_in(Bytes& packet) {
        if (!chip.busy) {
            if (chip.queue.empty()) {
                if (!(chip.hw_cfg & kEmptyNak))
                    return Answer::Ack;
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

    // The frame of one send command: `b` is its second word, `data` what follows. False if the run stops.
    bool send(std::uint32_t b, ByteSpan data) {
        const auto no = [this](const std::string& why) {
            stop(why);
            return false;
        };
        if (!(chip.mac_cr & kSendOn) || !chip.sending_on)
            return no("a frame to send while sending is off");
        const bool sum = b & 0x4000;
        std::uint32_t where = 0;
        if (sum) {
            if (!(chip.coe_cr & kCheckSent))
                return no("a checksum asked for while COE_CR has it off");
            if (data.size() < 4)
                return no("a send command too short for its checksum words");
            where = rd32(data, 0);
            data = data.subspan(4);
        }
        if (data.size() < 14 || data.size() > kLongestFrame)
            return no("a frame of " + std::to_string(data.size()) + " bytes to send");
        Bytes frame(data.begin(), data.end());
        if (sum) {
            const std::size_t start = where & 0xFFFF;
            const std::size_t at = where >> 16;
            if (start >= frame.size() || at + 2 > frame.size())
                return no("checksum offsets outside the frame");
            const auto value = static_cast<std::uint16_t>(~ones_sum(ByteSpan(frame).subspan(start)));
            frame[at] = static_cast<std::uint8_t>(value >> 8);
            frame[at + 1] = static_cast<std::uint8_t>(value);
        }
        if (!(b & 0x1000))  // padding is not switched off
            frame.resize(std::max(frame.size(), kShortestFrame));
        if (link() && self.on_send)
            self.on_send(frame);
        return true;
    }

    void bulk_out(ByteSpan packet) {
        Bytes& in = chip.commands;
        const auto drop = [&in](std::size_t n) { in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(n)); };
        in.insert(in.end(), packet.begin(), packet.end());
        for (;;) {
            const std::size_t skipped = std::min(chip.skip, in.size());
            drop(skipped);
            chip.skip -= skipped;
            if (in.size() < 8)
                break;
            const std::uint32_t a = rd32(in, 0);
            const std::uint32_t b = rd32(in, 4);
            // A: data offset, first and last piece, size. B: checksum, check sequence, padding, length.
            if ((a & ~0x001F37FFu) || (b & ~0x57FFu)) {
                stop("send command words " + hexed(a) + " " + hexed(b));
            } else if ((a & 0x3000) != 0x3000) {
                stop("a frame in several buffers");
            } else if ((a & 0x7FF) != (b & 0x7FF)) {
                stop("a send command whose two lengths differ");
            } else {
                const std::size_t offset = a >> 16 & 0x1F;
                const std::size_t size = a & 0x7FF;
                const std::size_t whole = 8 + offset + size;
                if (in.size() < whole)
                    break;
                if (send(b, ByteSpan(in).subspan(8 + offset, size))) {
                    drop(whole);
                    chip.skip = aligned(whole) - whole;  // the next command is at a multiple of 4
                    continue;
                }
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

    Answer refuse(const std::string& why) {
        stop(why);
        control = {};
        return Answer::Stall;
    }

    Answer reply(Bytes data, std::size_t asked) {
        data.resize(std::min(data.size(), asked));
        control.data = std::move(data);
        control.stage = Control::Stage::In;
        return Answer::Ack;
    }
    Answer done() {
        control.stage = Control::Stage::Status;
        return Answer::Ack;
    }

    Answer setup(std::span<const std::uint8_t, 8> p) {
        const unsigned type = p[0];
        const unsigned request = p[1];
        const unsigned value = rd16(p, 2);
        const unsigned index = rd16(p, 4);
        const unsigned length = rd16(p, 6);
        control = {};
        if ((type == 0xC0 && request == 0xA1) || (type == 0x40 && request == 0xA0)) {
            if (value || length != 4)
                return refuse("register access of " + std::to_string(length) + " bytes, value " + hexed(value));
            if (type == 0xC0) {
                Bytes data(4);
                wr32(data, 0, read_register(index));
                return reply(std::move(data), length);
            }
            control.reg = index;
            control.stage = Control::Stage::Out;
            return Answer::Ack;
        }
        if (type == 0x80 && request == 6) {
            if (value == 0x100)
                return reply(kDevice, length);
            if (value == 0x200)
                return reply(configuration_descriptor(), length);
            if (value == 0x300)
                return reply({4, 3, 0x09, 0x04}, length);  // the strings are English (United States)
            if (value == 0x301)
                return reply(usb_string("SMSC"), length);
            if (value == 0x302)
                return reply(usb_string("LAN9500"), length);
            if (value == 0x600)
                return reply(kQualifier, length);
        } else if ((type == 0x00 && request == 5 && value < 128) ||
                   (type == 0x01 && request == 11 && value == 0 && index == 0 && configuration) ||
                   (type == 0x02 && request == 1 && value == 0)) {
            return done();  // the link has one device: an address decides nothing
        } else if (type == 0x80 && request == 8) {
            return reply({static_cast<std::uint8_t>(configuration)}, length);
        } else if (type == 0x00 && request == 9 && value <= 1) {
            configuration = value;
            return done();
        } else if (type >= 0x80 && type <= 0x82 && request == 0 && value == 0) {
            return reply({0, 0}, length);  // bus powered, and no endpoint is ever halted
        }
        return refuse("request " + hexed(type) + " " + hexed(request) + ", value " + hexed(value) + ", index " +
                      hexed(index));
    }
};

Lan9500::Lan9500(const Mac& mac, Diagnostics& diag) : s_(std::make_unique<State>(*this, mac, diag)) {}
Lan9500::~Lan9500() = default;

void Lan9500::set_powered(bool on) {
    State& s = *s_;
    if (on == s.powered)
        return;
    s.powered = on;
    s.was_reset = s.full_speed = false;
    s.configuration = 0;
    s.control = {};
    s.dropped = 0;
    s.reset_chip();
    s.reset_phy();
    s.changed();
}

void Lan9500::set_cable(bool in) {
    const bool was = s_->link();
    if (in == s_->cable)
        return;
    s_->cable = in;
    s_->negotiate(false);
    s_->link_changed(was);
}

void Lan9500::have_agreed() { s_->link_changed(false); }

void Lan9500::receive(ByteSpan frame) { s_->receive(frame); }
std::uint64_t Lan9500::dropped() const { return s_->dropped; }
bool Lan9500::pulled_up() const { return s_->powered; }

// The chip's registers live through a bus reset; what belongs to USB does not.
void Lan9500::begin_bus_reset() {
    State& s = *s_;
    s.was_reset = s.full_speed = false;
    s.configuration = 0;
    s.control = {};
    s.chip.transfer.clear();
    s.chip.busy = false;
    s.chip.commands.clear();
    s.chip.skip = 0;
    s.waiting_in = s.waiting_interrupt = false;
}

bool Lan9500::fall_back() { return s_->full_speed = true; }

void Lan9500::end_bus_reset() { s_->was_reset = s_->powered; }

UsbLink::Answer Lan9500::setup(std::span<const std::uint8_t, 8> packet) {
    return s_->was_reset ? s_->setup(packet) : Answer::Stall;
}

UsbLink::Answer Lan9500::in(unsigned endpoint, Bytes& packet) {
    State& s = *s_;
    packet.clear();
    if (!s.was_reset)
        return Answer::Stall;
    if (endpoint == 0) {
        using Stage = State::Control::Stage;
        State::Control& c = s.control;
        if (c.stage == Stage::Status) {
            c = {};
            return Answer::Ack;
        }
        if (c.stage != Stage::In)
            return Answer::Stall;
        packet = std::move(c.data);  // every reply fits one packet
        c.data.clear();
        return Answer::Ack;
    }
    if (!s.configuration || (endpoint != 1 && endpoint != 3)) {
        s.stop("IN on endpoint " + std::to_string(endpoint) + (s.configuration ? "" : " before a configuration"));
        return Answer::Stall;
    }
    if (endpoint == 1)
        return s.bulk_in(packet);
    if (!(s.chip.int_sts & s.chip.int_ep_ctl)) {
        s.waiting_interrupt = true;
        return Answer::Nak;
    }
    packet.resize(4);
    wr32(packet, 0, s.chip.int_sts);
    return Answer::Ack;
}

UsbLink::Answer Lan9500::out(unsigned endpoint, ByteSpan packet) {
    State& s = *s_;
    if (!s.was_reset)
        return Answer::Stall;
    if (endpoint == 0) {
        using Stage = State::Control::Stage;
        State::Control& c = s.control;
        if (c.stage == Stage::In && packet.empty()) {  // the status of a read
            c = {};
            return Answer::Ack;
        }
        if (c.stage != Stage::Out)
            return Answer::Stall;
        if (packet.size() != 4)
            return s.refuse("register write with " + std::to_string(packet.size()) + " bytes of data");
        s.write_register(c.reg, rd32(packet, 0));
        return s.done();
    }
    if (!s.configuration || endpoint != 2 || packet.size() > s.bulk_packet()) {
        s.stop("OUT of " + std::to_string(packet.size()) + " bytes on endpoint " + std::to_string(endpoint) +
               (s.configuration ? "" : " before a configuration"));
        return Answer::Stall;
    }
    s.bulk_out(packet);
    return Answer::Ack;
}

}  // namespace vitaemu
