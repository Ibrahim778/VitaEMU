// The VIP's start code scanner and bitstream unit, with streams written by hand.
#include <deque>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "core/device.h"
#include "hw/vip/vip_bits.h"
#include "hw/vip/vip_scanner.h"
#include "hw/vip/vip_slice_data.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

using Data = std::vector<std::uint8_t>;

struct Writer {
    Data bytes;
    unsigned used = 0;

    Writer& bit(unsigned b) {
        if (!used)
            bytes.push_back(0);
        bytes.back() = static_cast<std::uint8_t>(bytes.back() | (b & 1) << (7 - used));
        used = (used + 1) & 7;
        return *this;
    }
    Writer& u(std::uint32_t value, unsigned count) {
        while (count--)
            bit(value >> count);
        return *this;
    }
    Writer& ue(std::uint32_t value) {
        unsigned n = 0;
        while ((value + 1) >> (n + 1))
            n++;
        return u(0, n).u(value + 1, n + 1);
    }
    Writer& se(int value) { return ue(static_cast<std::uint32_t>(value > 0 ? 2 * value - 1 : -2 * value)); }
    Data end() {
        bit(1);
        used = 0;
        return bytes;
    }
};

// A NAL unit behind a start code, with emulation prevention.
Data unit(unsigned header, const Data& rbsp) {
    Data out{0, 0, 0, 1, static_cast<std::uint8_t>(header)};
    unsigned zeros = 0;
    for (std::uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(b);
        zeros = b ? 0 : zeros + 1;
    }
    return out;
}

// The unit as fw1 uses it: the read stream refilled and the write stream emptied by its
// interrupts, one at a time.
struct Rig {
    Data bank = Data(0x10000), stream, out;
    std::deque<int> events;  // 0 finished, 1 + half read, 3 + half write
    std::size_t cursor = 0, start = 0, length = 0;
    unsigned refills = 0, drains = 0;
    VipBits bits{
        bank, [this] { events.push_back(0); },
        [this](bool write_stream, unsigned half) { events.push_back(1 + 2 * write_stream + static_cast<int>(half)); }};

    std::uint8_t& core(std::size_t at) { return bank[at ^ 7]; }
    std::uint32_t word(std::size_t at) {
        return std::uint32_t{core(at)} << 24 | core(at + 1) << 16 | core(at + 2) << 8 | core(at + 3);
    }
    std::uint32_t parsed(unsigned i) { return word(0x800 + 4 * i); }
    void w(unsigned reg, std::uint32_t value) { bits.write(reg, value); }
    std::uint32_t r(unsigned reg) { return bits.read(reg); }

    void load(std::size_t at, std::size_t size) {
        for (std::size_t i = 0; i < size; i++, cursor++)
            core(at + i) = cursor < stream.size() ? stream[cursor] : 0xa5;
    }
    // The unit at `offset` in its first eight bytes, started as startRecord does: its NAL
    // header's byte is returned.
    unsigned open(const Data& nal, unsigned offset = 0) {
        stream.assign(offset, 0xff);
        stream.insert(stream.end(), nal.begin(), nal.end());
        length = stream.size();
        events.clear();
        out.clear();
        refills = drains = 0;
        w(0x7000, 0);
        w(0x7000, 1);
        w(0x7002, 0x7c);
        for (unsigned reg = 0x701c; reg <= 0x701f; reg++)
            w(reg, 1);
        w(0x7020, 0);
        w(0x7017, static_cast<std::uint32_t>(length * 8));
        cursor = 0;
        load(0, 1024);
        w(0x7001, 2);
        for (unsigned i = 0; i < offset; i++)
            core(i) = 0xff;
        if (offset & 3)
            read((offset & 3) * 8);
        if (offset >= 4)
            read(32);
        CHECK(read(32) == 1);
        return read(8);
    }
    std::uint32_t read(unsigned count) {
        w(0x7018, count);
        w(0x7001, 4);
        CHECK(r(0x7001) == 0);
        return r(0x7019);
    }
    std::uint32_t golomb(bool is_signed = false) {
        w(0x7018, is_signed);
        w(0x7001, 5);
        return r(0x7019);
    }
    void interrupt(int event) {
        if (event <= 2) {
            const unsigned half = refills++ & 1;
            CHECK(half == static_cast<unsigned>(event - 1));
            load(512 * half, 512);
            w(0x701c + half, 1);
        } else {
            const unsigned half = drains++ & 1;
            CHECK(half == static_cast<unsigned>(event - 3));
            for (unsigned i = 0; i < 512; i++)
                out.push_back(core(0x400 + 512 * half + i));
            w(0x701e + half, 1);
        }
    }
    void run(std::uint32_t command) {
        w(0x7001, command);
        for (;;) {
            CHECK(!events.empty());
            const int event = events.front();
            events.pop_front();
            if (!event)
                break;
            interrupt(event);
        }
        CHECK(r(0x7001) == 0);
        for (int left : events)
            CHECK(left < 3);
    }
    // cavlcStopped and cabacStopped: the last half's words after the drained ones, and the
    // slice data's size in bytes.
    std::size_t end_data(bool cabac) {
        const std::uint32_t status = r(0x7003), written = r(0x7021), last = status & 31;
        const std::size_t half = written >> 7 & 1, words = (written & 0x7f) + 1;
        CHECK(half == drains % 2);
        for (std::size_t i = 0; i < 4 * words; i++)
            out.push_back(core(0x400 + 512 * half + i));
        const std::size_t bytes = !last ? 4 : (last >> 3) + (cabac && (status & 7));
        return drains * 512 + words * 4 - 4 + bytes;
    }
};

