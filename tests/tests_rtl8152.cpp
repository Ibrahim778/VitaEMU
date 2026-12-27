// The Realtek adapter, driven as a host would: SETUP, data and status packets, and the two bulk pipes.
#include <algorithm>
#include <string>
#include <vector>

#include "hw/usb/rtl8152.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

using Answer = UsbLink::Answer;
using Mac = NetAdapter::Mac;

const Mac kMac = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, kAll = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr unsigned kPla = 0x100, kWhole = 0xF;  // in the request's index: the network side's registers, all four bytes

struct Rig {
    Diagnostics diag;
    Rtl8152 chip{kMac, diag};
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
    void write(unsigned at, unsigned index, const Bytes& data) {
        CHECK(setup(0x40, 5, at, index, static_cast<unsigned>(data.size())) == Answer::Ack);
        for (std::size_t i = 0; i < data.size(); i += 64)
            CHECK(chip.out(0, ByteSpan(data).subspan(i, std::min<std::size_t>(64, data.size() - i))) == Answer::Ack);
        Bytes packet;
        CHECK((chip.in(0, packet) == Answer::Ack && packet.empty()));
    }
    std::uint32_t get(unsigned at, unsigned space = kPla) {
        const Bytes data = read(0xC0, 5, at, space, 4);
        CHECK(data.size() == 4);
        return rd32(data, 0);
    }
    void set(unsigned at, std::uint32_t value, unsigned index = kPla | kWhole) {
        Bytes data(4);
        wr32(data, 0, value);
        write(at, index, data);
    }
    // One byte, as the driver writes it.
    void set8(unsigned at, unsigned value) { set(at & ~3u, value << 8 * (at & 3), kPla | 0x11u << (at & 3)); }

    std::uint16_t phy(unsigned number) {
        set(0xDE00, number << 16);
        const std::uint32_t v = get(0xDE00);
        CHECK((v & 0x80000000) && (v >> 16 & 0x7FFF) == number);
        return static_cast<std::uint16_t>(v);
    }
    void phy(unsigned number, std::uint16_t value) {
        set(0xDE00, 0x80000000 | number << 16 | value);
        CHECK(!(get(0xDE00) & 0x80000000));
    }

    // What the console's driver leaves behind.
    void open(std::uint32_t let_in = 0xA) {
        set(0xD40C, 0xFDE80600, kWhole);
        set8(0xE813, 4);
        set8(0xE813, 0xC);
        set(0xC010, let_in);
    }
    void send(const Bytes& transfer) {
        for (std::size_t at = 0; at < transfer.size(); at += largest)
            CHECK(chip.out(2, ByteSpan(transfer).subspan(at, std::min(largest, transfer.size() - at))) == Answer::Ack);
    }
    // One whole bulk IN transfer into a buffer of 16 KB; `packets` counts them.
    Bytes transfer(int* packets = nullptr) {
        Bytes all, packet;
        int count = 0;
        do {
            CHECK(chip.in(1, packet) == Answer::Ack);
            all.insert(all.end(), packet.begin(), packet.end());
            count++;
            CHECK((all.size() <= 0x4000 && packet.size() <= largest));
        } while (packet.size() == largest);
        if (packets)
            *packets = count;
        return all;
    }
    bool nothing_there() {
        Bytes packet;
        return chip.in(1, packet) == Answer::Nak;
    }
    bool stopped_for(const std::string& part) {
        return diag.stopped() && diag.report().detail.find(part) != std::string::npos;
    }
};

