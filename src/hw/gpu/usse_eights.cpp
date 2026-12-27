// The commonest instructions for eight lanes at a time, from the registers to the registers,
// with the operands looked up when the program is read. They give what UsseMachine::compute,
// pack, bits, blend and store give, bit for bit; what is not taken here is left to those.
#include <algorithm>
#include <bit>
#include <cstddef>

#include "hw/gpu/chip_floats.h"
#include "hw/gpu/lanes.h"
#include "hw/gpu/usse.h"
#include "hw/gpu/usse_translator.h"

namespace vitaemu {

#if VITAEMU_EIGHTS
namespace {
using Operation = UsseInstruction::Operation;
using Bank = UsseOperand::Bank;
using From = UsseEights::From;
using To = UsseEights::To;

using Machine = std::byte*;
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i words_of(Machine machine, const From& from, std::size_t lane) {
    return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(machine + from.at + lane * from.step));
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i there_of(Machine machine, std::uint32_t at, std::size_t lane) {
    return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(machine + at + 4 * lane));
}
VITAEMU_AVX2 VITAEMU_ALWAYS void put(Machine machine, std::uint32_t at, __m256i words, const std::uint32_t* active,
                                     std::size_t lane) {
    if (active) {
        words = _mm256_blendv_epi8(there_of(machine, at, lane), words,
                                   _mm256_loadu_si256(reinterpret_cast<const __m256i*>(active + lane)));
    }
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(machine + at + 4 * lane), words);
}
#include "hw/gpu/usse_kernels.inc"

template <Operation kOf, bool kChip>
VITAEMU_AVX2 void arithmetic(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    for (std::size_t lane = 0; lane < lanes; lane += 8)
        arithmetic_eight<kOf, kChip>(machine, op, active, lane);
    _mm256_zeroupper();
}
template <Operation kOf>
VITAEMU_AVX2 void arithmetic_twos(std::byte* machine, const UsseEights& op, const std::uint32_t* active,
                                  unsigned lanes) {
    for (std::size_t lane = 0; lane < lanes; lane += 8)
        twos_eight<kOf>(machine, op, active, lane);
    _mm256_zeroupper();
}
template <Operation kOf>
VITAEMU_AVX2 void bitwise(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    for (std::size_t lane = 0; lane < lanes; lane += 8)
        bitwise_eight<kOf>(machine, op, active, lane);
    _mm256_zeroupper();
}
VITAEMU_AVX2 void bytes(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    const __m256 scale = _mm256_set1_ps(op.scale);
    for (std::size_t lane = 0; lane < lanes; lane += 8)
        bytes_eight(machine, op, scale, active, lane);
    _mm256_zeroupper();
}
VITAEMU_AVX2 void bytes_twos(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    const __m256 scale = _mm256_set1_ps(op.scale);
    for (std::size_t lane = 0; lane < lanes; lane += 8)
        bytes_twos_eight(machine, op, scale, active, lane);
    _mm256_zeroupper();
}
VITAEMU_AVX2 void blend_bytes(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    const Meets meets = meets_of(op);
    for (std::size_t lane = 0; lane < lanes; lane += 8)
        blend_eight(machine, op, meets, active, lane);
    _mm256_zeroupper();
}

