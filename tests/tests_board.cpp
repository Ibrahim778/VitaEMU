// The buses of the board and what is on them, and the DMA controllers.
// docs/hardware/lowio-blocks.md, display.md, touch.md, audio.md, dmac.md.
#include <memory>
#include <vector>

#include "crypto/crypto.h"
#include "hw/board/audio_codec.h"
#include "hw/board/oled_panel.h"
#include "hw/board/touch_panel.h"
#include "hw/register_list.h"
#include "hw/soc/dmac.h"
#include "hw/soc/i2c.h"
#include "hw/soc/spi_master.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

// Remembers what is said to it, and answers with a count.
struct Talker : I2cDevice {
    std::string said;
    std::uint8_t next = 0x40;
    void start(bool read) override { said += read ? "R" : "W"; }
    void write(std::uint8_t byte) override { said += "." + std::to_string(byte); }
    std::uint8_t read() override { return next++; }
    void stop() override { said += "|"; }
};

void i2c_talks() {
    Diagnostics diag;
    I2c bus(0, diag);
    const auto device = std::make_shared<Talker>();
    bus.attach(0x1A, device);
    CHECK(throws<std::logic_error>([&] { bus.attach(0x1A, device); }) && throws<std::logic_error>([&] { bus.attach(0x80, device); }));
    std::vector<bool> line;
    bus.on_interrupt = [&](bool level) { line.push_back(level); };
    bus.write(0x10, 4, 0x1A);
    bus.write(0x2C, 4, 0);  // no interrupt is masked
    bus.write(0x00, 4, 7);
    bus.write(0x00, 4, 8);
    CHECK(bus.read(0x20, 4) == 2);
    bus.write(0x14, 4, 0x202);
    CHECK(device->said == "W.7.8" && bus.read(0x28, 4) == 1 && bus.read(0x24, 4) == 2 && line == std::vector<bool>{true});
    bus.write(0x28, 4, 1);
    CHECK((line == std::vector<bool>{true, false}));
    bus.write(0x14, 4, 0x213);  // after a start that is repeated
    CHECK(device->said == "W.7.8R" && bus.read(0x20, 4) == 0x200 && bus.read(0x24, 4) == 0x200);
    CHECK(bus.read(0x04, 4) == 0x40 && bus.read(0x04, 4) == 0x41 && throws<UnmappedOffset>([&] { bus.read(0x04, 4); }));
    bus.write(0x14, 4, 0x04);
    CHECK(device->said == "W.7.8R|" && bus.read(0x28, 4) == 5);
    // Nobody at that address
    bus.write(0x28, 4, 0xF);
    bus.write(0x10, 4, 0x33);
    bus.write(0x00, 4, 1);
    bus.write(0x14, 4, 0x102);
    CHECK(bus.read(0x28, 4) == 2 && bus.read(0x24, 4) == 0 && !diag.stopped());
    bus.write(0x14, 4, 0x06);
    CHECK(diag.stopped());
}

struct Echo : SpiDevice {
    std::string said;
    void begin() override { said += "<"; }
    std::uint32_t exchange(std::uint32_t word) override { return word + 1; }
    void end() override { said += ">"; }
};

void spi_master_transfers() {
    Diagnostics diag;
    SpiMaster spi(1, 8, diag);
    const auto device = std::make_shared<Echo>();
    spi.attach(device);
    std::vector<bool> line;
    spi.on_interrupt = [&](bool level) { line.push_back(level); };
    spi.write(0x04, 4, 0x10);
    spi.write(0x04, 4, 0xFF);
    CHECK(spi.read(0x2C, 4) == 2 && spi.read(0x28, 4) == 0);  // nothing goes before it is started
    spi.write(0x1C, 4, 2);
    spi.write(0x20, 4, 1);
    spi.write(0x08, 4, 1);
    spi.write(0x10, 4, 1);
    CHECK(device->said == "<" && spi.read(0x2C, 4) == 0 && spi.read(0x28, 4) == 2 && line == std::vector<bool>{true});
    CHECK(spi.read(0x00, 4) == 0x11 && spi.read(0x00, 4) == 0x00);
    CHECK((line == std::vector<bool>{true, false}) && spi.read(0x24, 4) == 0);
    CHECK(spi.read(0x00, 4) == 0 && spi.read(0x24, 4) == 0x100);  // read with nothing there
    spi.write(0x24, 4, 0x100);
    spi.write(0x10, 4, 0);
    CHECK(device->said == "<>" && spi.read(0x24, 4) == 0);
    SpiMaster alone(1, 8, diag);
    alone.write(0x08, 4, 1);
    alone.write(0x10, 4, 1);
    alone.write(0x04, 4, 0);
    CHECK(alone.read(0x00, 4) == 0xFF && !diag.stopped());
}

