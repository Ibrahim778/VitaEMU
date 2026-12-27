#include "hw/soc/mixer_core.h"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <utility>

#include "common/always.h"
#include "hw/soc/mixer_registers.h"
#include "hw/soc/mixer_translator.h"

namespace vitaemu {
using mixer::kAWord, mixer::kATop, mixer::kPointer, mixer::kRing, mixer::kStep, mixer::kSecondStep;
using mixer::kIsZero, mixer::kIsNegative, mixer::kIsLimited, mixer::kHasCommand, mixer::flag, mixer::kOutside;
using mixer::kLoop, mixer::kLoopEnd, mixer::kMode, mixer::kClearedOnce, mixer::kCommand, mixer::kPort, mixer::kFlags;
using mixer::kMemoryOperand, mixer::kInput, mixer::kOutput, mixer::kEnables, mixer::kJump, mixer::kTimes;
using mixer::kX, mixer::kY, mixer::kP, mixer::kPLow, mixer::kPWord, mixer::kPTop, mixer::kA, mixer::kALow;

namespace {
using Wide = std::int64_t;

constexpr unsigned kFrameInterrupt = 2;
constexpr unsigned kLongest = 1'000'000;  // instructions until it has to wait
constexpr Wide kOne = Wide{1} << 24;

std::int32_t word(Wide v) { return static_cast<std::int32_t>(static_cast<std::uint32_t>(v) << 8) >> 8; }
std::int32_t cut(Wide v) { return static_cast<std::int32_t>(std::clamp<Wide>(v >> 24, -0x800000, 0x7FFFFF)); }
bool is_wide(unsigned half) { return half >= 0xE000 && half >> 8 != 0xE4 && half >> 8 != 0xEA && half >> 8 != 0xEF; }

// The parts of an accumulator, as registers: the word it is limited to, what is behind the point, the word as it is,
// the top.
constexpr Wide kBehind = kOne - 1, kBelowTop = (Wide{1} << 48) - 1;
std::int32_t low_of(Wide v) { return static_cast<std::int32_t>((v & kBehind) >> 1); }
std::int32_t top_of(Wide v) { return static_cast<std::int32_t>(v >> 48); }

VITAEMU_ALWAYS bool holds(unsigned condition, std::int32_t flags) {
    const unsigned what = condition >> 3 & 15;
    return what == 0 || (flags >> what & 1) == static_cast<std::int32_t>(condition >> 7);
}

// Back into a ring of the addresses 0 to `last`, from at most once around it.
VITAEMU_ALWAYS std::int32_t wrapped(std::int32_t at, std::int32_t last) {
    if (at > last)
        return at - (last + 1);
    return at < 0 ? at + (last + 1) : at;
}

// An operand of the ALU, by its number: a constant, the accumulator, or one of the two words.
VITAEMU_ALWAYS Wide operand(unsigned number, Wide constant, Wide p, Wide x, Wide y) {
    switch (number) {
    case 0: return constant;
    case 1: return p;
    case 2: return x;
    default: return y;
    }
}
}  // namespace

MixerCore::MixerCore() { reset(); }
MixerCore::~MixerCore() = default;
MixerCore::MixerCore(MixerCore&&) noexcept = default;
MixerCore& MixerCore::operator=(MixerCore&&) noexcept = default;

void MixerCore::translated(bool on) {
    translated_ = on;
    translator_.reset();
}

void MixerCore::reset() {
    code_.assign(kMemory, 0);
    steps_.assign(kMemory, Step{});
    x_.assign(kMemory, 0);
    y_.assign(kMemory, 0);
    r_ = {};
    r_[1] = 1;
    goes_ = {};
    ring_ = {};
    for (const unsigned r : kStep)
        pointer_changed(r);
    quick_ = {};
    block_ = block_end_ = block_left_ = 0;
    command_.clear();
    command_at_ = 0;
    in_ = {};
    out_.clear();
    trouble_.clear();
    if (translator_)
        translator_->forget();
}

bool MixerCore::load(unsigned at, const std::vector<std::uint32_t>& words) {
    if (2 * (at + words.size()) > kMemory)
        return false;
    for (std::size_t n = 0; n < words.size(); n++) {
        code_[2 * (at + n)] = static_cast<std::uint16_t>(words[n]);
        code_[2 * (at + n) + 1] = static_cast<std::uint16_t>(words[n] >> 16);
    }
    return true;
}

bool MixerCore::load_y(unsigned at, const std::vector<std::uint32_t>& words) {
    if (at + words.size() > kMemory)
        return false;
    std::ranges::transform(words, y_.begin() + at, [](std::uint32_t v) { return word(v); });
    return true;
}

void MixerCore::stop(const std::string& why) {
    if (trouble_.empty())
        trouble_ = why;
}

std::int32_t MixerCore::value(unsigned n) const {
    const Wide v = quick_.wide[n < kA ? 0 : 1];
    switch (place_of(n)) {
    case Place::X: return quick_.x;
    case Place::Y: return quick_.y;
    case Place::Flags: return quick_.flags;
    case Place::Accumulator: return cut(v);
    case Place::Low: return low_of(v);
    case Place::Middle: return word(v >> 24);
    case Place::Top: return top_of(v);
    default: return r_.at(n);
    }
}

MixerCore::Place MixerCore::place_of(unsigned r) {
    if (r >= kMemoryOperand && r < kInput) {
        if (!(r & 7))
            return Place::Unknown;
        return r & 0x10 ? Place::AtYPointer : Place::AtXPointer;
    }
    switch (r) {
    case kX: return Place::X;
    case kY: return Place::Y;
    case kP:
    case kA: return Place::Accumulator;
    case kPLow:
    case kALow: return Place::Low;
    case kPWord:
    case kAWord: return Place::Middle;
    case kPTop:
    case kATop: return Place::Top;
    case kInput:
    case kInput + 1:
    case kOutput: return Place::Port;
    case kCommand:
    case kPort: return Place::Command;
    case kFlags: return Place::Flags;
    case kEnables:
    case kJump:
    case kTimes:
    case kLoop:
    case kLoopEnd:
    case kMode:
    case kClearedOnce: return Place::Register;
    default:
        if (r < kPointer[0])
            return Place::Register;
        return r < kMemoryOperand ? Place::Pointers : Place::Unknown;
    }
}

bool MixerCore::knows(std::uint16_t first, std::uint16_t second) {
    return taken_apart({first, second, 0, 0}, 0).kind != Kind::Unknown;
}

MixerCore::Step MixerCore::taken_apart(const std::vector<std::uint16_t>& code, unsigned at) {
    const unsigned h = code[at];
    const unsigned w = is_wide(h) && at + 1 < code.size() ? code[at + 1] : 0;
    const unsigned low = h & 0xFF;
    const auto byte = [](unsigned v) { return static_cast<std::uint8_t>(v); };
    const auto half = [](unsigned v) { return static_cast<std::uint16_t>(v); };
    Step s;
    const auto moves = [&](Kind kind, std::optional<unsigned> into, std::optional<unsigned> from) {
        if (into) {
            s.a = byte(*into);
            s.into = *into < 2 ? Place::Nowhere : place_of(*into);
        }
        if (from) {
            s.b = byte(*from);
            s.from = place_of(*from);
        }
        const bool reads_output = s.from == Place::Port && s.b == kOutput;
        const bool writes_input = s.into == Place::Port && s.a != kOutput;
        if (s.into != Place::Unknown && s.from != Place::Unknown && s.into != Place::Command && !reads_output &&
            !writes_input)
            s.kind = kind;
    };
    if (h == 0) {
        s.kind = Kind::Nothing;
    } else if (h < 0x6000) {
        const unsigned x = h >> 4 & 7;
        const unsigned y = h & 15;
        const unsigned y_pointer = y & 8 ? 3 : 2;
        s.what = byte(h >> 10);
        s.side = byte(h >> 7 & 7);
        s.x = byte(x ? s.side >> 1 << 3 | x : 0);
        s.y = byte(y == 8 || !y ? y : y_pointer << 3 | (y & 7));
        constexpr std::uint32_t kKnown = 0b11'0111'1111'0001'1101'0111;  // of what the multiplier does
        const bool sides = s.side < 4 ? x || s.side < 2 : !x && (s.side != 4 || !s.what);
        if ((kKnown >> s.what & 1) && sides)
            s.kind = s.what == 0x11 && !s.side && x && (y & 7) ? Kind::SumOn : Kind::Multiply;
    } else if (h < 0xA000) {
        s.what = byte((h >> 12 << 4) | (h >> 10 & 3));
        s.a = byte(h >> 8 & 3);
        s.b = byte(h >> 6 & 3);
        s.x = byte(h >> 2 & 3);
        s.y = byte(h & 3 ? 2 << 3 | (h & 3) : 0);
        s.side = h >> 5 & 1;  // x memory takes the accumulator
        const bool known = (s.what >= 0x60 && s.what <= 0x63) || s.what == 0x70 || s.what == 0x72 || s.what == 0x73 ||
                           s.what == 0x82 || s.what == 0x83 || s.what == 0x90 || s.what == 0x91;
        if (known && !(h & 0x10) && (s.x || !s.side))
            s.kind = Kind::Arithmetic;
    } else if (h < 0xE000) {
        moves(Kind::Move, (h - 0xA000) >> 7, h & 0x7F);
    } else if (h == 0xE400) {
        s.kind = Kind::Jump;
    } else if (h == 0xEA00) {
        s.kind = Kind::Return;
    } else if (h >> 8 == 0xEF || h >> 8 == 0xE0 || h >> 8 == 0xE1) {
        s.a = byte(low & ~7u);
        s.b = byte(low & 7);
        s.to = half(w);
        if ((s.b < 4 || s.b == 6) && w < kMemory) {
            if (h >> 8 == 0xEF) {
                s.kind = Kind::Only;
            } else {
                s.kind = h >> 8 == 0xE0 ? Kind::Branch : Kind::BranchLate;
            }
        }
    } else if (h >> 8 == 0xEC || h == 0xED00) {
        s.value = h == 0xED00 ? -1 : static_cast<std::int32_t>(low);
        s.to = half(w);
        if (s.value && w >= at + 2 && w < code.size()) {
            s.kind = Kind::Repeat;
            // Most of all its work is one sum of products after the other: those go in one piece.
            const unsigned first = code[at + 2];
            if (std::all_of(code.begin() + at + 2, code.begin() + w + 1, [&](unsigned one) { return one == first; })) {
                if (const Step sum = taken_apart(code, at + 2); sum.kind == Kind::SumOn) {
                    s.kind = Kind::Filter;
                    s.x = sum.x;
                    s.y = sum.y;
                }
            }
        }
    } else if (h >> 8 >= 0xF0 && h >> 8 <= 0xF3) {
        const unsigned r = h & 0x7F;
        const unsigned what = h >> 8 & 3;
        const bool other = h & 0x80;
        const Place memory = other ? Place::AtY : Place::AtX;
        s.to = half(w & 0xFFF);
        s.value = static_cast<std::int32_t>(w);
        if (what == 1) {
            s.a = byte(r);
            s.b = other;
            s.kind = r == kEnables || r == kFlags ? Kind::Change : Kind::Unknown;
        } else if (what == 3) {
            s.into = memory;
            moves(Kind::MoveWide, {}, r);
        } else if (what == 2 || !other) {
            s.from = what == 0 ? Place::Constant : memory;
            moves(Kind::MoveWide, r, {});
        }
    } else if (h >> 8 >= 0xF4 && h >> 8 <= 0xF6) {
        constexpr unsigned kTo[3] = {kX, kY, kP};
        s.value = word(low << 16 | w);
        moves(Kind::MoveWide, kTo[(h >> 8) - 0xF4], {});
    } else if (h >> 8 >= 0xF8 && h >> 8 <= 0xFD) {
        s.kind = Kind::SetPair;
        s.a = byte(0x12 + (h >> 8) - 0xF8);
        s.to = half(low << 4 | w >> 12);
        s.value = static_cast<std::int32_t>(w & 0xFFF);
    } else if (h >> 8 == 0xFE) {
        s.kind = Kind::LoadBoth;
        s.to = half(low << 4 | w >> 12);
        s.value = static_cast<std::int32_t>(w & 0xFFF);
    }
    return s;
}

void MixerCore::take_apart() {
    for (unsigned at = 0; at < kMemory; at++)
        steps_[at] = taken_apart(code_, at);
    for (unsigned at = 0; at < kMemory; at++) {
        if (steps_[at].kind == Kind::Repeat)
            steps_[steps_[at].to].ends = true;
    }
    if (translated_ && MixerTranslator::possible()) {
        if (translator_) {
            translator_->forget();
        } else {
            translator_ = std::make_unique<MixerTranslator>();
        }
    }
}

// One of the registers that say how pointers go on has a new value. A ring begins at a multiple of a power of two.
void MixerCore::pointer_changed(unsigned r) {
    for (unsigned n = 0; n < 4; n++) {
        if (r == kStep[n] || r == kSecondStep[n]) {
            const std::int32_t one = r_[kStep[n]];
            const std::int32_t other = r_[kSecondStep[n]];
            goes_[n] = {0, 0, 1, -1, one, -one, other, -other};
        } else if (r == kRing[n]) {
            std::int32_t around = r_[r];
            for (const int by : {1, 2, 4, 8})
                around |= around >> by;
            ring_[n] = around;
        }
    }
}

// Where a pointer points; then it goes on.
VITAEMU_ALWAYS unsigned MixerCore::access(unsigned pointer_and_how) {
    const unsigned pointer = pointer_and_how >> 3;
    const unsigned how = pointer_and_how & 7;
    std::int32_t& p = r_[kPointer[pointer]];
    const std::int32_t at = p;
    if (how > 1) {
        const std::int32_t around = ring_[pointer];
        const std::int32_t last = r_[kRing[pointer]];
        std::int32_t place = (at & around) + goes_[pointer][how];
        if (last != around)  // otherwise it goes round by itself
            place = wrapped(place, last);
        p = (at & ~around & 0xFFF) | (place & around);
    }
    return static_cast<unsigned>(at);
}

// The next of what waits at an input, or silence: 16 bits are the upper ones of a word.
std::int32_t MixerCore::sample(unsigned input) {
    std::deque<std::int16_t>& in = in_[input];
    if (in.empty())
        return 0;
    const std::int32_t v = in.front() * 256;
    in.pop_front();
    return v;
}

std::int32_t MixerCore::command_word(bool first) {
    if (first)
        command_at_ = 0;
    if (command_at_ < command_.size())
        return word(command_[command_at_++]);
    stop("it reads more of a command than there is");
    return 0;
}

// How a pointer goes on for a while: from `at` on in the ring that begins at `base`.
struct MixerCore::Walk {
    std::int32_t base, at, last, by;
    unsigned until_around(unsigned most) const {  // accesses
        std::int32_t n = INT32_MAX;               // it stays where it is
        if (by > 0) {
            n = (last - at) / by + 1;
        } else if (by < 0) {
            n = at / -by + 1;
        }
        return std::min(most, static_cast<unsigned>(n));
    }
    void go(unsigned n) { at = wrapped(at + static_cast<std::int32_t>(n) * by, last); }
};

// The same product, sum and two loads over and over.
void MixerCore::filter(const Step& s, unsigned times) {
    unsigned left = times * (block_end_ - block_ + 1);
    std::int32_t x = quick_.x;
    std::int32_t y = quick_.y;
    Wide sum = 0;
    const auto walk = [&](unsigned how) {
        const unsigned p = how >> 3;
        const std::int32_t at = r_[kPointer[p]];
        const std::int32_t around = ring_[p];
        return Walk{at & ~around, at & around, r_[kRing[p]], goes_[p][how & 7]};
    };
    const auto simple = [](const Walk& w) {
        return w.at <= w.last && w.by <= w.last + 1 && -w.by <= w.last + 1;
    };  // never around twice
    Walk xs = walk(s.x);
    Walk ys = walk(s.y);
    if (simple(xs) && simple(ys)) {
        while (left) {
            const unsigned n = ys.until_around(xs.until_around(left));
            const std::int32_t* xp = &x_[xs.base | xs.at];
            const std::int32_t* yp = &y_[ys.base | ys.at];
            for (unsigned i = 0; i < n; i++) {
                sum += Wide{x} * y;
                x = xp[static_cast<std::int32_t>(i) * xs.by];
                y = yp[static_cast<std::int32_t>(i) * ys.by];
            }
            xs.go(n);
            ys.go(n);
            left -= n;
        }
        r_[kPointer[s.x >> 3]] = xs.base | xs.at;
        r_[kPointer[s.y >> 3]] = ys.base | ys.at;
    } else {
        for (; left; left--) {
            sum += Wide{x} * y;
            x = x_[access(s.x)];
            y = y_[access(s.y)];
        }
    }
    quick_.x = x;
    quick_.y = y;
    quick_.sum += 2 * sum;
}

// Until an interrupt is over, or until the program asks for a command and there is none.
void MixerCore::go(bool interrupt) {
    if (!trouble_.empty())
        return;
    left_ = kLongest + 1;
    host_.interrupt = interrupt;
    if (!translator_) {
        go_on(interrupt, ~0u);
    } else {
        while (!translator_->run(*this) && !go_on(interrupt, 1)) {
        }
    }
}

// The interpreter: that many instructions, and what a branch lets go first. The result: whether go() is done.
// What every step changes is in variables here, none of which anybody else sees: that is what makes it fast.
bool MixerCore::go_on(bool interrupt, unsigned most) {
    const Step* const steps = steps_.data();
    std::int32_t* const r = r_.data();
    std::int32_t* const x = x_.data();
    std::int32_t* const y = y_.data();
    Wide first = quick_.wide[0];
    Wide second = quick_.wide[1];
    Wide sum = quick_.sum;
    Wide late = quick_.late;
    unsigned late_to = quick_.late_to;
    unsigned pc = quick_.pc;
    std::int32_t rx = quick_.x;
    std::int32_t ry = quick_.y;
    std::int32_t flags = quick_.flags;
    unsigned left = left_;
    unsigned slot = 0;
    unsigned slot_to = 0;  // slot 1: the last one was a branch that lets one more instruction go first, and is taken
    bool over = false;
    for (unsigned done = 0; !over && (done < most || slot); done++) {
        const unsigned at = pc & (kMemory - 1);
        const Step& s = steps[at];
        // How long it is follows from the kind: so the next one can be begun before this one was read.
        pc = at + 1;
        switch (s.kind) {
        case Kind::Nothing: break;
        case Kind::Multiply: {
            // All that it takes is as it was before: what the last one multiplied is not there yet.
            const Wide product = Wide{rx} * ry * 2;
            const Wide was = rx * kOne;
            const Wide p = first;
            const Wide low = r[kMode] ? kOne - 1 : 0;
            const Wide half = low / 2 + (low & 1);
            const std::int32_t by = ry;
            const std::int32_t other = cut(second);
            if (s.side < 4) {
                if (s.x) {
                    std::int32_t& place = x[access(s.x)];
                    if (s.side & 1) {
                        place = cut(p);
                    } else {
                        rx = place;
                    }
                } else if (s.side) {
                    rx = cut(p);
                }
            } else if (s.side == 5) {
                rx = other;
            } else if (s.side == 6) {
                rx = cut(p);
            } else if (s.side == 7) {
                rx = r[6];
            }
            if (s.y)
                ry = s.y == 8 ? r[5] : y[access(s.y)];
            if (late_to)
                (late_to == 1 ? first : second) = late;
            late_to = 1;
            switch (s.what) {
            case 0x00:
                late = was;
                late_to = s.side == 4;
                break;
            case 0x01:
                late = product;
                late_to = 2;
                break;
            case 0x02: late = product; break;
            case 0x04: late = (sum + product + half) & ~low; break;
            case 0x06: late = ((sum + product) * 2 + half) & ~low; break;
            case 0x07: late = (product * 2 + half) & ~low; break;
            case 0x08: late = (product * 16 + half) & ~low; break;
            case 0x0C: late = sum; break;
            case 0x0D: late = p >> 1; break;
            case 0x0E: late = p * 16; break;
            case 0x0F: late = p * 256; break;
            case 0x10:
                late_to = 0;
                sum = product;
                break;
            case 0x11:
                late_to = 0;
                sum += product;
                break;
            case 0x12:
                late_to = 0;
                sum = p + product;
                break;
            case 0x14:
                late_to = 0;
                sum = Wide{cut(p)} * by * 2;
                break;
            default:
                late_to = 0;
                sum = Wide{other} * by * 2;
                break;
            }
            break;
        }
        case Kind::SumOn:
            sum += Wide{rx} * ry * 2;
            rx = x[access(s.x)];
            ry = y[access(s.y)];
            break;
        case Kind::Arithmetic: {
            const Wide wide_x = rx * kOne;
            const Wide wide_y = ry * kOne;
            const Wide p = first;
            const Wide a = operand(s.a, kOne, p, wide_x, wide_y);
            const Wide b = operand(s.b, 0, p, wide_x, wide_y);
            Wide v = 0;
            switch (s.what >> 1) {
            case 0x60 >> 1: v = a + b; break;
            case 0x62 >> 1:
            case 0x70 >> 1: v = b - a; break;
            case 0x72 >> 1: v = a < 0 ? -a : a; break;
            case 0x82 >> 1: v = a & b & ~(kOne - 1); break;
            default: v = (a | b) & ~(kOne - 1); break;
            }
            flags = (flags & ~(flag(kIsZero) | flag(kIsNegative))) | (v == 0) << kIsZero | (v < 0) << kIsNegative;
            if (s.what != 0x70)
                (s.what & 1 ? second : first) = v;
            if (s.x) {
                std::int32_t& place = x[access(s.x)];
                if (s.side) {
                    place = word(p >> 24);
                } else {
                    rx = place;
                }
            }
            if (s.y)
                ry = y[access(s.y)];
            break;
        }
        case Kind::MoveWide: pc = at + 2; [[fallthrough]];
        case Kind::Move: {
            std::int32_t v = s.value;
            const Wide from = s.b < kA ? first : second;
            switch (s.from) {
            case Place::X: v = rx; break;
            case Place::Y: v = ry; break;
            case Place::Register:
            case Place::Pointers: v = r[s.b]; break;
            case Place::AtXPointer: v = x[access(s.b & 0x1F)]; break;
            case Place::AtYPointer: v = y[access(s.b & 0x1F)]; break;
            case Place::AtX: v = x[s.to]; break;
            case Place::AtY: v = y[s.to]; break;
            case Place::Accumulator:  // one that holds more is cut off, and the program can ask whether
                v = cut(from);
                flags = (flags & ~flag(kIsLimited)) | (v != from >> 24) << kIsLimited;
                break;
            case Place::Low: v = low_of(from); break;
            case Place::Middle: v = word(from >> 24); break;
            case Place::Top: v = top_of(from); break;
            case Place::Flags: v = flags; break;
            case Place::Port: v = sample(s.b - kInput); break;
            case Place::Command:
                v = command_word(s.b == kCommand);
                over = !trouble_.empty();
                break;
            default: break;
            }
            Wide& into = s.a < kA ? first : second;
            switch (s.into) {
            case Place::X: rx = v; break;
            case Place::Y: ry = v; break;
            case Place::Register: r[s.a] = v; break;
            case Place::Pointers:
                r[s.a] = v & 0xFFF;
                if (s.a & 4)
                    pointer_changed(s.a);
                break;
            case Place::AtXPointer: x[access(s.a & 0x1F)] = v; break;
            case Place::AtYPointer: y[access(s.a & 0x1F)] = v; break;
            case Place::AtX: x[s.to] = v; break;
            case Place::AtY: y[s.to] = v; break;
            case Place::Accumulator: into = v * kOne; break;
            case Place::Low: into = (into & ~kBehind) | (Wide{v} << 1 & kBehind); break;
            case Place::Middle: into = v * kOne | (into & kBehind); break;
            case Place::Top: into = static_cast<std::int8_t>(v) * (kBelowTop + 1) | (into & kBelowTop); break;
            case Place::Flags: flags = (v & ~kOutside) | (flags & kOutside); break;
            case Place::Port: out_.push_back(v); break;
            default: break;
            }
            break;
        }
        case Kind::SetPair:
            pc = at + 2;
            r[s.a] = s.to;
            r[s.a + 8u] = s.value;
            if (s.a & 4) {
                pointer_changed(s.a);
                pointer_changed(s.a + 8u);
            }
            break;
        case Kind::LoadBoth:
            pc = at + 2;
            rx = x[s.to];
            ry = y[s.value];
            break;
        case Kind::Change: {  // bits of a register, to 0 or to 1
            pc = at + 2;
            const std::int32_t was = s.a == kFlags ? flags : r[s.a];
            const std::int32_t now = s.b ? was | s.value : was & ~s.value;
            (s.a == kFlags ? flags : r[s.a]) = now;
            break;
        }
        case Kind::Jump: pc = static_cast<unsigned>(r[kJump]); break;
        case Kind::Only:
            if (s.b && holds(s.a, flags))
                ry = s.b == 6 ? word(first >> 24) : y[access(2 << 3 | s.b)];
            break;
        case Kind::Branch:
            pc = at + 2;
            if (holds(s.a, flags))
                pc = s.to;
            if (s.b)
                rx = s.b == 6 ? word(first >> 24) : x[access(s.b)];
            over = !interrupt && (s.a >> 3 & 15) == kHasCommand && !(flags & flag(kHasCommand));
            break;
        case Kind::BranchLate:
            pc = at + 2;
            slot = holds(s.a, flags) ? 2 : 0;
            slot_to = s.to;
            if (s.b)
                rx = s.b == 6 ? word(first >> 24) : x[access(s.b)];
            break;
        case Kind::Filter:
        case Kind::Repeat:
            pc = at + 2;
            block_left_ = static_cast<unsigned>(s.value < 0 ? r[kTimes] : s.value);
            block_ = pc;
            block_end_ = s.to;
            if (!block_left_) {
                stop("a block that is repeated no times");
                over = true;
            } else if (s.kind == Kind::Filter) {
                quick_ = {{first, second}, sum, late, late_to, rx, ry, flags, pc};
                filter(s, std::exchange(block_left_, 0));
                sum = quick_.sum;
                rx = quick_.x;
                ry = quick_.y;
                pc = s.to + 1u;
            }
            break;
        case Kind::Return:
            if (!interrupt)
                stop("a return from an interrupt outside of one");
            over = true;
            break;
        case Kind::Unknown: {
            char text[96];
            std::snprintf(text, sizeof text, "the instruction 0x%04x at 0x%x is not known", code_[at], at);
            stop(text);
            over = true;
            break;
        }
        }
        // What was multiplied before is there now; what a multiplication has just made is not yet.
        if (late_to && s.kind != Kind::Multiply) {
            (late_to == 1 ? first : second) = late;
            late_to = 0;
        }
        const bool slot_over = slot == 1;  // what a late branch let go first is done
        if (slot)
            slot--;
        if (slot_over) {
            pc = slot_to;
        } else if (s.ends && block_left_ && at == block_end_) {
            if (--block_left_)
                pc = block_;
        }
        if (!--left) {
            stop("it does not come to an end");
            over = true;
        }
    }
    quick_ = {{first, second}, sum, late, late_to, rx, ry, flags, pc & (kMemory - 1)};
    left_ = left;
    return over;
}

void MixerCore::start() {
    take_apart();
    quick_.pc = 0;
    go(false);
}

void MixerCore::command(std::vector<std::uint32_t> words) {
    command_ = std::move(words);
    command_at_ = 0;
    quick_.flags |= flag(kHasCommand);
    go(false);
}

// Input 0, input 1, the end of a frame: each has a place of two halfwords at the beginning.
void MixerCore::interrupt(unsigned number) {
    const unsigned back = quick_.pc;
    quick_.pc = 2 + 2 * number;
    go(true);
    quick_.pc = back;
}

void MixerCore::give(unsigned input, SoundFrame frame) {
    in_[input].insert(in_[input].end(), frame.begin(), frame.end());
}  // read twice, left and right

void MixerCore::tick(unsigned input) {
    const std::int32_t on = 0x11 << input;
    if ((r_[kEnables] & on) == on)
        interrupt(input);
}

std::array<SoundFrame, 2> MixerCore::frame() {
    std::array<SoundFrame, 2> frames{};
    constexpr std::int32_t kOn = 0x11 << kFrameInterrupt;
    if ((r_[kEnables] & kOn) != kOn || !trouble_.empty())
        return frames;
    out_.clear();
    interrupt(kFrameInterrupt);
    if (trouble_.empty() && out_.size() != 4)
        stop("a frame that is not two samples for each output");
    go(false);
    if (trouble_.empty()) {
        for (std::size_t n = 0; n < 4; n++)
            frames[n / 2][n % 2] = static_cast<std::int16_t>(out_[n] >> 8);
    }
    return frames;
}

}  // namespace vitaemu