Bytes frame(std::size_t size, const Mac& to = kMac, unsigned seed = 1) {
    Bytes f(size);
    for (std::size_t i = 0; i < size; i++)
        f[i] = static_cast<std::uint8_t>(i * 7 + seed);
    std::copy(to.begin(), to.end(), f.begin());
    f[12] = 8;
    f[13] = 0;
    return f;
}
Bytes padded(Bytes f) {
    f.resize(std::max<std::size_t>(f.size(), 60));
    return f;
}
// Ethernet's CRC-32 as it is defined, high bit first.
std::uint32_t wire_crc(ByteSpan data) {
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

struct Got {
    std::uint32_t flags;
    Bytes frame;
};
// A transfer cut up the way the driver does it.
std::vector<Got> parse(const Bytes& data) {
    std::vector<Got> out;
    for (std::size_t at = 0; at < data.size();) {
        CHECK(at + 24 < data.size());
        const std::uint32_t first = rd32(data, at);
        for (unsigned i = 4; i < 24; i += 4)
            CHECK(rd32(data, at + i) == 0);
        const std::size_t length = (first & 0x7FFF) - 4;
        const ByteSpan body = sub(data, at + 24, length + 4);
        Got got{first & ~0x7FFFu, Bytes(body.begin(), body.end() - 4)};
        CHECK(rd32(body, length) == check_sequence(got.frame));
        out.push_back(got);
        const std::size_t end = at + 24 + length + 4;
        if (end == data.size())
            break;
        at = (at + length + 0x23) & ~std::size_t{7};
        CHECK((at == (end + 7) / 8 * 8 && at < data.size()));
    }
    return out;
}

// Frames to send, each behind its header at a multiple of 4; the end is filled up too.
Bytes to_send(const std::vector<Bytes>& frames) {
    Bytes out;
    for (const Bytes& f : frames) {
        const std::size_t at = out.size();
        out.resize(at + 8);
        wr32(out, at, 0xC0000000 | static_cast<std::uint32_t>(f.size()));
        out.insert(out.end(), f.begin(), f.end());
        out.resize((out.size() + 3) / 4 * 4);
    }
    return out;
}

void descriptors() {
    Rig rig(false);
    CHECK((!rig.chip.pulled_up() && !rig.chip.wants_frames()));
    rig.chip.set_powered(true);
    CHECK((rig.chip.pulled_up() && rig.changes == 1));
    CHECK(rig.setup(0x80, 6, 0x100, 0, 18) == Answer::Stall);  // before a bus reset
    rig.chip.begin_bus_reset();
    rig.chip.end_bus_reset();

    CHECK(rig.read(0x80, 6, 0x100, 0, 8).size() == 8);
    rig.nothing(0x00, 5, 7);
    Bytes d = rig.read(0x80, 6, 0x100, 0, 255);
    CHECK((d.size() == 18 && d[0] == 18 && d[1] == 1 && rd16(d, 2) == 0x210 && d[4] == 0 && d[7] == 64));
    CHECK((rd16(d, 8) == 0x0BDA && rd16(d, 10) == 0x8152 && rd16(d, 12) == 0x2000 && d[17] == 2));
    d = rig.read(0x80, 6, 0x200, 0, 255);
    CHECK((d.size() == 39 && d[1] == 2 && rd16(d, 2) == 39 && d[4] == 1 && d[5] == 1 && d[13] == 3 && d[14] == 0xFF));
    const unsigned expected[3][3] = {{0x81, 2, 512}, {0x02, 2, 512}, {0x83, 3, 2}};
    for (std::size_t i = 0; i < 3; i++) {
        const std::size_t at = 18 + 7 * i;
        CHECK((d[at] == 7 && d[at + 1] == 5 && d[at + 2] == expected[i][0] && d[at + 3] == expected[i][1] &&
               rd16(d, at + 4) == expected[i][2]));
    }
    // The second configuration needs two packets, and is as long as it says it is, piece by piece.
    d = rig.read(0x80, 6, 0x201, 0, 255);
    CHECK((d.size() == 80 && rd16(d, 2) == 80 && d[4] == 2 && d[5] == 2));
    std::size_t at = 0;
    while (at < d.size() && d[at])
        at += d[at];
    CHECK(at == d.size());
    CHECK(rig.read(0x80, 6, 0x201, 0, 64).size() == 64);
    CHECK((rig.read(0x80, 6, 0x300, 0, 255) == Bytes{4, 3, 9, 4}));
    d = rig.read(0x80, 6, 0x301, 0x409, 255);
    CHECK((d.size() == 16 && d[0] == 16 && d[1] == 3 && d[2] == 'R'));
    CHECK(rig.read(0x80, 6, 0x302, 0x409, 255).size() == 30);
    d = rig.read(0x80, 6, 0x303, 0x409, 255);  // the address, in digits
    CHECK((d.size() == 26 && d[2] == '0' && d[4] == '2' && d[24] == '5'));
    CHECK((rig.read(0x80, 6, 0x304, 0x409, 255)[2] == 'E' && rig.read(0x80, 6, 0x305, 0x409, 255)[2] == 'C'));
    d = rig.read(0x80, 6, 0x600, 0, 10);
    CHECK((d.size() == 10 && d[1] == 6 && d[8] == 2));
    d = rig.read(0x80, 6, 0xF00, 0, 255);
    CHECK((d.size() == 12 && d[1] == 15 && rd16(d, 2) == 12));

    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{0}));
    rig.nothing(0x00, 9, 1);
    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{1}));
    rig.nothing(0x01, 11, 0);
    rig.nothing(0x02, 1, 0);
    CHECK((rig.read(0x82, 0, 0, 0x81, 2) == Bytes{0, 0}));
    rig.nothing(0x00, 3, 1);  // may wake the host, or not
    CHECK((rig.read(0x80, 0, 0, 0, 2) == Bytes{2, 0}));
    rig.nothing(0x00, 1, 1);
    CHECK((rig.read(0x80, 0, 0, 0, 2) == Bytes{0, 0}));
    CHECK(!rig.diag.stopped());
    rig.chip.begin_bus_reset();  // forgets the configuration
    rig.chip.end_bus_reset();
    CHECK((rig.read(0x80, 8, 0, 0, 1) == Bytes{0}));
}

