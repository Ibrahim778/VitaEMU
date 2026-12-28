#include "hw/syscon/syscon_model.h"

#include <algorithm>
#include <cstdio>
#include <format>

#include "common/numbers.h"

namespace vitaemu {

namespace {

std::uint8_t checksum(ByteSpan bytes) {
    std::uint8_t sum = 0;
    for (std::uint8_t b : bytes)
        sum = static_cast<std::uint8_t>(sum + b);
    return static_cast<std::uint8_t>(~sum);
}

Bytes le32(std::uint32_t v) {
    return Bytes{static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v >> 16),
                 static_cast<std::uint8_t>(v >> 24)};
}

// The loader's own rule for which commands are answered in two phases
// (sl/syscon.c:296-301): bit 7 of the command's low byte.
bool two_phase(std::uint16_t command) { return (command & 0x80) != 0; }

}  // namespace

SysconModel::SysconModel(SysconInputs inputs, Random& random, Diagnostics& diag, EventSink events)
    : in_(std::move(inputs)), random_(random), diag_(diag), events_(std::move(events)) {}

Bytes SysconModel::packet(std::uint16_t command, ByteSpan payload) {
    Bytes p{static_cast<std::uint8_t>(command), static_cast<std::uint8_t>(command >> 8),
            static_cast<std::uint8_t>(payload.size() + 1)};
    p.insert(p.end(), payload.begin(), payload.end());
    p.push_back(checksum(p));
    if (p.size() & 1)
        p.push_back(0xFF);
    return p;
}

bool SysconModel::parse_reply(ByteSpan rx, Reply& out) {
    if (rx.size() < 5 || rx[2] < 2 || std::size_t{rx[2]} + 3 > rx.size())
        return false;
    const std::size_t end = std::size_t{rx[2]} + 2;  // index of the checksum
    if (rx[end] != checksum(rx.first(end)))
        return false;
    out.status = rx[0];
    out.result = rx[3];
    const ByteSpan data = rx.subspan(4, end - 4);
    out.data.assign(data.begin(), data.end());
    return true;
}

Bytes SysconModel::reply(std::uint8_t result, ByteSpan data, bool report_pending) const {
    // Status bit 5: an accepted command's answer is ready to collect.
    Bytes r{static_cast<std::uint8_t>(pending_ && report_pending ? 0x20 : 0x00), 0x00,
            static_cast<std::uint8_t>(data.size() + 2), result};
    r.insert(r.end(), data.begin(), data.end());
    r.push_back(checksum(r));
    if (r.size() & 1)
        r.push_back(0xFF);
    return r;
}

Bytes SysconModel::exchange(ByteSpan tx) {
    // Command, length (payload + 1), payload, checksum; whatever follows is padding.
    if (tx.size() < 4 || tx[2] == 0 || std::size_t{tx[2]} + 3 > tx.size()) {
        diag_.stop("syscon", "a transfer of " + std::to_string(tx.size()) + " bytes that is not a syscon packet");
        return {};
    }
    const auto command = static_cast<std::uint16_t>(tx[0] | (tx[1] << 8));
    const std::size_t end = std::size_t{tx[2]} + 2;
    const ByteSpan payload = tx.subspan(3, end - 3);
    const auto finish = [&](std::uint8_t result, ByteSpan data) {
        // Command 4 is the driver's internal completion-info query.  Its
        // response must not advertise another completion query, or the real
        // driver would prepend command 4 recursively.
        const Bytes out = reply(result, data, command != 0x0004);
        diag_.event(Channel::Syscon, std::format("command {:04x}: {} bytes in, result {:02x}, {} bytes out", command,
                                                 payload.size(), result, data.size()));
        return out;
    };
    if (tx[end] != checksum(tx.first(end)))
        return finish(sysconresult::bad_checksum, {});

    const ByteSpan asked = tx.first(end + 1);
    const Bytes request(asked.begin(), asked.end());
    const bool collects_pending =
        pending_ && (pending_->request == request ||
                     (payload.empty() && pending_->request.size() >= 2 && rd16(pending_->request, 0) == command));
    if (collects_pending) {  // the second phase: collect the answer
        const Answer answer = std::move(pending_->answer);
        pending_.reset();
        return finish(answer.result, answer.data);
    }
    Answer answer = run(command, payload);
    if (!two_phase(command) || answer.result == sysconresult::unknown_command)
        return finish(answer.result, answer.data);
    if (pending_ && events_)
        events_("syscon", "command " + hex_digits(command, 4) + " replaced an answer that was never collected");
    const Bytes out = finish(sysconresult::accepted, {});  // built before the answer counts as ready
    pending_ = Pending{request, std::move(answer)};
    return out;
}

