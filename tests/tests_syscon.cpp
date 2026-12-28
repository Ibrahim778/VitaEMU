// SPI port 0 and the syscon model behind it.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/diagnostics.h"
#include "crypto/crypto.h"
#include "hw/soc/gpio.h"
#include "hw/soc/spi.h"
#include "hw/syscon/syscon_model.h"
#include "test_util.h"

namespace vitaemu {

namespace {

Bytes ramp(std::size_t n, std::uint8_t first) {
    Bytes b(n);
    for (std::size_t i = 0; i < n; i++)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}

struct SysconRig {
    Diagnostics diag;
    Random random = Random::from_seed(Bytes{1, 2, 3});
    std::vector<std::pair<std::string, std::string>> events;
    std::vector<std::pair<unsigned, unsigned>> voltages;
    std::unique_ptr<SysconModel> model;

    explicit SysconRig(SysconProfile profile = {}) {
        SysconInputs in;
        in.profile = std::move(profile);
        in.nvs = Bytes(0xB60, 0);
        for (std::size_t i = 0; i < in.nvs.size(); i++)
            in.nvs[i] = static_cast<std::uint8_t>(i * 5 + (i >> 8));
        in.scratchpad = ramp(0x100, 0x40);
        in.keyset_b = SysconKeyset{ramp(16, 0x10), ramp(16, 0x20), ramp(16, 0x30), ramp(16, 0x40)};
        in.keyset_f = SysconKeyset{ramp(16, 0x50), ramp(16, 0x60), ramp(16, 0x70), ramp(16, 0x80)};
        nvs = in.nvs;
        keyset_b = in.keyset_b;
        keyset_f = in.keyset_f;
        scratchpad = in.scratchpad;
        model = std::make_unique<SysconModel>(
            std::move(in), random, diag,
            [this](const std::string& kind, const std::string& text) { events.emplace_back(kind, text); });
        model->on_voltage = [this](unsigned rail, unsigned code) { voltages.emplace_back(rail, code); };
    }
    Bytes nvs, scratchpad;
    SysconKeyset keyset_b, keyset_f;