// ---- the scanner

struct Scan {
    Data ram = Data(0x2000);
    unsigned finishes = 0;
    Data other = Data(0x400);
    VipScanner scanner{ram, other, [this] { finishes++; }};
    Scan() { scanner.write(0x9000, 1); }
    void put(std::uint32_t at, std::initializer_list<int> bytes) {
        for (int b : bytes)
            ram[(at++ & 0x1fff) ^ 7] = static_cast<std::uint8_t>(b);
    }
    std::uint8_t byte(std::uint32_t at) { return ram[at ^ 7]; }
    std::uint32_t run(std::uint32_t mode, std::uint32_t read, std::uint32_t end) {
        scanner.write(0x9002, mode);
        scanner.write(0x9003, read);
        scanner.write(0x9004, end);
        scanner.write(0x9001, 1);
        CHECK(scanner.read(0x9001) == 0);
        return scanner.read(0x9010);
    }
    std::uint32_t at() { return scanner.read(0x9003); }
};

void vip_scanner() {
    {
        Scan s;  // a start code, three zeros, and a range without either
        s.put(0x10, {5, 0, 0, 1, 0x67, 9, 0, 0, 0, 0, 1, 1, 7});
        CHECK(s.run(0x30, 0x10, 0x1d) == 0x21 && s.at() == 0x14);
        CHECK(s.run(0x30, 0x15, 0x1d) == 0x11 && s.at() == 0x19);
        // Nothing of a find is held: fw1 goes back and scans the same zeros again.
        CHECK(s.scanner.read(0x9011) == 0x10);
        CHECK(s.run(0x30, 0x17, 0x1d) == 0x11 && s.at() == 0x1a);
        CHECK(s.run(0x30, 0x18, 0x1d) == 0x21 && s.at() == 0x1b);
        CHECK(s.run(0x30, 0x1b, 0x1d) == 1 && s.at() == 0x1d);  // a header of 01 is not another code
        CHECK(s.finishes == 5);
    }
    {
        Scan s;  // a code across two ranges, the second elsewhere in the window, saved and put back
        s.put(0x1ffe, {0, 0});
        CHECK(s.run(0x30, 0x1ffe, 0) == 1 && s.at() == 0);
        const std::uint32_t config = s.scanner.read(0x9011);
        s.scanner.write(0x9011, 0x100);
        s.scanner.write(0x9000, 0);
        s.scanner.write(0x9000, 1);
        s.scanner.write(0x9011, config);
        CHECK((config >> 9) == 2);  // two zeros held back
        s.put(0x40, {1, 0x65});
        CHECK(s.run(0x30, 0x40, 0x42) == 0x21 && s.at() == 0x41);
    }
    {
        Scan s;  // search and copy: the code goes out too; then a plain copy
        s.put(0x100, {3, 0, 0, 1, 0xe0});
        s.scanner.write(0x9005, 0x800);
        CHECK(s.run(0x32, 0x100, 0x105) == 0x21 && s.scanner.read(0x9005) == 0x804);
        CHECK(s.byte(0x800) == 3 && s.byte(0x803) == 1);
        s.scanner.write(0x9005, 0x900);
        CHECK(s.run(2, 0x100, 0x105) == 1 && s.byte(0x904) == 0xe0 && s.scanner.read(0x9005) == 0x905);
    }
    {
        Data other(0x2000), ram(0x400);  // fw2: a code with the byte after it, then the next code
        VipScanner s{other, ram, {}};    // bit 16 of a place chooses the second window
        std::uint32_t at = 0;
        for (int b : {9, 0, 0, 0, 1, 0x68, 4, 0, 0, 1, 0x65, 0, 0, 0, 2})
            ram[at++ ^ 7] = static_cast<std::uint8_t>(b);
        s.write(0x9000, 1);
        s.write(0x9006, 1);
        s.write(0x9008, 0xff);
        s.write(0x9002, 5);
        s.write(0x9003, 0x10000);
        s.write(0x9004, 0x1000f);
        s.write(0x9001, 1);
        CHECK(s.read(0x9010) == 0x21 && s.read(0x9003) == 0x10006);
        s.write(0x9002, 0x34);
        s.write(0x9001, 1);  // the next code is found, and the header after it by mode 5
        CHECK(s.read(0x9010) == 0x21 && s.read(0x9003) == 0x1000a);
        s.write(0x9002, 5);
        s.write(0x9001, 1);
        CHECK(s.read(0x9010) == 0x21 && s.read(0x9003) == 0x1000b);
        s.write(0x9002, 0x34);
        s.write(0x9001, 1);
        CHECK(s.read(0x9010) == 0x11 && s.read(0x9003) == 0x1000e);
        // A code after zeros that ended a unit: they still count, also when the state was put away.
        std::uint32_t put = 0x80;
        for (int b : {4, 0, 0, 0, 1, 0x67, 0, 0, 0, 0, 1, 0x65})
            ram[put++ ^ 7] = static_cast<std::uint8_t>(b);
        for (const std::uint32_t from : {0x10080u, 0x10086u}) {
            s.write(0x9011, 0x10);
            s.write(0x9002, 0x34);
            s.write(0x9003, from);
            s.write(0x9004, 0x1008c);
            s.write(0x9001, 1);
            CHECK(s.read(0x9010) == 0x11);
            const std::uint32_t kept = s.read(0x9011);
            s.write(0x9011, kept);
            s.write(0x9002, 5);
            s.write(0x9001, 1);
            CHECK(s.read(0x9010) == 0x21 && s.read(0x9003) == (from == 0x10080 ? 0x10086u : 0x1008cu));
        }
        // A code's header that is in the next piece.
        s.write(0x9011, 0x10);
        ram[0x20 ^ 7] = 0;
        ram[0x21 ^ 7] = 0;
        ram[0x22 ^ 7] = 1;
        ram[0x40 ^ 7] = 0x41;
        s.write(0x9002, 0x34);
        s.write(0x9003, 0x10020);
        s.write(0x9004, 0x10023);
        s.write(0x9001, 1);
        CHECK(s.read(0x9010) == 0x21 && (s.read(0x9011) & 0x1f) == 3);
        s.write(0x9002, 5);
        s.write(0x9003, 0x10040);
        s.write(0x9004, 0x10042);
        s.write(0x9001, 1);
        CHECK(s.read(0x9010) == 0x21 && s.read(0x9003) == 0x10041 && (s.read(0x9011) & 0x1f) != 3);
        // Only a code whose header is the one asked for, but for the bits left out; what goes by is copied.
        at = 0x100;
        for (int b : {0, 0, 1, 0xc0, 0, 0, 1, 0, 0, 1, 0xe3, 7})
            ram[at++ ^ 7] = static_cast<std::uint8_t>(b);
        s.write(0x9011, 0x10);
        s.write(0x9002, 7);
        s.write(0x9003, 0x10100);
        s.write(0x9004, 0x1010c);
        s.write(0x9005, 0x10200);
        s.write(0x9007, 0xe0);
        s.write(0x9008, 0x0f);
        s.write(0x9001, 1);
        CHECK(s.read(0x9010) == 0x21 && s.read(0x9003) == 0x1010b && s.read(0x9005) == 0x1020b);
        CHECK(ram[0x20a ^ 7] == 0xe3 && ram[0x203 ^ 7] == 0xc0);
        s.write(0x9006, 2);
        CHECK(throws<UnmappedOffset>([&] { s.write(0x9001, 1); }));
        s.write(0x9006, 1);
        CHECK(throws<UnmappedOffset>([&] {
            s.write(0x9002, 6);
            s.write(0x9001, 1);
        }));
        CHECK(throws<UnmappedOffset>([&] { s.read(0x9012); }));
    }
}

