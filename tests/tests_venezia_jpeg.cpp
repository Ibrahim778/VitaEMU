// Venezia's own firmware and JPEG (ITU-T T.81): pictures that are made up here come out as the standard's formula
// says, colours are converted, and what its encoder writes is read again.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <random>

#include "venezia_firmware.h"

namespace vitaemu {

using testvnz::Console;

namespace {

constexpr std::array<std::uint8_t, 64> kZigzag = [] {
    std::array<std::uint8_t, 64> order = {};
    unsigned n = 0;
    for (int sum = 0; sum < 15; sum++) {
        for (int i = std::max(0, sum - 7); i <= std::min(sum, 7); i++)
            order[n++] = static_cast<std::uint8_t>(sum % 2 ? 8 * i + sum - i : 8 * (sum - i) + i);
    }
    return order;
}();

using Block = std::array<int, 64>;  // quantised, in the order of rows

struct Code {
    unsigned bits = 0, value = 0;
};

struct Component {
    unsigned h = 1, v = 1, columns = 0, rows = 0;  // blocks, whole MCUs
    unsigned real_columns = 0, real_rows = 0;      // blocks that the picture touches
    std::vector<Block> blocks;
    std::array<unsigned, 64> quant = {};
};

struct Picture {
    unsigned width, height, restart;
    std::vector<Component> components;
    std::array<std::array<Code, 256>, 2> codes = {};  // DC, AC
    Bytes out;
    std::uint32_t held = 0;
    unsigned count = 0;

    unsigned most(unsigned Component::* what) const {
        unsigned m = 0;
        for (const Component& c : components)
            m = std::max(m, c.*what);
        return m;
    }

    Picture(std::mt19937& random, unsigned w, unsigned h, std::initializer_list<std::pair<unsigned, unsigned>> sampling,
            unsigned restarts, bool edges_bare)
        : width(w), height(h), restart(restarts) {
        for (const auto& [ch, cv] : sampling) {
            components.emplace_back();
            components.back().h = ch;
            components.back().v = cv;
        }
        const unsigned mcu_w = 8 * most(&Component::h);
        const unsigned mcu_h = 8 * most(&Component::v);
        for (Component& c : components) {
            c.columns = (w + mcu_w - 1) / mcu_w * c.h;
            c.rows = (h + mcu_h - 1) / mcu_h * c.v;
            c.real_columns = ((w * c.h * 8 + mcu_w - 1) / mcu_w + 7) / 8;
            c.real_rows = ((h * c.v * 8 + mcu_h - 1) / mcu_h + 7) / 8;
            for (unsigned i = 0; i < 64; i++)
                c.quant[i] = 4 + i / 4 + random() % 4;
            for (unsigned n = 0; n < c.columns * c.rows; n++) {
                Block b = {};
                b[0] = static_cast<int>(random() % 160) - 80;
                const bool bare = edges_bare && (n % c.columns >= c.real_columns || n / c.columns >= c.real_rows);
                for (unsigned i = random() % 14; i-- && !bare;) {
                    // One after the other: in one expression each compiler has an order of its own.
                    const unsigned among = random() % 4 ? 12 : 63;
                    const unsigned at = 1 + random() % among;
                    b[kZigzag[at]] = static_cast<int>(random() % 13) - 6;
                }
                c.blocks.push_back(b);
            }
        }
    }

