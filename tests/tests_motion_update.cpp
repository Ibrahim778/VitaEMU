// The motion chip's package, the console folder and the controls.
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <string>

#include "../tools/vitaemu/motion_keys.h"
#include "boot/install.h"
#include "common/io.h"
#include "console/console_data.h"
#include "firmware/motion_update.h"
#include "firmware/sce.h"
#include "hw/motion/motion_calibration.h"
#include "machine/input_script.h"
#include "test_firmware.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

Bytes made_code(std::size_t size = 50176, std::uint8_t first = 3) {
    Bytes code(size);
    for (std::size_t i = 0; i < size; i++)
        code[i] = static_cast<std::uint8_t>(first + i * 13 + (i >> 8));
    return code;
}

// A package's contents: the header, then the program with every bit inverted.
Bytes made_package(const Bytes& code, std::uint16_t version = 0x1234) {
    Bytes out(16);
    out[0] = 16;
    out[1] = 0x1E;
    out[2] = 1;
    wr16(out, 3, version);
    wr32(out, 5, static_cast<std::uint32_t>(code.size()));
    wr32(out, 9, 0x08003000);
    std::uint16_t sum = 0;
    for (std::uint8_t b : code) {
        sum = static_cast<std::uint16_t>(sum + b);
        out.push_back(static_cast<std::uint8_t>(~b));
    }
    wr16(out, 13, sum);
    return out;
}

void motion_update_parses() {
    const Bytes code = made_code();
    const MotionProgram program = parse_motion_program(made_package(code));
    CHECK(program.version == 0x1234 && program.address == 0x08003000 && program.code == code);
    CHECK(parse_motion_program(made_package(made_code(100))).code == made_code(100));
}

void motion_update_refuses() {
    const Bytes good = made_package(made_code(1000));
    const auto refused = [&](const std::function<void(Bytes&)>& change) {
        Bytes bad = good;
        change(bad);
        CHECK(throws<FormatError>([&] { (void)parse_motion_program(bad); }));
    };
    refused([](Bytes& p) { p.clear(); });
    refused([](Bytes& p) { p.resize(15); });
    refused([](Bytes& p) { p[0] = 17; });
    refused([](Bytes& p) { p[15] = 1; });
    refused([](Bytes& p) { wr32(p, 5, 999); });
    refused([](Bytes& p) { p.push_back(0xFF); });
    refused([](Bytes& p) { p.pop_back(); });
    refused([](Bytes& p) { wr32(p, 9, 0x08000000); });
    refused([](Bytes& p) { p[13] ^= 1; });
    refused([](Bytes& p) { p[14] ^= 1; });
    refused([](Bytes& p) { p[500] ^= 1; });
    // One byte more than fits below the calibration.
    CHECK(throws<FormatError>([] { (void)parse_motion_program(made_package(made_code(50177))); }));
}

void motion_flash_layout() {
    const MotionProgram program = parse_motion_program(made_package(made_code(1000)));
    const Bytes flash = motion_flash_image(program, 7);
    CHECK(flash.size() == 0x10000);
    Bytes expected(0x10000, 0xFF);
    put(expected, 0x200, Bytes{1, 0, 0, 7});
    put(expected, 0x3000, program.code);
    CHECK(flash == expected);
    CHECK(motion_flash_image(program, 6)[0x203] == 6);
    // Calibration stays, everything below it is new.
    Bytes old(0x10000, 0x5A);
    for (std::size_t i = 0xF400; i < old.size(); i++)
        old[i] = static_cast<std::uint8_t>(i);
    put(expected, 0xF400, ByteSpan(old).subspan(0xF400));
    CHECK(motion_flash_image(program, 7, old) == expected);
    CHECK(throws<FormatError>([&] { (void)motion_flash_image(program, 7, Bytes(100)); }));
}