// ---- the bitstream unit

void vip_bits_reads() {
    Rig rig;
    Writer w;
    w.u(0x5a, 8).u(0x12345678, 32).ue(0).ue(300).se(-7).u(0, 32).u(0xfeed, 16);
    CHECK(rig.open(unit(0x67, w.end()), 5) == 0x67);
    const std::uint32_t left = rig.r(0x7017);
    CHECK(rig.read(8) == 0x5a);
    CHECK(left < rig.length * 8 && rig.r(0x7017) == left - 8);  // what is not taken from the buffer yet
    CHECK(rig.read(32) == 0x12345678);
    CHECK(rig.golomb() == 0 && rig.r(0x701a) == 1);
    CHECK(rig.golomb() == 300 && rig.r(0x701a) == 17);
    CHECK(rig.golomb(true) == static_cast<std::uint32_t>(-7) && rig.r(0x701a) == 7);
    CHECK(rig.read(32) == 0);  // over emulation prevention
    CHECK(rig.r(0x701b) == 1);
    CHECK(rig.read(16) == 0xfeed);
    CHECK(rig.r(0x701b) == 0);  // only the stop bit is left
    CHECK(rig.read(32) >> 25 == 0x40);
    CHECK(rig.r(0x7017) == 0);
    // 7020: the words taken; written back after the same bytes are loaded again, the next bit
    // is the same one.
    Data many(1600);
    for (std::size_t i = 0; i < many.size(); i++)
        many[i] = static_cast<std::uint8_t>(i * 7 + 1);
    Writer long_one;
    for (std::uint8_t b : many)
        long_one.u(b, 8);
    rig.open(unit(0x06, long_one.end()));
    for (unsigned i = 0; i < 150; i++)
        rig.read(32);
    const std::uint32_t words = rig.r(0x7020);
    CHECK(words == (5 + 600) / 4);
    rig.cursor = (words & 0xfe) * 4;
    rig.w(0x7020, words & 1);
    rig.load(0, 1024);
    CHECK(rig.read(8) == many[600]);
    CHECK(rig.r(0x7020) == (words & 1));
}

