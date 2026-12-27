// The graphics engine's exact arithmetic (ge_exact.h) against values that others have measured on a PSP. The
// reciprocals', the slopes' and most single values are those of PPSSPP's unittest/TestGEMath.cpp, Copyright (c)
// 2012- PPSSPP Project, GNU General Public License 2.0 or later.
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "hw/psp/ge_exact.h"
#include "test_util.h"

using namespace vitaemu;
using namespace vitaemu::ge_exact;

namespace {

float two(int e) { return std::ldexp(1.0f, e); }
float of(std::uint32_t b) { return std::bit_cast<float>(b); }

void ge_exact_floats() {
    CHECK(cut(1 + two(-16)) == 1);
    CHECK(cut(1 + two(-15)) == 1 + two(-15));
    CHECK(cut(-1 - 3 * two(-17)) == -1);
    CHECK(cut(-1 - 5 * two(-17)) == -1 - two(-15));
    CHECK(bits(cut(of(0x80012345))) == 0x80000000);
    CHECK(product(1 + two(-15), 1 + two(-15)) == 1 + two(-14));  // 1 + 2^-14 + 2^-30
    CHECK(product(3, -5) == -15);
    CHECK(product(0, 5) == 0);
    CHECK(product(two(-100), two(-100)) == 0);

    CHECK(sum(1.0f, 3 * two(-17)) == 1);
    CHECK(sum(1.0f, 5 * two(-17)) == 1 + two(-15));
    CHECK(sum(1.0f, -5 * two(-17)) == 1 - two(-15));  // the smaller one is cut, not the result
    CHECK(sum(0.0f, 1 + two(-20)) == 1);
    CHECK(add(1 + two(-15), 1) == 2 + two(-15));  // one bit more than fits
    CHECK(sum(1 + two(-15), 1.0f) == 2);

    const float ones[] = {1, 1, 1}, small[] = {1, two(-16), two(-16)};
    CHECK(dot(ones, small) == 1);
    const float a[] = {2, 3, 0}, b[] = {0.5f, 0.25f, 9};
    CHECK(dot(a, b) == 1.75f);
    CHECK(sum({term(1, 1), term(-1, 1)}) == 0);
    // A row's sum has no order; two sums one after the other would lose what this keeps.
    CHECK(sum({term(1, 1), term(two(-16), 1.5f), term(-1, 1)}) == 0);
    CHECK(sum({term(1.5f, 1.5f), term(1, two(-15))}) == cut(2.25f));

    float v[] = {3, 4, 0};
    const float r = root(25);
    CHECK(normalize(v) == product(25, r) && v[0] == product(3, r) && v[1] == product(4, r) && v[2] == 0);
    float none[] = {0, 0, 0};
    CHECK(normalize(none) == 0 && none[0] == 0);

    CHECK(texture_coordinate(1 + two(-15), 1 + two(-15)) == 1 + two(-14));
    CHECK(texture_coordinate(1 + two(-8), 1 + two(-15)) == 1 + two(-8) + two(-15) + two(-23));
}

void ge_exact_reciprocals() {
    // 1 / (1 + i / 32768) in 1/65536.
    static constexpr int kMeasured[][2] = {
        {0, 65536},     {1, 65534},     {255, 65030},   {256, 65027},   {909, 63768},   {1149, 63316},  {2816, 60350},
        {4727, 57274},  {8168, 52459},  {8423, 52135},  {8953, 51472},  {10218, 49957}, {10809, 49280}, {13408, 46507},
        {13869, 46047}, {14837, 45110}, {15497, 44494}, {16762, 43357}, {17635, 42606}, {18007, 42294}, {21093, 39871},
        {24689, 37376}, {24729, 37350}, {26789, 36057}, {26951, 35960}, {27112, 35863}, {27453, 35660}, {28359, 35131},
        {28463, 35072}, {31067, 33641}, {31123, 33612}, {32767, 32769}};
    for (const auto& [i, v] : kMeasured)
        CHECK(reciprocal(of(0x3F800000 | static_cast<std::uint32_t>(i) << 8)) ==
              std::ldexp(static_cast<float>(v), -16));
    CHECK(reciprocal(-2) == -0.5f && reciprocal(0.25f) == 4);
    CHECK(root(1) == 1 && root(4) == 0.5f && root(0.25f) == 2 && root(2) == std::ldexp(46340.0f, -16));
    // The rest of the two tables is within what 16 bits after the point can be off by.
    for (std::uint32_t i = 0; i < 32768; i++) {
        const float x = of(0x3F800000 | i << 8);
        CHECK(std::fabs(reciprocal(x) - 1 / x) < 3 * two(-16));
        CHECK(std::fabs(root(x) - 1 / std::sqrt(x)) < 3 * two(-16));
        CHECK(std::fabs(root(2 * x) - 1 / std::sqrt(2 * x)) < 3 * two(-16));
    }
}

void ge_exact_slopes() {
    // 2^32 / (65536 + i).
    static constexpr int kMeasured[][2] = {
        {0, 65536},     {2, 65534},     {254, 65282},   {256, 65280},   {2594, 63040},  {4086, 61689},  {7588, 58735},
        {10520, 56471}, {18132, 51333}, {19190, 50692}, {21126, 49560}, {23770, 48092}, {24120, 47905}, {27582, 46123},
        {27812, 46010}, {27998, 45918}, {29846, 45029}, {30100, 44909}, {33802, 43235}, {34636, 42876}, {35440, 42534},
        {40160, 40635}, {40842, 40374}, {47082, 38137}, {47536, 37984}, {50630, 36973}, {50882, 36892}, {57148, 35008},
        {60100, 34186}, {60570, 34058}, {63526, 33278}, {65534, 32768}, {41275, 40211}};
    for (const auto& [i, q] : kMeasured) {
        const std::uint64_t size = 65536 + static_cast<std::uint64_t>(i);
        const Setup one(size), more(size << 5 | 31);  // 16 bits count
        CHECK(one.part == q && one.shift == 18 && more.part == q && more.shift == 23);
    }
    CHECK(Setup(9668772).part == 56859);
    CHECK(Setup(256).slope(3 * 256) == 3 << 14);
    CHECK(Setup(256).slope(-1) == -64);
    CHECK(Setup(3).slope(-1) == -5462);  // down, not to 0: -5461.3
}

void ge_exact_light() {
    static constexpr std::pair<float, int> kLogs[] = {{1.0f, 0},   {2.0f, 16},   {0.5f, -16}, {1.5f, 8},
                                                      {0.75f, -8}, {1.0625f, 1}, {1.0624f, 0}};
    for (const auto& [v, l] : kLogs)
        CHECK(log16(v) == l);
    CHECK(power(0.5f, 2) == 0.25f);
    CHECK(power(0.75f, 2) == 0.5f);
    CHECK(power(0.3f, 0) == 1);
    CHECK(power(-0.5f, 2) == -0.5f);
    CHECK(bits(power(of(0x3DC22200), 1.0625f)) == 0x3DA64420);
    CHECK(bits(power(of(0x3F35E500), 0.296875f)) == 0x3F6A0000);
    static constexpr std::pair<float, float> kExponents[] = {{127.0f, 124.0f},  {150.0f, 144.0f},   {511.0f, 496.0f},
                                                             {512.0f, 496.0f},  {INFINITY, 496.0f}, {NAN, 496.0f},
                                                             {1.0625f, 1.0625f}};
    for (const auto& [e, kept] : kExponents)
        CHECK(exponent_register(e) == kept);
    CHECK(power(0.5f, exponent_register(-2)) == 1);

    CHECK(times(255, 255) == 255 && times(128, 200) == 100 && times(0, 0) == 0);
    CHECK(scaled(200, 1) == 200 && scaled(200, 0.5f) == 100 && scaled(255, 0.999f) == 255 && scaled(255, 0.99f) == 253);
}

void ge_exact_depth_places() {
    CHECK(depth_place(0, 0, false) == 0x600 && depth_place(0x600, 0, false) == 0);
    CHECK(depth_place(0x200, 0, true) == (0x400 ^ 0x600) && depth_place(0x400, 0, true) == (0x200 ^ 0x600));
    CHECK(depth_place(0, 0x400, false) == 0x2040 && depth_place(0x23, 0x200, false) == 0x1063);
    // Bits 5 to 8 go round: 0x100 becomes 0x20, 0x20 becomes 0x40.
    CHECK(depth_place(0x100, 0x200, true) == (0x20 ^ 0x1040) && depth_place(0x20, 0x200, true) == (0x40 ^ 0x1040));
    for (const std::uint32_t order : {0u, 0x200u, 0x400u, 0x800u, 0x1000u})
        for (const bool wide : {false, true}) {
            const std::uint32_t block = depth_block(order);
            std::set<std::uint32_t> places;
            for (std::uint32_t a = 0; a < block; a += 2) {
                const std::uint32_t p = depth_place(0x40000 + a, order, wide);
                CHECK(p >= 0x40000 && p < 0x40000 + block && (p & 31) == (a & 31));
                places.insert(p);
            }
            CHECK(places.size() == block / 2);
        }
}

}  // namespace

void register_ge_exact_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(ge_exact_floats);
    T(ge_exact_reciprocals);
    T(ge_exact_slopes);
    T(ge_exact_light);
    T(ge_exact_depth_places);
#undef T
}
