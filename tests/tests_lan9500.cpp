// The USB Ethernet adapter, driven as a host would: SETUP, data and status packets, and the two bulk pipes.
#include <algorithm>
#include <numeric>
#include <vector>

#include "hw/usb/lan9500.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

using Answer = UsbLink::Answer;

const Lan9500::Mac kMac = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

constexpr unsigned kIdRev = 0x00, kIntSts = 0x08, kRxCfg = 0x0C, kTxCfg = 0x10, kHwCfg = 0x14, kPmCtrl = 0x20,
                   kE2pCmd = 0x30, kE2pData = 0x34, kBurstCap = 0x38, kIntEpCtl = 0x68, kMacCr = 0x100, kAddrH = 0x104,
                   kAddrL = 0x108, kHashH = 0x10C, kHashL = 0x110, kMiiAddr = 0x114, kMiiData = 0x118, kCoeCr = 0x130;
constexpr std::uint32_t kRxOn = 4, kTxOn = 8;

struct Rig {
    Diagnostics diag;
    Lan9500 chip{kMac, diag};
    std::vector<Bytes> sent;
    int changes = 0;
    std::size_t largest = 512;  // a bulk packet

    explicit Rig(bool ready = true) {
        chip.on_send = [this](ByteSpan f) { sent.emplace_back(f.begin(), f.end()); };
        chip.on_change = [this] { changes++; };
        if (!ready)
            return;
        chip.set_powered(true);
        chip.set_cable(true);
        enumerate();
    }
    void enumerate() {
        chip.begin_bus_reset();
        chip.end_bus_reset();
        nothing(0x00, 5, 1);
        nothing(0x00, 9, 1);
    }

    Answer setup(unsigned type, unsigned request, unsigned value, unsigned index, unsigned length) {
        const std::uint8_t packet[8] = {static_cast<std::uint8_t>(type),   static_cast<std::uint8_t>(request),
                                        static_cast<std::uint8_t>(value),  static_cast<std::uint8_t>(value >> 8),
                                        static_cast<std::uint8_t>(index),  static_cast<std::uint8_t>(index >> 8),
                                        static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(length >> 8)};
        return chip.setup(packet);
    }
    // A request without data: the status stage is an empty IN.
    void nothing(unsigned type, unsigned request, unsigned value) {
        CHECK(setup(type, request, value, 0, 0) == Answer::Ack);
        Bytes packet{1};
        CHECK((chip.in(0, packet) == Answer::Ack && packet.empty()));
    }
    Bytes read(unsigned type, unsigned request, unsigned value, unsigned index, unsigned length) {
        CHECK(setup(type, request, value, index, length) == Answer::Ack);
        Bytes all, packet;
        do {
            CHECK(chip.in(0, packet) == Answer::Ack);
            all.insert(all.end(), packet.begin(), packet.end());
        } while (packet.size() == 64 && all.size() < length);
        CHECK(chip.out(0, {}) == Answer::Ack);
        return all;
    }
    std::uint32_t get(unsigned reg) {
        const Bytes data = read(0xC0, 0xA1, 0, reg, 4);
        CHECK(data.size() == 4);
        return rd32(data, 0);
    }
    void set(unsigned reg, std::uint32_t value) {
        CHECK(setup(0x40, 0xA0, 0, reg, 4) == Answer::Ack);
        Bytes data(4);
        wr32(data, 0, value);
        CHECK(chip.out(0, data) == Answer::Ack);
        Bytes packet;
        CHECK((chip.in(0, packet) == Answer::Ack && packet.empty()));
    }
    std::uint16_t phy(unsigned reg) {
        set(kMiiAddr, 1u << 11 | reg << 6);
        CHECK(!(get(kMiiAddr) & 1));
        return static_cast<std::uint16_t>(get(kMiiData));
    }
    void phy(unsigned reg, std::uint16_t value) {
        set(kMiiData, value);
        set(kMiiAddr, 1u << 11 | reg << 6 | 2);
    }

    // What the console's driver leaves behind: 2 bytes of padding, several frames, a 37-packet burst, both checksums.
    void open(std::uint32_t mac_cr = 0) {
        set(kHwCfg, 0x1000 | 0x400 | 0x20 | 0x2);
        set(kBurstCap, 37);
        set(kCoeCr, 0x10001);
        set(kMacCr, 0x100000 | kTxOn | kRxOn | mac_cr);
        set(kTxCfg, 4);
    }

    void send(const Bytes& transfer, bool empty_at_end = true) {
        for (std::size_t at = 0; at < transfer.size(); at += largest) {
            const std::size_t n = std::min(largest, transfer.size() - at);
            CHECK(chip.out(2, ByteSpan(transfer).subspan(at, n)) == Answer::Ack);
        }
        if (empty_at_end && transfer.size() % largest == 0)
            CHECK(chip.out(2, {}) == Answer::Ack);
    }
    // One whole bulk IN transfer; `packets` counts them, the one that ends it included.
    Bytes transfer(int* packets = nullptr) {
        Bytes all, packet;
        int count = 0;
        for (;;) {
            CHECK(chip.in(1, packet) == Answer::Ack);
            CHECK((packet.size() <= largest && ++count < 200));
            all.insert(all.end(), packet.begin(), packet.end());
            // The host's buffer is the burst: a transfer that fills it is over.
            if (packet.size() < largest || all.size() == 37 * 512)
                break;
        }
        if (packets)
            *packets = count;
        return all;
    }
    bool stopped_for(const char* part) {
        return diag.stopped() && diag.report().detail.find(part) != std::string::npos;
    }
};

