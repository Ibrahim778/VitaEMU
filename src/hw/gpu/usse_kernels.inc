// Included by usse_eights.cpp, which does what is here for eight lanes from `lane` on, and by
// eight_recorder.cpp, which notes it down (see chip_eights.inc). Before it are: Machine; words_of, the
// words of a source; there_of, those of a register; and put, which writes them for the lanes that take part.

constexpr unsigned sources_of(Operation operation) {
    switch (operation) {
    case Operation::Mad: return 3;
    case Operation::Mul:
    case Operation::Add:
    case Operation::Fraction:
    case Operation::Min:
    case Operation::Max:
    case Operation::Dot: return 2;
    default: return 1;
    }
}

VITAEMU_AVX2 VITAEMU_ALWAYS __m256i all(std::uint32_t v) { return _mm256_set1_epi32(static_cast<int>(v)); }

VITAEMU_AVX2 VITAEMU_ALWAYS __m256 fetch(Machine machine, const From& from, std::size_t lane) {
    __m256i words = words_of(machine, from, lane);
    __m256 value;
    if (from.half) {
        const __m256i low = _mm256_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 4, 5, 8, 9,
                                             12, 13, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m256i high = _mm256_setr_epi8(2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, 2, 3, 6, 7,
                                              10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1);
        words = _mm256_permute4x64_epi64(_mm256_shuffle_epi8(words, from.half == 1 ? low : high), 0x08);
        value = _mm256_cvtph_ps(_mm256_castsi256_si128(words));
    } else {
        value = _mm256_castsi256_ps(words);
    }
    return _mm256_xor_ps(_mm256_and_ps(value, _mm256_castsi256_ps(all(from.keep))),
                         _mm256_castsi256_ps(all(from.flip)));
}

// What the chip makes of 32-bit floats; 16-bit ones are worked out in full (work), and rounded.
template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS __m256 chip_work(__m256 a, __m256 b, __m256 c) {
    if constexpr (kOf == Operation::Mad) {
        return chip::eights::sum(chip::eights::product(a, b), c);
    } else if constexpr (kOf == Operation::Mul) {
        return chip::eights::product(a, b);
    } else if constexpr (kOf == Operation::Add) {
        return chip::eights::sum(a, b);
    } else if constexpr (kOf == Operation::Fraction) {
        return chip::eights::sum(a, _mm256_xor_ps(_mm256_floor_ps(b), _mm256_set1_ps(-0.0f)));
    } else if constexpr (kOf == Operation::Reciprocal) {
        return chip::eights::reciprocal(a);
    } else if constexpr (kOf == Operation::ReciprocalRoot) {
        return chip::eights::reciprocal_root(a);
    } else if constexpr (kOf == Operation::Log2) {
        return chip::eights::log2(a);
    } else {
        return chip::eights::exp2(a);
    }
}

template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS __m256 work(__m256 a, __m256 b, __m256 c) {
    __m256 out;
    if constexpr (kOf == Operation::Mad) {
        out = _mm256_add_ps(_mm256_mul_ps(a, b), c);
    } else if constexpr (kOf == Operation::Mul) {
        out = _mm256_mul_ps(a, b);
    } else if constexpr (kOf == Operation::Add) {
        out = _mm256_add_ps(a, b);
    } else if constexpr (kOf == Operation::Fraction) {
        out = _mm256_sub_ps(a, _mm256_floor_ps(b));
    } else if constexpr (kOf == Operation::Min || kOf == Operation::Max) {
        // Both ways round, as 0 is above -0. If one is not a number it is the other, and b if both are none.
        constexpr bool kLess = kOf == Operation::Min;
        const __m256 ab = kLess ? _mm256_min_ps(a, b) : _mm256_max_ps(a, b);
        const __m256 ba = kLess ? _mm256_min_ps(b, a) : _mm256_max_ps(b, a);  // each gives its second then
        const __m256 one = _mm256_blendv_ps(ba, ab, _mm256_cmp_ps(a, a, _CMP_UNORD_Q));
        out = _mm256_blendv_ps(kLess ? _mm256_or_ps(ab, ba) : _mm256_and_ps(ab, ba), one,
                               _mm256_cmp_ps(a, b, _CMP_UNORD_Q));
    } else if constexpr (kOf == Operation::Reciprocal) {
        out = _mm256_div_ps(_mm256_set1_ps(1.0f), a);
    } else if constexpr (kOf == Operation::ReciprocalRoot) {
        out = _mm256_div_ps(_mm256_set1_ps(1.0f), _mm256_sqrt_ps(a));
    } else if constexpr (kOf == Operation::Log2) {
        out = lanes::log2_eights(a);
    } else if constexpr (kOf == Operation::Exp2) {
        out = lanes::exp2_eights(a);
    } else {
        out = a;
    }
    // What is not a number is always the same one, whatever order the operands were in. These have only passed theirs
    // on.
    if constexpr (kOf == Operation::Min || kOf == Operation::Max || kOf == Operation::Move ||
                  kOf == Operation::Choose) {
        return out;
    } else {
        return _mm256_blendv_ps(out, _mm256_castsi256_ps(all(kNotANumber)), _mm256_cmp_ps(out, out, _CMP_UNORD_Q));
    }
}