SysconModel::Answer SysconModel::run(std::uint16_t command, ByteSpan payload) {
    const SysconProfile& p = in_.profile;
    const auto data = [](Bytes bytes) { return Answer{sysconresult::ok, std::move(bytes)}; };
    const auto error = [](std::uint8_t result) { return Answer{result, {}}; };
    const auto wants = [&](std::size_t n) { return payload.size() == n; };
    // A read of one of the two stores: offset (2 bytes), length (1 byte).
    const auto read_store = [&](const Bytes& store) {
        if (!wants(3))
            return error(sysconresult::bad_argument);
        const std::size_t offset = payload[0] | (payload[1] << 8);
        const std::size_t size = payload[2];
        if (size == 0 || size > 0x20 || offset + size > store.size())
            return error(sysconresult::bad_argument);
        const ByteSpan part = ByteSpan(store).subspan(offset, size);
        return data(Bytes(part.begin(), part.end()));
    };
    const auto write_store = [&](Bytes& store) {
        if (payload.size() < 4)
            return error(sysconresult::bad_argument);
        const std::size_t offset = payload[0] | (payload[1] << 8);
        const std::size_t size = payload[2];
        if (size == 0 || size > 0x20 || payload.size() != size + 3 || offset + size > store.size())
            return error(sysconresult::bad_argument);
        std::copy(payload.begin() + 3, payload.end(), store.begin() + offset);
        return data({});
    };

    switch (command) {
    case 0x0000: return wants(0) ? data({}) : error(sysconresult::bad_argument);
    case 0x0001: return data(le32(p.version));
    case 0x0002: return data(Bytes(p.build.begin(), p.build.end()));
    case 0x0003: return data(p.sleep_factor);
    // The kernel uses this internal query to collect command-completion
    // information.  A four-byte reply means "no completion list"; an empty
    // reply leaves the kernel's completion parser waiting forever.
    case 0x0004: {
        if (!wants(0))
            return error(sysconresult::bad_argument);
        if (!pending_)
            return data(Bytes(4, 0));
        // The first four bytes are the Syscon's completion metadata.  The
        // driver consumes command IDs from offset four; report the one whose
        // answer is waiting so it sends the short completion transfer next.
        const std::uint16_t waiting =
            static_cast<std::uint16_t>(pending_->request[0]) | (static_cast<std::uint16_t>(pending_->request[1]) << 8);
        return data(Bytes{0, 0, 0, 0, static_cast<std::uint8_t>(waiting), static_cast<std::uint8_t>(waiting >> 8)});
    }
    case 0x0005: return data(le32(p.hardware_info));
    case 0x0006: return p.hardware_info2.empty() ? error(sysconresult::refused) : data(p.hardware_info2);
    case 0x0010: return data(p.wakeup_factor);
    case 0x0011: return data(le32(0));  // clock, unset on a freshly built console
    case 0x0012: return data(le32(0));  // manufacturing/status word
    case 0x0100: return data(p.controls_info);
    case 0x0103: return data(le32(p.multi_connector_info));
    case 0x0104: return data(Bytes(8, 0));  // power notification snapshot
    case 0x0800: return data(p.usb_state);
    case 0x1100: {  // most significant byte first (sl/syscon.c, sceSysconGetSnvsVersionInfo)
        Bytes v = le32(p.snvs_version);
        return data(Bytes(v.rbegin(), v.rend()));
    }
    case 0x0080:  // alert level
    case 0x0190:  // device power
        return wants(2) ? data({}) : error(sysconresult::bad_argument);
    case 0x0081:  // set clock
        return wants(4) ? data({}) : error(sysconresult::bad_argument);
    case 0x0082:  // device/log information write used by 3.74 startup
        return wants(5) ? data({}) : error(sysconresult::bad_argument);
    case 0x0091:  // scratchpad write
        return write_store(in_.scratchpad);
    case 0x0093:  // startup scratch/log record
        return wants(27) ? data({}) : error(sysconresult::bad_argument);
    case 0x0380:  // touch-panel device information (front/rear IDs)
        return wants(0) ? data(Bytes(8, 0)) : error(sysconresult::bad_argument);
    case 0x0381:  // touch-panel mode
        return wants(4) ? data({}) : error(sysconresult::bad_argument);
    case 0x0387:  // touch-panel force setting
        return wants(8) ? data({}) : error(sysconresult::bad_argument);
    case 0x0301:  // touch-panel front sample (no touches at boot)
        return wants(0) ? data({}) : error(sysconresult::bad_argument);
    case 0x0886:  // HDMI CEC power control (one data byte; packet length is two)
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
    case 0x00B2:  // lifecycle mode
    case 0x0888:  // SD power
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
    case 0x0887:  // motion-sensor power
    case 0x0889:  // accessory power
    case 0x088F:  // device reset
    case 0x0891:  // LED control
    case 0x0899:  // auxiliary LED/power control
    case 0x089E:  // charge LED control
        return wants(1) || (command == 0x088F && wants(2)) ? data({}) : error(sysconresult::bad_argument);
    case 0x088A:  // wireless power
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
    case 0x0893:  // VBUS charge control
        return wants(2) ? data({}) : error(sysconresult::bad_argument);
    case 0x089B:  // RMR rail power
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
    case 0x0900:  // T4 unlock/status probe; retail firmware sends an empty probe
        return (wants(0) || wants(32)) ? data({}) : error(sysconresult::bad_argument);
    case 0x088E:  // rail voltage: rail, code
        if (!wants(2))
            return error(sysconresult::bad_argument);
        if (on_voltage)
            on_voltage(payload[0], payload[1]);
        return data({});
    case 0x00C0:  // power mode: second_loader's failure path asks for power off
        if (!wants(4))
            return error(sysconresult::bad_argument);
        powered_off_ = true;
        diag_.stop("power off",
                   "the program asked the syscon to change the power state (mode " + std::to_string(payload[0]) + ")");
        return data({});
    case 0x1082: return read_store(in_.nvs);
    case 0x1080:  // NVS run mode
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
    case 0x1083:  // NVS write
        return write_store(in_.nvs);
    case 0x00D3:  // sealed-NVS write (the retail boot path sends an encrypted sector)
        return wants(48) ? data({}) : error(sysconresult::bad_argument);
    case 0x0980:  // legacy battery version
        return wants(0) ? data(Bytes(6, 0)) : error(sysconresult::bad_argument);
    case 0x03A7:  // battery/status word
    case 0x03B7: return wants(0) ? data(Bytes(2, 0)) : error(sysconresult::bad_argument);
    case 0x0180:  // connector/power option used by retail startup
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
    case 0x00A0:
    case 0x00D0: return handshake(command, payload);
    case 0x00D2: return snvs(payload);
    case 0x0090: return read_store(in_.scratchpad);
    default:
        if (events_) {
            events_("syscon", "unknown command " + hex_digits(command, 4) + " with " + std::to_string(payload.size()) +
                                  " payload bytes");
        }
        return error(sysconresult::unknown_command);
    }
}

