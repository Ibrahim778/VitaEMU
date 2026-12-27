// The VIP's second firmware, from the user's own files, on a stream made up here: the way of a film in
// Videos, by the commands that the ARM's driver gives (docs/hardware/vip.md).
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <vector>

#include "hw/vip/vip.h"
#include "test_util.h"

namespace vitaemu {

namespace {

using Bytes8 = std::vector<std::uint8_t>;

constexpr unsigned kWidth = 5, kHeight = 4;  // in macroblocks

enum class Coding { Frames, Fields, Pairs };

struct Bits {
    Bytes8 bytes;
    unsigned used = 0;
    void u(unsigned count, std::uint32_t value) {
        while (count--) {
            if (used++ % 8 == 0)
                bytes.push_back(0);
            bytes.back() |= static_cast<std::uint8_t>((value >> count & 1) << (7 - (used - 1) % 8));
        }
    }
    void ue(std::uint32_t v) {
        unsigned length = 0;
        while ((v + 1) >> (length + 1))
            length++;
        u(length, 0);
        u(length + 1, v + 1);
    }
    void all(std::initializer_list<std::uint32_t> values) {
        for (auto v : values)
            ue(v);
    }
};

// A unit after a start code of four bytes, with its stop bit and what keeps codes out of it.
void unit(Bytes8& out, std::uint8_t header, Bits b) {
    b.u(1, 1);
    out.insert(out.end(), {0, 0, 0, 1, header});
    unsigned zeros = 0;
    for (auto v : b.bytes) {
        if (zeros == 2 && v <= 3) {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(v);
        zeros = v ? 0 : zeros + 1;
    }
}

struct Film {
    Bytes8 key, repeat;   // two pictures
    Bytes8 luma, cb, cr;  // both of them
    explicit Film(Coding coding) : luma(kWidth * kHeight * 256), cb(kWidth * kHeight * 64), cr(kWidth * kHeight * 64) {
        std::mt19937 random(12);
        const bool interlaced = coding != Coding::Frames;
        const unsigned pictures = coding == Coding::Fields ? 2 : 1;  // of a frame
        Bits delimiter;
        Bits sps;
        Bits pps;
        delimiter.u(3, 0);
        unit(key, 0x09, delimiter);
        sps.u(24, 77 << 16 | 30);  // Main, level 3
        sps.all({0, 0, 2, 2});     // the order of output is that of decoding; two references
        sps.u(1, 0);
        sps.all({kWidth - 1, (interlaced ? kHeight / 2 : kHeight) - 1});
        sps.u(1, !interlaced);
        if (interlaced)
            sps.u(1, coding == Coding::Pairs);
        sps.u(3, 0b100);  // no cropping, no VUI
        unit(key, 0x67, sps);
        pps.all({0, 0});
        pps.u(2, 0);  // variable length codes
        pps.all({0, 0, 0});
        pps.u(3, 0);
        pps.all({0, 0, 0});
        pps.u(3, 0);
        unit(key, 0x68, pps);
        const auto header = [&](unsigned type, unsigned number, unsigned bottom) {
            Bits b;
            b.all({0, type, 0});
            b.u(4, number);
            if (interlaced)
                b.u(1, coding == Coding::Fields);
            if (coding == Coding::Fields)
                b.u(1, bottom);
            return b;
        };
        for (unsigned bottom = 0; bottom < pictures; bottom++) {
            Bits slice = header(7, 0, bottom);
            if (!bottom)
                slice.ue(0);
            slice.u(bottom ? 1 : 2, 0);
            slice.ue(0);
            for (unsigned mb = 0; mb < kWidth * kHeight / pictures; mb++) {
                // Where its first line is, in macroblocks, and which lines it has.
                unsigned x = mb % kWidth;
                unsigned y = mb / kWidth * 16 * pictures + bottom;
                unsigned step = pictures;
                if (coding == Coding::Pairs) {
                    const unsigned pair = mb / 2;
                    const bool fields = pair % 3 == 1;
                    if (mb % 2 == 0)
                        slice.u(1, fields);
                    x = pair % kWidth;
                    y = pair / kWidth * 32 + mb % 2 * (fields ? 1 : 16);
                    step = fields ? 2 : 1;
                }
                slice.ue(25);  // the samples as they are
                while (slice.used % 8)
                    slice.u(1, 0);
                const auto plane = [&](Bytes8& to, unsigned side) {
                    const unsigned first = y / 16 * side + y % 16;
                    for (unsigned i = 0; i < side * side; i++) {
                        const auto v = static_cast<std::uint8_t>(random() % 220 + 16);
                        to[(first + i / side * step) * kWidth * side + x * side + i % side] = v;
                        slice.u(8, v);
                    }
                };
                plane(luma, 16);
                plane(cb, 8);
                plane(cr, 8);
            }
            unit(key, bottom ? 0x61 : 0x65, slice);
        }
        unit(repeat, 0x09, delimiter);
        for (unsigned bottom = 0; bottom < pictures; bottom++) {
            Bits again = header(5, 1, bottom);
            again.u(3, 0);
            again.ue(0);
            again.ue(kWidth * kHeight / pictures);  // all skipped
            unit(repeat, 0x41, again);
        }
    }
};

// A packet of a program stream with both times.
Bytes8 packet(const Bytes8& payload, std::uint32_t pts, std::uint32_t dts) {
    Bytes8 p = {0, 0, 1, 0xe0, 0, 0, 0x85, 0xc0, 10};
    for (const auto& [tag, t] : {std::pair(3u, pts), std::pair(1u, dts)}) {
        for (std::uint32_t v : {tag << 4 | (t >> 30) << 1 | 1, t >> 22, t >> 14 | 1, t >> 7, t << 1 | 1})
            p.push_back(static_cast<std::uint8_t>(v));
    }
    p.insert(p.end(), payload.begin(), payload.end());
    return p;
}

struct Console {
    static constexpr Addr kMemory = 0x4000'0000, kImage = 0x4008'0000, kRings = 0x4020'0000, kContexts = 0x4030'0000,
                          kInput = 0x4040'0000, kStream = 0x4060'0000, kWork = 0x4100'0000;
    static constexpr std::uint32_t kInputSize = 0x10'0000;
    Diagnostics diag;
    std::shared_ptr<Ram> memory = std::make_shared<Ram>(0x300'0000);
    Vip vip{{{kMemory, memory}}, diag, 6};
    std::uint32_t written = kInput;

    explicit Console(const std::filesystem::path& image, bool timed) {
        std::ifstream in(image, std::ios::binary);
        const std::vector<char> elf((std::istreambuf_iterator<char>(in)), {});
        std::uint32_t at;
        std::uint32_t size;  // of its second segment, which holds both firmwares
        CHECK(elf.size() > 0x100);
        std::memcpy(&at, &elf[0x34 + 32 + 4], 4);
        std::memcpy(&size, &elf[0x34 + 32 + 16], 4);
        CHECK(std::size_t{at} + size <= elf.size() && size > 0x8'0000 && size < 0xb'f000);
        std::memcpy(byte(kMemory), &elf[at], size);
        diag.set_stuck_window(~0ull);
        vip.windows = [] { return VipWindows{kImage, {kWork, kWork}}; };
        if (timed)
            vip.take_time();
        vip.hold(false);
        run_until([&] { return get(block(0) + 0xf8) == 5 && get(block(1) + 0xf8) == 5; });
    }
    char* byte(Addr at) const { return reinterpret_cast<char*>(memory->bytes().data() + (at - kMemory)); }
    // The words of the cores are the other way round in each eight bytes, and the bytes in all eight.
    std::uint32_t get(Addr at) const {
        std::uint32_t v;
        std::memcpy(&v, byte(at ^ 4), 4);
        return v;
    }
    void put(Addr at, std::uint32_t v) const { std::memcpy(byte(at ^ 4), &v, 4); }
    static Addr block(unsigned core) { return kImage + 0x1400 + 0x100 * core; }
    static Addr ring(unsigned n) { return kRings + 48 * n; }

    template <typename F>
    void run_until(const F& done) {
        for (unsigned turn = 0; !done(); turn++) {
            CHECK(turn < 200'000);
            const auto r = vip.run(256);
            if (diag.stopped())
                throw std::runtime_error("stopped: " + diag.report().detail);
            CHECK(r.reason != StopReason::Fault);
        }
    }
    // A command for a core, and later its answer's result.
    void give(unsigned core, std::initializer_list<std::uint32_t> words) {
        Addr at = block(core);
        put(at, 0x7a90 + core);
        put(at + 4, kContexts + 0x8'0000 * core);
        at += 8;
        for (auto w : words) {
            put(at, w);
            at += 4;
        }
        vip.write(0x150 + 4 * core, 4, 0x8000'0000);
    }
    std::uint32_t answer(unsigned core) {
        run_until([&] {
            const auto said = vip.read(0x50 + 4 * core, 4);
            vip.write(0xd0 + 4 * core, 4, said);
            return said >> 31 != 0;
        });
        CHECK(get(block(core) + 56) == 0x7a90 + core);
        return get(block(core) + 68);
    }
    void open_ring(unsigned n, std::uint32_t start, std::uint32_t size, unsigned open_cursors) const {
        put(ring(n), 0xe310'8000);
        put(ring(n) + 4, start);
        put(ring(n) + 8, size);
        for (unsigned c = 0; c < 4; c++) {
            put(ring(n) + 16 + 8 * c, open_cursors >> c & 1 ? 0x0100'0000 : 0);
            put(ring(n) + 20 + 8 * c, start);
        }
    }
    void open() {
        open_ring(0, kInput, kInputSize, 1);              // packets, from the ARM
        open_ring(1, kStream, 0x10'0000, 0);              // the stream in them
        open_ring(2, kRings + 0x1000, 0x4000, 0);         // and its units
        open_ring(3, kStream + 0x10'0000, 0x10'0000, 0);  // what is parsed
        open_ring(4, kRings + 0x5000, 0x6000, 0);
        open_ring(5, kRings + 0xb000, 0x1000, 2);  // pictures, for the ARM
        give(0, {2, 1, 0xe310'8000});
        give(1, {2, 0, 0xe310'9000});
        CHECK(answer(0) == 0 && answer(1) == 0);
        give(0, {0x10000, ring(0), ring(3), ring(4), ring(1), ring(2)});
        CHECK(answer(0) == 0);
        give(1, {0x10000, ring(3), ring(4), ring(5), kRings + 0x120, 0x2000'0000, 0x200'0000, 0, 0, 0});
        CHECK(answer(1) == 0);
    }
    void decode(const Bytes8& p) {
        for (auto b : p) {
            *byte(written) = static_cast<char>(b);
            written++;
        }
        put(ring(0) + 20, written);
        *byte((ring(0) + 15) ^ 7) = 1;  // a picture ends here
        give(0, {0x20000, 0, 0, 0});
        give(1, {0x20000, 0, 0, 0});
        CHECK(answer(0) == 0 && answer(1) == 0);
        if (get(ring(2) + 20) != get(ring(2) + 28)) {  // a run is of one picture: the second field's
            give(0, {0x20000, 0, 0, 0});
            CHECK(answer(0) == 0);
            give(1, {0x20000, 0, 0, 0});
            CHECK(answer(1) == 0);
        }
    }
    // The next picture's sample in its columns of eight bytes.
    std::uint8_t sample(Addr picture, unsigned column, unsigned line, unsigned x) const {
        const std::uint32_t a = picture + 0x40'0010 + (column << 19) + line * 8;
        return static_cast<std::uint8_t>(*byte(kWork + ((a >> 16 & 0x1ff8) | (a << 10 & 0x1fff'e000)) + (7 - x)));
    }
};

// `rows`: the lines to be right; with fewer than all, the first picture's data ends early.
void second_firmware(Coding coding, unsigned rows = kHeight * 16, bool timed = false) {
    const auto image = std::filesystem::path(env_or_skip("VITAEMU_FW_365")) / "fs_dec" / "os0" / "kd" / "vipimg.elf";
    if (!std::filesystem::exists(image))
        throw TestSkip("no fs_dec/os0/kd/vipimg.elf");
    Film film(coding);
    if (rows < kHeight * 16)
        film.key.resize(film.key.size() / 2);
    Console c(image, timed);
    c.open();
    c.decode(packet(film.key, 0x9'0003, 0x9'0001));
    c.decode(packet(film.repeat, 0xa'0005, 0xa'0002));
    const Addr out = Console::ring(5);
    CHECK(c.get(out + 20) == c.get(out + 4) + 32);  // two pictures
    for (unsigned n = 0; n < 2; n++) {
        const Addr record = c.get(out + 4) + 16 * n;
        const Addr frame = c.get(record + 12);
        CHECK(c.get(record + 4) == (n ? 0xa'0005u : 0x9'0003u));
        CHECK(c.get(frame + 16) == (kWidth * 16 << 16 | kHeight * 16));
        const Addr picture = c.get(frame + 8);
        // Lines lie by twos, luma, chroma, luma: three words of eight samples in a column for four lines.
        for (unsigned y = 0; y < rows; y++) {
            for (unsigned x = 0; x < kWidth * 16; x++) {
                const unsigned column = x / 16 * 4 + (x & 8) / 4;
                CHECK(c.sample(picture, column + y % 2, y / 4 * 3 + y % 4 / 2 * 2, x % 8) ==
                      film.luma[y * kWidth * 16 + x]);
                if (y < rows / 2) {
                    CHECK(c.sample(picture, column + y % 2, y / 2 * 3 + 1, x % 8) ==
                          (x % 2 ? film.cr : film.cb)[y * kWidth * 8 + x / 2]);
                }
            }
        }
    }
}

TEST(vip_second_firmware) { second_firmware(Coding::Frames); }
TEST(vip_second_firmware_timed) { second_firmware(Coding::Frames, kHeight * 16, true); }
TEST(vip_second_firmware_fields) { second_firmware(Coding::Fields); }
TEST(vip_second_firmware_broken) { second_firmware(Coding::Frames, 16); }
TEST(vip_second_firmware_pairs) { second_firmware(Coding::Pairs); }

}  // namespace

}  // namespace vitaemu
