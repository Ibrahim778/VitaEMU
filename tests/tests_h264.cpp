// The software H.264 decoder (src/video/h264): everything here is made up in the test.
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "hw/venezia/avc_codes.h"
#include "test_util.h"
#include "video/h264/cabac.h"
#include "video/h264/cavlc.h"
#include "video/h264/internal.h"

namespace {

namespace h = vitaemu::h264;

struct Writer {
    std::vector<std::uint8_t> bytes;
    std::size_t bits = 0;
    void u(unsigned count, std::uint32_t value) {
        while (count--) {
            if (bits % 8 == 0)
                bytes.push_back(0);
            bytes[bits / 8] |= static_cast<std::uint8_t>((value >> count & 1) << (7 - bits % 8));
            bits++;
        }
    }
    void ue(std::uint32_t v) {
        unsigned length = 0;
        while ((v + 1) >> (length + 1))
            length++;
        u(length, 0);
        u(length + 1, v + 1);
    }
    void se(int v) { ue(v > 0 ? 2 * v - 1 : -2 * v); }
    std::vector<std::uint8_t> stop() {
        u(1, 1);
        return bytes;
    }
};

// A frame and what a decoder writes into it.
struct Frame {
    unsigned width, height;
    std::vector<std::uint8_t> y, cb, cr;
    std::vector<h::MotionMb> motion;
    h::Picture picture;
    Frame(unsigned w, unsigned ht, std::uint32_t id, std::uint8_t fill = 0)
        : width(w), height(ht), y(w * ht * 256, fill), cb(w * ht * 64, fill), cr(w * ht * 64, fill), motion(w * ht) {
        picture.luma = y.data();
        picture.cb = cb.data();
        picture.cr = cr.data();
        picture.stride = static_cast<int>(w * 16);
        picture.chroma_stride = static_cast<int>(w * 8);
        picture.motion = motion.data();
        picture.id = id;
    }
    int luma(int x, int row) const { return y[static_cast<std::size_t>(row) * width * 16 + x]; }
};

h::SliceSetup setup(Frame& f, h::SliceType type = h::SliceType::I) {
    h::SliceSetup s;
    s.width = f.width;
    s.height = f.height;
    s.type = type;
    s.current = &f.picture;
    return s;
}

h::SliceResult decode(h::Decoder& d, const h::SliceSetup& s, const std::vector<std::uint8_t>& data) {
    d.begin_slice(s, {data, 0, false});
    return d.decode_slice();
}

// An I_PCM macroblock of an I slice in variable length codes.
template <typename F>
void pcm(Writer& w, F&& sample) {
    w.ue(25);
    while (w.bits % 8)
        w.u(1, 0);
    for (unsigned i = 0; i < 384; i++)
        w.u(8, sample(i));
}

void transforms() {
    std::uint8_t block[64 * 2];
    std::int32_t scale[64];
    std::int16_t levels[64] = {};
    // One DC level with flat matrices: LevelScale 16 * 10, qP 24: d = 160, (160 + 32) >> 6 = 3.
    for (auto& v : scale)
        v = 160;
    std::memset(block, 100, sizeof(block));
    levels[0] = 1;
    h::add_residual4(block, 8, levels, scale, 24, nullptr);
    for (int row = 0; row < 4; row++)
        for (int x = 0; x < 8; x++)
            CHECK(block[row * 8 + x] == (x < 4 ? 103 : 100));
    // One horizontal frequency: d = 640 at (1, 0) gives 640, 320, -320, -640, then rounded.
    std::memset(block, 100, sizeof(block));
    levels[0] = 0;
    levels[1] = 4;
    h::add_residual4(block, 8, levels, scale, 24, nullptr);
    for (int row = 0; row < 4; row++)
        CHECK(block[row * 8] == 110 && block[row * 8 + 1] == 105 && block[row * 8 + 2] == 95 &&
              block[row * 8 + 3] == 90);
    // 8x8: LevelScale 16 * 20, qP 36: d = 320, (320 + 32) >> 6 = 5; clipped at 255.
    for (auto& v : scale)
        v = 320;
    std::memset(block, 253, sizeof(block));
    std::memset(levels, 0, sizeof(levels));
    levels[0] = 1;
    h::add_residual8(block, 8, levels, scale, 36);
    for (int i = 0; i < 64; i++)
        CHECK(block[i] == 255);
    // The DC transforms of a single first coefficient: the same value everywhere.
    int out[16];
    for (auto& v : scale)
        v = 160;
    levels[0] = 3;
    h::luma_dc(out, levels, scale, 36);
    for (int v : out)
        CHECK(v == 480);
    h::chroma_dc(out, levels, scale, 30);
    for (int i = 0; i < 4; i++)
        CHECK(out[i] == 480);
}

// The residual writer: ITU-T H.264 9.2 backwards.
void write_block(Writer& w, const std::vector<int>& list, int context) {
    const unsigned count = static_cast<unsigned>(list.size());
    std::vector<int> levels, runs;
    int run = 0;
    unsigned zeros = 0;
    for (int i = static_cast<int>(count) - 1; i >= 0; i--) {
        if (list[i]) {
            if (!levels.empty())
                runs.push_back(run);
            levels.push_back(list[i]);
            run = 0;
        } else if (!levels.empty()) {
            run++;
            zeros++;
        }
    }
    const unsigned total = static_cast<unsigned>(levels.size());
    unsigned ones = 0;
    while (ones < 3 && ones < total && std::abs(levels[ones]) == 1)
        ones++;
    const auto put = [&w](vitaemu::avc::Bits b) { w.u(b.length, b.value); };
    put(vitaemu::avc::coefficient_code(context, total, ones));
    if (!total)
        return;
    unsigned suffix = total > 10 && ones < 3;
    for (unsigned i = 0; i < total; i++) {
        const int level = levels[i];
        if (i < ones) {
            w.u(1, level < 0);
            continue;
        }
        int code = level > 0 ? 2 * level - 2 : -2 * level - 1;
        if (i == ones && ones < 3)
            code -= 2;
        if (suffix == 0 && code < 14) {
            w.u(static_cast<unsigned>(code), 0);
            w.u(1, 1);
        } else if (suffix == 0 && code < 30) {
            w.u(14, 0);
            w.u(1, 1);
            w.u(4, static_cast<unsigned>(code - 14));
        } else if (suffix && (code >> suffix) < 15) {
            w.u(static_cast<unsigned>(code >> suffix), 0);
            w.u(1, 1);
            w.u(suffix, static_cast<unsigned>(code) & ((1u << suffix) - 1));
        } else {
            const int rest = code - (15 << suffix) - (suffix == 0 ? 15 : 0);
            CHECK(rest < 4096);
            w.u(15, 0);
            w.u(1, 1);
            w.u(12, static_cast<unsigned>(rest));
        }
        if (suffix == 0)
            suffix = 1;
        if (std::abs(level) > 3 << (suffix - 1) && suffix < 6)
            suffix++;
    }
    if (total < count)
        put(vitaemu::avc::zeros_code(context < 0, total, zeros));
    unsigned left = zeros;
    for (unsigned i = 0; i + 1 < total && left; i++) {
        put(vitaemu::avc::run_code(left, static_cast<unsigned>(runs[i])));
        left -= static_cast<unsigned>(runs[i]);
    }
}

void cavlc_round_trip() {
    std::mt19937 r(1);
    for (int n = 0; n < 4000; n++) {
        const unsigned count = n % 5 == 0 ? 4 : n % 5 == 1 ? 15 : 16;
        const int context = count == 4 ? -1 : static_cast<int>(r() % 17);
        const unsigned density = r() % 101, most = r() % 3 ? 3 : 1500;
        std::vector<int> list(count);
        for (auto& v : list)
            if (r() % 100 < density)
                v = static_cast<int>(1 + r() % most) * (r() % 2 ? 1 : -1);
        Writer w;
        write_block(w, list, context);
        w.u(16, 0xA5A5);
        vitaemu::StreamBits bits(w.bytes, false);
        std::int16_t out[16] = {};
        const unsigned total = h::read_block(bits, out, nullptr, 0, 1, context, count);
        unsigned expected = 0;
        for (unsigned i = 0; i < count; i++) {
            CHECK(out[i] == list[i]);
            expected += list[i] != 0;
        }
        CHECK(total == expected);
        CHECK(bits.read(16) == 0xA5A5);
    }
}

// The arithmetic coder (ITU-T H.264, 9.3.4).
struct Encoder {
    Writer w;
    std::uint32_t low = 0, range = 510;
    unsigned outstanding = 0;
    bool first = true;
    std::uint8_t state[460];
    Encoder(unsigned model, int qp) {
        for (int i = 0; i < 460; i++) {
            const int pre = std::clamp(((h::kCabacStart[model][i][0] * qp) >> 4) + h::kCabacStart[model][i][1], 1, 126);
            state[i] = static_cast<std::uint8_t>(pre <= 63 ? (63 - pre) << 1 : (pre - 64) << 1 | 1);
        }
    }
    void put(unsigned bit) {
        if (first)
            first = false;
        else
            w.u(1, bit);
        for (; outstanding; outstanding--)
            w.u(1, bit ^ 1);
    }
    void renormalise() {
        while (range < 256) {
            if (low < 256) {
                put(0);
            } else if (low >= 512) {
                low -= 512;
                put(1);
            } else {
                low -= 256;
                outstanding++;
            }
            range <<= 1;
            low <<= 1;
        }
    }
    void decision(unsigned context, unsigned bin) {
        std::uint8_t& s = state[context];
        const unsigned index = s >> 1, likely = s & 1;
        const std::uint32_t lps = h::kRangeLps[index][range >> 6 & 3];
        range -= lps;
        if (bin != likely) {
            low += range;
            range = lps;
            s = static_cast<std::uint8_t>(h::kNextLps[index] << 1 | (index ? likely : likely ^ 1));
        } else {
            s = static_cast<std::uint8_t>((index < 62 ? index + 1 : index) << 1 | likely);
        }
        renormalise();
    }
    void bypass(unsigned bin) {
        low <<= 1;
        if (bin)
            low += range;
        if (low >= 1024) {
            put(1);
            low -= 1024;
        } else if (low < 512) {
            put(0);
        } else {
            low -= 512;
            outstanding++;
        }
    }
    void terminate(unsigned bin) {
        range -= 2;
        if (!bin) {
            renormalise();
            return;
        }
        low += range;
        range = 2;  // the flush
        renormalise();
        put(low >> 9 & 1);
        w.u(2, (low >> 7 & 3) | 1);  // its last bit is the stop bit
    }
};

void cabac_engine() {
    std::mt19937 r(2);
    for (unsigned model = 0; model < 4; model++) {
        Encoder e(model, 30);
        std::vector<std::pair<int, unsigned>> bins;
        for (int i = 0; i < 20000; i++) {
            const int context = r() % 8 == 0 ? -1 : static_cast<int>(r() % 40);
            const unsigned bin = r() % 5 == 0;
            bins.push_back({context, bin});
            if (context < 0)
                e.bypass(bin);
            else
                e.decision(static_cast<unsigned>(context), bin);
        }
        e.terminate(1);
        h::Cabac c;
        c.contexts(model, 30);
        c.start(e.w.bytes.data(), e.w.bytes.size(), 0);
        for (const auto& [context, bin] : bins)
            CHECK((context < 0 ? c.bypass() : c.decision(static_cast<unsigned>(context))) == bin);
        CHECK(c.terminate() == 1);
    }
}

// Two Intra16x16 macroblocks with a luma DC level, in either coding: qp 28, levels 5 and -3.
void entropy_macroblocks() {
    const int qp = 28;
    Frame variable(2, 1, 1), arithmetic(2, 1, 1);

    Writer w;
    for (int level : {5, -3}) {
        w.ue(3);  // Intra16x16, DC prediction, no coded blocks but the DC
        w.ue(0);  // chroma DC prediction
        w.se(0);  // mb_qp_delta
        std::vector<int> dc(16);
        dc[0] = level;
        write_block(w, dc, 0);
    }
    h::Decoder d;
    h::SliceSetup s = setup(variable);
    s.qp = qp;
    h::SliceResult result = decode(d, s, w.stop());
    CHECK(result.macroblocks == 2 && !result.fault);

    Encoder e(0, qp);
    int left_coded = -1;
    for (int level : {5, -3}) {
        const bool left = left_coded >= 0;
        e.decision(3 + left, 1);  // not I_NxN; the neighbour is not I_NxN either
        e.terminate(0);           // not I_PCM
        e.decision(6, 0);         // no luma AC
        e.decision(7, 0);         // no chroma
        e.decision(9, 1);         // Intra16x16PredMode 2
        e.decision(10, 0);
        e.decision(64, 0);                     // chroma DC
        e.decision(60, 0);                     // mb_qp_delta 0
        e.decision(85 + (left ? 3 : 3), 1);    // coded_block_flag: A coded or not available, B not available
        e.decision(105, 1);                    // the first coefficient
        e.decision(166, 1);                    // and the last
        const int more = std::abs(level) - 1;  // coeff_abs_level_minus1
        e.decision(227 + 1, more > 0);
        for (int i = 1; i <= std::min(more, 13); i++)
            e.decision(227 + 5, i < more);
        e.bypass(level < 0);
        e.terminate(left);  // end_of_slice_flag
        left_coded = 1;
    }
    s = setup(arithmetic);
    s.qp = qp;
    s.cabac = true;
    result = decode(d, s, e.w.bytes);
    CHECK(result.macroblocks == 2 && !result.fault);

    // LevelScale 16 * 16 at qp 28: (5 * 256 << 4 + 32) >> 6 = 320; each sample (320 + 32) >> 6 = 5.
    CHECK(variable.luma(0, 0) == 133 && variable.luma(15, 15) == 133);
    CHECK(variable.luma(16, 0) == 130 && variable.luma(31, 15) == 130);
    CHECK(variable.y == arithmetic.y && variable.cb == arithmetic.cb && variable.cr == arithmetic.cr);
}

// The macroblock at (1, 1) of 3 x 3 predicts from PCM neighbours; nothing is added to it.
struct Around {
    Frame frame{3, 3, 1};
    static int sample(unsigned mb, unsigned i) {
        const unsigned x = mb % 3 * 16 + i % 16, y = mb / 3 * 16 + i / 16;
        if (i < 256)
            return 30 + static_cast<int>((x * 7 + y * y * 3) % 190);
        return 60 + static_cast<int>(((mb % 3 * 8 + i % 8) * 5 + (mb / 3 * 8 + (i - 256) / 8 % 8) * 11) % 130);
    }
    // `write` puts the macroblock at (1, 1) after mb_type of an I slice.
    template <typename F>
    void run(F&& write, bool transform_8x8 = false) {
        Writer w;
        for (unsigned mb = 0; mb < 9; mb++) {
            if (mb == 4)
                write(w);
            else
                pcm(w, [mb](unsigned i) { return sample(mb, i); });
        }
        h::Decoder d;
        h::SliceSetup s = setup(frame);
        s.transform_8x8 = transform_8x8;
        const h::SliceResult result = decode(d, s, w.stop());
        CHECK(result.macroblocks == 9 && !result.fault);
    }
    std::uint64_t luma_hash() const {
        std::uint64_t v = 1469598103934665603u;
        for (int y = 16; y < 32; y++)
            for (int x = 16; x < 32; x++)
                v = (v ^ static_cast<unsigned>(frame.luma(x, y))) * 1099511628211u;
        return v;
    }
};

constexpr std::uint64_t kIntraHash = 2290379292254875882u;

void intra_modes() {
    // Intra 16x16: vertical, horizontal, DC, plane. With nC 16 an empty block is 000011.
    for (unsigned mode = 0; mode < 4; mode++) {
        Around a;
        a.run([&](Writer& w) {
            w.ue(1 + mode);
            w.ue(mode);  // chroma: DC, horizontal, vertical, plane
            w.se(0);
            w.u(6, 3);
        });
        const Frame& f = a.frame;
        int sum = 16;
        for (int i = 0; i < 16; i++)
            sum += f.luma(16 + i, 15) + f.luma(15, 16 + i);
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                const int v = f.luma(16 + x, 16 + y);
                if (mode == 0)
                    CHECK(v == f.luma(16 + x, 15));
                if (mode == 1)
                    CHECK(v == f.luma(15, 16 + y));
                if (mode == 2)
                    CHECK(v == sum >> 5);
            }
        if (mode == 3) {
            int hh = 0, vv = 0;
            for (int i = 0; i < 8; i++) {
                hh += (i + 1) * (f.luma(24 + i, 15) - f.luma(22 - i, 15));
                vv += (i + 1) * (f.luma(15, 24 + i) - f.luma(15, 22 - i));
            }
            const int aa = 16 * (f.luma(15, 31) + f.luma(31, 15)), b = (5 * hh + 32) >> 6, c = (5 * vv + 32) >> 6;
            CHECK(f.luma(16, 16) == std::clamp((aa - 7 * b - 7 * c + 16) >> 5, 0, 255));
            CHECK(f.luma(31, 31) == std::clamp((aa + 8 * b + 8 * c + 16) >> 5, 0, 255));
        }
        const int above = f.cb[7 * 24 + 8], beside = f.cb[8 * 24 + 7];
        if (mode == 1)
            CHECK(f.cb[8 * 24 + 8] == beside);
        if (mode == 2)
            CHECK(f.cb[9 * 24 + 8] == above);
    }
    // The nine modes of the 4x4 and of the 8x8 blocks, every block in the same one: hashes of
    // results that agreed with a reference decoder.
    std::vector<std::uint64_t> hashes;
    for (bool eight : {false, true}) {
        for (unsigned mode = 0; mode < 9; mode++) {
            Around a;
            a.run(
                [&](Writer& w) {
                    w.ue(0);
                    if (eight)
                        w.u(1, 1);
                    // The first block has PCM neighbours, which predict DC (2); the rest follow it.
                    for (int i = 0; i < (eight ? 4 : 16); i++) {
                        const int x = eight ? i & 1 : (i & 1) | (i >> 1 & 2),
                                  y = eight ? i >> 1 : (i >> 1 & 1) | (i >> 2 & 2);
                        const unsigned predicted = x == 0 || y == 0 ? 2 : mode;
                        if (mode == predicted) {
                            w.u(1, 1);
                        } else {
                            w.u(1, 0);
                            w.u(3, mode - (mode > predicted));
                        }
                    }
                    w.ue(0);  // chroma DC
                    w.ue(3);  // coded_block_pattern 0 of an intra macroblock
                },
                eight);
            hashes.push_back(a.luma_hash());
        }
    }
    std::uint64_t all = 0;
    for (std::uint64_t v : hashes)
        all = all * 31 + v;
    for (std::size_t i = 0; i < hashes.size(); i++)
        for (std::size_t j = i % 9 + 1; j < 9; j++)
            CHECK(hashes[i] != hashes[i / 9 * 9 + j]);
    CHECK(all == kIntraHash);
}

