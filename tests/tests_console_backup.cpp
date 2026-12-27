// Consoles made from a psp2etoi backup. The backups here are made up; nothing in them is of a
// real console. Registered from tests.cpp.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "common/io.h"
#include "console/backup.h"
#include "console/console.h"
#include "console/console_data.h"
#include "machine/cmep_machine.h"
#include "machine/run_command.h"
#include "test_firmware.h"
#include "test_util.h"

using namespace vitaemu;
namespace fs = std::filesystem;

namespace {

Bytes slice(ByteSpan data, std::size_t at, std::size_t size) {
    const ByteSpan part = data.subspan(at, size);
    return Bytes(part.begin(), part.end());
}

std::string hex_text(ByteSpan data) {
    std::string out;
    for (std::uint8_t b : data) {
        char two[3];
        std::snprintf(two, sizeof two, "%02X", b);
        out += two;
    }
    return out;
}

// The usual CRC-32, a bit at a time.
std::uint32_t plain_crc32(ByteSpan data) {
    std::uint32_t crc = 0xFFFFFFFF;
    for (std::uint8_t b : data) {
        crc ^= b;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    return ~crc;
}

struct MadeUp {
    Bytes ps_code, open_psid, nvs, udi;
    std::string input = "false", offset = "0x0000", size = "0x0B60", more;
    std::optional<std::uint32_t> crc;

    explicit MadeUp(bool qa = true) {
        Random random = Random::from_seed(hex("51"));
        ps_code = random.bytes(16);
        const Bytes kit = hex("0000000101010010");  // as psp2etoi's manual shows a PDEL-1000's
        std::copy(kit.begin(), kit.end(), ps_code.begin());
        open_psid = random.bytes(16);
        nvs = random.bytes(0xB60);
        nvs[0x480] = qa ? 0xFE : 0xFF;
        udi = random.bytes(0x200);
        std::copy(ps_code.begin(), ps_code.end(), udi.begin());
        std::copy(open_psid.begin(), open_psid.end(), udi.begin() + 0x100);
    }
    fs::path write(const std::string& name) const {
        const fs::path dir = scratch_dir(name);
        write_file_atomic(dir / "nvs.bin", nvs);
        write_file_atomic(dir / "udi.bin", udi);
        char sum[16];
        std::snprintf(sum, sizeof sum, "0x%08X", crc.value_or(plain_crc32(nvs)));
        const std::string text =
            "# a comment\r\nINPUT=" + input + " # If set, the config is written\r\n\r\nConsoleID=" + hex_text(ps_code) +
            "\r\n#DeviceType=0x01 # which it is\r\n\r\nOpenPSID=" + hex_text(open_psid) +
            "\r\n#mgmtFlags=0xFFFFFFFF\r\nNVS_OP0_OFFSET=" + offset + " # aligned\r\nNVS_OP0_RWSIZE=" + size +
            " # aligned\r\nNVS_OP0_BUFCRC=" + sum + " # uint32\r\nNVS_OP0_IOFILE=ux0:data/psp2etoi/nvs.bin\r\n" + more;
        write_file_atomic(dir / "output.cfg",
                          ByteSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
        return dir;
    }
};

// Why the folder is refused; "" if it is not.
std::string refusal(const fs::path& dir) {
    try {
        (void)read_psp2etoi_backup(dir);
    } catch (const FormatError& e) {
        return e.what();
    }
    return "";
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void console_backup_reads() {
    const MadeUp made;
    const fs::path dir = made.write("backup_reads");
    const ConsoleBackup b = read_psp2etoi_backup(dir);
    CHECK(b.ps_code == made.ps_code && b.open_psid == made.open_psid && b.qa);
    CHECK(b.qa->token == slice(made.nvs, 0x400, 0x80) && b.qa->signature == slice(made.nvs, 0x5A0, 0x100));
    CHECK(b.qa->record == slice(made.nvs, 0x2A0, 0x20));
    fs::remove(dir / "udi.bin");  // it is not needed
    CHECK(refusal(dir) == "");
    CHECK(!read_psp2etoi_backup(MadeUp(false).write("backup_plain")).qa);
}

void console_backup_refuses() {
    const MadeUp good;
    const auto wrong = [](const std::function<void(MadeUp&)>& change) {
        MadeUp made;
        change(made);
        const std::string why = refusal(made.write("backup_wrong"));
        CHECK(!why.empty());
        // It never says what the backup holds.
        CHECK(!has(why, hex_text(made.ps_code).substr(16)) && !has(why, hex_text(made.open_psid).substr(0, 8)));
        return why;
    };
    CHECK(has(wrong([](MadeUp& m) { m.nvs.pop_back(); }), "nvs.bin"));
    CHECK(has(wrong([](MadeUp& m) { m.crc = 1; }), "damaged"));
    CHECK(has(wrong([](MadeUp& m) { m.udi.resize(0x100); }), "udi.bin"));
    CHECK(has(wrong([](MadeUp& m) { m.udi[15] ^= 1; }), "not of one console"));
    CHECK(has(wrong([](MadeUp& m) { m.udi[0x100] ^= 1; }), "not of one console"));
    CHECK(has(wrong([](MadeUp& m) { m.input = "true"; }), "INPUT"));
    CHECK(has(wrong([](MadeUp& m) { m.offset = "0x0400"; }), "NVS_OP0_OFFSET"));
    CHECK(has(wrong([](MadeUp& m) { m.size = "0x0760"; }), "NVS_OP0_RWSIZE"));
    CHECK(has(wrong([](MadeUp& m) { m.more = "OpenPSID=00\r\n"; }), "OpenPSID"));
    CHECK(has(wrong([](MadeUp& m) { m.ps_code.pop_back(); }), "ConsoleID"));
    // A retail console, and a kit with another board.
    CHECK(has(wrong([](MadeUp& m) { m.ps_code[5] = m.udi[5] = 0x05; }), "development kit"));
    CHECK(has(wrong([](MadeUp& m) { m.ps_code[7] = m.udi[7] = 0x0B; }), "board"));
    for (const char* file : {"output.cfg", "nvs.bin"}) {
        const fs::path dir = good.write("backup_missing");
        fs::remove(dir / file);
        CHECK(has(refusal(dir), file));
    }
    CHECK(refusal(fs::temp_directory_path() / "vitaemu-no-such-backup") != "");
}

void console_from_backup() {
    const MadeUp made;
    const fs::path from = made.write("backup_from");
    Random random = Random::from_seed(hex("52")), same = Random::from_seed(hex("52"));
    Console c = Console::create_from(random, read_psp2etoi_backup(from));
    const Console plain = Console::create(same);
    CHECK(c.imported() && !plain.imported() && c.ps_code() == made.ps_code && c.open_psid() == made.open_psid);
    CHECK(c.fingerprint() == plain.fingerprint());  // the keys are ours
    // Of the syscon's storage only the token, its flag's one bit and its signature are the backup's.
    for (std::size_t i = 0; i < kNvsSize; i++) {
        const bool taken = (i >= 0x400 && i < 0x480) || (i >= 0x5A0 && i < 0x6A0);
        CHECK(c.nvs()[i] == (taken ? made.nvs[i] : i == 0x480 ? plain.nvs()[i] & 0xFE : plain.nvs()[i]));
    }
    // It lasts: saved, loaded, and installed twice.
    const fs::path dir = scratch_dir("backup_console");
    c.save(dir);
    c = Console::load(dir);
    const ConsoleSeeds seeds = testfw::console_seeds();
    const DerivedConsoleKeys keys = derive_console_keys(c, seeds);
    const auto record = [&] {
        return open_snvs_sector(21, ByteSpan(c.nvs()).subspan(21 * kSnvsSectorSize, kSnvsSectorSize), keys);
    };
    for (int i = 0; i < 2; i++) {
        seal_console_data(c, seeds, 0x03650000);
        CHECK(record() == slice(made.nvs, 0x2A0, 0x20) && c.imported());
        const ConsoleDataReport report = verify_console_data(c, seeds);
        CHECK(report.pscode_ok && report.openpsid_ok && report.snvs_management_ok && report.os_version == 0x03650000);
        c.save_state(dir);
        c = Console::load(dir);
    }
    CHECK(c.ps_code() == made.ps_code && c.open_psid() == made.open_psid);

    // Without QA flags there is nothing but the identity.
    Random third = Random::from_seed(hex("52"));
    Console none = Console::create_from(third, read_psp2etoi_backup(MadeUp(false).write("backup_from_plain")));
    CHECK(none.imported() && none.nvs() == plain.nvs());
    seal_console_data(none, seeds, 0x03650000);
    CHECK(slice(none.nvs(), 0x2A0, 0x20) == Bytes(0x20, 0xFF));
    // Nor does a generated console become one by being saved.
    const fs::path other = scratch_dir("backup_generated");
    plain.save(other);
    CHECK(!Console::load(other).imported() && !fs::exists(other / "qa_record.bin"));
}

// Two consoles with one identity must not meet on Sony's servers.
// Only if the user says so for this run. The storage is empty, so a run that is let through ends elsewhere.
void console_from_backup_online_if_told() {
    Random random = Random::from_seed(hex("53"));
    const Console c = Console::create_from(random, read_psp2etoi_backup(MadeUp().write("backup_internet")));
    const auto refusal = [&c](bool told) {
        MemoryBlockDevice dev(16);
        RunRequest request;
        request.internet = true;
        request.imported_online = told;
        request.max_instructions = 1;
        std::string why = "nothing";
        try {
            (void)run_second_loader(dev, c, MachineKeys{}, request);
        } catch (const std::exception& e) {
            why = e.what();
        }
        return why;
    };
    CHECK(has(refusal(false), "--network-imported"));
    CHECK(!has(refusal(true), "imported"));
}

// A card's identity by itself is not a card: there must be something on it.
void memory_card_needs_contents() {
    Random random = Random::from_seed(hex("54"));
    const Console c = Console::create(random);
    MemoryBlockDevice dev(16);
    RunRequest request;
    request.memory_card.emplace(Bytes(32, 1), CardAuth::Identity{});
    CHECK(throws<std::invalid_argument>([&] { (void)run_second_loader(dev, c, MachineKeys{}, request); }));
}

struct LoaderRun {
    CmepMachine::End end;
    Bytes flags;    // key slot 0x50A
    int reads = 0;  // of the syscon's storage
};

LoaderRun run_loader(const Console& console, testfw::RealFirmware& real) {
    const LoadedLoader sl = run_stage0(real.dev, console, real.keys.loader);
    CmepMachine m;
    machine_stage0(m, Stage0Inputs{console, real.keys, sl, true});
    m.attach_emmc(real.dev);
    m.attach_syscon(syscon_inputs_for(console, real.keys));
    LoaderRun run{};
    m.diag.set_sink([&](const std::string& line) { run.reads += has(line, "command 1082") && has(line, "result 00"); });
    m.diag.enable(Channel::Syscon, true);
    run.end = m.run(400'000'000);
    CHECK(run.end == CmepMachine::End::Idle && !m.diag.stopped());
    CHECK(!m.mailbox().writes().empty() && m.mailbox().writes().back() == 0x700);  // it goes on either way
    const ByteSpan value = m.keyring.value(0x50A);
    run.flags.assign(value.begin(), value.end());
    return run;
}

// The unmodified loader looks at the token, finds that Sony did not sign it, and gives nothing.
void second_loader_refuses_made_up_token() {
    const fs::path fw = env_or_skip("VITAEMU_FW_365"), key_dir = env_or_skip("VITAEMU_KEYS");
    testfw::RealFirmware real(fw, key_dir);
    const LoaderRun without = run_loader(real.console, real);
    const auto run = [&](bool qa) {
        Random random = Random::from_seed(hex("54"));
        real.console = Console::create_from(random, read_psp2etoi_backup(MadeUp(qa).write("backup_loader")));
        adopt_firmware(real.console, real.pup, smi_keys_from(real.page),
                       console_seeds_for(real.pup, real.console, real.keys.loader), real.keys.loader);
        write_firmware(real.pup, real.console, real.keys.loader, real.dev);
        return run_loader(real.console, real);
    };
    const LoaderRun identity = run(false), token = run(true);
    std::printf("  reads of the storage: %d generated, %d with the identity, %d with a token\n", without.reads,
                identity.reads, token.reads);
    CHECK(identity.reads == without.reads &&
          token.reads == without.reads + 12);  // 0x80 and 0x100 bytes, 0x20 at a time
    for (const LoaderRun* r : {&without, &identity, &token})
        CHECK(r->flags == Bytes(32, 0));
}

// The owner's own backup, where there is one. It says yes or no and nothing else.
void second_loader_takes_own_token() {
    const fs::path fw = env_or_skip("VITAEMU_FW_365"), key_dir = env_or_skip("VITAEMU_KEYS");
    const ConsoleBackup backup = read_psp2etoi_backup(env_or_skip("VITAEMU_CONSOLE_BACKUP"));
    testfw::RealFirmware real(fw, key_dir);
    Random random = Random::from_seed(hex("55"));
    real.console = Console::create_from(random, backup);
    adopt_firmware(real.console, real.pup, smi_keys_from(real.page),
                   console_seeds_for(real.pup, real.console, real.keys.loader), real.keys.loader);
    write_firmware(real.pup, real.console, real.keys.loader, real.dev);
    const bool granted = run_loader(real.console, real).flags != Bytes(32, 0);
    std::printf("  the backup has a QA token: %s; the loader grants its flags: %s\n", backup.qa ? "yes" : "no",
                granted ? "yes" : "no");
    CHECK(granted == backup.qa.has_value());
}

}  // namespace

void register_console_backup_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["console_backup_reads"] = console_backup_reads;
    tests["console_backup_refuses"] = console_backup_refuses;
    tests["console_from_backup"] = console_from_backup;
    tests["console_from_backup_online_if_told"] = console_from_backup_online_if_told;
    tests["memory_card_needs_contents"] = memory_card_needs_contents;
    tests["second_loader_refuses_made_up_token"] = second_loader_refuses_made_up_token;
    tests["second_loader_takes_own_token"] = second_loader_takes_own_token;
}
