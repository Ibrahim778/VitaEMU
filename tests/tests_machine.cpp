// Tests of the Cmep machine and of stage 0 in its machine form.
#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <filesystem>

#include "boot/install.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "firmware/keys_page.h"
#include "boot/loader_image.h"
#include "machine/cmep_machine.h"
#include "machine/run_command.h"
#include "machine/stage0.h"
#include "mep_asm.h"
#include "storage/block_device.h"
#include "test_firmware.h"
#include "test_util.h"

using namespace vitaemu;
using namespace vitaemu::mepasm;
using fs_path = std::filesystem::path;

namespace {

Bytes ramp(std::size_t n, std::uint8_t first) {
    Bytes b(n);
    for (std::size_t i = 0; i < n; i++)
        b[i] = static_cast<std::uint8_t>(first + i);
    return b;
}
Bytes own(ByteSpan s) { return Bytes(s.begin(), s.end()); }
Bytes padded(ByteSpan s) {
    Bytes b(s.begin(), s.end());
    b.resize(32, 0);
    return b;
}
Bytes reversed(ByteSpan s) { return Bytes(s.rbegin(), s.rend()); }
Bytes mixed(std::size_t n, unsigned seed) {  // no repeats a search could trip on
    Bytes b(n);
    std::uint32_t x = seed * 2654435761u + 1;
    for (std::size_t i = 0; i < n; i++) {
        x = x * 1664525u + 1013904223u;
        b[i] = static_cast<std::uint8_t>(x >> 24);
    }
    return b;
}
std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
std::string hex_of(ByteSpan s) {
    std::string out;
    char two[4];
    for (std::uint8_t b : s) {
        std::snprintf(two, sizeof two, "%02x", b);
        out += two;
    }
    return out;
}

Bytes whole_blocks(Bytes code) {  // a loader body is encrypted in 16-byte blocks; zero is nop
    code.resize((code.size() + 15) & ~std::size_t{15}, 0);
    return code;
}

MachineOptions small() {
    MachineOptions o;
    o.dram_bytes = 0x100000;
    return o;
}

Bytes mem(CmepMachine& m, Addr addr, std::size_t n) {
    Bytes out(n);
    CHECK(m.bus.read_block(addr, out));
    return out;
}

void start(CmepMachine& m, const Asm& code) {
    CHECK(m.bus.write_block(cmepmap::sram, code.bytes()));
    m.cpu.reset();
    m.cpu.set_pc(cmepmap::sram);
}

// ---------------------------------------------------------------- key policy

void key_policy_commands_order() {
    Bytes policy(0x90, 0);
    wr32(policy, 0, (1u << 0) | (1u << 23) | (1u << 24));  // bank 2: only bits 0-23 count
    wr32(policy, 4, (1u << 7) | (1u << 8));                // bank 6: only bits 0-7
    policy[0x10 + 1] = 0x0C;                               // bank 0: slots 10 (never) and 11
    policy[0x30 + 31] = 0x80;                              // bank 3: slot 0x3FF
    policy[0x70 + 0] = 0x01;                               // bank 7: slot 0x700
    const std::uint8_t records[] = {0x10, 0x05, 0xFF,   // slot 0x510 keeps everything
                                    0x0A, 0x00, 0x00,   // slot 0xA: skipped
                                    0x12, 0x02, 0x81,   // slot 0x212 keeps "read by Cmep" and "encrypt"
                                    0xFF, 0xFF, 0x00,   // end
                                    0x13, 0x02, 0x00};  // after the end: ignored
    policy.insert(policy.end(), std::begin(records), std::end(records));
    const std::vector<std::uint32_t> expect = {0x1C1F0200, 0x1C1F0217, 0x1C1F0607, 0x1C1F000B,
                                               0x1C1F0700, 0x1C1F03FF, 0x00000510, 0x0C1E0212};
    CHECK(key_policy_commands(policy) == expect);
    // Banks 1, 4 and 5 interleave with bank 0, slot by slot.
    Bytes banks(0x90, 0);
    banks[0x10] = 0x03;  // bank 0: slots 0, 1
    banks[0x20] = 0x01;  // bank 1: slot 0x100
    banks[0x50] = 0x02;  // bank 4: slot 0x401
    banks[0x60] = 0x01;  // bank 5: slot 0x500
    CHECK(key_policy_commands(banks) ==
          (std::vector<std::uint32_t>{0x1C1F0000, 0x1C1F0100, 0x1C1F0500, 0x1C1F0001, 0x1C1F0401}));
    // No records, and a record cut short at the end: nothing more.
    CHECK(key_policy_commands(Bytes(0x90, 0)).empty());
    Bytes cut(0x90, 0);
    cut.push_back(0x12);
    cut.push_back(0x02);
    CHECK(key_policy_commands(cut).empty());
    cut.push_back(0x00);  // complete: locks slot 0x212
    cut.push_back(0x13);
    CHECK(key_policy_commands(cut) == (std::vector<std::uint32_t>{0x1C1F0212}));
    CHECK(throws<FormatError>([&] { key_policy_commands(Bytes(0x8F, 0)); }));
}

// ---------------------------------------------------------------- SMI modulus

void swap_smi_modulus_cases() {
    const Bytes from = mixed(256, 1), to = mixed(256, 2);
    const Bytes filler = mixed(0x900, 3);
    const auto image_with = [&](std::initializer_list<std::pair<std::size_t, Bytes>> parts) {
        Bytes image = filler;
        for (const auto& [at, bytes] : parts)
            std::copy(bytes.begin(), bytes.end(), image.begin() + at);
        return image;
    };
    {
        Bytes image = image_with({{0x123, from}});
        CHECK(!swap_smi_modulus(image, from, to));
        CHECK(image == image_with({{0x123, to}}));
    }
    {
        Bytes image = image_with({{0x7FF, reversed(from)}});  // at the very end
        CHECK(swap_smi_modulus(image, from, to));
        CHECK(image == image_with({{0x7FF, reversed(to)}}));
    }
    const auto refused = [&](Bytes image) {
        const Bytes before = image;
        std::string what;
        try {
            swap_smi_modulus(image, from, to);
        } catch (const FormatError& e) {
            what = lower(e.what());
        }
        CHECK(!what.empty() && image == before);
        for (const Bytes& secret : {from, to, reversed(from), reversed(to)})
            CHECK(what.find(hex_of(ByteSpan(secret).first(4))) == std::string::npos);
        return what;
    };
    CHECK(refused(filler).find("not found") != std::string::npos);
    CHECK(refused(image_with({{0x100, from}, {0x300, from}})).find("2 times") != std::string::npos);
    CHECK(refused(image_with({{0x100, from}, {0x300, reversed(from)}})).find("2 times") != std::string::npos);
    CHECK(refused(Bytes(100, 0)).find("not found") != std::string::npos);  // shorter than a modulus
    // Which way round a modulus is stored shows at its ends.
    Bytes be = mixed(256, 5);
    be.front() = 0xC2;  // top bit set, even
    be.back() = 0x41;   // odd, top bit clear
    CHECK(modulus_big_endian(be) == be && modulus_big_endian(reversed(be)) == be);
    Bytes either = be;
    either.front() = 0xC3;
    either.back() = 0xC1;
    Bytes neither = be;
    neither.back() = 0x40;
    CHECK(throws<FormatError>([&] { modulus_big_endian(either); }));
    CHECK(throws<FormatError>([&] { modulus_big_endian(neither); }));
    CHECK(throws<FormatError>([&] { modulus_big_endian(ByteSpan(be).first(128)); }));
    Bytes image = filler;
    CHECK(throws<std::invalid_argument>([&] { swap_smi_modulus(image, ByteSpan(from).first(255), to); }));
    CHECK(throws<std::invalid_argument>([&] { swap_smi_modulus(image, from, ByteSpan(to).first(128)); }));
}

// ---------------------------------------------------------------- machine

void machine_memory_map() {
    {
        CmepMachine m(small());
        // One SRAM, seen at two addresses.
        CHECK(m.bus.write_block(cmepmap::sram + 0x1FFF0, ramp(16, 1)));
        CHECK(mem(m, cmepmap::sram_cached + 0x1FFF0, 16) == ramp(16, 1));
        for (Addr a : {cmepmap::cache_tags, cmepmap::cache_tags + 0xFFF0, cmepmap::secure_ram0 + 0x7FF0,
                       cmepmap::secure_ram1 + 0x1FFF0, cmepmap::dram, cmepmap::dram + 0xFFFF0}) {
            CHECK(m.bus.write_block(a, ramp(16, 7)));
            CHECK(mem(m, a, 16) == ramp(16, 7));
        }
        for (Addr a : {Addr{0}, Addr{0x100000}, cmepmap::sram + 0x20000, cmepmap::secure_ram0 + 0x8000,
                       cmepmap::dram + 0x100000, cmepmap::sdif0}) {
            std::uint32_t v = 0;
            CHECK(!m.bus.read(a, 4, v));
        }
        // Every device answers at its address.
        std::uint32_t v = 0;
        CHECK(m.bus.read(cmepmap::pervasive, 4, v) && v == 0x42);
        CHECK(m.bus.read(cmepmap::keyring + 0x2C, 4, v) && v == Keyring::initial_flags(0));
        CHECK(m.bus.read(cmepmap::bigmac + 0x24, 4, v) && v == 0);
        CHECK(m.bus.read(cmepmap::mailbox, 4, v) && m.bus.read(cmepmap::boot_status + 4, 4, v));
        CHECK(m.bus.read(cmepmap::status_block, 4, v) && m.bus.read(cmepmap::emmc_engine, 4, v));
        CHECK(m.bus.read(cmepmap::gpio0, 4, v) && m.bus.read(cmepmap::gpio1, 4, v));
        CHECK(m.bus.read(cmepmap::uart0 + 0x28, 4, v) && m.bus.read(cmepmap::uart0 + 0x60000 + 0x28, 4, v));
        CHECK(m.bus.read(cmepmap::keyring_readout + (0x500 - 0x400) * 0x20, 4, v));
    }
    const auto run_load = [](Addr target) {
        CmepMachine m(small());
        Asm a(cmepmap::sram);
        a.li(r1, target);
        a.lw(r2, r1);
        a.sleep();
        start(m, a);
        CHECK(m.run(1000) == CmepMachine::End::Stopped);
        CHECK(m.diag.report().kind == "unmapped access" && m.diag.report().pc == cmepmap::sram + 8);
        return lower(m.diag.report().detail);
    };
    CHECK(run_load(0x00100000).find("00100000") != std::string::npos);  // the boot ROM is not there
    CHECK(run_load(cmepmap::sdif0 + 0x2C).find("e0b0002c") != std::string::npos);
    CHECK(run_load(cmepmap::pervasive + 0x4000).find("e3104000") != std::string::npos);  // a register nobody modelled
    {
        // Asleep with nothing that could wake it.
        CmepMachine m(small());
        Asm a(cmepmap::sram);
        a.nop();
        a.label("again");
        a.sleep();
        a.bra("again");
        start(m, a);
        CHECK(m.run(1000) == CmepMachine::End::Idle && !m.diag.stopped());
        CHECK(m.cpu.instructions() < 10);
    }
    {
        CmepMachine m(small());
        Asm a(cmepmap::sram);
        a.label("spin");
        a.addi(r1, 1);
        a.bra("spin");
        start(m, a);
        CHECK(m.run(1000) == CmepMachine::End::Budget && m.cpu.instructions() == 1000);
    }
    {
        // The guest changes its clock through pervasive.
        CmepMachine m(small());
        Asm a(cmepmap::sram);
        a.li(r1, cmepmap::pervasive + 0x3040);
        a.li(r2, 0x10006);
        a.sw(r2, r1);
        a.sleep();
        start(m, a);
        CHECK(m.cpu.clock_hz() == 56'000'000);
        CHECK(m.run(100) == CmepMachine::End::Idle && m.cpu.clock_hz() == 111'000'000);
    }
}

// The loader's first moves, by hand: random word, a Bigmac fill polled to its end,
// the GPIO gate and reset, GPIO 0 pin 7, a keyring commit, a character on a UART.
void machine_guest_sequence() {
    CmepMachine m(small());
    std::vector<std::string> seen;
    m.on_event = [&](const MachineEvent& e) { seen.push_back(e.kind + " " + e.text); };
    Asm a(cmepmap::sram);
    a.li(r1, cmepmap::bigmac);
    a.lw16(r2, 0x3C, r1);
    a.li(r3, cmepmap::dram + 0x1000);
    a.sw16(r3, 0x04, r1);
    a.movu16(r3, 0x100);
    a.sw16(r3, 0x08, r1);
    a.movi8(r3, 0x0C);
    a.sw16(r3, 0x0C, r1);
    a.movi8(r3, 0x5A);
    a.sw16(r3, 0x34, r1);
    a.movi8(r3, 1);
    a.sw16(r3, 0x1C, r1);
    a.label("poll");
    a.lw16(r3, 0x24, r1);
    a.and3(r4, r3, 1);
    a.bnez(r4, "poll");
    a.mov(r9, r3);  // what the status was once the busy bit cleared
    a.li(r1, cmepmap::pervasive);
    a.movi8(r3, 1);
    a.sw16(r3, 0x2100, r1);
    a.label("gate");
    a.lw16(r4, 0x2100, r1);
    a.beqz(r4, "gate");
    a.movi8(r3, 0);
    a.sw16(r3, 0x1100, r1);
    a.label("reset");
    a.lw16(r4, 0x1100, r1);
    a.bnez(r4, "reset");
    a.li(r1, cmepmap::gpio0);
    a.lw(r3, r1);
    a.or3(r3, r3, 0x80);
    a.sw(r3, r1);
    a.movu16(r3, 0x80);
    a.sw16(r3, 0x08, r1);
    a.lw16(r10, 0x34, r1);
    a.li(r1, cmepmap::keyring);
    for (int i = 0; i < 8; i++) {
        a.movi8(r3, 0x11 * (i + 1) & 0x7F);
        a.sw16(r3, 4 * i, r1);
    }
    a.movu16(r3, 0x516);
    a.sw16(r3, 0x20, r1);
    // A Bigmac operation the keyring does not allow: the guest sees a failure, and so does the user.
    a.li(r1, cmepmap::bigmac);
    a.li(r3, cmepmap::dram);
    a.sw16(r3, 0x00, r1);
    a.sw16(r3, 0x04, r1);
    a.movi8(r3, 16);
    a.sw16(r3, 0x08, r1);
    a.movu16(r3, 0x102);
    a.sw16(r3, 0x0C, r1);
    a.movu16(r3, 0x300);
    a.sw16(r3, 0x10, r1);
    a.movi8(r3, 1);
    a.sw16(r3, 0x1C, r1);
    a.lw16(r11, 0x24, r1);
    a.li(r1, cmepmap::uart0 + 0x10000);
    a.movi8(r3, 'K');
    a.sw16(r3, 0x70, r1);
    a.movi8(r3, '\n');
    a.sw16(r3, 0x70, r1);
    a.sleep();
    start(m, a);
    CHECK(m.run(10000) == CmepMachine::End::Idle);
    CHECK(!m.diag.stopped());
    CHECK(mem(m, cmepmap::dram + 0x1000, 0x100) == Bytes(0x100, 0x5A));
    CHECK(mem(m, cmepmap::dram + 0x1100, 4) == Bytes(4, 0) && m.cpu.gpr[r9] == 0);
    CHECK(m.pervasive().peek(0x2100) == 1 && m.pervasive().peek(0x1100) == 0);
    CHECK(m.gpio(0).is_output(7) && m.gpio(0).level(7) && m.cpu.gpr[r10] == 0x80);
    Bytes slot(32, 0);
    for (int i = 0; i < 8; i++)
        slot[4 * i] = static_cast<std::uint8_t>(0x11 * (i + 1) & 0x7F);
    CHECK(own(m.keyring.value(0x516)) == slot && (m.keyring.flags(0x516) & keyflag::has_value));
    CHECK(m.uart(1).text() == "K\n" && m.uart(0).text().empty());
    CHECK(m.cpu.gpr[r11] == 2 && seen.size() == 2 && seen[0].find("bigmac refused the key slot is empty") == 0);
    CHECK(seen[1] == "uart K");
    CHECK(m.events().size() == 2 && m.events()[1].kind == "uart" && m.events()[1].instruction > 40);
    // Two machines with one seed draw the same random word; another seed, another word.
    const auto first_word = [&](std::uint64_t seed) {
        MachineOptions o = small();
        o.seed = seed;
        CmepMachine other(o);
        start(other, a);
        CHECK(other.run(10000) == CmepMachine::End::Idle);
        return other.cpu.gpr[r2];
    };
    CHECK(first_word(0) == m.cpu.gpr[r2] && first_word(1) != m.cpu.gpr[r2]);
}

void machine_trace_masked() {
    CmepMachine m(small());
    std::vector<std::string> lines;
    m.diag.set_sink([&](const std::string& line) { lines.push_back(lower(line)); });
    m.diag.enable(Channel::Mmio, true);
    Asm a(cmepmap::sram);
    a.li(r1, cmepmap::keyring);
    a.li(r3, 0xCAFEF00D);
    a.sw(r3, r1);
    a.movu16(r3, 0x516);
    a.sw16(r3, 0x20, r1);
    a.li(r1, cmepmap::keyring_readout + (0x516 - 0x400) * 0x20);
    a.lw(r5, r1);
    a.lbu16(r6, 1, r1);
    a.li(r1, cmepmap::bigmac);
    a.li(r3, 0xFEEDFACE);
    a.sw16(r3, 0x200, r1);
    a.sw16(r3, 0x2BC, r1);
    a.lw16(r7, 0x3C, r1);
    a.lw16(r8, 0xBC, r1);
    a.li(r1, cmepmap::status_block);
    a.li(r3, 0xBADC0DE5);
    a.sw16(r3, 0x100, r1);
    a.sw16(r3, 0x13C, r1);
    a.sleep();
    start(m, a);
    CHECK(m.run(1000) == CmepMachine::End::Idle);
    CHECK(m.cpu.gpr[r5] == 0xCAFEF00D && m.cpu.gpr[r6] == 0xF0);  // the guest did see them
    char word[2][16];
    std::snprintf(word[0], 16, "%08x", m.cpu.gpr[r7]);
    std::snprintf(word[1], 16, "%08x", m.cpu.gpr[r8]);
    std::size_t masked = 0;
    for (const std::string& line : lines) {
        for (const std::string& secret : {std::string("cafef00d"), std::string("feedface"), std::string("badc0de5"),
                                          std::string(word[0]), std::string(word[1])})
            CHECK(line.find(secret) == std::string::npos);
        masked += line.find("<masked>") != std::string::npos;
    }
    CHECK(lines.size() == 10 && masked == 9);  // only the commit's slot number is shown
}

// ---------------------------------------------------------------- stage 0

struct Installed {
    testfw::Firmware fw;
    Console console = testfw::console_a();
    std::shared_ptr<MemoryBlockDevice> dev;
    explicit Installed(const Bytes* second_loader = nullptr) : fw(testfw::firmware(second_loader)) {
        adopt_firmware(console, fw.pup, testfw::smi_keys(), testfw::console_seeds());
        dev = std::make_shared<MemoryBlockDevice>(required_sectors(fw.pup));
        write_firmware(fw.pup, console, testfw::loader_keys(), *dev);
    }
};

MachineKeys fake_machine_keys() {
    return MachineKeys{testfw::loader_keys(), {ramp(32, 0xA0), ramp(32, 0xA1), ramp(32, 0xA2)}, ramp(32, 0xB0),
                       mixed(256, 77)};
}

void machine_stage0_synthetic() {
    const MachineKeys keys = fake_machine_keys();
    const Installed in;
    const LoadedLoader sl = run_stage0(*in.dev, in.console, keys.loader);
    const LoadedLoader sk = run_stage0(*in.dev, in.console, keys.loader, LoaderName::SecureKernel);
    CHECK(sl.body == in.fw.second_loader && sk.body == in.fw.secure_kernel && sk.key_revision == 2);

    CmepMachine m(small());
    CHECK(m.bus.write_block(cmepmap::sram, Bytes(cmepmap::sram_size, 0xFF)));
    machine_stage0(m, Stage0Inputs{in.console, keys, sl, false});

    // Memory: the body, zeros up to 0x5C000, and nothing beyond touched.
    const std::size_t n = sl.body.size();
    CHECK(mem(m, cmepmap::sram, n) == sl.body && mem(m, cmepmap::sram_cached, n) == sl.body);
    CHECK(mem(m, cmepmap::sram + static_cast<Addr>(n), 0x1C000 - n) == Bytes(0x1C000 - n, 0));
    CHECK(mem(m, 0x5C000, 0x4000) == Bytes(0x4000, 0xFF));
    // The processor: reset, at the loader's first instruction.
    CHECK(m.cpu.pc() == 0x40000 && !m.cpu.sleeping());
    for (std::uint32_t r : m.cpu.gpr)
        CHECK(r == 0);
    CHECK(m.cpu.ctrl[mepreg::psw] == 0 && m.cpu.clock_hz() == 56'000'000);

    // The keyring. What the console owns:
    for (std::uint32_t slot : Console::owned_slots())
        CHECK(own(m.keyring.value(slot)) == own(in.console.slot(slot)));
    // what every console has:
    for (std::uint32_t i = 0; i < 6; i++)
        CHECK(own(m.keyring.value(0x208 + i)) == keys.loader.slot_208[sl.slot208_set][i]);
    CHECK(own(m.keyring.value(0x300)) == ramp(32, 0xA0) && own(m.keyring.value(0x302)) == ramp(32, 0xA2));
    CHECK(own(m.keyring.value(0x303)) == Bytes(32, 0));  // not known: left empty
    CHECK(own(m.keyring.value(0x605)) == ramp(32, 0xB0));
    for (std::uint32_t key = 0; key < keys.loader.rsa_moduli.size(); key++)
        for (std::uint32_t part = 0; part < 8; part++)
            CHECK(own(m.keyring.value(0x700 + 8 * key + part)) ==
                  own(ByteSpan(keys.loader.rsa_moduli[key]).subspan(32 * part, 32)));
    CHECK(rd32(m.keyring.value(0x603), 0) == 0x0000FFFF && own(m.keyring.value(0x604)) == Bytes(32, 0));
    // what first_loader derived, and locked:
    for (const auto& [slot, entry] : sl.keyring)
        CHECK(own(m.keyring.value(slot)) == padded(entry.value));
    CHECK(sl.keyring.count(8) && sl.keyring.count(0x20) && sl.keyring.count(0xA));
    // (the made-up key policy also locks slot 8 completely; first_loader alone leaves 0x00810003)
    CHECK(m.keyring.flags(0x008) == 0x00800003 && m.keyring.flags(0x020) == 0x02000003);
    CHECK(m.keyring.flags(0x00A) == 0x00800003);
    CHECK(m.keyring.flags(0x206) == 0x00A00003 && m.keyring.flags(0x208) == 0x00A00003);
    // (likewise 0x20E and 0x20F, which first_loader alone leaves at 0x00100003)
    CHECK(m.keyring.flags(0x20E) == 0x00000003 && m.keyring.flags(0x20F) == 0x00000003);
    CHECK(m.keyring.flags(0x300) == 0x00020003 && m.keyring.flags(0x700) == 0x00000003);
    CHECK(m.keyring.flags(0x344) == 0x02200001);  // a ROM slot the key file does not have: locked, and empty
    // the image's key policy (the made-up one sets bits 17, 22 and 23 of its first word):
    CHECK(m.keyring.flags(0x216) == 0x00000003 && m.keyring.flags(0x211) == 0x00000003);
    CHECK(m.keyring.flags(0x212) == 0x001F0003);
    Keyring expect;
    for (std::uint32_t slot = 0; slot < Keyring::kSlots; slot++)
        if (m.keyring.flags(slot) & keyflag::has_value)
            expect.load(slot, m.keyring.value(slot));
    for (std::uint32_t word : {0x1C0F020Eu, 0x1C0F020Fu})
        expect.command(word);
    for (const auto* list : {&sl.protect_commands, &sl.protect_after_policy})
        for (std::uint32_t word : *list)
            expect.command(word);
    for (std::uint32_t word : key_policy_commands(sl.key_policy))
        expect.command(word);
    expect.command(0x08000501);
    for (std::uint32_t slot = 0; slot < Keyring::kSlots; slot++)
        CHECK(m.keyring.flags(slot) == expect.flags(slot));
    // the boot parameters:
    CHECK(m.keyring.flags(0x501) == 0x10000003);
    Bytes params(32, 0);
    params[0] = 1;
    CHECK(own(m.keyring.value(0x501)) == params);

    // The devices.
    CHECK(m.mailbox().to_arm() == 1 && m.boot_status().read(4, 4) == 5);
    CHECK(m.pervasive().peek(0x1000) == 0x0001000F && m.pervasive().peek(0x3040) == 0x10004);
    CHECK(m.pervasive().peek(0x3050) == 1 && m.pervasive().peek(0x20A0) == 1 && m.pervasive().peek(0x10A0) == 0);
    CHECK(m.pervasive().peek(0x124) == 1);
    CHECK(m.emmc_engine().key_slots() == 0x020E020F && m.emmc_engine().control() == 1);
    CHECK(m.events().empty() && !m.diag.stopped());

    // secure_kernel: its own set of common keys and its key revision in the parameters.
    {
        CmepMachine k(small());
        machine_stage0(k, Stage0Inputs{in.console, keys, sk, false});
        CHECK(mem(k, cmepmap::sram, sk.body.size()) == sk.body);
        CHECK(own(k.keyring.value(0x208)) == keys.loader.slot_208[1][0]);
        CHECK(rd32(k.keyring.value(0x501), 28) == 0x20000000 && rd32(k.keyring.value(0x501), 0) == 1);
    }
    // Another console does not get as far as a machine.
    CHECK(throws<Stage0Error>([&] { run_stage0(*in.dev, testfw::console_b(), keys.loader); }));

    // A loader too large for its place, and the SMI modulus missing: refused, machine untouched.
    for (int which = 0; which < 2; which++) {
        CmepMachine fresh(small());
        CHECK(fresh.bus.write_block(cmepmap::sram, Bytes(0x100, 0xEE)));
        LoadedLoader bad = sl;
        if (which == 0)
            bad.body.resize(0x1C001, 0);
        CHECK(throws<FormatError>([&] { machine_stage0(fresh, Stage0Inputs{in.console, keys, bad, which == 1}); }));
        CHECK(mem(fresh, cmepmap::sram, 0x100) == Bytes(0x100, 0xEE) && fresh.cpu.pc() != 0x40000);
        CHECK(!(fresh.keyring.flags(0x206) & keyflag::has_value) && fresh.mailbox().to_arm() == 0);
    }
    // A loader checked for one console is not placed in another's machine.
    {
        CmepMachine fresh(small());
        CHECK(throws<FormatError>([&] { machine_stage0(fresh, Stage0Inputs{testfw::console_b(), keys, sl, false}); }));
        CHECK(fresh.cpu.pc() != 0x40000 && !(fresh.keyring.flags(0x206) & keyflag::has_value));
        RunRequest request;
        request.machine = small();
        request.swap_smi_modulus = false;
        std::vector<std::string> lines;
        request.out = [&](const std::string& line) { lines.push_back(line); };
        try {
            run_second_loader(*in.dev, testfw::console_b(), keys, request);
            CHECK(false);
        } catch (const Stage0Error& e) {
            CHECK(e.step == Stage0Step::Signature);
        }
        CHECK(lines.empty());
    }
}

void machine_stage0_smi_swap() {
    const MachineKeys keys = fake_machine_keys();
    Bytes body = mixed(0x1200, 9);
    const Bytes stored = reversed(keys.smi_modulus);  // as a little-endian program holds it
    std::copy(stored.begin(), stored.end(), body.begin() + 0x345);
    const Installed in(&body);
    const LoadedLoader sl = run_stage0(*in.dev, in.console, keys.loader);
    CHECK(sl.body == body);
    CmepMachine m(small());
    machine_stage0(m, Stage0Inputs{in.console, keys, sl, true});
    Bytes expect = body;
    const Bytes mine = reversed(in.console.smi_key().pub.modulus);
    std::copy(mine.begin(), mine.end(), expect.begin() + 0x345);
    CHECK(mem(m, cmepmap::sram, body.size()) == expect);
    // Without the swap the image goes in as it is.
    CmepMachine plain(small());
    machine_stage0(plain, Stage0Inputs{in.console, keys, sl, false});
    CHECK(mem(plain, cmepmap::sram, body.size()) == body);
}


// ---------------------------------------------------------------- Sony's second_loader

void print_stop(CmepMachine& m) {
    const StopReport& r = m.diag.report();
    std::printf("  stop: %s at pc %08x: %s\n", r.kind.c_str(), r.pc, r.detail.c_str());
    for (const MmioRecord& rec : r.recent)
        std::printf("    %s\n", Diagnostics::format(rec).c_str());
    for (const MachineEvent& e : m.events())
        std::printf("  event @%llu: %s %s\n", static_cast<unsigned long long>(e.instruction), e.kind.c_str(), e.text.c_str());
}

// The 3.65 second_loader, unmodified, from stage 0 to its first touch of the SD host
// controller, which is not built yet.
void second_loader_reaches_sdif() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    const KeysPage page = KeysPage::load(key_dir / "keys_page.txt");
    const MachineKeys keys = machine_keys_from(page);
    const PupImages pup = unpack_pup_to_memory(fw / "PSP2UPDAT.PUP", KeyStore::load_sceutils_dir(key_dir));
    CHECK(pup.report.failures.empty() && pup.version == 0x03650000);
    Console console = testfw::console_a();
    adopt_firmware(console, pup, smi_keys_from(page), console_seeds_for(pup, console, keys.loader));
    MemoryBlockDevice dev(required_sectors(pup));
    write_firmware(pup, console, keys.loader, dev);
    const LoadedLoader sl = run_stage0(dev, console, keys.loader);