// The kernels for floats: channel by channel, with 32-bit ones the chip's way, and two channels of
// 16-bit floats at once.
struct Kernels {
    UsseEights::Kernel each = nullptr, twos = nullptr;
};
template <Operation kOf, bool kTwos = false>
constexpr Kernels kernels(bool chip) {
    if constexpr (kTwos) {
        return {chip ? arithmetic<kOf, true> : arithmetic<kOf, false>, arithmetic_twos<kOf>};
    } else {
        return {chip ? arithmetic<kOf, true> : arithmetic<kOf, false>, nullptr};
    }
}
Kernels kernels_of(Operation operation, bool chip) {
    switch (operation) {
    case Operation::Mul: return kernels<Operation::Mul, true>(chip);
    case Operation::Add: return kernels<Operation::Add, true>(chip);
    case Operation::Fraction: return kernels<Operation::Fraction, true>(chip);
    case Operation::Mad: return kernels<Operation::Mad, true>(chip);
    case Operation::Min:  // these have nothing to round
        return kernels<Operation::Min, true>(false);
    case Operation::Max: return kernels<Operation::Max, true>(false);
    case Operation::Move: return kernels<Operation::Move, true>(false);
    case Operation::Choose: return kernels<Operation::Choose, true>(false);
    case Operation::Dot: return kernels<Operation::Dot>(chip);
    case Operation::Reciprocal: return kernels<Operation::Reciprocal>(chip);
    case Operation::ReciprocalRoot: return kernels<Operation::ReciprocalRoot>(chip);
    case Operation::Log2: return kernels<Operation::Log2>(chip);
    case Operation::Exp2: return kernels<Operation::Exp2>(chip);
    default: return {};
    }
}
UsseEights::Kernel bitwise_of(Operation operation) {
    switch (operation) {
    case Operation::And: return bitwise<Operation::And>;
    case Operation::Or: return bitwise<Operation::Or>;
    case Operation::Xor: return bitwise<Operation::Xor>;
    case Operation::ShiftLeft: return bitwise<Operation::ShiftLeft>;
    case Operation::RotateLeft: return bitwise<Operation::RotateLeft>;
    case Operation::ShiftRight: return bitwise<Operation::ShiftRight>;
    case Operation::ShiftRightSigned: return bitwise<Operation::ShiftRightSigned>;
    default: return nullptr;
    }
}
bool is_float(UsseFormat format) { return format == UsseFormat::F32 || format == UsseFormat::F16; }
constexpr float kFixed[4] = {0.0f, 1.0f, 2.0f, 0.5f};  // the last four parts of a swizzle
}  // namespace

