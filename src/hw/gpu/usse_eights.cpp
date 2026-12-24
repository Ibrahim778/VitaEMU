// The commonest instructions for eight lanes at a time, from the registers to the registers,
// with the operands looked up when the program is read. They give what UsseMachine::compute,
// pack, blend and store give, bit for bit; what is not taken here is left to those.
#include <bit>
#include <cstddef>

#include "hw/gpu/lanes.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

#if VITAEMU_EIGHTS
namespace {
using Operation = UsseInstruction::Operation;
using Bank = UsseOperand::Bank;
using From = UsseEights::From;
using To = UsseEights::To;

VITAEMU_AVX2 inline __m256i words_of(const std::byte* machine, const From& from, std::size_t lane) {
    return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(machine + from.at + lane * from.step));
}

VITAEMU_AVX2 inline __m256 fetch(const std::byte* machine, const From& from, std::size_t lane) {
    __m256i words = words_of(machine, from, lane);
    __m256 value;
    if (from.half) {
        const __m256i low = _mm256_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m256i high = _mm256_setr_epi8(2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, 2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1);
        words = _mm256_permute4x64_epi64(_mm256_shuffle_epi8(words, from.half == 1 ? low : high), 0x08);
        value = _mm256_cvtph_ps(_mm256_castsi256_si128(words));
    } else {
        value = _mm256_castsi256_ps(words);
    }
    return _mm256_xor_ps(_mm256_and_ps(value, _mm256_castsi256_ps(_mm256_set1_epi32(static_cast<int>(from.keep)))),
                         _mm256_castsi256_ps(_mm256_set1_epi32(static_cast<int>(from.flip))));
}

VITAEMU_AVX2 inline void put(std::uint32_t* to, __m256i words, const std::uint32_t* active, std::size_t lane) {
    auto* const at = reinterpret_cast<__m256i*>(to + lane);
    if (active)
        words = _mm256_blendv_epi8(_mm256_loadu_si256(at), words, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(active + lane)));
    _mm256_storeu_si256(at, words);
}

template <Operation kOf>
VITAEMU_AVX2 inline __m256 work(const std::byte* machine, const From* from, std::size_t lane) {
    const __m256 a = fetch(machine, from[0], lane);
    if constexpr (kOf == Operation::Mad)
        return _mm256_add_ps(_mm256_mul_ps(a, fetch(machine, from[1], lane)), fetch(machine, from[2], lane));
    else if constexpr (kOf == Operation::Mul)
        return _mm256_mul_ps(a, fetch(machine, from[1], lane));
    else if constexpr (kOf == Operation::Add)
        return _mm256_add_ps(a, fetch(machine, from[1], lane));
    else if constexpr (kOf == Operation::Fraction)
        return _mm256_sub_ps(a, _mm256_floor_ps(fetch(machine, from[1], lane)));
    else if constexpr (kOf == Operation::Min)
        return _mm256_min_ps(a, fetch(machine, from[1], lane));
    else if constexpr (kOf == Operation::Max)
        return _mm256_max_ps(a, fetch(machine, from[1], lane));
    else if constexpr (kOf == Operation::Reciprocal)
        return _mm256_div_ps(_mm256_set1_ps(1.0f), a);
    else if constexpr (kOf == Operation::ReciprocalRoot)
        return _mm256_div_ps(_mm256_set1_ps(1.0f), _mm256_sqrt_ps(a));
    else
        return a;
}

VITAEMU_AVX2 inline __m256i halves(__m256 value) { return _mm256_cvtepu16_epi32(_mm256_cvtps_ph(value, 0)); }