// The two handshakes (sl/handshake.c). A packet is 40 bytes: 0x30, step, status,
// keyset, four bytes, and a 32-byte body. AES-128-CBC with a zero IV throughout.
SysconModel::Answer SysconModel::handshake(std::uint16_t command, ByteSpan packet) {
    const std::uint8_t slot = command == 0x00A0 ? 0x0B : 0x0F;
    if (packet.size() != 40 || packet[0] != 0x30 || packet[3] != slot)
        return Answer{sysconresult::bad_argument, {}};
    const SysconKeyset& keys = slot == 0x0B ? in_.keyset_b : in_.keyset_f;
    // Keyset 0xB derives no session key, so it needs no master key.
    const bool wants_session = slot == 0x0F;
    if (keys.key_a.size() != 16 || keys.key_b.size() != 16 || keys.data.size() != 16 ||
        (wants_session && keys.master.size() != 16)) {
        diag_.stop("syscon", std::string("the program started a handshake, and keyset ") +
                                 (slot == 0x0B ? "0xB" : "0xF") + " is not in the key file");
        return Answer{sysconresult::refused, {}};
    }
    Handshake& h = handshakes_[slot == 0x0B ? 0 : 1];
    const Bytes zero_iv(16, 0);
    const ByteSpan body = packet.subspan(8, 32);
    const auto answer = [&](std::uint8_t step, std::uint8_t status, ByteSpan reply_body) {
        Bytes out(40, 0);
        out[0] = 0x30;
        out[1] = step;
        out[2] = status;
        out[3] = slot;
        std::ranges::copy(reply_body, out.begin() + 8);
        return Answer{sysconresult::ok, std::move(out)};
    };
    // Authentication failed: status 0x10, an empty body, and the handshake is over.
    const auto fail = [&](std::uint8_t step) {
        h = Handshake{};
        if (slot == 0x0F)
            snvs_session_.clear();
        return answer(step, 0x10, {});
    };

    switch (packet[1]) {
    case 0: {
        h = Handshake{};
        if (slot == 0x0F)
            snvs_session_.clear();
        h.challenge = random_.bytes(8);
        h.stage = 1;
        return answer(1, 0, h.challenge);
    }
    case 2: {
        if (h.stage != 1)
            return fail(3);
        // The program's reply: its own random, our challenge, the keyset's closing data.
        const Bytes plain = aes_cbc_decrypt(keys.key_a, zero_iv, body);
        if (!std::equal(h.challenge.begin(), h.challenge.end(), plain.begin() + 8) ||
            !std::equal(keys.data.begin(), keys.data.end(), plain.begin() + 16))
            return fail(3);
        Bytes proof = h.challenge;
        proof.insert(proof.end(), plain.begin(), plain.begin() + 8);
        if (wants_session)
            h.session = aes_cbc_encrypt(keys.master, zero_iv, proof);
        proof.resize(32, 0);  // what a real syscon puts in the second half is not known (STANDINS)
        h.stage = 3;
        return answer(3, 0, aes_cbc_encrypt(keys.key_b, zero_iv, proof));
    }
    case 4: {
        if (slot != 0x0F)
            return Answer{sysconresult::bad_argument, {}};
        if (h.stage != 3)
            return fail(5);
        // Sixteen bytes and sixteen zeros under the session key; the first sixteen come
        // back. The zeros are how a wrong key shows.
        const Bytes plain = aes_cbc_decrypt(h.session, zero_iv, body);
        if (!std::all_of(plain.begin() + 16, plain.end(), [](std::uint8_t b) { return b == 0; }))
            return fail(5);
        snvs_session_ = h.session;
        h.stage = 0;
        return answer(5, 0, aes_cbc_encrypt(snvs_session_, zero_iv, plain));
    }
    default: return Answer{sysconresult::bad_argument, {}};
    }
}