// A frame to the adapter, or to `to`, with a counting body.
Bytes frame(std::size_t size, unsigned type = 0x0800, const Lan9500::Mac& to = kMac, unsigned seed = 1) {
    Bytes f(size);
    for (std::size_t i = 0; i < size; i++)
        f[i] = static_cast<std::uint8_t>(i * 7 + seed);
    std::copy(to.begin(), to.end(), f.begin());
    f[12] = static_cast<std::uint8_t>(type >> 8);
    f[13] = static_cast<std::uint8_t>(type);
    return f;
}
Bytes padded(Bytes f) {
    f.resize(std::max<std::size_t>(f.size(), 60));
    return f;
}

void put32(Bytes& out, std::uint32_t v) {
    for (int i = 0; i < 4; i++)
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
// One send command behind what the transfer holds already, at the next multiple of 4.
void command(Bytes& out, const Bytes& data, std::uint32_t a_more = 0x3000, std::uint32_t b_more = 0,
             unsigned offset = 0) {
    out.resize((out.size() + 3) / 4 * 4);
    put32(out, static_cast<std::uint32_t>(offset << 16 | a_more | data.size()));
    put32(out, static_cast<std::uint32_t>(b_more | data.size()));
    out.insert(out.end(), offset, 0xEE);
    out.insert(out.end(), data.begin(), data.end());
}
Bytes command(const Bytes& data) {
    Bytes out;
    command(out, data);
    return out;
}

// The CRC-32 as Ethernet defines it, high bit first; `reflect` turns it into the check sequence's byte order.
std::uint32_t wire_crc(const Bytes& data) {
    std::uint32_t crc = ~0u;
    for (const std::uint8_t byte : data)
        for (int bit = 0; bit < 8; bit++) {
            const std::uint32_t top = (crc >> 31) ^ (byte >> bit & 1);
            crc = crc << 1 ^ (top ? 0x04C11DB7 : 0);
        }
    return crc;
}
std::uint32_t check_sequence(const Bytes& data) {
    const std::uint32_t crc = ~wire_crc(data);
    std::uint32_t out = 0;
    for (int bit = 0; bit < 32; bit++)
        out |= (crc >> bit & 1) << (31 - bit);
    return out;
}
std::uint16_t sum_of(const Bytes& data, std::size_t from) {
    std::uint32_t sum = 0;
    for (std::size_t i = from; i < data.size(); i += 2)
        sum += data[i] << 8 | (i + 1 < data.size() ? data[i + 1] : 0);
    while (sum > 0xFFFF)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<std::uint16_t>(sum);
}

struct Got {
    std::uint32_t status;
    Bytes frame;
    std::uint32_t fcs;
    Bytes checksum;
};
// A received transfer as the status words cut it up, with `offset` bytes of padding and `checked` checksum bytes.
std::vector<Got> parse(const Bytes& data, unsigned offset = 2, unsigned checked = 2) {
    std::vector<Got> out;
    for (std::size_t at = 0; at < data.size();) {
        const std::uint32_t status = rd32(data, at);
        const std::size_t length = status >> 16 & 0x3FFF, size = length - 4 - checked;
        const ByteSpan body = sub(data, at + 4 + offset, length);
        Got got{status, Bytes(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(size)), rd32(body, size),
                Bytes(body.end() - checked, body.end())};
        out.push_back(got);
        const std::size_t end = at + 4 + offset + length;
        if (end == data.size())
            break;
        at = (end + 3) / 4 * 4;
        CHECK(at < data.size());  // nothing behind the last frame
    }
    return out;
}

void descriptors() {
    Rig rig(false);
    CHECK(!rig.chip.pulled_up());
    rig.chip.set_powered(true);
    CHECK((rig.chip.pulled_up() && rig.changes == 1));
    CHECK(!rig.chip.wants_frames());
    CHECK(rig.setup(0x80, 6, 0x100, 0, 18) == Answer::Stall);  // before a bus reset
    CHECK(!rig.diag.stopped());
    rig.chip.begin_bus_reset();
    rig.chip.end_bus_reset();

    Bytes d = rig.read(0x80, 6, 0x100, 0, 8);
    CHECK((d.size() == 8 && d[1] == 1 && d[7] == 64));
    rig.nothing(0x00, 5, 7);
    d = rig.read(0x80, 6, 0x100, 0, 18);
    CHECK((d.size() == 18 && rd16(d, 2) == 0x200 && d[4] == 0xFF && rd16(d, 8) == 0x0424 && rd16(d, 10) == 0x9500 &&
           d[17] == 1));
    d = rig.read(0x80, 6, 0x200, 0, 9);
    CHECK((d.size() == 9 && d[1] == 2 && rd16(d, 2) == 39));
    d = rig.read(0x80, 6, 0x200, 0, 255);
    CHECK((d.size() == 39 && d[4] == 1 && d[5] == 1));
    CHECK((d[9] == 9 && d[10] == 4 && d[11] == 0 && d[13] == 3 && d[14] == 0xFF));
    const unsigned expected[3][3] = {{0x81, 2, 512}, {0x02, 2, 512}, {0x83, 3, 16}};
    for (int i = 0; i < 3; i++) {
        const std::size_t at = 18 + 7 * i;
        CHECK((d[at] == 7 && d[at + 1] == 5 && d[at + 2] == expected[i][0] && d[at + 3] == expected[i][1] &&
               rd16(d, at + 4) == expected[i][2]));
    }
    d = rig.read(0x80, 6, 0x300, 0, 255);
    CHECK((d == Bytes{4, 3, 9, 4}));
    d = rig.read(0x80, 6, 0x302, 0x409, 255);
    CHECK((d.size() == 16 && d[0] == 16 && d[1] == 3 && d[2] == 'L' && d[3] == 0));
    d = rig.read(0x80, 6, 0x301, 0x409, 255);
    CHECK((d.size() == 10 && d[2] == 'S'));
    d = rig.read(0x80, 6, 0x600, 0, 10);
    CHECK((d.size() == 10 && d[1] == 6 && d[7] == 64 && d[8] == 1));

    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{0}));
    rig.nothing(0x00, 9, 1);
    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{1}));
    rig.nothing(0x01, 11, 0);
    CHECK((rig.read(0x80, 0, 0, 0, 2) == Bytes{0, 0}));
    CHECK((rig.read(0x82, 0, 0, 0x81, 2) == Bytes{0, 0}));
    rig.nothing(0x02, 1, 0);
    CHECK(!rig.diag.stopped());

    rig.chip.begin_bus_reset();  // forgets the configuration
    rig.chip.end_bus_reset();
    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{0}));
}

