#include "hw/motion/motion_pose.h"

#include <algorithm>
#include <numbers>
#include <utility>

// No multiply and add in one: not every compiler rounds that the same.
#ifdef _MSC_VER
#pragma fp_contract(off)
#else
#pragma STDC FP_CONTRACT OFF
#endif

namespace vitaemu {

namespace {
// Angles are whole numbers, so that the turn rates add up to the angle exactly.
constexpr std::int64_t kDegree = 640'000, kTenth = kDegree / 10, kTurn = 360 * kDegree;
// Per step: 360 degrees a second, reached in the 1600 steps of a tenth of a second.
constexpr std::int64_t kRamp = 1600, kGain = 9, kTop = kRamp * kGain;
constexpr unsigned kShakeSteps = 4000;     // 4 times a second
constexpr double kShake = 2;               // g
constexpr double kNorth = 25, kDown = 40;  // the Earth's field (docs/STANDINS.md)

// The largest speed from which it can still stop within `distance`: it goes that far, then
// kGain less each step.
std::int64_t stopping_speed(std::int64_t distance) {
    if (distance >= kGain * kRamp * (kRamp + 1) / 2)
        return kTop;
    std::int64_t low = 0;
    std::int64_t high = kRamp;  // the steps it takes to stop
    while (low < high) {
        const std::int64_t mid = (low + high) / 2;
        if (kGain * mid * (mid + 1) / 2 >= distance) {
            high = mid;
        } else {
            low = mid + 1;
        }
    }
    return low ? (distance + kGain * low * (low - 1) / 2) / low : 0;
}

std::int64_t towards(std::int64_t speed, std::int64_t distance) {
    const std::int64_t wanted = distance < 0 ? -stopping_speed(-distance) : stopping_speed(distance);
    return std::clamp(wanted, speed - kGain, speed + kGain);
}

// Into half a turn either way.
std::int64_t wrapped(std::int64_t angle) {
    angle %= kTurn;
    if (angle >= kTurn / 2)
        return angle - kTurn;
    return angle < -kTurn / 2 ? angle + kTurn : angle;
}

struct SinCos {
    double s, c;
};

// Folded into an eighth of a turn, where the series are good to the last bit or so.
SinCos sin_cos(std::int64_t angle) {
    constexpr std::int64_t kQuarter = kTurn / 4;
    constexpr double kRadians = std::numbers::pi / (180.0 * kDegree);
    angle %= kTurn;
    if (angle < 0)
        angle += kTurn;
    std::int64_t rest = angle % kQuarter;
    const bool mirrored = rest > kQuarter / 2;
    if (mirrored)
        rest = kQuarter - rest;
    const double x = static_cast<double>(rest) * kRadians;
    const double x2 = x * x;
    double s =
        x * (1 + x2 * (-1.0 / 6 +
                       x2 * (1.0 / 120 + x2 * (-1.0 / 5040 + x2 * (1.0 / 362880 + x2 * (-1.0 / 39916800 +
                                                                                        x2 * (1.0 / 6227020800.0)))))));
    double c = 1 + x2 * (-1.0 / 2 +
                         x2 * (1.0 / 24 + x2 * (-1.0 / 720 +
                                                x2 * (1.0 / 40320 + x2 * (-1.0 / 3628800 + x2 * (1.0 / 479001600))))));
    if (mirrored)
        std::swap(s, c);
    switch (angle / kQuarter) {
    case 0: return {s, c};
    case 1: return {c, -s};
    case 2: return {-s, -c};
    default: return {-c, s};
    }
}

double per_second(std::int64_t speed) {
    constexpr std::int64_t kPerDegreeASecond = kDegree / 16000;  // a whole number
    return static_cast<double>(speed) / static_cast<double>(kPerDegreeASecond);
}
}  // namespace

void MotionPose::set(const Controls::Motion& target) {
    if (target.shake != target_.shake)
        shaken_ = 0;
    target_ = target;
}

bool MotionPose::resting() const {
    return !pitch_.speed && !roll_.speed && !yaw_.speed && pitch_.at == target_.pitch * kTenth &&
           roll_.at == target_.roll * kTenth && !wrapped(target_.yaw * kTenth - yaw_.at);
}

void MotionPose::step() {
    pitch_.speed = towards(pitch_.speed, target_.pitch * kTenth - pitch_.at);
    roll_.speed = towards(roll_.speed, target_.roll * kTenth - roll_.at);
    yaw_.speed = towards(yaw_.speed, wrapped(target_.yaw * kTenth - yaw_.at));
    pitch_.at += pitch_.speed;
    roll_.at += roll_.speed;
    yaw_.at = wrapped(yaw_.at + yaw_.speed);
    if (target_.shake)
        shaken_ = (shaken_ + 1) % kShakeSteps;
}

void MotionPose::advance(Picoseconds dt) {
    left_ += dt;
    Picoseconds steps = left_ / kStep;
    left_ %= kStep;
    for (; steps && !resting(); steps--)
        step();
    if (target_.shake)
        shaken_ = static_cast<unsigned>((shaken_ + steps % kShakeSteps) % kShakeSteps);
}

Vec3 MotionPose::gravity() const {
    const SinCos p = sin_cos(pitch_.at);
    const SinCos r = sin_cos(roll_.at);
    Vec3 g{r.s * p.c, -p.s, -r.c * p.c};
    if (target_.shake)
        g.x -= kShake * sin_cos(shaken_ * (kTurn / kShakeSteps)).s;
    return g;
}

Vec3 MotionPose::rate() const {
    const SinCos p = sin_cos(pitch_.at);
    const SinCos r = sin_cos(roll_.at);
    const double dp = per_second(pitch_.speed);
    const double dr = per_second(roll_.speed);
    const double dy = per_second(yaw_.speed);
    return {dp * r.c - dy * p.c * r.s, dr + dy * p.s, dp * r.s + dy * p.c * r.c};
}

// Level and with yaw 0 the top edge points north. Turned by yaw, then pitch, then roll.
Vec3 MotionPose::field() const {
    const SinCos p = sin_cos(pitch_.at);
    const SinCos r = sin_cos(roll_.at);
    const SinCos y = sin_cos(yaw_.at);
    const double right = kNorth * y.s;
    const double ahead = kNorth * y.c;
    const double top = ahead * p.c - kDown * p.s;
    const double out = -ahead * p.s - kDown * p.c;
    return {right * r.c - out * r.s, top, right * r.s + out * r.c};
}

ConsoleAxes MotionPose::axes() const {
    const SinCos p = sin_cos(pitch_.at);
    const SinCos r = sin_cos(roll_.at);
    const SinCos y = sin_cos(yaw_.at);
    const Vec3 right{y.c, y.s, 0};
    const Vec3 out{y.s * p.s, -y.c * p.s, p.c};  // before the roll
    return {{right.x * r.c - out.x * r.s, right.y * r.c - out.y * r.s, -out.z * r.s},
            {-y.s * p.c, y.c * p.c, p.s},
            {right.x * r.s + out.x * r.c, right.y * r.s + out.y * r.c, out.z * r.c}};
}

}  // namespace vitaemu
