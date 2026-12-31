// Venezia's synthesizer (NGS) as its library on the ARM uses it, for tests with the real firmware: racks of modules,
// voices in them, and a block of sound at a time (docs/hardware/venezia.md).
#pragma once

#include <algorithm>
#include <bit>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "test_util.h"
#include "venezia_firmware.h"

namespace vitaemu::testngs {

using testvnz::Console;

inline constexpr unsigned kSamples = 512, kRate = 48000;  // of a block
inline constexpr std::uint32_t kAtrac9 = 0x5CAA, kMixIn = 0x5CE0, kCompressor = 0x5CE1, kDistortion = 0x5CE2,
                               kEnvelope = 0x5CE3, kFilter = 0x5CE4, kPauser = 0x5CE5, kPlayer = 0x5CE6,
                               kReverb = 0x5CE7, kGenerator = 0x5CE8, kMixer = 0x5CE9, kPitch = 0x5CEA, kDelay = 0x5CEB,
                               kEqualizer = 0x5CEC, kOutput = 0x5CED;

using Words = std::vector<std::uint32_t>;
using Wave = std::vector<double>;  // samples of 1, not 32768

inline std::uint32_t f(double v) { return std::bit_cast<std::uint32_t>(static_cast<float>(v)); }
inline std::uint32_t kind(std::uint32_t module, unsigned index = 1) { return module | 0x1'0000 | index << 24; }

struct Module {
    std::uint32_t id;
    std::vector<std::uint8_t> in, out;  // which of the rack's buffers; 0x80 and more: also through the voice's patches
    Words user;
};

struct Voice {
    Addr rack, voice, settings, states, status, changed;
    std::vector<Addr> own;  // each module's settings
    Addr sound;             // what the output module writes
};

struct Synthesizer {
    static constexpr std::size_t kSettings = 0x8'0000, kUser = 0x400, kStates = 0x1000;

    Console& c;
    Addr global = c.allocate(256), request = c.allocate(256), jobs = c.allocate(1024), barriers = c.allocate(4096);

    explicit Synthesizer(Console& c) : c(c) { CHECK(c.call(320, {global, 32u << 16 | 32, kSamples, kRate}) == 0); }

    Voice make(const std::vector<Module>& modules, unsigned patches = 0) {
        const auto n = static_cast<std::uint32_t>(modules.size());
        Voice v{c.allocate(0x1000),
                c.allocate(256),
                c.allocate(kSettings * n + 0x1000),
                c.allocate(kStates * n + 0x1000),
                c.allocate(256),
                c.allocate(256),
                {},
                0};
        const Addr user = c.allocate(kUser * n);
        const Addr at = v.rack + 0x100;
        const Addr masks = kSettings * n;
        std::vector<std::uint8_t> in;
        std::vector<std::uint8_t> out;
        for (std::uint32_t i = 0; i < n; i++) {
            const Module& m = modules[i];
            c.put(at + 4 * i, m.id);
            *c.bytes(at + 0x80 + i, 1) = static_cast<std::uint8_t>(m.in.size());
            *c.bytes(at + 0x90 + i, 1) = static_cast<std::uint8_t>(m.out.size());
            c.put(at + 0x100 + 20 * i,
                  {static_cast<std::uint32_t>(kUser * i), static_cast<std::uint32_t>(kSettings * i), 1,
                   static_cast<std::uint32_t>(kStates * i), 1});
            in.insert(in.end(), m.in.begin(), m.in.end());
            out.insert(out.end(), m.out.begin(), m.out.end());
            for (std::uint32_t w = 0; w < m.user.size(); w++)
                c.put(user + kUser * i + 4 * w, m.user[w]);
            v.own.push_back(v.settings + kSettings * i);
            if (m.id == kOutput)
                v.sound = v.states + kStates * i;
        }
        const Addr routes = at + 0x300;
        const Addr patch = at + 0x400;
        std::ranges::copy(in, c.bytes(routes, 64));
        std::ranges::copy(out, c.bytes(routes + 64, 64));
        c.put(v.rack, {n, 2, 0, patches, 0, 0x1000});
        c.put(v.rack + 40, {at, at + 0x40, at + 0x80, at + 0x90, at + 0xA0, at + 0x100});
        c.put(v.rack + 84, {0x6000, masks + 0x100, masks, v.changed + 64, v.changed, 0, 4});
        c.put(v.voice, {256, 0, 0, masks + 0x1000, 0, static_cast<std::uint32_t>(kStates * n + 0x1000), 0,
                        static_cast<std::uint32_t>(kUser * n), 0, 0, 0xABCD});
        c.put(v.voice + 64, {1, 0, (1u << n) - 1, 0, 256, v.settings, v.states, user, routes, routes + 64, 0, v.rack,
                             patch, v.status});
        CHECK(c.call(323, {global, 0, v.rack, 0x1000}) == 0);
        return v;
    }

    // One block of these voices, each after the one before it.
    void update(std::initializer_list<const Voice*> voices) {
        std::uint32_t n = 0;
        for (const Voice* v : voices) {
            const Addr barrier = barriers + 256 * n;
            const bool last = n + 1 == voices.size();
            c.put(jobs + 24 * n, {0, v->voice - request, n ? 1u : 0u, 1, barrier, 1});
            c.put(barrier, {0, 0, 0, 0, last ? 0u : 1u, last ? 0xFFFF'FFFF : 2 * n + 3, 0, 64, barrier + 48, 0, 0, 0,
                            2 * n + 2});
            n++;
        }
        c.put(request, {0, 2 * n, 0, 0, 0, 0, 0, jobs, 0});
        CHECK(c.call(321, {global, request, 256, 0}) == 0);
        for (const Voice* v : voices) {
            CHECK(static_cast<std::int16_t>(c.get(v->status + 16)) == 0);  // no module's error
            c.put(v->voice + 64, 0);                                       // it has started
            c.put(v->voice + 72, 0);
        }
    }

    // A job that is no voice: a function of the firmware with its data and memory to work in.
    void work(Addr task) {
        c.put(jobs, {2, task, 1, 1, barriers, 1});
        c.put(barriers, {0, 0, 0, 0, 0, 0xFFFF'FFFF, 0, 64, barriers + 48, 0, 0, 0, 0});
        c.put(request, {0, 2, 0, 0, 0, 0, 0, jobs, 0});
        CHECK(c.call(321, {global, request, 256, 0}) == 0);
    }

    // Both channels, as the output module wrote them.
    void take(const Voice& v, Wave (&to)[2]) {
        const std::uint8_t* pcm = c.bytes(v.sound, kSamples * 4);
        for (unsigned i = 0; i < 2 * kSamples; i++) {
            std::int16_t s;
            std::memcpy(&s, pcm + 2 * i, 2);
            to[i & 1].push_back(s / 32768.0);
        }
    }
};

struct Pair {
    Wave of[2];
};

inline Pair run(Synthesizer& s, const Voice& v, unsigned blocks) {
    Pair p;
    for (unsigned b = 0; b < blocks; b++) {
        s.update({&v});
        s.take(v, p.of);
    }
    return p;
}

// Something of ours for a player to play. The program's addresses are not Venezia's: the library gives both.
struct Source {
    static constexpr std::uint32_t kProgram = 0x8100'0000;
    Addr at;
    std::uint32_t size;
    Source(Console& c, const void* data, std::size_t bytes)
        : at(c.allocate(bytes)), size(static_cast<std::uint32_t>(bytes)) {
        std::memcpy(c.bytes(at, bytes), data, bytes);
    }
    // `windows`: where a module's settings have the addresses.
    void open(Console& c, const Voice& v, std::uint32_t windows = 48) const {
        c.put(v.own[0] + windows, {kProgram, at, size});
    }
};

}  // namespace vitaemu::testngs
