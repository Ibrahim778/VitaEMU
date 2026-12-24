// The motion sensor chip as a whole, with its real firmware and the test as the ARM: frames
// of 59 bytes, each answered in the next (docs/hardware/motion.md).
#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "boot/install.h"
#include "common/io.h"
#include "console/console.h"
#include "firmware/motion_update.h"
#include "hw/motion/motion_board.h"
#include "hw/motion/motion_calibration.h"
#include "test_util.h"

using namespace vitaemu;

Bytes motion_flash_365();

namespace {

constexpr Picoseconds kMs = 1'000'000'000;
constexpr std::size_t kFrame = 59;
// Commands and answers; an entry is its number, its size with these two bytes, and its data.
constexpr std::uint8_t kStart = 2, kReadBlock = 4, kWriteBlock = 5, kSampleType = 6, kDeviceInfo = 12, kSelect = 15;
constexpr std::uint8_t kSamples = 2, kBlockData = 4, kInfo = 7;

struct Entry {
    std::uint8_t id;
    Bytes data;
};

struct Host {
    Diagnostics diag;
    MotionBoard board{motion_flash_365(), diag};
    std::vector<Entry> got;  // every entry of every answer

    Host() {
        board.set_program_select(true);
        board.set_power(true);
        run(3 * kMs);
        board.set_reset(false);
        run(50 * kMs);
    }

    void run(Picoseconds time) {
        board.run_until(board.now() + time);
        if (diag.stopped())
            throw TestFailure(diag.report().kind + ": " + diag.report().detail);
    }

    // One frame out and one in, and the time the ARM's driver leaves after it.
    Bytes swap(const Bytes& out) {
        Bytes in;
        board.host().begin();
        for (std::uint8_t byte : out)
            in.push_back(static_cast<std::uint8_t>(board.host().exchange(byte)));
        board.host().end();
        run(3 * kMs);
        return in;
    }

    void send(const std::vector<Entry>& entries) {
        Bytes frame{0};
        for (const Entry& e : entries) {
            frame.push_back(e.id);
            frame.push_back(static_cast<std::uint8_t>(e.data.size() + 2));
            frame.insert(frame.end(), e.data.begin(), e.data.end());
        }
        frame[0] = static_cast<std::uint8_t>(frame.size() + 2);
        std::uint8_t sum = 0;
        for (std::uint8_t b : frame)
            sum = static_cast<std::uint8_t>(sum + b);
        frame.push_back(0);
        frame.push_back(sum);
        frame.resize(kFrame);
        take(swap(frame));
    }

    void take(const Bytes& in) {
        const std::size_t size = in[0];
        CHECK(size >= 3 && size <= kFrame && in[size - 2] == 0);
        std::uint8_t sum = 0;
        for (std::size_t i = 0; i < size - 2; i++)
            sum = static_cast<std::uint8_t>(sum + in[i]);
        CHECK(sum == in[size - 1]);
        for (std::size_t at = 1; in[at]; at += in[at + 1]) {
            CHECK(in[at + 1] >= 2 && at + in[at + 1] <= size - 2);
            got.push_back({in[at], Bytes(in.begin() + at + 2, in.begin() + at + in[at + 1])});
        }
    }

    // The next answer with this number, asked for with empty frames.
    Bytes wait(std::uint8_t id, unsigned frames = 100) {
        while (frames--) {
            for (std::size_t i = 0; i < got.size(); i++)
                if (got[i].id == id) {
                    const Bytes data = got[i].data;
                    got.erase(got.begin(), got.begin() + i + 1);
                    return data;
                }
            got.clear();
            send({});
        }
        throw TestFailure("no answer " + std::to_string(id));
    }