// A P macroblock over the whole 16x16 with one vector, from a ramp or a single bright column.
Frame predicted(const Frame& reference, int mvx, int mvy) {
    Frame f(reference.width, reference.height, 2);
    Writer w;
    w.ue(0);  // mb_skip_run
    w.ue(0);  // P_L0_16x16
    w.se(mvx);
    w.se(mvy);
    w.ue(0);  // coded_block_pattern 0
    h::Decoder d;
    h::SliceSetup s = setup(f, h::SliceType::P);
    s.references = {1, 0};
    s.list[0][0] = {&reference.picture};
    const h::SliceResult result = decode(d, s, w.stop());
    CHECK(result.macroblocks == 1);
    return f;
}

void sub_pixels() {
    Frame ramp(3, 3, 1), column(3, 3, 1);
    for (int y = 0; y < 48; y++)
        for (int x = 0; x < 48; x++) {
            ramp.y[y * 48 + x] = static_cast<std::uint8_t>(8 + 4 * x + y);
            column.y[y * 48 + x] = x == 20 ? 64 : 0;
        }
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 24; x++)
            ramp.cb[y * 24 + x] = static_cast<std::uint8_t>(8 * x + y);
    // Every filter of a linear ramp gives the ramp; a quarter position rounds the half up. The
    // vector (32 + fx, 32 + fy) quarters is eight samples and a fraction.
    for (int fy = 0; fy < 4; fy++)
        for (int fx = 0; fx < 4; fx++) {
            const Frame f = predicted(ramp, 32 + fx, 32 + fy);
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) {
                    const int exact = 8 + 4 * (x + 8) + (y + 8);
                    const int v = f.luma(x, y) - exact;
                    CHECK(v >= fx + fy / 4 && v <= fx + (fy + 3) / 4);
                }
        }
    // The six taps (1, -5, 20, 20, -5, 1) / 32 over one column of 64.
    const Frame half = predicted(column, 34, 32);
    const int expected[6] = {2, 0, 40, 40, 0, 2};
    for (int i = 0; i < 6; i++)
        CHECK(half.luma(20 - 8 - 3 + i, 5) == expected[i]);
    // Quarter: the mean of the half and the whole sample, rounded up.
    const Frame quarter = predicted(column, 33, 32);
    CHECK(quarter.luma(12, 5) == 52 && quarter.luma(11, 5) == 20);
    // Chroma at eighths: the vector moves 4 chroma samples and 1/8 of one: 8x + y + 1.
    const Frame c = predicted(ramp, 33, 32);
    CHECK(c.cb[0] == 8 * 4 + 4 + 1 && c.cb[2 * 24 + 3] == 8 * 7 + 6 + 1);
}

