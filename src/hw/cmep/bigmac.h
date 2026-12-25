// Bigmac: the Cmep's DMA and symmetric crypto engine. docs/hardware/bigmac.md.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "common/bytes.h"
#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "crypto/crypto.h"
#include "hw/cmep/keyring.h"
#include "hw/event_sink.h"

namespace vitaemu {

class Bigmac : public Device {  // 0xE0050000, size 0x300
public:
    // `events`, when given, is told of every refused operation (kind "bigmac refused").
    Bigmac(Bus& bus, Keyring& keyring, Diagnostics& diag, Random& random, EventSink events = {});

    const char* name() const override { return "bigmac"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    struct Chan {
        std::uint32_t src = 0, dst = 0, length = 0, func = 0, keyslot = 0, iv = 0, next = 0;
        std::uint32_t status = 0, bus_config = 0, fill = 0;
        std::array<std::uint8_t, 0x40> external_key{};
        std::unique_ptr<Sha256Stream> hash;  // a hash being fed in chunks
        Bytes hmac_key;                      // its key, when it is an HMAC
        bool hash_is_hmac = false;
        std::uint32_t hash_key_flags = 0;    // of the key it began with
        std::uint32_t hash_key_select = 0;   // external-key bit and key slot it began with
    };

    void run(Chan& ch);
    // Each returns false after refusing (status 2) or stopping the run.
    bool refuse(Chan& ch, const std::string& why);
    bool unknown(Chan& ch, const char* what = nullptr);
    bool key_for(Chan& ch, std::uint32_t needed_flag, std::size_t bytes, Bytes& key, std::uint32_t& key_flags);
    bool in_ram(Chan& ch, Addr addr, std::uint32_t size, const char* what);
    bool writable(Chan& ch, Addr addr, std::uint32_t size, const char* what);
    bool fetch(Chan& ch, Addr addr, std::size_t size, Bytes& out);
    bool store(Chan& ch, Addr addr, ByteSpan data);
    bool deliver(Chan& ch, std::uint32_t key_flags, ByteSpan result);

    Bus& bus_;
    Keyring& keyring_;
    Diagnostics& diag_;
    Random& random_;
    EventSink events_;
    std::array<Chan, 2> channels_;
};

}  // namespace vitaemu
