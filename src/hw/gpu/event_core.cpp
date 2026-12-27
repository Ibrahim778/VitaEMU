#include "hw/gpu/event_core.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <utility>

#include "hw/gpu/event_translator.h"

namespace vitaemu {

namespace {
constexpr std::uint64_t kMost = 10'000'000;  // instructions for one event
constexpr unsigned kTurn = 4096;             // that a task has before others get their turn
// Constants that tell where a task runs: its place among those of its core, its pipe and its core
constexpr std::uint32_t kPlace = 64 + 22, kPipe = 64 + 17, kCore = 64 + 45;

std::uint32_t field(std::uint32_t v, unsigned top, unsigned bottom) {
    return v >> bottom & ((2u << (top - bottom)) - 1);
}

// A shift by 32 or more leaves nothing
std::uint32_t shifted_left(std::uint32_t v, std::uint32_t by) { return by > 31 ? 0 : v << by; }
std::uint32_t shifted_right(std::uint32_t v, std::uint32_t by) { return by > 31 ? 0 : v >> by; }

std::string hex(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(v));
    return text;
}
}  // namespace

EventCore::EventCore(World& world) : world_(world) {}
EventCore::~EventCore() = default;

void EventCore::translated(bool on) {
    translated_ = on;
    translator_.reset();
}

void EventCore::reset() {
    if (translator_)
        translator_->forget_all();
    shared_ = {};
    locks_ = {};
    tasks_.clear();
    turn_of_ = 0;
    turn_ = 0;
    done_ = all_ = 0;
    any_ = stopped_ = early_ = false;
}

void EventCore::unknown(const Task& task, std::uint32_t high, std::uint32_t low, const char* what) {
    throw GpuUnknown("microkernel instruction " + hex(high) + "'" + hex(low).substr(2) + " at " + hex(task.at - 1) +
                     (*what ? std::string(": ") + what : ""));
}

void EventCore::event(std::uint32_t program, unsigned rows, std::array<std::uint32_t, 2> events, unsigned pipe,
                      bool shared) {
    const EventStart start = read_event_program(world_, program, rows, events);
    Task& task = tasks_.emplace_back();
    task.pipe = pipe;
    task.shares = shared;
    std::array<std::uint32_t, 128>& given = shared ? shared_[pipe] : task.primary;
    for (const EventStart::Give& g : start.given)
        given[g.reg & 127] = g.value;
    for (const PdsLoad& load : start.loads) {
        for (unsigned n = 0; n < load.words; n++)
            given[(load.reg + n) & 127] = world_.word(load.at + 4 * n);
    }
    if (!start.starts) {
        tasks_.pop_back();
        return;
    }
    task.base = bases_[start.shader & 15];
    task.at = start.shader >> 4 & 0xF'FFFF;
}

std::uint64_t EventCore::run(std::uint64_t most) {
    done_ = 0;
    stopped_ = false;
    if (translated_ && !translator_ && EventTranslator::possible())
        translator_ = std::make_unique<EventTranslator>(*this);
    for (;;) {
        // One that is started meanwhile comes after those that are there
        for (; turn_of_ < tasks_.size(); turn_of_++, turn_ = 0) {
            for (; turn_ < kTurn; turn_++) {
                if (translator_ && done_ < most) {
                    Task& task = tasks_[turn_of_];
                    if (const std::uint64_t did = translator_->run(
                            task, std::min({most - done_, std::uint64_t{kTurn - turn_}, kMost - all_}))) {
                        task.waits = false;
                        any_ = true;
                        all_ += did;
                        turn_ += static_cast<unsigned>(did);
                        if (turn_ >= kTurn)
                            break;
                    }
                }
                if (done_ >= most) {
                    stopped_ = true;
                    return done_;
                }
                const bool goes_on = step(tasks_[turn_of_]);
                if (std::exchange(early_, false)) {
                    stopped_ = true;
                    return done_;
                }
                if (tasks_[turn_of_].waits)
                    break;
                any_ = true;
                done_++;
                if (++all_ > kMost)
                    throw GpuUnknown("a task of the microkernel that does not end, at " + hex(tasks_[turn_of_].at));
                if (!goes_on)
                    break;
            }
        }
        turn_of_ = 0;
        std::erase_if(tasks_, [](const Task& task) { return task.ended; });
        if (!std::exchange(any_, false)) {
            all_ = 0;
            return done_;
        }
    }
}