void p_and_b() {
    Frame first(2, 2, 1, 100), second(2, 2, 2, 50);
    first.picture.top_order = first.picture.bottom_order = 0;
    second.picture.top_order = second.picture.bottom_order = 4;
    // P: a macroblock with vectors, then three skipped.
    Frame p(2, 2, 3);
    Writer w;
    w.ue(0);
    w.ue(0);
    w.se(5);
    w.se(-3);
    w.ue(0);
    w.ue(3);
    h::Decoder d;
    h::SliceSetup s = setup(p, h::SliceType::P);
    s.references = {1, 0};
    s.list[0][0] = {&first.picture};
    h::SliceResult result = decode(d, s, w.stop());
    CHECK(result.macroblocks == 4 && !result.fault);
    CHECK(p.y == first.y && p.cb == first.cb);
    CHECK(p.motion[0].mv[0][0] == 5 && p.motion[0].mv[0][1] == -3 && p.motion[0].index[0] == 0);
    CHECK(d.fetched().areas == 1 && d.fetched().samples == 21 * 21 + 2 * 9 * 9);

    // B: both lists with vectors (the mean), then direct, then two skipped.
    Frame b(2, 2, 4);
    b.picture.top_order = b.picture.bottom_order = 2;
    Writer v;
    v.ue(0);
    v.ue(3);  // B_Bi_16x16
    for (int mvd : {1, 2, 3, 4})
        v.se(mvd);
    v.ue(0);
    v.ue(0);
    v.ue(0);  // B_Direct_16x16
    v.ue(0);
    v.ue(2);
    s = setup(b, h::SliceType::B);
    s.references = {1, 1};
    s.list[0][0] = {&first.picture};
    s.list[1][0] = {&second.picture};
    d.begin_picture();
    result = decode(d, s, v.stop());
    CHECK(result.macroblocks == 4 && !result.fault);
    for (std::uint8_t sample : b.y)
        CHECK(sample == 75);
    CHECK(b.cr[0] == 75 && b.cr[255] == 75);
    CHECK(d.fetched().areas == 2 && d.fetched().samples == 2 * (21 * 21 + 2 * 9 * 9));  // from both
}