template <Operation kOf>
VITAEMU_AVX2 void arithmetic(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    const From* const from = op.from.data();
    for (std::size_t lane = 0; lane < lanes; lane += 8) {
        __m256 result[4];
        if constexpr (kOf == Operation::Dot) {
            __m256 sum = _mm256_setzero_ps();
            for (unsigned c = 0; c < op.computed; c++)
                sum = _mm256_add_ps(sum, _mm256_mul_ps(fetch(machine, from[3 * c], lane), fetch(machine, from[3 * c + 1], lane)));
            result[0] = sum;
        } else {
            for (unsigned c = 0; c < op.computed; c++)
                result[c] = work<kOf>(machine, from + 3 * c, lane);
        }
        for (unsigned n = 0; n < op.stored; n++) {
            const To& to = op.to[n];
            auto* const at = reinterpret_cast<std::uint32_t*>(machine + to.at);
            const __m256 value = result[to.channel];
            const auto there = [&]() VITAEMU_AVX2 { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(at + lane)); };
            switch (to.half) {
            case 0:
                put(at, _mm256_castps_si256(value), active, lane);
                break;
            case 1:
                put(at, _mm256_blend_epi16(there(), halves(value), 0x55), active, lane);
                break;
            case 2:
                put(at, _mm256_blend_epi16(there(), _mm256_slli_epi32(halves(value), 16), 0xAA), active, lane);
                break;
            default:
                put(at, _mm256_or_si256(halves(value), _mm256_slli_epi32(halves(result[to.channel + 1]), 16)), active, lane);
                break;
            }
        }
    }
    _mm256_zeroupper();
}

// Floats to bytes, of which there is one for each channel that is computed.
VITAEMU_AVX2 void bytes(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    const __m256 scale = _mm256_set1_ps(op.scale), most = _mm256_set1_ps(255.0f), half = _mm256_set1_ps(0.5f);
    const __m256i written = _mm256_set1_epi32(static_cast<int>(op.bits));
    auto* const at = reinterpret_cast<std::uint32_t*>(machine + op.to[0].at);
    for (std::size_t lane = 0; lane < lanes; lane += 8) {
        __m256i out = _mm256_setzero_si256();
        for (unsigned c = 0; c < op.computed; c++) {
            const __m256 value = _mm256_mul_ps(fetch(machine, op.from[3 * c], lane), scale);
            const __m256 held = _mm256_min_ps(_mm256_max_ps(value, _mm256_setzero_ps()), most);
            out = _mm256_or_si256(out, _mm256_sll_epi32(_mm256_cvttps_epi32(_mm256_add_ps(held, half)), _mm_cvtsi32_si128(op.to[c].half)));
        }
        if (op.bits != ~0u)
            out = _mm256_or_si256(out, _mm256_andnot_si256(written, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(at + lane))));
        put(at, out, active, lane);
    }
    _mm256_zeroupper();
}

using Factor = UsseInstruction::Factor;
VITAEMU_AVX2 inline __m256i factor(const Factor& f, __m256i a, __m256i b, __m256i first, __m256i second) {
    const __m256i low = _mm256_set1_epi32(255);
    const __m256i of = f.of == Factor::Of::FirstColour    ? a
                       : f.of == Factor::Of::SecondColour ? b
                       : f.of == Factor::Of::FirstAlpha   ? _mm256_srli_epi32(first, 24)
                       : f.of == Factor::Of::SecondAlpha  ? _mm256_srli_epi32(second, 24)
                                                          : _mm256_setzero_si256();
    return f.inverted ? _mm256_xor_si256(of, low) : of;
}

