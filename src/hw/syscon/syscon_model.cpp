#include "hw/syscon/syscon_model.h"

#include <algorithm>
#include <cstdio>

namespace vitaemu {

namespace {

std::uint8_t checksum(ByteSpan bytes) {
    std::uint8_t sum = 0;
    for (std::uint8_t b : bytes)
        sum = static_cast<std::uint8_t>(sum + b);
    return static_cast<std::uint8_t>(~sum);
}

std::string hex4(std::uint16_t v) {
    char text[8];
    std::snprintf(text, sizeof text, "%04x", static_cast<unsigned>(v));
    return text;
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

Bytes SysconModel::reply(std::uint8_t result, ByteSpan data) const {
    // Status bit 5: an accepted command's answer is ready to collect.
    Bytes r{static_cast<std::uint8_t>(pending_ ? 0x20 : 0x00), 0x00, static_cast<std::uint8_t>(data.size() + 2),
            result};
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
        const Bytes out = reply(result, data);
        char text[96];
        std::snprintf(text, sizeof text, "command %04x: %zu bytes in, result %02x, %zu bytes out",
                      static_cast<unsigned>(command), payload.size(), static_cast<unsigned>(result), data.size());
        diag_.event(Channel::Syscon, text);
        return out;
    };
    if (tx[end] != checksum(tx.first(end)))
        return finish(sysconresult::bad_checksum, {});

    const ByteSpan asked = tx.first(end + 1);
    const Bytes request(asked.begin(), asked.end());
    if (pending_ && pending_->request == request) {  // the second phase: collect the answer
        const Answer answer = std::move(pending_->answer);
        pending_.reset();
        return finish(answer.result, answer.data);
    }
    Answer answer = run(command, payload);
    if (!two_phase(command) || answer.result == sysconresult::unknown_command)
        return finish(answer.result, answer.data);
    if (pending_ && events_)
        events_("syscon", "command " + hex4(command) + " replaced an answer that was never collected");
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

    switch (command) {
    case 0x0000: return wants(0) ? data({}) : error(sysconresult::bad_argument);
    case 0x0001: return data(le32(p.version));
    case 0x0002: return data(Bytes(p.build.begin(), p.build.end()));
    case 0x0003: return data(p.sleep_factor);
    case 0x0005: return data(le32(p.hardware_info));
    case 0x0006: return p.hardware_info2.empty() ? error(sysconresult::refused) : data(p.hardware_info2);
    case 0x0010: return data(p.wakeup_factor);
    case 0x0100: return data(p.controls_info);
    case 0x0800: return data(p.usb_state);
    case 0x1100: {  // most significant byte first (sl/syscon.c, sceSysconGetSnvsVersionInfo)
        Bytes v = le32(p.snvs_version);
        return data(Bytes(v.rbegin(), v.rend()));
    }
    case 0x0080:  // alert level
    case 0x0190:  // device power
        return wants(2) ? data({}) : error(sysconresult::bad_argument);
    case 0x00B2:  // lifecycle mode
    case 0x0888:  // SD power
        return wants(1) ? data({}) : error(sysconresult::bad_argument);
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
    case 0x00A0:
    case 0x00D0: return handshake(command, payload);
    case 0x00D2: return snvs(payload);
    case 0x0090: return read_store(in_.scratchpad);
    default:
        if (events_) {
            events_("syscon",
                    "unknown command " + hex4(command) + " with " + std::to_string(payload.size()) + " payload bytes");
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