// Places are counted in bytes from the machine's start.
bool UsseMachine::look_up(UsseProgram& program, std::size_t number, UsseEights& out) {
    static const UsseMachine measure{};
    const auto place = [&](const auto& member) {
        return static_cast<std::uint32_t>(reinterpret_cast<const std::byte*>(&member) -
                                          reinterpret_cast<const std::byte*>(&measure));
    };
    const UsseInstruction& op = program.instructions[number];
    // Where a word of a register is, if every lane has its own.
    const auto own = [&](const UsseOperand& o, unsigned word) -> std::uint32_t {
        switch (o.bank) {
        case Bank::Temporary: return place(measure.temporary[o.reg + word]);
        case Bank::Primary: return place(measure.primary[o.reg + word]);
        case Bank::Output: return place(measure.output[o.reg + word]);
        case Bank::Internal: return place(measure.internal_[o.reg][word & 3]);
        default: return ~0u;
        }
    };
    const auto same = [&](UsseProgram::Same what, From& f) {
        std::size_t at = 0;
        while (at < program.sames.size() && program.sames[at] != what)
            at++;
        if (at == kSames)
            return false;
        if (at == program.sames.size())
            program.sames.push_back(what);
        f.at = place(measure.same_[at]);
        f.step = 0;
        return true;
    };
    const auto word_of = [&](const UsseOperand& o, unsigned word, From& f) {
        f.at = own(o, word);
        f.step = 4;
        if (f.at != ~0u)
            return true;
        return same(o.bank == Bank::Secondary ? UsseProgram::Same{true, o.reg + word}
                                              : UsseProgram::Same{false, same_word(o, word)},
                    f);
    };
    const auto channel_of = [&](const UsseOperand& o, UsseFormat format, unsigned part, From& f) {
        f = {0, 4, 0, o.absolute ? 0x7FFF'FFFFu : ~0u, o.negate ? 0x8000'0000u : 0};
        if (part >= 4)
            return same({false, std::bit_cast<std::uint32_t>(kFixed[part - 4])}, f);
        if (o.bank == Bank::Internal || format == UsseFormat::F32)
            return word_of(o, part, f);
        f.half = static_cast<std::uint8_t>(1 + part % 2);
        return word_of(o, part / 2, f);
    };
    // Two channels of 16-bit floats, if one register has them both.
    const auto two_of = [&](const UsseOperand& o, unsigned first, unsigned second, From& f) {
        f = {0, 4, UsseEights::kAsTheyAre, o.absolute ? 0x7FFF'7FFFu : ~0u, o.negate ? 0x8000'8000u : 0};
        if (first >= 4 && second >= 4)
            return same({false, to_half(kFixed[first - 4]) | to_half(kFixed[second - 4]) << 16}, f);
        if (first >= 4 || second >= 4 || first / 2 != second / 2 || o.bank == Bank::Internal)
            return false;
        // by the halves that the first and the second one are
        static constexpr UsseEights::Twos kHalves[2][2] = {{UsseEights::kLowTwice, UsseEights::kAsTheyAre},
                                                           {UsseEights::kTurned, UsseEights::kHighTwice}};
        f.half = kHalves[first % 2][second % 2];
        return word_of(o, first / 2, f);
    };

    if (op.operation == Operation::Gather || op.operation == Operation::Scatter)
        return false;
    if (op.operation == Operation::Blend) {
        if (!op.blends_bytes() || op.repeat != 1 || op.target.bank == Bank::Secondary ||
            op.target.bank == Bank::Internal || !word_of(op.source[0], 0, out.from[0]) ||
            !word_of(op.source[1], 0, out.from[1]))
            return false;
        out.kernel = blend_bytes;
        out.kind = UsseEights::Kind::Blend;
        out.of_bytes = true;
        out.computed = out.stored = 1;
        out.sources = 2;
        out.to[0] = {own(op.target, 0), 0, 0};
        out.factors = {op.colour, op.alpha};
        out.meets = {op.colour_meets, op.alpha_meets};
        for (unsigned c = 0; c < 4; c++)
            out.bits |= op.mask >> c & 1 ? 255u << (8 * c) : 0;
        return true;
    }
    if (const UsseEights::Kernel kernel = bitwise_of(op.operation)) {
        if (op.target.bank == Bank::Secondary || op.repeat > out.to.size() || op.from == UsseFormat::U16)
            return false;
        for (unsigned r = 0; r < op.repeat; r++) {
            if (!word_of(op.source[0], r, out.from[3 * r]) ||
                !word_of(op.source[1], op.source[1].bank == Bank::Immediate ? 0 : r, out.from[3 * r + 1]))
                return false;
            out.from[3 * r + 1].flip = op.source[1].negate ? ~0u : 0;
            out.to[out.stored++] = {own(op.target, r), 0, 0};
        }
        out.computed = out.stored;
        out.sources = 2;
        out.kernel = kernel;
        out.kind = UsseEights::Kind::Bits;
        out.of = op.operation;
        return true;
    }
    if (!is_float(op.from) || op.target.bank == Bank::Secondary)
        return false;
    const bool packs = op.operation == Operation::Pack;
    const bool dot = op.operation == Operation::Dot;
    const bool one = dot || (op.single && !packs);
    if (op.operation == Operation::Choose)
        return false;
    const auto done_as = [&] {
        if (packs)
            return Operation::Move;
        return op.moves_halves() ? Operation::Choose : op.operation;
    };
    const Operation operation = done_as();
    const Kernels kernels = kernels_of(operation, op.from == UsseFormat::F32);
    const unsigned sources = sources_of(operation);
    const bool to_bytes = packs && op.to == UsseFormat::U8 && op.target.bank != Bank::Internal;
    if (!kernels.each || (!to_bytes && !is_float(op.to)))
        return false;
    // Both of a pair are put apart until both have read.
    const bool first = !packs && op.with_next;
    const bool second = !packs && number && program.instructions[number - 1].with_next;
    out.sources = static_cast<std::uint8_t>(sources);
    out.of = operation;
    out.chip = op.from == UsseFormat::F32 && operation != Operation::Min && operation != Operation::Max &&
               operation != Operation::Move && operation != Operation::Choose;
    if (to_bytes) {
        out.of_bytes = true;
        out.scale = op.normalize ? 255.0f : 1.0f;
        for (unsigned c = 0; c < 4; c++)
            out.bits |= op.mask >> c & 1 ? 255u << (8 * c) : 0;
        out.to[0].at = own(op.target, 0);
    }

    const auto twos = [&] {
        if (op.from != UsseFormat::F16 || one || first || second ||
            (!to_bytes && (op.to != UsseFormat::F16 || !kernels.twos || op.target.bank == Bank::Internal)))
            return false;
        for (unsigned p = 0; p < 2; p++) {
            const unsigned written = op.mask >> (2 * p) & 3;
            if (!written && !to_bytes)
                continue;
            for (unsigned n = 0; n < sources; n++) {
                unsigned a = op.source[n].swizzle[2 * p];
                unsigned b = op.source[n].swizzle[2 * p + 1];
                if (written != 3) {  // only one of them counts
                    const unsigned counted = written == 1 ? a : b;
                    a = b = written ? counted : 4;
                }
                if (!two_of(op.source[n], a, b, out.from[3 * out.computed + n]))
                    return false;
            }
            out.computed++;
            if (!to_bytes)
                out.to[out.stored++] = {own(op.target, p), static_cast<std::uint8_t>(written), 0};
        }
        out.kernel = to_bytes ? bytes_twos : kernels.twos;
        out.kind = to_bytes ? UsseEights::Kind::BytesTwos : UsseEights::Kind::Twos;
        if (to_bytes)
            out.stored = 1;
        return true;
    };
    if (twos())
        return true;
    out.computed = out.stored = 0;
    out.kernel = to_bytes ? bytes : kernels.each;
    out.kind = to_bytes ? UsseEights::Kind::Bytes : UsseEights::Kind::Each;

    std::uint8_t result_of[4] = {};
    const auto computes = [&](unsigned c) {
        if (dot)
            return c < op.channels;
        return one ? c == 0 : (op.mask >> c & 1) != 0;
    };
    for (unsigned c = 0; c < 4; c++) {
        if (!computes(c))
            continue;
        for (unsigned n = 0; n < sources; n++) {
            const bool two = packs && op.two_sources();
            const unsigned part = op.source[n].swizzle[c];
            if (two && part > 3)
                return false;
            if (!channel_of(op.source[two ? part >> 1 : n], op.from, two ? part & 1 : part,
                            out.from[3 * out.computed + n]))
                return false;
        }
        if (to_bytes)
            out.to[out.computed].half = static_cast<std::uint8_t>(8 * c);
        result_of[c] = out.computed++;
    }
    if (to_bytes) {
        out.stored = 1;
        return true;
    }
    out.apart = first || second;
    for (unsigned c = 0; c < 4; c++) {
        if (!(op.mask >> c & 1))
            continue;
        const std::uint8_t result = one ? std::uint8_t{0} : result_of[c];
        if (out.apart)
            out.to[out.stored++] = {place((first ? measure.held_ : measure.result_)[c]), 0, result};
    }
    std::uint8_t& stored = out.apart ? out.stored_later : out.stored;
    for (unsigned c = 0; c < 4; c++) {
        if (!(op.mask >> c & 1))
            continue;
        const std::uint8_t result = one ? std::uint8_t{0} : result_of[c];
        To& to = (out.apart ? out.later : out.to)[stored++];
        if (op.target.bank == Bank::Internal || op.to == UsseFormat::F32) {
            to = {own(op.target, c), 0, result};
        } else if (c % 2 == 0 && !one && (op.mask >> c & 2)) {
            to = {own(op.target, c++ / 2), 3, result};
        } else {
            to = {own(op.target, c / 2), static_cast<std::uint8_t>(1 + c % 2), result};
        }
    }
    return true;
}

