// The big-number unit: modular exponentiation for RSA, as second_loader's driver
// uses it (sl/rsa_srvk.c, bignumModExpStep). docs/hardware/bignum.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "common/bytes.h"
#include "core/device.h"
#include "core/diagnostics.h"

namespace vitaemu {

class Bignum : public Device {  // 0xE0040000, size 0x1000
public:
    static constexpr unsigned kMaxWords = 0x42;

    explicit Bignum(Diagnostics& diag);

    const char* name() const override { return "bignum"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // Raised once when an operation finishes: the "bignum done" flag of the status block.
    std::function<void()> on_done;
    std::uint64_t operations() const { return operations_; }
    // For tests: every finished operation's base, exponent, modulus and result, as
    // big-endian numbers. Key-bearing: a listener must never print them.
    std::function<void(ByteSpan, ByteSpan, ByteSpan, ByteSpan)> on_operation;

private:
    void finish();

    Diagnostics& diag_;
    std::array<std::uint32_t, kMaxWords> base_{}, modulus_{}, result_{};
    std::vector<std::uint32_t> exponent_;  // as given: most significant word first
    unsigned mod_words_ = 0, exp_words_ = 0, result_words_ = 0;
    bool wants_exponent_ = false, error_ = false;
    std::uint64_t operations_ = 0;
};

}  // namespace vitaemu
