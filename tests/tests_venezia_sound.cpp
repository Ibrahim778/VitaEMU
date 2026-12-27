// Venezia's own firmware decodes sound that is made up here, and what comes out is compared with decoders of the
// standards' formulas, in floating point: MP3 (ISO/IEC 11172-3) and AAC (ISO/IEC 14496-3).
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>
#include <span>

#include "venezia_ngs.h"

namespace vitaemu {

using testvnz::Console;

namespace {

constexpr double kPi = std::numbers::pi;

struct Bits {
    Bytes bytes;
    std::size_t used = 0;
    void u(unsigned count, std::uint32_t value) {
        while (count--) {
            if (used++ % 8 == 0)
                bytes.push_back(0);
            bytes.back() |= static_cast<std::uint8_t>((value >> count & 1) << (7 - (used - 1) % 8));
        }
    }
    void code(const char* digits) {
        for (; *digits; digits++)
            u(1, *digits == '1');
    }
    void append(const Bits& other) {
        for (std::size_t i = 0; i < other.used; i++)
            u(1, other.bytes[i / 8] >> (7 - i % 8) & 1);
    }
};

std::vector<std::int16_t> samples(Console& c, Addr at, std::size_t count) {
    std::vector<std::int16_t> out(count);
    std::memcpy(out.data(), c.bytes(at, 2 * count), 2 * count);
    return out;
}

// What a decoder of 16 bits may differ from the exact sums, in units of its last bit.
void compare(const std::vector<std::int16_t>& got, const std::vector<double>& wanted, double most, double rms) {
    CHECK(got.size() == wanted.size());
    double worst = 0;
    double squares = 0;
    double loudest = 0;
    for (std::size_t i = 0; i < got.size(); i++) {
        const double exact = wanted[i] * 32768;
        const double off = std::abs(got[i] - std::clamp(exact, -32768.0, 32767.0));
        worst = std::max(worst, off);
        squares += off * off;
        loudest = std::max(loudest, std::abs(exact));
    }
    const double mean = std::sqrt(squares / static_cast<double>(got.size()));
    if (std::getenv("VITAEMU_TEST_PRINT"))
        std::printf("loudest %.1f, worst %.2f, rms %.3f\n", loudest, worst, mean);
    CHECK(loudest > 3000 && loudest < 32768);  // something to hear, and nothing limited
    if (worst > most || mean > rms)
        throw TestFailure("sound differs by " + std::to_string(worst) + ", rms " + std::to_string(mean));
}

// ---- MP3 ----

constexpr unsigned kLongBands[23] = {0,  4,  8,   12,  16,  20,  24,  30,  36,  42,  50, 60,
                                     72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576};  // 48 kHz
constexpr unsigned kShortBands[14] = {0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192};
constexpr unsigned kPreemphasis[22] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0};

// The first half of the synthesis window D of 11172-3's table 3-B.3, times 65536. Behind the middle one it is
// turned round, with the other sign except at multiples of 64.
constexpr int kWindow[257] = {
    0,      -1,     -1,     -1,     -1,     -1,     -1,     -2,     -2,     -2,     -2,     -3,     -3,     -4,
    -4,     -5,     -5,     -6,     -7,     -7,     -8,     -9,     -10,    -11,    -13,    -14,    -16,    -17,
    -19,    -21,    -24,    -26,    -29,    -31,    -35,    -38,    -41,    -45,    -49,    -53,    -58,    -63,
    -68,    -73,    -79,    -85,    -91,    -97,    -104,   -111,   -117,   -125,   -132,   -139,   -147,   -154,
    -161,   -169,   -176,   -183,   -190,   -196,   -202,   -208,   213,    218,    222,    225,    227,    228,
    228,    227,    224,    221,    215,    208,    200,    189,    177,    163,    146,    127,    106,    83,
    57,     29,     -2,     -36,    -72,    -111,   -153,   -197,   -244,   -294,   -347,   -401,   -459,   -519,
    -581,   -645,   -711,   -779,   -848,   -919,   -991,   -1064,  -1137,  -1210,  -1283,  -1356,  -1428,  -1498,
    -1567,  -1634,  -1698,  -1759,  -1817,  -1870,  -1919,  -1962,  -2001,  -2032,  -2057,  -2075,  -2085,  -2087,
    -2080,  -2063,  2037,   2000,   1952,   1893,   1822,   1739,   1644,   1535,   1414,   1280,   1131,   970,
    794,    605,    402,    185,    -45,    -288,   -545,   -814,   -1095,  -1388,  -1692,  -2006,  -2330,  -2663,
    -3004,  -3351,  -3705,  -4063,  -4425,  -4788,  -5153,  -5517,  -5879,  -6237,  -6589,  -6935,  -7271,  -7597,
    -7910,  -8209,  -8491,  -8755,  -8998,  -9219,  -9416,  -9585,  -9727,  -9838,  -9916,  -9959,  -9966,  -9935,
    -9863,  -9750,  -9592,  -9389,  -9139,  -8840,  -8492,  -8092,  -7640,  -7134,  6574,   5959,   5288,   4561,
    3776,   2935,   2037,   1082,   70,     -998,   -2122,  -3300,  -4533,  -5818,  -7154,  -8540,  -9975,  -11455,
    -12980, -14548, -16155, -17799, -19478, -21189, -22929, -24694, -26482, -28289, -30112, -31947, -33791, -35640,
    -37489, -39336, -41176, -43006, -44821, -46617, -48390, -50137, -51853, -53534, -55178, -56778, -58333, -59838,
    -61289, -62684, -64019, -65290, -66494, -67629, -68692, -69679, -70590, -71420, -72169, -72835, -73415, -73908,
    -74313, -74630, -74856, -74992, 75038};

// One channel of one granule: what is sent, and what follows from it by the standard.
struct Granule {
    unsigned block = 0;  // 0 long, 1 start, 2 short, 3 stop
    bool mixed = false;
    unsigned gain = 0, subblock_gain[3] = {}, scale = 0, preemphasis = 0, compress = 0;
    unsigned pairs = 0, quads = 0;
    std::array<int, 576> value = {};
    std::array<unsigned, 39> factor = {};  // in the order they are sent