// Two spaces, byte enables, and accesses of many words.
void registers() {
    Rig rig;
    rig.set(0xCD00, 0x44332211);
    rig.set(0xCD00, 0xAABBCCDD, kPla | 0x5);
    CHECK(rig.get(0xCD00) == 0x44BB22DD);
    rig.set(0xCD00, 0, kPla);  // no byte at all
    CHECK(rig.get(0xCD00) == 0x44BB22DD);
    rig.set(0xCD00, 0x11223344, kPla | 0x88);  // the same enables twice
    CHECK(rig.get(0xCD00) == 0x11BB22DD);

    // The first word has the low enables, the last the high ones, and those between are whole.
    Bytes data(12, 0xEE);
    rig.set(0xF800, 0);
    rig.set(0xF804, 0);
    rig.set(0xF808, 0);
    rig.write(0xF800, kPla | 0x18, data);
    CHECK((rig.get(0xF800) == 0xEE000000 && rig.get(0xF804) == 0xEEEEEEEE && rig.get(0xF808) == 0xEE));
    CHECK(rig.get(0xF800, 0) == 0);  // the other side's memory is another

    // A long write and reads of 64 bytes.
    data.resize(512);
    for (std::size_t i = 0; i < data.size(); i++)
        data[i] = static_cast<std::uint8_t>(i * 13 + (i >> 8));
    rig.write(0xF900, 0xFF, data);
    Bytes back;
    for (unsigned at = 0; at < 512; at += 64) {
        const Bytes part = rig.read(0xC0, 5, 0xF900 + at, 0, 64);
        back.insert(back.end(), part.begin(), part.end());
    }
    CHECK(back == data);
    CHECK(rig.read(0xC0, 5, 0xF900, 0, 512) == data);
    CHECK(rig.get(0xF900) == 0);

    // The revision stays, whatever is written over it.
    CHECK((rig.get(0xE610) >> 16 & 0x7CF0) == 0x4C10);
    rig.set(0xE610, 0x4F000880);
    CHECK(rig.get(0xE610) == 0x4F100880);
    CHECK((rig.get(0xC000) == 0x33221102 && rig.get(0xC004) == 0x5544));
    CHECK(!rig.diag.stopped());
}