    {
        Bytes copy = sl.body;
        const bool little = swap_smi_modulus(copy, keys.smi_modulus, console.smi_key().pub.modulus);
        std::printf("  the image holds SCE's SMI modulus once, %s-endian\n", little ? "little" : "big");
    }
    {
        RunRequest request;
        std::string last;
        request.out = [&](const std::string& line) { last = line; };
        CHECK(run_second_loader(dev, console, keys, request) == 0 && last.find("SDIF 0") != std::string::npos);
    }
    CmepMachine m;
    machine_stage0(m, Stage0Inputs{console, keys, sl, true});
    // The image's key policy, as decoded, leaves the loader the slots it uses later
    // (docs/boot/second-loader.md): a wrong decoding would show here, not as a puzzling
    // refusal further into the boot.
    CHECK((m.keyring.flags(0x204) & keyflag::encrypt) && (m.keyring.flags(0x212) & keyflag::cmac));
    CHECK((m.keyring.flags(0x216) & keyflag::encrypt) && (m.keyring.flags(0x213) & 0x000F0000));
    CHECK((m.keyring.flags(0x508) & keyflag::cmep_write) && (m.keyring.flags(0x51B) & keyflag::cmep_write));
    CHECK((m.keyring.flags(0x601) & keyflag::cmep_read) && (m.keyring.flags(0x602) & keyflag::cmep_read));
    CHECK(m.keyring.flags(0x20E) == 0x00100003 && m.keyring.flags(0x20F) == 0x00100003);
    std::size_t rom_loaded = 0;
    for (std::uint32_t slot = 0x300; slot < 0x400; slot++)
        rom_loaded += (m.keyring.flags(slot) & keyflag::has_value) != 0;
    std::printf("  ROM slots in the key file: %zu of 256\n", rom_loaded);
    const CmepMachine::End end = m.run(200'000'000);
    std::printf("  ended %d after %llu instructions\n", static_cast<int>(end),
                static_cast<unsigned long long>(m.cpu.instructions()));
    print_stop(m);
    CHECK(end == CmepMachine::End::Stopped);
    const StopReport& r = m.diag.report();
    CHECK(r.kind == "unmapped access");
    const std::string detail = lower(r.detail);
    CHECK(detail.find(" at e0b000") != std::string::npos);  // inside SDIF 0's registers