    bool is_short() const { return block == 2; }
    unsigned long_bands() const {
        if (!is_short())
            return 22;
        return mixed ? 8 : 0;
    }

    void make(std::mt19937& random, unsigned block_type, bool mixed_blocks, unsigned loudness) {
        block = block_type;
        mixed = mixed_blocks;
        gain = loudness;
        scale = random() % 2;
        preemphasis = is_short() ? 0 : random() % 2;
        compress = random() % 16;
        for (unsigned& s : subblock_gain)
            s = is_short() ? random() % 3 : 0;
        pairs = 60 + random() % 60;
        quads = 10 + random() % 20;
        for (unsigned i = 0; i < 2 * pairs + 4 * quads; i++) {
            const int most = i < 36 ? 2 : 1;
            value[i] = static_cast<int>(random() % (2 * most + 1)) - most;
        }
    }

    Bits data(std::mt19937& random) {
        static constexpr unsigned kFirst[16] = {0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4};
        static constexpr unsigned kSecond[16] = {0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3};
        static constexpr const char* kSmall[4] = {"1", "001", "01", "000"};
        static constexpr const char* kThree[9] = {"1",     "010",   "000001", "011",   "001",
                                                  "00001", "00011", "00010",  "000000"};
        Bits b;
        unsigned total = 21;  // of factors that are sent
        unsigned first = 11;  // of them with the first width
        if (is_short()) {
            total = mixed ? 8 + 27 : 36;
            first = mixed ? 8 + 9 : 18;
        }
        for (unsigned i = 0; i < total; i++) {
            const unsigned length = i < first ? kFirst[compress] : kSecond[compress];
            factor[i] = random() & ((1u << length) - 1);
            b.u(length, factor[i]);
        }
        const auto sign = [&](int v) {
            if (v)
                b.u(1, v < 0);
        };
        for (unsigned i = 0; i < 2 * pairs; i += 2) {
            const int x = value[i];
            const int y = value[i + 1];
            b.code(i < 36 ? kThree[3 * std::abs(x) + std::abs(y)] : kSmall[2 * std::abs(x) + std::abs(y)]);
            sign(x);
            sign(y);
        }
        for (unsigned n = 0; n < quads; n++) {
            const int* v = &value[2 * pairs + 4 * n];
            unsigned code = 0;
            for (unsigned i = 0; i < 4; i++)
                code = code << 1 | (v[i] == 0);
            b.u(4, code);  // the second table: a bit for each, 1 for none
            for (unsigned i = 0; i < 4; i++)
                sign(v[i]);
        }
        return b;
    }

    void side(Bits& b, std::size_t length) const {
        b.u(12, static_cast<std::uint32_t>(length));
        b.u(9, pairs);
        b.u(8, gain);
        b.u(4, compress);
        b.u(1, block != 0);
        if (block) {
            b.u(2, block);
            b.u(1, mixed);
            b.u(5, 2);  // the tables: lines 0 to 35, and the rest
            b.u(5, 1);
            for (unsigned s : subblock_gain)
                b.u(3, s);
        } else {
            b.u(5, 2);
            b.u(5, 1);
            b.u(5, 1);
            b.u(4, 7);  // eight bands, 36 lines
            b.u(3, 3);
        }
        b.u(1, preemphasis);
        b.u(1, scale);
        b.u(1, 1);
    }

    std::array<double, 576> spectrum() const {
        std::array<double, 576> out = {};
        const double step = scale ? 1 : 0.5;
        const auto exact = [&](unsigned i, double exponent) {
            return std::copysign(std::pow(std::abs(value[i]), 4.0 / 3), value[i]) * std::pow(2, exponent);
        };
        for (unsigned band = 0; band < long_bands(); band++) {
            for (unsigned i = kLongBands[band]; i < kLongBands[band + 1]; i++) {
                out[i] = exact(i, (static_cast<int>(gain) - 210) / 4.0 -
                                      step * ((band < 21 ? factor[band] : 0) + preemphasis * kPreemphasis[band]));
            }
        }
        if (is_short()) {
            unsigned i = mixed ? 36 : 0;
            unsigned n = mixed ? 8 : 0;
            for (unsigned band = mixed ? 3 : 0; band < 13; band++) {
                for (unsigned window = 0; window < 3; window++, n++) {
                    for (unsigned f = kShortBands[band]; f < kShortBands[band + 1]; f++, i++) {
                        out[3 * f + window] =
                            exact(i, (static_cast<int>(gain) - 210) / 4.0 - 2.0 * subblock_gain[window] -
                                         step * (band < 12 ? factor[n] : 0));
                    }
                }
            }
        }
        return out;
    }
};

// The window of a long block; a start and a stop block have one of its halves as of short ones.
double long_window(unsigned block, unsigned i) {
    if (block == 1 && i >= 18) {
        if (i < 24)
            return 1;
        return i < 30 ? std::sin(kPi / 12 * (i - 18 + 0.5)) : 0;
    }
    if (block == 3 && i < 18) {
        if (i < 6)
            return 0;
        return i < 12 ? std::sin(kPi / 12 * (i - 6 + 0.5)) : 1;
    }
    return std::sin(kPi / 36 * (i + 0.5));
}

// The window of the synthesis filter: kWindow up to its middle, and from there back.
double filter_window(unsigned n) {
    if (n <= 256)
        return kWindow[n];
    if (n % 64)
        return -kWindow[512 - n];
    return kWindow[512 - n];
}

// From the lines of a channel to its samples.
struct Synthesis {
    std::array<std::array<double, 18>, 32> before = {};
    std::array<double, 1024> v = {};