    SysconModel::Reply send(std::uint16_t command, ByteSpan payload = {}) const {
        SysconModel::Reply r;
        const Bytes rx = model->exchange(SysconModel::packet(command, payload));
        CHECK(SysconModel::parse_reply(rx, r));
        return r;
    }
    // A two-phase command as second_loader runs one: send, poll until ready, send again.
    SysconModel::Reply two_phase(std::uint16_t command, ByteSpan payload = {}) const {
        const SysconModel::Reply first = send(command, payload);
        CHECK(first.result == sysconresult::accepted && first.data.empty());
        const SysconModel::Reply poll = send(0x0000);
        CHECK(poll.result == sysconresult::ok && (poll.status & 0x20));
        return send(command, payload);
    }
};

TEST(syscon_packet_format) {
    // Request: command low, command high, length (payload + 1), payload, ~sum; padded with 0xFF to a whole word.
    const Bytes a = SysconModel::packet(0x0001, {});
    CHECK(a == (Bytes{0x01, 0x00, 0x01, 0xFD}));
    const Bytes b = SysconModel::packet(0x1082, Bytes{0x80, 0x04, 0x08});
    CHECK(b.size() == 8 && b[0] == 0x82 && b[1] == 0x10 && b[2] == 4 && b[3] == 0x80 && b[4] == 0x04 && b[5] == 0x08);
    CHECK(b[6] == static_cast<std::uint8_t>(~(0x82 + 0x10 + 4 + 0x80 + 0x04 + 0x08)) && b[7] == 0xFF);
    // Reply: status, second status byte, length (data + 2), result, data, ~sum.
    SysconRig rig;
    const Bytes rx = rig.model->exchange(a);
    CHECK(rx.size() == 10 && rx[2] == 6 && rx[3] == sysconresult::ok);
    std::uint8_t sum = 0;
    for (std::size_t i = 0; i < 8; i++)
        sum = static_cast<std::uint8_t>(sum + rx[i]);
    CHECK(rx[8] == static_cast<std::uint8_t>(~sum));
    SysconModel::Reply r;
    CHECK(SysconModel::parse_reply(rx, r) && r.data == (Bytes{0x06, 0x03, 0x00, 0x01}));
    // A reply with a damaged checksum or length does not parse.
    Bytes bad = rx;
    bad[8] ^= 1;
    CHECK(!SysconModel::parse_reply(bad, r));
    bad = rx;
    bad[2] = 1;
    CHECK(!SysconModel::parse_reply(bad, r));
    CHECK(!SysconModel::parse_reply(Bytes{0, 0}, r));
    // The loader pads its 32-byte buffer with 0xFF: the model takes the padded form.
    Bytes padded = a;
    padded.resize(32, 0xFF);
    CHECK(SysconModel::parse_reply(rig.model->exchange(padded), r) && r.data.size() == 4);
    CHECK(!rig.diag.stopped());
}

TEST(syscon_version_and_info) {
    SysconRig rig;
    CHECK(rig.send(0x0001).data == (Bytes{0x06, 0x03, 0x00, 0x01}));
    CHECK(rig.send(0x0005).data == (Bytes{0x00, 0x60, 0x41, 0x00}));
    const SysconModel::Reply build = rig.send(0x0002);
    CHECK(build.result == sysconresult::ok && build.data.size() == 12);
    for (std::uint8_t c : build.data)
        CHECK(c >= '0' && c <= '9');
    CHECK(rig.send(0x0010).data == (Bytes{0x14, 0xFF}));
    CHECK(rig.send(0x0800).data == (Bytes{0x40, 0x00}));
    CHECK(rig.send(0x0100).data.size() == 4 && rig.send(0x0003).data.size() == 4);
    // Hardware info 2 does not exist on this board: an error, which the loader takes
    // as "all zero" (sl/kbl_param.c:234). Not an unknown command: no event.
    const SysconModel::Reply info2 = rig.send(0x0006);
    CHECK(info2.result == sysconresult::refused && info2.data.empty());
    // A board that has it.
    SysconProfile with_info2;
    with_info2.hardware_info2 = Bytes(16, 0x11);
    SysconRig newer(with_info2);
    CHECK(newer.send(0x0006).result == sysconresult::ok && newer.send(0x0006).data == Bytes(16, 0x11));
    // The storage version comes most significant byte first.
    CHECK(rig.send(0x1100).data == (Bytes{0x00, 0x00, 0x36, 0x00}));
    // None of these is two-phase, and the status byte stays clear of "ready" and of bit 6.
    CHECK((rig.send(0x0001).status & 0x60) == 0 && (rig.send(0x0000).status & 0x60) == 0);
    // Another board.
    SysconProfile other;
    other.version = 0x0100060D;
    other.hardware_info = 0x00406000;
    SysconRig retail(other);
    CHECK(retail.send(0x0001).data == (Bytes{0x0D, 0x06, 0x00, 0x01}));
    CHECK(retail.send(0x0005).data == (Bytes{0x00, 0x60, 0x40, 0x00}));
    CHECK(rig.events.empty() && !rig.diag.stopped());
}

TEST(syscon_two_phase) {
    SysconRig rig;
    // Alert level, as syscon init sends it.
    CHECK(rig.two_phase(0x0080, Bytes{0x12, 0x00}).result == sysconresult::ok);
    // After the answer is collected, "ready" is gone.
    CHECK((rig.send(0x0000).status & 0x20) == 0);
    // Polling before anything was sent shows nothing ready.
    SysconRig fresh;
    CHECK((fresh.send(0x0000).status & 0x20) == 0);
    // Rail voltages reach whoever listens, once, when the command is accepted.
    CHECK(rig.two_phase(0x088E, Bytes{0x01, 0x22}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x088E, Bytes{0x02, 0x29}).data.empty());
    CHECK(rig.voltages == (std::vector<std::pair<unsigned, unsigned>>{{1, 0x22}, {2, 0x29}}));
    CHECK(rig.two_phase(0x0888, Bytes{0x01}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x00B2, Bytes{0x01}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0190, Bytes{0x01, 0x00}).result == sysconresult::ok);
    // Which commands are two-phase follows the loader's own rule (sl/syscon.c:296-301):
    // bit 7 of the command's low byte.
    for (const int single : {0x0000, 0x0001, 0x0002, 0x0003, 0x0005, 0x0010, 0x0100, 0x0800, 0x1100})
        CHECK(rig.send(static_cast<std::uint16_t>(single)).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0080, Bytes{0x12}).result == sysconresult::bad_argument);  // a payload of the wrong length
    // Polling several times changes nothing; the answer is still there.
    CHECK(rig.send(0x0080, Bytes{0x12, 0x00}).result == sysconresult::accepted);
    for (int i = 0; i < 3; i++)
        CHECK(rig.send(0x0000).status & 0x20);
    CHECK(rig.send(0x0080, Bytes{0x12, 0x00}).result == sysconresult::ok);
    // A different request while one waits replaces it (and says so).
    CHECK(rig.send(0x0080, Bytes{0x12, 0x00}).result == sysconresult::accepted);
    const std::size_t before = rig.events.size();
    CHECK(rig.send(0x0888, Bytes{0x01}).result == sysconresult::accepted);
    CHECK(rig.events.size() == before + 1 && rig.events.back().first == "syscon");
    CHECK(rig.send(0x0888, Bytes{0x01}).result == sysconresult::ok);
    CHECK(!rig.diag.stopped());
}

TEST(syscon_nvs_and_scratchpad_reads) {
    SysconRig rig;
    const auto nvs = [&](std::uint32_t offset, std::uint32_t size) {
        return rig.two_phase(0x1082, Bytes{static_cast<std::uint8_t>(offset), static_cast<std::uint8_t>(offset >> 8),
                                           static_cast<std::uint8_t>(size)});
    };
    const auto pad = [&](std::uint32_t offset, std::uint32_t size) {
        return rig.two_phase(0x0090, Bytes{static_cast<std::uint8_t>(offset), static_cast<std::uint8_t>(offset >> 8),
                                           static_cast<std::uint8_t>(size)});
    };
    for (const auto& [offset, size] : std::vector<std::pair<std::uint32_t, std::uint32_t>>{
             {0x480, 8}, {0x4A0, 1}, {0x400, 0x20}, {0x000, 0x20}, {0x2A0, 0x20}, {0xB40, 0x20}}) {
        const SysconModel::Reply r = nvs(offset, size);
        CHECK(r.result == sysconresult::ok);
        CHECK(r.data == Bytes(rig.nvs.begin() + offset, rig.nvs.begin() + offset + size));
    }
    CHECK(pad(0x0C, 4).data == Bytes(rig.scratchpad.begin() + 0x0C, rig.scratchpad.begin() + 0x10));
    CHECK(pad(0xE0, 0x20).data == Bytes(rig.scratchpad.begin() + 0xE0, rig.scratchpad.end()));
    // Past the end of either store, or longer than a packet carries: an error, no data.
    for (const SysconModel::Reply& r :
         {nvs(0xB60, 1), nvs(0xB50, 0x20), nvs(0, 0), nvs(0, 0x21), pad(0xF0, 0x20), pad(0x100, 1)})
        CHECK(r.result == sysconresult::bad_argument && r.data.empty());
    // A request of the wrong length.
    CHECK(rig.two_phase(0x1082, Bytes{0x00, 0x00}).result == sysconresult::bad_argument);
    CHECK(!rig.diag.stopped());
}

// What the model does with a request it cannot take. (The loader's own resend path
// needs a faulty reply, which the model never produces: not exercised.)
TEST(syscon_bad_requests) {
    SysconRig rig;
    // A request whose checksum is wrong gets an error result, never data.
    Bytes bad = SysconModel::packet(0x0001, {});
    bad[3] ^= 0x10;
    SysconModel::Reply r;
    CHECK(SysconModel::parse_reply(rig.model->exchange(bad), r));
    CHECK(r.result == sysconresult::bad_checksum && r.data.empty());
    // The same goes for a two-phase command: nothing is accepted, nothing becomes ready.
    bad = SysconModel::packet(0x1082, Bytes{0x80, 0x04, 0x08});
    bad[6] ^= 1;
    CHECK(SysconModel::parse_reply(rig.model->exchange(bad), r) && r.result == sysconresult::bad_checksum);
    CHECK((rig.send(0x0000).status & 0x20) == 0);
    // Sent again correctly, it works.
    CHECK(rig.send(0x0001).data.size() == 4);
    // Something that is not a packet at all stops the run: the SoC side never sends one.
    for (const Bytes& junk : {Bytes{}, Bytes{0x01}, Bytes{0x01, 0x00, 0x00, 0xFE}, Bytes{0x01, 0x00, 0x09, 0x00}}) {
        SysconRig other;
        CHECK(other.model->exchange(junk).empty());
        CHECK(other.diag.stopped() && other.diag.report().kind == "syscon");
    }
    CHECK(!rig.diag.stopped());
}

TEST(syscon_unknown_command) {
    SysconRig rig;
    const SysconModel::Reply r = rig.send(0x0114);
    CHECK(r.result == sysconresult::unknown_command && r.data.empty());
    CHECK(rig.events.size() == 1 && rig.events[0].first == "syscon");
    CHECK(rig.events[0].second.find("0114") != std::string::npos);
    // The payload is not echoed anywhere.
    const SysconModel::Reply w = rig.send(0x0092, Bytes{0xA5, 0x5A, 0xC3, 0x3C});
    CHECK(w.result == sysconresult::unknown_command);
    for (const char* piece : {"a5", "A5", "5a", "5A", "c3", "C3", "3c", "3C"})
        CHECK(rig.events[1].second.find(piece) == std::string::npos);
    CHECK(rig.events[1].second.find("0092") != std::string::npos &&
          rig.events[1].second.find("4") != std::string::npos);
    CHECK(!rig.diag.stopped());
}

TEST(syscon_kernel_internal_commands) {
    SysconProfile profile;
    profile.multi_connector_info = 0x12345678;
    SysconRig rig(profile);
    // The kernel's command-completion probe must return four bytes, even when
    // there is no completion list to report.
    CHECK(rig.send(0x0004).result == sysconresult::ok && rig.send(0x0004).data == Bytes(4, 0));
    CHECK(rig.send(0x0103).data == (Bytes{0x78, 0x56, 0x34, 0x12}));
    // HDMI CEC power is a two-phase write whose protocol payload is one byte
    // (the packet's length field includes the length byte itself).
    CHECK(rig.two_phase(0x0886, Bytes{0x00}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0886, Bytes{0x00, 0x00}).result == sysconresult::bad_argument);
    CHECK(rig.send(0x0900).result == sysconresult::ok && rig.send(0x0900, Bytes(32, 0)).result == sysconresult::ok);
    CHECK(rig.send(0x0011).data == Bytes(4, 0));
    CHECK(rig.send(0x0012).data == Bytes(4, 0));
    CHECK(rig.send(0x0104).data == Bytes(8, 0));
    CHECK(rig.two_phase(0x0380).data == Bytes(8, 0));
    CHECK(rig.two_phase(0x0387, Bytes(8, 0)).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0381, Bytes(4, 0)).result == sysconresult::ok);
    CHECK(rig.send(0x0301).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0081, Bytes(4, 0)).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0082, Bytes(5, 0)).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0091, Bytes{0x04, 0x00, 0x02, 0xAA, 0x55}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0090, Bytes{0x04, 0x00, 0x02}).data == (Bytes{0xAA, 0x55}));
    CHECK(rig.two_phase(0x0093, Bytes(27, 0)).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0887, Bytes{0}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x088F, Bytes{0, 0}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x1080, Bytes{0}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x1083, Bytes{0x08, 0x00, 0x04, 1, 2, 3, 4}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x1082, Bytes{0x08, 0x00, 0x04}).data == (Bytes{1, 2, 3, 4}));
    CHECK(rig.two_phase(0x00D3, Bytes(48, 0)).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0980).data == Bytes(6, 0));
    CHECK(rig.two_phase(0x03A7).data == Bytes(2, 0));
    CHECK(rig.two_phase(0x03B7).data == Bytes(2, 0));
    CHECK(rig.two_phase(0x088A, Bytes{0}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0893, Bytes{0, 0}).result == sysconresult::ok);
    CHECK(rig.two_phase(0x0180, Bytes{0}).result == sysconresult::ok);
    CHECK(rig.events.empty() && !rig.diag.stopped());
}