void deblocking() {
    // Two intra macroblocks, then samples from outside: a step of 4 over their edge.
    Frame f(2, 1, 1);
    Writer w;
    for (int i = 0; i < 2; i++) {
        w.ue(3);
        w.ue(0);
        w.se(0);
        w.u(1, 1);  // no DC coefficients
    }
    h::Decoder d;
    h::SliceSetup s = setup(f);
    s.qp = 40;
    const std::vector<std::uint8_t> data = w.stop();
    CHECK(decode(d, s, data).macroblocks == 2);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 32; x++)
            f.y[y * 32 + x] = x < 16 ? 100 : 104;

    // As decoding goes: into other memory, the same as all at once.
    Frame out(2, 1, 1);
    h::Decoder step;
    step.begin_slice(s, {data, 0, false});
    Frame g(2, 1, 1);
    h::SliceSetup other = s;
    other.current = &g.picture;
    step.begin_slice(other, {data, 0, false});
    while (step.macroblock()) {
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                g.y[y * 32 + (step.decoded() - 1) * 16 + x] = step.decoded() == 1 ? 100 : 104;
        step.deblock_into(out.picture);
    }

    d.deblock();
    // The edge at 20, filtered after, takes one more from the third sample beyond.
    const int expected[8] = {100, 101, 101, 102, 103, 103, 103, 104};
    for (int y = 0; y < 16; y++)
        for (int i = 0; i < 8; i++)
            CHECK(f.luma(12 + i, y) == expected[i]);
    CHECK(out.y == f.y);
    CHECK(g.luma(15, 0) == 100 && g.luma(16, 0) == 104);  // the current picture stays as it was

    // disable_deblocking_filter_idc 1: nothing is filtered.
    s.disable_deblocking = 1;
    d.begin_picture();
    CHECK(decode(d, s, data).macroblocks == 2);
    for (int y = 0; y < 16; y++)
        f.y[y * 32 + 16] = 104;
    d.deblock();
    CHECK(f.luma(15, 0) == 128 && f.luma(16, 0) == 104);
}