    void granule(std::array<double, 576> x, const Granule& g, std::vector<double>& out) {
        static constexpr double kAlias[8] = {-0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037};
        unsigned edges = 32;  // of the bands: aliasing is taken away at those below this one
        if (g.is_short())
            edges = g.mixed ? 2 : 1;
        for (unsigned sb = 1; sb < edges; sb++) {
            for (unsigned i = 0; i < 8; i++) {
                const double cs = 1 / std::sqrt(1 + kAlias[i] * kAlias[i]);
                const double ca = kAlias[i] * cs;
                const double up = x[18 * sb - 1 - i];
                const double down = x[18 * sb + i];
                x[18 * sb - 1 - i] = up * cs - down * ca;
                x[18 * sb + i] = down * cs + up * ca;
            }
        }
        std::array<std::array<double, 32>, 18> slot{};
        for (unsigned sb = 0; sb < 32; sb++) {
            std::array<double, 36> y = {};
            const unsigned block = g.mixed && sb < 2 ? 0 : g.block;
            if (block == 2) {
                for (unsigned window = 0; window < 3; window++) {
                    for (unsigned i = 0; i < 12; i++) {
                        double sum = 0;
                        for (unsigned k = 0; k < 6; k++)
                            sum += x[18 * sb + 3 * k + window] * std::cos(kPi / 24 * (2 * i + 7) * (2 * k + 1));
                        y[6 + 6 * window + i] += sum * std::sin(kPi / 12 * (i + 0.5));
                    }
                }
            } else {
                for (unsigned i = 0; i < 36; i++) {
                    double sum = 0;
                    for (unsigned k = 0; k < 18; k++)
                        sum += x[18 * sb + k] * std::cos(kPi / 72 * (2 * i + 19) * (2 * k + 1));
                    y[i] = sum * long_window(block, i);
                }
            }
            for (unsigned i = 0; i < 18; i++) {
                slot[i][sb] = (y[i] + before[sb][i]) * (i % 2 && sb % 2 ? -1 : 1);
                before[sb][i] = y[18 + i];
            }
        }
        for (const auto& s : slot) {
            std::copy_backward(v.begin(), v.end() - 64, v.end());
            for (unsigned i = 0; i < 64; i++) {
                v[i] = 0;
                for (unsigned k = 0; k < 32; k++)
                    v[i] += std::cos(kPi / 64 * (16 + i) * (2 * k + 1)) * s[k];
            }
            for (unsigned j = 0; j < 32; j++) {
                double sum = 0;
                for (unsigned i = 0; i < 16; i++) {
                    const unsigned n = 32 * i + j;
                    sum += filter_window(n) / 65536 * v[i / 2 * 128 + (i % 2 ? 96 : 0) + j];
                }
                out.push_back(sum);
            }
        }
    }
};

TEST(venezia_mp3) {
    constexpr unsigned kFrames = 24;
    constexpr unsigned kFrameBytes = 960;
    static constexpr unsigned kBlocks[8] = {0, 0, 1, 2, 2, 3, 0, 0};
    std::mt19937 random(3);
    Synthesis synthesis[2];
    std::vector<Bytes> frames;
    std::vector<double> wanted;
    for (unsigned f = 0; f < kFrames; f++) {
        const bool sum_and_difference = f % 4 >= 2;
        Bits head;
        Bits side;
        Bits data;
        head.u(16, 0xFFFB);  // MPEG-1, layer 3, no checksum
        head.u(8, 0xE4);     // 320 kbit/s, 48 kHz
        head.u(8, sum_and_difference ? 0x60 : 0);
        side.u(20, 0);
        std::vector<double> out[2];
        for (unsigned granule = 0; granule < 2; granule++) {
            Granule g[2];
            std::array<double, 576> x[2];
            for (unsigned channel = 0; channel < 2; channel++) {
                const unsigned block = kBlocks[(2 * f + granule) % 8];
                g[channel].make(random, block, block == 2 && f % 8 >= 4, 184 + random() % 8);
                const Bits b = g[channel].data(random);
                g[channel].side(side, b.used);
                data.append(b);
                x[channel] = g[channel].spectrum();
            }
            if (sum_and_difference) {
                for (unsigned i = 0; i < 576; i++) {
                    const double m = x[0][i];
                    const double s = x[1][i];
                    x[0][i] = (m + s) / std::numbers::sqrt2;
                    x[1][i] = (m - s) / std::numbers::sqrt2;
                }
            }
            for (unsigned channel = 0; channel < 2; channel++)
                synthesis[channel].granule(x[channel], g[channel], out[channel]);
        }
        CHECK(side.used == 256);
        Bytes frame = head.bytes;
        frame.insert(frame.end(), side.bytes.begin(), side.bytes.end());
        frame.insert(frame.end(), data.bytes.begin(), data.bytes.end());
        CHECK(frame.size() <= kFrameBytes);
        frame.resize(kFrameBytes);
        frames.push_back(frame);
        for (unsigned i = 0; i < 1152; i++) {
            for (const auto& o : out)
                wanted.push_back(o[i]);
        }
    }

    Console c;
    const Addr control = c.allocate(128);
    const Addr in = c.allocate(kFrameBytes + 0x1000);
    const Addr out = c.allocate(4608);
    c.put(control + 48, {12, 2, 3});  // its size, two channels, MPEG-1
    c.ask(176, {control});
    c.put(control + 32, c.decoder_memory(c.get(control + 36)));
    c.ask(177, {control, c.resource});
    std::vector<std::int16_t> got;
    for (const Bytes& frame : frames) {
        std::memcpy(c.bytes(in, frame.size()), frame.data(), frame.size());
        c.put(control + 4, {in, kFrameBytes, out, 4608});
        c.ask(179, {control});
        CHECK(c.get(control + 8) == kFrameBytes && c.get(control + 16) == 4608);
        const auto some = samples(c, out, 2304);
        got.insert(got.end(), some.begin(), some.end());
    }
    c.ask(178, {control});
    compare(got, wanted, 2, 1);
}

// ---- AAC, low complexity ----

constexpr std::array<unsigned, 50> kAacLong = {0,   4,   8,   12,  16,  20,  24,  28,  32,  36,  40,  48,  56,
                                               64,  72,  80,  88,  96,  108, 120, 132, 144, 160, 176, 196, 216,
                                               240, 264, 292, 320, 352, 384, 416, 448, 480, 512, 544, 576, 608,
                                               640, 672, 704, 736, 768, 800, 832, 864, 896, 928, 1024};  // 48 kHz
constexpr std::array<unsigned, 15> kAacShort = {0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80, 96, 112, 128};

struct AacShape {
    unsigned sequence = 0;  // 0 long, 1 start, 2 eight short, 3 stop
    bool kaiser = false;
    unsigned bands = 0;  // that are sent
    std::vector<unsigned> groups = {1};
    unsigned windows() const { return sequence == 2 ? 8 : 1; }
    unsigned lines() const { return sequence == 2 ? 128 : 1024; }
    unsigned edge(unsigned band) const { return sequence == 2 ? kAacShort[band] : kAacLong[band]; }
};

struct AacChannel {
    std::vector<std::array<double, 1024>> spectrum;  // of each window
    std::vector<double> lpc;                         // of the noise shaping, behind its 1

