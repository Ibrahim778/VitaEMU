// The console's pose, the sensors and their calibration.
#include <array>
#include <bit>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "hw/motion/ak8975.h"
#include "hw/motion/motion_calibration.h"
#include "hw/motion/motion_pose.h"
#include "hw/motion/motion_sensors.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Picoseconds kScan = 62'500'000, kMs = 1'000'000'000;
// The converter's inputs in the order of a scan.
constexpr std::array<unsigned, 10> kInputs = {15, 0, 7, 8, 9, 10, 12, 14, 6, 16};
using Scan = std::array<int, 10>;
using Three = std::array<double, 3>;

bool near(double a, double b, double by = 1e-9) { return a - b < by && b - a < by; }
bool near(const Vec3& v, double x, double y, double z, double by = 1e-9) {
    return near(v.x, x, by) && near(v.y, y, by) && near(v.z, z, by);
}

// A pose that has arrived there.
MotionPose lying(int pitch, int roll, int yaw = 0) {
    MotionPose pose;
    pose.set({static_cast<std::int16_t>(pitch), static_cast<std::int16_t>(roll), static_cast<std::int16_t>(yaw), false});
    pose.advance(2000 * kMs);
    return pose;
}

Scan scan(MotionSensors& sensors, const MotionPose& pose) {
    Scan seen{};
    sensors.begin_scan(pose);
    for (unsigned i = 0; i < 10; i++)
        seen[i] = sensors.convert(kInputs[i]);
    return seen;
}

// Gyroscope at rest, and the accelerometer's three.
Scan resting(int a0, int a1, int a2) { return {1975, 1975, 1975, 1975, 1975, 1975, a0, a1, a2, 2092}; }

void motion_counts_at_rest() {
    MotionSensors sensors;
    struct Case {
        int pitch, roll;
        Scan expected;
    };
    for (const Case& c : {Case{0, 0, resting(2048, 2048, 1448)}, Case{900, 0, resting(1448, 2048, 2048)},
                          Case{-900, 0, resting(2648, 2048, 2048)}, Case{0, 900, resting(2048, 2648, 2048)},
                          Case{0, -900, resting(2048, 1448, 2048)}, Case{0, 1800, resting(2048, 2048, 2648)}})
        for (int again = 0; again < 3; again++)
            CHECK(scan(sensors, lying(c.pitch, c.roll)) == c.expected);
    // Half way: 600 sin 30 = 300, 600 cos 30 = 519.6
    const MotionPose tilted = lying(300, 0);
    CHECK(near(tilted.gravity(), 0, -0.5, -0.86602540378443865, 1e-14));
    CHECK(near(lying(0, -1500).gravity(), -0.5, 0, 0.86602540378443865, 1e-14));
    CHECK(throws<std::out_of_range>([&] { sensors.convert(1); }) && throws<std::out_of_range>([&] { sensors.convert(11); }));
    CHECK(throws<std::invalid_argument>([] { MotionSensors other({}, 5); }));
}

// At full speed, 360 degrees a second: 540 counts from the zero.
void motion_counts_turning() {
    struct Case {
        Controls::Motion target;
        unsigned input;
        int type7, type6;
        Vec3 rate;
    };
    for (const Case& c : {Case{{1800, 0, 0, false}, 7, 1435, 2515, {360, 0, 0}},
                          Case{{0, 1800, 0, false}, 15, 1435, 1435, {0, 360, 0}},
                          Case{{0, 0, 900, false}, 9, 1435, 1435, {0, 0, 360}},
                          Case{{0, 0, -900, false}, 9, 2515, 2515, {0, 0, -360}}}) {
        MotionPose pose;
        pose.set(c.target);
        pose.advance(150 * kMs);
        CHECK(near(pose.rate(), c.rate.x, c.rate.y, c.rate.z));
        MotionSensors seven({}, 7), six({}, 6);
        seven.begin_scan(pose);
        six.begin_scan(pose);
        CHECK(seven.convert(c.input) == c.type7 && six.convert(c.input) == c.type6);
        CHECK(seven.convert(0) == 1975);
        seven.set_gyro_standby(true);
        CHECK(seven.convert(c.input) == 1975);
        seven.set_gyro_standby(false);
        CHECK(seven.convert(c.input) == c.type7);
    }
}

