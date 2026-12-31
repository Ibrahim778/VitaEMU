// The microkernel's processor, translated: it has to do the same as the interpreter, which
// tests_gpu_events.cpp checks by itself. Registered from tests.cpp.
#include <algorithm>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "event_code.h"
#include "gpu_world.h"
#include "hw/gpu/event_core.h"
#include "hw/gpu/event_translator.h"
#include "test_util.h"

namespace vitaemu {
// All that the core holds, as numbers.
struct EventCoreLook {
    static std::vector<std::uint64_t> at(const EventCore& core) {
        std::vector<std::uint64_t> out{core.tasks_.size(), core.turn_of_, core.turn_,  core.any_,   core.done_,
                                       core.all_,          core.stopped_, core.early_, core.waited_};
        for (const auto& pipe : core.shared_)
            out.insert(out.end(), pipe.begin(), pipe.end());
        out.insert(out.end(), core.locks_.begin(), core.locks_.end());
        for (const auto& task : core.tasks_) {
            for (const auto* bank : {&task.temporary, &task.primary})
                out.insert(out.end(), bank->begin(), bank->end());
            out.insert(out.end(), task.index.begin(), task.index.end());
            for (const std::int8_t step : task.step)
                out.push_back(static_cast<std::uint8_t>(step));
            out.insert(out.end(), task.predicate.begin(), task.predicate.end());
            out.insert(out.end(), {task.base, task.at, task.link, task.pipe, task.shares, task.waits, task.ended});
        }
        return out;
    }
};

using namespace gpu_test;
using namespace event_code;

namespace {
struct AtOnce {  // no place has to be reached twice
    unsigned before = std::exchange(EventTranslator::patience_by_default, 0u);
    AtOnce() = default;
    AtOnce(const AtOnce&) = delete;
    AtOnce& operator=(const AtOnce&) = delete;
    AtOnce(AtOnce&&) = delete;
    AtOnce& operator=(AtOnce&&) = delete;
    ~AtOnce() { EventTranslator::patience_by_default = before; }
};

// What a register holds depends on when it is read, and every write is noted with its time.
struct Machine : World, EventCore::World {
    std::vector<std::tuple<std::uint32_t, std::uint32_t, std::uint64_t>> log;
    GpuView seen = view();
    EventCore core{*this};

    explicit Machine(bool translated) { core.translated(translated); }
    std::uint32_t read_register(std::uint32_t offset) override {
        log.emplace_back(offset, 0, core.done());
        return offset * 0x9E37'79B1u + static_cast<std::uint32_t>(core.done());
    }
    void write_register(std::uint32_t offset, std::uint32_t value) override {
        log.emplace_back(offset, value, core.done());
    }
    bool timed(std::uint32_t offset) const override { return offset % 32 == 4; }
    std::uint32_t word(std::uint32_t at) override { return seen.word(at); }
    void set_word(std::uint32_t at, std::uint32_t value) override { memory().set_word(at, value); }
    const std::uint8_t* code(std::uint32_t at) override { return seen.page(at) + at % GpuView::kPage; }