// The console driver's order of accesses, as numbers: what it writes, and what it must read back.
void start() {
    Rig rig;
    struct Step {
        char what;  // w: write, r: read `mask` and expect `value`, p: PHY write, q: PHY read
        unsigned reg;
        std::uint32_t value, mask;
    };
    const Step steps[] = {
        {'w', kHwCfg, 0x1008, 0},
        {'r', kHwCfg, 0x1000, 0x1008},
        {'w', kPmCtrl, 0x10, 0},
        {'r', kPmCtrl, 0, 0x10},
        {'r', kHwCfg, 0x1000, ~0u},
        {'w', kHwCfg, 0x1422, 0},
        {'w', kBurstCap, 37, 0},
        {'w', 0x6C, 0x2000, 0},
        {'w', kIntEpCtl, 0x48000, 0},
        {'w', kMacCr, 0, 0},
        {'w', 0x120, 0x8100, 0},
        {'w', kCoeCr, 0x10001, 0},
        {'w', 0x2C, 0xF830A1, 0},
        {'w', 0x24, 0x1110000, 0},
        {'w', 0x28, 0xFE01018F, 0},
        {'q', 29, 0, 0},
        {'p', 30, 0x50, 0},
        // Set the link: restart negotiation with everything advertised, then reset the PHY.
        {'p', 0, 0x3300, 0},
        {'p', 4, 0x1E1, 0},
        {'q', 0, 0x3100, 0xFFFF},
        {'p', 0, 0xB100, 0},
        {'q', 0, 0, 0x8000},
        // The MAC address.
        {'r', kE2pCmd, 0x200, 0x80000200},
        {'w', kE2pCmd, 0x80000001, 0},
        {'r', kE2pCmd, 0, 0x80000400},
        {'r', kE2pData, 0x02, ~0u},
        {'w', kE2pCmd, 0x80000006, 0},
        {'r', kE2pData, 0x55, ~0u},
        {'w', kAddrL, 0x33221102, 0},
        {'w', kAddrH, 0x5544, 0},
        // The link, then open.
        {'q', 1, 0x24, 0x24},
        {'q', 0, 0x1000, 0x1000},
        {'q', 5, 0x100, 0x100},
        {'q', 4, 0x100, 0x100},
        {'w', kMacCr, 0x100000, 0},
        {'w', kMacCr, 0x100008, 0},
        {'w', kTxCfg, 4, 0},
        {'w', kMacCr, 0x10000C, 0},
        // Multicast list, promiscuous on and off.
        {'w', kMacCr, 0x10200C, 0},
        {'w', kHashH, 0x80000000, 0},
        {'w', kHashL, 1, 0},
        {'w', kMacCr, 0x14200C, 0},
        {'w', kMacCr, 0x10200C, 0},
        // Close: stop sending, flush, stop receiving, flush.
        {'w', kTxCfg, 2, 0},
        {'r', kTxCfg, 0, 6},
        {'w', kMacCr, 0x102004, 0},
        {'w', kTxCfg, 1, 0},
        {'r', kTxCfg, 0, 1},
        {'w', kIntSts, 0x10000, 0},
        {'r', kIntSts, 0, 0x10000},
        {'r', kMacCr, 0x102004, ~0u},
        {'w', kMacCr, 0x102000, 0},
        {'r', kIntSts, 0x10000, 0x10000},
        {'w', kRxCfg, 1, 0},
        {'r', kRxCfg, 0, 1},
    };
    for (const Step& s : steps) {
        if (s.what == 'w')
            rig.set(s.reg, s.value);
        else if (s.what == 'p')
            rig.phy(s.reg, static_cast<std::uint16_t>(s.value));
        else {
            const std::uint32_t got = s.what == 'r' ? rig.get(s.reg) : rig.phy(s.reg);
            if ((got & (s.what == 'q' && !s.mask ? 0 : s.mask)) != s.value)
                throw TestFailure("step " + std::to_string(&s - steps) + " read " + std::to_string(got));
        }
        if (rig.diag.stopped())
            throw TestFailure("step " + std::to_string(&s - steps) + " stopped: " + rig.diag.report().detail);
    }
    CHECK(rig.get(kIdRev) >> 16 == 0x9500);
    CHECK(rig.get(kPmCtrl) == 0x80);
    CHECK(rig.get(0x6C) == 0x2000);  // plain storage
    CHECK(rig.get(0x28) == 0xFE01018F);
}

void eeprom() {
    Rig rig;
    const auto byte = [&](unsigned at) {
        rig.set(kE2pCmd, 0x80000000 | at);
        CHECK(!(rig.get(kE2pCmd) & 0x80000400));
        return rig.get(kE2pData);
    };
    CHECK(rig.get(kE2pCmd) & 0x200);
    CHECK(byte(0) == 0xA5);
    for (unsigned i = 0; i < 6; i++)
        CHECK(byte(1 + i) == kMac[i]);
    CHECK(byte(7) == 0xFF);
    CHECK(byte(0x1FF) == 0xFF);
    rig.set(kE2pCmd, 0xF0000000);  // reload
    CHECK(rig.get(kE2pCmd) & 0x200);

    CHECK((rig.get(kAddrL) == 0x33221102 && rig.get(kAddrH) == 0x5544));
    rig.set(kAddrL, 1);
    rig.set(kAddrH, 0x12345678);
    CHECK(rig.get(kAddrH) == 0x5678);
    rig.set(kHwCfg, 8);  // a lite reset loads the address again
    CHECK((rig.get(kAddrL) == 0x33221102 && rig.get(kAddrH) == 0x5544));

    rig.chip.set_powered(false);
    rig.chip.set_powered(true);
    rig.enumerate();
    CHECK(byte(1) == 0x02);
    CHECK(!rig.diag.stopped());
}