// The kernel for Choose is that of a move of 16-bit floats (UsseInstruction::moves_halves).
template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i halves(__m256 value) {
    return _mm256_cvtepu16_epi32(lanes::shader_halves < kOf == Operation::Choose > (value));
}

// Puts what was computed where it belongs.
template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS void store_eight(Machine machine, const To* places, unsigned stored, const __m256* result,
                                             const std::uint32_t* active, std::size_t lane) {
    for (unsigned n = 0; n < stored; n++) {
        const To& to = places[n];
        const __m256 value = result[to.channel];
        switch (to.half) {
        case 0: put(machine, to.at, _mm256_castps_si256(value), active, lane); break;
        case 1:
            put(machine, to.at, _mm256_blend_epi16(there_of(machine, to.at, lane), halves<kOf>(value), 0x55), active,
                lane);
            break;
        case 2:
            put(machine, to.at,
                _mm256_blend_epi16(there_of(machine, to.at, lane), _mm256_slli_epi32(halves<kOf>(value), 16), 0xAA),
                active, lane);
            break;
        default:
            put(machine, to.at,
                _mm256_or_si256(halves<kOf>(value), _mm256_slli_epi32(halves<kOf>(result[to.channel + 1]), 16)), active,
                lane);
            break;
        }
    }
}

template <Operation kOf, bool kChip>
VITAEMU_AVX2 VITAEMU_ALWAYS void arithmetic_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                                  std::size_t lane) {
    const From* const from = op.from.data();
    __m256 result[4];
    if constexpr (kOf == Operation::Dot && kChip) {
        __m256 a[4];
        __m256 b[4];
        for (unsigned c = 0; c < op.computed; c++) {
            a[c] = fetch(machine, from[3 * c], lane);
            b[c] = fetch(machine, from[3 * c + 1], lane);
        }
        result[0] = chip::eights::sum_of_products(a, b, op.computed);
    } else if constexpr (kOf == Operation::Dot) {
        __m256 sum = _mm256_setzero_ps();
        for (unsigned c = 0; c < op.computed; c++) {
            sum = _mm256_add_ps(
                sum, _mm256_mul_ps(fetch(machine, from[3 * c], lane), fetch(machine, from[3 * c + 1], lane)));
        }
        result[0] = work<Operation::Add>(sum, _mm256_set1_ps(-0.0f), sum);
    } else {
        for (unsigned c = 0; c < op.computed; c++) {
            const __m256 a = fetch(machine, from[3 * c], lane);
            const __m256 b = sources_of(kOf) > 1 ? fetch(machine, from[3 * c + 1], lane) : a;
            const __m256 d = sources_of(kOf) > 2 ? fetch(machine, from[3 * c + 2], lane) : a;
            if constexpr (kChip) {
                result[c] = chip_work<kOf>(a, b, d);
            } else {
                result[c] = work<kOf>(a, b, d);
            }
        }
    }
    store_eight<kOf>(machine, op.to.data(), op.stored, result, active, lane);
}

// Two 16-bit floats that lie in one register, for eight lanes: from.half says which of them is
// which, and keep and flip are for both.
struct Two {
    __m256 first, second;  // lanes 0 to 3, lanes 4 to 7
};
VITAEMU_AVX2 VITAEMU_ALWAYS Two fetch_two(Machine machine, const From& from, std::size_t lane) {
    __m256i words = words_of(machine, from, lane);
    if (from.half == UsseEights::kLowTwice) {
        words = _mm256_blend_epi16(words, _mm256_slli_epi32(words, 16), 0xAA);
    } else if (from.half == UsseEights::kHighTwice) {
        words = _mm256_blend_epi16(words, _mm256_srli_epi32(words, 16), 0x55);
    } else if (from.half == UsseEights::kTurned) {
        words = _mm256_or_si256(_mm256_srli_epi32(words, 16), _mm256_slli_epi32(words, 16));
    }
    words = _mm256_xor_si256(_mm256_and_si256(words, all(from.keep)), all(from.flip));
    return {_mm256_cvtph_ps(_mm256_castsi256_si128(words)), _mm256_cvtph_ps(_mm256_extracti128_si256(words, 1))};
}

template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS void twos_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                            std::size_t lane) {
    const From* const from = op.from.data();
    __m256i result[2];
    for (unsigned p = 0; p < op.computed; p++) {
        const Two a = fetch_two(machine, from[3 * p], lane);
        const Two b = sources_of(kOf) > 1 ? fetch_two(machine, from[3 * p + 1], lane) : a;
        const Two c = sources_of(kOf) > 2 ? fetch_two(machine, from[3 * p + 2], lane) : a;
        constexpr bool kMoves = kOf == Operation::Choose;
        result[p] = _mm256_inserti128_si256(
            _mm256_castsi128_si256(lanes::shader_halves<kMoves>(work<kOf>(a.first, b.first, c.first))),
            lanes::shader_halves<kMoves>(work<kOf>(a.second, b.second, c.second)), 1);
    }
    for (unsigned p = 0; p < op.stored; p++) {
        __m256i words = result[p];
        if (op.to[p].half == 1) {
            words = _mm256_blend_epi16(there_of(machine, op.to[p].at, lane), words, 0x55);
        } else if (op.to[p].half != 3) {
            words = _mm256_blend_epi16(there_of(machine, op.to[p].at, lane), words, 0xAA);
        }
        put(machine, op.to[p].at, words, active, lane);
    }
}