// The console driver's order of accesses, as numbers: what it writes, and what it must read back.
void start() {
    Rig rig;
    struct Step {
        char what;  // w: write `value` with index `index`; r: read `index` bytes, of which the first word is `value`
        unsigned at, index;
        std::uint32_t value;
    };
    const Step steps[] = {
        {'w', 0xFC28, 0x1FF, 0},
        {'w', 0xFC2C, 0x1FF, 0},
        {'w', 0xFC30, 0x1FF, 0},
        {'w', 0xFC34, 0x1FF, 0},
        {'w', 0xFC28, 0x0FF, 0},
        {'w', 0xFC2C, 0x0FF, 0},
        {'w', 0xFC30, 0x0FF, 0},
        {'w', 0xFC34, 0x0FF, 0},
        {'w', 0xFC24, 0x1CC, 0},
        {'w', 0xFC24, 0x0CC, 0},
        {'r', 0xE610, 8, 0x4C100000},
        // The patch of the USB side, two bytes at a time, then its entries.
        {'w', 0xF800, 0x033, 0x1234},
        {'w', 0xF800, 0x00C, 0x56780000},
        {'r', 0xF800, 0, 0x56781234},
        {'w', 0xFC24, 0x00C, 0xA0000000},
        {'w', 0xFC28, 0x0FF, 0x3019},
        {'w', 0xFC2C, 0x0FF, 0x024F085F},
        // Reset, thresholds.
        {'w', 0xE810, 0x188, 0x10000000},
        {'r', 0xE810, 4, 0},
        {'w', 0xC014, 0x1CC, 0x05F20000},
        {'w', 0xC0A0, 0x10F, 0x00080002},
        {'w', 0xC0A4, 0x103, 0x38},
        {'w', 0xC0A8, 0x103, 0x48},
        {'w', 0xE618, 0x10F, 0x00400008},
        {'w', 0xE610, 0x10F, 0x4F000880},
        {'w', 0xD408, 0x004, 0x00030000},
        {'w', 0xD40C, 0x00F, 0xFDE80600},
        {'w', 0xD404, 0x00F, 0x80001E11},
        {'w', 0xDE00, 0x10F, 0x1D0000},
        {'r', 0xDE00, 4, 0x801D0000},
        {'w', 0xDE00, 0x10F, 0x801E0050},
        {'r', 0xDE00, 4, 0x001E0050},
        // The address, no wake-up, the link.
        {'r', 0xC000, 4, 0x33221102},
        {'r', 0xC004, 4, 0x5544},
        {'r', 0xC0B4, 8, 0},
        {'w', 0xC0B4, 0x1CC, 0},
        {'r', 0xE820, 4, 0},
        {'w', 0xE820, 0x144, 0},
        {'r', 0xE84C, 4, 0},
        {'w', 0xE84C, 0x188, 0},
        {'w', 0xDE00, 0x10F, 0x10000},
        {'r', 0xDE00, 4, 0x8001782D},
        {'w', 0xDE00, 0x10F, 0},
        {'r', 0xDE00, 4, 0x80003100},
        {'w', 0xDE00, 0x10F, 0x50000},
        {'r', 0xDE00, 4, 0x800541E1},
        {'w', 0xDE00, 0x10F, 0x40000},
        {'r', 0xDE00, 4, 0x800401E1},
        // Open, a multicast list, close.
        {'w', 0xE810, 0x188, 0x04000000},
        {'w', 0xE810, 0x188, 0x0C000000},
        {'r', 0xE858, 4, 0},
        {'w', 0xE858, 0x10F, 0},
        {'r', 0xC010, 8, 0},
        {'w', 0xC010, 0x1FF, 0xA},
        {'w', 0xC010, 0x10F, 0xE},
        {'w', 0xCD00, 0x10F, 1},
        {'w', 0xCD04, 0x10F, 0x80},
        {'r', 0xE810, 4, 0x0C000000},
        {'w', 0xE810, 0x10F, 0x08000000},
        {'w', 0xE810, 0x10F, 0},
        {'w', 0xE858, 0x10F, 0x80000},
        {'r', 0xC010, 4, 0xE},
        {'w', 0xC010, 0x10F, 0x4},
        // Ready to be woken up, and little power.
        {'w', 0xC0B4, 0x1CC, 0x10000},
        {'w', 0xE81C, 0x111, 0xC0},
        {'w', 0xE820, 0x144, 0x20000},
        {'w', 0xE81C, 0x111, 0},
        {'w', 0xE84C, 0x188, 0x80000000},
        {'w', 0xE434, 0x00C, 0x0FA00000},
        {'w', 0xE434, 0x011, 0x19},
        {'r', 0xE434, 0, 0x0FA00019},
        {'r', 0xD428, 0, 0},
        {'w', 0xD428, 0x022, 0x8000},
        {'r', 0xC2F8, 0, 0},
        {'w', 0xC2F8, 0x011, 1},
    };
    for (const Step& s : steps) {
        const std::string which = "step " + std::to_string(&s - steps);
        if (s.what == 'w') {
            rig.set(s.at, s.value, s.index);
        } else {
            const Bytes got = rig.read(0xC0, 5, s.at, s.index ? kPla : 0, s.index ? s.index : 4);
            if (rd32(got, 0) != s.value)
                throw TestFailure(which + " read " + std::to_string(rd32(got, 0)));
        }
        if (rig.diag.stopped())
            throw TestFailure(which + " stopped: " + rig.diag.report().detail);
    }
}