TEST(syscon_power_off_ends_run) {
    SysconRig rig;
    CHECK(!rig.model->powered_off());
    CHECK(rig.send(0x00C0, Bytes{0x00, 0xFF, 0xFF, 0xFF}).result == sysconresult::accepted);
    CHECK(rig.model->powered_off());
    CHECK(rig.diag.stopped() && rig.diag.report().kind == "power off");
}

TEST(syscon_traces_lengths_only) {
    SysconRig rig;
    std::vector<std::string> lines;
    rig.diag.set_sink([&](const std::string& line) { lines.push_back(line); });
    rig.diag.enable(Channel::Syscon, true);
    rig.two_phase(0x1082, Bytes{0x80, 0x04, 0x08});
    CHECK(lines.size() >= 3);
    bool named = false;
    for (const std::string& line : lines) {
        named = named || line.find("1082") != std::string::npos;
        // Offsets, sizes and data never appear: only the command and lengths.
        CHECK(line.find("80 04") == std::string::npos && line.find("0480") == std::string::npos);
    }
    CHECK(named);
}

// ---------------------------------------------------------------- SPI port 0

struct SpiRig {
    Spi spi;
    std::vector<Bytes> sent;
    std::vector<bool> ready;
    Bytes answer = {0x00, 0x00, 0x02, 0x00, 0xFD};
    SpiRig() {
        spi.on_transfer = [this](ByteSpan tx) {
            sent.emplace_back(tx.begin(), tx.end());
            return answer;
        };
        spi.on_ready = [this](bool level) { ready.push_back(level); };
    }
    std::uint32_t r(Addr o) { return spi.read(o, 4); }
    void w(Addr o, std::uint32_t v) { spi.write(o, 4, v); }
};

