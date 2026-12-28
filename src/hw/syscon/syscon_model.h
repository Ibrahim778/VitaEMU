// A host model of the syscon (Ernie) at its SPI boundary: it answers the packets
// second_loader sends. Replaced by the real firmware on an RL78 core in a later
// milestone. docs/hardware/syscon-model.md; docs/hardware/ernie.md.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "common/bytes.h"
#include "core/diagnostics.h"
#include "crypto/crypto.h"
#include "firmware/keys_page.h"
#include "hw/event_sink.h"

namespace vitaemu {

// What the board reports. The defaults are the `dev` profile (docs/STANDINS.md).
struct SysconProfile {
    std::uint32_t version = 0x01000306;        // command 0x0001
    std::uint32_t hardware_info = 0x00416000;  // command 0x0005
    std::string build = "201503101200";        // command 0x0002: twelve digits
    Bytes wakeup_factor = {0x14, 0xFF};        // command 0x0010: a cold boot
    Bytes usb_state = {0x40, 0x00};            // command 0x0800
    Bytes controls_info = {0, 0, 0, 0};        // command 0x0100
    std::uint32_t multi_connector_info = 0;    // command 0x0103
    Bytes sleep_factor = {0, 0, 0, 0};         // command 0x0003
    std::uint32_t snvs_version = 0x00003600;   // command 0x1100
    Bytes hardware_info2;                      // command 0x0006: 16 bytes, or empty on a board without it
};

struct SysconInputs {
    SysconProfile profile;
    Bytes nvs;         // 0xB60 bytes
    Bytes scratchpad;  // 0x100 bytes
    SysconKeyset keyset_b, keyset_f;
};

namespace sysconresult {
inline constexpr std::uint8_t ok = 0x00;
inline constexpr std::uint8_t accepted = 0x80;  // "not ready": poll, then send it again
// The real chip's error codes are not published; these are this model's (STANDINS).
inline constexpr std::uint8_t unknown_command = 0x01, bad_checksum = 0x02, bad_argument = 0x03, refused = 0x04;
}  // namespace sysconresult

class SysconModel {
public:
    SysconModel(SysconInputs inputs, Random& random, Diagnostics& diag, EventSink events = {});

    // One SPI transfer: the request as sent (padding included), the reply to clock back.
    Bytes exchange(ByteSpan tx);

    bool powered_off() const { return powered_off_; }
    // Called when a rail voltage is set (command 0x088E): rail, code.
    std::function<void(unsigned, unsigned)> on_voltage;

    // Builds a request packet the way the SoC side does (tests and tools).
    static Bytes packet(std::uint16_t command, ByteSpan payload);
    // Splits a reply into its parts. False when its length or checksum is wrong.
    struct Reply {
        std::uint8_t status = 0, result = 0;
        Bytes data;
    };
    static bool parse_reply(ByteSpan rx, Reply& out);

private:
    struct Answer {
        std::uint8_t result = sysconresult::ok;
        Bytes data;
    };
    Answer run(std::uint16_t command, ByteSpan payload);
    Answer handshake(std::uint16_t command, ByteSpan packet);
    Answer snvs(ByteSpan request);

    // One handshake in progress per keyset (index 0: keyset 0xB, 1: keyset 0xF).
    struct Handshake {
        int stage = 0;  // 0 nothing, 1 challenge sent, 3 verified
        Bytes challenge, session;
    };
    Handshake handshakes_[2];
    Bytes snvs_session_;  // set when the 0xF handshake's last round succeeds
    Bytes reply(std::uint8_t result, ByteSpan data, bool report_pending = true) const;

    SysconInputs in_;
    Random& random_;
    Diagnostics& diag_;
    EventSink events_;
    bool powered_off_ = false;
    // A two-phase command that has been accepted and whose answer waits to be collected.
    struct Pending {
        Bytes request;
        Answer answer;
    };
    std::optional<Pending> pending_;
};

}  // namespace vitaemu