void phy() {
    Rig rig;
    CHECK(rig.phy(0) == 0x3100);
    CHECK(rig.phy(1) == 0x782D);
    CHECK(rig.phy(5) == 0x41E1);
    CHECK(rig.phy(31) == 0x1018);
    CHECK(rig.phy(29) == 0xC0);
    CHECK(rig.phy(29) == 0);  // read clears

    rig.phy(30, 0x50);
    rig.set(kIntEpCtl, 0x8000);
    Bytes packet;
    CHECK(rig.chip.in(3, packet) == Answer::Nak);
    rig.changes = 0;
    rig.chip.set_cable(false);
    CHECK(rig.changes == 1);
    CHECK((rig.chip.in(3, packet) == Answer::Ack && packet.size() == 4 && rd32(packet, 0) == 0x8000));
    CHECK(rig.get(kIntSts) & 0x8000);
    rig.set(kIntSts, 0x8000);
    CHECK(!(rig.get(kIntSts) & 0x8000));
    CHECK(rig.phy(29) == 0x10);
    CHECK(rig.phy(5) == 0);
    CHECK(rig.phy(31) == 0);

    // The status bit remembers a loss until it is read, even if the cable is back.
    rig.chip.set_cable(true);
    CHECK(rig.phy(1) == 0x7829);
    CHECK(rig.phy(1) == 0x782D);
    CHECK(rig.get(kIntSts) & 0x8000);  // autonegotiation complete, not masked
    CHECK(rig.phy(29) == 0xC0);
    rig.chip.set_cable(false);
    CHECK(rig.phy(1) == 0x7809);

    rig.chip.set_cable(true);
    rig.phy(0, 0);  // 10 half, forced
    CHECK(rig.phy(31) == 0x4);
    CHECK(rig.phy(5) == 0);
    rig.phy(0, 0x2100);
    CHECK(rig.phy(31) == 0x18);
    rig.phy(1 + 3, 0x61);  // 10 only
    rig.phy(0, 0x1200);
    CHECK(rig.phy(31) == 0x1014);
    CHECK(rig.phy(0) == 0x1000);  // the restart bit is over

    rig.phy(0, 0x800);  // power down
    CHECK(!(rig.phy(1) & 4));
    rig.phy(0, 0x8000);  // reset: defaults, link up at once
    CHECK((rig.phy(0) == 0x3100 && rig.phy(4) == 0x1E1 && rig.phy(30) == 0));
    CHECK(rig.phy(1) == 0x782D);
    rig.phy(4, 0x61);
    rig.set(kPmCtrl, 0x10);
    CHECK((rig.phy(4) == 0x1E1 && !(rig.get(kPmCtrl) & 0x10)));
    rig.phy(4, 0x61);
    rig.set(kHwCfg, 8);  // a lite reset leaves the PHY
    CHECK(rig.phy(4) == 0x61);
    rig.set(kHwCfg, 1);  // a soft reset does not
    CHECK(rig.phy(4) == 0x1E1);
    CHECK(!rig.diag.stopped());
}

// If it takes time, the link comes up 1.284 s after the chip begins, and 84 ms after a cable that comes.
void link_takes_time() {
    constexpr Picoseconds kMs = 1'000'000'000;
    Scheduler clock;
    int alarms = 0;
    {
        Rig rig(false);
        rig.chip.take_time(clock, [&] { return clock.now(); }, [&] { alarms++; });
        rig.chip.set_cable(true);
        CHECK(alarms == 0 && clock.until_next_event() == UINT64_MAX);
        rig.chip.set_powered(true);
        rig.enumerate();
        rig.open();
        rig.set(kIntEpCtl, 0x8000);
        rig.phy(30, 0x50);
        CHECK((alarms == 1 && rig.phy(1) == 0x7809 && rig.phy(29) == 0));
        const Bytes f = padded(frame(100));
        rig.chip.receive(f);
        clock.advance(1283 * kMs);
        CHECK(rig.phy(1) == 0x7809);
        Bytes packet;
        CHECK(rig.chip.in(3, packet) == Answer::Nak);
        rig.changes = 0;
        clock.advance(2 * kMs);
        CHECK(rig.changes == 1 && rig.chip.in(3, packet) == Answer::Ack);
        CHECK((rig.phy(1) == 0x782D && rig.phy(29) == 0xC0 && rig.phy(5) == 0x41E1));
        // Asked to begin again, and in the middle of it once more.
        rig.phy(0, 0x1200);
        CHECK((rig.phy(1) == 0x7809 && rig.phy(29) == 0x10));
        clock.advance(1000 * kMs);
        rig.phy(0, 0x1200);
        clock.advance(1000 * kMs);
        CHECK(rig.phy(1) == 0x7809);
        clock.advance(300 * kMs);
        CHECK(rig.phy(1) == 0x782D);
        // The cable. Out: nothing is waited for any more.
        rig.chip.set_cable(false);
        CHECK((rig.phy(1) == 0x7809 && clock.until_next_event() == UINT64_MAX));
        rig.chip.set_cable(true);
        rig.chip.set_cable(true);
        clock.advance(83 * kMs);
        CHECK(rig.phy(1) == 0x7809);
        clock.advance(2 * kMs);
        CHECK(rig.phy(1) == 0x782D);
        // Without negotiation nobody waits; and nothing is left when the adapter goes.
        rig.phy(0, 0x2100);
        rig.phy(1);
        CHECK(rig.phy(1) == 0x780D && clock.until_next_event() == UINT64_MAX);
        rig.phy(0, 0x8000);
        CHECK(clock.until_next_event() != UINT64_MAX && !rig.diag.stopped());
    }
    CHECK(clock.until_next_event() == UINT64_MAX);
}