TEST(spi_fifo_registers) {
    SpiRig rig;
    rig.w(0x20, 0);  // mode, as syscon init writes it
    CHECK(rig.r(0x28) == 0 && rig.r(0x2C) == 0);
    rig.w(0x24, 0x600);
    CHECK((rig.r(0x24) & 0x200) == 0);
    rig.w(0x04, 0x0001);
    rig.w(0x04, 0xFD01);
    CHECK(rig.r(0x2C) == 2 && rig.r(0x28) == 0);
    rig.w(0x08, 0);
    rig.w(0x10, 1);
    CHECK(rig.r(0x10) == 1);
    // Nothing moves until the request line rises.
    CHECK(rig.sent.empty() && rig.ready.empty());
    // Other widths, other offsets, an empty receive FIFO: faults.
    CHECK(throws<UnmappedOffset>([&] { rig.spi.read(0x28, 2); }));
    CHECK(throws<UnmappedOffset>([&] { rig.spi.write(0x04, 1, 0); }));
    CHECK(throws<UnmappedOffset>([&] { rig.r(0x0C); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x30, 0); }));
    CHECK(throws<UnmappedOffset>([&] { rig.r(0x00); }));
    // A mode or control value the loader never writes is not modelled.
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x20, 3); }));
    CHECK(throws<UnmappedOffset>([&] { rig.w(0x08, 1); }));
    // Reset empties everything.
    rig.spi.reset();
    CHECK(rig.r(0x2C) == 0 && rig.r(0x10) == 0);
}

