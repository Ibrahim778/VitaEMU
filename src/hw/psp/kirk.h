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

class Kirk : public Device {
public:
    static constexpr Addr kSize = 0x1000;

    // Result register.
    static constexpr std::uint32_t kOk = 0, kInvalidMode = 2, kHeaderHash = 3, kDataHash = 4, kSignature = 5,
                                   kInvalidSeed = 0xE, kNoData = 0x10;

    // `memory` is what the addresses in the registers mean. `console_seed` stands for what
    // is this console's own: the key of commands 5 and 8 and the random numbers come of it,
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
    std::uint32_t decrypt_block();             // command 1
    std::uint32_t cipher(bool encrypt, bool fused);  // 4, 5, 7, 8
    std::uint32_t hash();                      // 11
    void key_pair();                           // 12
    void multiply();                           // 13
    std::uint32_t verify();                    // 17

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