void send() {
    Rig rig;
    rig.open();
    for (std::size_t size = 14; size <= 1514; size++) {
        const Bytes f = frame(size);
        rig.sent.clear();
        rig.send(command(f));
        CHECK((rig.sent.size() == 1 && rig.sent[0] == padded(f)));
    }

    // Several in one transfer, each command at a multiple of 4.
    Bytes transfer;
    std::vector<Bytes> frames;
    for (std::size_t size : {61, 62, 63, 64, 600, 65, 1514}) {
        frames.push_back(frame(size, 0x800, kMac, static_cast<unsigned>(size)));
        command(transfer, frames.back());
    }
    transfer.resize((transfer.size() + 3) / 4 * 4);
    rig.sent.clear();
    rig.send(transfer);
    CHECK(rig.sent == frames);

    // Data offset, and a command split from its words by a packet's end.
    for (unsigned offset : {1, 2, 3}) {
        transfer.clear();
        command(transfer, frame(499), 0x3000, 0, offset);
        command(transfer, frame(70), 0x3000, 0, offset);
        rig.sent.clear();
        rig.send(transfer);
        CHECK((rig.sent.size() == 2 && rig.sent[0] == frame(499) && rig.sent[1] == frame(70)));
    }

    // Exact multiples of 512, with and without the empty packet; the next transfer follows.
    for (bool empty : {true, false})
        for (std::size_t size : {504, 1016}) {
            rig.sent.clear();
            rig.send(command(frame(size)), empty);
            CHECK(rig.sent.size() == 1);
            rig.send(command(frame(61)), empty);
            CHECK((rig.sent.size() == 2 && rig.sent[1] == frame(61)));
        }
    // A multiple of 512 made of padding behind the last frame.
    transfer = command(frame(501));
    transfer.resize(512);
    rig.sent.clear();
    rig.send(transfer, false);
    rig.send(command(frame(61)));
    CHECK(rig.sent.size() == 2);

    // Padding switched off.
    rig.sent.clear();
    transfer.clear();
    command(transfer, frame(20), 0x3000, 0x1000);
    rig.send(transfer);
    CHECK((rig.sent.size() == 1 && rig.sent[0].size() == 20));

    // Checksum insertion: two words in front; the field holds the pseudo header's part already.
    for (std::size_t size : {54, 101, 1514}) {
        Bytes f = frame(size);
        f[50] = 0x12;
        f[51] = 0x34;
        Bytes data;
        put32(data, 34u | 50u << 16);
        data.insert(data.end(), f.begin(), f.end());
        transfer.clear();
        command(transfer, data, 0x3000, 0x4000);
        rig.sent.clear();
        rig.send(transfer);
        const std::uint16_t value = static_cast<std::uint16_t>(~sum_of(f, 34));
        f[50] = static_cast<std::uint8_t>(value >> 8);
        f[51] = static_cast<std::uint8_t>(value);
        CHECK((rig.sent.size() == 1 && rig.sent[0] == padded(f)));
        CHECK(sum_of(rig.sent[0], 34) == 0xFFFF - 0x1234);  // the receiver adds the pseudo header and gets all ones
    }

    rig.chip.set_cable(false);  // nothing on the wire
    rig.sent.clear();
    rig.send(command(frame(100)));
    CHECK((rig.sent.empty() && !rig.diag.stopped()));

    const auto refused = [](const Bytes& bytes, const char* why, std::uint32_t mac_cr = 0x10000C, std::uint32_t tx = 4,
                            std::uint32_t coe = 0x10001) {
        Rig bad;
        bad.set(kMacCr, mac_cr);
        bad.set(kTxCfg, tx);
        bad.set(kCoeCr, coe);
        bad.send(bytes);
        CHECK(bad.sent.empty());
        if (!bad.stopped_for(why))
            throw TestFailure(std::string("no stop for ") + why);
    };
    const auto with = [](const Bytes& data, std::uint32_t a, std::uint32_t b) {
        Bytes out;
        command(out, data, a, b);
        return out;
    };
    refused(with(frame(100), 0x2000, 0), "several buffers");
    refused(with(frame(100), 0x1000, 0), "several buffers");
    refused(with(frame(100), 0x3000, 0x2000), "command words");  // no check sequence
    refused(with(frame(100), 0x400000 | 0x3000, 0), "command words");
    Bytes uneven = command(frame(100));
    uneven[4] = 99;
    refused(uneven, "lengths differ");
    Bytes cut = command(frame(100));
    cut.resize(80);
    refused(cut, "ends inside a frame");
    refused(command(frame(100)), "off", 0x100004);
    refused(command(frame(100)), "off", 0x10000C, 0);
    refused(command(frame(1519)), "1519 bytes");
    refused(command(Bytes(13)), "13 bytes");
    Bytes summed;
    put32(summed, 34u | 99u << 16);
    summed.resize(104, 0);
    refused(with(summed, 0x3000, 0x4000), "outside");
    refused(with(summed, 0x3000, 0x4000), "COE_CR", 0x10000C, 4, 1);
}