// The nearest, the even one of two; 0 for what is not a number
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i byte_of(__m256 value, __m256 scale) {
    return _mm256_cvtps_epi32(
        _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(value, scale), _mm256_setzero_ps()), _mm256_set1_ps(255.0f)));
}

VITAEMU_AVX2 VITAEMU_ALWAYS void put_bytes(Machine machine, __m256i out, const UsseEights& op,
                                           const std::uint32_t* active, std::size_t lane) {
    if (op.bits != ~0u)
        out = _mm256_blendv_epi8(there_of(machine, op.to[0].at, lane), out, all(op.bits));
    put(machine, op.to[0].at, out, active, lane);
}

// Floats to bytes, of which there is one for each channel that is computed.
VITAEMU_AVX2 VITAEMU_ALWAYS void bytes_eight(Machine machine, const UsseEights& op, __m256 scale,
                                             const std::uint32_t* active, std::size_t lane) {
    __m256i out = _mm256_setzero_si256();
    for (unsigned c = 0; c < op.computed; c++) {
        out = _mm256_or_si256(out, _mm256_sll_epi32(byte_of(fetch(machine, op.from[3 * c], lane), scale),
                                                    _mm_cvtsi32_si128(op.to[c].half)));
    }
    put_bytes(machine, out, op, active, lane);
}

// The same from 16-bit floats in two registers, two in each.
VITAEMU_AVX2 VITAEMU_ALWAYS void bytes_twos_eight(Machine machine, const UsseEights& op, __m256 scale,
                                                  const std::uint32_t* active, std::size_t lane) {
    const __m256i order = _mm256_setr_epi8(0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15, 0, 1, 4, 5, 2, 3, 6, 7,
                                           8, 9, 12, 13, 10, 11, 14, 15);
    const Two a = fetch_two(machine, op.from[0], lane);
    const Two b = fetch_two(machine, op.from[3], lane);
    const __m256i first = _mm256_packus_epi32(byte_of(a.first, scale), byte_of(b.first, scale));
    const __m256i second = _mm256_packus_epi32(byte_of(a.second, scale), byte_of(b.second, scale));
    // Now lanes 0, 1, 4, 5 and 2, 3, 6, 7
    put_bytes(machine, _mm256_permute4x64_epi64(_mm256_shuffle_epi8(_mm256_packus_epi16(first, second), order), 0xD8),
              op, active, lane);
}

VITAEMU_AVX2 VITAEMU_ALWAYS __m256i combined(Operation of, __m256i a, __m256i b) {
    // A shift by 32 or more leaves nothing, or the sign: just as these instructions have it.
    switch (of) {
    case Operation::And: return _mm256_and_si256(a, b);
    case Operation::Or: return _mm256_or_si256(a, b);
    case Operation::Xor: return _mm256_xor_si256(a, b);
    case Operation::ShiftLeft: return _mm256_sllv_epi32(a, b);
    case Operation::RotateLeft: {
        const __m256i by = _mm256_and_si256(b, all(31));
        return _mm256_or_si256(_mm256_sllv_epi32(a, by), _mm256_srlv_epi32(a, _mm256_sub_epi32(all(32), by)));
    }
    case Operation::ShiftRight: return _mm256_srlv_epi32(a, b);
    default: return _mm256_srav_epi32(a, b);
    }
}
template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS void bitwise_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                               std::size_t lane) {
    for (unsigned r = 0; r < op.stored; r++) {
        const __m256i a = words_of(machine, op.from[3 * r], lane);
        const __m256i b = _mm256_xor_si256(words_of(machine, op.from[3 * r + 1], lane), all(op.from[3 * r + 1].flip));
        put(machine, op.to[r].at, combined(kOf, a, b), active, lane);
    }
}

using Factor = UsseInstruction::Factor;
// A factor of all four bytes of eight lanes; the alphas are there already, in each byte of a lane.
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i factor(const Factor& f, __m256i a, __m256i b, __m256i first_alpha,
                                           __m256i second_alpha) {
    const auto as_it_is = [&]() VITAEMU_AVX2 {
        switch (f.of) {
        case Factor::Of::FirstColour: return a;
        case Factor::Of::SecondColour: return b;
        case Factor::Of::FirstAlpha: return first_alpha;
        case Factor::Of::SecondAlpha: return second_alpha;
        default: return _mm256_setzero_si256();
        }
    };
    const __m256i of = as_it_is();
    return f.inverted ? _mm256_xor_si256(of, _mm256_set1_epi8(-1)) : of;
}