VITAEMU_AVX2 void blend_bytes(std::byte* machine, const UsseEights& op, const std::uint32_t* active, unsigned lanes) {
    const __m256i low = _mm256_set1_epi32(255), rounding = _mm256_set1_epi32(127), written = _mm256_set1_epi32(static_cast<int>(op.bits));
    auto* const at = reinterpret_cast<std::uint32_t*>(machine + op.to[0].at);
    for (std::size_t lane = 0; lane < lanes; lane += 8) {
        const __m256i first = words_of(machine, op.from[0], lane), second = words_of(machine, op.from[1], lane);
        __m256i out = _mm256_setzero_si256();
        for (unsigned c = 0; c < 4; c++) {
            const unsigned part = c == 3;
            if (!(op.bits >> (8 * c) & 1))
                continue;
            const __m128i shift = _mm_cvtsi32_si128(static_cast<int>(8 * c));
            const __m256i a = _mm256_and_si256(_mm256_srl_epi32(first, shift), low), b = _mm256_and_si256(_mm256_srl_epi32(second, shift), low);
            const unsigned how = op.meets[part];
            __m256i v;
            if (how > 1) {
                v = how == 2 ? _mm256_min_epi16(a, b) : _mm256_max_epi16(a, b);
            } else {
                const __m256i fa = factor(op.factors[part][0], a, b, first, second);
                __m256i fb = factor(op.factors[part][1], a, b, first, second);
                if (how)
                    fb = _mm256_sub_epi16(_mm256_setzero_si256(), fb);
                // The sum of both products; a half more, so that the division is right for all there can be
                const __m256i sum = _mm256_madd_epi16(_mm256_or_si256(a, _mm256_slli_epi32(b, 16)),
                                                      _mm256_or_si256(_mm256_and_si256(fa, _mm256_set1_epi32(0xFFFF)), _mm256_slli_epi32(fb, 16)));
                const __m256 more = _mm256_add_ps(_mm256_cvtepi32_ps(_mm256_add_epi32(sum, rounding)), _mm256_set1_ps(0.5f));
                v = _mm256_cvttps_epi32(_mm256_mul_ps(more, _mm256_set1_ps(1.0f / 255.0f)));
                v = _mm256_min_epi16(_mm256_andnot_si256(_mm256_srai_epi32(v, 31), v), low);
            }
            out = _mm256_or_si256(out, _mm256_sll_epi32(v, shift));
        }
        if (op.bits != ~0u)
            out = _mm256_or_si256(out, _mm256_andnot_si256(written, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(at + lane))));
        put(at, out, active, lane);
    }
    _mm256_zeroupper();
}

UsseEights::Kernel kernel_of(Operation operation, unsigned& sources) {
    sources = 2;
    switch (operation) {
    case Operation::Mul:
        return arithmetic<Operation::Mul>;
    case Operation::Add:
        return arithmetic<Operation::Add>;
    case Operation::Fraction:
        return arithmetic<Operation::Fraction>;
    case Operation::Min:
        return arithmetic<Operation::Min>;
    case Operation::Max:
        return arithmetic<Operation::Max>;
    case Operation::Dot:
        return arithmetic<Operation::Dot>;
    case Operation::Mad:
        sources = 3;
        return arithmetic<Operation::Mad>;
    default:
        break;
    }
    sources = 1;
    switch (operation) {
    case Operation::Move:
        return arithmetic<Operation::Move>;
    case Operation::Reciprocal:
        return arithmetic<Operation::Reciprocal>;
    case Operation::ReciprocalRoot:
        return arithmetic<Operation::ReciprocalRoot>;
    default:
        return nullptr;
    }
}
bool is_float(UsseFormat format) { return format == UsseFormat::F32 || format == UsseFormat::F16; }
}  // namespace