    // What the loader did on the way.
    CHECK(m.gpio(0).is_output(7) && m.gpio(0).level(7));
    CHECK((m.keyring.flags(0x516) & keyflag::has_value) && own(m.keyring.value(0x516)) == Bytes(32, 0));
    CHECK((m.cpu.ctrl[mepreg::cfg] & 0x18) == 0x08);
    CHECK(m.pervasive().peek(0x2100) == 1 && m.pervasive().peek(0x1100) == 0);  // GPIO clocked, out of reset
    CHECK((m.pervasive().peek(0x124) & 1) && m.pervasive().peek(0x20A0) == 1);
    CHECK(m.pervasive().peek(0x10A0) == 0 && m.pervasive().peek(0x1190) == 0);
    CHECK(m.emmc_engine().key_slots() == 0x020E020F && m.emmc_engine().control() == 1);
    CHECK((m.keyring.flags(0x20E) & 0x1FEF0000) == 0 && (m.keyring.flags(0x20F) & 0x1FEF0000) == 0);
    CHECK(m.mailbox().to_arm() == 1);  // neither success nor failure reported yet
    CHECK(m.events().empty());  // no UART text, and no Bigmac operation refused
}


// ---------------------------------------------------------------- the run command

void run_command_synthetic() {
    const MachineKeys keys = fake_machine_keys();
    struct Result {
        int status;
        std::vector<std::string> lines;
        bool has(const std::string& part) const {
            for (const std::string& line : lines)
                if (line.find(part) != std::string::npos)
                    return true;
            return false;
        }
    };
    const auto run = [&](const Asm& code, std::uint64_t budget = 100000, const std::string& trace = "") {
        const Bytes body = whole_blocks(code.bytes());
        const Installed in(&body);
        RunRequest request;
        request.max_instructions = budget;
        request.swap_smi_modulus = false;  // the made-up loader holds no SMI modulus
        request.machine = small();
        request.trace = parse_trace_channels(trace);
        Result result;
        request.out = [&](const std::string& line) { result.lines.push_back(line); };
        result.status = run_second_loader(*in.dev, in.console, keys, request);
        return result;
    };
    const auto hello = [] {
        Asm a(cmepmap::sram);
        a.li(r1, cmepmap::uart0);
        for (char c : std::string("hi\n")) {
            a.movi8(r3, c);
            a.sw16(r3, 0x70, r1);
        }
        return a;
    };
    {
        Asm a = hello();
        a.sleep();
        const Result r = run(a);
        CHECK(r.status == 0 && r.lines.size() == 3);
        CHECK(r.lines[0].find("stage 0") == 0 && r.lines[1] == "uart: hi");
        CHECK(r.lines[2].find("idle after 9 instructions") == 0 && r.has("mailbox word 00000001"));
        // With the channel traced the text comes once, through the trace.
        const Result traced = run(a, 100000, "uart,mmio");
        CHECK(traced.status == 0 && traced.has("  uart: hi") && !traced.has("\nuart: hi"));
        std::size_t shown = 0;
        for (const std::string& line : traced.lines)
            shown += line.find("uart: hi") != std::string::npos;
        CHECK(shown == 1 && traced.has("W32 e2030070"));
    }
    {
        // The loader's own failure report: 0x608 in the mailbox word, then sleep.
        Asm a(cmepmap::sram);
        a.li(r1, cmepmap::mailbox);
        a.lw(r2, r1);
        a.or3(r2, r2, 0x608);
        a.sw(r2, r1);
        a.sleep();
        const Result r = run(a);
        CHECK(r.status == 1 && r.has("mailbox word 00000609") && r.has("reported failure"));
    }
    {
        Asm a(cmepmap::sram);
        a.label("spin");
        a.addi(r1, 1);
        a.bra("spin");
        const Result r = run(a, 5000);
        CHECK(r.status == 1 && r.has("still running after 5000 instructions"));
    }
    {
        // A stop that is not the expected one is a failure, and says where.
        Asm a(cmepmap::sram);
        a.li(r1, cmepmap::pervasive + 0x4000);
        a.lw(r2, r1);
        a.sleep();
        const Result r = run(a);
        CHECK(r.status == 1 && r.has("unmapped access at pc 00040008") && r.has("e3104000"));
        CHECK(!r.has("as far as the emulator goes"));
    }
    {
        // The SD host controller is where the emulator ends today.
        Asm a(cmepmap::sram);
        a.li(r1, cmepmap::gpio0);
        a.lw(r2, r1);
        a.li(r1, cmepmap::sdif0 + 0x2C);
        a.sb16(r2, 3, r1);
        a.sleep();
        const Result r = run(a);
        CHECK(r.status == 0 && r.has("at e0b0002f") && r.has("SDIF 0") && r.has("R32 e20a0000 00000000"));
    }
    CHECK(parse_trace_channels("").empty() && parse_trace_channels("event,,mmio").size() == 2);
    CHECK(throws<std::invalid_argument>([] { parse_trace_channels("mmio,keys"); }));
    // With the swap asked for and no modulus in the image, nothing runs.
    {
        const Bytes body = whole_blocks(hello().bytes());
        const Installed in(&body);
        RunRequest request;
        request.machine = small();
        std::vector<std::string> lines;
        request.out = [&](const std::string& line) { lines.push_back(line); };
        CHECK(throws<FormatError>([&] { run_second_loader(*in.dev, in.console, keys, request); }));
        CHECK(lines.empty());
    }
}

}  // namespace

void register_machine_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["key_policy_commands_order"] = key_policy_commands_order;
    tests["swap_smi_modulus_cases"] = swap_smi_modulus_cases;
    tests["machine_memory_map"] = machine_memory_map;
    tests["machine_guest_sequence"] = machine_guest_sequence;
    tests["machine_trace_masked"] = machine_trace_masked;
    tests["machine_stage0_synthetic"] = machine_stage0_synthetic;
    tests["machine_stage0_smi_swap"] = machine_stage0_smi_swap;
    tests["second_loader_reaches_sdif"] = second_loader_reaches_sdif;
    tests["run_command_synthetic"] = run_command_synthetic;
}