void field_pictures() {
    // A top field of samples that grow downwards, then a bottom field that skips and so copies it.
    Frame f(1, 2, 1, 7);
    Writer w;
    pcm(w, [](unsigned i) { return i < 256 ? 16 + i / 16 : 8 * ((i - 256) / 8 % 8); });
    h::Decoder d;
    h::SliceSetup s = setup(f);
    s.field = true;
    CHECK(decode(d, s, w.stop()).macroblocks == 1);
    for (int y = 0; y < 16; y++)
        CHECK(f.luma(0, 2 * y) == 16 + y && f.luma(0, 2 * y + 1) == 7);  // the other field's rows stay

    Writer v;
    v.ue(1);  // skipped
    s = setup(f, h::SliceType::P);
    s.field = s.bottom = true;
    s.references = {1, 0};
    s.list[0][0] = {&f.picture, h::kTop};
    d.begin_picture();
    CHECK(decode(d, s, v.stop()).macroblocks == 1);
    for (int y = 0; y < 16; y++)
        CHECK(f.luma(0, 2 * y + 1) == 16 + y);
    // Chroma of the other parity is a quarter of a line off: a quarter of the next row's step.
    for (int y = 0; y < 8; y++)
        CHECK(f.cb[static_cast<std::size_t>(2 * y + 1) * 8] == (y < 7 ? 8 * y + 2 : 56));
    CHECK(f.motion[1].field == 2);
}