// Units of nine bits, each with its bits the other way round, packed into words of 16.
std::vector<std::uint8_t> say(OledPanel& panel, const std::vector<std::uint32_t>& units) {
    std::vector<bool> out, in;
    for (const std::uint32_t u : units)
        for (int bit = 8; bit >= 0; bit--)
            out.push_back(u >> bit & 1);
    while (out.size() % 16)
        out.push_back(false);
    panel.begin();
    for (std::size_t w = 0; w < out.size() / 16; w++) {
        std::uint32_t word = 0;
        for (unsigned i = 0; i < 16; i++)
            word |= std::uint32_t{out[16 * w + i]} << i;
        const std::uint32_t back = panel.exchange(word);
        for (unsigned i = 0; i < 16; i++)
            in.push_back(back >> i & 1);
    }
    panel.end();
    std::vector<std::uint8_t> bytes;
    for (std::size_t u = 0; u < units.size(); u++) {
        unsigned v = 0;
        for (unsigned i = 1; i < 9; i++)
            v = v << 1 | in[9 * u + i];
        bytes.push_back(static_cast<std::uint8_t>(v));
    }
    return bytes;
}

void oled_panel_commands() {
    Diagnostics diag;
    OledPanel panel(diag);
    say(panel, {0x011});
    CHECK(!panel.awake());  // without power it hears nothing
    panel.power(true);
    say(panel, {0x011});
    say(panel, {0x029});
    CHECK(panel.awake() && panel.shown());
    say(panel, {0x0B1, 0x101, 0x129});  // parameters are not commands
    say(panel, {0x028});
    CHECK(panel.awake() && !panel.shown());
    say(panel, {0x029});
    panel.power(false);
    CHECK(!panel.awake() && !panel.shown() && !diag.stopped());
    panel.power(true);
    say(panel, {0x099});
    CHECK(diag.stopped());
}

struct Finger {
    Diagnostics diag;
    TouchPanel panel{0, diag};
    Bytes read(std::uint32_t at, std::size_t count) {
        panel.select(true);
        panel.exchange(static_cast<std::uint8_t>(at << 1 | 1));
        panel.exchange(static_cast<std::uint8_t>(at >> 7));
        Bytes out;
        for (std::size_t n = 0; n < count; n++)
            out.push_back(panel.exchange(0));
        panel.select(false);
        return out;
    }
    void write(std::uint32_t at, std::uint8_t value) {
        panel.select(true);
        panel.exchange(static_cast<std::uint8_t>(at << 1));
        panel.exchange(static_cast<std::uint8_t>(at >> 7));
        panel.exchange(value);
        panel.select(false);
    }
    std::uint32_t object(std::uint8_t type) {
        const std::size_t count = read(6, 1)[0];
        const Bytes table = read(7, 6 * count);
        for (std::size_t n = 0; n < count; n++)
            if (table[6 * n] == type)
                return table[6 * n + 1] | table[6 * n + 2] << 8;
        throw TestFailure("no such object");
    }
};

void touch_panel_registers() {
    Finger f;
    CHECK(f.panel.exchange(1) == 0xFF);  // not selected
    CHECK(f.read(0, 1)[0] == 0x80);
    const std::uint32_t report = f.object(34) + 0x0E;
    CHECK(f.read(report, 1)[0] == 0x80 && f.read(report + 6, 1)[0] == 0x80);
    f.panel.down(1, {1919, 5, 77});
    CHECK((f.read(report + 6, 6) == Bytes{1, 0x7F, 7, 5, 0, 77}));
    f.panel.up(1);
    CHECK(f.read(report + 6, 1)[0] == 0x80);
    // Settings stay until it is told to start again.
    const std::uint32_t power = f.object(7);
    f.write(power, 0x32);
    CHECK(f.read(power, 1)[0] == 0x32);
    f.write(f.object(6), 1);
    CHECK(f.read(power, 1)[0] == 0 && f.read(f.object(6), 1)[0] == 0 && !f.diag.stopped());
    f.write(0, 1);
    CHECK(f.diag.stopped());
    Finger beyond;
    beyond.read(0x3000, 1);
    CHECK(beyond.diag.stopped());
}