// seq_parameter_set_data up to the VUI flag, High profile with two scaling lists.
Data sps() {
    Writer w;
    w.u(100, 8).u(0, 8).u(41, 8).ue(3).ue(1).ue(0).ue(0).u(0, 1).u(1, 1);
    w.u(1, 1).se(8).se(-16);  // list 0: 16, then "as the last" from the second entry on
    w.u(1, 1).se(-8);         // list 1: the default list
    w.u(0, 6);
    w.ue(5).ue(1).u(1, 1).se(-3).se(2).ue(2).se(100).se(-100);  // picture order count type 1
    w.ue(4).u(0, 1).ue(44).ue(35).u(0, 1).u(1, 1).u(1, 1);
    w.u(1, 1).ue(1).ue(2).ue(3).ue(4);  // cropping
    w.u(1, 1).u(1, 1).u(0, 7);          // a VUI with an aspect ratio
    return unit(0x67, w.end());
}

void vip_bits_parameters() {
    Rig rig;
    rig.open(sps(), 3);
    rig.run(9);
    CHECK(rig.r(0x7003) == 0);
    CHECK(rig.parsed(0) == (3u << 30 | 100u << 22 | 41u << 10 | 3u << 2 | 1));
    CHECK(rig.parsed(1) == (5u << 28 | 1u << 26 | 1u << 21 | 2u << 13));
    CHECK(rig.parsed(2) == static_cast<std::uint32_t>(-3) && rig.parsed(3) == 2);
    CHECK(rig.parsed(4) == (4u << 27 | 44u << 16 | 35u << 8 | 1u << 3 | 1u << 2 | 2 | 1));
    CHECK(rig.parsed(5) == (1u << 21 | 2u << 5) && rig.parsed(6) == (3u << 21 | 4u << 5));
    CHECK(rig.parsed(7) == 3u << 30);  // lists 0 and 1 are there
    CHECK(rig.parsed(8) == (8u << 24 | 0xf0u << 16) && rig.parsed(9) == 0 && rig.parsed(12) == 0xf8u << 24);
    CHECK(rig.parsed(64) == 100 && rig.parsed(65) == static_cast<std::uint32_t>(-100) && rig.parsed(318) == 0);
    CHECK(rig.read(8) == 0x80);  // the VUI's first bits are next

    Writer p;
    p.ue(7).ue(3).u(1, 1).u(1, 1).ue(0).ue(2).ue(1).u(1, 1).u(1, 2).se(-4).se(0).se(-2).u(1, 1).u(1, 1).u(0, 1);
    Writer high = p;
    rig.open(unit(0x68, p.end()));
    rig.run(0xa);
    CHECK(rig.r(0x7003) == 0);
    CHECK(rig.parsed(0) == (7u << 23 | 3u << 15 | 1u << 14 | 1u << 13 | 2u << 8 | 1u << 3));
    CHECK(rig.parsed(1) == (1u << 31 | 1u << 29 | 0x3cu << 23 | 0x1eu << 18 | 1u << 17 | 1u << 15 | 0x1eu << 10));

    high.u(1, 1).u(1, 1).u(0, 6).u(1, 1).se(-8).u(0, 1).se(5);  // 8x8 transform, the first 8x8 list
    rig.open(unit(0x68, high.end()), 6);
    rig.run(0xa);
    CHECK(rig.parsed(0) >> 31 == 1 && rig.parsed(2) == 1u << 25);
    CHECK(rig.parsed(1) ==
          (1u << 31 | 1u << 29 | 0x3cu << 23 | 0x1eu << 18 | 1u << 17 | 1u << 16 | 1u << 15 | 5u << 10));
    CHECK(rig.parsed(2 + 1 + 24) == 0xf8u << 24);
}