void macroblock_pairs() {
    // A pair of I_PCM macroblocks: as field macroblocks they take every other row each.
    for (const bool field : {false, true}) {
        Frame f(1, 2, 1);
        Writer w;
        w.u(1, field);  // mb_field_decoding_flag
        pcm(w, [](unsigned) { return 50; });
        pcm(w, [](unsigned) { return 90; });
        h::Decoder d;
        h::SliceSetup s = setup(f);
        s.mbaff = true;
        CHECK(decode(d, s, w.stop()).macroblocks == 2);
        for (int y = 0; y < 32; y++)
            CHECK(f.luma(0, y) == ((field ? y % 2 : y / 16) ? 90 : 50));
    }
    // A field pair right of a frame pair predicts half its vertical vector, toward zero.
    Frame first(2, 2, 1, 100), p(2, 2, 2);
    Writer w;
    for (int mb = 0; mb < 3; mb++) {
        w.ue(0);  // none skipped
        if (mb != 1)
            w.u(1, mb == 2);  // the left pair of frame macroblocks, the right of field ones
        w.ue(0);              // P_L0_16x16
        if (mb == 2)
            w.u(1, 1);  // reference 0 of the two fields
        w.se(0);
        w.se(mb == 0 ? -1 : 0);
        w.ue(0);  // nothing coded
    }
    h::Decoder d;
    h::SliceSetup s = setup(p, h::SliceType::P);
    s.mbaff = true;
    s.references = {1, 0};
    s.list[0][0] = {&first.picture};
    CHECK(decode(d, s, w.stop()).macroblocks == 3);
    CHECK(p.motion[0].mv[0][1] == -1 && p.motion[2].mv[0][1] == -1);
    CHECK(p.motion[1].field == 1 && p.motion[1].mv[0][1] == 0);
}