void motion_console_folder() {
    const std::filesystem::path dir = scratch_dir("motion_console");
    Console console = testfw::console_a();
    console.save(dir);
    CHECK(!std::filesystem::exists(dir / "motion_flash.bin"));
    CHECK(Console::load(dir).motion_flash().empty());

    // Installing puts the chip into the console.
    PupImages pup = testfw::firmware().pup;
    pup.motion_updates[7] = made_package(made_code(2000));
    pup.motion_updates[6] = made_package(made_code(3000, 9));
    adopt_firmware(console, pup, testfw::smi_keys(), testfw::console_seeds(), testfw::loader_keys());
    console.save_state(dir);
    Console loaded = Console::load(dir);
    Bytes expected = motion_flash_image(parse_motion_program(pup.motion_updates[7]), 7);
    const Bytes inertial = neutral_inertial_block({}, 7), compass = neutral_compass_block({});
    put(expected, 0xFC00, inertial);
    put(expected, 0xF800, compass);
    CHECK(loaded.motion_flash() == expected && read_file(dir / "motion_flash.bin") == expected);

    // And its version goes where the updater keeps it: sector 2, word 2.
    const Bytes versions = open_snvs_sector(2, ByteSpan(loaded.nvs()).subspan(2 * 32, 32),
                                            derive_console_keys(loaded, testfw::console_seeds()));
    CHECK(rd32(versions, 8) == parse_motion_program(pup.motion_updates[7]).version);

    // The chip writes its flash; a later installation replaces the program and keeps that.
    loaded.motion_flash()[0x3000] ^= 1;
    for (std::size_t at : {0xF400, 0xF900, 0xFD00})
        loaded.motion_flash()[at] = 0x42;
    loaded.save_motion(dir);
    loaded = Console::load(dir);
    CHECK(loaded.motion_flash()[0xFD00] == 0x42);
    give_motion_chip(loaded, made_package(made_code(100, 77)));
    Bytes next = motion_flash_image(parse_motion_program(made_package(made_code(100, 77))), 7, expected);
    for (std::size_t at : {0xF400, 0xF900, 0xFD00})
        next[at] = 0x42;
    CHECK(loaded.motion_flash() == next);

    // Block 0 as it was made at first, with the accelerometer in whole counts, is made anew; one
    // that is not ours stays.
    SensorScale whole;
    whole.accel_zero /= 16, whole.accel_per_g /= 16;
    for (const bool ours : {true, false}) {
        put(loaded.motion_flash(), 0xFC00, neutral_inertial_block(whole, 7));
        loaded.motion_flash()[0xFC04] = ours ? 0 : 1;
        const Bytes before(loaded.motion_flash().begin() + 0xFC00, loaded.motion_flash().end());
        give_motion_chip(loaded, made_package(made_code(100, 77)));
        CHECK(std::equal(inertial.begin(), inertial.end(), loaded.motion_flash().begin() + 0xFC00) == ours);
        CHECK(ours || std::equal(before.begin(), before.end(), loaded.motion_flash().begin() + 0xFC00));
    }

    write_file(dir / "motion_flash.bin", Bytes(0xFFFF));
    CHECK(throws<FormatError>([&] { (void)Console::load(dir); }));
    std::filesystem::remove_all(dir);
}

void motion_script() {
    const auto steps = parse_input_script("10 tilt 45 -30\n"
                                          "20 turn -180\n"
                                          "30 shake\n"
                                          "40 still\n"
                                          "50 tilt -90 180\n"
                                          "60 turn 7\n");
    CHECK(steps.size() == 6);
    CHECK(steps[0].controls.motion == (Controls::Motion{450, -300, 0, false}));
    CHECK(steps[1].controls.motion == (Controls::Motion{450, -300, -1800, false}));
    CHECK(steps[2].controls.motion.shake && !steps[3].controls.motion.shake);
    CHECK(steps[4].controls.motion == (Controls::Motion{-900, 1800, -1800, false}));
    CHECK(steps[5].controls.motion.yaw == 70);
    // Slowly: a step every 10 ms, the last at the end; over the half turn it takes the short way.
    const auto slow = parse_input_script("0 turn 170\n1000 turn -170 in 200\n2000 tilt 30 -9 in 25\n");
    CHECK(slow.size() == 23 && slow[1].at == 1'010'000'000'000 && slow[20].at == 1'200'000'000'000);
    CHECK(slow[1].controls.motion.yaw == 1710 && slow[9].controls.motion.yaw == 1790 && slow[10].controls.motion.yaw == -1800 && slow[20].controls.motion.yaw == -1700);
    CHECK(slow[21].controls.motion == (Controls::Motion{150, -45, -1700, false}) && slow[22].controls.motion == (Controls::Motion{300, -90, -1700, false}));
    CHECK(slow[22].at == 2'025'000'000'000);
    const auto uneven = parse_input_script("0 turn 1 in 70\n");
    CHECK(uneven.size() == 7 && uneven[0].controls.motion.yaw == 1 && uneven[6].controls.motion.yaw == 10);
    for (const char* bad : {"10 turn 5 in", "10 turn 5 in 9", "10 turn 5 in 600001", "10 turn 5 on 100", "10 tilt 5 5 in 100 1", "10 tilt", "10 tilt 1", "10 tilt 91 0", "10 tilt -91 0", "10 tilt 0 181", "10 tilt 0 -181", "10 turn 181",
                            "10 turn -181", "10 turn", "10 turn -", "10 turn 1.5", "10 turn +1", "10 turn --1", "10 turn 1 2", "10 shake 1"}) {
        std::string said;
        try {
            (void)parse_input_script(std::string("1 lift\n") + bad);
        } catch (const std::invalid_argument& e) {
            said = e.what();
        }
        CHECK(said.rfind("line 2: ", 0) == 0);
    }
}