TEST(spi_transfer_on_request_line) {
    SpiRig rig;
    rig.w(0x04, 0x0001);
    rig.w(0x04, 0xFD01);
    rig.w(0x08, 0);
    rig.w(0x10, 1);
    rig.spi.request(true);
    CHECK(rig.sent.size() == 1 && rig.sent[0] == (Bytes{0x01, 0x00, 0x01, 0xFD}));
    CHECK(rig.ready == (std::vector<bool>{true}) && rig.spi.transfers() == 1);
    CHECK(rig.r(0x2C) == 0 && rig.r(0x28) == 3);  // five bytes: three words, the last padded
    CHECK(rig.r(0x00) == 0x0000);
    CHECK(rig.r(0x00) == 0x0002 && rig.r(0x28) == 1);
    CHECK(rig.r(0x00) == 0xFFFD && rig.r(0x28) == 0);
    // Holding the line high does nothing more; dropping it withdraws "ready".
    rig.spi.request(true);
    CHECK(rig.sent.size() == 1);
    rig.spi.request(false);
    CHECK(rig.ready == (std::vector<bool>{true, false}));
    rig.w(0x10, 0);
    // With the port disabled a rising line transfers nothing.
    rig.w(0x04, 0x1234);
    rig.spi.request(true);
    CHECK(rig.sent.size() == 1 && rig.r(0x2C) == 1 && rig.ready.size() == 2);
    rig.spi.request(false);
    // The loader's own sequence, with the GPIO port in between: clear, load, enable, set.
    Gpio gpio(0, {});
    gpio.on_output = [&](unsigned pin, bool level) {
        if (pin == 3)
            rig.spi.request(level);
    };
    rig.spi.on_ready = [&](bool level) { gpio.set_input(4, !level); };
    gpio.set_input(4, true);
    gpio.write(0x0C, 4, 1u << 3);
    gpio.write(0x00, 4, 1u << 3);  // pin 3 an output, pin 4 an input
    gpio.write(0x14, 4, 3u << 8);  // pin 4: interrupt mode 3
    gpio.write(0x1C, 4, 0);
    for (Addr o = 0x38; o <= 0x48; o += 4)
        gpio.write(o, 4, 1u << 4);  // acknowledge
    rig.spi.reset();
    rig.w(0x24, 0x600);
    rig.w(0x04, 0x0001);
    rig.w(0x04, 0xFD01);
    rig.w(0x08, 0);
    rig.w(0x10, 1);
    CHECK((gpio.read(0x38, 4) & 0x10) == 0);
    gpio.write(0x08, 4, 1u << 3);
    CHECK(rig.sent.size() == 2);
    CHECK(gpio.read(0x38, 4) & 0x10);  // the answer is announced on pin 4
    gpio.write(0x0C, 4, 1u << 3);
    for (Addr o = 0x38; o <= 0x48; o += 4)
        gpio.write(o, 4, 1u << 4);
    CHECK((gpio.read(0x38, 4) & 0x10) == 0 && rig.r(0x28) == 3);
}

// ---------------------------------------------------------------- handshakes and SNVS
// The SoC side below follows second_loader (sl/handshake.c, sl/snvs.c): AES-128-CBC
// with a zero IV throughout.

const Bytes kZeroIv(16, 0);

Bytes handshake_packet(std::uint8_t step, std::uint8_t slot, ByteSpan body = {}) {
    Bytes p(40, 0);
    p[0] = 0x30;
    p[1] = step;
    p[3] = slot;
    if (step == 2)
        p[4] = 1;  // the revision word second_loader sends
    std::ranges::copy(body, p.begin() + 8);
    return p;
}

struct Session {
    Bytes challenge, host_random, key;
    bool ok = false;
};