// A read of sealed storage (sl/snvs.c): 16 bytes in and 48 out, both under the 0xF
// session key. The 32 data bytes are returned as stored; the program opens them itself.
SysconModel::Answer SysconModel::snvs(ByteSpan request) {
    if (request.size() != 16)
        return Answer{sysconresult::bad_argument, {}};
    if (snvs_session_.empty())
        return Answer{sysconresult::refused, {}};
    const Bytes zero_iv(16, 0);
    const Bytes plain = aes_cbc_decrypt(snvs_session_, zero_iv, request);
    std::uint16_t sum = 0;
    for (std::size_t i = 0; i < 14; i++)
        sum = static_cast<std::uint16_t>(sum + plain[i]);
    const std::size_t offset = plain[0] | (plain[1] << 8);
    const bool shape = plain[2] == 0x20 && plain[3] == 0 &&
                       std::all_of(plain.begin() + 8, plain.begin() + 14, [](std::uint8_t b) { return b == 0; });
    // The sealed area is the first 0x400 bytes of NVS: 32 sectors of 32 bytes.
    if (static_cast<std::uint16_t>(~sum) != (plain[14] | (plain[15] << 8)) || !shape || (offset & 0x1F) ||
        offset + 0x20 > 0x400 || offset + 0x20 > in_.nvs.size())
        return Answer{sysconresult::refused, {}};
    Bytes out(48, 0);
    std::copy(plain.begin(), plain.begin() + 8, out.begin());  // offset, length, sequence number
    std::ranges::copy(ByteSpan(in_.nvs).subspan(offset, 0x20), out.begin() + 14);
    sum = 0;
    for (std::size_t i = 0; i < 46; i++)
        sum = static_cast<std::uint16_t>(sum + out[i]);
    out[46] = static_cast<std::uint8_t>(~sum);
    out[47] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(~sum) >> 8);
    return Answer{sysconresult::ok, aes_cbc_encrypt(snvs_session_, zero_iv, out)};
}

}  // namespace vitaemu