// 3600 degrees a second a second, 360 at most, and the same down again: 90 degrees take
// 0.35 s, and after the first 0.1 s it is 18.01125 degrees there.
void motion_turns_there() {
    MotionPose pose;
    pose.set({900, 0, 0, false});
    MotionSensors sensors;
    double angle = 0, fed = 0, before = 0;
    for (int step = 1; step <= 6400; step++) {
        pose.advance(kScan);
        const double rate = pose.rate().x;
        CHECK(rate >= 0 && rate <= 360 && rate - before <= 0.225 + 1e-9 && before - rate <= 0.225 + 1e-9);
        before = rate;
        angle += rate / 16000;
        fed += (1975 - scan(sensors, pose)[2]) / 1.5 / 16000;
        CHECK(angle <= 90 + 1e-9);
        if (step == 1600)
            CHECK(near(rate, 360) && near(angle, 18.01125) && near(pose.gravity().y, -0.3092036, 1e-6));
        if (step == 5598)
            CHECK(rate > 0 && angle < 90);
        if (step == 5601)
            CHECK(rate == 0);
    }
    CHECK(near(angle, 90) && near(pose.gravity(), 0, -1, 0, 1e-14));
    // Half a count's rounding is at most left over.
    CHECK(near(fed, 90, 0.5 / 1.5 / 16000 + 1e-9));

    // A short way ends before the full speed, and a target taken back is not run past.
    MotionPose little;
    little.set({1, 0, 0, false});
    double most = 0, sum = 0;
    for (int step = 0; step < 1000; step++) {
        little.advance(kScan);
        sum += little.rate().x / 16000;
        most = little.rate().x > most ? little.rate().x : most;
    }
    CHECK(near(sum, 0.1) && most < 25 && little.rate().x == 0);
}

void motion_yaw_short_way() {
    MotionPose pose = lying(0, 0, 1700);
    CHECK(near(pose.field(), 25 * 0.17364817766693, 25 * -0.98480775301221, -40, 1e-9));
    pose.set({0, 0, -1700, false});
    double turned = 0;
    for (int step = 0; step < 16000; step++) {
        pose.advance(kScan);
        CHECK(pose.rate().z >= 0);
        turned += pose.rate().z / 16000;
    }
    CHECK(near(turned, 20) && near(pose.field(), 25 * -0.17364817766693, 25 * -0.98480775301221, -40, 1e-9));
    // North is to the right of a console turned to the left, and ahead of one that is not.
    CHECK(near(lying(0, 0, 900).field(), 25, 0, -40) && near(lying(0, 0).field(), 0, 25, -40));
    CHECK(near(lying(900, 0).field(), 0, -40, -25) && near(lying(0, 900).field(), 40, 25, 0));
}

std::vector<std::uint64_t> bits(const MotionPose& pose) {
    std::vector<std::uint64_t> out;
    for (const Vec3& v : {pose.gravity(), pose.rate(), pose.field()})
        for (const double d : {v.x, v.y, v.z})
            out.push_back(std::bit_cast<std::uint64_t>(d));
    return out;
}

void motion_same_in_any_slices() {
    const auto run = [](Picoseconds slice) {
        MotionPose pose;
        std::vector<std::vector<std::uint64_t>> seen;
        for (const Controls::Motion& target : {Controls::Motion{600, -300, 1200, true}, Controls::Motion{-200, 450, -900, true},
                                               Controls::Motion{-200, 450, -900, false}, Controls::Motion{-200, 450, -900, true}}) {
            pose.set(target);
            for (Picoseconds done = 0; done < 130 * kMs; done += slice)
                pose.advance(slice);
            seen.push_back(bits(pose));
        }
        // Long at rest, shaking all the while.
        for (Picoseconds done = 0; done < 3000 * kMs; done += slice)
            pose.advance(slice);
        seen.push_back(bits(pose));
        return seen;
    };
    const auto fine = run(kScan);
    CHECK(run(kMs) == fine && run(10 * kMs) == fine);
    CHECK(run(kScan / 4) == fine);  // what is left over is kept
}