void receive() {
    for (unsigned offset = 0; offset < 4; offset++) {
        Rig rig;
        rig.open();
        rig.set(kHwCfg, 0x1022 | offset << 9);
        std::vector<Bytes> frames;
        for (std::size_t size : {14, 61, 62, 63, 64, 65, 66, 67, 1514, 100}) {
            frames.push_back(frame(size, 0x800, kMac, static_cast<unsigned>(size)));
            rig.chip.receive(frames.back());
        }
        const std::vector<Got> got = parse(rig.transfer(), offset);
        CHECK(got.size() == frames.size());
        for (std::size_t i = 0; i < got.size(); i++) {
            const Bytes f = padded(frames[i]);
            CHECK((got[i].frame == f && got[i].fcs == check_sequence(f)));
            const std::uint16_t sum = sum_of(f, 14);
            CHECK((got[i].checksum == Bytes{static_cast<std::uint8_t>(sum >> 8), static_cast<std::uint8_t>(sum)}));
            CHECK((got[i].status == ((f.size() + 6) << 16 | 0x20)));
        }
    }
    // The CRC itself, against the well known value of "123456789".
    CHECK(check_sequence(Bytes{'1', '2', '3', '4', '5', '6', '7', '8', '9'}) == 0xCBF43926);

    Rig rig;
    rig.open();
    rig.set(kCoeCr, 0x10000);  // no checksum behind the check sequence
    rig.chip.receive(frame(64, 0x5FF));
    rig.chip.receive(frame(64, 0x600));
    rig.chip.receive(frame(64, 0x806, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
    std::vector<Got> got = parse(rig.transfer(), 2, 0);
    CHECK(got.size() == 3);
    CHECK(got[0].status == 68u << 16);
    CHECK(got[1].status == (68u << 16 | 0x20));
    CHECK(got[2].status == (68u << 16 | 0x2000 | 0x20));
    CHECK(got[0].fcs == check_sequence(frame(64, 0x5FF)));
    rig.set(kMacCr, 0x80000 | kRxOn);  // all multicast
    rig.chip.receive(frame(64, 0x800, {0x01, 0, 0x5E, 0, 0, 1}));
    CHECK(parse(rig.transfer(), 2, 0).at(0).status == (68u << 16 | 0x400 | 0x20));

    // A burst of one packet: frames of 200 make blocks of 212, two to a transfer.
    rig.open();
    rig.set(kBurstCap, 1);
    for (unsigned i = 0; i < 5; i++)
        rig.chip.receive(frame(200, 0x800, kMac, i));
    int packets = 0;
    for (std::size_t expected : {2, 2, 1}) {
        got = parse(rig.transfer(&packets));
        CHECK((got.size() == expected && packets == 1));
    }
    CHECK(got[0].frame == frame(200, 0x800, kMac, 4));
    // One that fills the burst exactly ends there; the same without the cap ends with an empty packet.
    const auto fill = [&rig] {
        rig.chip.receive(frame(500));  // 4 + 2 + 500 + 6 = 512
    };
    Bytes packet;
    fill();
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.size() == 512));
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    rig.set(kBurstCap, 2);
    fill();
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.size() == 512));
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.empty()));
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    // A frame longer than the burst still goes.
    rig.set(kBurstCap, 1);
    rig.chip.receive(frame(1000));
    CHECK((parse(rig.transfer(&packets)).at(0).frame == frame(1000) && packets == 2));
    // The second frame fits the burst to the byte: 4 + 2 + 298 + 6 = 310 padded to 312, then 200.
    rig.chip.receive(frame(298));
    rig.chip.receive(frame(188));
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.size() == 512 && parse(packet).size() == 2));
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    // One frame to a transfer without the multiple-frame bit.
    rig.set(kBurstCap, 37);
    rig.set(kHwCfg, 0x1402);
    fill();
    fill();
    CHECK(parse(rig.transfer()).size() == 1);
    CHECK(parse(rig.transfer()).size() == 1);

    // An empty queue: "not now" with the bit, told when that ends; an empty packet without.
    rig.changes = 0;
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    CHECK(rig.changes == 0);
    fill();
    fill();
    CHECK(rig.changes == 1);
    rig.transfer();
    rig.transfer();
    rig.set(kHwCfg, 0x422);
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.empty()));

    // Nothing comes in while receiving is off or the cable is out.
    rig.set(kMacCr, 0x100000 | kTxOn);
    fill();
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.empty()));
    rig.open();
    rig.chip.set_cable(false);
    fill();
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    CHECK(!rig.diag.stopped());
    rig.chip.set_cable(true);
    rig.chip.receive(Bytes(13));
    CHECK(rig.stopped_for("13 bytes"));
}

// The bit of the hash table for an address: the top six bits of its CRC.
void allow(std::uint32_t (&table)[2], const Lan9500::Mac& address) {
    const unsigned index = wire_crc(Bytes(address.begin(), address.end())) >> 26;
    table[index >> 5] |= 1u << (index & 31);
}