void motion_drag() {
    namespace keys = motion_keys;
    Controls::Motion m;
    keys::drag(m, 100, 100, 140, 60);  // right and up
    CHECK(m.roll == 100 && m.pitch == 100 && m.yaw == 0);
    // Point by point gives the same as at once, outside the picture too.
    Controls::Motion steps;
    for (int x = -21; x < 20; x++)
        keys::drag(steps, x, -x, x + 1, -x - 1);
    Controls::Motion once;
    keys::drag(once, -21, 21, 20, -20);
    CHECK(steps == once && once.roll == 102 && once.pitch == 102);
    keys::drag(m, 0, 0, 5000, 5000);
    CHECK(m.roll == 900 && m.pitch == -900);
    keys::drag(m, 0, 0, -5000, -5000);
    CHECK(m.roll == -900 && m.pitch == 900);

    keys::turn(m, 36);
    CHECK(m.yaw == 1800);
    keys::turn(m, 1);
    CHECK(m.yaw == -1750);
    keys::turn(m, -2);
    CHECK(m.yaw == 1750);
    keys::turn(m, 72);
    CHECK(m.yaw == 1750);

    m.shake = true;
    keys::flat(m);
    CHECK(m == (Controls::Motion{0, 0, 0, true}));
    m = {100, 200, 300, false};
    keys::upright(m);
    CHECK(m == (Controls::Motion{900, 0, 300, false}));
    keys::upright(m);
    CHECK(m == (Controls::Motion{0, 0, 300, false}));

    CHECK(keys::title(m) == "VitaEMU" && keys::title(m, true) == "VitaEMU - the monitor on HDMI");
    CHECK(keys::title({125, 0, 0, false}, true) == "VitaEMU - the monitor on HDMI - pitch 12.5, roll 0");
    CHECK(keys::title({125, -5, 0, false}) == "VitaEMU - pitch 12.5, roll -0.5");
    CHECK(keys::title({0, -900, 0, false}) == "VitaEMU - pitch 0, roll -90");
}

// The 3.65 update: numbers only, never contents. Its programs stay in memory.
void motion_update_real() {
    const std::filesystem::path firmware = env_or_skip("VITAEMU_FW_365");
    const KeyStore keys = KeyStore::load_sceutils_dir(env_or_skip("VITAEMU_KEYS"));
    const Bytes file = read_file(firmware / "PSP2UPDAT.PUP");
    const PupImages pup = unpack_pup_to_memory(firmware / "PSP2UPDAT.PUP", keys);
    CHECK(pup.report.failures.empty() && pup.motion_updates.size() == 2);
    for (const auto& [type, version] : {std::pair<unsigned, unsigned>{6, 0x0652}, {7, 0x1010}}) {
        const std::optional<Bytes> package = find_motion_package(file, keys, type);
        CHECK(package && pup.motion_updates.at(type) == *package);
        const MotionProgram program = parse_motion_program(*package);  // the sum is right
        std::printf("  type %u version 0x%04x address 0x%08x, %zu bytes\n", type, program.version, program.address, program.code.size());
        CHECK(program.version == version && program.address == 0x08003000 && program.code.size() == 50176);
    }
    CHECK(!find_motion_package(file, keys, 8));
}

}  // namespace

void register_motion_update_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(motion_update_parses);
    T(motion_update_refuses);
    T(motion_flash_layout);
    T(motion_console_folder);
    T(motion_script);
    T(motion_drag);
    T(motion_update_real);
#undef T
}
