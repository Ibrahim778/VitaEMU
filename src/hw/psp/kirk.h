// KIRK, the PSP side's crypto engine at 0xBDE00000 (docs/superpowers/specs/2026-12-23-allegrex-design.md).
// A command takes its input from memory, whose address is in one register, and leaves its
// output at the address in another. Its keys are in the chip and in no firmware file: they
// come by name from the user's key files, and a command whose key is not there stops the
// run with the name. It knows nothing of the rest of the PSP: it takes a memory and tells
// the level of its interrupt line.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "common/bytes.h"
#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "crypto/crypto.h"
#include "firmware/keys.h"

namespace vitaemu {

// The chip has keys of its own for some commands: everything they protect is good on this
// console only. A real one derives them from its fuses. Ours come from the console's seed,
// and what has to fit them (a wrapped private number, say) is made with the same function.
enum class KirkOwnKey {
    Cipher,       // commands 5 and 8
    Block,        // the keys in a block that 2 writes and 3 reads
    PrivateKey,   // the private number that 16 signs with
    Certificate,  // the code at the end of a certificate, for 18
};
Bytes kirk_own_key(ByteSpan console_seed, KirkOwnKey use);  // 16 bytes

class Kirk : public Device {
public:
    static constexpr Addr kSize = 0x1000;

    // Result register.
    static constexpr std::uint32_t kOk = 0, kInvalidMode = 2, kHeaderHash = 3, kDataHash = 4, kSignature = 5,
                                   kInvalidOperation = 0xD, kInvalidSeed = 0xE, kInvalidSize = 0xF, kNoData = 0x10;

    // `memory` is what the addresses in the registers mean. `console_seed` stands for what
    // is this console's own: its keys (kirk_own_key) and the random numbers come of it,
    // so that the same console gives the same run.
    Kirk(Bus& memory, std::function<void(bool level)> interrupt, KeyStore keys, Bytes console_seed, Diagnostics& diag);

    // Other keys and another console, from the next command on.
    void set_keys(KeyStore keys, Bytes console_seed);

    const char* name() const override { return "KIRK"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t run();
    struct Block;
    std::uint32_t open(std::uint32_t mode, bool header_only, Block& block);
    std::uint32_t decrypt_block();                   // 1, 3
    std::uint32_t bind_block();                      // 2
    std::uint32_t check_header();                    // 10
    std::uint32_t cipher(bool encrypt, bool fused);  // 4, 5, 7, 8
    std::uint32_t hash();                            // 11
    void key_pair();                                 // 12
    void multiply();                                 // 13
    std::uint32_t sign();                            // 16
    std::uint32_t verify();                          // 17
    std::uint32_t certificate();                     // 18

    Bytes load(std::uint32_t address, std::size_t size);
    void store(std::uint32_t address, ByteSpan data);
    const Bytes& key(const std::string& name, std::size_t size);
    EcCurve curve(const std::string& prefix);
    void update();
    [[noreturn]] void refuse(const char* kind, const std::string& why);

    Bus& memory_;
    std::function<void(bool)> interrupt_;
    KeyStore keys_;
    Bytes seed_;
    Diagnostics& diag_;
    Random random_;

    std::uint32_t command_ = 0, result_ = 0, status_ = 0, enabled_ = 0, source_ = 0, destination_ = 0;
    Addr offset_ = 0;  // of the register being worked on, for a stop
    bool level_ = false;
};

}  // namespace vitaemu