void phy() {
    Rig rig;
    CHECK((rig.phy(0) == 0x3100 && rig.phy(1) == 0x782D && rig.phy(4) == 0x1E1 && rig.phy(5) == 0x41E1));
    // The status bit remembers a loss until it is read, even if the cable is back.
    rig.chip.set_cable(false);
    rig.chip.set_cable(true);
    CHECK(rig.phy(1) == 0x7829);
    CHECK(rig.phy(1) == 0x782D);
    rig.chip.set_cable(false);
    CHECK((rig.phy(1) == 0x7809 && rig.phy(1) == 0x7809 && rig.phy(5) == 0));
    rig.chip.set_cable(true);
    rig.phy(1);
    rig.phy(0, 0x2100);  // 100 full, forced
    CHECK((rig.phy(0) == 0x2100 && rig.phy(1) == 0x780D && rig.phy(5) == 0));
    rig.phy(4, 0x41);
    CHECK(rig.phy(4) == 0x41);
    rig.phy(0, 0x1200);
    CHECK(rig.phy(0) == 0x1000);  // the restart bit is over
    rig.phy(30, 0x50);
    CHECK((rig.phy(30) == 0x50 && rig.phy(29) == 0));
    rig.phy(0, 0x800);  // power down
    CHECK(rig.phy(1) == 0x7809);
    rig.phy(0, 0xB300);  // reset
    CHECK((rig.phy(0) == 0x3100 && rig.phy(4) == 0x1E1 && rig.phy(30) == 0));

    // If the link takes time: 1.284 s, and 84 ms after a cable that comes.
    constexpr Picoseconds kMs = 1'000'000'000;
    Scheduler clock;
    Rig slow(false);
    slow.chip.take_time(clock, [&] { return clock.now(); }, [] {});
    slow.chip.set_powered(true);
    slow.chip.set_cable(true);
    slow.enumerate();
    clock.advance(83 * kMs);
    CHECK(slow.phy(1) == 0x7809);
    clock.advance(2 * kMs);
    CHECK(slow.phy(1) == 0x782D);
    for (const std::uint16_t again : {std::uint16_t{0x1200}, std::uint16_t{0x8000}}) {
        slow.phy(0, again);
        clock.advance(1283 * kMs);
        CHECK(slow.phy(1) == 0x7809);
        clock.advance(2 * kMs);
        CHECK(slow.phy(1) == 0x782D);
    }
    slow.chip.set_powered(false);
    CHECK(clock.until_next_event() == UINT64_MAX);
    CHECK(rig.phy(1) == 0x782D);
    CHECK(!rig.diag.stopped());
}

void send() {
    Rig rig;
    rig.open();
    const std::vector<Bytes> frames = {frame(14, kAll), frame(61, kMac, 2), frame(1514, kMac, 3), frame(60, kMac, 4)};
    rig.send(to_send(frames));
    CHECK(rig.sent.size() == 4);
    for (std::size_t i = 0; i < 4; i++)
        CHECK(rig.sent[i] == padded(frames[i]));
    // A transfer of whole packets without an empty one behind it: the next begins with a header.
    rig.sent.clear();
    const Bytes even = to_send({frame(504)});
    CHECK(even.size() == 512);
    rig.send(even);
    rig.send(even);
    rig.send(to_send({frame(100)}));
    CHECK((rig.sent.size() == 3 && rig.sent[1] == frame(504) && rig.sent[2] == frame(100)));
    CHECK(rig.chip.out(2, {}) == Answer::Ack);
    // Filled up into the next packet.
    rig.send(to_send({frame(501), frame(70)}));
    rig.send(to_send({frame(505), frame(70)}));
    CHECK((rig.sent.size() == 7 && rig.sent[4] == frame(70) && rig.sent[5] == frame(505) && rig.sent[6] == frame(70)));
    // Without a cable it is lost.
    rig.chip.set_cable(false);
    rig.send(to_send({frame(100)}));
    CHECK((rig.sent.size() == 7 && !rig.diag.stopped()));
}

void receive() {
    Rig rig;
    rig.chip.receive(frame(100));  // receiving is off
    rig.open(0xE);
    rig.set(0xCD00, ~0u);
    rig.set(0xCD04, ~0u);
    CHECK(rig.nothing_there());
    rig.changes = 0;
    rig.chip.receive(frame(20));
    CHECK(rig.changes == 1);
    std::vector<Got> got = parse(rig.transfer());
    CHECK((got.size() == 1 && got[0].flags == 0 && got[0].frame == padded(frame(20))));
    CHECK((rig.nothing_there() && rig.changes == 1));

    // Several in one transfer.
    const Mac group = {1, 0, 0x5E, 0, 0, 1};
    const std::vector<Bytes> frames = {frame(61, kMac, 2), frame(200, kAll, 3), frame(75, group, 4),
                                       frame(1514, kMac, 5)};
    for (const Bytes& f : frames)
        rig.chip.receive(f);
    CHECK(rig.changes == 2);  // once is enough
    got = parse(rig.transfer());
    CHECK(got.size() == 4);
    const std::uint32_t flags[] = {0, 0x40000, 0x100000, 0};
    for (std::size_t i = 0; i < 4; i++)
        CHECK((got[i].frame == frames[i] && got[i].flags == flags[i]));

    // A transfer of whole packets has an empty one behind it.
    rig.chip.receive(frame(512 - 28));
    int packets = 0;
    CHECK((rig.transfer(&packets).size() == 512 && packets == 2));
    CHECK(rig.nothing_there());

    // Longer than the register says, check sequence included.
    rig.set(0xC014, 101u << 16, kPla | 0xCC);
    rig.chip.receive(frame(98));
    CHECK(rig.nothing_there());
    rig.chip.receive(frame(97));
    CHECK(!rig.nothing_there());
    CHECK((rig.chip.dropped() == 0 && !rig.diag.stopped()));
}