void filter() {
    const Lan9500::Mac other = {0x02, 0x11, 0x22, 0x33, 0x44, 0x56}, high = {0x02, 0x11, 0x22, 0x33, 0x45, 0x55},
                       all = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    std::vector<Lan9500::Mac> groups;
    for (std::uint8_t i = 1; i <= 40; i++)
        groups.push_back({0x01, 0x00, 0x5E, 0, 0, i});

    Rig rig;
    rig.open();
    rig.set(kHwCfg, 0x1402);
    // The status word of the frame to `to`, or 0 if it was not let in.
    const auto let_in = [&rig](const Lan9500::Mac& to) -> std::uint32_t {
        rig.chip.receive(frame(64, 0x800, to));
        Bytes packet;
        return rig.chip.in(1, packet) == Answer::Ack ? rd32(packet, 0) : 0;
    };
    CHECK((let_in(kMac) && let_in(all) && !let_in(other) && !let_in(high) && !let_in(groups[0])));
    rig.set(kMacCr, 0x800 | kRxOn);
    CHECK((let_in(kMac) && !let_in(all)));
    rig.set(kMacCr, 0x80000 | kRxOn);
    CHECK((let_in(groups[0]) && let_in(groups[39]) && !let_in(other)));
    rig.set(kMacCr, 0x40000 | kRxOn);
    CHECK((let_in(other) == (70u << 16 | 0x20) && let_in(groups[3])));
    rig.set(kMacCr, 0x80000000 | kRxOn);  // all, saying which failed
    CHECK((let_in(other) == (70u << 16 | 0x40000020) && let_in(kMac) == (70u << 16 | 0x20)));

    // The hash table: the addresses put in it pass, others only if they share a bit.
    for (const bool only : {false, true}) {
        const std::uint32_t mode = only ? 0x8000 : 0x2000;
        std::uint32_t table[2] = {};
        for (std::size_t i = 0; i < groups.size(); i += 4)
            allow(table, groups[i]);
        CHECK((table[0] && table[1]));
        rig.set(kHashH, table[1]);
        rig.set(kHashL, table[0]);
        rig.set(kMacCr, mode | kRxOn);
        for (const Lan9500::Mac& group : groups) {
            std::uint32_t one[2] = {};
            allow(one, group);
            CHECK(!!let_in(group) == !!((one[0] & table[0]) || (one[1] & table[1])));
        }
        // Unicast goes by the address, or by the table in hash-only mode.
        std::uint32_t others[2] = {};
        allow(others, other);
        rig.set(kHashH, others[1]);
        rig.set(kHashL, others[0]);
        CHECK(!!let_in(other) == only);
        CHECK(!!let_in(kMac) == !only);
        CHECK(let_in(all));
    }
    rig.set(kAddrL, rd32(Bytes(other.begin(), other.end()), 0));
    rig.set(kAddrH, rd16(Bytes(other.begin(), other.end()), 4));
    rig.set(kMacCr, kRxOn);
    CHECK((let_in(other) && !let_in(kMac)));
    CHECK(!rig.diag.stopped());
}

void queue() {
    Rig rig;
    rig.open();
    // 1000 bytes make 1012 in the queue: 20 fit in 20 KB.
    for (unsigned i = 0; i < 25; i++)
        rig.chip.receive(frame(1000, 0x800, kMac, i));
    CHECK(rig.chip.dropped() == 5);
    CHECK(rig.get(kIntSts) == 0x800);
    rig.set(kIntSts, 0x800);
    CHECK(rig.get(kIntSts) == 0);
    // What goes out makes room again.
    std::vector<Got> got = parse(rig.transfer());
    CHECK((got.size() == 18 && got[0].frame == frame(1000, 0x800, kMac, 0)));
    for (unsigned i = 25; i < 45; i++)
        rig.chip.receive(frame(1000, 0x800, kMac, i));
    CHECK(rig.chip.dropped() == 7);
    got = parse(rig.transfer());
    CHECK((got.size() == 18 && got[0].frame == frame(1000, 0x800, kMac, 18) &&
           got[2].frame == frame(1000, 0x800, kMac, 25)));
    CHECK(parse(rig.transfer()).size() == 2);
    Bytes packet;
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    // A flush empties it, and the transfer under way.
    rig.chip.receive(frame(1000));
    rig.chip.receive(frame(1000));
    rig.set(kHwCfg, 0x1402);
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.size() == 512));
    rig.set(kRxCfg, 1);
    CHECK(rig.chip.in(1, packet) == Answer::Nak);
    for (unsigned i = 0; i < 21; i++)
        rig.chip.receive(frame(1000));
    CHECK(rig.chip.dropped() == 8);
    CHECK(!rig.diag.stopped());
}

void unknown() {
    const auto stops = [](const char* why, const std::function<void(Rig&)>& what) {
        Rig rig;
        what(rig);
        if (!rig.stopped_for(why))
            throw TestFailure(std::string("no stop for ") + why +
                              (rig.diag.stopped() ? ": " + rig.diag.report().detail : ""));
        CHECK(rig.diag.report().detail.find("lan9500") != std::string::npos);
    };
    stops("read of register 0x44", [](Rig& r) { r.get(0x44); });
    stops("write of register 0x0", [](Rig& r) { r.set(0x00, 1); });
    stops("write of register 0x124", [](Rig& r) { r.set(0x124, 1); });
    stops("HW_CFG bits 0x2000", [](Rig& r) { r.set(kHwCfg, 0x2000); });
    stops("external PHY", [](Rig& r) { r.set(kHwCfg, 4); });
    stops("MAC_CR bits 0x200000", [](Rig& r) { r.set(kMacCr, 0x200000); });
    stops("MAC_CR bits 0x100", [](Rig& r) { r.set(kMacCr, 0x100); });
    stops("COE_CR bits 0x2", [](Rig& r) { r.set(kCoeCr, 3); });
    stops("RX_CFG bits", [](Rig& r) { r.set(kRxCfg, 2); });
    stops("TX_CFG bits", [](Rig& r) { r.set(kTxCfg, 8); });
    stops("PM_CTRL bits 0x20", [](Rig& r) { r.set(kPmCtrl, 0x20); });
    stops("EEPROM command 3", [](Rig& r) { r.set(kE2pCmd, 0xB0000001); });
    stops("PHY register 2", [](Rig& r) { r.phy(2); });
    stops("PHY register 1", [](Rig& r) { r.phy(1, 0); });
    stops("PHY basic control", [](Rig& r) { r.phy(0, 0x4000); });
    stops("address 2", [](Rig& r) { r.set(kMiiAddr, 2u << 11); });
    stops("register access", [](Rig& r) { r.setup(0xC0, 0xA1, 0, kHwCfg, 2); });
    stops("register access", [](Rig& r) { r.setup(0x40, 0xA0, 1, kHwCfg, 4); });
    stops("with 2 bytes", [](Rig& r) {
        r.setup(0x40, 0xA0, 0, kHwCfg, 4);
        CHECK(r.chip.out(0, Bytes{1, 2}) == Answer::Stall);
    });
    stops("request 0xC0 0xA2", [](Rig& r) { CHECK(r.setup(0xC0, 0xA2, 0, 0, 4) == Answer::Stall); });
    stops("request 0x2 0x3", [](Rig& r) { CHECK(r.setup(0x02, 3, 0, 0x81, 0) == Answer::Stall); });
    stops("request 0x1 0xB", [](Rig& r) { CHECK(r.setup(0x01, 11, 1, 0, 0) == Answer::Stall); });
    stops("request 0x80 0x6", [](Rig& r) { CHECK(r.setup(0x80, 6, 0x303, 0, 255) == Answer::Stall); });
    stops("request 0x80 0x6", [](Rig& r) { CHECK(r.setup(0x80, 6, 0x700, 0, 255) == Answer::Stall); });
    stops("endpoint 4", [](Rig& r) {
        Bytes packet;
        CHECK(r.chip.in(4, packet) == Answer::Stall);
    });
    stops("endpoint 1", [](Rig& r) { CHECK(r.chip.out(1, Bytes(8)) == Answer::Stall); });
    stops("before a configuration", [](Rig& r) {
        r.nothing(0x00, 9, 0);
        Bytes packet;
        CHECK(r.chip.in(1, packet) == Answer::Stall);
    });
}