// Steps 0 to 3 as the loader runs them. `tamper` flips a bit of the given body byte of step 2.
Session run_handshake(SysconRig& rig, std::uint16_t command, std::uint8_t slot, const SysconKeyset& keys,
                      int tamper = -1) {
    Session s;
    const SysconModel::Reply chal = rig.two_phase(command, handshake_packet(0, slot));
    CHECK(chal.result == sysconresult::ok && chal.data.size() == 40);
    CHECK(chal.data[0] == 0x30 && chal.data[1] == 1 && chal.data[2] == 0 && chal.data[3] == slot);
    s.challenge.assign(chal.data.begin() + 8, chal.data.begin() + 16);
    s.host_random = ramp(8, 0xC1);
    Bytes plain = s.host_random;
    plain.insert(plain.end(), s.challenge.begin(), s.challenge.end());
    plain.insert(plain.end(), keys.data.begin(), keys.data.end());
    if (tamper >= 0)
        plain[tamper] ^= 1;
    const SysconModel::Reply verify =
        rig.two_phase(command, handshake_packet(2, slot, aes_cbc_encrypt(keys.key_a, kZeroIv, plain)));
    CHECK(verify.result == sysconresult::ok && verify.data.size() == 40);
    CHECK(verify.data[0] == 0x30 && verify.data[1] == 3 && verify.data[3] == slot);
    if (verify.data[2] != 0)
        return s;
    const Bytes back = aes_cbc_decrypt(keys.key_b, kZeroIv, ByteSpan(verify.data).subspan(8, 32));
    s.ok = std::equal(s.challenge.begin(), s.challenge.end(), back.begin()) &&
           std::equal(s.host_random.begin(), s.host_random.end(), back.begin() + 8);
    Bytes seed = s.challenge;
    seed.insert(seed.end(), s.host_random.begin(), s.host_random.end());
    s.key = aes_cbc_encrypt(keys.master, kZeroIv, seed);
    return s;
}

TEST(syscon_handshake_0b) {
    SysconRig rig;
    const Session a = run_handshake(rig, 0x00A0, 0x0B, rig.keyset_b);
    CHECK(a.ok && a.challenge != Bytes(8, 0));
    // A new handshake draws a new challenge.
    const Session b = run_handshake(rig, 0x00A0, 0x0B, rig.keyset_b);
    CHECK(b.ok && b.challenge != a.challenge);
    // A reply made with the wrong key, a wrong challenge or wrong closing data is
    // answered with the authentication-failure status (0x10), never with a verification.
    SysconRig wrong;
    CHECK(!run_handshake(wrong, 0x00A0, 0x0B, wrong.keyset_f).ok);
    for (int byte : {0, 8, 15, 16, 31}) {
        SysconRig t;
        const SysconModel::Reply chal = t.two_phase(0x00A0, handshake_packet(0, 0x0B));
        Bytes plain = ramp(8, 0xC1);
        plain.insert(plain.end(), chal.data.begin() + 8, chal.data.begin() + 16);
        plain.insert(plain.end(), t.keyset_b.data.begin(), t.keyset_b.data.end());
        plain[byte] ^= 0x80;
        const SysconModel::Reply v =
            t.two_phase(0x00A0, handshake_packet(2, 0x0B, aes_cbc_encrypt(t.keyset_b.key_a, kZeroIv, plain)));
        // The host's own random (bytes 0-7) is free; everything else is checked.
        CHECK(v.data.size() == 40 && v.data[1] == 3 && (v.data[2] == 0x10) == (byte >= 8));
        if (byte >= 8)
            CHECK(Bytes(v.data.begin() + 8, v.data.end()) == Bytes(32, 0));
    }
    // A challenge answers once: the same good reply sent again is an authentication failure.
    {
        SysconRig replay;
        const SysconModel::Reply chal = replay.two_phase(0x00A0, handshake_packet(0, 0x0B));
        Bytes plain = ramp(8, 0xC1);
        plain.insert(plain.end(), chal.data.begin() + 8, chal.data.begin() + 16);
        plain.insert(plain.end(), replay.keyset_b.data.begin(), replay.keyset_b.data.end());
        const Bytes reply = handshake_packet(2, 0x0B, aes_cbc_encrypt(replay.keyset_b.key_a, kZeroIv, plain));
        CHECK(replay.two_phase(0x00A0, reply).data[2] == 0);
        CHECK(replay.two_phase(0x00A0, reply).data[2] == 0x10);
    }
    // Step 2 with no step 0 before it; a step that does not exist; the other command's slot.
    SysconRig order;
    CHECK(order.two_phase(0x00A0, handshake_packet(2, 0x0B, Bytes(32, 1))).data[2] == 0x10);
    CHECK(order.two_phase(0x00A0, handshake_packet(6, 0x0B)).result == sysconresult::bad_argument);
    CHECK(order.two_phase(0x00A0, handshake_packet(0, 0x0F)).result == sysconresult::bad_argument);
    CHECK(order.two_phase(0x00D0, handshake_packet(0, 0x0B)).result == sysconresult::bad_argument);
    CHECK(order.two_phase(0x00A0, Bytes(39, 0)).result == sysconresult::bad_argument);
    Bytes bad_magic = handshake_packet(0, 0x0B);
    bad_magic[0] = 0x31;
    CHECK(order.two_phase(0x00A0, bad_magic).result == sysconresult::bad_argument);
    CHECK(!rig.diag.stopped() && !order.diag.stopped() && rig.events.empty());
    // Keyset 0xB needs no master key: command 0xA0 derives no session (the key page
    // does not name one for it).
    {
        SysconRig nomaster;
        SysconInputs in{{}, Bytes(0xB60, 0), Bytes(0x100, 0), nomaster.keyset_b, nomaster.keyset_f};
        in.keyset_b.master.clear();
        nomaster.model = std::make_unique<SysconModel>(std::move(in), nomaster.random, nomaster.diag);
        CHECK(run_handshake(nomaster, 0x00A0, 0x0B, nomaster.keyset_b).ok && !nomaster.diag.stopped());
    }
    // Keyset 0xF does need one.
    {
        SysconRig nomaster;
        SysconInputs in{{}, Bytes(0xB60, 0), Bytes(0x100, 0), nomaster.keyset_b, nomaster.keyset_f};
        in.keyset_f.master.clear();
        nomaster.model = std::make_unique<SysconModel>(std::move(in), nomaster.random, nomaster.diag);
        (void)nomaster.model->exchange(SysconModel::packet(0x00D0, handshake_packet(0, 0x0F)));
        CHECK(nomaster.diag.stopped() && nomaster.diag.report().detail.find("0xF") != std::string::npos);
    }
    // Without the keys there is no handshake to model: the run stops and says which keys.
    SysconRig none;
    none.model = std::make_unique<SysconModel>(SysconInputs{{}, Bytes(0xB60, 0), Bytes(0x100, 0), {}, {}}, none.random,
                                               none.diag);
    (void)none.model->exchange(SysconModel::packet(0x00A0, handshake_packet(0, 0x0B)));
    CHECK(none.diag.stopped() && none.diag.report().kind == "syscon" &&
          none.diag.report().detail.find("0xB") != std::string::npos);
}