std::uint32_t& EventCore::reg(Task& task, const Operand& o, int more) {
    const std::uint32_t n = (o.n + static_cast<std::uint32_t>(more)) & 127;
    // For a task that fills what is shared, that and its own registers change places
    const auto changed = [](Bank b) {
        if (b == Bank::Primary)
            return Bank::Shared;
        return b == Bank::Shared ? Bank::Primary : b;
    };
    const Bank bank = task.shares ? changed(o.bank) : o.bank;
    switch (bank) {
    case Bank::Temporary: return task.temporary[n];
    case Bank::Primary: return task.primary[n];
    case Bank::Shared: return shared_[task.pipe][n];
    default: throw GpuUnknown("a register that the microkernel does not have, at " + hex(task.at));
    }
}

std::uint32_t EventCore::value(Task& task, const Operand& o, int more) {
    return o.bank == Bank::Number ? o.n : reg(task, o, more);
}

bool EventCore::step(Task& task) {
    const std::uint64_t both = world_.instruction(task.base + 8 * task.at);
    const auto low = static_cast<std::uint32_t>(both);
    const auto high = static_cast<std::uint32_t>(both >> 32);
    const auto h = [&](unsigned top, unsigned bottom) { return field(high, top, bottom); };
    const auto l = [&](unsigned top, unsigned bottom) { return field(low, top, bottom); };
    const auto bit = [&](unsigned n) { return (high >> n & 1) != 0; };
    const auto fail = [&](const char* what = "") { unknown(task, high, low, what); };
    // Only these bits may be set
    const auto only = [&](std::uint32_t known, std::uint32_t known_low = ~0u) {
        if ((high & ~known) || (low & ~known_low))
            fail("an option of it");
    };
    const auto indexed = [&](std::uint32_t n, unsigned index) {
        static constexpr Bank kBanks[4] = {Bank::Temporary, Bank::Output, Bank::Primary, Bank::Shared};
        return Operand{kBanks[n >> 5 & 3], task.index[index] + (n & 31)};
    };
    const auto source = [&](bool extended, std::uint32_t bank, std::uint32_t n) {
        static constexpr Bank kBanks[4] = {Bank::Temporary, Bank::Output, Bank::Primary, Bank::Shared};
        if (!extended)
            return Operand{kBanks[bank], n};
        if (bank == 2)
            return Operand{Bank::Number, n};
        if (bank != 1)
            return indexed(n, bank == 0 ? 0 : 1);
        if (n != kPlace && n != kPipe && n != kCore)
            fail("a constant");
        return Operand{Bank::Number, n == kPipe ? task.pipe : 0};
    };
    const auto first = [&](bool extended) {
        return extended ? Operand{bit(2) ? Bank::Shared : Bank::Output, l(20, 14)}
                        : Operand{bit(2) ? Bank::Primary : Bank::Temporary, l(20, 14)};
    };
    const auto second = [&] { return source(bit(17), l(31, 30), l(13, 7)); };
    const auto third = [&] { return source(bit(16), l(29, 28), l(6, 0)); };
    // Where a result goes; more: which one of those of an instruction that repeats
    const auto put = [&](std::uint32_t v, int more = 0) {
        const std::uint32_t bank = h(1, 0);
        const std::uint32_t n = l(27, 21);
        if (bit(19) && bank == 2) {
            if (!(n & 3))
                fail("its target");
            for (unsigned k = 0; k < 2; k++) {
                if (n >> k & 1)
                    task.index[k] = v;
            }
        } else if (bit(19) ? bank != 0 : bank == 1) {
            fail("its target");
        } else {
            const auto target = [&] {
                if (bit(19))
                    return Operand{Bank::Shared, n};
                if (bank == 3)
                    return indexed(n, 0);
                return Operand{bank ? Bank::Primary : Bank::Temporary, n};
            };
            reg(task, target(), more) = v;
        }
    };
    // Whether a predicate lets it be done: written in three bits, or in two
    const auto when = [&](std::uint32_t how, unsigned plain = 4) {
        if (how == 7)
            fail("a predicate");
        return !how || (how <= plain ? task.predicate[how - 1] : !task.predicate[how - plain - 1]);
    };
    const auto end = [&] {
        if (bit(18))
            task.ended = true;
        return !task.ended;
    };

    task.waits = false;
    task.at++;
    switch (const unsigned group = high >> 27) {
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D: {
        only(0x7F4F'0FFB);
        if (!when(h(26, 24)))
            return end();
        const std::uint32_t a = value(task, second());
        std::uint32_t b;
        if (bit(16) && l(29, 28) == 2) {
            b = std::rotl(l(6, 0) | l(20, 14) << 7 | h(5, 4) << 14, static_cast<int>(h(10, 6)));
        } else {
            if (h(10, 4) || l(20, 14))
                fail("an option of it");
            b = value(task, third());
        }
        if (bit(11))
            b = ~b;
        std::uint32_t v;
        if (group == 0x0A) {
            v = bit(3) ? a | b : a & b;
        } else if (group == 0x0B && !bit(3)) {
            v = a ^ b;
        } else if (group == 0x0C) {
            v = bit(3) ? std::rotl(a, static_cast<int>(b & 31)) : shifted_left(a, b);
        } else if (group == 0x0D) {
            v = bit(3) ? static_cast<std::uint32_t>(static_cast<std::int32_t>(a) >> std::min(b, 31u))
                       : shifted_right(a, b);
        } else {
            fail();
        }
        put(v);
        return end();
    }
    case 0x09: {
        only(0x4F4B'0F8F);
        if (!when(h(26, 24)))
            return true;
        const std::uint32_t a = value(task, second());
        const std::uint32_t b = value(task, third());
        const std::uint32_t unit = l(19, 18);
        const std::uint32_t what = l(17, 14);
        std::uint32_t v;
        std::int64_t seen;  // what is looked at: a difference is exact
        if (unit == 3 && what <= 4) {
            switch (what) {
            case 0: v = a & b; break;
            case 1: v = a | b; break;
            case 2: v = a ^ b; break;
            case 3: v = shifted_left(a, b); break;
            default: v = shifted_right(a, b);
            }
            seen = static_cast<std::int32_t>(v);
        } else if (unit == 1 &&
                   (what == 7 || what == 10)) {  // of 16 bits: each half by itself, and the lower one is looked at
            v = ((a - b) & 0xFFFF) | ((a >> 16) - (b >> 16)) << 16;
            seen = what == 7 ? std::int64_t{static_cast<std::int16_t>(a)} - static_cast<std::int16_t>(b)
                             : std::int64_t{a & 0xFFFF} - (b & 0xFFFF);
        } else {
            fail("what it tests");
        }
        const unsigned zero = h(9, 8);
        const unsigned sign = h(11, 10);
        if (!bit(7) || zero == 3 || sign == 3)
            fail("a test");
        task.predicate[h(3, 2)] = (!zero || (zero == 1) == (seen == 0)) && (!sign || (sign == 1) == (seen < 0));
        if (low >> 20 & 1)
            put(v);
        return true;
    }
    case 0x15: {  // a half by a half, and a sum; whether they have a sign, numbers of seven bits too
        only(0xAF6F'0887);
        if (!when(h(26, 25), 2))
            return end();
        const auto take = [&](const Operand& o) {
            return bit(11) && o.bank == Bank::Number ? (o.n ^ 0x40) - 0x40 : value(task, o);
        };
        std::uint32_t a = take(first(false)) >> (bit(24) ? 16 : 0) & 0xFFFF;
        std::uint32_t b = take(second()) >> (bit(21) ? 16 : 0) & 0xFFFF;
        if (bit(11)) {
            a = static_cast<std::uint32_t>(static_cast<std::int16_t>(a));
            b = static_cast<std::uint32_t>(static_cast<std::int16_t>(b));
        }
        put(a * b + take(third()));
        return end();
    }
    case 0x1A: {  // 32 bits by 32 bits, in two steps
        only(0xD75F'8387);
        if (!when(h(26, 24)))
            return end();
        const std::uint32_t a = value(task, first(bit(15)));
        const std::uint32_t y = value(task, second());
        const std::uint32_t z = value(task, third());
        const std::uint32_t b = bit(8) ? 0u - y : y;
        const std::uint32_t c = bit(7) ? 0u - z : z;
        put((bit(20) ? (a >> 16) * b << 16 : (a & 0xFFFF) * b) + c);
        return end();
    }
    case 0x14: {  // the same with both halves, each by itself
        only(0xA66F'7947);
        for (int n = 0; when(h(26, 25), 2) && n <= static_cast<int>(h(14, 12)); n++) {
            const std::uint32_t a = value(task, first(false), n * task.step[1]);
            const std::uint32_t b = value(task, second(), n * task.step[2]);
            const std::uint32_t c = value(task, third(), n * task.step[3]);
            const auto half = [&](unsigned shift) {
                const std::uint32_t more = c >> shift & (bit(8) ? 0xFF : 0xFFFF);
                return ((a >> shift & 0xFFFF) * (b >> shift & (bit(6) ? 0xFF : 0xFFFF)) +
                        (bit(21) ? 0u - more : more)) &
                       0xFFFF;
            };
            put(half(0) | half(16) << 16, n * task.step[0]);
        }
        return end();
    }
    case 0x1D:
    case 0x1E: {
        // Words, or halves or bytes, of memory. Several come from the place after the one that is
        // named on. Where the address moves on, one word is there and the offset is how far it moves;
        // several are from the offset on, and it moves by as many as they are.
        const bool stores = group == 0x1E;
        const bool one = bit(21);
        const bool moves = bit(9);
        only(stores ? 0xF767'F23E : 0xEF6F'F2BF, stores ? 0xF01F'FFFF : ~0u);
        if (!when(h(26, 24)))
            return true;
        const Operand base = first(bit(18));
        const Operand more = second();
        const Operand third_one = third();
        const unsigned size = h(5, 4);
        const unsigned bytes = 4u >> size;
        if (size == 3 || (size && !one))
            fail("a size");
        if (moves && (base.bank == Bank::Number || bit(3)))
            fail("an address that moves on");
        std::uint32_t at = value(task, base);
        std::uint32_t next = at;
        std::uint32_t step = bytes;
        if (!moves) {
            const std::uint32_t v = value(task, more);
            const std::uint32_t by = more.bank == Bank::Number ? v * bytes : (v & 0xFFFF) * (v >> 16);
            at += (bit(3) ? 0u - by : by) + (one ? 0 : 4);
        } else {
            if (more.bank != Bank::Number)
                fail("an offset");
            (one ? step : at) = more.n * bytes + (one ? 0 : at);
            next += (h(15, 12) + 1) * step;
        }
        if (!stores && value(task, third_one))
            fail("a second offset");
        const Operand target{bit(7) ? Bank::Primary : Bank::Temporary, l(27, 21)};
        for (int n = 0; n <= static_cast<int>(h(15, 12)); n++, at += step) {
            const unsigned shift = 8 * (at & 3);
            const std::uint32_t mask = size ? (1u << 8 * bytes) - 1 : ~0u;
            if (at % bytes)
                fail("an address between words");
            if (!stores) {
                reg(task, target, n) = world_.word(at & ~3u) >> shift & mask;
            } else {
                const std::uint32_t v = value(task, third_one, n * task.step[3]);
                world_.set_word(at & ~3u, size ? (world_.word(at & ~3u) & ~(mask << shift)) | (v & mask) << shift : v);
            }
        }
        if (moves)
            reg(task, base) = next;
        return true;
    }
    case 0x1F: break;
    default: fail();
    }

    const unsigned what = h(26, 24);
    switch (h(21, 20)) {
    case 0: {
        if (bit(22) && what == 2) {  // the next phase
            if (high == 0xFA44'0700 && !low)
                return true;
            if (high == 0xFAC8'0000 && !low) {
                task.at = supervisor_;
            } else if (high == 0xFA4C'2000) {
                task.at = low;
            } else {
                fail("a phase");
            }
            return true;
        }
        only(0xFF07'0FFF);
        const bool now = when(what);
        switch (h(8, 6)) {
        case 0:
        case 1:
            only(0xFF00'0640, 0xF'FFFF);
            if (!now)
                return true;
            if (bit(9))
                task.link = task.at;
            task.at = bit(6) ? (task.at - 1 + low) & 0xF'FFFF : low;
            return !bit(10);
        case 2:
            if (now)
                task.at = task.link;
            return true;
        case 3:
            if (now)
                task.link = value(task, second());
            return true;
        case 4:
            if (now)
                put(task.link);
            return true;
        case 5: return end();
        default: fail();
        }
        break;
    }
    case 1:  // how far the registers of an instruction that repeats move on
        if (high != 0xFA10'0000)
            fail();
        for (unsigned n = 0; n < 4; n++)
            task.step[n] = static_cast<std::int8_t>(low >> (24 - 8 * n));
        return true;
    case 2: {
        const bool now = when(h(11, 9));
        switch (what) {
        case 0:  // everything is there at once
        case 1:
        case 2:  // and nobody has to be told to look
            return true;
        case 3: {  // a task from a PDS program
            only(0xFB60'B188);
            const auto pair = [&](unsigned n) { return Operand{Bank::Temporary, 2 * n}; };
            if ((high & 0xFB20'B008) != 0xFB20'B008 || (low & 0xFFE0'0000) != 0x00C0'0000)
                fail("how it starts a task");
            const std::uint32_t size = value(task, pair(l(20, 14)));
            const std::uint32_t program = value(task, pair(l(13, 7)));
            const std::uint32_t events = value(task, pair(l(6, 0)));
            const unsigned pipes = (bit(8) ? 1 : 0) | (bit(22) ? 2 : 0);
            if (!pipes)
                fail("a task without a pipe");
            for (unsigned pipe = 0; pipe < 2; pipe++) {
                if (pipes >> pipe & 1)
                    event(program << 4, size >> 23, {events, 0}, pipe, bit(7));
            }
            return true;
        }
        case 4:
            only(0xFC6B'FFF3);
            if (now)
                put(l(20, 0) | h(8, 4) << 21 | h(17, 12) << 26);
            return true;
        case 5: {  // a lock: taken, or given back
            only(0xFD20'0000, 0xF1);
            bool& taken = locks_[l(7, 4)];
            if (low & 1) {
                taken = false;
            } else if (taken) {
                task.waits = true;
                task.at--;
            } else {
                taken = true;
            }
            return true;
        }
        case 6: {
            only(0xFE2B'0E01);  // the last bit: which of the two counters of what is awaited
            if (!now)
                return true;
            const std::uint32_t number =
                bit(16) && l(29, 28) == 2 ? l(20, 14) << 7 | l(6, 0) : value(task, third()) + l(20, 14);
            if (!bit(19)) {
                task.temporary[l(27, 21)] = world_.read_register(4 * number);
            } else if (l(27, 21)) {
                fail("an option of it");
            } else if (done_ && world_.timed(4 * number)) {
                early_ = true;
                task.at--;
            } else {
                world_.write_register(4 * number, value(task, second()));
            }
            return true;
        }
        default: fail();
        }
        break;
    }
    default: fail();
    }
    return true;
}

EventStart read_event_program(EventCore::World& world, std::uint32_t at, unsigned rows,
                              std::array<std::uint32_t, 2> events) {
    constexpr unsigned kLoad = 3;
    constexpr unsigned kShader = 5;
    constexpr unsigned kGive = 6;  // where a move sends its words
    // The data are two banks: words 0 and 1 of every row, and words 2 and 3. Behind them, free places.
    std::array<std::array<std::uint32_t, 64>, 2> data{};
    if (rows > 24)
        throw GpuUnknown("a PDS program with too much data");
    for (unsigned n = 0; n < rows; n++) {
        for (unsigned k = 0; k < 4; k++)
            data[k / 2][2 * n + k % 2] = world.word(at + 16 * n + 4 * k);
    }

    EventStart start;
    bool predicate = false;
    const std::uint32_t code_at = at + 16 * rows;
    std::uint32_t next = 0;
    for (unsigned done = 0; done < 1000; done++) {
        const std::uint32_t code = world.word(code_at + 4 * next++);
        const std::uint32_t group = code >> 27;
        const std::uint32_t when = code >> 24 & 7;
        const auto fail = [&] { throw GpuUnknown("PDS instruction " + hex(code) + " of an event's program"); };
        if (when && when != 7)
            fail();
        const bool now = when == 7 || predicate;
        // A word of the first bank, or one of the events
        const auto first = [&]() -> std::uint32_t {
            if (!(code >> 23 & 1))
                return data[0][code >> 17 & 63];
            if ((code >> 17 & 63) >= 2)
                fail();
            return events[code >> 17 & 1];
        };
        switch (group) {
        case 0x00: {
            // Two words of each bank are at hand; of the second one's, numbers from 32 on are the events
            const auto moved = [&](unsigned word) -> std::uint32_t {
                const std::uint32_t which = code >> (10 - 2 * word) & 3;
                const std::uint32_t number = which & 2 ? code >> 12 & 63 : code >> 18 & 63;
                if (which & 2 && number >= 32) {
                    if (number >= 34)
                        fail();
                    return events[number - 32];
                }
                if (number >= 32)
                    fail();
                return data[which >> 1][2 * number + (which & 1)];
            };
            if (!now)
                break;
            const std::uint32_t a = moved(0);
            const std::uint32_t b = moved(1);
            if ((code & 15) == kGive && !(b & ~0xFF00u)) {
                start.given.push_back({b >> 8, a});
            } else if ((code & 15) == kLoad && !(b >> 16)) {
                start.loads.push_back({a, (b & 0xFF) + 1, b >> 8 & 0xFF});
            } else if ((code & 15) == kShader) {
                start.shader = a;
                start.starts = true;
            } else {
                fail();
            }
            break;
        }
        case 0x10:  // whether a word is nothing
            if (now)
                predicate = !(code >> 8 & 1 ? data[1][code >> 10 & 63] : first());
            break;
        case 0x12:
            if (now)
                next = code & 0xFFFF;
            break;
        case 0x15: return start;
        case 0x19:
        case 0x1A: {
            if (code & 0x0001'8180)
                fail();
            const std::uint32_t a = first();
            const std::uint32_t b = data[1][code >> 9 & 63];
            if (now)
                data[code >> 6 & 1][code & 63] = group == 0x19 ? a & b : a ^ b;
            break;
        }
        default: fail();
        }
    }
    throw GpuUnknown("a PDS program of an event that does not end");
}

}  // namespace vitaemu
