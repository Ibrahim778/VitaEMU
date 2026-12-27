// Bigmac: the Cmep's DMA and symmetric crypto engine. docs/hardware/bigmac.md.
#pragma once

#include <array>
#include <cstdint>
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

    // From now on an address that nothing answers ends the operation with an error, and does not stop the run.
    void report_bus_errors() { reports_ = true; }

private:
    struct Tag {
        std::uint32_t src = 0, dst = 0, length = 0, func = 0, keyslot = 0, iv = 0, block = 0, next = 0;
    };
    struct Chan {
        Tag tag, failed;
        std::uint32_t status = 0, interrupt = 0, coherency = 0, fill = 0, current = 0;
        std::array<std::uint8_t, 0x40> external_key{};
    };

    void chain(Chan& ch, Addr first);
    // Each returns false after refusing (status 2), after an error on the bus, or after stopping the run.
    bool run(Chan& ch, const Tag& tag);
    bool plain(Chan& ch, const Tag& tag);
    bool cipher(Chan& ch, const Tag& tag);
    bool cmac(Chan& ch, const Tag& tag);
    bool hash(Chan& ch, const Tag& tag);
    bool refuse(Chan& ch, const Tag& tag, const std::string& why);
    bool unknown(Chan& ch, const Tag& tag, const char* what = nullptr);
    bool lost(Chan& ch, const Tag& tag, Addr addr, std::size_t size, bool write, std::uint32_t how);
    bool key_for(Chan& ch, const Tag& tag, std::uint32_t needed_flag, std::size_t bytes, Bytes& key,
                 std::uint32_t& key_flags);
    bool fetch(Chan& ch, const Tag& tag, Addr addr, std::size_t size, Bytes& out);
    bool store(Chan& ch, const Tag& tag, Addr addr, ByteSpan data);
    bool deliver(Chan& ch, const Tag& tag, std::uint32_t key_flags, ByteSpan result);

    Bus& bus_;
    Keyring& keyring_;
    Diagnostics& diag_;
    Random& random_;
    EventSink events_;
    std::array<Chan, 2> channels_;
    std::array<std::uint8_t, 16> last_{};  // the last block that AES gave
    Addr error_at_ = 0;
    std::uint32_t error_ = 0;  // while this is not 0, no other error is kept
    bool reports_ = false;
};

}  // namespace vitaemu