void filter() {
    Rig rig;
    const Mac other = {0x02, 0x11, 0x22, 0x33, 0x44, 0x56};
    const auto let_in = [&rig](const Mac& to) {
        rig.chip.receive(frame(80, to));
        Bytes packet;
        if (rig.chip.in(1, packet) == Answer::Nak)
            return false;
        CHECK(parse(packet).size() == 1);
        return true;
    };
    std::vector<Mac> groups;
    for (unsigned i = 0; i < 40; i++)
        groups.push_back(
            {0x01, 0x00, 0x5E, 0x00, static_cast<std::uint8_t>(i * 5), static_cast<std::uint8_t>(i * 11 + 1)});

    rig.open(0);
    CHECK((!let_in(kMac) && !let_in(kAll) && !let_in(other) && !let_in(groups[0])));
    rig.set(0xC010, 2);
    CHECK((let_in(kMac) && !let_in(kAll) && !let_in(other)));
    rig.set(0xC010, 8);
    CHECK((!let_in(kMac) && let_in(kAll)));
    rig.set(0xC010, 1);
    CHECK((let_in(kMac) && let_in(kAll) && let_in(other) && let_in(groups[0])));
    rig.set(0xC010, 0xE);
    CHECK(!let_in(groups[0]));  // nothing in the table yet
    // The table as the driver makes it: the CRC's top six bits, its two halves exchanged, each with its bytes turned
    // round.
    bool low = false, high = false;
    for (const Mac& group : groups) {
        std::uint32_t half[2] = {};
        const std::uint32_t crc = wire_crc(group);
        half[crc >> 31] |= 1u << (crc >> 26 & 31);
        (crc >> 31 ? high : low) = true;
        const auto turned = [](std::uint32_t v) { return v << 24 | (v & 0xFF00) << 8 | (v >> 8 & 0xFF00) | v >> 24; };
        rig.set(0xCD00, turned(half[1]));
        rig.set(0xCD04, turned(half[0]));
        for (const Mac& to : groups)
            CHECK(let_in(to) == (wire_crc(to) >> 26 == crc >> 26));
    }
    CHECK((low && high && !rig.diag.stopped()));
}

void queue() {
    Rig rig;
    rig.open();
    // 1514 bytes take 1544 of the queue: ten fit into 16 KB.
    for (unsigned i = 0; i < 12; i++)
        rig.chip.receive(frame(1514, kMac, i));
    CHECK(rig.chip.dropped() == 2);
    // A transfer is over with the first frame that brings it to 12 KB; the rest is the next one's.
    std::vector<Got> got = parse(rig.transfer());
    CHECK(got.size() == 8);
    for (unsigned i = 0; i < 8; i++)
        CHECK(got[i].frame == frame(1514, kMac, i));
    got = parse(rig.transfer());
    CHECK((got.size() == 2 && got[1].frame == frame(1514, kMac, 9) && rig.nothing_there()));
    // It is empty again.
    for (unsigned i = 0; i < 10; i++)
        rig.chip.receive(frame(1514));
    CHECK(rig.chip.dropped() == 2);
    // Reset: nothing is left, and receiving is off.
    Bytes packet;
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.size() == 512));
    rig.set8(0xE813, 0x10);
    CHECK((rig.get(0xE810) == 0 && rig.nothing_there()));
    rig.chip.receive(frame(100));
    CHECK(rig.nothing_there());
    rig.open();
    for (unsigned i = 0; i < 10; i++)
        rig.chip.receive(frame(1514));
    CHECK((rig.chip.dropped() == 2 && rig.get(0xC010) == 0xA));
    // Without a threshold each transfer has one frame.
    rig.set(0xD40C, 0, kWhole);
    CHECK(parse(rig.transfer()).size() == 1);
    CHECK(!rig.diag.stopped());
}