// Places are counted in bytes from the machine's start.
bool UsseMachine::look_up(UsseProgram& program, std::size_t number, UsseEights& out) {
    static const UsseMachine measure{};
    const auto place = [&](const auto& member) {
        return static_cast<std::uint32_t>(reinterpret_cast<const std::byte*>(&member) - reinterpret_cast<const std::byte*>(&measure));
    };
    const UsseInstruction& op = program.instructions[number];
    // Where a word of a register is, if every lane has its own.
    const auto own = [&](const UsseOperand& o, unsigned word) -> std::uint32_t {
        switch (o.bank) {
        case Bank::Temporary:
            return place(measure.temporary[o.reg + word]);
        case Bank::Primary:
            return place(measure.primary[o.reg + word]);
        case Bank::Output:
            return place(measure.output[o.reg + word]);
        case Bank::Internal:
            return place(measure.internal_[o.reg][word & 3]);
        default:
            return ~0u;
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
        return same(o.bank == Bank::Secondary ? UsseProgram::Same{true, o.reg + word} : UsseProgram::Same{false, same_word(o, word)}, f);
    };
    const auto channel_of = [&](const UsseOperand& o, UsseFormat format, unsigned part, From& f) {
        f = {0, 4, 0, o.absolute ? 0x7FFF'FFFFu : ~0u, o.negate ? 0x8000'0000u : 0};
        if (part >= 4) {
            static constexpr float kFixed[4] = {0.0f, 1.0f, 2.0f, 0.5f};
            return same({false, std::bit_cast<std::uint32_t>(kFixed[part - 4])}, f);
        }
        if (o.bank == Bank::Internal || format == UsseFormat::F32)
            return word_of(o, part, f);
        f.half = static_cast<std::uint8_t>(1 + part % 2);
        return word_of(o, part / 2, f);
    };

    if (op.operation == Operation::Blend) {
        if (op.repeat != 1 || op.target.bank == Bank::Secondary || op.target.bank == Bank::Internal || !word_of(op.source[0], 0, out.from[0]) ||
            !word_of(op.source[1], 0, out.from[1]))
            return false;
        out.kernel = blend_bytes;
        out.to[0] = {own(op.target, 0), 0, 0};
        out.factors = {op.colour, op.alpha};
        out.meets = {op.colour_meets, op.alpha_meets};
        for (unsigned c = 0; c < 4; c++)
            out.bits |= op.mask >> c & 1 ? 255u << (8 * c) : 0;
        return true;
    }
    if (!is_float(op.from) || op.target.bank == Bank::Secondary)
        return false;
    const bool packs = op.operation == Operation::Pack;
    unsigned sources = 0;
    out.kernel = kernel_of(packs ? Operation::Move : op.operation, sources);
    if (packs && op.to == UsseFormat::U8 && op.target.bank != Bank::Internal)
        out.kernel = bytes;
    else if (!out.kernel || !is_float(op.to))
        return false;

    const bool dot = op.operation == Operation::Dot, one = dot || (op.single && !packs);
    std::uint8_t result_of[4] = {};
    for (unsigned c = 0; c < 4; c++) {
        if (dot ? c >= op.channels : one ? c != 0 : !(op.mask >> c & 1))
            continue;
        for (unsigned n = 0; n < sources; n++) {
            const bool two = packs && op.two_sources();
            const unsigned part = op.source[n].swizzle[c];
            if (two && part > 3)
                return false;
            if (!channel_of(op.source[two ? part >> 1 : n], op.from, two ? part & 1 : part, out.from[3 * out.computed + n]))
                return false;
        }
        result_of[c] = out.computed++;
    }
    if (out.kernel == bytes) {
        out.scale = op.normalize ? 255.0f : 1.0f;
        for (unsigned c = 0; c < 4; c++)
            if (op.mask >> c & 1) {
                out.bits |= 255u << (8 * c);
                out.to[result_of[c]].half = static_cast<std::uint8_t>(8 * c);
            }
        out.to[0].at = own(op.target, 0);
        return true;
    }
    // Both of a pair are put apart until both have read.
    const bool first = !packs && op.with_next, second = !packs && number && program.instructions[number - 1].with_next;
    out.apart = first || second;
    for (unsigned c = 0; c < 4; c++) {
        if (!(op.mask >> c & 1))
            continue;
        const std::uint8_t result = one ? std::uint8_t{0} : result_of[c];
        To& to = out.to[out.stored++];
        if (out.apart)
            to = {place((first ? measure.held_ : measure.result_)[c]), 0, result};
        else if (op.target.bank == Bank::Internal || op.to == UsseFormat::F32)
            to = {own(op.target, c), 0, result};
        else if (c % 2 == 0 && !one && (op.mask >> c & 2))
            to = {own(op.target, c++ / 2), 3, result};
        else
            to = {own(op.target, c / 2), static_cast<std::uint8_t>(1 + c % 2), result};
    }
    return true;
}
#else
bool UsseMachine::look_up(UsseProgram&, std::size_t, UsseEights&) { return false; }
#endif

void UsseMachine::prepare(UsseProgram& program) {
    program.internals = false;
    bool changes = false;  // what is the same for all lanes: then it is not looked up before
    for (const UsseInstruction& op : program.instructions) {
        program.internals |= op.target.bank == UsseOperand::Bank::Internal;
        for (const UsseOperand& o : op.source)
            program.internals |= o.bank == UsseOperand::Bank::Internal;
        changes |= op.target.bank == UsseOperand::Bank::Secondary;
    }
    if (!kEights || changes)
        return;
    program.eights.resize(program.instructions.size());
    for (std::size_t n = 0; n < program.instructions.size(); n++)
        if (!look_up(program, n, program.eights[n]))
            program.eights[n] = {};
}

}  // namespace vitaemu
