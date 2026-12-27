// The memory card slot: its controller and an ordinary Memory Stick in it. docs/hardware/msif.md.
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include <filesystem>
#include "common/io.h"
#include "firmware/card_seed.h"
#include "firmware/keys.h"
#include "firmware/sce.h"
#include "hw/board/card_auth.h"
#include "hw/board/memory_stick.h"
#include "hw/soc/msif.h"
#include "hw/soc/pervasive.h"
#include "machine/card_check.h"
#include "machine/input_script.h"
#include "machine/plugs.h"
#include "machine/vita_machine.h"
#include "test_util.h"

using fs_path = std::filesystem::path;

using namespace vitaemu;

namespace {

constexpr Addr kRam = 0x40000000, kHost = 0xE0900000;
constexpr Picoseconds kMicro = 1'000'000;
constexpr std::uint32_t kHostReset = 0x8000, kHostSet = 0x6025, kSerialBus = 0x80;
constexpr std::uint32_t kReady = 0x1000, kTimeout = 0x0100, kCalls = 0x2000, kFifo = 0x4000;

Bytes pattern(std::uint64_t lba) {
    Bytes out(kSectorSize);
    for (std::size_t i = 0; i < out.size(); i++)
        out[i] = static_cast<std::uint8_t>(i * 7 + lba * 31 + (i >> 8));
    return out;
}

struct Rig {
    Scheduler scheduler;
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x90000);
    std::shared_ptr<MemoryBlockDevice> file = std::make_shared<MemoryBlockDevice>(4096);
    MemoryStick stick{file, diag};
    unsigned hz = 18'500'000, alarms = 0;
    bool line = false;
    std::shared_ptr<Msif> host =
        std::make_shared<Msif>(bus, diag, scheduler, [this] { return scheduler.now(); }, [this] { alarms++; });