    // Makes up the lines and writes the channel's stream.
    void make(std::mt19937& random, const AacShape& shape, bool noise_shaping, Bits& b) {
        const bool eight = shape.sequence == 2;
        const auto groups = static_cast<unsigned>(shape.groups.size());
        spectrum.assign(shape.windows(), {});
        // Books: 0 nothing, 5 pairs up to 4 with their signs, 11 pairs with escapes.
        std::vector<std::vector<unsigned>> book(groups, std::vector<unsigned>(shape.bands));
        const auto any_book = [&](unsigned band) -> unsigned {
            if (band % 5 == 4)
                return 0;
            if (band < 3)
                return 11;
            return random() % 4 ? 5 : 11;
        };
        for (auto& g : book) {
            for (unsigned band = 0; band < shape.bands; band++)
                g[band] = any_book(band);
        }
        int gain = 140 + static_cast<int>(random() % 8);
        b.u(8, static_cast<unsigned>(gain));
        const unsigned digits = eight ? 3 : 5;
        const unsigned escape = (1u << digits) - 1;
        for (const auto& g : book) {
            for (unsigned band = 0; band < shape.bands;) {
                unsigned end = band;
                while (end < shape.bands && g[end] == g[band])
                    end++;
                b.u(4, g[band]);
                unsigned length = end - band;
                for (; length >= escape; length -= escape)
                    b.u(digits, escape);
                b.u(digits, length);
                band = end;
            }
        }
        std::vector<std::vector<int>> factor(groups, std::vector<int>(shape.bands));
        for (unsigned g = 0; g < groups; g++) {
            for (unsigned band = 0; band < shape.bands; band++) {
                if (book[g][band]) {
                    static constexpr const char* kCodes[5] = {"1011", "100", "0", "1010", "1100"};  // -2 to 2
                    const int step = std::clamp(static_cast<int>(random() % 5) - 2, 136 - gain, 148 - gain);
                    b.code(kCodes[step + 2]);
                    factor[g][band] = gain += step;
                }
            }
        }
        b.u(1, 0);  // no pulses
        b.u(1, noise_shaping);
        lpc.clear();
        if (noise_shaping) {
            CHECK(!eight);
            constexpr unsigned kOrder = 4;
            b.u(2, 1);  // one filter
            b.u(1, 1);  // coefficients of 4 bits
            b.u(6, 30);
            b.u(5, kOrder);
            b.u(2, 0);  // upwards, not compressed
            for (unsigned m = 1; m <= kOrder; m++) {
                const int c = static_cast<int>(random() % 9) - 4;
                b.u(4, static_cast<unsigned>(c) & 15);
                const double reflection = std::sin(c * kPi / (c >= 0 ? 15 : 17));
                std::vector<double> next = lpc;
                for (unsigned i = 1; i < m; i++)
                    next[i - 1] = lpc[i - 1] + reflection * lpc[m - i - 1];
                next.push_back(reflection);
                lpc = next;
            }
        }
        b.u(1, 0);  // no gain control
        for (unsigned g = 0, window = 0; g < groups; window += shape.groups[g++]) {
            for (unsigned band = 0; band < shape.bands; band++) {
                for (unsigned w = window; w < window + shape.groups[g]; w++) {
                    for (unsigned i = shape.edge(band); i < shape.edge(band + 1) && book[g][band]; i += 2) {
                        int x[2];
                        pair(random, book[g][band], x, b);
                        for (unsigned n = 0; n < 2; n++) {
                            spectrum[w][i + n] = std::copysign(std::pow(std::abs(x[n]), 4.0 / 3), x[n]) *
                                                 std::pow(2, (factor[g][band] - 100) / 4.0) / 32768;
                        }
                    }
                }
            }
        }
    }

    static void pair(std::mt19937& random, unsigned book, int (&x)[2], Bits& b) {
        if (book == 5) {
            static constexpr const char* kCodes[9] = {"11010", "1000",  "11001", "1011", "0",
                                                      "1010",  "11000", "1001",  "11011"};  // from -1, -1 to 1, 1
            static constexpr const char* kTwo[4] = {"1110000", "1110011", "1110001", "1110010"};
            static constexpr int kTwoAre[4][2] = {{-2, 0}, {0, -2}, {0, 2}, {2, 0}};
            unsigned n = random() % 13;
            if (n >= 9) {
                n -= 9;
                b.code(kTwo[n]);
                x[0] = kTwoAre[n][0];
                x[1] = kTwoAre[n][1];
                return;
            }
            b.code(kCodes[n]);
            x[0] = static_cast<int>(n / 3) - 1;
            x[1] = static_cast<int>(n % 3) - 1;
            return;
        }
        static constexpr const char* kCodes[5] = {"0000", "00110", "00101", "0001",
                                                  "00100"};  // 0 0, 0 1, 1 0, 1 1, and two escapes
        const unsigned n = random() % 8 ? random() % 4 : 4;
        b.code(kCodes[n]);
        x[0] = n == 4 ? 16 + static_cast<int>(random() % 40) : static_cast<int>(n >> 1);
        x[1] = n == 4 ? 16 + static_cast<int>(random() % 40) : static_cast<int>(n & 1);
        const int amount[2] = {x[0], x[1]};
        for (int& v : x) {
            if (v) {
                const bool negative = random() % 2;
                b.u(1, negative);
                v = negative ? -v : v;
            }
        }
        for (int v : amount) {
            if (v >= 16) {
                const unsigned longer = v >= 32;  // ones, a zero, and that many bits more than four
                b.u(longer + 1, longer ? 2 : 0);
                b.u(4 + longer, static_cast<unsigned>(v) - (16u << longer));
            }
        }
    }