// The axes in the room are where gravity and the field say they are: down and north, in the
// console's own.
void motion_axes_in_the_room() {
    const auto is = [](const Vec3& v, double x, double y, double z) { return near(v, x, y, z, 1e-12); };
    const ConsoleAxes flat = lying(0, 0).axes();
    CHECK(is(flat.right, 1, 0, 0) && is(flat.top, 0, 1, 0) && is(flat.out, 0, 0, 1));
    // Upright and turned to the left: the screen looks to the east, and its right edge is north.
    const ConsoleAxes upright = lying(900, 0, 900).axes();
    CHECK(is(upright.right, 0, 1, 0) && is(upright.top, 0, 0, 1) && is(upright.out, 1, 0, 0));
    for (const auto& [pitch, roll, yaw] : {std::array{300, 0, 0}, {0, 400, 0}, {200, -700, 1300}, {-850, 1700, -400}}) {
        const MotionPose pose = lying(pitch, roll, yaw);
        const ConsoleAxes a = pose.axes();
        CHECK(near(pose.gravity(), -a.right.z, -a.top.z, -a.out.z, 1e-12));
        const auto felt = [](const Vec3& axis) { return 25 * axis.y - 40 * axis.z; };
        CHECK(near(pose.field(), felt(a.right), felt(a.top), felt(a.out), 1e-12));
        const Vec3 &r = a.right, &t = a.top;
        CHECK(is(a.out, r.y * t.z - r.z * t.y, r.z * t.x - r.x * t.z, r.x * t.y - r.y * t.x));
    }
}

void motion_shakes() {
    MotionPose pose;
    pose.set({0, 0, 0, true});
    MotionSensors sensors;
    pose.advance(1000 * kScan);
    CHECK(near(pose.gravity(), -2, 0, -1) && scan(sensors, pose) == resting(2048, 848, 1448));
    pose.advance(1000 * kScan);
    CHECK(near(pose.gravity(), 0, 0, -1));
    pose.advance(1000 * kScan);
    CHECK(near(pose.gravity(), 2, 0, -1));
    pose.advance(2000 * kScan);  // a quarter of a second a time
    CHECK(near(pose.gravity(), -2, 0, -1) && near(pose.rate(), 0, 0, 0));
    pose.set({});
    CHECK(near(pose.gravity(), 0, 0, -1));
}

void motion_rounding_and_ends() {
    SensorScale scale;
    scale.accel_zero = 2048.25;
    MotionSensors carried(scale);
    carried.begin_scan(MotionPose{});
    int sum = 0;
    for (int i = 0; i < 4; i++) {
        const int value = carried.convert(12);
        CHECK(value == 2048 || value == 2049);
        sum += value;
    }
    CHECK(sum == 8193);

    scale.accel_zero = 2048;
    scale.accel_per_g = 3000.25;
    MotionSensors big(scale);
    for (int i = 0; i < 8; i++) {
        big.begin_scan(MotionPose{});
        CHECK(big.convert(6) == 0);
        big.begin_scan(lying(0, 1800));
        CHECK(big.convert(6) == 4095);
        big.begin_scan(lying(900, 0));
        CHECK(big.convert(6) == 2048);  // nothing owed from the ends
    }
}

struct Compass {
    Scheduler scheduler;
    Vec3 raw = compass_axes(MotionPose{}.field(), 7);
    std::vector<bool> line;
    std::string unknown;
    Ak8975 part{scheduler, [this] { return raw; }, [this](bool level) { line.push_back(level); }};
    Compass() {
        part.on_unknown = [this](std::uint8_t reg, bool write) { unknown += (write ? "W" : "R") + std::to_string(reg); };
        part.set_power(true);
    }
    void write(std::uint8_t reg, std::uint8_t value) {
        CHECK(part.start(0x18) && part.write(reg) && part.write(value));
        part.stop();
    }
    std::vector<int> read(std::uint8_t reg, unsigned count) {
        std::vector<int> out;
        CHECK(part.start(0x18) && part.write(reg) && part.start(0x19));
        while (count--)
            out.push_back(part.read());
        part.stop();
        return out;
    }
    std::array<int, 3> field() {
        const auto b = read(0x03, 6);
        std::array<int, 3> out{};
        for (unsigned i = 0; i < 3; i++)
            out[i] = static_cast<std::int16_t>(b[2 * i] | b[2 * i + 1] << 8);
        return out;
    }
    bool ready() const { return !line.empty() && line.back(); }
};