// 7013: CAVLC or CABAC, chroma, frame_num of 4 bits, frames only, POC type 0 of 4 bits, with
// weights in P and explicit ones in B, deblocking syntax, 4 and 2 references by default.
std::uint32_t setup(bool cabac) {
    return 1u << 27 | 1u << 22 | (cabac ? 1u << 28 : 0) | 3u << 9 | 1u << 4 | 1u << 3 | 1u << 1 | 1;
}

void vip_bits_slice_header() {
    Rig rig;
    Writer w;
    w.ue(11).ue(6).ue(5).u(9, 4).u(3, 4).u(1, 1);                                // a B slice, spatial direct
    w.u(1, 1).ue(1).ue(0);                                                       // two references and one
    w.u(1, 1).ue(0).ue(4).ue(2).ue(0).ue(3);                                     // list 0's changes
    w.u(1, 1).ue(1).ue(0).ue(3);                                                 // list 1's
    w.ue(5).ue(6).u(1, 1).se(-100).se(7).u(1, 1).se(1).se(-1).se(127).se(-128);  // the first of list 0
    w.u(0, 1).u(0, 1).u(1, 1).se(3).se(4).u(0, 1);                               // the second; list 1
    w.u(1, 1).ue(1).ue(9).ue(2).ue(3).ue(3).ue(1).ue(2).ue(4).ue(5).ue(6).ue(7).ue(5).ue(0);  // marking
    w.ue(2).se(-5).ue(0).se(-2).se(3);  // cabac_init_idc, QP, deblocking
    rig.open(unit(0x41, w.end()), 7);
    rig.w(0x7010, 2 << 5 | 1);
    rig.w(0x7013, setup(true));
    for (int second = 0; second < 2; second++) {
        rig.run(0xb);
        CHECK(rig.r(0x7003) == 0);
        CHECK(rig.parsed(0) == (7u << 29 | 11u << 16 | 6u << 12 | 5u << 4));
        CHECK(rig.parsed(1) == 9u << 16 && rig.parsed(2) == 3);
        CHECK(rig.parsed(6) == (1u << 31 | 1u << 30 | 1u << 25 | 1u << 19 | 1u << 18 | 5u << 15 | 6u << 12));
        CHECK(rig.parsed(7) == (2u << 28 | (static_cast<std::uint32_t>(-5) & 0x7f) << 21 | 0xeu << 15 | 3u << 11));
        CHECK(rig.parsed(8) == 0);  // the changes are the firmware's to read
        const std::size_t weights = 8 + 32;
        const auto entry = [&](unsigned list, unsigned i) {
            const std::size_t at = weights + vip_weight_index(list, i);
            return vip_unpack_weights(rig.parsed(static_cast<unsigned>(at)), rig.parsed(static_cast<unsigned>(at + 1)));
        };
        CHECK((entry(0, 0).weight == std::array{-100, 1, 127} && entry(0, 0).offset == std::array{7, -1, -128}));
        CHECK((entry(0, 1).weight == std::array{32, 64, 64} && entry(0, 1).offset == std::array{0, 0, 0}));
        CHECK(entry(1, 0).weight[0] == 3 && entry(1, 0).offset[0] == 4 && entry(1, 31).weight[1] == 64);
        const unsigned marking = static_cast<unsigned>(weights + 128);
        CHECK(rig.parsed(marking) == (1u << 29 | 9u << 11) && rig.parsed(marking + 1) == (2u << 29 | 3u << 11));
        CHECK(rig.parsed(marking + 2) == (3u << 29 | 1u << 11 | 2u << 6));
        CHECK(rig.parsed(marking + 3) == (4u << 29 | 5u << 1) && rig.parsed(marking + 4) == (6u << 29 | 7u << 6));
        CHECK(rig.parsed(marking + 5) == 5u << 29 && rig.parsed(marking + 6) == 0);
        // The second start, after the firmware's own reading of the lists.
        rig.cursor = 0;
        rig.w(0x7020, 0);
        rig.w(0x7017, static_cast<std::uint32_t>(rig.length * 8));
        rig.w(0x7001, 2);
        for (unsigned i = 0; i < 7; i++)
            rig.core(i) = 0xff;
        rig.read(24);
        rig.read(32);
        CHECK(rig.read(32) == 1 && rig.read(8) == 0x41);
    }

    // A header that ends early, and one for a slice the units do not have (SP).
    Writer cut;
    cut.ue(0).ue(0).ue(0).u(9, 4);
    rig.open(unit(0x41, cut.end()));
    rig.w(0x7010, 2 << 5 | 1);
    rig.w(0x7013, setup(false));
    rig.run(0xb);
    CHECK(rig.r(0x7003) != 0);
    Writer sp;
    sp.ue(0).ue(3).ue(0).u(9, 4).u(3, 4);
    rig.open(unit(0x41, sp.end()));
    rig.run(0xb);
    CHECK(rig.r(0x7003) != 0);
}