    void shape_noise(const AacShape& shape) {
        if (lpc.empty())
            return;
        const unsigned top = std::min({49u, 40u, shape.bands});
        const unsigned bottom = std::min({49u - 30, 40u, shape.bands});
        auto& x = spectrum[0];
        for (unsigned i = kAacLong[bottom]; i < kAacLong[top]; i++) {
            for (unsigned n = 1; n <= lpc.size() && i - kAacLong[bottom] >= n; n++)
                x[i] -= lpc[n - 1] * x[i - n];
        }
    }
};

std::vector<double> aac_slope(unsigned size, bool kaiser) {
    std::vector<double> w(size);
    if (!kaiser) {
        for (unsigned i = 0; i < size; i++)
            w[i] = std::sin(kPi / (2 * size) * (i + 0.5));
        return w;
    }
    const double alpha = kPi * (size == 1024 ? 4 : 6);
    const auto bessel = [](double x) {
        double sum = 1;
        double term = 1;
        for (unsigned k = 1; k < 60; k++)
            sum += term *= (x / 2 / k) * (x / 2 / k);
        return sum;
    };
    double sum = 0;
    for (unsigned i = 0; i <= size; i++) {
        const double r = 2.0 * i / size - 1;
        sum += bessel(alpha * std::sqrt(1 - r * r));
        if (i < size)
            w[i] = sum;
    }
    for (double& v : w)
        v = std::sqrt(v / sum);
    return w;
}

struct AacSynthesis {
    std::array<double, 1024> before = {};
    bool kaiser = false;

    static std::vector<double> transform(const double* x, unsigned lines) {
        std::vector<double> y(2 * lines);
        std::vector<double> cosine(8 * lines);
        for (unsigned i = 0; i < 8 * lines; i++)
            cosine[i] = std::cos(kPi / (4 * lines) * i);
        for (std::size_t n = 0; n < 2 * lines; n++) {
            for (std::size_t k = 0; k < lines; k++) {
                if (x[k] != 0)
                    y[n] += x[k] * cosine[(2 * n + 1 + lines) * (2 * k + 1) % (8 * lines)];
            }
            y[n] /= lines;
        }
        return y;
    }