void power() {
    Rig rig;
    rig.open();
    rig.phy(30, 0x50);
    rig.phy(4, 0x61);
    rig.set(0x28, 5);
    for (int i = 0; i < 30; i++)
        rig.chip.receive(frame(1000));
    Bytes half = command(frame(600));
    CHECK(rig.chip.out(2, ByteSpan(half).first(512)) == Answer::Ack);

    // A bus reset drops what is on the wire, not the registers.
    rig.enumerate();
    CHECK((rig.get(0x28) == 5 && rig.get(kBurstCap) == 37));
    rig.send(command(frame(70)));
    CHECK((rig.sent.size() == 1 && !rig.diag.stopped()));

    rig.changes = 0;
    rig.chip.set_powered(false);
    CHECK((!rig.chip.pulled_up() && rig.changes == 1 && rig.chip.dropped() == 0));
    rig.chip.set_powered(false);
    CHECK(rig.changes == 1);
    CHECK(rig.setup(0x80, 6, 0x100, 0, 18) == Answer::Stall);
    Bytes packet;
    CHECK(rig.chip.in(1, packet) == Answer::Stall);
    CHECK(rig.chip.out(2, half) == Answer::Stall);
    rig.chip.receive(frame(100));
    rig.chip.set_cable(false);
    rig.chip.set_cable(true);

    rig.chip.set_powered(true);
    CHECK((rig.chip.pulled_up() && rig.changes == 2));
    CHECK(rig.setup(0x80, 6, 0x100, 0, 18) == Answer::Stall);  // no bus reset yet
    rig.chip.begin_bus_reset();
    rig.chip.end_bus_reset();
    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{0}));
    for (unsigned reg : {0x28u, kBurstCap, kHwCfg, kMacCr, kCoeCr, kIntSts, kTxCfg})
        CHECK(rig.get(reg) == 0);
    CHECK((rig.phy(4) == 0x1E1 && rig.phy(30) == 0 && rig.phy(1) == 0x782D));  // the cable is still in
    CHECK(rig.get(kAddrL) == 0x33221102);
    rig.nothing(0x00, 9, 1);
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.empty()));
    CHECK(!rig.diag.stopped());
}

// Behind a hub of USB 1.1, or at the companion controller: packets of 64 bytes.
void full_speed() {
    Rig rig(false);
    rig.chip.set_powered(true);
    rig.chip.set_cable(true);
    rig.chip.begin_bus_reset();
    CHECK(rig.chip.fall_back());
    rig.chip.end_bus_reset();
    rig.nothing(0x00, 5, 1);
    rig.nothing(0x00, 9, 1);
    rig.largest = 64;
    const Bytes slow = rig.read(0x80, 6, 0x200, 0, 39);
    CHECK((slow.size() == 39 && slow[22] == 64 && slow[23] == 0 && slow[29] == 64 && slow[30] == 0));
    rig.open();
    rig.set(kBurstCap, 0x1EC0 / 64);  // as the console's driver sets it at this speed

    // Every size that ends at a packet's end or beside it, both ways.
    for (std::size_t size : {60, 61, 118, 119, 120, 121, 500, 504, 505, 1514}) {
        const Bytes f = frame(size);
        rig.sent.clear();
        rig.send(command(f));
        CHECK((rig.sent.size() == 1 && rig.sent[0] == f));
        rig.chip.receive(f);
        int packets = 0;
        const Bytes got = rig.transfer(&packets);
        CHECK((got.size() >= size + 4 && packets == int(got.size() / 64) + 1));
        CHECK(std::search(got.begin(), got.end(), f.begin(), f.end()) != got.end());
    }
    // A burst is at most the driver's buffer.
    for (int i = 0; i < 8; i++)
        rig.chip.receive(frame(1514));
    CHECK(rig.transfer().size() <= 0x1EC0);
    CHECK(!rig.diag.stopped());

    // The next reset of the bus finds a high speed host again.
    rig.enumerate();
    CHECK(rig.read(0x80, 6, 0x200, 0, 39)[23] == 2);
}

}  // namespace

void register_lan9500_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["lan9500_descriptors"] = descriptors;
    tests["lan9500_start"] = start;
    tests["lan9500_eeprom"] = eeprom;
    tests["lan9500_phy"] = phy;
    tests["lan9500_link_takes_time"] = link_takes_time;
    tests["lan9500_send"] = send;
    tests["lan9500_receive"] = receive;
    tests["lan9500_filter"] = filter;
    tests["lan9500_queue"] = queue;
    tests["lan9500_full_speed"] = full_speed;
    tests["lan9500_unknown"] = unknown;
    tests["lan9500_power"] = power;
}