// An IDR I slice's header for setup(), then `bits` bits of data.
Data i_slice(bool cabac, const std::vector<bool>& bits, const Data& bytes = {}, int qp = 0) {
    Writer w;
    w.ue(0).ue(7).ue(0).u(0, 4).ue(1).u(0, 4).u(0, 2).se(qp).ue(1);
    if (cabac) {
        while (w.used)
            w.bit(1);
        for (std::uint8_t b : bytes)
            w.u(b, 8);
        return unit(0x65, w.bytes);
    }
    for (bool b : bits)
        w.bit(b);
    return unit(0x65, w.end());
}

void header(Rig& rig, const Data& nal, bool cabac, unsigned offset) {
    rig.open(nal, offset);
    rig.w(0x7010, 3 << 5 | 5);
    rig.w(0x7013, setup(cabac));
    rig.run(0xb);
    CHECK(rig.r(0x7003) == 0);
}

void vip_bits_slice_data() {
    Rig rig;
    // Lengths about a byte, a half's end and several halves, with runs of zeros so that
    // emulation prevention lies on the halves' edges.
    for (std::size_t count : {1u, 8u, 9u, 32u, 4095u, 4096u, 4097u, 8192u, 40000u})
        for (unsigned kind = 0; kind < 2; kind++) {
            std::vector<bool> bits(count);
            for (std::size_t i = 0; i < count; i++)
                bits[i] = kind ? i % 61 == 60 : (i * i + i / 7) % 3 == 0;
            const int qp = 1 << (count % 3) >> 1 << kind;  // 1, 3, 5 or 7 bits of the header
            header(rig, i_slice(false, bits, {}, qp), false, static_cast<unsigned>(count % 8));
            rig.run(3);
            CHECK((rig.r(0x7003) & 0x40) == 0);
            const std::size_t size = rig.end_data(false), total = size * 8 + (rig.r(0x7003) & 7);
            const std::size_t from = vip_cavlc_start(rig.out[0]);
            CHECK(total == from + count);
            for (std::size_t i = from; i < total; i++)
                CHECK((rig.out[i / 8] >> (7 - i % 8) & 1) == bits[i - from]);
            // As far into a byte as in the unit, where macroblocks of plain samples count from.
            CHECK(from % 8 == (qp == 0 ? 2 : qp == 1 ? 4 : qp == 2 ? 6 : 0) && from);
        }
    // No write half is reported filled for data that ends at its last word.
    header(rig, i_slice(false, std::vector<bool>(4094, true)), false, 0);
    rig.run(3);
    CHECK(rig.drains == 0 && rig.r(0x7021) == 127);
    header(rig, i_slice(false, std::vector<bool>(8190, true)), false, 0);
    rig.run(3);
    CHECK(rig.drains == 1 && rig.r(0x7021) == (127 | 128));

    for (std::size_t count : {1u, 507u, 508u, 509u, 1020u, 3000u}) {
        Data bytes(count);
        for (std::size_t i = 0; i < count; i++)
            bytes[i] = static_cast<std::uint8_t>(i % 5 ? 0 : i + 1);
        bytes.back() = 0x80;
        Data nal = i_slice(true, {}, bytes);
        nal.insert(nal.end(), {0, 0, 3, 0, 0, 3, 0, 0});  // cabac_zero_words and zeros
        header(rig, nal, true, 2);
        rig.w(0x7012, 2 << 8 | 1 << 6 | 30);
        rig.w(0x7001, 6);
        rig.run(7);
        CHECK(rig.r(0x7003) >> 5 == 0);
        const std::size_t size = rig.end_data(true);
        const VipCabacSlice slice = vip_read_cabac_slice(std::span(rig.out).first(size));
        CHECK(slice.cabac_init_idc == 1 && slice.qp == 30 && slice.slice_type == 2);
        CHECK(Data(slice.bytes.begin(), slice.bytes.end()) == bytes);
    }
    // No data after the header, and a unit without a slice.
    header(rig, i_slice(false, {}), false, 0);
    rig.run(3);
    CHECK(rig.r(0x7003) & 0x40);
    rig.open(unit(0x09, {0x10}));
    rig.run(3);
    CHECK(rig.r(0x7003) == 0 && rig.drains == 0);
}

void vip_bits_stops() {
    Rig rig;
    rig.open(unit(0x67, {0x80}));
    CHECK(throws<UnmappedOffset>([&] { rig.r(0x7004); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x7030, 0); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x7001, 8); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x7001, 0xc); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x7002, 1); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x701c, 2); }));
    CHECK(throws<UnmappedOffset>([&] {
        rig.w(0x7000, 0);
        rig.w(0x7001, 2);
    }));
    // A broken SPS is a status, not a stop.
    rig.open(unit(0x67, {122, 0, 41, 0x80}));
    rig.run(9);
    CHECK(rig.r(0x7003) != 0);
}

}  // namespace

void register_vip_bits_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["vip_scanner"] = vip_scanner;
    tests["vip_bits_reads"] = vip_bits_reads;
    tests["vip_bits_parameters"] = vip_bits_parameters;
    tests["vip_bits_slice_header"] = vip_bits_slice_header;
    tests["vip_bits_slice_data"] = vip_bits_slice_data;
    tests["vip_bits_stops"] = vip_bits_stops;
}