    void block(const AacChannel& c, const AacShape& shape, std::vector<double>& out) {
        std::array<double, 2048> y = {};
        const auto long_before = aac_slope(1024, kaiser);
        const auto long_now = aac_slope(1024, shape.kaiser);
        const auto short_before = aac_slope(128, kaiser);
        const auto short_now = aac_slope(128, shape.kaiser);
        if (shape.sequence == 2) {
            for (unsigned w = 0; w < 8; w++) {
                const auto part = transform(c.spectrum[w].data(), 128);
                for (unsigned i = 0; i < 128; i++) {
                    y[448 + 128 * w + i] += part[i] * (w ? short_now : short_before)[i];
                    y[576 + 128 * w + i] += part[128 + i] * short_now[127 - i];
                }
            }
        } else {
            const auto whole = transform(c.spectrum[0].data(), 1024);
            // The window's halves: of a long block, or of one next to short blocks.
            const auto rising = [&](unsigned i) -> double {
                if (shape.sequence != 3)
                    return long_before[i];
                if (i < 448)
                    return 0;
                return i < 576 ? short_before[i - 448] : 1;
            };
            const auto falling = [&](unsigned i) -> double {
                if (shape.sequence != 1)
                    return long_now[1023 - i];
                if (i < 448)
                    return 1;
                return i < 576 ? short_now[575 - i] : 0;
            };
            for (unsigned i = 0; i < 1024; i++) {
                y[i] = whole[i] * rising(i);
                y[1024 + i] = whole[1024 + i] * falling(i);
            }
        }
        for (unsigned i = 0; i < 1024; i++) {
            out.push_back(y[i] + before[i]);
            before[i] = y[1024 + i];
        }
        kaiser = shape.kaiser;
    }
};

TEST(venezia_aac) {
    constexpr unsigned kFrames = 24;
    static constexpr unsigned kSequences[8] = {0, 0, 1, 2, 2, 3, 0, 0};
    std::mt19937 random(5);
    AacSynthesis synthesis[2];
    std::vector<Bytes> frames;
    std::vector<double> wanted;
    for (unsigned f = 0; f < kFrames; f++) {
        AacShape shape;
        shape.sequence = kSequences[f % 8];
        shape.kaiser = f % 7 >= 4;
        shape.bands = shape.sequence == 2 ? 10 + random() % 5 : 30 + random() % 20;
        Bits b;
        b.u(3, 1);  // a pair of channels
        b.u(4, 0);
        b.u(1, 1);  // with one window
        b.u(1, 0);
        b.u(2, shape.sequence);
        b.u(1, shape.kaiser);
        if (shape.sequence == 2) {
            const unsigned grouping = random() % 128;
            for (unsigned i = 7; i--;) {
                if (grouping >> i & 1) {
                    shape.groups.back()++;
                } else {
                    shape.groups.push_back(1);
                }
            }
            b.u(4, shape.bands);
            b.u(7, grouping);
        } else {
            b.u(6, shape.bands);
            b.u(1, 0);  // no prediction
        }
        const unsigned mask = f % 3;  // no sum and difference, in some bands, in all
        std::vector<std::vector<bool>> sum(shape.groups.size(), std::vector<bool>(shape.bands, mask == 2));
        b.u(2, mask);
        if (mask == 1) {
            for (auto& g : sum) {
                for (auto&& band : g)
                    b.u(1, band = random() % 2);
            }
        }
        AacChannel channel[2];
        for (AacChannel& c : channel)
            c.make(random, shape, shape.sequence != 2 && f % 2, b);
        b.u(3, 7);  // the end

        for (unsigned g = 0, window = 0; g < shape.groups.size(); window += shape.groups[g++]) {
            for (unsigned band = 0; band < shape.bands; band++) {
                for (unsigned w = window; w < window + shape.groups[g] && sum[g][band]; w++) {
                    for (unsigned i = shape.edge(band); i < shape.edge(band + 1); i++) {
                        const double m = channel[0].spectrum[w][i];
                        const double s = channel[1].spectrum[w][i];
                        channel[0].spectrum[w][i] = m + s;
                        channel[1].spectrum[w][i] = m - s;
                    }
                }
            }
        }
        std::vector<double> out[2];
        for (unsigned n = 0; n < 2; n++) {
            channel[n].shape_noise(shape);
            synthesis[n].block(channel[n], shape, out[n]);
        }
        for (unsigned i = 0; i < 1024; i++) {
            for (const auto& o : out)
                wanted.push_back(o[i]);
        }

        Bits head;
        head.u(16, 0xFFF1);  // no checksum
        head.u(2, 1);        // low complexity
        head.u(4, 3);        // 48 kHz
        head.u(1, 0);
        head.u(3, 2);
        head.u(4, 0);
        head.u(13, static_cast<std::uint32_t>(7 + b.bytes.size()));
        head.u(11, 0x7FF);
        head.u(2, 0);
        Bytes frame = head.bytes;
        frame.insert(frame.end(), b.bytes.begin(), b.bytes.end());
        CHECK(frame.size() <= 1536);
        frames.push_back(frame);
    }

    Console c;
    const Addr control = c.allocate(128);
    const Addr in = c.allocate(1536);
    const Addr out = c.allocate(8192);             // it works with 32 bits there
    c.put(control + 48, {24, 1, 2, 48000, 0, 0});  // its size, with frame headers, two channels
    c.ask(192, {control, 0});
    c.put(control + 32, c.decoder_memory(c.get(control + 36)));
    c.ask(193, {control, c.resource});
    std::vector<std::int16_t> got;
    for (const Bytes& frame : frames) {
        std::memcpy(c.bytes(in, frame.size()), frame.data(), frame.size());
        c.put(control + 4, {in, 1536, out, 4096});
        c.ask(195, {control});
        CHECK(c.get(control + 8) == frame.size() && c.get(control + 16) == 4096);
        const auto some = samples(c, out, 2048);
        got.insert(got.end(), some.begin(), some.end());
    }
    c.ask(194, {control});
    compare(got, wanted, 2, 1);
}

// ---- ATRAC9 ----
//
// The format is not published. What is used of it here: a frame gives each of up to 30 units of lines a scale factor
// (a step of 2) and a precision, scale factor less "gradient". From 7 on the lines follow as plain numbers of
// precision + 1 bits; above 15 the rest of the bits come behind all of the channel's lines as a second, finer
// number. Below 7 they are in codebooks, which are not repeated here: venezia_atrac9_books.

constexpr unsigned kAt9Units[31] = {0,  2,  4,  6,  8,  10,  12,  14,  16,  20,  24,  28,  32,  40,  48, 56,
                                    64, 72, 80, 88, 96, 112, 128, 144, 160, 176, 192, 208, 224, 240, 256};
constexpr unsigned kAt9Bands[16] = {10, 12, 13, 14, 15, 16, 18, 20, 21, 22, 23, 24, 25, 26, 28, 30};

struct At9Kind {
    unsigned rate, lines, bands, both;  // `both`: the bands that each channel of a pair has for itself
    unsigned layout;                    // 0 one channel, 1 two apart, 2 a pair
    unsigned frames, frame_bytes;       // of a superframe
    unsigned channels() const { return layout ? 2 : 1; }
};

struct At9Synthesis {
    std::vector<double> before;