void audio_codec_registers() {
    AudioCodec codec;
    codec.start(false);
    for (const int b : {0x01, 0x02, 0xAB, 0xCD, 0x12, 0x34})  // two registers in a row
        codec.write(static_cast<std::uint8_t>(b));
    codec.start(false);
    codec.write(0x01);
    codec.write(0x02);
    codec.start(true);
    CHECK(codec.read() == 0xAB && codec.read() == 0xCD && codec.read() == 0x12 && codec.read() == 0x34);
}

struct Dma {
    Diagnostics diag;
    Bus bus;
    Scheduler scheduler;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x10000);
    std::vector<std::pair<unsigned, bool>> line;
    Random random = Random::from_seed(hex("01"));
    Dmac dmac;
    explicit Dma(unsigned number) : dmac(number, bus, diag, scheduler, [this] { return scheduler.now(); }, number == 5 ? &random : nullptr) {
        bus.map_ram(0x1000'0000, ram, 0, 0x10000, "ram");
        dmac.on_interrupt = [this](unsigned l, bool level) { line.emplace_back(l, level); };
    }
    void tag(Addr at, std::uint32_t src, std::uint32_t dst, std::uint32_t length, std::uint32_t command, std::uint32_t next) {
        const std::uint32_t words[8] = {src, dst, length, command, 0, 0, 0, next};
        for (unsigned n = 0; n < 8; n++)
            CHECK(bus.write(at + 4 * n, 4, words[n]));
    }
    std::uint32_t word(Addr at) {
        std::uint32_t v = 0;
        CHECK(bus.read(at, 4, v));
        return v;
    }
};