void gate() {
    Rig rig;
    rig.open();
    CHECK(rig.nothing_there());
    rig.changes = 0;
    rig.set(0xE858, 0x80000);
    rig.chip.receive(frame(100));
    CHECK((rig.nothing_there() && rig.changes == 0));
    rig.set(0xE858, 0);
    CHECK(rig.changes == 1);
    CHECK(parse(rig.transfer())[0].frame == frame(100));
    // The chip keeps what comes while the console sleeps, and this one has no use for it.
    rig.set(0xE84C, 0x80000000, kPla | 0x88);
    rig.chip.receive(frame(100));
    rig.set(0xE84C, 0, kPla | 0x88);
    CHECK((rig.nothing_there() && !rig.diag.stopped()));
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
    CHECK((slow.size() == 39 && rd16(slow, 22) == 64 && rd16(slow, 29) == 64 && rd16(slow, 36) == 2 && slow[38] == 16));
    const Bytes other = rig.read(0x80, 6, 0x201, 0, 80);
    CHECK((rd16(other, 80 - 10) == 64 && rd16(other, 80 - 3) == 64));
    rig.open();
    // Every size that ends at a packet's end or beside it, both ways.
    for (std::size_t size : {60, 99, 100, 101, 119, 120, 121, 500, 1514}) {
        const Bytes f = frame(size);
        rig.sent.clear();
        rig.send(to_send({f}));
        CHECK((rig.sent.size() == 1 && rig.sent[0] == f));
        rig.chip.receive(f);
        int packets = 0;
        const Bytes got = rig.transfer(&packets);
        CHECK((got.size() == size + 28 && packets == static_cast<int>(got.size() / 64) + 1));
        CHECK(parse(got)[0].frame == f);
    }
    for (unsigned i = 0; i < 10; i++)
        rig.chip.receive(frame(1514, kMac, i));
    CHECK((parse(rig.transfer()).size() == 8 && parse(rig.transfer()).size() == 2 && !rig.diag.stopped()));
    CHECK(rig.chip.out(2, Bytes(65)) == Answer::Stall);
    CHECK(rig.stopped_for("OUT of 65 bytes"));
    // The next reset of the bus finds a high speed host again.
    rig.enumerate();
    CHECK(rd16(rig.read(0x80, 6, 0x200, 0, 39), 22) == 512);
}

void unknown() {
    const auto stops = [](const char* why, const std::function<void(Rig&)>& what) {
        Rig rig;
        rig.open();
        CHECK(!rig.diag.stopped());
        what(rig);
        if (!rig.stopped_for(why) || !rig.stopped_for("rtl8152"))
            throw TestFailure(std::string("no stop for: ") + why);
    };
    stops("read of register PLA 0xC020", [](Rig& r) { r.get(0xC020); });
    stops("read of register USB 0xC010", [](Rig& r) { r.get(0xC010, 0); });
    stops("read of register PLA 0xFC38", [](Rig& r) { r.get(0xFC38); });
    stops("write of register PLA 0xDD00", [](Rig& r) { r.set(0xDD00, 0); });
    stops("PLA 0xC010, bits 0x10", [](Rig& r) { r.set(0xC010, 0x1A); });
    stops("PLA 0xC000, bits 0x1", [](Rig& r) { r.set(0xC000, 1); });
    stops("USB 0xD404, bits 0x100000", [](Rig& r) { r.set(0xD404, 0x00100000, kWhole); });
    stops("byte enables 0x21", [](Rig& r) { r.set(0xCD00, 0, kPla | 0x21); });
    stops("read of PHY register 2", [](Rig& r) { r.phy(2); });
    stops("write of PHY register 3", [](Rig& r) { r.phy(3, 0); });
    stops("PHY basic control 0x4000", [](Rig& r) { r.phy(0, 0x4000); });
    const auto refused = [&stops](const char* why, unsigned type, unsigned request, unsigned value, unsigned index,
                                  unsigned length) {
        stops(why, [=](Rig& r) { CHECK(r.setup(type, request, value, index, length) == Answer::Stall); });
    };
    refused("0xC002", 0xC0, 5, 0xC002, kPla, 4);
    refused("6 bytes", 0xC0, 5, 0xC000, kPla, 6);
    refused("0 bytes", 0xC0, 5, 0xC000, kPla, 0);
    refused("516 bytes", 0xC0, 5, 0xF800, kPla, 516);
    refused("0xFFFC", 0x40, 5, 0xFFFC, kPla, 8);
    refused("index 0x200", 0x40, 5, 0xC000, 0x200, 4);
    refused("request 0x40 0x6", 0x40, 6, 0, 0, 4);
    refused("value 0x2", 0x00, 9, 2, 0, 0);  // the CDC configuration
    refused("descriptor 0x202", 0x80, 6, 0x202, 0, 9);
    stops("write with 5 bytes", [](Rig& r) {
        CHECK(r.setup(0x40, 5, 0xCD00, kPla | 0xFF, 8) == Answer::Ack);
        CHECK(r.chip.out(0, Bytes(5)) == Answer::Stall);
    });
    stops("write with 8 bytes", [](Rig& r) {
        CHECK(r.setup(0x40, 5, 0xCD00, kPla | 0xFF, 4) == Answer::Ack);
        CHECK(r.chip.out(0, Bytes(8)) == Answer::Stall);
    });

    const auto header = [&stops](const char* why, std::uint32_t first, std::uint32_t second) {
        stops(why, [=](Rig& r) {
            Bytes data(8 + 100);
            wr32(data, 0, first);
            wr32(data, 4, second);
            r.send(data);
            CHECK(r.sent.empty());
        });
    };
    header("several pieces", 0x80000000 | 100, 0);
    header("several pieces", 0x40000000 | 100, 0);
    header("options 0x40000000", 0xC0000000 | 100, 0x40000000);
    header("frame of 13", 0xC0000000 | 13, 0);
    header("frame of 1519", 0xC0000000 | 1519, 0);
    header("ends inside a frame", 0xC0000000 | 101, 0);
    stops("sending is off", [](Rig& r) {
        r.set(0xE810, 0x08000000);
        r.send(to_send({frame(100)}));
    });
    stops("a frame of 13 bytes from the wire", [](Rig& r) { r.chip.receive(Bytes(13)); });
    stops("a frame of 1519 bytes from the wire", [](Rig& r) { r.chip.receive(Bytes(1519)); });
    Bytes packet;
    stops("IN on endpoint 3", [&](Rig& r) { CHECK(r.chip.in(3, packet) == Answer::Stall); });
    stops("on endpoint 1", [](Rig& r) { CHECK(r.chip.out(1, Bytes(4)) == Answer::Stall); });
    stops("before a configuration", [&](Rig& r) {
        r.nothing(0, 9, 0);
        CHECK(r.chip.in(1, packet) == Answer::Stall);
    });
}