// The third round of the 0xF handshake: 16 bytes under the session key come back under it.
bool finish_handshake_f(SysconRig& rig, const Session& s) {
    Bytes plain = ramp(16, 0x77);
    plain.resize(32, 0);
    const SysconModel::Reply fin =
        rig.two_phase(0x00D0, handshake_packet(4, 0x0F, aes_cbc_encrypt(s.key, kZeroIv, plain)));
    if (fin.data.size() != 40 || fin.data[0] != 0x30 || fin.data[1] != 5 || fin.data[2] != 0 || fin.data[3] != 0x0F)
        return false;
    const Bytes back = aes_cbc_decrypt(s.key, kZeroIv, ByteSpan(fin.data).subspan(8, 32));
    return std::equal(plain.begin(), plain.begin() + 16, back.begin());
}

Bytes snvs_request(const Session& s, std::uint32_t offset, std::uint32_t seq, bool good_sum = true) {
    Bytes p(16, 0);
    p[0] = static_cast<std::uint8_t>(offset);
    p[1] = static_cast<std::uint8_t>(offset >> 8);
    p[2] = 0x20;
    for (int i = 0; i < 4; i++)
        p[4 + i] = static_cast<std::uint8_t>(seq >> (8 * i));
    std::uint16_t sum = 0;
    for (int i = 0; i < 14; i++)
        sum = static_cast<std::uint16_t>(sum + p[i]);
    sum = static_cast<std::uint16_t>(~sum + (good_sum ? 0 : 1));
    p[14] = static_cast<std::uint8_t>(sum);
    p[15] = static_cast<std::uint8_t>(sum >> 8);
    return aes_cbc_encrypt(s.key, kZeroIv, p);
}