void dmac_copies_and_fills() {
    Dma d(2);
    d.bus.write(0x1000'0100, 4, 0x1234'5678);
    d.dmac.write(0x00, 4, 0x1000'0100);
    d.dmac.write(0x04, 4, 0x1000'0201);
    d.dmac.write(0x08, 4, 4);
    d.dmac.write(0x0C, 4, 0x1000);
    d.dmac.write(0x1C, 4, 1);
    CHECK(d.word(0x1000'0200) == 0x3456'7800 && d.dmac.read(0x24, 4) == 0 && d.line == (std::vector<std::pair<unsigned, bool>>{{0, true}}));
    d.dmac.write(0x28, 4, 1);
    CHECK(d.line.size() == 2 && !d.line[1].second);
    // The second channel: a chain of a fill and a copy of it
    d.dmac.write(0x80 + 0x34, 4, 0xAABB'CCDD);
    d.tag(0x1000'1000, 0, 0x1000'0300, 8, 0x0C, 0x1000'1021);
    d.tag(0x1000'1020, 0x1000'0304, 0x1000'0400, 4, 0x1000, 0xFFFF'FFFF);
    d.dmac.write(0x80 + 0x20, 4, 0x1000'1001);
    CHECK(d.word(0x1000'0400) == 0xAABB'CCDD && d.dmac.read(0x80 + 0x4C, 4) == 0x1000'1021 && d.line.back() == std::make_pair(1u, true));
    CHECK(!d.diag.stopped());
    // What is not modelled, or not memory
    d.dmac.write(0x0C, 4, 0x04);  // random numbers, which only controller 5 has
    d.dmac.write(0x1C, 4, 1);
    CHECK(d.diag.stopped());
    Dma lost(2);
    lost.dmac.write(0x08, 4, 4);
    lost.dmac.write(0x1C, 4, 1);
    CHECK(lost.diag.stopped());
    Dma circle(2);
    circle.tag(0x1000'1000, 0x1000'0000, 0x1000'0000, 0, 0, 0x1000'1000);
    circle.dmac.write(0x20, 4, 0x1000'1000);
    CHECK(circle.diag.stopped());
    Dma other(5);
    other.dmac.write(0x04, 4, 0x1000'0000);
    other.dmac.write(0x08, 4, 16);
    other.dmac.write(0x0C, 4, 0x04);
    other.dmac.write(0x1C, 4, 1);
    CHECK((other.word(0x1000'0000) | other.word(0x1000'0004)) != 0 && !other.diag.stopped());
}

void dmac_paces_sound() {
    constexpr Picoseconds kMillisecond = 1'000'000'000;
    constexpr std::uint32_t kAsks = 1u << 19, kPort = 0x5000'0000 | 192;  // a millisecond of sound, to a device
    Dma d(4);
    d.tag(0x1000'1000, 0x1000'0000, 0xE04A'0000, kPort, kAsks, 0x1000'1020);
    d.tag(0x1000'1020, 0x1000'0000, 0xE04A'0000, kPort, kAsks | 0x1000, 0xFFFF'FFFF);
    d.dmac.write(5 * 0x80 + 0x20, 4, 0x1000'1000);
    CHECK(d.dmac.read(5 * 0x80 + 0x24, 4) == 1 && d.line.empty());
    d.scheduler.advance(kMillisecond);
    CHECK(d.dmac.read(5 * 0x80 + 0x4C, 4) == 0x1000'1020 && d.line.empty());
    // One more is put behind it while it plays.
    d.tag(0x1000'1040, 0x1000'0000, 0xE04A'0000, kPort, kAsks | 0x1000, 0xFFFF'FFFF);
    d.bus.write(0x1000'103C, 4, 0x1000'1040);
    d.scheduler.advance(kMillisecond);
    CHECK((d.line == std::vector<std::pair<unsigned, bool>>{{1, true}}) && d.dmac.read(0x908, 4) == 1u << 5 && d.dmac.read(5 * 0x80 + 0x24, 4) == 1);
    d.dmac.write(5 * 0x80 + 0x28, 4, 1);
    d.scheduler.advance(kMillisecond);
    CHECK(d.line.size() == 3 && d.dmac.read(5 * 0x80 + 0x24, 4) == 0 && !d.diag.stopped());
    // What is recorded is silence.
    d.bus.write(0x1000'2000, 4, 7);
    d.tag(0x1000'1000, 0xE042'0000, 0x1000'2000, 0x0500'0000 | 192, 1u << 14, 0xFFFF'FFFF);
    d.dmac.write(0x20, 4, 0x1000'1000);
    d.scheduler.advance(kMillisecond);
    CHECK(d.word(0x1000'2000) == 0 && !d.diag.stopped());
    // Stopped in the middle, it says nothing more.
    d.tag(0x1000'1000, 0x1000'0000, 0xE04A'0000, kPort, kAsks | 0x1000, 0xFFFF'FFFF);
    d.dmac.write(0x20, 4, 0x1000'1000);
    d.dmac.write(0x1C, 4, 0);
    const std::size_t before = d.line.size();
    d.scheduler.advance(10 * kMillisecond);
    CHECK(d.line.size() == before && d.dmac.read(0x24, 4) == 0);
    // A device that is not one of sound
    d.tag(0x1000'1000, 0x1000'0000, 0xE050'0000, kPort, kAsks, 0xFFFF'FFFF);
    d.dmac.write(0x20, 4, 0x1000'1000);
    d.scheduler.advance(kMillisecond);
    CHECK(d.diag.stopped());
}

void register_list_starts() {
    RegisterList list("list", {{0x00, RegisterList::Kind::Starts}});
    list.write(0x00, 4, 5);
    CHECK(list.read(0x00, 4) == 0 && list.peek(0x00) == 5);
}
}  // namespace

void register_board_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["i2c_talks"] = i2c_talks;
    tests["spi_master_transfers"] = spi_master_transfers;
    tests["oled_panel_commands"] = oled_panel_commands;
    tests["touch_panel_registers"] = touch_panel_registers;
    tests["audio_codec_registers"] = audio_codec_registers;
    tests["dmac_copies_and_fills"] = dmac_copies_and_fills;
    tests["dmac_paces_sound"] = dmac_paces_sound;
    tests["register_list_starts"] = register_list_starts;
}