void motion_compass_sequence() {
    CHECK(near(compass_axes({1, 2, 3}, 7), -2, -1, -3) && near(compass_axes({1, 2, 3}, 6), -2, -1, -3));
    CHECK(throws<std::invalid_argument>([] { compass_axes({}, 5); }));
    Compass c;
    CHECK(!c.part.start(0x1A) && !c.part.write(0));
    c.write(0x0C, 0);
    c.write(0x0A, 0);
    CHECK((c.read(0x00, 2) == std::vector<int>{0x48, 0}));
    c.write(0x0A, 0xFF);  // the fuses
    CHECK((c.read(0x10, 3) == std::vector<int>{128, 128, 128}));
    c.write(0x0A, 0);
    c.write(0x0C, 0x40);
    c.write(0x0A, 0x08);
    c.scheduler.advance(7'290'000'000);
    CHECK(c.line.empty() && c.read(0x02, 1)[0] == 0 && c.read(0x0A, 1)[0] == 8);
    c.scheduler.advance(10'000'000);
    CHECK(c.ready() && c.read(0x02, 1)[0] == 1 && c.ready());
    CHECK((c.field() == std::array<int, 3>{0, 0, -650}) && !c.ready());
    CHECK(c.read(0x09, 1)[0] == 0 && c.read(0x0A, 1)[0] == 0 && c.read(0x0C, 1)[0] == 0x40);
    c.write(0x0C, 0);
    // North ahead and 40 down: -25, 0, 40 microtesla in the part's axes, at 0.3 a count.
    c.write(0x0A, 0x01);
    c.scheduler.advance(8 * kMs);
    CHECK(c.ready() && (c.field() == std::array<int, 3>{-83, 0, 133}) && (c.line == std::vector<bool>{true, false, true, false}));
    CHECK(c.read(0x0A, 1)[0] == 0);
    c.scheduler.advance(100 * kMs);
    CHECK(!c.ready());  // once only
    c.raw = {10000, -10000, -0.5};
    c.write(0x0A, 0x01);
    c.scheduler.advance(8 * kMs);
    CHECK((c.field() == std::array<int, 3>{4095, -4096, -2}));
    CHECK(c.unknown.empty());
}

void motion_compass_without_power() {
    Compass c;
    c.write(0x0A, 0x01);
    c.part.set_power(false);
    CHECK(!c.part.start(0x18) && !c.part.write(0x0A) && c.part.read() == 0xFF);
    c.scheduler.advance(20 * kMs);
    CHECK(c.line.empty());
    c.part.set_power(true);
    c.write(0x0A, 0x01);
    c.scheduler.advance(8 * kMs);
    CHECK(c.ready());
    c.part.set_power(false);
    CHECK(!c.ready());
    Scheduler scheduler;
    Ak8975 fresh(scheduler, [] { return Vec3{}; }, [](bool) {});
    CHECK(!fresh.start(0x18));
}

void motion_compass_unknown_register() {
    Compass c;
    CHECK(c.read(0x0B, 1)[0] == 0xFF);
    c.read(0x13, 1);
    CHECK(c.part.start(0x18) && c.part.write(0x0D) && !c.part.write(1));
    CHECK(c.part.start(0x18) && c.part.write(0x00) && !c.part.write(1));  // read only
    CHECK(c.part.start(0x18) && c.part.write(0x0A) && !c.part.write(2));  // no such mode
    CHECK(c.unknown == "R11R19W13W0W10");
}

// libmotion's part in it, written again from what it does: the records of a block.
struct Record {
    int set, sensor, what;
    float reference;
    Three value;
};

std::vector<Record> records(const Bytes& block) {
    CHECK(block.size() >= 12 && block[0] == 0x21 && rd32(block, 4) == 0);
    std::vector<Record> out(rd16(block, 10));
    CHECK(block.size() == 12 + 20 * out.size());
    for (std::size_t i = 0; i < out.size(); i++) {
        const std::size_t at = 12 + 20 * i;
        CHECK(block[at + 3] == 0);  // floats
        const auto number = [&](std::size_t n) { return std::bit_cast<float>(rd32(block, at + 4 + 4 * n)); };
        out[i] = {block[at] >> 4, block[at + 1], block[at + 2], number(0), {number(1), number(2), number(3)}};
    }
    return out;
}

// The six points of a sensor: +x +y +z -x -y -z.
std::array<Record, 6> points(const std::vector<Record>& all, int sensor) {
    std::array<Record, 6> out{};
    int found = 0;
    for (const Record& r : all)
        if (r.sensor == sensor && r.what < 3) {
            const unsigned at = r.what + (r.reference < 0 ? 3 : 0);
            found |= 1 << at;
            out[at] = r;
        }
    CHECK(found == 63);
    return out;
}

Three scaled(const std::array<Record, 6>& p, const Three& zero, const Three& counts) {
    Three out{};
    for (int i = 0; i < 3; i++) {
        const Record& point = counts[i] >= zero[i] ? p[i] : p[3 + i];
        out[i] = (counts[i] - zero[i]) * point.reference / (point.value[i] - zero[i]);
    }
    return out;
}

Vec3 acceleration(const Bytes& block, const Three& counts) {
    const auto p = points(records(block), 0);
    Three zero{};
    for (int axis = 0; axis < 3; axis++)
        for (int i = 0; i < 6; i++)
            if (i % 3 != axis)
                zero[axis] += p[i].value[axis] / 4;
    const Three a = scaled(p, zero, counts);
    return {a[1], a[0], a[2]};
}

Vec3 turn_rate(const Bytes& block, const Three& chip, unsigned type) {
    const auto all = records(block);
    Three zero{};
    int zeros = 0;
    for (const Record& r : all)
        if (r.sensor == 1 && r.what == 4) {
            zero = r.value;
            zeros++;
        }
    CHECK(zeros == 1);
    const Three w = scaled(points(all, 1), zero, chip);
    return type == 6 ? Vec3{w[1], -w[0], -w[2]} : Vec3{-w[1], -w[0], -w[2]};
}

void motion_calibration_blocks() {
    const SensorScale scale;
    const Bytes inertial = neutral_inertial_block(scale), compass = neutral_compass_block(scale);
    CHECK(inertial.size() == 272 && compass.size() == 92);
    CHECK(records(inertial).size() == 13 && neutral_inertial_block(scale, 6) == inertial);
    CHECK(throws<std::invalid_argument>([&] { neutral_inertial_block(scale, 5); }));

    // What the chip would give for 100 degrees a second on a raw axis, by hand: 150 counts
    // from 1975, times 32768 / 1975.
    const double more = (1975 + 150) * 32768.0 / 1975, less = (1975 - 150) * 32768.0 / 1975;
    CHECK(near(turn_rate(inertial, {32768, less, 32768}, 7), 100, 0, 0, 1e-3));
    CHECK(near(turn_rate(inertial, {less, 32768, 32768}, 7), 0, 100, 0, 1e-3));
    CHECK(near(turn_rate(inertial, {32768, 32768, less}, 7), 0, 0, 100, 1e-3));
    CHECK(near(turn_rate(inertial, {32768, 32768, more}, 7), 0, 0, -100, 1e-3));
    CHECK(near(turn_rate(inertial, {32768, more, 32768}, 6), 100, 0, 0, 1e-3));

    // And through the sensors: what the chip makes of their counts comes out as the pose.
    for (const unsigned type : {6u, 7u})
        for (const Controls::Motion& target : {Controls::Motion{}, Controls::Motion{1800, 0, 0, false},
                                               Controls::Motion{0, -1800, 0, false}, Controls::Motion{0, 0, 900, false}}) {
            MotionPose pose;
            pose.set(target);
            pose.advance(150 * kMs);
            MotionSensors sensors(scale, type);
            const Scan s = scan(sensors, pose);
            const Three chip = {s[0] * 32768.0 / s[1], s[2] * 32768.0 / s[3], s[4] * 32768.0 / s[5]};
            const Vec3 w = turn_rate(inertial, chip, type), a = acceleration(inertial, {s[6] * 16.0, s[7] * 16.0, s[8] * 16.0});
            const Vec3 g = pose.gravity(), r = pose.rate();
            CHECK(near(w, r.x, r.y, r.z, 0.5));
            CHECK(near(a, g.x, g.y, g.z, 0.5 / 600));
        }
    // The chip's program gives sixteenths of a count (motion_samples).
    CHECK(near(acceleration(inertial, {2048 * 16, 2048 * 16, 1448 * 16}), 0, 0, -1, 1e-6));
    CHECK(near(turn_rate(inertial, {32768, 32768, 32768}, 7), 0, 0, 0, 1e-6));

    // The compass: two sets, each a zero and a scale; counts x scale / 10 is microtesla.
    int seen = 0;
    for (const Record& r : records(compass)) {
        CHECK(r.sensor == 2 && r.set < 2 && (r.what == 4 || r.what == 6));
        seen |= 1 << (2 * r.set + (r.what == 6));
        const double expected = r.what == 4 ? 0 : 3;
        CHECK(near(r.value[0], expected, 1e-6) && near(r.value[1], expected, 1e-6) && near(r.value[2], expected, 1e-6));
    }
    CHECK(seen == 15);
}

}  // namespace

void register_motion_sensors_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(motion_counts_at_rest);
    T(motion_counts_turning);
    T(motion_turns_there);
    T(motion_yaw_short_way);
    T(motion_axes_in_the_room);
    T(motion_same_in_any_slices);
    T(motion_shakes);
    T(motion_rounding_and_ends);
    T(motion_compass_sequence);
    T(motion_compass_without_power);
    T(motion_compass_unknown_register);
    T(motion_calibration_blocks);
#undef T
}
