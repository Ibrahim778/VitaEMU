// The buses of the board and what is on them, and the DMA controllers.
// docs/hardware/lowio-blocks.md, display.md, touch.md, audio.md, dmac.md.
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

#include "crypto/crypto.h"
#include "hw/board/audio_codec.h"
#include "hw/board/camera_sensor.h"
#include "hw/board/clock_generator.h"
#include "hw/board/oled_panel.h"
#include "hw/board/scene.h"
#include "hw/board/sound_track.h"
#include "hw/board/touch_panel.h"
#include "common/io.h"
#include "hw/register_list.h"
#include "hw/soc/camera_port.h"
#include "hw/soc/dma_keyring.h"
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

// Published examples: FIPS 197, SP 800-38A's counter form of it, FIPS 180, RFC 2202 and RFC 4231.
void dmac_ciphers_and_hashes() {
    constexpr Addr kIn = 0x1000'0000, kOut = 0x1000'0400, kState = 0x1000'0800;
    const auto put = [](Dma& d, Addr at, const Bytes& bytes) { CHECK(d.bus.write_block(at, bytes)); };
    const auto get = [](Dma& d, Addr at, std::size_t size) {
        Bytes out(size);
        CHECK(d.bus.read_block(at, out));
        return out;
    };
    const auto text = [](const char* t) { return Bytes(t, t + std::strlen(t)); };
    const auto run = [&](Dma& d, std::uint32_t command, std::uint32_t length, std::uint32_t slot = 0) {
        for (const auto& [at, value] : {std::pair{0x00u, kIn}, {0x04u, kOut}, {0x08u, length}, {0x0Cu, command | 0x0F00'3000}, {0x10u, slot}, {0x14u, kState}, {0x1Cu, 1u}})
            d.dmac.write(at, 4, value);
        const bool said = !d.line.empty() && d.line.back().second;
        d.dmac.write(0x28, 4, 1);
        return said && !d.diag.stopped();
    };
    const auto external = [](Dma& d, const Bytes& key) {
        for (std::uint32_t at = 0; at < 0x40; at += 4)
            d.dmac.write(0x200 + at, 4, at < key.size() ? rd32(key, at) : 0);
    };
    const Bytes key = hex("000102030405060708090a0b0c0d0e0f"), plain = hex("00112233445566778899aabbccddeeff");
    const Bytes cipher = hex("69c4e0d86a7b0430d8cdb78070b4c55a");
    Dma d(5);
    const auto keys = std::make_shared<DmaKeyring>();
    d.dmac.keys = keys;
    external(d, key);
    put(d, kIn, plain);
    CHECK(run(d, 0x181, 16) && get(d, kOut, 16) == cipher);  // the controller's own key
    for (unsigned n = 0; n < 4; n++)
        keys->write(0x1D * 0x20 + 4 * n, 4, rd32(key, 4 * n));
    put(d, kIn, cipher);
    CHECK(run(d, 0x102, 16, 0x1D) && get(d, kOut, 16) == plain);  // a slot's
    // Chained blocks leave the last block of cipher text behind, so that the next piece goes on.
    Bytes two(plain);
    two.insert(two.end(), key.begin(), key.end());
    put(d, kIn, two);
    put(d, kState, Bytes(16, 0));
    CHECK(run(d, 0x189, 32));
    const Bytes both = get(d, kOut, 32);
    CHECK(both == aes_cbc_encrypt(key, Bytes(16, 0), two) && get(d, kState, 16) == Bytes(both.begin() + 16, both.end()));
    put(d, kIn, both);
    put(d, kState, Bytes(16, 0));
    CHECK(run(d, 0x18A, 16) && get(d, kOut, 16) == plain && get(d, kState, 16) == Bytes(both.begin(), both.begin() + 16));
    // Hashes; the length has a bit that says that they all go to one place.
    constexpr std::uint32_t kOnePlace = 0x1000'0000;
    put(d, kIn, text("abc"));
    CHECK(run(d, 0x03, 3 | kOnePlace) && get(d, kOut, 20) == hex("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK(run(d, 0x13, 3 | kOnePlace) && get(d, kOut, 32) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    external(d, Bytes(20, 0x0B));
    put(d, kIn, text("Hi There"));
    CHECK(run(d, 0x3A3, 8 | kOnePlace) && get(d, kOut, 20) == hex("b617318655057264e28bc0b6fb378c8ef146be00"));
    CHECK(run(d, 0x3B3, 8 | kOnePlace) && get(d, kOut, 32) == hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    // In pieces, with what is between them in memory: the same as in one
    Bytes longer(300);
    for (std::size_t n = 0; n < longer.size(); n++)
        longer[n] = static_cast<std::uint8_t>(n * 7);
    for (const std::uint32_t what : {0x03u, 0x13u, 0x3A3u, 0x3B3u}) {
        put(d, kIn, longer);
        CHECK(run(d, what, 300 | kOnePlace));
        const Bytes whole = get(d, kOut, 32);
        put(d, kOut, Bytes(32, 0));
        put(d, kState, Bytes(40, 0xEE));
        CHECK(run(d, what | 0x400, 64 | kOnePlace) && get(d, kOut, 32) == Bytes(32, 0));
        put(d, kIn, Bytes(longer.begin() + 64, longer.begin() + 192));
        CHECK(run(d, what | 0xC00, 128 | kOnePlace));
        put(d, kIn, Bytes(longer.begin() + 192, longer.end()));
        CHECK(run(d, what | 0x800, 108 | kOnePlace));
        const std::size_t size = what & 0x10 ? 32 : 20;
        CHECK(get(d, kOut, size) == Bytes(whole.begin(), whole.begin() + size));
    }
    // What is not modelled, or makes no sense: DES, SHA-224, half a block, part of a block with
    // more to come, a slot with nothing in it, a result that goes into a slot
    for (const auto& [command, length, slot] : {std::tuple{0x1C1u, 16u, 0u}, {0x0Bu, 16u, 0u}, {0x181u, 8u, 0u}, {0x403u, 32u, 0u}, {0x101u, 16u, 3u}, {0x101u, 16u, 40u}, {0x1000'0181u, 16u, 0u}, {0x03u, 0u, 0u}}) {
        Dma bad(5);
        bad.dmac.keys = keys;
        CHECK(!run(bad, command, length, slot) && bad.diag.stopped());
    }
    Dma plain_one(2);
    CHECK(!run(plain_one, 0x181, 16));  // a controller without ciphers
}

Bytes frames(std::vector<std::int16_t> samples) {
    Bytes bytes;
    for (const std::int16_t s : samples) {
        bytes.push_back(static_cast<std::uint8_t>(s));
        bytes.push_back(static_cast<std::uint8_t>(s >> 8));
    }
    return bytes;
}

void sound_track_places_and_mixes() {
    using Samples = std::vector<std::int16_t>;
    constexpr Picoseconds kSecond = 1'000'000'000'000;
    const auto at = [](std::uint64_t frame) { return frame * kSecond / 48000; };
    SoundTrack track;
    CHECK(track.take(at(2)) == Samples(4, 0));  // nothing played: silence, as long as it lasted
    track.add(at(3), frames({100, -100, 200, -200}));
    track.add(at(4), frames({30000, -30000, 5, 6}));
    track.add(at(4), frames({30000, -30000}));
    CHECK(track.take(at(4)) == (Samples{0, 0, 100, -100}));
    CHECK(track.take(at(7)) == (Samples{32767, -32768, 5, 6, 0, 0}));  // as loud as can be, and no louder
    // What comes too late for its place is heard from where the track has got to.
    track.add(at(1), frames({7, 8}));
    CHECK(track.take(at(8)) == (Samples{7, 8}) && track.take(at(8)).empty() && track.take(at(3)).empty());
}

void sound_file_is_wav() {
    const std::filesystem::path path = scratch_dir("sound_file_is_wav") / "a.wav";
    {
        SoundFile file(path);
        file.add({1, -1});
        file.add({2, -2});
    }
    CHECK(read_file(path.string()) == hex("524946462c00000057415645666d7420100000000100020080bb000000ee02000400100064617461080000000100ffff0200feff"));
    CHECK(throws<std::runtime_error>([&] { SoundFile(path / "no" / "such.wav"); }));
}

void clock_generator_registers() {
    ClockGenerator clock;
    const auto read = [&](std::uint8_t at) {
        clock.start(false), clock.write(at), clock.start(true);
        return clock.read();
    };
    CHECK(read(0x80) == 0x1C);
    clock.start(false), clock.write(0x81), clock.write(0x1B), clock.write(5);
    CHECK(read(0x81) == 0x1B && read(0x82) == 5);
    clock.start(false), clock.write(0x80), clock.write(0);
    CHECK(read(0x80) == 0x1C);
}

void camera_sensor_registers() {
    CameraSensor camera(true);
    const auto set = [&](std::uint16_t at, std::initializer_list<int> values) {
        camera.start(false), camera.write(static_cast<std::uint8_t>(at >> 8)), camera.write(static_cast<std::uint8_t>(at));
        for (const int v : values)
            camera.write(static_cast<std::uint8_t>(v));
    };
    set(0x300A, {}), camera.start(true);
    CHECK(camera.read() == 0x77 && camera.read() == 0x35);
    set(0x3500, {1, 2, 3}), set(0x3501, {}), camera.start(true);
    CHECK(camera.read() == 2 && camera.read() == 3 && camera.read() == 0);
    set(0x300A, {1}), set(0x300A, {}), camera.start(true);
    CHECK(camera.read() == 0x77);
    // On, at 788 clocks a line and 508 lines: 30 pictures a second. A reset ends it.
    set(0x0100, {1});
    CHECK(!camera.sends());
    set(0x3035, {0x21, 0x44, 0x12}), set(0x380C, {0x03, 0x14, 0x01, 0xFC});
    CHECK(camera.sends() && camera.period() / 1'000'000 == 33358);
    set(0x3035, {0x41});
    CHECK(camera.period() / 1'000'000 == 66717);
    set(0x0103, {1});
    CHECK(!camera.sends());
    // It sees something that moves, and not what the other one does.
    CameraSensor other(false);
    CHECK(camera.see(0, 64, 48)->planes[0] != camera.see(30, 64, 48)->planes[0] && camera.see(0, 64, 48)->planes[0] != other.see(0, 64, 48)->planes[0]);
    // White, red and black; the narrow range when Y is held to 235.
    const auto at = [&](unsigned bar) {
        const CameraPicture p = *camera.see(0, 64, 48);
        return std::array<int, 3>{p.planes[0][bar * 8], p.planes[1][bar * 4], p.planes[2][bar * 4]};
    };
    CHECK((at(7) == std::array<int, 3>{255, 128, 128}) && (at(2) == std::array<int, 3>{76, 85, 255}) && (at(0) == std::array<int, 3>{0, 128, 128}));
    set(0x4302, {3, 0xAC});
    CHECK((at(7) == std::array<int, 3>{235, 128, 128}) && (at(2) == std::array<int, 3>{81, 91, 240}) && (at(0) == std::array<int, 3>{16, 128, 128}));
}

void scene_directions() {
    // Red to the east, green to the north, blue up: what is painted is what is seen.
    const Scene room(64, [](const Vec3& d) {
        const double most = std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)});
        return Scene::Colour{128 + 100 * d.x / most, 128 + 100 * d.y / most, 128 + 100 * d.z / most};
    });
    for (const Vec3& d : {Vec3{1, 0, 0}, {-3, 0.5, 1}, {0.2, 0.7, -0.1}, {0.1, -5, 2}, {0.25, 0.5, 1}, {1, 1, -1.0001}, {-1, 0.9999, 0.3}, {1, -1, 1}}) {
        const double most = std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)});
        const auto seen = room.at(d);
        // Half a point of 64 where two sides meet
        CHECK(std::abs(seen[0] / 256.0 - 128 - 100 * d.x / most) < 1.6 && std::abs(seen[1] / 256.0 - 128 - 100 * d.y / most) < 1.6 &&
              std::abs(seen[2] / 256.0 - 128 - 100 * d.z / most) < 1.6);
    }
    // Every part of the made-up room has something to know it by: in each 15 degrees there are
    // light and dark, and no two parts are alike.
    std::vector<std::vector<int>> parts;
    for (int turn = 0; turn < 24; turn++) {
        const double a = turn * 0.2617993877991494, x = std::sin(a), y = std::cos(a);
        std::vector<int> part;
        int low = 255, high = 0;
        for (int i = -8; i < 8; i++)
            for (int j = -8; j < 8; j++) {
                const Scene::Colour c = room_colour({x + y * i / 60, y - x * i / 60, j / 60.0});
                part.push_back(static_cast<int>(c[1]));
                low = std::min(low, part.back()), high = std::max(high, part.back());
            }
        CHECK(high - low > 60);
        for (const auto& other : parts) {
            int apart = 0;
            for (std::size_t i = 0; i < part.size(); i++)
                apart += std::abs(part[i] - other[i]);
            CHECK(apart > 10 * static_cast<int>(part.size()));
        }
        parts.push_back(std::move(part));
    }
}

// A camera as the driver sets it up for 640 by 480, and 32 by 24 out of the same part.
struct Looking {
    CameraSensor camera;
    ConsoleAxes held;
    explicit Looking(bool front, Scene::Paint paint) : camera(front) {
        camera.look_at(std::make_shared<Scene>(256, paint), [this] { return held; });
        MotionPose pose;
        pose.set({900, 0, 0, false});  // upright: the camera behind looks to the north
        pose.advance(2'000'000'000'000);
        held = pose.axes();
        set(0x380E, {0x01, 0xFC});
        set(0x3800, {0, 4, 0, 0, 0x02, 0x8B, 0x01, 0xE7, 0, 32, 0, 24}), set(0x3810, {0, 4, 0, 4, 0x11, 0x11});
        set(0x3503, {7}), light(150, 16);  // by hand: as it is drawn
        set(0x3820, {6}), set(0x3821, {static_cast<std::uint8_t>(front ? 0 : 6)});
    }
    void set(std::uint16_t at, std::initializer_list<std::uint8_t> values) {
        camera.start(false), camera.write(static_cast<std::uint8_t>(at >> 8)), camera.write(static_cast<std::uint8_t>(at));
        for (const std::uint8_t v : values)
            camera.write(v);
    }
    unsigned word(std::uint16_t at) {
        set(at, {}), camera.start(true);
        const unsigned high = camera.read();
        return high << 8 | camera.read();
    }
    void light(unsigned lines, unsigned gain) {
        set(0x3500, {static_cast<std::uint8_t>(lines >> 12), static_cast<std::uint8_t>(lines >> 4), static_cast<std::uint8_t>(lines << 4)});
        set(0x350A, {static_cast<std::uint8_t>(gain >> 8), static_cast<std::uint8_t>(gain)});
    }
    // How far to the right and up in the picture the bright spot of `spot` is, from its middle.
    std::array<double, 2> spot(unsigned width = 32, unsigned height = 24) {
        const CameraPicture p = *camera.see(0, width, height);
        double sum = 0, x = 0, y = 0;
        for (unsigned j = 0; j < height; j++)
            for (unsigned i = 0; i < width; i++) {
                const double v = p.planes[0][j * width + i];
                sum += v, x += v * (i + 0.5), y += v * (j + 0.5);
            }
        CHECK(sum > 0);
        return {x / sum - width / 2.0, height / 2.0 - y / sum};
    }
};

// White round `to`, black everywhere else.
Scene::Paint spot(Vec3 to) {
    return [to](const Vec3& d) {
        const double dot = d.x * to.x + d.y * to.y + d.z * to.z, all = (d.x * d.x + d.y * d.y + d.z * d.z) * (to.x * to.x + to.y * to.y + to.z * to.z);
        const double v = dot > 0 && dot * dot > 0.995 * all ? 255 : 0;
        return Scene::Colour{v, v, v};
    };
}

void camera_sees_the_scene() {
    const auto about = [](const std::array<double, 2>& at, double x, double y) { return std::abs(at[0] - x) < 0.6 && std::abs(at[1] - y) < 0.6; };
    // A fifth to the east of north and a tenth up: 112 and 56 of the sensor's pixels, 20 to one here.
    Looking behind(false, spot({0.2, 1, 0.1}));
    CHECK(about(behind.spot(), 5.6, 2.8));
    // The mirror and the flip turn it round, and together they show it upside down.
    behind.set(0x3821, {0});
    CHECK(about(behind.spot(), -5.6, 2.8));
    behind.set(0x3820, {0});
    CHECK(about(behind.spot(), -5.6, -2.8));
    behind.set(0x3820, {6}), behind.set(0x3821, {6});
    // Turned to the right it goes to the left. The room does not move with the console.
    MotionPose pose;
    pose.set({900, 0, -113, false});  // 11.3 degrees: a fifth
    pose.advance(2'000'000'000'000);
    behind.held = pose.axes();
    CHECK(about(behind.spot(), 0, 2.7));
    // Zoomed to twice its size; and with every second pixel.
    Looking twice(false, spot({0.1, 1, 0.05}));
    twice.set(0x3810, {0, 164, 0, 124});
    CHECK(about(twice.spot(), 5.6, 2.8));
    Looking coarse(false, spot({0.2, 1, 0.1}));
    coarse.set(0x3800, {0, 4, 0, 0, 0x02, 0x93, 0x01, 0xEF}), coarse.set(0x3814, {0x31, 0x31});
    CHECK(about(coarse.spot(), 5.7, 2.6));
    // Its edges count what is left: here 320 by 240 of the sensor's pixels are.
    Looking coarser(false, spot({0.1, 1, 0.05}));
    coarser.set(0x3800, {0, 4, 0, 0, 0x02, 0x93, 0x01, 0xEF}), coarser.set(0x3810, {0, 84, 0, 64, 0x31, 0x31});
    CHECK(about(coarser.spot(), 5.9, 2.2));
    // The one in front looks to the south, and as the driver sets it, is a mirror: what is to the
    // user's right, in the east, is on the right.
    Looking front(true, spot({0.2, -1, 0.1}));
    CHECK(about(front.spot(), 5.6, 2.8));
    front.set(0x3821, {6});
    CHECK(about(front.spot(), -5.6, 2.8));
    CHECK(front.camera.see(0, 32, 24)->planes[1] == Bytes(16 * 24, 128));
    // What is not modelled is not shown: another size, half a mirror, half a flip, other increments, no window.
    CHECK(!front.camera.see(0, 64, 48) && !front.camera.see(0, 32, 48));
    for (const auto& [at, wrong, right] : {std::tuple{0x3821, 2, 6}, {0x3820, 4, 6}, {0x3814, 0x33, 0x11}, {0x3815, 0x31, 0x11}, {0x3811, 0xFF, 4}, {0x3812, 1, 0}}) {
        front.set(static_cast<std::uint16_t>(at), {static_cast<std::uint8_t>(wrong)});
        if (at == 0x3811)
            front.set(0x3810, {1});
        CHECK(!front.camera.see(0, 32, 24));
        front.set(static_cast<std::uint16_t>(at), {static_cast<std::uint8_t>(right)});
        front.set(0x3810, {0});
        CHECK(front.camera.see(0, 32, 24));
    }
}

void camera_exposes() {
    const auto grey = [](double v) { return [v](const Vec3&) { return Scene::Colour{v, v, v}; }; };
    Looking by_hand(false, grey(60));
    const auto shown = [](Looking& l) { return static_cast<int>(l.camera.see(0, 32, 24)->planes[0][100]); };
    CHECK(shown(by_hand) == 60);
    by_hand.light(600, 16);  // four times the light
    CHECK(shown(by_hand) == 120);
    by_hand.light(150, 64);
    CHECK(shown(by_hand) == 120);
    by_hand.light(450, 48);
    CHECK(shown(by_hand) == 180);
    by_hand.light(1200, 64);
    CHECK(shown(by_hand) == 255);
    // By itself: to the middle of what it is content with, and it says how.
    by_hand.set(0x3A0F, {0x56, 0x4E}), by_hand.set(0x3A18, {1, 0}), by_hand.set(0x3503, {0});
    CHECK(shown(by_hand) == 81 && by_hand.word(0x3501) == 4482 && by_hand.word(0x350A) == 16);
    by_hand.set(0x3A0F, {0xA4, 0x9C});
    CHECK(shown(by_hand) == 158 && by_hand.word(0x3501) == 508 * 16 && by_hand.word(0x350A) == 33);
    // Held there it stays, whatever it is told to aim at.
    by_hand.set(0x3503, {3}), by_hand.set(0x3A0F, {0x56, 0x4E});
    CHECK(shown(by_hand) == 158);
    // The gain by hand, and then the exposure
    by_hand.set(0x3503, {2}), by_hand.light(1, 64);
    CHECK(shown(by_hand) == 81 && by_hand.word(0x3501) == 1120 && by_hand.word(0x350A) == 64);
    by_hand.set(0x3503, {1}), by_hand.light(75, 1);
    CHECK(shown(by_hand) == 81 && by_hand.word(0x3501) == 1200 && by_hand.word(0x350A) == 59);
    // In the dark a picture's time is not enough, and the gain goes up to its limit.
    Looking dark(false, grey(12));
    dark.set(0x3A0F, {0x56, 0x4E}), dark.set(0x3A18, {1, 0}), dark.set(0x3503, {0});
    CHECK(shown(dark) == 81 && dark.word(0x3501) == 508 * 16 && dark.word(0x350A) == 220);
    dark.set(0x3A18, {0, 0x14});
    CHECK(shown(dark) == 24 && dark.word(0x350A) == 0x14);
    dark.set(0x3503, {7}), dark.light(4096 + 704, 16);  // 32 times the light
    CHECK(shown(dark) == 67);
    // The narrow range
    dark.set(0x3503, {7}), dark.light(150, 16), dark.set(0x4302, {3, 0xAC});
    CHECK(shown(dark) == 26);
}

void camera_port_fills_buffers() {
    constexpr Picoseconds kFrame = 1'000'000'000;
    Diagnostics diag;
    Scheduler scheduler;
    Bus bus;
    bus.map_ram(0x1000'0000, std::make_shared<Ram>(0x1'0000), 0, 0x1'0000, "ram");
    const auto receiver = make_csi_receiver();
    CameraPort port(0, receiver, bus, diag, scheduler);
    bool on = false, level = false;
    port.period = [&]() -> std::optional<Picoseconds> { return on ? std::optional(kFrame) : std::nullopt; };
    port.see = [](std::uint64_t number, unsigned width, unsigned height) {
        const auto plane = [&](unsigned part, std::uint8_t value) { return Bytes(std::size_t{width} * height / part, static_cast<std::uint8_t>(value + (number ? 1 : 0))); };
        return CameraPicture{width, height, {plane(1, 10), plane(2, 20), plane(2, 30)}};
    };
    port.on_interrupt = [&](bool l) { level = l; };
    for (const auto& [at, value] : {std::pair{0x0Cu, 0x301101u}, {0x24u, 0xFF0000u}, {0x14u, 0u}, {0x28u, 2u}, {0x30u, 0u}, {0x34u, 4u}, {0x38u, 0u},
                                    {0x3Cu, 2u}, {0x40u, 0u}, {0x50u, 16u}, {0x5Cu, 8u}, {0x90u, 0u}, {0xC0u, 0x100000u}, {0x18u, 1u}})
        port.write(at, 4, value);
    constexpr Addr kPlanes[3][3] = {{0x4C, 0x54, 0x58}, {0x78, 0x7C, 0x80}, {0x84, 0x88, 0x8C}};
    for (unsigned b = 0; b < 3; b++)
        for (unsigned p = 0; p < 3; p++)
            port.write(kPlanes[b][p], 4, 0x1000'0000 + 0x1000 * b + 0x100 * p);
    CHECK(port.read(0x08, 4) == 0);
    port.write(0x04, 4, 1);
    receiver->write(0x000, 4, 1);
    receiver->write(0x008, 4, 1);
    scheduler.advance(100 * kFrame);  // the camera is not on yet
    CHECK(port.read(0x08, 4) == 1 && port.read(0xBC, 4) == 0 && !level);
    on = true;
    scheduler.advance(100 * kFrame - scheduler.now() % kFrame);
    CHECK(level && port.read(0xBC, 4) == 0x100'0000);
    port.write(0x00, 4, 1);
    port.write(0xBC, 4, 0x100'0000);
    CHECK(!level && port.read(0x08, 4) == 0);
    // Started again it begins with the first buffer.
    port.write(0x04, 4, 1);
    scheduler.advance(kFrame);
    CHECK(port.read(0xB4, 4) == 1 && level);
    const auto byte = [&](Addr at) {
        std::uint32_t v = 0;
        CHECK(bus.read(at, 1, v));
        return v;
    };
    CHECK(byte(0x1000'0000) == 11 && byte(0x1000'0013) == 11 && byte(0x1000'0004) == 0);  // Y, on both lines
    CHECK(byte(0x1000'0100) == 21 && byte(0x1000'0109) == 21 && byte(0x1000'0102) == 0 && byte(0x1000'0200) == 31);
    scheduler.advance(3 * kFrame);
    CHECK(port.read(0xB4, 4) == 1 && !diag.stopped());
    port.write(0x24, 4, 0xFF0001);
    scheduler.advance(kFrame);
    CHECK(diag.stopped());
    // A camera that cannot send what is asked for
    Diagnostics other;
    CameraPort blind(0, receiver, bus, other, scheduler);
    blind.period = port.period;
    blind.see = [](std::uint64_t, unsigned, unsigned) { return std::nullopt; };
    for (const auto& [at, value] : {std::pair{0x0Cu, 0x301101u}, {0x24u, 0xFF0000u}, {0x28u, 2u}, {0x34u, 4u}, {0x3Cu, 2u}, {0x04u, 1u}})
        blind.write(at, 4, value);
    scheduler.advance(kFrame);
    CHECK(other.stopped() && other.report().detail.find("another size") != std::string::npos && blind.read(0xBC, 4) == 0);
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
    // It is heard, from when it began; what goes on from one device to another is not again.
    std::vector<std::pair<Picoseconds, Bytes>> heard;
    d.dmac.on_sound = [&](Picoseconds from, ByteSpan samples) { heard.emplace_back(from, Bytes(samples.begin(), samples.end())); };
    d.bus.write(0x1000'0000, 4, 0x1234'5678);
    d.tag(0x1000'1000, 0x1000'0000, 0xE04A'0100, kPort, kAsks, 0xFFFF'FFFF);
    d.tag(0x1000'1020, 0xE04A'0240, 0xE042'0100, 0x5500'0000 | 192, kAsks, 0xFFFF'FFFF);
    d.dmac.write(5 * 0x80 + 0x20, 4, 0x1000'1000);
    d.dmac.write(6 * 0x80 + 0x20, 4, 0x1000'1020);
    d.scheduler.advance(kMillisecond);
    CHECK(heard.size() == 1 && heard[0].first == 3 * kMillisecond && heard[0].second.size() == 192 && rd32(heard[0].second, 0) == 0x1234'5678);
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

void register_list_refreshes() {
    RegisterList list("list", {{0x24, RegisterList::Kind::Refresh}});
    list.write(0x24, 4, 1);
    CHECK(list.read(0x24, 4) == 0);  // a command, over at once
    list.write(0x24, 4, 0x10);
    CHECK(list.read(0x24, 4) == 0x30);  // asked to refresh itself, and it does
    list.write(0x24, 4, 0x31);
    CHECK(list.read(0x24, 4) == 0x30);
    list.write(0x24, 4, 0);
    CHECK(list.read(0x24, 4) == 0);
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
    tests["dmac_ciphers_and_hashes"] = dmac_ciphers_and_hashes;
    tests["sound_track_places_and_mixes"] = sound_track_places_and_mixes;
    tests["sound_file_is_wav"] = sound_file_is_wav;
    tests["clock_generator_registers"] = clock_generator_registers;
    tests["camera_sensor_registers"] = camera_sensor_registers;
    tests["scene_directions"] = scene_directions;
    tests["camera_sees_the_scene"] = camera_sees_the_scene;
    tests["camera_exposes"] = camera_exposes;
    tests["camera_port_fills_buffers"] = camera_port_fills_buffers;
    tests["dmac_paces_sound"] = dmac_paces_sound;
    tests["register_list_starts"] = register_list_starts;
    tests["register_list_refreshes"] = register_list_refreshes;
}