namespace {
// Whether all of a register is written, whatever it was before
bool all_of(const UsseEights& op, const To& to) { return op.of_bytes ? op.bits == ~0u : to.half == 0 || to.half == 3; }

template <typename Work>
void each_source(auto& op, const Work& work) {
    for (unsigned k = 0; k < op.computed; k++) {
        for (unsigned n = 0; n < op.sources; n++)
            work(op.from[3 * k + n]);
    }
}
}  // namespace

void UsseMachine::settle(UsseProgram& program, const Uniforms& uniforms) {
    if (!program.direct)
        return;
    const FlushDenormals flush;
    auto* const start = reinterpret_cast<std::byte*>(this);
    const auto place = [&](unsigned same) {
        return static_cast<std::uint32_t>(reinterpret_cast<std::byte*>(&same_[same]) - start);
    };
    std::vector<UsseProgram::Same> sames = program.sames;
    for (std::size_t n = 0; n < sames.size(); n++) {
        if (sames[n].is_register)
            sames[n] = {false, uniforms[sames[n].value]};
        same_[n].fill(sames[n].value);
    }
    // Registers that have one value for all lanes by now, and which of `sames` that is
    struct Known {
        std::uint32_t at;
        unsigned same;
    };
    std::vector<Known> known;
    const auto find = [&](std::uint32_t at) {
        return std::ranges::find_if(known, [&](const Known& k) { return k.at == at; });
    };
    std::vector<UsseEights> steps;
    const auto put_back = [&](std::vector<Known>::iterator it) {  // into its register, for all lanes
        UsseEights step{};
        step.kernel = bitwise<Operation::Or>;
        step.kind = UsseEights::Kind::Bits;
        step.of = Operation::Or;
        step.computed = step.stored = 1;
        step.sources = 2;
        step.from[0] = step.from[1] = {place(it->same), 0};
        step.to[0] = {it->at};
        steps.push_back(step);
    };
    for (UsseEights step : program.steps) {
        bool same = true;
        each_source(step, [&](From& f) {
            if (const auto it = f.step ? find(f.at) : known.end(); it != known.end()) {
                f.at = place(it->same);
                f.step = 0;
            }
            same &= f.step == 0;
        });
        for (unsigned k = 0; k < step.stored; k++)
            same &= all_of(step, step.to[k]) || find(step.to[k].at) != known.end();
        if (same) {
            step.kernel(start, step, nullptr, 8);
            for (unsigned k = 0; k < step.stored; k++) {
                const UsseProgram::Same value{false, *reinterpret_cast<const std::uint32_t*>(start + step.to[k].at)};
                const auto at = static_cast<std::size_t>(std::ranges::find(sames, value) - sames.begin());
                if (at == kSames)
                    return;  // no room: the program stays as it is
                if (at == sames.size()) {
                    sames.push_back(value);
                    same_[at].fill(value.value);
                }
                if (const auto it = find(step.to[k].at); it != known.end()) {
                    it->same = static_cast<unsigned>(at);
                } else {
                    known.push_back({step.to[k].at, static_cast<unsigned>(at)});
                }
            }
            continue;
        }
        for (unsigned k = 0; k < step.stored; k++) {
            if (const auto it = find(step.to[k].at); it != known.end()) {
                if (!all_of(step, step.to[k]))
                    put_back(it);
                known.erase(it);
            }
        }
        steps.push_back(step);
    }
    program.results = {};
    program.sames = std::move(sames);
    program.steps = std::move(steps);
    for (unsigned o = 0; o < 2; o++) {
        if (const auto it = find(static_cast<std::uint32_t>(reinterpret_cast<std::byte*>(&output[o]) - start));
            it != known.end()) {
            program.results[o].same = true;
            program.results[o].value = program.sames[it->same].value;
        }
    }
    find_results(program, true);
    program.runs = std::make_shared<UsseRuns>();  // it is another one by now
}
#else
bool UsseMachine::look_up(UsseProgram&, std::size_t, UsseEights&) { return false; }
void UsseMachine::settle(UsseProgram&, const Uniforms&) {}
#endif