void field_deblocking() {
    // An edge between a field picture's intra macroblocks, one above the other, is filtered
    // with strength 3: the third sample from it stays.
    Frame f(1, 4, 1);
    Writer w;
    for (int i = 0; i < 2; i++) {
        w.ue(3);
        w.ue(0);
        w.se(0);
        w.u(1, 1);  // no DC coefficients
    }
    h::Decoder d;
    h::SliceSetup s = setup(f);
    s.field = true;
    s.qp = 40;
    CHECK(decode(d, s, w.stop()).macroblocks == 2);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 16; x++)
            f.y[static_cast<std::size_t>(y) * 32 + x] = y < 16 ? 100 : 104;
    d.deblock();
    CHECK(f.luma(0, 26) == 100 && f.luma(0, 30) > 100 && f.luma(0, 32) < 104);
}

// The starting values of the contexts are the standard's: a sum over all of them, taken when
// the frame ones decoded as Windows' decoder does and the others agreed with a second copy.
void cabac_tables() {
    std::uint32_t sum = 2166136261u;
    for (const auto& model : h::kCabacStart)
        for (const auto& context : model)
            for (std::int8_t v : context)
                sum = (sum ^ static_cast<std::uint8_t>(v)) * 16777619u;
    CHECK(sum == 1764976192u);
}