    // Measurement type 1: averages, the turn every 2 ms, the pull less often.
    void listen() {
        send({{kSampleType, {1}}, {kStart, {}}});
        wait(kSamples, 200);  // the program lets the gyroscope settle for 0.3 s first
        got.clear();
    }
};

std::uint16_t le16(const Bytes& b, std::size_t at) { return static_cast<std::uint16_t>(b.at(at) | b.at(at + 1) << 8); }

struct Samples {
    std::vector<std::array<int, 3>> turn, pull, field;
};

// What the samples entries hold: format, status, count, four bits a sample for what it has
// (temperature, turn, pull, field), and that. The program gives the
// turn against its references, 32768 being none, the pull in 16ths and the field in eighths of a count.
void unpack(const std::vector<Entry>& entries, Samples& out) {
    for (const Entry& e : entries) {
        if (e.id != kSamples)
            continue;
        CHECK(e.data.at(0) == 1);
        const std::uint32_t has = le16(e.data, 4) | std::uint32_t{le16(e.data, 6)} << 16;
        std::size_t at = 8;
        const auto three = [&](std::vector<std::array<int, 3>>& to) {
            to.push_back({static_cast<std::int16_t>(le16(e.data, at)), static_cast<std::int16_t>(le16(e.data, at + 2)),
                          static_cast<std::int16_t>(le16(e.data, at + 4))});
            at += 6;
        };
        for (unsigned n = 0; n < 8 && at < e.data.size(); n++) {
            const unsigned parts = has >> 4 * n & 15;
            if (parts & 1)
                at += 4;
            if ((parts & 2) && at + 6 <= e.data.size())
                three(out.turn);
            if ((parts & 4) && at + 6 <= e.data.size())
                three(out.pull);
            if ((parts & 8) && at + 6 <= e.data.size())
                three(out.field);
        }
    }
    for (auto* list : {&out.turn, &out.pull})
        for (auto& t : *list)
            for (int& v : t)
                v &= 0xFFFF;
}

void motion_device_info() {
    Host host;
    host.send({{kDeviceInfo, {}}});
    const Bytes info = host.wait(kInfo);
    CHECK(info.size() == 34);
    CHECK(le16(info, 0) == 0x1010);
    CHECK((le16(info, 2) >> 8) == kMotionBoardType);
    CHECK(le16(info, 4) == 0 && le16(info, 6) == 0);  // the serial number our blocks have
    CHECK(le16(info, 8) == 1);                        // the loader's version
    CHECK(info[10] == 0x21 && info[12] == 0x21);
    CHECK(info[26] == 0);                             // the self test found nothing
    for (unsigned axis = 0; axis < 3; axis++)
        CHECK(le16(info, 27 + 2 * axis) == 1975);
}

void motion_samples() {
    Host host;
    host.listen();
    for (unsigned i = 0; i < 20; i++)
        host.send({});
    Samples flat;
    unpack(host.got, flat);
    CHECK(flat.turn.size() > 20 && flat.pull.size() > 4 && !flat.field.empty());
    CHECK(flat.turn.back() == (std::array<int, 3>{32768, 32768, 32768}));
    CHECK(flat.pull.back() == (std::array<int, 3>{2048 * 16, 2048 * 16, 1448 * 16}));  // on its back
    // That is what the calibration calls -1 g on the third axis, its sixth record.
    const Bytes block = neutral_inertial_block({});
    for (unsigned i = 0; i < 3; i++)
        CHECK(std::bit_cast<float>(rd32(block, 12 + 5 * 20 + 8 + 4 * i)) == flat.pull.back()[i]);
    // Level, the top edge north: 25 microtesla there and 40 down, 0.3 a count.
    CHECK(flat.field.back() == (std::array<int, 3>{-83 * 8, 0, 133 * 8}));

    // Upright. What the gyroscope says in the meantime adds up to the 90 degrees.
    host.got.clear();
    host.board.set_motion({.pitch = 900});
    for (unsigned i = 0; i < 300; i++)
        host.send({});
    Samples up;
    unpack(host.got, up);
    CHECK(up.pull.back() == (std::array<int, 3>{1448 * 16, 2048 * 16, 2048 * 16}));
    CHECK(up.turn.back() == (std::array<int, 3>{32768, 32768, 32768}));
    double degrees = 0;
    for (const auto& t : up.turn) {
        CHECK(t[0] == 32768 && t[2] == 32768);
        degrees += -(t[1] - 32768) * 1975.0 / 32768 / 1.5 * 0.002;
    }
    CHECK(degrees > 89 && degrees < 91);

    // The compass follows a turn: a quarter to the left, and north is to the right.
    host.got.clear();
    host.board.set_motion({.yaw = 900});
    for (unsigned i = 0; i < 400; i++)
        host.send({});
    Samples left;
    unpack(host.got, left);
    CHECK(left.field.back() == (std::array<int, 3>{0, -83 * 8, 133 * 8}));
    const ConsoleAxes held = host.board.axes();
    CHECK(held.right.y > 0.999999 && held.top.x < -0.999999 && held.out.z > 0.999999);
}

// Asked to stop measuring the chip goes to sleep, pulls its line low, and wakes for a frame,
// which is lost.
void motion_sleep() {
    Host host;
    CHECK(host.board.host_line());
    host.listen();
    host.send({{kSelect, {3}}});
    host.run(50 * kMs);
    CHECK(host.board.idle() && !host.board.host_line());
    const std::uint64_t slept_at = host.board.instructions();
    host.run(1000 * kMs);
    CHECK(host.board.instructions() == slept_at);
    CHECK(host.swap(Bytes(kFrame)) == Bytes(kFrame, 0xFF));
    host.run(16 * kMs);
    CHECK(host.board.host_line() && host.board.instructions() > slept_at);
    host.got.clear();
    host.send({{kSelect, {0}}});
    host.send({{kDeviceInfo, {}}});
    CHECK(host.wait(kInfo).size() == 34);
}

Bytes block_of(Host& host, std::uint8_t number) {
    Bytes all;
    for (std::uint8_t part = 0;; part = 1) {
        host.got.clear();
        host.send({{kReadBlock, {number, part}}});
        const Bytes data = host.wait(kBlockData);
        CHECK(data.at(0) == number && le16(data, 3) == all.size());
        const std::size_t total = le16(data, 1), here = data.at(5);
        all.insert(all.end(), data.begin() + 6, data.begin() + 6 + here);
        if (all.size() >= total)
            return total ? all : Bytes{};
    }
}

void motion_blocks() {
    Host host;
    CHECK(block_of(host, 0) == neutral_inertial_block({}));
    CHECK(block_of(host, 1) == neutral_compass_block({}));
    CHECK(block_of(host, 2).empty() && !host.board.flash_written());
    // One of the user's own, in two parts; it survives a loss of power.
    Bytes made = neutral_compass_block({});
    made.resize(52);
    made[4] = 7;   // another serial number
    made[10] = 2;  // two records
    for (const std::uint8_t at : {std::uint8_t{0}, std::uint8_t{40}}) {
        const std::uint8_t size = static_cast<std::uint8_t>(std::min<std::size_t>(made.size() - at, 40));
        Bytes part{2, static_cast<std::uint8_t>(made.size()), 0, at, 0, size};
        part.insert(part.end(), made.begin() + at, made.begin() + at + size);
        host.send({{kWriteBlock, part}});
    }
    host.run(100 * kMs);
    CHECK(host.board.flash_written());
    CHECK(std::equal(made.begin(), made.end(), host.board.flash().begin() + kMotionBlockAt[2]));
    host.board.set_reset(true);
    host.board.set_power(false);
    host.run(10 * kMs);
    CHECK(host.board.idle());
    host.board.set_power(true);
    host.board.set_reset(false);
    host.run(50 * kMs);
    CHECK(block_of(host, 2) == made);
}

// How far it is run at a time changes nothing.
void motion_slices() {
    std::vector<std::vector<Bytes>> seen;
    std::vector<std::uint64_t> ran;
    for (const Picoseconds slice : {kMs, 77 * kMs / 1000}) {
        Host host;
        host.listen();
        host.board.set_motion({.pitch = 300, .roll = -450, .yaw = 1200, .shake = true});
        std::vector<Bytes> answers;
        for (unsigned i = 0; i < 40; i++) {
            const Picoseconds until = host.board.now() + 8 * kMs;
            while (host.board.now() + slice < until)
                host.run(slice);
            host.board.run_until(until);
            // The end of an instruction is not the end of a slice: the frame starts where it is.
            Bytes empty{3, 0, 3};
            empty.resize(kFrame);
            answers.push_back(host.swap(empty));
        }
        seen.push_back(answers);
        ran.push_back(host.board.instructions());
    }
    CHECK(seen[0] == seen[1] && ran[0] == ran[1]);
}

}  // namespace

Bytes motion_flash_365() {
    const auto file = std::filesystem::path(env_or_skip("VITAEMU_FW_365")) / "PUP_dec/motionC-01.bin";
    if (!std::filesystem::exists(file))
        throw TestSkip("no " + file.string());
    Bytes flash = motion_flash_image(parse_motion_program(read_file(file)), kMotionBoardType);
    const Bytes blocks[] = {neutral_inertial_block({}), neutral_compass_block({})};
    for (unsigned n = 0; n < 2; n++)
        std::copy(blocks[n].begin(), blocks[n].end(), flash.begin() + kMotionBlockAt[n]);
    return flash;
}

void register_motion_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(motion_device_info);
    T(motion_samples);
    T(motion_sleep);
    T(motion_blocks);
    T(motion_slices);
#undef T
}
