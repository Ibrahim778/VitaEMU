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

template <Operation kOf>
VITAEMU_AVX2 VITAEMU_ALWAYS void bitwise_eight(Machine machine, const UsseEights& op, const std::uint32_t* active,
                                               std::size_t lane) {
    for (unsigned r = 0; r < op.stored; r++) {
        const __m256i a = words_of(machine, op.from[3 * r], lane);
        const __m256i b = _mm256_xor_si256(words_of(machine, op.from[3 * r + 1], lane), all(op.from[3 * r + 1].flip));
        const __m256i by = _mm256_and_si256(b, all(31));
        __m256i out;  // a shift by 32 or more leaves nothing, or the sign: just as these instructions have it
        if constexpr (kOf == Operation::And) {
            out = _mm256_and_si256(a, b);
        } else if constexpr (kOf == Operation::Or) {
            out = _mm256_or_si256(a, b);
        } else if constexpr (kOf == Operation::Xor) {
            out = _mm256_xor_si256(a, b);
        } else if constexpr (kOf == Operation::ShiftLeft) {
            out = _mm256_sllv_epi32(a, b);
        } else if constexpr (kOf == Operation::RotateLeft) {
            out = _mm256_or_si256(_mm256_sllv_epi32(a, by), _mm256_srlv_epi32(a, _mm256_sub_epi32(all(32), by)));
        } else if constexpr (kOf == Operation::ShiftRight) {
            out = _mm256_srlv_epi32(a, b);
        } else {
            out = _mm256_srav_epi32(a, b);
        }
        put(machine, op.to[r].at, out, active, lane);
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