    void block(const std::vector<double>& x, std::vector<double>& out) {
        const std::size_t size = x.size();
        before.resize(size);
        std::vector<double> y(2 * size);
        for (std::size_t n = 0; n < 2 * size; n++) {
            for (std::size_t k = 0; k < size; k++) {
                y[n] += x[k] * std::cos(kPi / static_cast<double>(size) *
                                        (static_cast<double>(n) + 0.5 + static_cast<double>(size) / 2) *
                                        (static_cast<double>(k) + 0.5));
            }
        }
        // The encoder's window is a raised cosine; the decoder's makes the two of them whole.
        const auto window = [&](std::size_t i) {
            const auto one = [&](std::size_t n) {
                return (std::sin(((static_cast<double>(n) + 0.5) / static_cast<double>(size) - 0.5) * kPi) + 1) / 2;
            };
            const double w = one(i);
            const double other = one(size - 1 - i);
            return w / (w * w + other * other);
        };
        for (std::size_t i = 0; i < size; i++) {
            out.push_back(before[i] + y[i] * window(i));
            before[i] = y[size + i] * window(size - 1 - i);
        }
    }
};

// One block of a frame: what it says is added to `b`, and its lines are in `lines`. How loud
// a scale factor is was measured with this test.
void at9_block(std::mt19937& random, const At9Kind& kind, bool pair, bool first, Bits& b,
               std::vector<double> (&lines)[2]) {
    const unsigned units = kAt9Bands[kind.bands];
    const unsigned both = pair ? kAt9Bands[kind.both] : units;
    b.u(1, !first);
    b.u(1, !first);  // later frames have the same bands
    if (first) {
        b.u(4, kind.bands);
        if (pair)
            b.u(4, kind.both);
        b.u(1, 0);
    }
    const unsigned gradient = 5 + random() % 4;
    b.u(2, 0);
    b.u(6, 0);
    b.u(6, 0);
    b.u(5, gradient);
    b.u(5, gradient);
    b.u(4, 0);
    unsigned whole = 0;
    std::vector<bool> negative(30);
    if (pair) {
        b.u(1, whole = random() % 2);
        b.u(1, 1);
        for (unsigned u = both; u < units; u++)
            b.u(1, negative[u] = random() % 2);
    }
    b.u(1, 0);
    std::array<int, 30> factor = {};
    std::array<int, 30> louder = {};
    for (unsigned channel = 0; channel < (pair ? 2u : 1u); channel++) {
        b.u(2, 1);
        if (channel == 0) {
            b.u(2, 3);  // plain numbers of 5 bits
            for (unsigned u = 0; u < units; u++) {
                b.u(5, static_cast<unsigned>(
                           factor[u] = static_cast<int>(gradient + (u < 6 ? 15 + random() % 4 : 7 + random() % 3))));
            }
        } else {
            b.u(2, 0);  // against the first channel: 0, -1 or 1
            for (unsigned u = 0; u < units; u++) {
                const int by = static_cast<int>(random() % 3) - 1;
                const int step = factor[u] + by < static_cast<int>(gradient) + 7 ? 0 : by;
                const char* const change = step < 0 ? "10" : "11";
                b.code(step == 0 ? "0" : change);
                factor[u] += step;
            }
        }
        for (unsigned u = 0; u < units; u++)  // what the other channel copies is as loud as its own factor says
            louder[u] += channel == whole ? -factor[u] : factor[u];
        const unsigned count = channel == whole ? units : both;
        lines[channel].assign(kind.lines, 0);
        const auto number = [&](unsigned bits) {
            const int most = (1 << (bits - 1)) - 1;
            const int v = static_cast<int>(random() % (2 * most + 1)) - most;
            b.u(bits, static_cast<unsigned>(v) & ((1u << bits) - 1));
            return v;
        };
        for (const bool fine : {false, true}) {
            for (unsigned u = 0; u < count; u++) {
                const int precision = factor[u] - static_cast<int>(gradient);
                const int more = precision - 15;
                if (fine && more < 1)
                    continue;
                const double loud = std::pow(2, factor[u] - 29);
                const double step = 1.0 / ((1 << (std::min(precision, 15) + 1)) - 1);
                for (unsigned i = kAt9Units[u]; i < kAt9Units[u + 1]; i++) {
                    lines[channel][i] +=
                        loud * (fine ? number(static_cast<unsigned>(more) + 1) * step / ((2 << more) - 1)
                                     : number(static_cast<unsigned>(std::min(precision, 15)) + 1) * step);
                }
            }
        }
    }
    if (pair) {
        for (unsigned u = both; u < units; u++) {
            for (unsigned i = kAt9Units[u]; i < kAt9Units[u + 1]; i++)
                lines[!whole][i] = lines[whole][i] * std::pow(2, louder[u]) * (negative[u] ? -1 : 1);
        }
    }
    while (b.used % 8)
        b.u(1, 0);
}

// What a file has in front of its superframes.
std::uint32_t at9_config(const At9Kind& kind) {
    Bits config;
    config.u(8, 0xFE);
    config.u(4, kind.rate);
    config.u(3, kind.layout);
    config.u(1, 0);
    config.u(11, kind.frame_bytes - 1);
    config.u(2, static_cast<unsigned>(std::countr_zero(kind.frames)));
    config.u(3, 0);
    std::uint32_t word;
    std::memcpy(&word, config.bytes.data(), 4);
    return word;
}

// A decoder in the firmware for streams of one kind.
struct At9Decoder {
    Console c;
    unsigned pcm;
    Addr control = c.allocate(128), in = c.allocate(1024), out;