void broken_slices() {
    Frame f(3, 2, 1, 7);
    Writer w;
    for (unsigned mb = 0; mb < 3; mb++)
        pcm(w, [mb](unsigned) { return 10 + mb; });
    std::vector<std::uint8_t> data = w.stop();
    data.resize(data.size() - 100);  // the third is cut short
    h::Decoder d;
    h::SliceSetup s = setup(f);
    s.first_macroblock = 2;  // begins in mid-row
    h::SliceResult result = decode(d, s, data);
    CHECK(result.macroblocks == 2 && result.fault && d.fault() && !d.ended());
    CHECK(f.luma(32, 0) == 10 && f.luma(0, 16) == 11);
    CHECK(f.luma(16, 16) == 7);  // nothing of the broken one

    // A skip run past the picture.
    Frame reference(2, 2, 2), out(2, 2, 3);
    Writer v;
    v.ue(9);
    s = setup(out, h::SliceType::P);
    s.references = {1, 0};
    s.list[0][0] = {&reference.picture};
    d.begin_picture();
    result = decode(d, s, v.stop());
    CHECK(result.macroblocks == 0 && result.fault);

    s = setup(out);
    s.field = s.mbaff = true;  // a field picture has no pairs
    CHECK(throws<std::invalid_argument>([&] { d.begin_slice(s, {data, 0, false}); }));
    s = setup(out);
    s.mbaff = true;
    s.height = 1;  // not an interlaced frame's
    CHECK(throws<std::invalid_argument>([&] { d.begin_slice(s, {data, 0, false}); }));
}

}  // namespace

void register_h264_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["h264_transforms"] = transforms;
    tests["h264_cavlc_round_trip"] = cavlc_round_trip;
    tests["h264_cabac_engine"] = cabac_engine;
    tests["h264_cabac_tables"] = cabac_tables;
    tests["h264_field_pictures"] = field_pictures;
    tests["h264_macroblock_pairs"] = macroblock_pairs;
    tests["h264_field_deblocking"] = field_deblocking;
    tests["h264_entropy_macroblocks"] = entropy_macroblocks;
    tests["h264_intra_modes"] = intra_modes;
    tests["h264_sub_pixels"] = sub_pixels;
    tests["h264_p_and_b"] = p_and_b;
    tests["h264_deblocking"] = deblocking;
    tests["h264_broken_slices"] = broken_slices;
}