// Where the first two output registers are when the steps are done, and whether they depend on
// what they were before. leaves_out: a last step that only copies may go.
void UsseMachine::find_results(UsseProgram& program, [[maybe_unused]] bool leaves_out) {
    static const UsseMachine measure{};
    const auto place = [&](const auto& member) {
        return static_cast<std::uint32_t>(reinterpret_cast<const std::byte*>(&member) -
                                          reinterpret_cast<const std::byte*>(&measure));
    };
    for (unsigned o = 0; o < 2; o++) {
        UsseProgram::Result& result = program.results[o];
        const std::uint32_t own = place(measure.output[o]);
        result.at = own;
#if VITAEMU_EIGHTS
        if (!program.direct)
            continue;
        std::vector<UsseEights>& steps = program.steps;
        std::size_t last = steps.size();  // that writes it
        bool touched = false;
        for (std::size_t n = 0; n < steps.size(); n++) {
            bool reads = false;
            bool writes = false;
            bool whole = false;
            each_source(steps[n], [&](const From& f) { reads |= f.step && f.at == own; });
            for (unsigned k = 0; k < steps[n].stored; k++) {
                if (steps[n].to[k].at == own) {
                    writes = true;
                    whole = all_of(steps[n], steps[n].to[k]);
                }
            }
            if (!touched && (reads || writes)) {
                touched = true;
                result.needs_there = reads || !whole;
            }
            if (writes)
                last = n;
        }
        if (!touched)
            result.needs_there = false;
        if (result.same)
            continue;
        if (last == steps.size()) {
            result.untouched = true;
            continue;
        }
        // If that is only a copy of another register, which stays as it is, that one will do.
        const UsseEights& copy = steps[last];
        const From& a = copy.from[0];
        const From& b = copy.from[1];
        bool stays = leaves_out && copy.stored == 1 && a.step && a.at != own;
        if (copy.kernel == bitwise<Operation::Or>) {
            stays &=
                !b.step && !b.flip &&
                program.sames[(b.at - place(measure.same_)) / sizeof measure.same_[0]] == UsseProgram::Same{false, 0};
        } else {
            stays &= (copy.kernel == arithmetic<Operation::Move, false> ||
                      copy.kernel == arithmetic<Operation::Choose, false>) &&
                     copy.to[0].half == 0 && !a.half && a.keep == ~0u && !a.flip;
        }
        for (std::size_t n = last + 1; stays && n < steps.size(); n++) {
            each_source(steps[n], [&](const From& f) { stays &= !(f.step && f.at == own); });
            for (unsigned k = 0; k < steps[n].stored; k++)
                stays &= steps[n].to[k].at != a.at;
        }
        if (stays) {
            result.at = a.at;
            steps.erase(steps.begin() + static_cast<std::ptrdiff_t>(last));
        }
#endif
    }
}