// What is the same for all lanes: all ones for the 16-bit factors that are taken away, and for the
// bytes of which one is picked.
struct Meets {
    __m256i less, picked;
};
VITAEMU_AVX2 VITAEMU_ALWAYS Meets meets_of(const UsseEights& op) {
    return {_mm256_blend_epi16(_mm256_set1_epi16(op.meets[0] == 1 ? -1 : 0),
                               _mm256_set1_epi16(op.meets[1] == 1 ? -1 : 0), 0x88),
            _mm256_blendv_epi8(all(op.meets[0] > 1 ? ~0u : 0), all(op.meets[1] > 1 ? ~0u : 0), all(0xFF00'0000))};
}
VITAEMU_AVX2 VITAEMU_ALWAYS void blend_eight(Machine machine, const UsseEights& op, const Meets& meets,
                                             const std::uint32_t* active, std::size_t lane) {
    const __m256i alpha = all(0xFF00'0000);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i rounding = all(127);
    const __m256i one = all(1);
    const __m256i spread = _mm256_setr_epi8(3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15, 3, 3, 3, 3, 7, 7, 7,
                                            7, 11, 11, 11, 11, 15, 15, 15, 15);
    const auto pick = [](unsigned how, __m256i a, __m256i b)
                          VITAEMU_AVX2 { return how == 2 ? _mm256_min_epu8(a, b) : _mm256_max_epu8(a, b); };
    const __m256i a = words_of(machine, op.from[0], lane);
    const __m256i b = words_of(machine, op.from[1], lane);
    __m256i out = zero;
    if (op.meets[0] < 2 || op.meets[1] < 2) {
        const __m256i alpha_a = _mm256_shuffle_epi8(a, spread);
        const __m256i alpha_b = _mm256_shuffle_epi8(b, spread);
        const __m256i fa = _mm256_blendv_epi8(factor(op.factors[0][0], a, b, alpha_a, alpha_b),
                                              factor(op.factors[1][0], a, b, alpha_a, alpha_b), alpha);
        const __m256i fb = _mm256_blendv_epi8(factor(op.factors[0][1], a, b, alpha_a, alpha_b),
                                              factor(op.factors[1][1], a, b, alpha_a, alpha_b), alpha);
        const auto half = [&](__m256i a16, __m256i b16, __m256i fa16, __m256i fb16) VITAEMU_AVX2 {
            fb16 = _mm256_sub_epi16(_mm256_xor_si256(fb16, meets.less), meets.less);
            // n / 255 is (n + 1 + n / 256) / 256 up to where it is above 255 in any case
            const auto divide = [&](__m256i n) VITAEMU_AVX2 {
                n = _mm256_max_epi32(_mm256_add_epi32(n, rounding), zero);
                return _mm256_srli_epi32(_mm256_add_epi32(_mm256_add_epi32(n, one), _mm256_srli_epi32(n, 8)), 8);
            };
            return _mm256_packs_epi32(
                divide(_mm256_madd_epi16(_mm256_unpacklo_epi16(a16, b16), _mm256_unpacklo_epi16(fa16, fb16))),
                divide(_mm256_madd_epi16(_mm256_unpackhi_epi16(a16, b16), _mm256_unpackhi_epi16(fa16, fb16))));
        };
        out = _mm256_packus_epi16(half(_mm256_unpacklo_epi8(a, zero), _mm256_unpacklo_epi8(b, zero),
                                       _mm256_unpacklo_epi8(fa, zero), _mm256_unpacklo_epi8(fb, zero)),
                                  half(_mm256_unpackhi_epi8(a, zero), _mm256_unpackhi_epi8(b, zero),
                                       _mm256_unpackhi_epi8(fa, zero), _mm256_unpackhi_epi8(fb, zero)));
    }
    if (op.meets[0] > 1 || op.meets[1] > 1) {
        out = _mm256_blendv_epi8(out, _mm256_blendv_epi8(pick(op.meets[0], a, b), pick(op.meets[1], a, b), alpha),
                                 meets.picked);
    }
    put_bytes(machine, out, op, active, lane);
}

// What follows is rarer, and finds in op.what how it is done.

VITAEMU_AVX2 VITAEMU_ALWAYS __m256i left(__m256i v, unsigned by) {
    return _mm256_sll_epi32(v, _mm_cvtsi32_si128(static_cast<int>(by)));
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i right(__m256i v, unsigned by) {
    return _mm256_srl_epi32(v, _mm_cvtsi32_si128(static_cast<int>(by)));
}

// The whole number that begins at this bit of each word. Not of 10-bit fixed point.
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i number_at(__m256i words, unsigned bit, UsseFormat format) {
    const unsigned above = 32 - width_of(format);
    const __m256i high = left(words, above - bit);
    return is_signed(format) ? _mm256_sra_epi32(high, _mm_cvtsi32_si128(static_cast<int>(above))) : right(high, above);
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i number_eight(Machine machine, const From& from, UsseFormat format,
                                                 std::size_t lane) {
    return number_at(words_of(machine, from, lane), from.half, format);
}
// Of 10-bit fixed point: four numbers one behind the other in 40 bits, held to what counts
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i ten_at(__m256i low, __m256i high, unsigned channel) {
    const __m256i bits = channel == 3 ? _mm256_or_si256(right(low, 30), left(high, 2)) : right(low, 10 * channel);
    const __m256i number = _mm256_srai_epi32(_mm256_slli_epi32(bits, 22), 22);
    return _mm256_min_epi32(_mm256_max_epi32(number, _mm256_set1_epi32(-kMostOfTen)), _mm256_set1_epi32(kMostOfTen));
}

// The bits that these channels take in the first or the second register.
constexpr std::uint32_t bits_of(UsseFormat format, unsigned mask, unsigned word) {
    std::uint64_t out = 0;
    for (unsigned c = 0; c < 4; c++) {
        if (mask >> c & 1)
            out |= ((std::uint64_t{1} << width_of(format)) - 1) << (c * width_of(format));
    }
    return static_cast<std::uint32_t>(out >> (32 * word));
}
// Whole numbers, one for each channel that is written, side by side in one register or two.
VITAEMU_AVX2 VITAEMU_ALWAYS void put_numbers(Machine machine, const UsseEights& op, const __m256i (&numbers)[4],
                                             UsseFormat format, const std::uint32_t* active, std::size_t lane) {
    const unsigned width = width_of(format);
    __m256i words[2] = {_mm256_setzero_si256(), _mm256_setzero_si256()};
    for (unsigned c = 0; c < 4; c++) {
        if (!(op.what.mask >> c & 1))
            continue;
        const __m256i number = _mm256_and_si256(numbers[c], all((1u << width) - 1));
        const unsigned word = c * width / 32;
        const unsigned bit = c * width % 32;
        words[word] = _mm256_or_si256(words[word], left(number, bit));
        if (bit + width > 32)
            words[word + 1] = _mm256_or_si256(words[word + 1], right(number, 32 - bit));
    }
    for (unsigned n = 0; n < op.stored; n++) {
        const To& to = op.to[n];
        const std::uint32_t bits = bits_of(format, op.what.mask, to.channel);
        __m256i out = words[to.channel];
        if (bits != ~0u)
            out = _mm256_or_si256(out, _mm256_and_si256(there_of(machine, to.at, lane), all(~bits)));
        put(machine, to.at, out, active, lane);
    }
}

// All ones in the lanes where the test holds, by those that are below nothing, above it, or just that.
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i holding(const UsseInstruction& what, __m256i below, __m256i above, __m256i zero) {
    const __m256i ones = all(~0u);
    __m256i by_sign = ones;
    if (what.sign)
        by_sign = what.sign == 1 ? below : above;
    __m256i by_zero = ones;
    if (what.zero)
        by_zero = what.zero == 1 ? zero : _mm256_xor_si256(zero, ones);
    return what.both ? _mm256_and_si256(by_sign, by_zero) : _mm256_or_si256(by_sign, by_zero);
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i holding_difference(const UsseInstruction& what, __m256i a, __m256i b) {
    return holding(what, _mm256_cmpgt_epi32(b, a), _mm256_cmpgt_epi32(a, b), _mm256_cmpeq_epi32(a, b));
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i holding_float(const UsseInstruction& what, __m256 v) {
    const __m256 nothing = _mm256_setzero_ps();
    return holding(what, _mm256_castps_si256(_mm256_cmp_ps(v, nothing, _CMP_LT_OQ)),
                   _mm256_castps_si256(_mm256_cmp_ps(v, nothing, _CMP_GT_OQ)),
                   _mm256_castps_si256(_mm256_cmp_ps(v, nothing, _CMP_EQ_OQ)));
}

using Alu = UsseInstruction::Alu;
// What a test makes of two whole numbers, but for a difference: that one is exact.
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i made_of(Alu alu, __m256i a, __m256i b) {
    switch (alu) {
    case Alu::Sum: return _mm256_add_epi32(a, b);
    case Alu::Product: return _mm256_mullo_epi32(a, b);
    case Alu::And: return combined(Operation::And, a, b);
    case Alu::Or: return combined(Operation::Or, a, b);
    case Alu::Xor: return combined(Operation::Xor, a, b);
    case Alu::ShiftLeft: return combined(Operation::ShiftLeft, a, b);
    case Alu::ShiftRight: return combined(Operation::ShiftRight, a, b);
    case Alu::ShiftRightSigned: return combined(Operation::ShiftRightSigned, a, b);
    case Alu::RotateLeft: return combined(Operation::RotateLeft, a, b);
    default: return a;
    }
}
// Whether a test of one channel holds, whose operands are the first two of these.
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i judge_eight(Machine machine, const UsseEights& op, const From* from,
                                                std::size_t lane) {
    const UsseInstruction& what = op.what;
    if (is_float(what.from)) {
        __m256 a = fetch(machine, from[0], lane);
        if (what.alu != Alu::First) {
            const __m256 b = fetch(machine, from[1], lane);
            if (what.alu == Alu::Sum) {
                a = _mm256_add_ps(a, b);
            } else {
                a = what.alu == Alu::Product ? _mm256_mul_ps(a, b) : _mm256_sub_ps(a, b);
            }
        }
        return holding_float(what, a);
    }
    __m256i a = number_eight(machine, from[0], what.from, lane);
    __m256i b = what.alu == Alu::First ? a : number_eight(machine, from[1], what.from, lane);
    if (what.alu == Alu::Difference) {
        if (what.from == UsseFormat::U32) {  // in the order of numbers without a sign
            a = _mm256_xor_si256(a, all(0x8000'0000));
            b = _mm256_xor_si256(b, all(0x8000'0000));
        }
        return holding_difference(what, a, b);
    }
    return holding_difference(what, number_at(made_of(what.alu, a, b), 0, what.from), _mm256_setzero_si256());
}

VITAEMU_AVX2 VITAEMU_ALWAYS void test_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                            std::size_t lane) {
    put(machine, op.to[0].at, judge_eight(machine, op, op.from.data(), lane), active, lane);
}

// The outcome of a test for each of four channels, or of one.
VITAEMU_AVX2 VITAEMU_ALWAYS void mask_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                            std::size_t lane) {
    using Marks = UsseInstruction::Marks;
    __m256i met[4];
    for (unsigned c = 0; c < op.computed; c++)
        met[c] = judge_eight(machine, op, &op.from[3 * c], lane);
    if (op.what.marks == Marks::Bytes) {
        __m256i out = _mm256_setzero_si256();
        for (unsigned c = 0; c < op.computed; c++)
            out = _mm256_or_si256(out, _mm256_and_si256(met[c], all(0xFFu << (8 * c))));
        put(machine, op.to[0].at, out, active, lane);
        if (op.stored > 1)
            put(machine, op.to[1].at, _mm256_setzero_si256(), active, lane);
        return;
    }
    for (unsigned n = 0; n < op.stored; n++) {
        const To& to = op.to[n];
        const bool halves = to.half == 3;
        __m256i out = halves ? _mm256_blend_epi16(met[to.channel], met[to.channel + 1], 0xAA) : met[to.channel];
        if (op.what.marks == Marks::One) {  // the number 1, as what is written has it
            const std::uint32_t whole = op.what.channels == 1 ? 1 : 0x3F80'0000;
            out = _mm256_and_si256(out, all(halves ? 0x3C00'3C00 : whole));
        }
        put(machine, to.at, out, active, lane);
    }
}

VITAEMU_AVX2 VITAEMU_ALWAYS void choose_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                              std::size_t lane) {
    __m256 result[4];
    for (unsigned c = 0; c < op.computed; c++) {
        const From* const from = &op.from[3 * c];
        const __m256i holds = op.what.by_byte
                                  ? holding_difference(op.what, number_eight(machine, from[0], UsseFormat::U8, lane),
                                                       _mm256_setzero_si256())
                                  : holding_float(op.what, fetch(machine, from[0], lane));
        result[c] =
            _mm256_blendv_ps(fetch(machine, from[2], lane), fetch(machine, from[1], lane), _mm256_castsi256_ps(holds));
    }
    if (op.what.moves_halves()) {
        store_eight<Operation::Choose>(machine, op.to.data(), op.stored, result, active, lane);
    } else {
        store_eight<Operation::Move>(machine, op.to.data(), op.stored, result, active, lane);
    }
}

// Elements of 8 or 16 bits, each by its own test, or a 32-bit number.
VITAEMU_AVX2 VITAEMU_ALWAYS void select_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                              std::size_t lane) {
    const unsigned width = width_of(op.what.from);
    const UsseFormat tested = op.what.by_byte ? UsseFormat::U8 : op.what.from;
    const __m256i test = words_of(machine, op.from[0], lane);
    const __m256i a = words_of(machine, op.from[1], lane);
    __m256i out = words_of(machine, op.from[2], lane);
    for (unsigned e = 0; e < 32 / width; e++) {
        const __m256i holds =
            holding_difference(op.what, number_at(test, e * width_of(tested), tested), _mm256_setzero_si256());
        const std::uint32_t element = width == 32 ? ~0u : ((1u << width) - 1) << (e * width);
        out = _mm256_blendv_epi8(out, a, _mm256_and_si256(holds, all(element)));
    }
    put_bytes(machine, out, op, active, lane);
}

// Shifts of both halves of a register, each by a number of its own.
VITAEMU_AVX2 VITAEMU_ALWAYS void shifts_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                              std::size_t lane) {
    const Operation of = op.what.operation;
    for (unsigned r = 0; r < op.stored; r++) {
        const __m256i a = words_of(machine, op.from[3 * r], lane);
        const __m256i b = _mm256_xor_si256(words_of(machine, op.from[3 * r + 1], lane), all(op.from[3 * r + 1].flip));
        const auto half = [&](unsigned bit) VITAEMU_AVX2 {
            const __m256i v = number_at(a, bit, of == Operation::ShiftRightSigned ? UsseFormat::S16 : UsseFormat::U16);
            const __m256i by = number_at(b, bit, UsseFormat::U16);
            if (of != Operation::RotateLeft)
                return combined(of, v, by);
            const __m256i turned = _mm256_and_si256(by, all(15));
            return _mm256_or_si256(_mm256_sllv_epi32(v, turned),
                                   _mm256_srlv_epi32(v, _mm256_sub_epi32(all(16), turned)));
        };
        put(machine, op.to[r].at, _mm256_blend_epi16(half(0), _mm256_slli_epi32(half(16), 16), 0xAA), active, lane);
    }
}

// a * b + c of 32 bits, of halves of a and b, or of both halves by themselves
VITAEMU_AVX2 VITAEMU_ALWAYS void whole_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                             std::size_t lane) {
    const UsseInstruction& what = op.what;
    const auto taken = [](bool less, __m256i v)
                           VITAEMU_AVX2 { return less ? _mm256_sub_epi32(_mm256_setzero_si256(), v) : v; };
    const __m256i c = words_of(machine, op.from[2], lane);
    __m256i out;
    if (what.operation == Operation::MadShort) {
        const __m256i a = words_of(machine, op.from[0], lane);
        const __m256i b = words_of(machine, op.from[1], lane);
        const auto half = [&](unsigned bit) VITAEMU_AVX2 {
            const __m256i of_b = _mm256_and_si256(right(b, bit), all(what.offset & 0xFFFF));
            const __m256i of_c = _mm256_and_si256(right(c, bit), all(what.offset >> 16));
            const __m256i product = _mm256_mullo_epi32(number_at(a, bit, UsseFormat::U16), of_b);
            return _mm256_add_epi32(product, taken(what.source[2].negate, of_c));
        };
        out = _mm256_blend_epi16(half(0), _mm256_slli_epi32(half(16), 16), 0xAA);
    } else if (what.operation == Operation::Mad16) {
        const UsseFormat format = what.is_signed ? UsseFormat::S16 : UsseFormat::U16;
        out = _mm256_add_epi32(_mm256_mullo_epi32(number_eight(machine, op.from[0], format, lane),
                                                  number_eight(machine, op.from[1], format, lane)),
                               c);
    } else {
        const __m256i a = number_eight(machine, op.from[0], UsseFormat::U16, lane);
        const __m256i b = taken(what.source[1].negate, words_of(machine, op.from[1], lane));
        out = _mm256_add_epi32(left(_mm256_mullo_epi32(a, b), what.high ? 16 : 0), taken(what.source[2].negate, c));
    }
    put(machine, op.to[0].at, out, active, lane);
}

// The four numbers of a source, bytes or of 10-bit fixed point; those have their second words behind all first ones.
struct Fours {
    __m256i of[4];
};
VITAEMU_AVX2 VITAEMU_ALWAYS Fours fours_of(Machine machine, const UsseEights& op, unsigned source, std::size_t lane) {
    const UsseOperand& o = op.what.source[source];
    const __m256i low = words_of(machine, op.from[source], lane);
    const __m256i high = o.ten ? words_of(machine, op.from[3 + source], lane) : low;
    Fours out{};
    for (unsigned c = 0; c < 4; c++) {
        const __m256i v = o.ten ? ten_at(low, high, c) : number_at(low, 8 * c, UsseFormat::U8);
        const bool less = c == 3 ? o.less_alpha : o.less_colour;
        out.of[c] = less ? _mm256_sub_epi32(all(255), v) : v;
    }
    return out;
}
// By 255, to the nearest, for any sign: right for all that comes up here
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i over_255(__m256i v) {
    const __m256 more = _mm256_add_ps(_mm256_cvtepi32_ps(_mm256_add_epi32(v, all(127))), _mm256_set1_ps(0.5f));
    return _mm256_cvttps_epi32(_mm256_floor_ps(_mm256_mul_ps(more, _mm256_set1_ps(1.0f / 255.0f))));
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i held_between(__m256i v, std::int32_t least, std::int32_t most) {
    return _mm256_min_epi32(_mm256_max_epi32(v, _mm256_set1_epi32(least)), _mm256_set1_epi32(most));
}

VITAEMU_AVX2 VITAEMU_ALWAYS __m256i rare_factor(const Factor& f, const Fours (&in)[3], unsigned channel) {
    const auto as_it_is = [&]() VITAEMU_AVX2 {
        switch (f.of) {
        case Factor::Of::FirstColour: return in[0].of[channel];
        case Factor::Of::SecondColour: return in[1].of[channel];
        case Factor::Of::ThirdColour: return in[2].of[channel];
        case Factor::Of::FirstAlpha: return in[0].of[3];
        case Factor::Of::SecondAlpha: return in[1].of[3];
        case Factor::Of::ThirdAlpha: return in[2].of[3];
        case Factor::Of::Saturated: return _mm256_min_epi32(in[0].of[3], _mm256_sub_epi32(all(255), in[1].of[3]));
        default: return _mm256_setzero_si256();
        }
    };
    const __m256i of = as_it_is();
    return f.inverted ? _mm256_sub_epi32(all(255), of) : of;
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i rare_blend(const UsseInstruction& what, const Fours (&in)[3], unsigned channel) {
    const auto& factors = channel == 3 ? what.alpha : what.colour;
    const unsigned meets = channel == 3 ? what.alpha_meets : what.colour_meets;
    const __m256i a = in[0].of[channel];
    const __m256i b = in[1].of[channel];
    if (meets == 2)
        return _mm256_min_epi32(a, b);
    if (meets == 3)
        return _mm256_max_epi32(a, b);
    const __m256i first = _mm256_mullo_epi32(a, rare_factor(factors[0], in, channel));
    const __m256i second = _mm256_mullo_epi32(b, rare_factor(factors[1], in, channel));
    if (meets == 4)
        return over_255(_mm256_sub_epi32(second, first));
    return over_255(meets == 1 ? _mm256_sub_epi32(first, second) : _mm256_add_epi32(first, second));
}
VITAEMU_AVX2 VITAEMU_ALWAYS void fours_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                             std::size_t lane) {
    const UsseInstruction& what = op.what;
    const Fours first = fours_of(machine, op, 0, lane);
    const Fours in[3] = {first, fours_of(machine, op, 1, lane),
                         op.sources > 2 ? fours_of(machine, op, 2, lane) : first};
    const bool ten = what.target.ten;
    const std::int32_t most = ten ? kMostOfTen : 255;
    const std::int32_t least = ten ? -kMostOfTen : 0;
    __m256i out[4];
    for (unsigned c = 0; c < 4; c++) {
        if (what.operation == Operation::Blend) {
            out[c] = held_between(rare_blend(what, in, c), least, most);
            continue;
        }
        const bool of_first = c == 3 ? what.adds_first_alpha : (what.adds_colour & 1) != 0;
        const unsigned alone = of_first ? 3 : 2;  // where the colour that is added is the alpha of that source
        const __m256i added = in[of_first ? 0 : 2].of[what.adds_colour == alone ? 3 : c];
        __m256i v = _mm256_mullo_epi32(in[0].of[what.source[0].swizzle[c]], in[1].of[what.source[1].swizzle[c]]);
        if (ten)
            v = over_255(v);
        v = what.source[2].negate ? _mm256_sub_epi32(v, added) : _mm256_add_epi32(v, added);
        out[c] = ten || what.held ? held_between(v, least, most) : v;
    }
    put_numbers(machine, op, out, ten ? UsseFormat::C10 : UsseFormat::U8, active, lane);
}

// From any format to any
VITAEMU_AVX2 VITAEMU_ALWAYS void pack_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                            std::size_t lane) {
    const UsseInstruction& what = op.what;
    __m256 values[4];
    for (unsigned c = 0, k = 0; c < 4; c++) {
        if (!(what.mask >> c & 1))
            continue;
        const From* const from = &op.from[3 * k];
        __m256 value;
        if (is_float(what.from)) {
            value = fetch(machine, from[0], lane);
        } else {
            const __m256i number =
                what.from == UsseFormat::C10
                    ? ten_at(words_of(machine, from[0], lane), words_of(machine, from[1], lane), from[0].half / 10u)
                    : number_eight(machine, from[0], what.from, lane);
            value = _mm256_xor_ps(_mm256_and_ps(_mm256_cvtepi32_ps(number), _mm256_castsi256_ps(all(from[0].keep))),
                                  _mm256_castsi256_ps(all(from[0].flip)));
        }
        // Floats lie by their number among those that are computed, whole numbers by their channel.
        values[is_float(what.to) ? k : c] = op.scale == 1.0f ? value : _mm256_mul_ps(value, _mm256_set1_ps(op.scale));
        k++;
    }
    if (is_float(what.to)) {
        store_eight<Operation::Move>(machine, op.to.data(), op.stored, values, active, lane);
        return;
    }
    __m256i numbers[4];
    for (unsigned c = 0; c < 4; c++) {
        if (!(what.mask >> c & 1))
            continue;
        const __m256 held = _mm256_min_ps(_mm256_max_ps(values[c], _mm256_set1_ps(op.least)), _mm256_set1_ps(op.most));
        numbers[c] = _mm256_cvtps_epi32(_mm256_and_ps(held, _mm256_cmp_ps(values[c], values[c], _CMP_ORD_Q)));
    }
    put_numbers(machine, op, numbers, what.to, active, lane);
}

// What is noted down: a word, if there is one, and then that there is something.
VITAEMU_AVX2 VITAEMU_ALWAYS void note_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                            std::size_t lane) {
    for (unsigned n = 0; n < op.computed; n++)
        put(machine, op.to[n].at, words_of(machine, op.from[3 * n], lane), active, lane);
    put(machine, op.to[op.computed].at, all(~0u), active, lane);
}

// One of all these
VITAEMU_AVX2 VITAEMU_ALWAYS void rarer_eight(UsseEights::Kind kind, Machine machine, const UsseEights& op,
                                             const std::uint32_t* active, std::size_t lane) {
    using Kind = UsseEights::Kind;
    switch (kind) {
    case Kind::Test: test_eight(machine, op, active, lane); break;
    case Kind::Mask: mask_eight(machine, op, active, lane); break;
    case Kind::Choose: choose_eight(machine, op, active, lane); break;
    case Kind::Select: select_eight(machine, op, active, lane); break;
    case Kind::Shifts: shifts_eight(machine, op, active, lane); break;
    case Kind::Whole: whole_eight(machine, op, active, lane); break;
    case Kind::Fours: fours_eight(machine, op, active, lane); break;
    case Kind::Pack: pack_eight(machine, op, active, lane); break;
    case Kind::Note: note_eight(machine, op, active, lane); break;
    default: break;
    }
}