    explicit Rig(bool with_stick = true) {
        for (std::uint64_t lba = 0; lba < 8; lba++)
            file->write(lba, 1, pattern(lba));
        bus.map_ram(kRam, ram, 0, 0x90000, "ram");
        bus.map_device(kHost, 0x1000, host);
        bus.set_observer(&diag);
        host->on_interrupt = [this](bool level) { line = level; };
        host->card_clock = [this] { return hz; };
        host->set_power(true);
        if (with_stick)
            host->plug(&stick);
        w(0x3C, 2, kHostReset);
        w(0x3C, 2, kHostSet | kSerialBus);
        scheduler.advance(10'000 * kMicro);
    }
    std::uint32_t r(Addr o, unsigned size) {
        std::uint32_t v = 0;
        CHECK(bus.read(kHost + o, size, v));
        return v;
    }
    void w(Addr o, unsigned size, std::uint32_t v) { CHECK(bus.write(kHost + o, size, v)); }
    // The clock goes to the next event. How long that took.
    Picoseconds next() {
        const Picoseconds left = scheduler.until_next_event();
        CHECK(left != UINT64_MAX);
        scheduler.advance(left);
        return left;
    }
    // A packet to the stick. The status at its end, without what the stick does then.
    std::uint32_t send(unsigned kind, const Bytes& data) {
        w(0x30, 2, kind << 12 | static_cast<unsigned>(data.size()));
        Bytes all = data;
        all.resize((data.size() + 7) / 8 * 8);
        for (std::size_t i = 0; i < all.size(); i += 8) {
            CHECK(r(0x38, 2) & kFifo);
            w(0x34, 4, rd32(all, i));
            w(0x34, 4, rd32(all, i + 4));
        }
        CHECK(!(r(0x38, 2) & (kFifo | kReady)) && !line);
        next();
        CHECK(line);
        const std::uint32_t status = r(0x38, 2);
        CHECK(!line);  // read away
        return status;
    }
    Bytes receive(unsigned kind, unsigned size) {
        w(0x30, 2, kind << 12 | size);
        CHECK(!(r(0x38, 2) & kFifo));
        next();
        Bytes all;
        while (all.size() < size) {
            CHECK((r(0x38, 2) & (kFifo | kReady)) == kFifo);
            for (unsigned i = 0; i < 2; i++) {
                all.resize(all.size() + 4);
                wr32(all, all.size() - 4, r(0x34, 4));
            }
        }
        CHECK(line && (r(0x38, 2) & (kFifo | kReady | kTimeout)) == kReady);
        all.resize(size);
        return all;
    }
    std::uint32_t command(unsigned code) {  // the stick's answer to it
        CHECK((send(tpc::command, {static_cast<std::uint8_t>(code)}) & 0xFF00) == kReady);
        next();
        CHECK(line);
        return r(0x38, 2);
    }
    void four_bits() {
        CHECK(send(tpc::set_registers, {2, 1, 0x10, 1}) == kReady);
        CHECK(send(tpc::write_register, {0}) == kReady);
        w(0x3C, 2, kHostSet);
        hz = 37'000'000;
    }
    void program(std::initializer_list<std::uint16_t> code, unsigned mode = 0xE0) {
        w(0x02, 2, 0);
        for (const std::uint16_t word : code)
            w(0x20, 2, word);
        CHECK(r(0x02, 2) == code.size());
        w(0x00, 2, mode);
        w(0x02, 2, 0);
    }
    void start() { w(0x00, 2, r(0x00, 2) | 1); }
    // Until it is over; the result.
    std::uint32_t finish() {
        while (!(r(0x00, 2) & 4))
            next();
        CHECK(line && !(r(0x00, 2) & 1));
        w(0x00, 2, r(0x00, 2) | 8);
        CHECK(!line && !(r(0x00, 2) & 0xD));
        return r(0x08, 2);
    }
    std::uint32_t result(std::initializer_list<std::uint16_t> code, unsigned mode = 0xE0) {
        program(code, mode);
        start();
        return finish();
    }
    void long_command(unsigned code, unsigned count, std::uint32_t sector) {
        for (const unsigned b : {code, count >> 8, count, sector >> 24, sector >> 16, sector >> 8, sector})
            w(0x24, 1, b & 0xFF);
        w(0x10, 2, count);
    }
    void channel(Addr data, Addr next_piece, std::uint32_t control) {
        w(0x90, 4, data);
        w(0x94, 4, next_piece);
        w(0x98, 4, control);
    }
    bool stopped_for(const std::string& word) const {
        return diag.stopped() && diag.report().detail.find(word) != std::string::npos;
    }
};

// Asks for sectors and takes them as long as the stick has some.
const std::initializer_list<std::uint16_t> kReader = {
    0x2721, 0x9807, 0x0308, 0x89B8, 0x0020, 0xFFDF,  // 0: the command; 3: are there data?
    0xA188, 0x27A2, 0x2A00, 0x0308,                  // 6: no, to 14; 7: a sector
    0x8460, 0x0000, 0xA1F7, 0x0000,                  // 10: one less; 12: some are left, to 3
    0x4700, 0x0007, 0x0301};                         // 14: code 7

void memory_stick_sizes() {
    Diagnostics diag;
    // What it says of its size comes to the file's own.
    const auto told = [&](std::uint64_t sectors) {
        MemoryStick stick(std::make_shared<MemoryBlockDevice>(sectors), diag);
        stick.set_power(true);
        (void)stick.begun();
        stick.finish();
        CHECK(stick.take(tpc::long_command, Bytes{0x24, 0, 1, 0, 0, 0, 0}) && stick.begun() == MemoryStick::kAccess);
        stick.finish();
        Bytes a(512);
        CHECK(stick.give(tpc::read_long_data, a));
        const auto big = [&](std::size_t at) { return static_cast<std::uint32_t>(a[at] << 8 | a[at + 1]); };
        CHECK(big(0) == 0xA5C3 && a[4] == 1 && a[0x18] == 0x10);
        const std::size_t info = big(0x12);
        CHECK(big(0x10) == 0 && big(0x14) == 0 && big(0x16) == 96 && info >= 0x1A0 && info + 96 <= a.size());
        CHECK(a[info] == 2 && big(info + 44) == 512 && big(info + 4) > big(info + 6) && a[info + 56] == 0);
        CHECK(!(a[info + 46] & 0xC0));
        return std::uint64_t{big(info + 2)} * big(info + 6);
    };
    for (const std::uint64_t sectors : {32ull, 65536ull, 32ull * 0xF800, 64ull * 0x7C01, 1ull << 26})
        CHECK(told(sectors) == sectors);
    for (const std::uint64_t sectors : {0ull, 31ull, 33ull, 32ull * 0xF801, (1ull << 26) + 2048})
        CHECK(throws<FormatError>([&] { told(sectors); }));
    CHECK(!diag.stopped());
}

void memory_stick_answers() {
    Rig rig;
    CHECK(rig.alarms > 0);
    // Who it is: a PRO, nothing else, and not write protected.
    CHECK(rig.send(tpc::set_registers, {0, 8, 0x10, 8}) == kReady);
    CHECK(rig.receive(tpc::read_register, 8) == (Bytes{0, 0x80, 0, 0, 1, 0, 0, 0}));
    CHECK(rig.receive(tpc::get_interrupt, 1) == Bytes{0x80});
    // The commands of a Vita memory card: refused, and one it has is not. On the serial bus the
    // stick calls, and does not say what for.
    for (unsigned code = 0x48; code <= 0x4B; code++) {
        CHECK(rig.command(code) == kCalls);
        CHECK(rig.receive(tpc::get_interrupt, 1) == Bytes{0x01});
    }
    CHECK(rig.command(0x25) == kCalls && rig.receive(tpc::get_interrupt, 1) == Bytes{0x80});
    // On four lines it does.
    rig.four_bits();
    CHECK(rig.command(0x48) == (kCalls | 0x01));
    CHECK(rig.command(0x25) == (kCalls | 0x80));
    // Two sectors by packets, with the command's numbers in registers.
    CHECK((rig.send(tpc::set_registers, {0x10, 8, 0x11, 6}) & 0xFF00) == kReady);
    CHECK((rig.send(tpc::write_register, {0, 2, 0, 0, 0, 3}) & 0xFF00) == kReady);
    CHECK(rig.receive(tpc::read_register, 8) == (Bytes{0, 0, 2, 0, 0, 0, 3, 0}));
    CHECK(rig.command(0x20) == (kCalls | 0x20));
    CHECK(rig.receive(tpc::read_long_data, 512) == pattern(3));
    CHECK(rig.next() == MemoryStick::kGap && rig.r(0x38, 2) == (kCalls | 0x20));
    CHECK(rig.receive(tpc::read_long_data, 512) == pattern(4));
    rig.next();
    CHECK(rig.r(0x38, 2) == (kCalls | 0x80));
    // Then there is nothing left to give.
    rig.w(0x30, 2, 0x2200);
    rig.next();
    CHECK(rig.line && (rig.r(0x38, 2) & (kTimeout | kReady)) == kTimeout);
    // Past its end, and none at all
    for (const Bytes& numbers : {Bytes{0, 2, 0, 0, 0x0F, 0xFF}, Bytes{0, 0, 0, 0, 0, 0}}) {
        CHECK((rig.send(tpc::write_register, numbers) & 0xFF00) == kReady);
        CHECK(rig.command(0x20) == (kCalls | 0xC0));
    }
    CHECK(!rig.diag.stopped());
    // It begins anew with its supply, and says nothing without.
    rig.host->set_power(false);
    rig.w(0x30, 2, 0x7001);
    rig.next();
    CHECK(rig.r(0x38, 2) == kTimeout);
    rig.host->set_power(true);
    CHECK(rig.stick.bus_width() == 1);
    rig.w(0x3C, 2, kHostSet | kSerialBus);
    CHECK(rig.receive(tpc::get_interrupt, 1) == Bytes{0});  // it starts
    const Picoseconds left = rig.next();
    CHECK(left > 4'000 * kMicro && left < MemoryStick::kStart);
    CHECK(!rig.line && !(rig.r(0x38, 2) & kCalls));  // and does not call for that
    CHECK(rig.receive(tpc::get_interrupt, 1) == Bytes{0x80});
}

// What an ordinary stick could do and this one does not have stops the run by its name.
void memory_stick_not_modelled() {
    for (const unsigned code : {0x26u, 0x40u, 0x47u, 0x4Cu}) {
        Rig rig;
        rig.w(0x30, 2, 0xE001);
        rig.w(0x34, 4, code);
        rig.w(0x34, 4, 0);
        rig.next();
        char name[24];
        std::snprintf(name, sizeof name, "command %02x", code);
        CHECK(rig.diag.report().kind == "memory stick" && rig.stopped_for(name));
    }
    const auto packet = [](unsigned kind, const Bytes& window, unsigned size, unsigned value) {
        Rig rig;
        CHECK(rig.send(tpc::set_registers, window) == kReady);
        rig.w(0x30, 2, kind << 12 | size);
        if (kind >= 8) {
            rig.w(0x34, 4, value);
            rig.w(0x34, 4, 0);
        }
        rig.next();
        return rig.diag.stopped() ? rig.diag.report().detail : std::string();
    };
    CHECK(packet(tpc::write_register, {0, 1, 0x10, 1}, 1, 0).empty());
    CHECK(packet(tpc::write_register, {0, 1, 0x10, 1}, 1, 0x40).find("bus") != std::string::npos);  // eight lines
    CHECK(packet(tpc::write_register, {0, 1, 0x0F, 1}, 1, 0).find("register 0f") != std::string::npos);
    CHECK(packet(tpc::write_register, {0, 1, 0x17, 2}, 2, 0).find("register 17") != std::string::npos);
    CHECK(packet(tpc::write_register, {0, 1, 0x10, 2}, 1, 0).find("packet 0b of 1") != std::string::npos);
    CHECK(packet(tpc::read_register, {0x17, 2, 0x10, 1}, 2, 0).find("register 17") != std::string::npos);
    CHECK(packet(tpc::read_register, {0, 2, 0x10, 1}, 1, 0).find("packet 04 of 1") != std::string::npos);
    CHECK(packet(tpc::write_short_data, {0, 1, 0x10, 1}, 8, 0).find("packet 0c of 8") != std::string::npos);
    CHECK(packet(tpc::read_short_data, {0, 1, 0x10, 1}, 8, 0).find("packet 03 of 8") != std::string::npos);
}

void msif_registers() {
    Rig rig(false);
    // After a reset
    rig.w(0x3C, 2, kHostReset);
    CHECK(rig.r(0x3C, 2) == 0x20A5 && rig.r(0x38, 2) == 0);
    // The words the driver writes down after an error
    for (const Addr o : {0x04, 0x08, 0x10, 0x14, 0x18, 0x1C, 0x2C, 0x30, 0x38, 0x40,
                         0x44, 0x80, 0x84, 0x88, 0x8C, 0x90, 0x94, 0x98, 0x9C, 0xA0})
        CHECK(rig.r(o, 4) == 0);
    rig.w(0x0C, 4, 0x1234'5678);
    rig.w(0x10, 2, 0x4321);
    rig.w(0x00, 2, 0x90);
    rig.w(0x02, 2, 0xAB);
    CHECK(rig.r(0x0C, 4) == 0x1234'5678 && rig.r(0x10, 2) == 0x4321 && rig.r(0x00, 4) == 0x00AB'0090);
    for (Addr o = 0x80; o <= 0xA0; o += 4)
        rig.w(o, 4, 0x1000 + o);
    for (Addr o = 0x80; o <= 0xA0; o += 4)
        CHECK(rig.r(o, 4) == 0x1000 + o);
    rig.w(0x04, 2, 4);
    CHECK(rig.r(0x04, 2) == 4 && rig.r(0xA0, 4) == 0x10A0 && rig.r(0x02, 2) == 0xAB);
    // Its reset ends by itself and takes the interface's settings along; DMA is not in it.
    rig.w(0x04, 2, 1);
    CHECK(rig.r(0x04, 2) == 0 && rig.r(0xA0, 4) == 0 && rig.r(0x00, 4) == 0 && rig.r(0x0C, 4) == 0 &&
          rig.r(0x90, 4) == 0x1090);
    rig.host->reset();
    CHECK(rig.r(0x90, 4) == 0 && !rig.diag.stopped());
    for (const auto& [o, size] : {std::pair<Addr, unsigned>{0x06, 2},
                                  {0x14, 2},
                                  {0x20, 2},
                                  {0x24, 1},
                                  {0x28, 2},
                                  {0x34, 4},
                                  {0x38, 1},
                                  {0x48, 4},
                                  {0x80, 2},
                                  {0xA4, 4},
                                  {0x100, 4}})
        CHECK(throws<UnmappedOffset>([&, o = o, size = size] { rig.host->read(o, size); }));
    for (const auto& [o, size] : {std::pair<Addr, unsigned>{0x00, 4},
                                  {0x08, 2},
                                  {0x16, 2},
                                  {0x20, 4},
                                  {0x24, 2},
                                  {0x28, 4},
                                  {0x34, 4},
                                  {0x40, 4},
                                  {0xA4, 4}})
        CHECK(throws<UnmappedOffset>([&, o = o, size = size] { rig.host->write(o, size, 0); }));
    for (const auto& [o, value] : {std::pair<Addr, unsigned>{0x00, 2}, {0x00, 0x100}, {0x02, 0x100}, {0x04, 2}}) {
        Rig other(false);
        other.w(o, 2, value);
        CHECK(other.stopped_for("unknown bits"));
    }
    constexpr unsigned kClocks[][2] = {{0, 12'000'000},       {1, 24'000'000},       {2, 48'000'000},
                                       {3, 12'000'000},       {0x10000, 18'500'000}, {0x10001, 37'000'000},
                                       {0x10002, 55'500'000}, {0x10003, 12'000'000}, {0x10011, 37'000'000}};
    for (const auto& [select, hz] : kClocks)
        CHECK(Msif::clock_of(select) == hz);
}

void msif_packets() {
    Rig rig;
    // How long one is on the bus: its kind, its data, a checksum of two bytes, and 8 clocks
    const auto takes = [&](unsigned clocks) {
        rig.w(0x30, 2, 0x7001);
        const Picoseconds time = rig.next(), wanted = clocks * 1'000'000'000'000ull / rig.hz;
        CHECK(time + 100 > wanted && time < wanted + 100);
        CHECK(rig.r(0x38, 2) & kFifo);
        rig.r(0x34, 4);
        CHECK(rig.r(0x38, 2) & kFifo);  // always two words
        rig.r(0x34, 4);
        CHECK((rig.r(0x38, 2) & 0xFF00) == kReady && !rig.line);
    };
    takes(40);
    rig.hz = 12'000'000;
    takes(40);
    rig.four_bits();
    takes(16);
    // Events stay for whoever does not read them away; ones written clear them, and only them.
    rig.w(0x3C, 2, kHostSet & ~0x4000u);
    rig.w(0x30, 2, 0xE001);
    rig.w(0x34, 4, 0x25);
    rig.w(0x34, 4, 0);
    rig.next();
    rig.next();
    CHECK(rig.r(0x38, 2) == (kCalls | kReady | 0x80) && rig.r(0x38, 4) == (kCalls | kReady | 0x80) && rig.line);
    rig.w(0x38, 2, kReady);
    CHECK(rig.r(0x38, 2) == (kCalls | 0x80) && rig.line);
    rig.w(0x38, 2, kCalls);
    CHECK(rig.r(0x38, 2) == 0x80 && !rig.line);
    // It does not hear the stick with the bit for that clear.
    rig.w(0x3C, 2, kHostSet & ~kCalls);
    rig.w(0x30, 2, 0xE001);
    rig.w(0x34, 4, 0x25);
    rig.w(0x34, 4, 0);
    rig.next();
    CHECK(rig.r(0x38, 2) == kReady);
    rig.next();
    CHECK(rig.r(0x38, 2) == 0x80 && !rig.line);
    // On the wrong bus, after a reset of this side only, nobody answers.
    rig.w(0x3C, 2, kHostReset);
    rig.w(0x3C, 2, kHostSet | kSerialBus);
    rig.w(0x30, 2, 0x7001);
    rig.next();
    CHECK(rig.line && rig.r(0x38, 2) == kTimeout);
    // A reset forgets a packet; so does nobody else.
    rig.w(0x30, 2, 0x7001);
    rig.w(0x3C, 2, kHostReset);
    CHECK(rig.scheduler.until_next_event() == UINT64_MAX);
    CHECK(throws<UnmappedOffset>([&] { rig.host->read(0x34, 4); }) &&
          throws<UnmappedOffset>([&] { rig.host->write(0x34, 4, 0); }));
    // An empty slot
    rig.host->plug(nullptr);
    rig.w(0x30, 2, 0x7001);
    rig.next();
    CHECK((rig.r(0x38, 2) & 0xFF00) == kTimeout && !rig.diag.stopped());

    const auto stops = [](std::uint32_t word, const char* why, unsigned hz = 12'000'000, bool twice = false) {
        Rig bad;
        bad.hz = hz;
        if (twice)
            bad.w(0x30, 2, 0x7001);
        bad.w(0x30, 2, word);
        return bad.stopped_for(why);
    };
    CHECK(stops(0x1001, "no known kind") && stops(0x5008, "no known kind") && stops(0x7000, "without data"));
    CHECK(stops(0x7001, "no clock", 0) && stops(0x7001, "another", 12'000'000, true));
}

void msif_programs() {
    Rig rig;
    // Halts with a code of their own, at one past the instruction; the way out has the code set before
    CHECK(rig.result({0x0000}) == 0x5040 && rig.r(0x02, 2) == 1);
    CHECK(rig.result({0x0005}, 0x60) == 0x4245);
    CHECK(rig.result({0x4700, 0x000B, 0x0301}, 0x90) == 0x404B && rig.r(0x02, 2) == 3);
    CHECK(rig.result({0x0301}) == 0x5040);  // that code is gone
    // Ways: always, if equal, if not, backwards
    CHECK(rig.result({0xA282, 0x0001, 0x0002}) == 0x5042);
    CHECK(rig.result({0xA283, 0x0001, 0x0002, 0xA2FF}) == 0x5042);
    CHECK(rig.result({0x8900, 0x0000, 0x0000, 0xA082, 0x0001, 0x0002}) == 0x5042);
    CHECK(rig.result({0x8900, 0x0000, 0x0000, 0xA182, 0x0001, 0x0002}) == 0x5041);
    CHECK(rig.result({0x8900, 0x0001, 0x0000, 0xA082, 0x0001, 0x0002}) == 0x5041);
    CHECK(rig.result({0x8900, 0x0001, 0xFFFE, 0xA182, 0x0001, 0x0002}) == 0x5042);
    CHECK(rig.result({0x8900, 0x0001, 0x0001, 0xA182, 0x0001, 0x0002}) == 0x5041);  // that bit does not count
    // Counting, and waiting between: 3 times 4 ticks
    const Picoseconds from = rig.scheduler.now();
    CHECK(rig.result({0x4400, 0x0003, 0x0204, 0x8460, 0x0000, 0xA1FD, 0x0000}) == 0x5040);
    CHECK(rig.scheduler.now() - from == 1'200 * kMicro && rig.r(0x10, 2) == 0);
    // Whether the stick can be written: the upper byte of the program's word is the lower one here
    CHECK(rig.r(0x28, 4) == 0 && rig.result({0x4600, 0x0100, 0x62A9, 0x0000}) == 0x5040 && rig.r(0x28, 4) == 1);
    // The stick's interrupt register, in the upper byte
    CHECK(rig.result({0x24A1, 0x7001, 0x8AB4, 0x8000, 0x7FFF, 0xA082, 0x0001, 0x0002}) == 0x5042);
    CHECK(rig.result({0x24A1, 0x7001, 0x89B4, 0x8000, 0x0000, 0x8900, 0x8000, 0x0000, 0xA082, 0x0001, 0x0002}) ==
          0x5042);
    // A command with its data in the program: STOP. Its call is the program's, not the status's.
    CHECK(rig.result({0x3421, 0x9807, 0x2500, 0x0000, 0x0000, 0x0000, 0x0308, 0x0000}) == 0x5040);
    CHECK(rig.r(0x38, 2) == 0 && rig.stick.interrupt() == 0x80);
    // Without the bit that lets it read events away it ends at the first packet.
    rig.w(0x3C, 2, (kHostSet | kSerialBus) & ~0x4000u);
    CHECK(rig.result({0xA282, 0x0000, 0x24A1, 0x7001, 0x0000}) == 0x4020 && rig.r(0x02, 2) == 4);
    rig.w(0x3C, 2, kHostSet | kSerialBus);
    // Told to end: over at once, and neither halted nor failed
    rig.program({0x0308, 0x0000});
    rig.start();
    CHECK(rig.r(0x00, 2) == 0xE1 && rig.scheduler.until_next_event() == UINT64_MAX);
    rig.w(0x00, 2, 0xE0);
    CHECK(rig.finish() == 0x4000);
    rig.program({0x02FF, 0x0000});
    rig.start();
    rig.w(0x00, 2, 0xE0);
    CHECK(rig.finish() == 0x4000 && rig.scheduler.until_next_event() == UINT64_MAX);
    rig.program({0x24A1, 0x7001, 0x0000});
    rig.start();
    rig.w(0x04, 2, 1);  // and its reset ends it without a word
    CHECK(rig.r(0x00, 2) == 0 && !rig.line && rig.scheduler.until_next_event() == UINT64_MAX);
    // The stick is gone
    rig.host->plug(nullptr);
    CHECK(rig.result({0x24A1, 0x7001, 0x0000}) == 0x4020 && !rig.diag.stopped());

    const auto stops = [](std::initializer_list<std::uint16_t> code, const std::string& why) {
        Rig bad;
        bad.program(code);
        bad.start();
        return bad.stopped_for(why);
    };
    for (const int code : {0x0010, 0x0100, 0x0300, 0x0309, 0x24A2, 0x27A8, 0x2722, 0x3420, 0x4401, 0x4600, 0x8461,
                           0x89B5, 0xA002, 0xA380, 0xE000})
        CHECK(stops({static_cast<std::uint16_t>(code), 0, 0}, "is not known"));
    CHECK(stops({0x4700, 0x0010}, "is not known") && stops({0x24A1, 0x7002}, "is not known"));
    CHECK(stops({0x27A4, 0x2A00}, "is not known") && stops({0x27A2, 0xDA00}, "is not known"));  // the wrong way
    CHECK(stops({0xA280}, "never ends") && stops({0x2721, 0x9807}, "not written"));
    const auto during = [](Addr o, unsigned value, const char* why) {
        Rig bad;
        bad.program({0x0308, 0x0000});
        bad.start();
        bad.w(o, 2, value);
        return bad.stopped_for(why);
    };
    CHECK(during(0x02, 0, "address") && during(0x20, 0, "written") && during(0x30, 0x7001, "while a program runs"));
}

void msif_reads_sectors() {
    Rig rig;
    rig.four_bits();
    // Three sectors into three pieces of memory, the last two from descriptors
    const Addr one = kRam + 0x1000, two = kRam + 0x3000, list = kRam + 0x100;
    const auto piece = [&](Addr at, Addr data, Addr next, std::uint32_t control) {
        for (const std::uint32_t v : {data, next, control}) {
            CHECK(rig.bus.write(at, 4, v));
            at += 4;
        }
    };
    const auto memory = [&](Addr at, std::size_t size) {
        Bytes out(size);
        CHECK(rig.bus.read_block(at, out));
        return out;
    };
    const auto joined = [](std::initializer_list<unsigned> sectors) {
        Bytes out;
        for (const unsigned lba : sectors) {
            const Bytes p = pattern(lba);
            out.insert(out.end(), p.begin(), p.end());
        }
        return out;
    };
    const auto run = [&](unsigned count, unsigned sector) {
        rig.program(kReader);
        rig.long_command(0x20, count, sector);
        rig.start();
        const Picoseconds from = rig.scheduler.now();
        CHECK(rig.finish() == 0x5040 && rig.r(0x02, 2) == 14 && rig.r(0x10, 2) == 0);
        return rig.scheduler.now() - from;
    };
    piece(list, two, list + 0x40, 0xC000'0000 | 0x100);
    piece(list + 0x40, two + 0x400, 0, 0x8000'0000 | 0x40);
    rig.channel(one, list, 0xC000'0000 | 0x40);
    run(3, 2);
    Bytes both = memory(one, 0x100);
    const Bytes rest = memory(two, 0x500);
    both.insert(both.end(), rest.begin(), rest.end());
    CHECK(both == joined({2, 3, 4}));
    CHECK(memory(one + 0x100, 0x20) == Bytes(0x20) && memory(two + 0x500, 0x20) == Bytes(0x20));
    // A length of 0 is 65536 words
    rig.channel(one, 0, 0x8007'0000);
    run(2, 5);
    CHECK(memory(one, 1024) == joined({5, 6}));
    // What it says of itself, by the same way
    rig.channel(one, 0, 0x8007'0080);
    rig.program(kReader);
    rig.long_command(0x24, 1, 0);
    rig.start();
    CHECK(rig.finish() == 0x5040 && memory(one, 2) == (Bytes{0xA5, 0xC3}));
    // How long a sector more takes, by the card's clock: a console's figures, within 2 %
    constexpr double kMeasured[][2] = {{12e6, 5.7},  {18.5e6, 8.6}, {24e6, 11.1},
                                       {37e6, 16.6}, {48e6, 18.8},  {55.5e6, 18.8}};
    for (const auto& [hz, megabytes] : kMeasured) {
        rig.hz = static_cast<unsigned>(hz);
        rig.channel(one, 0, 0x8007'0000);
        const Picoseconds short_one = run(1, 0);
        rig.channel(one, 0, 0x8007'0000);
        const double each = static_cast<double>(run(101, 0) - short_one) / 100;
        const double found = 512e6 / each;
        CHECK(found > 0.98 * megabytes && found < 1.02 * megabytes);
    }
    // Refused, and past the end: no data, so the program goes its other way
    for (const unsigned code : {0x48u, 0x20u}) {
        rig.program(kReader);
        rig.long_command(code, 1, 4096);
        rig.start();
        CHECK(rig.finish() == 0x5047 && rig.r(0x02, 2) == 17);
    }
    // The stick goes while the program waits for it: that lasts until the driver has enough.
    rig.program(kReader);
    rig.long_command(0x20, 1, 0);
    rig.start();
    rig.next();
    rig.host->plug(nullptr);
    CHECK(rig.scheduler.until_next_event() == UINT64_MAX && (rig.r(0x00, 2) & 5) == 1 && !rig.diag.stopped());

    const auto stops = [](Addr data, Addr next, std::uint32_t control, const char* why) {
        Rig bad;
        bad.four_bits();
        bad.channel(data, next, control);
        bad.program(kReader);
        bad.long_command(0x20, 1, 0);
        bad.start();
        while (!bad.diag.stopped())
            bad.next();
        return bad.stopped_for(why);
    };
    CHECK(stops(kRam, 0, 0, "is not set") && stops(kRam, 0, 0x8000'0010, "longer"));
    CHECK(stops(0x1000'0000, 0, 0x8000'0080, "leaves the memory") &&
          stops(kRam, 0x1000'0000, 0xC000'0010, "descriptor"));
    Rig full;
    full.long_command(0x20, 1, 0);
    full.w(0x24, 1, 0);
    CHECK(full.stopped_for("more than 7"));
}

// Sends sectors as long as the stick wants some, and asks at the end whether it is done.
const std::initializer_list<std::uint16_t> kWriter = {
    0x2721, 0x9807, 0x030B, 0x89B8, 0x0020, 0xFFDF,  // 0: the command; 3: does it want data?
    0xA18C, 0x27A4, 0xDA00, 0x030B,                  // 6: no, to 18; 7: a sector
    0x8460, 0x0000, 0xA1F7,                          // 10: one less; 12: some are left, to 3
    0x89B8, 0x0080, 0xFF7F, 0xA182, 0x0000,          // 13: is it done? 16: no, to 18
    0x4700, 0x0004, 0x0301};                         // 18: code 4

void memory_stick_writes() {
    Rig rig;
    rig.four_bits();
    const auto numbers = [&](const Bytes& n) {
        CHECK((rig.send(tpc::set_registers, {0x10, 8, 0x11, 6}) & 0xFF00) == kReady);
        CHECK((rig.send(tpc::write_register, n) & 0xFF00) == kReady);
    };
    const auto sector = [&](std::uint64_t lba) {
        Bytes out(512);
        rig.file->read(lba, 1, out);
        return out;
    };
    numbers({0, 2, 0, 0, 0, 3});
    CHECK(rig.command(0x21) == (kCalls | 0x20));
    CHECK((rig.send(tpc::write_long_data, pattern(100)) & 0xFF00) == kReady);
    rig.next();
    CHECK(rig.r(0x38, 2) == (kCalls | 0x20));  // it wants the other
    CHECK((rig.send(tpc::write_long_data, pattern(101)) & 0xFF00) == kReady);
    rig.next();
    CHECK(rig.r(0x38, 2) == (kCalls | 0x80));
    CHECK(sector(2) == pattern(2) && sector(3) == pattern(100) && sector(4) == pattern(101) && sector(5) == pattern(5));
    // It has what it asked for, and takes no more.
    CHECK((rig.send(tpc::write_long_data, pattern(102)) & (kTimeout | kReady)) == kTimeout);
    // Past its end, and none at all: nothing is written, not even the part that would fit
    for (const Bytes& n : {Bytes{0, 2, 0, 0, 0x0F, 0xFF}, Bytes{0, 0, 0, 0, 0, 0}}) {
        numbers(n);
        CHECK(rig.command(0x21) == (kCalls | 0xC0));
        CHECK((rig.send(tpc::write_long_data, pattern(102)) & (kTimeout | kReady)) == kTimeout);
    }
    CHECK(sector(4095) == Bytes(512) && sector(0) == pattern(0) && sector(5) == pattern(5));
    // Data go the way the command said, and no other.
    numbers({0, 1, 0, 0, 0, 6});
    CHECK(rig.command(0x20) == (kCalls | 0x20));
    CHECK((rig.send(tpc::write_long_data, pattern(103)) & (kTimeout | kReady)) == kTimeout);
    CHECK(rig.command(0x21) == (kCalls | 0x20));
    rig.w(0x30, 2, 0x2200);
    rig.next();
    CHECK((rig.r(0x38, 2) & (kTimeout | kReady)) == kTimeout);
    CHECK(sector(6) == pattern(6) && !rig.diag.stopped());
}

void msif_writes_sectors() {
    Rig rig;
    rig.four_bits();
    const Addr one = kRam + 0x1000, two = kRam + 0x3000, list = kRam + 0x100;
    const auto sector = [&](std::uint64_t lba) {
        Bytes out(512);
        rig.file->read(lba, 1, out);
        return out;
    };
    const auto run = [&](unsigned count, unsigned at) {
        rig.program(kWriter, 0x90);
        rig.long_command(0x21, count, at);
        rig.start();
        return rig.finish();
    };
    // Three sectors from two pieces of memory, the first of which ends within a sector
    Bytes all;
    for (const unsigned p : {200u, 201u, 202u}) {
        const Bytes one_sector = pattern(p);
        all.insert(all.end(), one_sector.begin(), one_sector.end());
    }
    CHECK(rig.bus.write_block(one, ByteSpan(all).first(0x100)) &&
          rig.bus.write_block(two, ByteSpan(all).subspan(0x100)));
    Addr at = list;
    for (const std::uint32_t v : {two, Addr{0}, 0x8000'0140u}) {
        CHECK(rig.bus.write(at, 4, v));
        at += 4;
    }
    rig.channel(one, list, 0xC000'0000 | 0x40);
    CHECK(run(3, 10) == 0x4040 && rig.r(0x10, 2) == 0);
    CHECK(sector(9) == Bytes(512) && sector(10) == pattern(200) && sector(11) == pattern(201) &&
          sector(12) == pattern(202) && sector(13) == Bytes(512));
    // What was written is read again.
    rig.channel(kRam + 0x8000, 0, 0x8000'0080);
    rig.program(kReader);
    rig.long_command(0x20, 1, 11);
    rig.start();
    Bytes back(512);
    CHECK(rig.finish() == 0x5040 && rig.bus.read_block(kRam + 0x8000, back) && back == pattern(201));
    // Past the end: it wants no data, so the program goes its other way.
    rig.channel(two, 0, 0x8000'0080);
    CHECK(run(1, 4096) == 0x4044);

    const auto stops = [](Addr data, Addr next, std::uint32_t control, const char* why) {
        Rig bad;
        bad.four_bits();
        bad.channel(data, next, control);
        bad.program(kWriter, 0x90);
        bad.long_command(0x21, 1, 0);
        bad.start();
        while (!bad.diag.stopped())
            bad.next();
        Bytes first(512);
        bad.file->read(0, 1, first);
        return bad.stopped_for(why) && first == pattern(0);
    };
    CHECK(stops(kRam, 0, 0, "is not set") && stops(kRam, 0, 0x8000'0010, "longer"));
    CHECK(stops(0x1000'0000, 0, 0x8000'0080, "leaves the memory") &&
          stops(kRam, 0x1000'0000, 0xC000'0010, "descriptor"));
}

// The two programs with which the 3.65 driver writes, from the firmware itself. The console does not
// get as far as using them without a card that has its certificate.
void msif_driver_writes() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    const auto segments =
        sce_decrypt(read_file(fw / "fs" / "os0" / "kd" / "msif.skprx"), KeyStore::load_sceutils_dir(key_dir));
    // They begin like nothing else: a jump, the way out, the long command, and the wait of a write.
    const Bytes begin = {0x82, 0xA2, 0x01, 0x03, 0x21, 0x27, 0x07, 0x98, 0x0B, 0x03};
    std::vector<std::vector<std::uint16_t>> programs;
    for (const SceSegment& s : segments)
        for (auto at = s.data.begin(); (at = std::search(at, s.data.end(), begin.begin(), begin.end())) != s.data.end();
             ++at) {
            CHECK(s.data.end() - at >= 112);  // 56 words: the longer one's
            std::vector<std::uint16_t> words;
            for (int i = 0; i < 112; i += 2)
                words.push_back(static_cast<std::uint16_t>(at[i] | at[i + 1] << 8));
            programs.push_back(words);
        }
    CHECK(programs.size() == 2);
    unsigned serial = 0;
    for (const auto& words : programs) {
        Rig rig;
        if (words[5] == 0x24A1)
            serial++;  // it asks the stick what it wants, as one line cannot say it
        else
            rig.four_bits();
        const auto run = [&](unsigned count, unsigned sector) {
            rig.w(0x02, 2, 0);
            for (const std::uint16_t word : words)
                rig.w(0x20, 2, word);
            rig.w(0x00, 2, 0x90);
            rig.w(0x02, 2, 0);
            rig.long_command(0x21, count, sector);
            rig.channel(kRam + 0x1000, 0, 0x8007'0000 | count * 128);
            rig.start();
            return rig.finish();
        };
        for (unsigned i = 0; i < 5; i++)
            CHECK(rig.bus.write_block(kRam + 0x1000 + i * 512, pattern(300 + i)));
        CHECK(run(5, 20) == 0x4040);
        Bytes sector(512);
        for (unsigned i = 0; i < 5; i++) {
            rig.file->read(20 + i, 1, sector);
            CHECK(sector == pattern(300 + i));
        }
        rig.file->read(25, 1, sector);
        CHECK(sector == Bytes(512));
        CHECK(run(2, 4095) == 0x4043);  // past the end: its code for an error
        rig.file->read(4095, 1, sector);
        CHECK(sector == Bytes(512) && !rig.diag.stopped());
    }
    CHECK(serial == 1);
}

void pervasive_memory_card() {
    Diagnostics diag;
    Pervasive p(diag, nullptr, 0);
    std::vector<bool> line;
    p.on_memory_card = [&](bool level) { line.push_back(level); };
    CHECK(p.read(0x10F40, 4) == 0 && p.read(0x10F44, 4) == 0);
    p.set_memory_card(false);  // it is not there anyway
    CHECK(line.empty());
    p.set_memory_card(true);
    CHECK(p.read(0x10F40, 4) == 1 && p.read(0x10F44, 4) == 2 && line == std::vector<bool>{true});
    p.set_memory_card(true);
    CHECK(line.size() == 1);
    p.set_memory_card(false);
    CHECK(p.read(0x10F40, 4) == 0 && p.read(0x10F44, 4) == 3);
    p.write(0x10F44, 4, 2);
    CHECK(p.read(0x10F44, 4) == 1 && line.back());
    p.write(0x10F44, 4, 1);
    CHECK(p.read(0x10F44, 4) == 0 && !line.back());
    CHECK(throws<UnmappedOffset>([&] { p.write(0x10F40, 4, 1); }));
    // The card stays over a reset, what happened does not.
    p.set_memory_card(true);
    p.reset();
    CHECK(p.read(0x10F40, 4) == 1 && p.read(0x10F44, 4) == 0 && !line.back());
    std::vector<bool> held;
    p.on_msif_reset = [&](bool on) { held.push_back(on); };
    p.write(0x10B0, 4, 1);
    p.write(0x10B0, 4, 0);
    p.write(0x10B4 - 0x24, 4, 1);  // another block's
    CHECK(held == (std::vector<bool>{true, false}) && !diag.stopped());
}

void memory_stick_in_the_machine() {
    VitaMachine m;
    const auto w = [&](Addr at, unsigned size, std::uint32_t v) { CHECK(m.arm_bus.write(at, size, v)); };
    const auto r = [&](Addr at, unsigned size) {
        std::uint32_t v = 0;
        CHECK(m.arm_bus.read(at, size, v));
        return v;
    };
    const auto pending = [&](unsigned id) {
        return r(armmap::gic_distributor + 0x200 + id / 32 * 4, 4) >> id % 32 & 1;
    };
    constexpr Addr kCard = 0xE3110F40, kEvents = 0xE3110F44;
    CHECK(throws<std::logic_error>([&] { m.set_memory_stick(true); }));
    m.set_memory_stick(false);
    CHECK(r(kCard, 4) == 0 && !pending(60));
    m.attach_memory_stick(std::make_shared<MemoryBlockDevice>(32));
    CHECK(throws<std::logic_error>([&] { m.attach_memory_stick(std::make_shared<MemoryBlockDevice>(32)); }));
    m.set_memory_stick(true);
    CHECK(r(kCard, 4) == 1 && r(kEvents, 4) == 2 && pending(60));
    w(kEvents, 4, 2);
    CHECK(!pending(60) && !pending(61));
    // The controller has a clock of its own, a gate and a reset.
    m.msif().set_power(true);
    w(0xE31030B0, 4, 0x10000);
    w(0xE31020B0, 4, 1);
    w(armmap::msif + 0x3C, 2, 0x60A5);
    w(armmap::msif + 0x30, 2, 0x7001);
    m.scheduler.advance(m.scheduler.until_next_event());
    CHECK(r(armmap::msif + 0x38, 2) == 0x4000 && !pending(61));
    r(armmap::msif + 0x34, 4);
    r(armmap::msif + 0x34, 4);
    CHECK(pending(61) && r(armmap::msif + 0x38, 2) == 0x1000 && !pending(61));
    w(0xE31010B0, 4, 1);
    CHECK(r(armmap::msif + 0x3C, 2) == 0x20A5);
    w(0xE31010B0, 4, 0);
    CHECK(!m.cmep.diag.stopped());
    m.set_memory_stick(false);
    CHECK(r(kCard, 4) == 0 && r(kEvents, 4) == 1 && pending(60));
    for (const bool gate : {true, false}) {  // held in reset, or with its gate closed
        VitaMachine other;
        CHECK(other.arm_bus.write(gate ? 0xE31010B0 : 0xE31020B0, 4, gate) &&
              (!gate || other.arm_bus.write(0xE31020B0, 4, 1)));
        CHECK(other.arm_bus.write(armmap::msif + 0x30, 2, 0x7001));
        CHECK(other.cmep.diag.stopped() && other.cmep.diag.report().detail.find("no clock") != std::string::npos);
    }
}

// An SD card in this slot: the controller shows its sectors to the driver as the extended kind of
// card, which has room for its size, and never as a card that can prove itself.
void sd_card_in_the_slot() {
    Diagnostics diag;
    auto file = std::make_shared<MemoryBlockDevice>(2048);
    MemoryStick card(file, diag, MemoryStick::SdCard{});
    card.set_power(true);
    (void)card.begun();
    card.finish();
    const auto command = [&](const Bytes& bytes) {
        CHECK(card.take(tpc::long_command, bytes));
        (void)card.begun();
        card.finish();
        return card.interrupt();
    };
    CHECK(command({0x24, 0, 1, 0, 0, 0, 0}) == MemoryStick::kData);
    Bytes a(512);
    CHECK(card.give(tpc::read_long_data, a));
    const auto big = [&](std::size_t at) {
        return std::uint64_t{a[at]} << 24 | a[at + 1] << 16 | a[at + 2] << 8 | a[at + 3];
    };
    const std::size_t info = big(0x10);
    CHECK(a[0x18] == 0x13 && a[info] == 3 && big(info + 6) * big(info + 32) == 2048);
    CHECK(std::string(a.begin() + info + 64, a.begin() + info + 80) == std::string("VitaEMU SD card\0", 16));
    for (unsigned code = 0x48; code <= 0x4B; code++)
        CHECK(command({static_cast<std::uint8_t>(code), 0, 0, 0, 0, 0, 0}) == MemoryStick::kRefused);
    CHECK(command({0x21, 0, 1, 0, 0, 7, 0xFF}) == MemoryStick::kData);
    CHECK(card.take(tpc::write_long_data, pattern(9)));
    (void)card.begun();
    card.finish();
    CHECK(command({0x20, 0, 1, 0, 0, 7, 0xFF}) == MemoryStick::kData);
    CHECK(card.give(tpc::read_long_data, a) && a == pattern(9) && file->read_bytes(2047 * 512, 512) == a);
    CHECK(!diag.stopped());
    // Larger than any Memory Stick PRO, and what no such card can be.
    struct Sized : BlockDevice {
        explicit Sized(std::uint64_t n) : sectors(n) {}
        std::uint64_t sectors;
        std::uint64_t sector_count() const override { return sectors; }
        void read(std::uint64_t, std::uint32_t, std::span<std::uint8_t>) override {}
        void write(std::uint64_t, std::uint32_t, ByteSpan) override {}
    };
    const auto make = [&](std::uint64_t n) { MemoryStick c(std::make_shared<Sized>(n), diag, MemoryStick::SdCard{}); };
    CHECK(!throws<FormatError>([&] { make(1ull << 29); }) && !throws<FormatError>([&] { make((1ull << 32) - 32); }));
    for (const std::uint64_t n : {0ull, 33ull, 1ull << 32})
        CHECK(throws<FormatError>([&] { make(n); }));
}

// The driver's function that asks a card for its proof, by the numbers of the commands it sends.
void card_check_found() {
    const auto put = [](Bytes& m, std::size_t at, std::initializer_list<std::uint8_t> b) {
        std::copy(b.begin(), b.end(), m.begin() + at);
    };
    const auto function = [&](Bytes& m, std::size_t at) {
        put(m, at, {0x2D, 0xE9, 0xF0, 0x4F});
        put(m, at + 0x64, {0x48, 0x21, 0x20, 0x22});
        put(m, at + 0x80, {0x49, 0x21, 0x40, 0x22});
        put(m, at + 0x150, {0x4A, 0x21});
    };
    const Bytes answer = {0x00, 0x20, 0x70, 0x47};  // movs r0, #0; bx lr
    Bytes m(0x4000);
    CHECK(skip_card_check(m).empty() && m == Bytes(0x4000));
    function(m, 0x15FC);
    function(m, 0x4000 - 0x152);  // up to the very end; not at a multiple of 4
    function(m, 0x2984);
    m[0x2984 + 0x80] = 0x4B;  // another function
    const Bytes before = m;
    CHECK(skip_card_check(m) == std::vector<std::size_t>{0x15FC});
    CHECK(std::equal(answer.begin(), answer.end(), m.begin() + 0x15FC));
    std::copy_n(before.begin() + 0x15FC, 4, m.begin() + 0x15FC);
    CHECK(m == before);  // nothing else changed
    skip_card_check(m);
    CHECK(skip_card_check(m) == std::vector<std::size_t>{0x15FC});  // it still stands
    for (const std::size_t size : {0u, 3u, 0x151u}) {
        Bytes small(size);
        CHECK(skip_card_check(small).empty());
    }
}

void sd_card_script() {
    const auto steps = parse_input_script("100 sd card in\n200 sd card out\n");
    CHECK(steps.size() == 2 && steps[0].controls.memory_stick && !steps[1].controls.memory_stick);
    for (const char* wrong : {"100 sd card", "100 sd in", "100 sd card up"})
        CHECK(throws<std::invalid_argument>([&] { parse_input_script(wrong); }));
}

void memory_stick_script() {
    Controls start;
    start.memory_stick = true;
    const auto steps = parse_input_script("100 memory stick out\n200 memory stick in\n300 lift\n", start);
    CHECK(steps.size() == 3 && !steps[0].controls.memory_stick && steps[1].controls.memory_stick &&
          steps[2].controls.memory_stick);
    for (const char* wrong :
         {"100 memory stick", "100 memory stick up", "100 memory card in", "100 memory in", "100 memory stick in now"})
        CHECK(throws<std::invalid_argument>([&] { parse_input_script(wrong); }));
    CHECK(!throws<std::invalid_argument>([&] { Plugs(true, true, true, true).check(steps); }));
    CHECK(throws<std::invalid_argument>([&] { Plugs(true, true, true).check(steps); }));
    CHECK(Plugs(true, false, false, true).stick_at_first() && !Plugs(true, true, true).stick_at_first());
}

// The shared key derivation and media MAC a genuine Vita memory card authenticates with.
// Reference values are from an independent implementation (Python cryptography: AES-ECB and
// CMAC over triple-DES), so the test is not circular with our own crypto. docs/hardware/msif.md.
void card_media_key_derivation() {
    const Bytes seed = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const Bytes id = hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
    const auto key = vitaemu::card_media_key(seed, id);
    CHECK(Bytes(key.begin(), key.end()) == hex("5e18d1fef61d087ec0a33ed734a7918fc911a312ec749caf"));
}

void card_media_mac_reference() {
    const Bytes key = hex("5e18d1fef61d087ec0a33ed734a7918fc911a312ec749caf");
    // message 1 (40 bytes): mediaId(16) params(7) capacity(1) cardChallenge(8) hostChallenge(8)
    const Bytes message1 =
        hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"
            "20212223242526"
            "1d"
            "1112131415161718"
            "0102030405060708");
    const auto mac1 = vitaemu::card_media_mac(key, message1);
    CHECK(Bytes(mac1.begin(), mac1.end()) == hex("d4aa8572ba6dd13c"));
    // message 2 (16 bytes): hostChallenge(8) cardChallenge(8)
    const Bytes message2 =
        hex("0102030405060708"
            "1112131415161718");
    const auto mac2 = vitaemu::card_media_mac(key, message2);
    CHECK(Bytes(mac2.begin(), mac2.end()) == hex("5eae5e0e4a19703d"));
}

// The card's answer to the console's MAC challenge: 0x48 (host challenge) then 0x49 (the card's
// identity and MAC). The whole 64-byte answer is checked against an independent vector.
void card_auth_mac_challenge() {
    const Bytes seed = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    vitaemu::CardAuth::Identity id{};
    const Bytes mid = hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
    std::copy(mid.begin(), mid.end(), id.media_id.begin());
    const Bytes params = hex("20212223242526");
    std::copy(params.begin(), params.end(), id.media_parameters.begin());
    id.capacity_exponent = 0x1d;

    vitaemu::CardAuth auth(seed, id);
    Bytes request(32, 0);  // 0x48: hostChallenge[8], generation[1], reserved[23]
    put(request, 0, hex("0102030405060708"));
    request[8] = 0x05;  // a generation; the card does not use it
    auth.begin(request);

    const auto answer = auth.answer(hex("1112131415161718"));  // 0x49, with this card challenge
    const Bytes want =
        hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"  // media id
            "20212223242526"
            "1d"                                                  // parameters, capacity exponent
            "1112131415161718"                                    // card challenge
            "d4aa8572ba6dd13c"                                    // MAC over card||hostChallenge
            "000000000000000000000000000000000000000000000000");  // service data
    CHECK(Bytes(answer.begin(), answer.end()) == want);
    auth.accept_proof(Bytes(32, 0));  // 0x4A: the host's proof, accepted
}

// An authenticating card, driven through its packets: 0x48 (host challenge) enters a data phase
// instead of refusing, 0x49 returns a valid auth answer, 0x4A is accepted, and 0x4B -- with no
// certificate -- is still refused. docs/hardware/msif.md.
void card_authenticates() {
    Diagnostics diag;
    auto file = std::make_shared<MemoryBlockDevice>(4096);
    const Bytes seed = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    vitaemu::CardAuth::Identity id{};
    const Bytes mid = hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
    std::copy(mid.begin(), mid.end(), id.media_id.begin());
    id.capacity_exponent = 21;  // 2 MB
    MemoryStick card(file, diag, vitaemu::CardAuth(seed, id));
    card.set_power(true);
    card.begun();
    CHECK(!card.finish());  // its supply start: the stick calls

    const auto run_command = [&](std::uint8_t code) {
        CHECK(card.take(tpc::long_command, Bytes{code, 0, 0, 0, 0, 0, 0}));
        card.begun();
        card.finish();
        return card.interrupt();
    };

    // 0x48: ready for the data phase (kData, not kRefused), then take the 32-byte host challenge.
    CHECK(run_command(0x48) == MemoryStick::kData);
    Bytes request(32, 0);
    put(request, 0, hex("0102030405060708"));
    request[8] = 0x05;  // a generation
    CHECK(card.take(tpc::write_short_data, request));
    card.begun();
    card.finish();
    CHECK(card.interrupt() == MemoryStick::kDone);

    // 0x49: the card's 64-byte answer; its identity and a MAC the console will recompute.
    CHECK(run_command(0x49) == MemoryStick::kData);
    std::array<std::uint8_t, 64> answer{};
    CHECK(card.give(tpc::read_short_data, answer));
    CHECK(std::equal(mid.begin(), mid.end(), answer.begin()));
    const auto key = vitaemu::card_media_key(seed, mid);
    Bytes message(answer.begin(), answer.begin() + 32);
    const Bytes host = hex("0102030405060708");
    message.insert(message.end(), host.begin(), host.end());
    const auto mac = vitaemu::card_media_mac(key, message);
    CHECK(std::equal(mac.begin(), mac.end(), answer.begin() + 32));

    // 0x4A: the host's proof, accepted. 0x4B: refused, since the card has no certificate.
    CHECK(run_command(0x4a) == MemoryStick::kData);
    CHECK(card.take(tpc::write_short_data, Bytes(32, 0)));
    CHECK(run_command(0x4b) == MemoryStick::kRefused);
    CHECK(!diag.stopped());
}

// The certificate seam (command 0x4B): a card given a certificate presents it; a card without
// one refuses -- so a card is accepted only once a genuine certificate is imported.
void card_presents_certificate() {
    Diagnostics diag;
    auto file = std::make_shared<MemoryBlockDevice>(4096);
    const Bytes seed = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    vitaemu::CardAuth::Identity id{};
    const Bytes mid = hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
    std::copy(mid.begin(), mid.end(), id.media_id.begin());
    id.capacity_exponent = 21;  // 2 MB
    Bytes certificate(512, 0);  // {version[4], r[28], s[28], serviceData[452]}
    put(certificate, 0, hex("00000001"));
    for (int i = 0; i < 28; i++) {
        certificate[4 + i] = static_cast<std::uint8_t>(0x40 + i);
        certificate[32 + i] = static_cast<std::uint8_t>(0x80 + i);
    }

    MemoryStick card(file, diag, vitaemu::CardAuth(seed, id, certificate));
    card.set_power(true);
    card.begun();
    CHECK(!card.finish());
    CHECK(card.take(tpc::long_command, Bytes{0x4b, 0, 0, 0, 0, 0, 1}));
    card.begun();
    card.finish();
    CHECK(card.interrupt() == MemoryStick::kData);
    std::array<std::uint8_t, 512> out{};
    CHECK(card.give(tpc::read_long_data, out));
    CHECK(Bytes(out.begin(), out.end()) == certificate);

    MemoryStick plain(file, diag, vitaemu::CardAuth(seed, id));  // no certificate
    plain.set_power(true);
    plain.begun();
    plain.finish();
    CHECK(plain.take(tpc::long_command, Bytes{0x4b, 0, 0, 0, 0, 0, 1}));
    plain.begun();
    plain.finish();
    CHECK(plain.interrupt() == MemoryStick::kRefused);
    CHECK(!diag.stopped());
}

// A Vita memory card is the extended kind (attribute 0x13, class 3, sizes of 32 bits). The driver
// asks only that kind for its certificate, and takes one that authenticates as the ordinary kind
// without: so a card must never say it is ordinary. Its size must fit what its identity says, too.
void card_is_the_extended_kind() {
    Diagnostics diag;
    const auto told = [&](std::uint64_t sectors, unsigned exponent) {
        vitaemu::CardAuth::Identity id{};
        id.capacity_exponent = static_cast<std::uint8_t>(exponent);
        MemoryStick card(std::make_shared<MemoryBlockDevice>(sectors), diag, vitaemu::CardAuth(Bytes(32, 1), id));
        card.set_power(true);
        (void)card.begun();
        card.finish();
        CHECK(card.take(tpc::long_command, Bytes{0x24, 0, 1, 0, 0, 0, 0}));
        (void)card.begun();
        card.finish();
        Bytes a(512);
        CHECK(card.give(tpc::read_long_data, a));
        const auto big16 = [&](std::size_t at) { return static_cast<std::uint32_t>(a[at] << 8 | a[at + 1]); };
        const auto big32 = [&](std::size_t at) { return big16(at) << 16 | big16(at + 2); };
        CHECK(big16(0) == 0xA5C3 && a[4] == 1 && a[0x18] == 0x13);
        const std::size_t info = big32(0x10);
        CHECK(info >= 0x1A0 && big32(0x14) == 96 && info + 96 <= a.size());
        CHECK(a[info] == 3 && big16(info + 44) == 512 && a[info + 56] == 0 && !(a[info + 46] & 0xC0));
        return std::uint64_t{big32(info + 32)} * big32(info + 6);
    };
    CHECK(told(4096, 21) == 4096);
    CHECK(told(65536, 25) == 65536);
    CHECK(told(1ull << 27, 36) == 1ull << 27);  // 64 GB: more than an ordinary stick can have
    CHECK(told(4096, 22) == 4096);              // half of what it says is the least
    for (const unsigned exponent : {0u, 20u, 23u, 64u, 255u})
        CHECK(throws<FormatError>([&] { told(4096, exponent); }));
    CHECK(throws<FormatError>([&] { told(4097, 22); }));
    CHECK(!diag.stopped());
}

// What a console could send that the driver never does. A command ends the one before it, whatever
// that was still waiting for; and nothing the console sends may do more than stop the run.
void card_out_of_turn() {
    vitaemu::CardAuth::Identity id{};
    id.capacity_exponent = 21;
    const auto file = std::make_shared<MemoryBlockDevice>(4096);
    file->write_bytes(0, Bytes(512, 0x5A));
    struct Rig {
        Diagnostics diag;
        MemoryStick card;
        Rig(std::shared_ptr<BlockDevice> f, const vitaemu::CardAuth::Identity& i)
            : card(std::move(f), diag, vitaemu::CardAuth(Bytes(32, 1), i, Bytes(512, 0xCE))) {
            power();
        }
        void power() {
            card.set_power(false);
            card.set_power(true);
            (void)card.begun();
            card.finish();
        }
        void run(std::uint8_t code, std::uint8_t count = 0) {
            CHECK(card.take(tpc::long_command, Bytes{code, 0, count, 0, 0, 0, 0}));
            (void)card.begun();
            card.finish();
        }
    };
    Bytes sector(512), answer(64);
    {
        Rig rig(file, id);
        rig.run(0x4B);
        rig.run(0x20, 1);  // instead of taking the certificate
        CHECK(rig.card.give(tpc::read_long_data, sector) && sector == Bytes(512, 0x5A));
        rig.run(0x48);
        rig.run(0x20, 1);  // instead of the challenge, which then belongs to no command
        CHECK(!rig.card.take(tpc::write_short_data, Bytes(32)) && rig.diag.stopped());
    }
    {
        Rig rig(file, id);
        rig.run(0x48);
        CHECK(!rig.card.take(tpc::write_short_data, Bytes(16)) && rig.diag.stopped());
    }
    {
        Rig rig(file, id);
        for (const std::uint8_t code : Bytes{0x48, 0x49, 0x4A}) {  // their data are no sectors
            rig.run(code);
            CHECK(!rig.card.give(tpc::read_long_data, sector) && !rig.card.take(tpc::write_long_data, Bytes(512, 1)));
        }
        CHECK(!rig.diag.stopped());
        rig.run(0x49);  // no challenge yet
        CHECK(!rig.card.give(tpc::read_short_data, answer) && rig.diag.stopped());
    }
    {
        Rig rig(file, id);
        rig.run(0x48);
        CHECK(rig.card.take(tpc::write_short_data, Bytes(32)));
        rig.power();
        rig.run(0x49);  // the challenge went with the supply
        CHECK(!rig.card.give(tpc::read_short_data, answer) && rig.diag.stopped());
    }
}

void card_from_file() {
    const Bytes seed(32, 1);
    Bytes file(24 + 512);
    for (std::size_t i = 0; i < file.size(); i++)
        file[i] = static_cast<std::uint8_t>(i * 7 + i / 256);
    const auto card = vitaemu::CardAuth::from_file(seed, file);
    CHECK(std::equal(file.begin(), file.begin() + 16, card.identity().media_id.begin()));
    CHECK(std::equal(file.begin() + 16, file.begin() + 23, card.identity().media_parameters.begin()));
    CHECK(card.identity().capacity_exponent == file[23]);
    CHECK(card.certificate() && std::equal(file.begin() + 24, file.end(), card.certificate()->begin()));

    const auto without = vitaemu::CardAuth::from_file(seed, ByteSpan(file).first(24));
    CHECK(!without.certificate() && without.identity().capacity_exponent == file[23]);
    for (const std::size_t size : {0u, 16u, 23u, 25u, 512u, 535u, 537u})
        CHECK(throws<FormatError>([&] { (void)vitaemu::CardAuth::from_file(seed, Bytes(size)); }));
}

// Two runs with the same card are the same run: its challenges do not come from the host.
void card_challenges_repeat() {
    Diagnostics diag;
    const auto challenge = [&] {
        vitaemu::CardAuth::Identity id{};
        id.capacity_exponent = 21;
        MemoryStick card(std::make_shared<MemoryBlockDevice>(4096), diag, vitaemu::CardAuth(Bytes(32, 1), id));
        card.set_power(true);
        (void)card.begun();
        card.finish();
        std::vector<Bytes> out;
        for (int i = 0; i < 2; i++) {
            const auto run = [&](std::uint8_t code) {
                CHECK(card.take(tpc::long_command, Bytes{code, 0, 0, 0, 0, 0, 0}));
                (void)card.begun();
                card.finish();
            };
            run(0x48);
            CHECK(card.take(tpc::write_short_data, Bytes(32, 0)));
            run(0x49);
            Bytes answer(64);
            CHECK(card.give(tpc::read_short_data, answer));
            out.emplace_back(answer.begin() + 24, answer.begin() + 32);
        }
        return out;
    };
    const auto first = challenge();
    CHECK(first == challenge() && first[0] != first[1]);
}

// The media-key seed sits at offset 0xba8 in the decrypted rmauth_sm LOAD segment (vaddr 0x80bba8,
// base 0x80b000). rmauth_media_seed must read those 32 bytes, and refuse a module too small.
void card_seed_from_module() {
    Bytes module(0xcc0, 0x11);
    for (int i = 0; i < 32; i++)
        module[vitaemu::kRmauthSeedOffset + i] = static_cast<std::uint8_t>(0x30 + i);
    const auto seed = vitaemu::rmauth_media_seed(module);
    CHECK(Bytes(seed.begin(), seed.end()) ==
          Bytes(module.begin() + vitaemu::kRmauthSeedOffset, module.begin() + vitaemu::kRmauthSeedOffset + 32));
    // Another firmware's module has it who knows where: no seed is better than a wrong one.
    for (const std::size_t size :
         {std::size_t{0}, vitaemu::kRmauthSeedOffset + 8, std::size_t{0xcbc}, std::size_t{0xcc4}})
        CHECK(throws<FormatError>([&] { vitaemu::rmauth_media_seed(Bytes(size, 0)); }));
}

// The seed VitaEMU decrypts from the real rmauth_sm.self must equal the same bytes in sceutils'
// own decrypted ELF (fs_dec, file offset 0x1ba8) -- a key-material-free check that pins the offset
// and VitaEMU's SELF decryption. Skips without the firmware.
void card_seed_matches_firmware() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    const vitaemu::KeyStore keys = vitaemu::KeyStore::load_sceutils_dir(key_dir);
    const Bytes self = vitaemu::read_file(fw / "fs" / "os0" / "sm" / "rmauth_sm.self");
    const auto seed = vitaemu::rmauth_media_seed_from_self(self, keys);
    const Bytes elf = vitaemu::read_file(fw / "fs_dec" / "os0" / "sm" / "rmauth_sm.elf");
    CHECK(elf.size() >= 0x1ba8 + 32);
    CHECK(Bytes(seed.begin(), seed.end()) == Bytes(elf.begin() + 0x1ba8, elf.begin() + 0x1ba8 + 32));
}

}  // namespace

// A Vita card, once it has mounted, is told a power (performance) class: extended command 22
// (0x16), picking a mode the card advertised. The card takes it and reports done, reading and
// writing nothing, as it does for a STOP. A plain Memory Stick is never sent it. The class the
// console asks for is not checked here, and formatting a card (extended command 16) is not
// modelled: docs/STANDINS.md.
void memory_stick_power_class() {
    Diagnostics diag;
    MemoryStick stick(std::make_shared<MemoryBlockDevice>(65536), diag);
    stick.set_power(true);
    (void)stick.begun();
    stick.finish();
    CHECK(stick.take(tpc::long_command, Bytes{0x16, 0, 0, 0, 0, 0, 2}));
    CHECK(stick.begun() == MemoryStick::kThink);
    stick.finish();
    CHECK(stick.interrupt() == MemoryStick::kDone);
    CHECK(!diag.stopped());
}

// A mounted card is told to sleep when the console suspends: command 17 (0x11). It takes it and
// reports done, as it does for a STOP. The model does not track a sleeping card and keeps answering
// afterward (docs/STANDINS.md). A plain Memory Stick is never sent it.
void memory_stick_sleeps() {
    Diagnostics diag;
    MemoryStick stick(std::make_shared<MemoryBlockDevice>(65536), diag);
    stick.set_power(true);
    (void)stick.begun();
    stick.finish();
    CHECK(stick.take(tpc::command, Bytes{0x11}));
    CHECK(stick.begun() == MemoryStick::kThink);
    stick.finish();
    CHECK(stick.interrupt() == MemoryStick::kDone);
    CHECK(!diag.stopped());
}

// Formatting a mounted card: the console writes media register 23, then sends extended command 16
// (0x10). The model accepts the register write and reports the format done, as it does for a STOP;
// it does not erase or re-lay the card, because the console writes the fresh filesystem itself with
// ordinary sector writes, and reads the existing master boot record first (docs/STANDINS.md). The
// mode (quick or full) and any progress are not distinguished. A plain Memory Stick is never sent
// it. The card goes on answering afterward, as the console's read of the MBR needs.
void memory_stick_formats() {
    Diagnostics diag;
    MemoryStick stick(std::make_shared<MemoryBlockDevice>(65536), diag);
    stick.set_power(true);
    (void)stick.begun();
    stick.finish();
    // The driver's first step: a one-byte write to media register 23.
    CHECK(stick.take(tpc::set_registers, Bytes{0, 1, 23, 1}));
    CHECK(stick.take(tpc::write_register, Bytes{0}));
    // Then the format command itself.
    CHECK(stick.take(tpc::long_command, Bytes{0x10, 0, 0, 0, 0, 0, 0}));
    CHECK(stick.begun() == MemoryStick::kThink);
    stick.finish();
    CHECK(stick.interrupt() == MemoryStick::kDone);
    // It still takes commands: the console next reads the MBR and lays down the new filesystem.
    CHECK(stick.take(tpc::command, Bytes{0x25}));  // STOP, as between transfers
    CHECK(!diag.stopped());
}

void register_msif_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["memory_stick_sizes"] = memory_stick_sizes;
    tests["memory_stick_answers"] = memory_stick_answers;
    tests["memory_stick_not_modelled"] = memory_stick_not_modelled;
    tests["memory_stick_power_class"] = memory_stick_power_class;
    tests["memory_stick_sleeps"] = memory_stick_sleeps;
    tests["memory_stick_formats"] = memory_stick_formats;
    tests["msif_registers"] = msif_registers;
    tests["msif_packets"] = msif_packets;
    tests["msif_programs"] = msif_programs;
    tests["msif_reads_sectors"] = msif_reads_sectors;
    tests["memory_stick_writes"] = memory_stick_writes;
    tests["msif_writes_sectors"] = msif_writes_sectors;
    tests["msif_driver_writes"] = msif_driver_writes;
    tests["pervasive_memory_card"] = pervasive_memory_card;
    tests["memory_stick_in_the_machine"] = memory_stick_in_the_machine;
    tests["memory_stick_script"] = memory_stick_script;
    tests["sd_card_in_the_slot"] = sd_card_in_the_slot;
    tests["card_check_found"] = card_check_found;
    tests["sd_card_script"] = sd_card_script;
    tests["card_media_key_derivation"] = card_media_key_derivation;
    tests["card_media_mac_reference"] = card_media_mac_reference;
    tests["card_auth_mac_challenge"] = card_auth_mac_challenge;
    tests["card_authenticates"] = card_authenticates;
    tests["card_presents_certificate"] = card_presents_certificate;
    tests["card_is_the_extended_kind"] = card_is_the_extended_kind;
    tests["card_challenges_repeat"] = card_challenges_repeat;
    tests["card_from_file"] = card_from_file;
    tests["card_out_of_turn"] = card_out_of_turn;
    tests["card_seed_from_module"] = card_seed_from_module;
    tests["card_seed_matches_firmware"] = card_seed_matches_firmware;
}