void UsseMachine::prepare(UsseProgram& program) {
    program.internals = false;
    bool changes = false;  // what is the same for all lanes: then it is not looked up before
    for (const UsseInstruction& op : program.instructions) {
        program.internals |= op.target.bank == UsseOperand::Bank::Internal;
        for (const UsseOperand& o : op.source)
            program.internals |= o.bank == UsseOperand::Bank::Internal;
        changes |= op.target.bank == UsseOperand::Bank::Secondary;
    }
    program.eights.clear();
    program.steps.clear();
    program.sames.clear();
    program.results = {};
    program.direct = false;
    if (!changes) {  // on a PC that cannot run them they still tell what the program does
        program.eights.resize(program.instructions.size());
        program.direct = !program.splits;
        for (std::size_t n = 0; n < program.instructions.size(); n++) {
            if (!look_up(program, n, program.eights[n]))
                program.eights[n] = {};
            program.direct &= program.eights[n].kernel && !program.eights[n].apart;
        }
        if (program.direct)
            program.steps = program.eights;
    }
    find_results(program, false);
    if (!eights()) {
        program.eights.clear();
        program.steps.clear();
        program.sames.clear();
        program.direct = false;
        for (UsseProgram::Result& result : program.results)
            result = {.at = result.at, .needs_there = result.needs_there};
    }
    program.runs = program.eights.empty() ? nullptr : std::make_shared<UsseRuns>();
}

}  // namespace vitaemu
