// The buses of the board and what is on them, and the DMA controllers.
// docs/hardware/lowio-blocks.md, display.md, touch.md, audio.md, dmac.md.
#include <memory>
#include <vector>

#include "crypto/crypto.h"
#include "hw/board/audio_codec.h"
#include "hw/board/camera_sensor.h"
#include "hw/board/clock_generator.h"
#include "hw/board/microphone.h"
#include "hw/board/oled_panel.h"
#include "hw/board/sound_track.h"
#include "hw/board/touch_panel.h"
#include "common/io.h"
#include "hw/register_list.h"
#include "hw/soc/camera_port.h"
#include "hw/soc/dma_keyring.h"
#include "hw/soc/dmac.h"
#include "hw/soc/i2c.h"
#include "hw/soc/sound_input.h"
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

// A WAV file: its format from the kind to the bits, and its samples.
Bytes wav(unsigned kind, unsigned channels, std::uint32_t rate, unsigned bits, const std::vector<std::int16_t>& samples, std::uint32_t says = 0) {
    Bytes b = hex("524946460000000057415645" "4c49535403000000414243ff" "666d742010000000");  // with a list of 3 bytes in front
    const auto put = [&b](std::uint32_t v, int bytes) {
        for (int n = 0; n < bytes; n++)
            b.push_back(static_cast<std::uint8_t>(v >> 8 * n));
    };
    put(kind, 2), put(channels, 2), put(rate, 4), put(rate * channels * bits / 8, 4), put(channels * bits / 8, 2), put(bits, 2);
    put(0x61746164, 4), put(says ? says : static_cast<std::uint32_t>(2 * samples.size()), 4);
    for (const std::int16_t s : samples)
        put(static_cast<std::uint16_t>(s), 2);
    return b;
}