    void bits(unsigned n, unsigned value) {
        while (n--) {
            held = held << 1 | (value >> n & 1);
            if (++count == 8) {
                out.push_back(static_cast<std::uint8_t>(held));
                if (out.back() == 0xFF)
                    out.push_back(0);
                count = 0;
            }
        }
    }
    void align() {
        while (count)
            bits(1, 1);
    }
    void symbol(unsigned table, unsigned s) {
        CHECK(codes[table][s].bits != 0);
        bits(codes[table][s].bits, codes[table][s].value);
    }
    static unsigned size_of(int v) {
        unsigned n = 0;
        for (int a = std::abs(v); a; a >>= 1)
            n++;
        return n;
    }
    void amount(int v, unsigned size) { bits(size, static_cast<unsigned>(v < 0 ? v - 1 : v)); }
    void marker(unsigned code, std::initializer_list<unsigned> bytes) {
        out.insert(out.end(),
                   {0xFF, static_cast<std::uint8_t>(code), static_cast<std::uint8_t>((bytes.size() + 2) >> 8),
                    static_cast<std::uint8_t>(bytes.size() + 2)});
        for (unsigned b : bytes)
            out.push_back(static_cast<std::uint8_t>(b));
    }
    // A table with codes of two lengths: the second ones are longer than a byte.
    void huffman(unsigned kind, const std::vector<unsigned>& symbols, unsigned first_length, unsigned first,
                 unsigned second_length) {
        out.insert(out.end(), {0xFF, 0xC4, 0, static_cast<std::uint8_t>(19 + symbols.size()),
                               static_cast<std::uint8_t>(kind << 4)});
        const auto codes_of_length = [&](unsigned length) -> std::size_t {
            if (length == first_length)
                return first;
            if (length == second_length)
                return symbols.size() - first;
            return 0;
        };
        for (unsigned length = 1; length <= 16; length++)
            out.push_back(static_cast<std::uint8_t>(codes_of_length(length)));
        for (unsigned i = 0; i < symbols.size(); i++) {
            out.push_back(static_cast<std::uint8_t>(symbols[i]));
            codes[kind][symbols[i]] = i < first
                                          ? Code{first_length, i}
                                          : Code{second_length, (first << (second_length - first_length)) + i - first};
        }
    }