TEST(syscon_handshake_0f_and_snvs) {
    SysconRig rig;
    // No session yet: sealed storage is refused.
    Session none;
    none.key = Bytes(16, 0);
    CHECK(rig.two_phase(0x00D2, snvs_request(none, 0, 1)).result == sysconresult::refused);
    const Session s = run_handshake(rig, 0x00D0, 0x0F, rig.keyset_f);
    CHECK(s.ok);
    // The session is not usable before the third round.
    CHECK(rig.two_phase(0x00D2, snvs_request(s, 0, 1)).result == sysconresult::refused);
    CHECK(finish_handshake_f(rig, s));
    // Reads: the reply repeats the offset and the sequence number and carries the
    // 32 stored bytes (still sealed with the console's own keys) and a checksum.
    for (const auto& [sector, seq] :
         std::vector<std::pair<std::uint32_t, std::uint32_t>>{{0, 0x12345678}, {1, 0x12345679}, {31, 7}}) {
        const SysconModel::Reply r = rig.two_phase(0x00D2, snvs_request(s, sector * 0x20, seq));
        CHECK(r.result == sysconresult::ok && r.data.size() == 48);
        const Bytes plain = aes_cbc_decrypt(s.key, kZeroIv, r.data);
        std::uint16_t sum = 0;
        for (int i = 0; i < 46; i++)
            sum = static_cast<std::uint16_t>(sum + plain[i]);
        CHECK(static_cast<std::uint16_t>(~sum) == (plain[46] | (plain[47] << 8)));
        CHECK((plain[0] | (std::uint32_t{plain[1]} << 8)) == sector * 0x20);
        CHECK((plain[4] | (plain[5] << 8) | (plain[6] << 16) | (std::uint32_t{plain[7]} << 24)) == seq);
        CHECK(Bytes(plain.begin() + 14, plain.begin() + 46) ==
              Bytes(rig.nvs.begin() + sector * 0x20, rig.nvs.begin() + sector * 0x20 + 0x20));
    }
    // A request with a bad checksum, past the sealed area, of another length, or under
    // another key is refused, and nothing is returned.
    CHECK(rig.two_phase(0x00D2, snvs_request(s, 0, 9, false)).result == sysconresult::refused);
    CHECK(rig.two_phase(0x00D2, snvs_request(s, 0x400, 9)).result == sysconresult::refused);
    CHECK(rig.two_phase(0x00D2, snvs_request(none, 0, 9)).result == sysconresult::refused);
    CHECK(rig.two_phase(0x00D2, Bytes(15, 0)).result == sysconresult::bad_argument);
    CHECK(rig.two_phase(0x00D2, snvs_request(none, 0, 9)).data.empty());
    // A new handshake ends the old session.
    const Session again = run_handshake(rig, 0x00D0, 0x0F, rig.keyset_f);
    CHECK(again.ok && rig.two_phase(0x00D2, snvs_request(s, 0, 1)).result == sysconresult::refused);
    CHECK(finish_handshake_f(rig, again) &&
          rig.two_phase(0x00D2, snvs_request(again, 0, 1)).result == sysconresult::ok);
    // The third round under a wrong key is an authentication failure, and no session opens.
    SysconRig bad;
    Session t = run_handshake(bad, 0x00D0, 0x0F, bad.keyset_f);
    Session forged = t;
    forged.key = Bytes(16, 0x44);
    CHECK(!finish_handshake_f(bad, forged));
    CHECK(bad.two_phase(0x00D2, snvs_request(t, 0, 1)).result == sysconresult::refused);
    // The last round answers once too: sent again it fails, and the session it opened ends.
    {
        SysconRig replay;
        const Session rs = run_handshake(replay, 0x00D0, 0x0F, replay.keyset_f);
        CHECK(finish_handshake_f(replay, rs) && !finish_handshake_f(replay, rs));
        CHECK(replay.two_phase(0x00D2, snvs_request(rs, 0, 1)).result == sysconresult::refused);
    }
    // The 0xB handshake opens no session either.
    SysconRig b;
    const Session sb = run_handshake(b, 0x00A0, 0x0B, b.keyset_b);
    // ... and has no third round.
    CHECK(b.two_phase(0x00A0, handshake_packet(4, 0x0B, Bytes(32, 0))).result == sysconresult::bad_argument);
    CHECK(sb.ok && b.two_phase(0x00D2, snvs_request(sb, 0, 1)).result == sysconresult::refused);
    CHECK(!rig.diag.stopped());
}

TEST(syscon_handshake_traces) {
    SysconRig rig;
    std::vector<std::string> lines;
    rig.diag.set_sink([&](const std::string& line) { lines.push_back(line); });
    rig.diag.enable(Channel::Syscon, true);
    const Session s = run_handshake(rig, 0x00D0, 0x0F, rig.keyset_f);
    CHECK(finish_handshake_f(rig, s));
    CHECK(rig.two_phase(0x00D2, snvs_request(s, 0x20, 5)).result == sysconresult::ok);
    CHECK(lines.size() >= 12);
    // Nothing but command numbers, lengths and results: every line has the one shape.
    for (const std::string& line : lines) {
        CHECK(line.find("command 00") != std::string::npos && line.find(" bytes in, result ") != std::string::npos &&
              line.size() < 80);
    }
}

}  // namespace

}  // namespace vitaemu