    explicit At9Decoder(const At9Kind& kind) : pcm(kind.lines * kind.channels() * 2), out(c.allocate(pcm)) {
        c.put(control + 52, at9_config(kind));
        c.put(control + 48, 28);
        c.put(control + 56, kind.channels());
        c.ask(128, {control});
        c.put(control + 20, 16);
        c.put(control + 32, c.decoder_memory(c.get(control + 108)));
        c.put(control + 76, {c.decoder_memory(1024), c.decoder_memory(1024)});
        c.ask(129, {control, c.resource});
        CHECK(c.get(control + 72) == kind.frames);
    }
    // The next frame; the answer is the number of channels or an error.
    std::int32_t frame(std::span<const std::uint8_t> data) {
        std::memcpy(c.bytes(in, data.size()), data.data(), data.size());
        c.put(control + 4, {in, static_cast<std::uint32_t>(data.size()), out, pcm});
        return c.call(132, {control});
    }
    unsigned used() { return c.get(control + 8); }
};

std::vector<std::int16_t> at9_decode(const At9Kind& kind, const std::vector<Bytes>& superframes) {
    At9Decoder decoder(kind);
    std::vector<std::int16_t> got;
    for (const Bytes& data : superframes) {
        for (std::size_t f = 0, at = 0; f < kind.frames; f++) {
            CHECK(decoder.frame(std::span(data).subspan(at)) == static_cast<std::int32_t>(kind.channels()));
            at += decoder.used();
            CHECK(decoder.c.get(decoder.control + 16) == decoder.pcm && (at == data.size()) == (f + 1 == kind.frames));
            const auto some = samples(decoder.c, decoder.out, decoder.pcm / 2);
            got.insert(got.end(), some.begin(), some.end());
        }
    }
    decoder.c.ask(130, {decoder.control});
    return got;
}

// The same through the synthesizer, as games play it: its module reads the superframes from the program's memory, and
// has to give what the decoder alone gives. Played at the synthesizer's own rate, whatever the stream says.
void at9_play(const At9Kind& kind, const std::vector<Bytes>& superframes, const std::vector<std::int16_t>& wanted) {
    using namespace testngs;
    Console c;
    Synthesizer s(c);
    Bytes all;
    for (const Bytes& data : superframes)
        all.insert(all.end(), data.begin(), data.end());
    const Source source(c, all.data(), all.size());
    Words user = {testngs::kind(kAtrac9), 96, Source::kProgram, source.size, 0xFFFF'0000, 0};
    user.resize(18);
    user.insert(user.end(),
                {f(kRate), f(1), 0, 0, kind.channels() | (kind.channels() == 2 ? 0x1'0000u : 0), at9_config(kind)});
    const Voice v = s.make({{kAtrac9, {}, {0}, user}, {kOutput, {0}, {}}});
    source.open(c, v, 96);
    const std::size_t each = wanted.size() / kind.channels();
    const Pair got = run(s, v, static_cast<unsigned>(each / kSamples));
    CHECK(got.of[0].size() == each);
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < each; i++) {
        for (unsigned channel = 0; channel < 2; channel++) {
            wrong +=
                got.of[channel][i] * 32768 != wanted[i * kind.channels() + (channel < kind.channels() ? channel : 0)];
        }
    }
    if (std::getenv("VITAEMU_TEST_PRINT"))
        std::printf("through the synthesizer: %zu of %zu samples differ\n", wrong, 2 * each);
    CHECK(wrong == 0);
}

TEST(venezia_atrac9) {
    static constexpr At9Kind kKinds[] = {
        {7, 256, 7, 3, 2, 4, 256}, {4, 128, 3, 3, 1, 2, 256}, {1, 64, 5, 5, 0, 1, 200}};
    for (const At9Kind& kind : kKinds) {
        std::mt19937 random(kind.rate);
        At9Synthesis synthesis[2];
        std::vector<Bytes> superframes;
        std::vector<double> wanted;
        for (unsigned n = 0; n < 32 / kind.frames; n++) {
            Bits b;
            for (unsigned f = 0; f < kind.frames; f++) {
                std::vector<double> lines[2];
                std::vector<double> out[2];
                if (kind.layout == 2) {
                    at9_block(random, kind, true, f == 0, b, lines);
                } else {
                    for (unsigned channel = 0; channel < kind.channels(); channel++) {
                        std::vector<double> one[2];
                        at9_block(random, kind, false, f == 0, b, one);
                        lines[channel] = one[0];
                    }
                }
                for (unsigned channel = 0; channel < kind.channels(); channel++)
                    synthesis[channel].block(lines[channel], out[channel]);
                for (unsigned i = 0; i < kind.lines; i++) {
                    for (unsigned channel = 0; channel < kind.channels(); channel++)
                        wanted.push_back(out[channel][i]);
                }
            }
            CHECK(b.bytes.size() <= kind.frames * kind.frame_bytes);
            b.bytes.resize(kind.frames * kind.frame_bytes, 1);  // what is left over is ones
            superframes.push_back(b.bytes);
        }
        const auto got = at9_decode(kind, superframes);
        compare(got, wanted, 2, 1);
        at9_play(kind, superframes, got);
    }
}

// Frames of low precision, whose lines are codes: any bits are some codes, so random ones do. The books are the
// firmware's own and are not repeated here, so there is nothing to compare with. The hash is of what the firmware
// gave on this interpreter when venezia_atrac9 agreed with the formulas: it tells of changes, not of truth.
TEST(venezia_atrac9_books) {
    std::uint64_t hash = 0xCBF2'9CE4'8422'2325;
    const auto add = [&](std::span<const std::uint8_t> data) {
        for (const std::uint8_t v : data)
            hash = (hash ^ v) * 0x100'0000'01B3;
    };
    unsigned decoded = 0;
    for (const At9Kind& kind : {At9Kind{7, 256, 15, 15, 0, 4, 256}, At9Kind{7, 256, 15, 6, 2, 4, 256}}) {
        std::mt19937 random(kind.layout);
        At9Decoder decoder(kind);
        for (unsigned n = 0; n < 24; n++) {
            Bits b;
            b.u(2, 0);
            b.u(4, kind.bands);
            if (kind.layout == 2)
                b.u(4, kind.both);
            b.u(1, 0);
            const unsigned mode = n % 4;
            const unsigned gradient = 12;
            b.u(2, mode);
            if (mode == 0) {  // from one unit to another, along the firmware's curves
                b.u(6, random() % 8);
                b.u(6, 8 + random() % 20);
                b.u(5, gradient - random() % 4);
                b.u(5, gradient + random() % 4);
            } else {
                b.u(5, random() % 20);
                b.u(5, gradient - 4);
            }
            b.u(4, random() % 16);
            if (kind.layout == 2)
                b.u(2, random() % 2 << 1);
            b.u(1, 0);
            b.u(2, 1);
            b.u(2, 3);
            for (unsigned u = 0; u < kAt9Bands[kind.bands]; u++)
                b.u(5, gradient + random() % (mode ? 12 : 7));
            while (b.used < 1024 * 8)
                b.u(1, random() % 2);
            const std::int32_t answer = decoder.frame(b.bytes);
            decoded += answer > 0;
            add({reinterpret_cast<const std::uint8_t*>(&answer), 4});
            add({decoder.c.bytes(decoder.out, decoder.pcm), decoder.pcm});
            decoder.c.ask(134, {decoder.control});  // to the start of a superframe
        }
    }
    CHECK(decoded >= 30);  // the second channel's random factors may leave their range
    if (hash != 2206124467844375919u)
        throw TestFailure("another hash: " + std::to_string(hash) + ", decoded " + std::to_string(decoded));
}

}  // namespace

}  // namespace vitaemu