    void headers(bool progressive) {
        out = {0xFF, 0xD8};
        marker(0xE0, {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
        for (unsigned n = 0; n < components.size(); n++) {
            out.insert(out.end(), {0xFF, 0xDB, 0, 67, static_cast<std::uint8_t>(n)});
            for (unsigned i = 0; i < 64; i++)
                out.push_back(static_cast<std::uint8_t>(components[n].quant[kZigzag[i]]));
        }
        const std::size_t count_of = components.size();
        out.insert(out.end(), {0xFF, static_cast<std::uint8_t>(progressive ? 0xC2 : 0xC0), 0,
                               static_cast<std::uint8_t>(8 + 3 * count_of), 8, static_cast<std::uint8_t>(height >> 8),
                               static_cast<std::uint8_t>(height), static_cast<std::uint8_t>(width >> 8),
                               static_cast<std::uint8_t>(width), static_cast<std::uint8_t>(count_of)});
        for (unsigned n = 0; n < count_of; n++) {
            out.insert(out.end(), {static_cast<std::uint8_t>(n + 1),
                                   static_cast<std::uint8_t>(components[n].h << 4 | components[n].v),
                                   static_cast<std::uint8_t>(n)});
        }
        huffman(0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, 4, 8, 9);
        std::vector<unsigned> ac;
        for (unsigned size = 0; size <= 10; size++) {
            for (unsigned run = 0; run < 16; run++)
                ac.push_back(run << 4 | size);
        }
        huffman(1, ac, 8, 100, 10);
        if (restart)
            marker(0xDD, {restart >> 8, restart & 0xFF});
    }
    void scan(const std::vector<unsigned>& which, unsigned first, unsigned last, unsigned high, unsigned low) {
        out.insert(out.end(), {0xFF, 0xDA, 0, static_cast<std::uint8_t>(6 + 2 * which.size()),
                               static_cast<std::uint8_t>(which.size())});
        for (unsigned n : which)
            out.insert(out.end(), {static_cast<std::uint8_t>(n + 1), 0});
        out.insert(out.end(), {static_cast<std::uint8_t>(first), static_cast<std::uint8_t>(last),
                               static_cast<std::uint8_t>(high << 4 | low)});
        std::array<int, 3> dc = {};
        unsigned ends = 0;  // blocks that end at once, not yet written
        const auto write_ends = [&] {
            if (ends) {
                const unsigned size = size_of(static_cast<int>(ends)) - 1;
                symbol(1, size << 4);
                bits(size, ends);
                ends = 0;
            }
        };
        const auto block = [&](unsigned n, const Block& b) {
            unsigned k = first;
            if (first == 0) {
                if (high) {
                    bits(1, static_cast<unsigned>(b[0]) & 1);
                    return;
                }
                const int v = b[0] >> low;
                const int by = v - dc[n];
                dc[n] = v;
                symbol(0, size_of(by));
                amount(by, size_of(by));
                k = 1;
            }
            unsigned run = 0;
            if (high) {  // one more bit of each line
                Bytes later;
                unsigned end = 0;
                for (unsigned i = k; i <= last; i++) {
                    if (std::abs(b[kZigzag[i]]) == 1)
                        end = i;
                }
                const auto write_later = [&] {
                    for (std::uint8_t bit : later)
                        bits(1, bit);
                    later.clear();
                };
                for (; k <= last; k++) {
                    const int v = b[kZigzag[k]];
                    if (v == 0) {
                        run++;
                        continue;
                    }
                    for (; run > 15 && k <= end; run -= 16) {
                        symbol(1, 0xF0);
                        write_later();
                    }
                    if (std::abs(v) > 1) {
                        later.push_back(std::abs(v) & 1);
                        continue;
                    }
                    symbol(1, run << 4 | 1);
                    bits(1, v > 0);
                    write_later();
                    run = 0;
                }
                if (run || !later.empty()) {
                    symbol(1, 0);
                    write_later();
                }
                return;
            }
            for (; k <= last; k++) {
                const int whole = b[kZigzag[k]];
                const int v = whole < 0 ? -(-whole >> low) : whole >> low;
                if (v == 0) {
                    run++;
                    continue;
                }
                write_ends();
                for (; run > 15; run -= 16)
                    symbol(1, 0xF0);
                symbol(1, run << 4 | size_of(v));
                amount(v, size_of(v));
                run = 0;
            }
            if (run) {
                ends++;
                if (first == 0)
                    write_ends();
            }
        };
        unsigned done = 0;
        unsigned restarts = 0;
        const auto unit = [&] {
            if (restart && done && done % restart == 0) {
                write_ends();
                align();
                out.insert(out.end(), {0xFF, static_cast<std::uint8_t>(0xD0 + restarts++ % 8)});
                dc = {};
            }
            done++;
        };
        if (which.size() == 1) {
            const Component& c = components[which[0]];
            for (unsigned y = 0; y < c.real_rows; y++) {
                for (unsigned x = 0; x < c.real_columns; x++) {
                    unit();
                    block(which[0], c.blocks[y * c.columns + x]);
                }
            }
        } else {
            for (unsigned y = 0; y < components[0].rows / components[0].v; y++) {
                for (unsigned x = 0; x < components[0].columns / components[0].h; x++) {
                    unit();
                    for (unsigned n : which) {
                        const Component& c = components[n];
                        for (unsigned i = 0; i < c.h * c.v; i++)
                            block(n, c.blocks[(y * c.v + i / c.h) * c.columns + x * c.h + i % c.h]);
                    }
                }
            }
        }
        write_ends();
        align();
    }
    const Bytes& write(bool progressive) {
        headers(progressive);
        std::vector<unsigned> all;
        all.reserve(components.size());
        for (unsigned n = 0; n < components.size(); n++)
            all.push_back(n);
        if (progressive) {
            scan(all, 0, 0, 0, 1);
            for (unsigned n : all)
                scan({n}, 1, 63, 0, 1);
            scan(all, 0, 0, 1, 0);
            for (unsigned n : all) {
                scan({n}, 1, 20, 1, 0);
                scan({n}, 21, 63, 1, 0);
            }
        } else {
            scan(all, 0, 63, 0, 0);
        }
        out.insert(out.end(), {0xFF, 0xD9});
        return out;
    }

    // A component's samples when a block is made `size` samples wide.
    std::vector<double> samples(unsigned n, unsigned size) const {
        const Component& c = components[n];
        std::vector<double> plane(std::size_t{c.columns} * c.rows * size * size);
        for (unsigned b = 0; b < c.blocks.size(); b++) {
            for (unsigned y = 0; y < size; y++) {
                for (unsigned x = 0; x < size; x++) {
                    double sum = 0;
                    const auto wave = [&](unsigned at, unsigned k) {
                        return (k ? 1 : std::sqrt(0.5)) * std::cos((2 * at + 1) * k * std::numbers::pi / (2 * size));
                    };
                    for (unsigned i = 0; i < 64; i++) {
                        if (c.blocks[b][i] && i / 8 < size && i % 8 < size)
                            sum += c.blocks[b][i] * static_cast<int>(c.quant[i]) * wave(x, i % 8) * wave(y, i / 8);
                    }
                    plane[(std::size_t{b / c.columns} * size + y) * c.columns * size + b % c.columns * size + x] =
                        std::clamp(sum / 4 + 128, 0.0, 255.0);
                }
            }
        }
        return plane;
    }
};

struct Decoded {
    std::int32_t answer = 0;
    std::uint32_t kind = 0, size = 0;
    std::array<std::array<std::uint32_t, 2>, 4> pitch = {};
    Bytes planes;
};

Decoded decode(Console& c, const Bytes& stream, unsigned downscale, unsigned flags = 0) {
    Decoded d;
    const Addr in = c.allocate(stream);
    const Addr info = c.allocate(0x100);
    const Addr parameters = c.allocate(0x100);
    const auto size = static_cast<std::uint32_t>(stream.size());
    c.put(parameters, {0, in, size, flags, downscale, 0xFFFF'FFFF, info, 0, 0, 0, 0});
    c.ask(449, {c.resource, parameters});
    d.kind = c.get(info);
    d.size = c.get(info + 8);
    for (unsigned n = 0; n < 4; n++)
        d.pitch[n] = {c.get(info + 20 + 8 * n), c.get(info + 24 + 8 * n)};
    const std::uint32_t coefficients = c.get(info + 16);
    const Addr out = c.allocate(d.size);
    const Addr work = coefficients ? c.allocate(coefficients) : 0;
    c.put(parameters, {0, in, size, out, d.size, flags, downscale, 0, work, coefficients, 0});
    d.answer = c.call(448, {c.resource, parameters});
    d.planes.assign(c.bytes(out, d.size), c.bytes(out, d.size) + d.size);
    return d;
}

void compare(const Picture& picture, const Decoded& d, unsigned size, double most, double rms) {
    CHECK(d.answer == static_cast<std::int32_t>(d.pitch[0][0] << 16 | d.pitch[0][1]));
    std::size_t plane = 0;
    double worst = 0;
    double squares = 0;
    double count = 0;
    for (unsigned n = 0; n < picture.components.size(); n++) {
        const unsigned width = picture.components[n].columns * size;
        const unsigned rows = picture.components[n].rows * size;
        const unsigned pitch = d.pitch[n][0];
        if (pitch < width || d.pitch[n][1] != rows) {
            throw TestFailure("a plane of " + std::to_string(pitch) + " x " + std::to_string(d.pitch[n][1]) + ", not " +
                              std::to_string(width) + " x " + std::to_string(rows));
        }
        const auto wanted = picture.samples(n, size);
        for (std::size_t i = 0; i < wanted.size(); i++) {
            // The firmware cuts the last three bits off where others round.
            const double off = std::abs(d.planes.at(plane + i / width * pitch + i % width) -
                                        std::clamp(wanted[i] - 7.0 / 16, 0.0, 255.0));
            worst = std::max(worst, off);
            squares += off * off;
            count++;
        }
        plane += std::size_t{pitch} * rows;
    }
    const double mean = std::sqrt(squares / count);
    if (std::getenv("VITAEMU_TEST_PRINT"))
        std::printf("blocks of %u: worst %.2f, rms %.3f\n", size, worst, mean);
    if (worst > most || mean > rms)
        throw TestFailure("a picture differs by " + std::to_string(worst) + ", rms " + std::to_string(mean));
}

// The firmware counts in whole numbers. In 3.7 million samples of other pictures the worst was off by
// 1.68, fewer and fewer up to there, and the mean by 0.006.
constexpr double kWorst = 2.0, kMean = 0.4;

constexpr std::initializer_list<std::pair<unsigned, unsigned>> kWhole = {{1, 1}, {1, 1}, {1, 1}},
                                                               kHalf = {{2, 1}, {1, 1}, {1, 1}},
                                                               kQuarter = {{2, 2}, {1, 1}, {1, 1}}, kGrey = {{1, 1}};

TEST(venezia_jpeg) {
    std::mt19937 random(7);
    Console c;
    for (const auto& sampling : {kWhole, kHalf, kQuarter, kGrey}) {
        Picture picture(random, 100, 60, sampling, sampling.size() == 1 ? 0 : 5, false);
        const Bytes stream = picture.write(false);
        compare(picture, decode(c, stream, 1), 8, kWorst, kMean);
        for (const unsigned downscale : {2u, 4u, 8u})
            compare(picture, decode(c, stream, downscale), 8 / downscale, kWorst, kMean);
    }
}

TEST(venezia_jpeg_progressive) {
    std::mt19937 random(8);
    Console c;
    for (const auto& sampling : {kWhole, kHalf, kQuarter, kGrey}) {
        Picture picture(random, 100, 60, sampling, sampling.size() == 1 ? 0 : 7, true);
        compare(picture, decode(c, picture.write(true), 1), 8, kWorst, kMean);
    }
}

// The stream comes in pieces: the firmware says how much of its small buffer is free, and where.
TEST(venezia_jpeg_in_pieces) {
    constexpr auto kHeaderDone = static_cast<std::int32_t>(0x8065'0063);
    constexpr auto kMore = static_cast<std::int32_t>(0x8065'0064);
    std::mt19937 random(9);
    Console c;
    for (const bool progressive : {false, true}) {
        Picture picture(random, 320, 240, kQuarter, 0, true);
        const Bytes stream = picture.write(progressive);
        constexpr std::uint32_t kBuffer = 2048;
        CHECK(stream.size() > 4 * kBuffer);
        const Addr control = c.allocate(0x100);
        const Addr buffer = c.allocate(kBuffer);
        const std::uint32_t work = c.decoder_memory(8192);
        c.ask(450, {c.resource, control});
        std::memcpy(c.bytes(buffer, kBuffer), stream.data(), kBuffer);
        c.put(control, {buffer, kBuffer, buffer, kBuffer, 0, 0});
        std::size_t given = kBuffer;
        unsigned waits = 0;
        Decoded d;
        for (;;) {
            d.answer = c.call(452, {c.resource, control, work});
            if (d.answer == kHeaderDone) {
                d.size = c.get(control + 32);
                for (unsigned n = 0; n < 4; n++)
                    d.pitch[n] = {c.get(control + 44 + 8 * n), c.get(control + 48 + 8 * n)};
                const std::uint32_t coefficients = c.get(control + 40);
                CHECK((coefficients != 0) == progressive);
                c.put(control + 76, {c.allocate(d.size), coefficients ? c.allocate(coefficients) : 0});
                continue;
            }
            if (d.answer != kMore)
                break;
            const std::uint32_t at = c.get(control + 8);
            const std::uint32_t space = c.get(control + 12);
            const auto more = static_cast<std::uint32_t>(std::min<std::size_t>(space, stream.size() - given));
            CHECK(at >= buffer && at + space <= buffer + kBuffer && more != 0);
            std::memcpy(c.bytes(at, more), stream.data() + given, more);
            given += more;
            waits++;
            c.put(control + 12, {more, given == stream.size()});
        }
        CHECK(waits >= 8);
        const Addr out = c.get(control + 76);
        d.planes.assign(c.bytes(out, d.size), c.bytes(out, d.size) + d.size);
        compare(picture, d, 8, 2, 0.4);
        c.ask(451, {c.resource, control});
    }
}

// Colours, by JFIF's formula, on one core or on two.
TEST(venezia_jpeg_colours) {
    std::mt19937 random(10);
    Console c;
    constexpr unsigned kWidth = 64;
    constexpr unsigned kHeight = 72;
    constexpr unsigned kPitch = 80;
    constexpr unsigned kArea = kWidth * kHeight;
    Bytes planes(3 * kArea);
    for (auto& v : planes)
        v = static_cast<std::uint8_t>(random());
    const Addr in = c.allocate(planes);
    const Addr parameters = c.allocate(0x100);
    for (const unsigned threads : {1u, 2u}) {
        const Addr out = c.allocate(4 * kPitch * kHeight);
        c.put(parameters,
              {0, in, 3 * kArea, out, 4 * kPitch * kHeight, 5, kWidth << 16 | kHeight, kPitch, threads, 0, 0});
        c.ask(454, {c.resource, parameters});
        for (unsigned y = 0; y < kHeight; y++) {
            for (unsigned x = 0; x < kPitch; x++) {
                const std::uint32_t got = c.get(out + 4 * (y * kPitch + x));
                if (x >= kWidth) {
                    CHECK(got == 0);
                    continue;
                }
                const unsigned i = y * kWidth + x;
                const double luma = planes[i];
                const double cb = planes[kArea + i] - 128.0;
                const double cr = planes[2 * kArea + i] - 128.0;
                const double wanted[3] = {luma + 1.402 * cr, luma - 0.344136 * cb - 0.714136 * cr, luma + 1.772 * cb};
                CHECK(got >> 24 == 0xFF);
                for (unsigned n = 0; n < 3; n++)  // cut off, with factors of ten bits
                    CHECK(std::abs((got >> (8 * n) & 0xFF) - std::clamp(wanted[n] - 0.5, 0.0, 255.0)) < 0.7);
            }
        }
    }
}

// The firmware's encoder: what it wrote is a picture like the first one.
TEST(venezia_jpeg_encoder) {
    Console c;
    constexpr unsigned kWidth = 112;
    constexpr unsigned kHeight = 80;
    for (const bool half : {false, true}) {
        for (const bool motion : {false, true}) {  // for a film: without the usual tables of codes
            const unsigned rows = half ? kHeight : kHeight / 2;
            const unsigned size = kWidth * kHeight + kWidth * rows;
            Bytes planes(size);
            for (unsigned y = 0; y < kHeight; y++) {
                for (unsigned x = 0; x < kWidth; x++) {
                    planes[y * kWidth + x] = static_cast<std::uint8_t>(
                        128 + 70 * std::sin(x * 0.13) * std::cos(y * 0.09) + 30 * std::sin((x + y) * 0.4));
                }
            }
            for (unsigned n = 0; n < 2; n++) {
                for (unsigned y = 0; y < rows; y++) {
                    for (unsigned x = 0; x < kWidth / 2; x++) {
                        planes[kWidth * kHeight + (n * rows + y) * kWidth / 2 + x] = static_cast<std::uint8_t>(
                            128 + 60 * std::sin(x * 0.1 + n) * std::cos(y * (half ? 0.05 : 0.1)));
                    }
                }
            }
            constexpr std::uint32_t kRoom = 0x8000;
            const Addr context = c.allocate(384);
            const Addr in = c.allocate(planes);
            const Addr out = c.allocate(kRoom);
            c.put(context, {out, out + kRoom});
            *c.bytes(context + 13, 1) = 16;  // an eighth of the standard's steps
            c.put(context + 20, {kHeight << 16 | kWidth, kHeight << 16 | kWidth});
            *c.bytes(context + 28, 1) = half ? 9 : 8;
            *c.bytes(context + 29, 1) = motion;
            const std::int32_t written = c.call(453, {c.resource, context, in, size});
            CHECK(written > 1000 && written < static_cast<std::int32_t>(kRoom));
            const std::uint8_t* first = c.bytes(out, static_cast<std::size_t>(written));
            const Decoded d = decode(c, Bytes(first, first + written), 1, motion ? 2 : 0);
            CHECK(d.answer == static_cast<std::int32_t>(kWidth << 16 | kHeight) && d.size >= size);
            double squares = 0;
            for (unsigned i = 0; i < size; i++)
                squares += (d.planes[i] - planes[i]) * (d.planes[i] - planes[i]);
            const double ratio = 10 * std::log10(255.0 * 255.0 * size / squares);
            if (std::getenv("VITAEMU_TEST_PRINT"))
                std::printf("%d bytes, %.1f dB\n", written, ratio);
            CHECK(ratio > 42);
        }
    }
}

}  // namespace

}  // namespace vitaemu