    void begin(const std::vector<Code>& program, const std::vector<Code>& other, unsigned pipe, bool shared,
               std::uint32_t supervisor) {
        const std::uint32_t name = shader(program);
        core.set_code(bases, supervisor);
        const Small first = small({0, 0x100, name, 1}, {0x0702'0806, 0x0702'1906, 0x0700'0B85});
        // What it needs to start another one is in registers of its own
        const Small second = small({0, 0x100, shader(other), 1}, {0x0702'0806, 0x0702'1906, 0x0700'0B85});
        for (unsigned n = 0; n < 2; n++) {
            core.shared(100, n) = second.size << 23;
            core.shared(101, n) = second.at >> 4;
            core.shared(102, n) = put(Words(256, 0x8765'4321));
            core.shared(103, n) = kCode + 8 * 40;
        }
        core.event(first.at, first.size, {0x1234'5678, 0xFFFF'0003}, pipe, shared);
    }
    // What went wrong, or nothing
    std::string run(std::uint64_t most) {
        try {
            core.run(most);
            return "";
        } catch (const std::runtime_error& e) {
            return e.what();
        }
    }
    std::vector<std::uint32_t> all_memory() {
        std::vector<std::uint32_t> out((free - kCode) / 4);
        memory().read(kCode, out.data(), out.size() * 4);
        return out;
    }
};

struct Random {
    std::mt19937 bits;
    bool shares = false;  // the task fills what is shared: that is where others have their primary registers
    Arg given(unsigned n) const { return shares ? pa(n) : sa(n); }  // see Machine::begin
    std::uint32_t below(std::uint32_t n) { return static_cast<std::uint32_t>(std::uint64_t{bits()} * n >> 32); }
    bool one_in(std::uint32_t n) { return !below(n); }
    std::uint32_t word() {  // often one at an edge
        static constexpr std::uint32_t kEdges[] = {0,        1,           2,           31,          32,         33,
                                                   0x7F,     0x80,        0xFF,        0x7FFF,      0x8000,     0xFFFF,
                                                   0x1'0000, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'0000, 0xFFFF'FFFF};
        return one_in(2) ? kEdges[below(static_cast<std::uint32_t>(std::size(kEdges)))] : bits() >> below(32);
    }
    std::uint32_t reg() { return below(8) ? below(24) : below(100); }  // few, so that they meet
    std::uint32_t by_index() { return (one_in(3) ? 0 : 1 + below(2) + 1) << 5 | below(32); }
    std::uint32_t bank() {
        if (!below(3))
            return 0;
        return one_in(2) ? 2 : 3;
    }

    // The fields of a second or third source: what it is, and where that is said
    Code source(unsigned extended, unsigned bank_at, unsigned n_at) {
        const auto is = [&](bool more, std::uint32_t bank, std::uint32_t n) {
            return Code{more ? 1u << extended : 0, bank << bank_at | n << n_at};
        };
        switch (below(8)) {
        case 0: return is(true, one_in(2) ? 0 : 3, by_index());
        case 1: return is(true, 1, std::array<std::uint32_t, 3>{86, 81, 109}[below(3)]);
        case 2:
        case 3: return is(true, 2, one_in(2) ? below(4) : below(128));
        default: return is(false, bank(), reg());
        }
    }
    Code second() { return source(17, 30, 7); }
    Code third() { return source(16, 28, 0); }
    Code short_first() { return {one_in(2) ? 4u : 0, reg() << 14}; }
    Code long_first(unsigned flag) { return one_in(3) ? Code{1u << flag | 4, reg() << 14} : short_first(); }
    Code to() {
        switch (below(8)) {
        case 0: return {3, by_index() << 21};
        case 1: return {1u << 19 | 2, (1 + below(3)) << 21};
        case 2:
        case 3: return {1u << 19, reg() << 21};
        case 4: return {2, reg() << 21};
        default: return {0, reg() << 21};
        }
    }
    unsigned when() { return one_in(3) ? below(7) : 0; }
    Code flags(std::uint32_t which) { return {static_cast<std::uint32_t>(bits()) & which, 0}; }

    Code plain() {
        switch (below(12)) {
        case 0:
        case 1:
        case 2: {
            const unsigned group_of = 10 + below(4);
            const Code how =
                join({group(group_of, when()), flags(1u << 11 | (group_of == 11 ? 0 : 8)), to(), second()});
            return one_in(3)
                       ? join({how,
                               {1u << 16 | below(32) << 6 | below(4) << 4, 2u << 28 | below(128) << 14 | below(128)}})
                       : join({how, third()});
        }
        case 3:
        case 4: {
            const std::uint32_t what = one_in(3) ? 1u << 18 | std::array<std::uint32_t, 3>{7, 10, 14}[below(3)] << 14
                                                 : 3u << 18 | below(5) << 14;
            const std::uint32_t sign = what == event_code::kTestSame ? 0 : below(3);
            return join({group(9, when()),
                         {1u << 7 | below(3) << 8 | sign << 10 | below(4) << 2, what | below(2) << 20},
                         to(),
                         second(),
                         third()});
        }
        case 5:
            return join({group(21),
                         {below(4) << 25, 0},
                         flags(1u << 24 | 1u << 21 | 1u << 11 | 1u << 7),
                         to(),
                         short_first(),
                         second(),
                         third()});
        case 6:
            return join({group(26, when()), flags(1u << 20 | 1u << 8 | 1u << 7 | 1u << 9), to(), long_first(15),
                         second(), third()});
        case 7:
            return join({group(20),
                         {below(4) << 25, 0},
                         flags(1u << 21 | 1u << 11 | 1u << 8 | 1u << 6),
                         {one_in(3) ? below(8) << 12 : 0, 0},
                         to(),
                         short_first(),
                         second(),
                         third()});
        case 8: return join({number(r(0), word(), when()), to()});
        case 9:
            if (one_in(2))
                return join({{0xF800'0100 | when() << 24, 0}, target(Arg{one_in(2) ? 0u : 2u, reg()})});
            return one_in(4) ? Code{0xFA10'0000, static_cast<std::uint32_t>(bits()) & 0x0303'0303}
                             : Code{0xFA44'0700, 0};
        default: return join({number(r(reg()), word()), {when() << 9, 0}});
        }
    }
    // Of the words that shared register 102 points at, or a register that was made to
    Code memory() {
        const bool one = one_in(2);
        const bool moves = one_in(3);
        const bool stores = one_in(2);
        const unsigned size = one ? below(3) : 0;
        const std::uint32_t how = (one ? kOne : 0) | (moves ? kNext : 0) | size << 4 | (!moves && one_in(8) ? 8 : 0) |
                                  (one_in(2) ? 0 : below(16)) << 12;
        const Code base = moves ? Code{0, 110u << 14} : event_code::first(given(102));
        const Code more =
            one_in(6) && !moves ? second() : Code{1u << 17, 2u << 30 | below(size ? 4 : 32) << (size ? 9 : 7)};
        if (stores)
            return join({group(30, when()), {how, 0}, base, more, third()});
        return join({group(29, when()),
                     {how | (one_in(2) ? 1u << 7 : 0), reg() << 21},
                     base,
                     more,
                     one_in(60) ? third() : event_code::third(num(0))});
    }
    Code of_registers() {
        const std::uint32_t at = 4 * (one_in(6) ? 1 + 8 * below(40) : 2 + 8 * below(40));
        const unsigned now = (one_in(2) ? below(4) : 0) << 9;  // two bits: 3 is "not p0"
        switch (below(5)) {
        case 0: return join({get(r(reg()), at, below(2)), {now, 0}});
        case 1: return join({{0xFE29'0000 | now, 2u << 28 | (at >> 2 & 127) | (at >> 9) << 14}, second()});
        case 2: return join({{0xFE28'0000 | now, below(4) << 14}, second(), third()});
        case 3: return join({{0xFE20'0000 | now, below(4) << 14 | reg() << 21}, third()});
        default: return one_in(3) ? lock(below(16)) : release(below(16));
        }
    }
    Code any(unsigned here, unsigned size) {
        switch (below(14)) {
        case 0:
        case 1:
        case 2: return memory();
        case 3: return of_registers();
        case 4: {
            const int by =
                one_in(3) ? -static_cast<int>(below(std::min(here, 12u) + 1)) : 1 + static_cast<int>(below(6));
            if (static_cast<int>(here) + by >= static_cast<int>(size))
                return kNop;
            return one_in(4) ? jump(here + static_cast<unsigned>(by), when()) : hop(by, one_in(4) ? 0 : 1 + below(6));
        }
        case 5: {  // to one of the routines behind the end, and back
            if (one_in(20))
                return emit(104, 106, 108, below(2), one_in(3));
            if (one_in(8))
                return kSupervisor;
            if (one_in(8))
                return go_on(here + 1);
            if (one_in(20))
                return join({{0xF800'00C0 | when() << 24, 0}, second()});
            return call(size + 1 + 8 * below(4));
        }
        case 6:  // another number for the instruction that is somewhere around: see begin()
            if (one_in(3)) {
                return join({group(30),
                             {kOne, 0},
                             first(given(103)),
                             event_code::second(num(2 * below(60))),
                             event_code::third(r(111))});
            }
            return plain();
        default: return plain();
        }
    }
    std::vector<Code> program(unsigned size) {
        std::vector<Code> out{kSteps, bits_of(110, 102), bits_of(104, 100), bits_of(106, 101)};
        for (unsigned n = 0; n < 12; n++)
            out.push_back(number(Arg{std::array<unsigned, 3>{0, 2, 3}[below(3)], reg()}, word()));
        while (out.size() < size)
            out.push_back(any(static_cast<unsigned>(out.size()), size));
        out.push_back(kDone);
        for (unsigned n = 0; n < 4; n++) {
            for (unsigned k = 0; k < 7; k++)
                out.push_back(one_in(12) ? join({kReturn, {(1 + below(6)) << 24, 0}}) : plain());
            out.push_back(kReturn);
        }
        if (one_in(6)) {  // one that means something else, or nothing
            Code& odd = out[4 + below(size - 4)];
            odd[below(2)] ^= 1u << below(32);
        }
        return out;
    }
    Code bits_of(unsigned to, unsigned from) const { return event_code::bits(kOr, r(to), given(from), num(0)); }
};

TEST(gpu_events_translated) {
    if (!EventTranslator::possible())
        throw TestSkip("nothing is translated on this system");
    const AtOnce now;
    std::uint64_t instructions = 0;
    std::uint64_t translated = 0;
    std::uint64_t wrong = 0;
    std::uint64_t ended = 0;
    std::map<std::string, unsigned> kinds;
    for (unsigned seed = 0; seed < 3000; seed++) {
        Random random{std::mt19937(seed)};
        const unsigned pipe = random.below(2);
        const bool shared = random.shares = random.one_in(4);
        const std::vector<Code> program = random.program(30 + random.below(120));
        const std::vector<Code> other = random.program(30);
        const std::uint32_t supervisor = random.below(20) + 4;
        Machine one(false);
        Machine two(true);
        for (Machine* m : {&one, &two})
            m->begin(program, other, pipe, shared, supervisor);
        for (unsigned turn = 0; turn < 40; turn++) {
            const std::uint64_t most = random.one_in(3) ? 1 + random.below(8) : 1 + random.below(300);
            const std::string a = one.run(most);
            const std::string b = two.run(most);
            instructions += one.core.done();
            const bool same = a == b && one.log == two.log &&
                              (!a.empty() || EventCoreLook::at(one.core) == EventCoreLook::at(two.core));
            if (!same) {
                const auto x = EventCoreLook::at(one.core);
                const auto y = EventCoreLook::at(two.core);
                std::printf("program %u, turn %u: \"%s\" and \"%s\", %zu and %zu accesses\n", seed, turn, a.c_str(),
                            b.c_str(), one.log.size(), two.log.size());
                for (std::size_t n = 0; n < std::min(x.size(), y.size()); n++) {
                    if (x[n] != y[n]) {
                        std::printf("  number %zu: %llx and %llx\n", n, static_cast<unsigned long long>(x[n]),
                                    static_cast<unsigned long long>(y[n]));
                    }
                }
            }
            CHECK(same);
            wrong += !a.empty();
            if (!a.empty()) {
                kinds[a.find(" at ") == std::string::npos
                          ? a.substr(0, 30)
                          : a.substr(0, 27) + a.substr(std::min(a.size(), a.find(" at ") + 14))]++;
            }
            if (!a.empty() || !one.core.stopped()) {
                ended += a.empty();
                break;
            }
        }
        CHECK(one.all_memory() == two.all_memory());
        translated += two.core.translator()->ran();
    }
    std::printf("%llu instructions, %llu of them translated; %llu programs ended, %llu went wrong\n",
                static_cast<unsigned long long>(instructions), static_cast<unsigned long long>(translated),
                static_cast<unsigned long long>(ended), static_cast<unsigned long long>(wrong));
    for (const auto& [what, n] : kinds) {
        if (n > 15)
            std::printf("%5u %s\n", n, what.c_str());
    }
    CHECK(translated > instructions / 2 && ended > 500 && wrong > 100 && wrong < 1500);
}
}  // namespace

}  // namespace vitaemu