void power() {
    Rig rig;
    rig.open();
    rig.phy(0, 0x2100);
    rig.set(0xF800, 0x1234);
    rig.chip.receive(frame(100));
    // A bus reset leaves the chip as it is.
    Bytes packet;
    rig.enumerate();
    CHECK((rig.get(0xE810) == 0x0C000000 && rig.get(0xF800) == 0x1234 && rig.phy(0) == 0x2100));
    CHECK(parse(rig.transfer()).size() == 1);
    // One in the middle of a transfer: no half of a frame comes afterwards, either way.
    rig.chip.receive(frame(1000));
    CHECK((rig.chip.in(1, packet) == Answer::Ack && packet.size() == 512));
    CHECK(rig.chip.out(2, ByteSpan(to_send({frame(1000)})).first(512)) == Answer::Ack);
    rig.enumerate();
    CHECK(rig.nothing_there());
    rig.send(to_send({frame(100)}));
    CHECK((rig.sent.size() == 1 && rig.sent[0] == frame(100)));

    rig.chip.receive(frame(100));
    rig.changes = 0;
    rig.chip.set_powered(false);
    CHECK((rig.changes == 1 && !rig.chip.pulled_up()));
    CHECK((rig.chip.in(1, packet) == Answer::Stall && rig.chip.out(2, {}) == Answer::Stall));
    rig.chip.receive(frame(100));
    rig.chip.set_powered(true);
    CHECK(rig.setup(0x80, 6, 0x100, 0, 18) == Answer::Stall);
    rig.enumerate();
    CHECK((rig.nothing_there() && rig.get(0xE810) == 0 && rig.get(0xC010) == 0 && rig.get(0xF800) == 0 &&
           rig.phy(0) == 0x3100));
    CHECK((rig.get(0xC000) == 0x33221102 && rig.get(0xD40C, 0) == 0));
    CHECK(!rig.diag.stopped());
}

}  // namespace

void register_rtl8152_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["rtl8152_descriptors"] = descriptors;
    tests["rtl8152_registers"] = registers;
    tests["rtl8152_start"] = start;
    tests["rtl8152_phy"] = phy;
    tests["rtl8152_send"] = send;
    tests["rtl8152_receive"] = receive;
    tests["rtl8152_filter"] = filter;
    tests["rtl8152_queue"] = queue;
    tests["rtl8152_gate"] = gate;
    tests["rtl8152_full_speed"] = full_speed;
    tests["rtl8152_unknown"] = unknown;
    tests["rtl8152_power"] = power;
}