void microphone_plays_file() {
    constexpr Picoseconds kSecond = 1'000'000'000'000;
    const Microphone one(wav(1, 1, 8000, 16, {1000, -1000, 3000}));
    CHECK(one.at(0) == 1000 && one.at(kSecond / 16000) == 0 && one.at(kSecond / 8000) == -1000 && one.at(kSecond / 32000) == 500);
    CHECK(one.at(2 * kSecond / 8000) == 3000 && one.at(5 * kSecond / 16000) == 1500 && one.at(3 * kSecond / 8000) == 0);
    CHECK(one.at(1000 * kSecond) == 0 && one.at(1'000'000 * kSecond) == 0);
    // Two channels are heard as one; a file that says it is longer than it is
    const Microphone two(wav(1, 2, 48000, 16, {100, 300, -32768, -32768, 7}, 0xFFFF'FFFF));
    CHECK(two.at(0) == 200 && two.at(kSecond / 48000 + 1) == -32768 && two.at(2 * kSecond / 48000 + 1) == 0);
    // What comes behind the sound is not heard.
    Bytes behind = wav(1, 1, 8000, 16, {9});
    behind.insert(behind.end(), 12, 0x40);
    CHECK(Microphone(behind).at(0) == 9 && Microphone(behind).at(kSecond / 8000) == 0);
    const std::vector<std::int16_t> late(8001, 5);
    CHECK(Microphone(wav(1, 1, 8000, 16, late)).at(kSecond) == 5);
    const Bytes good = wav(1, 1, 8000, 16, {1});
    for (const Bytes& bad : {wav(1, 1, 8000, 8, {1}), wav(3, 1, 8000, 16, {1}), wav(1, 0, 8000, 16, {1}), wav(1, 1, 7999, 16, {1}),
                             wav(1, 1, 192001, 16, {1}), wav(1, 9, 8000, 16, {1}), Bytes(good.begin(), good.end() - 10), Bytes(good.begin(), good.begin() + 40),
                             Bytes(), Bytes(64)})
        CHECK(throws<std::runtime_error>([&] { Microphone{bad}; }));
}

void audio_codec_records() {
    AudioCodec codec;
    const auto set = [&](unsigned at, unsigned value) {
        codec.start(false);
        for (const unsigned b : {at >> 8, at, value >> 8, value})
            codec.write(static_cast<std::uint8_t>(b));
    };
    const std::vector<std::int16_t> heard{1000, -1000, 32767};
    using Pair = std::pair<int, int>;
    const auto get = [&](std::size_t frame = 0) {
        const Bytes b = codec.record(heard);
        CHECK(b.size() == 12);
        return Pair(static_cast<std::int16_t>(rd16(b, 4 * frame)), static_cast<std::int16_t>(rd16(b, 4 * frame + 2)));
    };
    // As the driver sets it up for the console's own microphone: as loud as it was.
    const auto own = [&] {
        for (const auto& [at, value] : {std::pair{0x5Au, 0x92u}, {0x19u, 0xE8u}, {0x00u, 0x127u}, {0x20u, 0x20u}, {0x25u, 0x18u}, {0x26u, 0u}, {0x22u, 8u}})
            set(at, value);
    };
    CHECK(get() == Pair(0, 0));
    own();
    CHECK(get() == Pair(1000, 0) && get(1) == Pair(-1000, 0) && get(2) == Pair(32767, 0));
    // Each switch on the way, open and closed again
    for (const auto& [at, value] : {std::pair{0x19u, 0xC8u}, {0x19u, 0xE0u}, {0x25u, 0x08u}, {0x25u, 0x11u}, {0x22u, 0x01u}, {0x1Fu, 0x01u}, {0x1Fu, 0x0Au},
                                    {0x00u, 0x1A7u}, {0x15u, 0x100u}}) {
        set(at, value);
        CHECK(get() == Pair(0, 0));
        set(0x15, 0x1C0);
        own();
        CHECK(get() == Pair(1000, 0));
    }
    // Volumes: 6 dB less, first of the amplifier, then of the mixer; then 6 more in the converter.
    set(0x00, 0x11F);
    CHECK(get() == Pair(501, 0));
    set(0x20, 0x10);
    CHECK(get() == Pair(224, 0));
    set(0x15, 0x1D0);
    CHECK(get() == Pair(447, 0));
    // One without bit 8 waits for the next with it, of either side.
    set(0x00, 0x027);
    CHECK(get() == Pair(447, 0));
    set(0x01, 0x100);
    CHECK(get() == Pair(891, 0));
    set(0x15, 0x0C0);
    CHECK(get() == Pair(891, 0));
    set(0x16, 0x1C0);
    CHECK(get() == Pair(447, 0));
    // No louder than can be; turned over; on the other side
    set(0x00, 0x13F), set(0x20, 0x38);
    CHECK(get(1) == Pair(-25119, 0) && get(2) == Pair(32767, 0));
    own();
    set(0x05, 0x20);
    CHECK(get() == Pair(-1000, 0));
    set(0x07, 0x100);
    CHECK(get() == Pair(0, -1000));
    // Down with the whole chip, and back to its beginnings
    set(0x5A, 0x9B);
    CHECK(get() == Pair(0, 0));
    own();
    CHECK(get() == Pair(0, -1000));
    set(0x0F, 0);
    CHECK(get() == Pair(0, 0));
    own();
    CHECK(get() == Pair(1000, 0));
    codec.start(false), codec.write(0), codec.write(1), codec.start(true);
    CHECK(codec.read() == 0x10 && codec.read() == 0x00);
}

void sound_input_follows_clock() {
    constexpr Picoseconds kMillisecond = 1'000'000'000;
    Diagnostics diag;
    SoundInput input(diag);
    std::vector<std::pair<Picoseconds, std::size_t>> asked;
    input.codec = [&](Picoseconds from, std::size_t frames) {
        asked.emplace_back(from, frames);
        return Bytes(4 * frames, 0x11);
    };
    input.port_on = [] { return true; };
    const auto sum = [&](Addr from, Picoseconds began) {
        const Bytes b = input.taken(from, began, 192);
        CHECK(b.size() == 192);
        std::size_t first = 0, last = b.size();
        while (first < last && !b[first])
            first++;
        while (last > first && !b[last - 1])
            last--;
        return std::make_pair(first / 4, last / 4);
    };
    using Part = std::pair<std::size_t, std::size_t>;
    CHECK(sum(SoundInput::kMixerOut, 0) == Part(48, 48));  // nothing comes to the mixer
    input.passes(SoundInput::kPort, SoundInput::kMixerIn, 10 * kMillisecond, 11 * kMillisecond);
    input.passes(SoundInput::kPort, SoundInput::kMixerIn, 11 * kMillisecond, 12 * kMillisecond);
    CHECK(sum(SoundInput::kMixerOut, 10 * kMillisecond + kMillisecond / 2) == Part(0, 48) && asked.back() == std::make_pair(10 * kMillisecond + kMillisecond / 2, std::size_t{48}));
    CHECK(sum(SoundInput::kMixerOut, 9 * kMillisecond + kMillisecond / 2) == Part(24, 48) && asked.back() == std::make_pair(10 * kMillisecond, std::size_t{24}));
    CHECK(sum(SoundInput::kMixerOut, 11 * kMillisecond + kMillisecond / 2) == Part(0, 24));
    const std::size_t before = asked.size();
    CHECK(sum(SoundInput::kMixerOut, 8 * kMillisecond) == Part(48, 48) && sum(SoundInput::kMixerOut, 12 * kMillisecond) == Part(48, 48));
    CHECK(sum(0xE0420100, 10 * kMillisecond) == Part(48, 48) && asked.size() == before);  // another port
    // Another device comes to the mixer; what goes to the other mixers is nothing to it.
    input.passes(SoundInput::kPort, 0xE04A'0100, 14 * kMillisecond, 15 * kMillisecond);
    CHECK(sum(SoundInput::kMixerOut, 14 * kMillisecond) == Part(48, 48));
    input.passes(0x1D00'0000, SoundInput::kMixerIn, 11 * kMillisecond, 13 * kMillisecond);
    CHECK(sum(SoundInput::kMixerOut, 11 * kMillisecond) == Part(48, 48) && sum(SoundInput::kMixerOut, 10 * kMillisecond) == Part(0, 48));
    // After a gap it is only what came since.
    input.passes(SoundInput::kPort, SoundInput::kMixerIn, 20 * kMillisecond, 21 * kMillisecond);
    CHECK(sum(SoundInput::kMixerOut, 10 * kMillisecond) == Part(48, 48) && sum(SoundInput::kMixerOut, 20 * kMillisecond) == Part(0, 48) && !diag.stopped());
    // A frame that began before the codec's sound came is silence.
    input.passes(SoundInput::kPort, SoundInput::kMixerIn, 30 * kMillisecond + 1, 31 * kMillisecond);
    CHECK(sum(SoundInput::kMixerOut, 30 * kMillisecond) == Part(1, 48));
    input.port_on = [] { return false; };
    input.passes(SoundInput::kPort, SoundInput::kMixerIn, 21 * kMillisecond, 22 * kMillisecond);
    CHECK(diag.stopped());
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
    const CameraSensor other(false);
    CHECK(camera.see(0, 64, 48).planes[0] != camera.see(30, 64, 48).planes[0] && camera.see(0, 64, 48).planes[0] != other.see(0, 64, 48).planes[0]);
    // White, red and black; the narrow range when Y is held to 235.
    const auto at = [&](unsigned bar) {
        const CameraPicture p = camera.see(0, 64, 48);
        return std::array<int, 3>{p.planes[0][bar * 8], p.planes[1][bar * 4], p.planes[2][bar * 4]};
    };
    CHECK((at(7) == std::array<int, 3>{255, 128, 128}) && (at(2) == std::array<int, 3>{76, 85, 255}) && (at(0) == std::array<int, 3>{0, 128, 128}));
    set(0x4302, {3, 0xAC});
    CHECK((at(7) == std::array<int, 3>{235, 128, 128}) && (at(2) == std::array<int, 3>{81, 91, 240}) && (at(0) == std::array<int, 3>{16, 128, 128}));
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
    // Or what somebody has for it. From device to device, it is said as it begins.
    Picoseconds asked = 0;
    std::vector<std::array<Picoseconds, 4>> passed;
    d.dmac.on_sound_passes = [&](Addr from, Addr to, Picoseconds began, Picoseconds ends) { passed.push_back({from, to, began, ends}); };
    d.dmac.on_sound_taken = [&](Addr from, Picoseconds began, std::size_t size) {
        CHECK(from == 0xE04C'0200 && began == asked && size == 192);
        return Bytes(size, 0x5A);
    };
    const Picoseconds now = asked = d.scheduler.now();
    d.tag(0x1000'1000, 0xE04C'0200, 0x1000'2000, 0x0500'0000 | 192, 1u << 18, 0xFFFF'FFFF);
    d.tag(0x1000'1020, 0xE043'0100, 0xE04C'0100, 0x5500'0000 | 384, 1u << 14, 0xFFFF'FFFF);
    d.dmac.write(0x20, 4, 0x1000'1000);
    d.dmac.write(0x80 + 0x20, 4, 0x1000'1020);
    CHECK((passed == std::vector<std::array<Picoseconds, 4>>{{0xE043'0100, 0xE04C'0100, now, now + 384 * Picoseconds{5'208'333}}}));
    d.scheduler.advance(kMillisecond);
    CHECK(d.word(0x1000'2000) == 0x5A5A'5A5A && d.word(0x1000'20BC) == 0x5A5A'5A5A && d.word(0x1000'20C0) == 0 && !d.diag.stopped());
    d.dmac.write(0x80 + 0x1C, 4, 0);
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
    tests["audio_codec_records"] = audio_codec_records;
    tests["microphone_plays_file"] = microphone_plays_file;
    tests["sound_input_follows_clock"] = sound_input_follows_clock;
    tests["dmac_copies_and_fills"] = dmac_copies_and_fills;
    tests["dmac_ciphers_and_hashes"] = dmac_ciphers_and_hashes;
    tests["sound_track_places_and_mixes"] = sound_track_places_and_mixes;
    tests["sound_file_is_wav"] = sound_file_is_wav;
    tests["clock_generator_registers"] = clock_generator_registers;
    tests["camera_sensor_registers"] = camera_sensor_registers;
    tests["camera_port_fills_buffers"] = camera_port_fills_buffers;
    tests["dmac_paces_sound"] = dmac_paces_sound;
    tests["register_list_starts"] = register_list_starts;
    tests["register_list_refreshes"] = register_list_refreshes;
}
