// Venezia's synthesizer (NGS), which every game's sound goes through: its functions 320 to 327, and its modules one
// after the other (ATRAC9's is in tests_venezia_sound.cpp). The library of the ARM puts racks and voices into memory
// that both read; here the test does. What a module makes of a sound is compared with the formula it stands for, in
// floating point.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "test_util.h"
#include "venezia_ngs.h"

namespace vitaemu {

using namespace testngs;

namespace {

constexpr double kPi = std::numbers::pi;
Words twice(Words w) {  // for both channels
    w.insert(w.end(), w.begin(), w.end());
    return w;
}

// The worst difference in units of the output's last bit, but for `skip` samples at the start.
double worst(const Wave& a, const std::function<double(std::size_t)>& b, std::size_t skip = 0) {
    double w = 0;
    for (std::size_t i = skip; i < a.size(); i++)
        w = std::max(w, std::abs(a[i] - b(i)) * 32768);
    return w;
}

double strength(const Wave& a, std::size_t from, std::size_t to) {
    double sum = 0;
    for (std::size_t i = from; i < to; i++)
        sum += a[i] * a[i];
    return std::sqrt(sum / static_cast<double>(to - from));
}

// How much of a sine of `frequency` is in it: its amplitude.
double tone(const Wave& a, double frequency, std::size_t from) {
    double re = 0;
    double im = 0;
    for (std::size_t i = from; i < a.size(); i++) {
        re += a[i] * std::cos(2 * kPi * frequency * static_cast<double>(i) / kRate);
        im += a[i] * std::sin(2 * kPi * frequency * static_cast<double>(i) / kRate);
    }
    return 2 * std::hypot(re, im) / static_cast<double>(a.size() - from);
}

void report(const char* what, double number) {
    if (std::getenv("VITAEMU_TEST_PRINT"))
        std::printf("%s: %.3f\n", what, number);
}

// A player's parameters: buffers of the program's own memory, played one after the other.
Words player(std::vector<std::array<std::uint32_t, 3>> buffers, double rate, unsigned channels, unsigned type,
             unsigned lead = 0) {
    Words w = {kind(kPlayer), 84};
    buffers.resize(4, {0, 0, 0xFFFF'0000});
    for (const auto& b : buffers)
        w.insert(w.end(), b.begin(), b.end());
    w.insert(w.end(), {f(rate), f(1), lead, 0, 0, channels | (channels == 2 ? 0x1'0000u : 0) | type << 24, 0});
    return w;
}

struct Noise {
    std::vector<std::int16_t> pcm;
    Noise(unsigned frames, int most) : pcm(2 * frames) {
        std::mt19937 random(11);
        for (auto& s : pcm)
            s = static_cast<std::int16_t>(static_cast<int>(random() % (2 * most + 1)) - most);
    }
    double at(std::size_t i, unsigned channel) const { return pcm[2 * i + channel] / 32768.0; }
};

// The two noises, in the whole numbers that the firmware counts in, for both channels: the second one goes on where the
// first one stopped.
Pair noises(bool psp, unsigned blocks) {
    Pair p;
    std::uint32_t seed = 0;
    std::uint32_t shift = 0;
    std::uint32_t pattern = 0xAAAA'AAAA;
    int counter = 0;
    int value = 0;
    std::uint32_t phase = 0;
    for (unsigned block = 0; block < blocks; block++) {
        for (Wave& wave : p.of) {
            for (unsigned i = 0; i < kSamples; i++) {
                if (psp) {
                    // A register of 15 bits, moved on every second of the times that 17 samples have passed.
                    wave.push_back((static_cast<std::int16_t>(shift) >> 1) / 32768.0);
                    if (--counter >= 0)
                        continue;
                    counter = 16;
                    pattern = std::rotr(pattern, 1);
                    if (pattern >> 31) {
                        shift <<= 1;
                        shift |= (shift >> 15 ^ 0x69u >> (shift >> 10 & 7)) & 1;
                    }
                    continue;
                }
                if (phase >= 4) {
                    phase -= 4;
                    seed = seed * 0x41C6'4E6D + 12345;
                    value = static_cast<std::int32_t>(seed << 7) >> 7;  // of 24 bits behind the point
                }
                wave.push_back((value >> 1 >> 9) / 32768.0);
                phase++;
            }
        }
    }
    return p;
}

TEST(venezia_ngs_generator) {
    Console c;
    Synthesizer s(c);
    const double amplitude = 0.5;
    const auto play = [&](unsigned mode, unsigned hz) {
        const Voice v = s.make(
            {{kGenerator, {}, {0}, {kind(kGenerator), 32, mode, hz, f(amplitude), f(0.25), 0, 0}}, {kOutput, {0}, {}}});
        return run(s, v, 4);
    };
    const auto check = [&](const char* what, const Pair& p, double most, const std::function<double(double)>& of_period,
                           double step) {
        const double off = worst(
            p.of[0], [&](std::size_t i) { return amplitude * of_period(std::fmod(step * static_cast<double>(i), 1)); });
        report(what, off);
        CHECK(off <= most && p.of[0] == p.of[1]);
    };
    // A sine goes on in 8192nds of its period, rounded down, and turns a little too long or too short in a block.
    check("a sine", play(0, 441), 4, [](double t) { return std::sin(2 * kPi * t); }, 75 / 8192.0);
    check("a triangle", play(1, 300), 2, [](double t) { return 1 - 4 * std::abs(t - 0.5); }, 300.0 / kRate);
    check("a saw", play(2, 750), 1.5, [](double t) { return 2 * t - 1; }, 750.0 / kRate);
    check("a pulse", play(5, 750), 0, [](double t) { return t < 0.25 ? 1 : -1; }, 750.0 / kRate);
    const Pair held = play(3, kRate / 4);
    const Pair psp = play(4, 40);
    const Pair ours = noises(false, 4);
    const Pair theirs = noises(true, 4);
    CHECK(held.of[0] == ours.of[0] && held.of[1] == ours.of[1]);
    CHECK(psp.of[0] == theirs.of[0] && psp.of[1] == theirs.of[1]);
    // With a new value for every sample the firmware makes four at a time, and puts two of its four products where two
    // others are: the third and the fourth of each four are far too loud. So only this much:
    const Pair white = play(3, kRate);
    CHECK(white.of[0] != white.of[1] && strength(white.of[0], 0, 2048) > amplitude / std::sqrt(3));
    CHECK(c.call(327, {s.global, kReverb}) != 0 && c.call(327, {s.global, kGenerator}) == 0);
    CHECK(c.call(322, {s.global, 0}) == 0 && c.get(s.global) == 0);
}

TEST(venezia_ngs_player) {
    Console c;
    Synthesizer s(c);
    // As it is, from two buffers, the second one twice; then the end.
    const Noise noise(1000, 20000);
    const Source sound(c, noise.pcm.data(), noise.pcm.size() * 2);
    const Voice v = s.make(
        {{kPlayer,
          {},
          {0},
          player({{Source::kProgram, 2400, 0x0001'0000}, {Source::kProgram + 2400, 1600, 0xFFFF'0001}}, kRate, 2, 0)},
         {kOutput, {0}, {}}});
    sound.open(c, v);
    const Pair p = run(s, v, 3);
    for (unsigned channel = 0; channel < 2; channel++) {
        CHECK(worst(p.of[channel], [&](std::size_t i) {
                  return i < 1000 ? noise.at(i, channel) : i < 1400 ? noise.at(i - 400, channel) : 0;
              }) == 0);
    }
    CHECK(c.get(v.changed) != 0 && c.get(v.changed + 64) == 0xABCD);  // the voice was reported

    // At other rates, a sine stays a sine.
    for (const double rate : {44100.0, 22050.0, 96000.0}) {
        std::vector<std::int16_t> sine(12000);
        for (std::size_t i = 0; i < sine.size(); i++) {
            sine[i] =
                static_cast<std::int16_t>(std::lround(16000 * std::sin(2 * kPi * 500 * static_cast<double>(i) / rate)));
        }
        const Source source(c, sine.data(), sine.size() * 2);
        const Voice w =
            s.make({{kPlayer, {}, {0}, player({{Source::kProgram, source.size, 0xFFFF'0000}}, rate, 1, 0, 100)},
                    {kOutput, {0}, {}}});
        source.open(c, w);
        const Wave got = run(s, w, 4).of[0];
        CHECK(got.size() == 4 * kSamples || got.size() == 2048);
        // Where it starts within a sample is the firmware's: the best of some.
        double off = 1e9;
        for (double late = 97; late < 104; late += 0.02) {
            off = std::min(off, worst(
                                    got,
                                    [&](std::size_t i) {
                                        return 16000 / 32768.0 *
                                               std::sin(2 * kPi * 500 * (static_cast<double>(i) - late) / kRate);
                                    },
                                    240));
        }
        report("at another rate", off);
        CHECK(off < 160);  // a hundredth: what is between two samples is a cubic's
    }

    // The console's own ADPCM: blocks of 28 samples, with the first five of its filters.
    // Filters in 64ths, what they give rounded up to a whole number; the next block goes on from what was put out.
    static constexpr int kFilters[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    std::mt19937 random(3);
    std::vector<std::uint8_t> blocks;
    Wave expected;
    int last[2] = {};
    for (unsigned b = 0; b < 60; b++) {
        const unsigned filter = b % 5;
        const unsigned shift = 5 + b % 4;
        blocks.push_back(static_cast<std::uint8_t>(filter << 4 | shift));
        blocks.push_back(0);
        for (unsigned i = 0; i < 28; i++) {
            const int four = static_cast<int>(random() % 16) - 8;
            if (i & 1) {
                blocks.back() |= static_cast<std::uint8_t>((four & 15) << 4);
            } else {
                blocks.push_back(static_cast<std::uint8_t>(four & 15));
            }
            const int y =
                (four * 4096 >> shift) - (-(kFilters[filter][0] * last[0] + kFilters[filter][1] * last[1]) >> 6);
            last[1] = last[0];
            last[0] = y;
            expected.push_back(y / 32768.0);
            CHECK(std::abs(y) < 32767);
        }
    }
    const Source source(c, blocks.data(), blocks.size());
    const Voice w = s.make(
        {{kPlayer, {}, {0}, player({{Source::kProgram, source.size, 0xFFFF'0000}}, kRate, 1, 1)}, {kOutput, {0}, {}}});
    source.open(c, w);
    const Wave got = run(s, w, 3).of[0];
    double off = 1e9;
    for (unsigned late = 0; late < 3; late++)
        off = std::min(off, worst(got, [&](std::size_t i) { return i < late ? 0 : expected[i - late]; }));
    report("ADPCM", off);
    CHECK(off == 0);
}

TEST(venezia_ngs_effects) {
    Console c;
    Synthesizer s(c);
    constexpr unsigned kBlocks = 5;
    constexpr unsigned kAll = kBlocks * kSamples;
    const Noise noise(kAll, 9000);
    const Source sound(c, noise.pcm.data(), noise.pcm.size() * 2);
    const Module from{kPlayer, {}, {0}, player({{Source::kProgram, sound.size, 0xFFFF'0000}}, kRate, 2, 0)};
    const auto through = [&](std::vector<Module> modules, std::uint8_t last = 1) {
        modules.insert(modules.begin(), from);
        modules.push_back({kOutput, {last}, {}});
        const Voice v = s.make(modules);
        sound.open(c, v);
        return run(s, v, kBlocks);
    };
    const auto check = [&](const char* what, const Pair& p, double most,
                           const std::function<double(std::size_t, unsigned)>& should) {
        const double off = std::max(worst(p.of[0], [&](std::size_t i) { return should(i, 0); }),
                                    worst(p.of[1], [&](std::size_t i) { return should(i, 1); }));
        report(what, off);
        CHECK(off <= most);
    };

    // A filter with coefficients of ours, b then a.
    const double b[] = {0.2, 0.3, 0.1};
    const double a[] = {-0.6, 0.25};
    Pair filtered;
    for (unsigned channel = 0; channel < 2; channel++) {
        for (std::size_t i = 0; i < kAll; i++) {
            const auto x = [&](std::size_t n) { return i >= n ? noise.at(i - n, channel) : 0; };
            const auto y = [&](std::size_t n) { return i >= n ? filtered.of[channel][i - n] : 0; };
            filtered.of[channel].push_back(b[0] * x(0) + b[1] * x(1) + b[2] * x(2) - a[0] * y(1) - a[1] * y(2));
        }
    }
    check("a filter",
          through({{kFilter, {0}, {1}, twice({kind(kFilter, 2), 28, f(b[0]), f(b[1]), f(b[2]), f(a[0]), f(a[1])})}}),
          1.1, [&](std::size_t i, unsigned channel) { return filtered.of[channel][i]; });
    // One that it designs: the equalizer's has to do the same, and the frequencies have to go where they should.
    const Pair one = through({{kFilter, {0}, {1}, twice({kind(kFilter), 24, 1, f(2000), f(0.7), f(0)})}});
    Words bands = {
        kind(kEqualizer), 72, 0, f(0), f(0), f(0), 1, f(2000), f(0.7), f(0), 0, f(0), f(0), f(0), 0, f(0), f(0), f(0)};
    const Pair other = through({{kEqualizer, {0}, {1}, twice(bands)}});
    CHECK(one.of[0] == other.of[0] && one.of[1] == other.of[1]);

    // y = a x - b x |x|, no more than the clip, nothing below the gate; then with some of what came. The firmware has a
    // mistake here: from the second four samples of a block on, the third and the fourth of each four are bent by b
    // times what it put out four samples before, and not by the square of what comes. A console has to sound like that
    // too.
    Pair bent;
    for (unsigned channel = 0; channel < 2; channel++) {
        for (std::size_t i = 0; i < kAll; i++) {
            const double x = noise.at(i, channel);
            const double square = i % kSamples >= 4 && i % 4 >= 2 ? bent.of[channel][i - 4] : x * x;
            double y = std::clamp(2 * x + (x > 0 ? -1.5 : 1.5) * square, -0.3, 0.3);
            if (std::abs(y) <= 0.02)
                y = 0;
            bent.of[channel].push_back(0.75 * y + 0.25 * x);
        }
    }
    check("distortion",
          through({{kDistortion, {0}, {1}, {kind(kDistortion), 32, f(2), f(1.5), f(0.3), f(0.02), f(0.75), f(0.25)}}}),
          1.1, [&](std::size_t i, unsigned channel) { return bent.of[channel][i]; });

    // Up in 20 ms, down to a half in 10, and so on: a gain for every 32 samples, and a line between two. Another
    // mistake of the firmware: the line's second eight samples have the gains of the first eight again.
    check(
        "an envelope",
        through({{kEnvelope,
                  {0},
                  {1},
                  {kind(kEnvelope), 72, 20, f(0), 0, 10, f(1), 0, 1000, f(0.5), 0, 0, f(0), 0, 0, 3, 0, 0xFFFF'FFFE}}}),
        2, [&](std::size_t i, unsigned channel) {
            const std::size_t in = i % 32;
            const std::size_t from = i - in;
            const double t = static_cast<double>(from + (in < 8 ? in : in - 8)) / 48;
            const auto gain = [](double ms) -> double {
                if (ms < 20)
                    return ms / 20;
                return ms < 30 ? 1 - (ms - 20) / 20 : 0.5;
            };
            return noise.at(i, channel) * gain(t);
        });

    // Two echoes.
    Words taps = {kind(kDelay), 128,  f(0.5), f(0),    f(5), f(0.4), f(0), 0,    f(0),
                  f(0),         f(0), f(20),  f(0.25), f(0), 0,      f(0), f(0), f(0)};
    taps.resize(32);
    check("a delay", through({{kDelay, {0}, {1}, twice(taps)}}), 2, [&](std::size_t i, unsigned channel) {
        return 0.5 * noise.at(i, channel) + (i >= 240 ? 0.4 * noise.at(i - 240, channel) : 0) +
               (i >= 960 ? 0.25 * noise.at(i - 960, channel) : 0);
    });

    // Two inputs, each with its gain.
    check("a mixer",
          through({{kGenerator, {}, {2}, {kind(kGenerator), 32, 2, 375, f(0.5), f(0), 0, 0}},
                   {kMixer, {0, 2}, {1}, {kind(kMixer), 24, f(0.5), f(0.25), 0, 0}}}),
          2, [&](std::size_t i, unsigned channel) {
              return 0.5 * noise.at(i, channel) + 0.125 * (2 * std::fmod(static_cast<double>(i) / 128, 1) - 1);
          });
    check("a pause", through({{kPauser, {0}, {1}, {kind(kPauser), 16, 0, 0}}}), 0,
          [&](std::size_t i, unsigned channel) { return noise.at(i, channel); });

    // A limit at -20 dB, for blocks of 64 whose peaks are all above it.
    const Pair limited =
        through({{kCompressor, {0}, {1}, {kind(kCompressor), 40, f(0), f(-20), f(0), f(0), f(0), 0, 1, f(0)}}});
    for (std::size_t at = 0; at < kAll; at += 64) {
        double most = 0;
        for (std::size_t i = at; i < at + 64; i++)
            most = std::max(most, std::abs(limited.of[0][i]));
        CHECK(std::abs(most - 0.1) < 0.002);
    }
}

// An octave up. Two readers go round a ring of 1024 samples half of it apart, which is 8 periods of this sine, so that
// they add up.
TEST(venezia_ngs_pitch) {
    Console c;
    Synthesizer s(c);
    const Voice high = s.make({{kGenerator, {}, {0}, {kind(kGenerator), 32, 0, 750, f(0.5), f(0), 0, 0}},
                               {kPitch, {0}, {1}, {kind(kPitch), 12, f(1200)}},
                               {kOutput, {1}, {}}});
    const Wave shifted = run(s, high, 8).of[0];
    report("1500 Hz", tone(shifted, 1500, 2048));
    report("750 Hz", tone(shifted, 750, 2048));
    CHECK(tone(shifted, 1500, 2048) > 0.4 && tone(shifted, 750, 2048) < 0.005);
}

TEST(venezia_ngs_reverb) {
    Console c;
    Synthesizer s(c);
    std::vector<std::int16_t> clap(2 * 128);
    std::mt19937 random(4);
    for (auto& v : clap)
        v = static_cast<std::int16_t>(static_cast<int>(random() % 40001) - 20000);
    const Source sound(c, clap.data(), clap.size() * 2);
    for (const double seconds : {0.4, 1.2}) {
        const Voice v = s.make({{kPlayer,
                                 {},
                                 {0},
                                 player({{Source::kProgram, sound.size, 0x0001'0000},
                                         {Source::kProgram + sound.size, 0x10'0000, 0xFFFF'0000}},
                                        kRate, 2, 0)},
                                {kReverb,
                                 {0},
                                 {1},
                                 {kReverb | 0x102'0000, 76, f(-500), f(0), f(seconds), f(1), f(-2000), f(0.01), f(0),
                                  f(0.02), f(100), f(100), f(5000), 0, 1, f(100), f(250), f(0), f(-10000)}},
                                {kOutput, {1}, {}}});
        sound.open(c, v);
        const Addr silence = c.allocate(0x10'0000);
        c.put(v.own[0] + 48 + 24, {Source::kProgram + sound.size, silence, 0x10'0000});
        // The voice only feeds the reverb and takes from it. What makes the room is a job of its own in every block,
        // whose function the program has to ask for.
        const Addr task = c.allocate(64);
        const Addr room = c.call(327, {s.global, kReverb});
        CHECK(room != 0);
        c.put(task, {v.own[1], static_cast<std::uint32_t>(Synthesizer::kSettings), room, 0x8000});
        Pair both;
        for (unsigned block = 0; block < 50; block++) {
            s.update({&v});
            s.take(v, both.of);
            s.work(task);
        }
        const Wave& got = both.of[0];
        // From a tenth of a second on, so many decibels in so long a time: 60 in the time it was given.
        const double early = strength(got, 4800, 7200);
        const double late = strength(got, 16800, 19200);
        const double took = 60 / (20 * std::log10(early / late)) * 0.25;
        report("dies away in", took);
        CHECK(early > 0.001 && took > seconds * 0.6 && took < seconds * 1.1);  // it is a little quicker than asked
    }
}

// Two voices into a third one's mixer, with volumes from each channel to each; locks keep them apart.
TEST(venezia_ngs_patches) {
    Console c;
    Synthesizer s(c);
    const Addr locks = c.allocate(256);
    c.put(locks, 6);
    CHECK(c.call(325, {locks, 256}) == 0);
    const Voice mix = s.make({{kMixIn, {}, {0}}, {kOutput, {0}, {}}});
    const Addr mixer = mix.own[0];
    c.put(mixer, {3, 2});
    for (unsigned port = 0; port < 6; port++) {
        CHECK(c.get(locks + 8 + 4 * port) != 0);
        c.put(mixer + 8 + 4 * port, c.get(locks + 8 + 4 * port));
        c.put(mixer + 32 + 8 * port, {c.allocate(kSamples * 4), c.allocate(kSamples * 4)});
        c.put(mixer + 80 + 4 * port, 1);
    }
    const auto voice = [&](unsigned mode, unsigned hz, std::array<double, 4> volumes) {
        const Voice v = s.make({{kGenerator, {}, {0x80}, {kind(kGenerator), 32, mode, hz, f(0.5), f(0), 0, 0}}}, 1);
        const Addr given = c.allocate(64);
        for (unsigned i = 0; i < 4; i++)
            c.put(given + 4 * i, static_cast<std::uint32_t>(static_cast<std::int32_t>(volumes[i] * (1 << 24))));
        c.put(c.get(v.voice + 112), {0, 0, mixer, given});
        return v;
    };
    const Voice saw = voice(2, 375, {0.5, 0.25, 0, 0});
    const Voice sine = voice(0, 750, {0, 0, 0.125, 0.5});
    Pair p;
    for (unsigned n = 0; n < 4; n++) {
        s.update({&saw, &sine, &mix});
        s.take(mix, p.of);
    }
    for (unsigned channel = 0; channel < 2; channel++) {
        const double off = worst(p.of[channel], [&](std::size_t i) {
            return (channel ? 0.25 : 0.5) * 0.5 * (2 * std::fmod(static_cast<double>(i) / 128, 1) - 1) +
                   (channel ? 0.5 : 0.125) * 0.5 * std::sin(2 * kPi * static_cast<double>(i) / 64);
        });
        report("patches", off);
        CHECK(off < 2);
    }
    CHECK(c.call(326, {locks, 256}) == 0 && c.get(locks + 8) == 0);
    CHECK(c.call(324, {s.global, 0, saw.rack, 0x1000}) == 0);
}

}  // namespace

}  // namespace vitaemu
