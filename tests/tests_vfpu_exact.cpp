// The vector unit's arithmetic to the bit. What a PSP gave is from the PPSSPP project
// (https://github.com/hrydgard/ppsspp/issues/16946 and 21070, by danzel, fp64 and unknownbrackets); the check sums
// are those of a second implementation of the rules, in another language.
#include <bit>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "cpu/allegrex/vfpu_exact.h"
#include "test_util.h"

using namespace vitaemu;
using namespace vitaemu::vfpu_exact;

namespace {

constexpr std::uint32_t kOne = 0x3F800000, kSign = 0x80000000, kInfinity = 0x7F800000;
constexpr std::uint32_t kAny = 0x7FC00123;  // a NaN

struct Pair {
    std::uint32_t in, out;
};
struct Sum {
    std::uint32_t a[4], b[4], sum;
};
constexpr Pair kSines[] = {
    {0x44400009, 0x3A623240}, {0x4440002C, 0x3B8A3AE0}, {0x409A158A, 0x3F754810}, {0x35D36040, 0x36234000},
    {0x35D360FF, 0x36234000}, {0x7F800000, 0x7F800001}, {0xFF800000, 0xFF800001}, {0x7E800000, 0x00000000},
    {0x7F000000, 0x00000000}, {0x7EC00000, 0x00000000}, {0x7F400000, 0x00000000}, {0x4FFFFFFF, 0x00000000},
    {0x4F812345, 0x00000000}, {0xCF812345, 0x80000000}, {0x50012345, 0xBCE4BBA0}, {0xD0012345, 0x3CE4BBA0},
    {0x50FFFFFF, 0xB5490000}, {0x50812345, 0x3D64A4C4}, {0xD0812345, 0xBD64A4C4}, {0x51012345, 0x3DE44980},
    {0x51FFFFFF, 0xB6490000}, {0x51812345, 0x3E62DD4C}, {0x52012345, 0x3EDD3A0C}, {0x52FFFFFF, 0xB7490000},
    {0x52812345, 0x3F47827C}, {0x53012345, 0x3F7A0754}, {0x53FFFFFF, 0xB8490C00}, {0x53812345, 0xBED6C01C},
    {0x54012345, 0x3F42F284}, {0x54FFFFFF, 0xB9491000}, {0x54812345, 0x3F7CB5C4}, {0x55012345, 0xBEA18974},
    {0x55FFFFFF, 0xBA491040}, {0x55812345, 0x3F194954}, {0x56012345, 0x3F758A18}, {0x56FFFFFF, 0xBB491000},
    {0x56812345, 0x3F0AF1B4}, {0x57012345, 0xBF696590}, {0x57FFFFFF, 0xBC490E90}, {0x57812345, 0xBF3FC764},
    {0x58012345, 0x3F7E1324}, {0x58FFFFFF, 0xBD48FB30}, {0x58812345, 0xBE78CFCC}, {0x59012345, 0x3EF15AE8},
    {0x59FFFFFF, 0xBE47C5C0}, {0x59812345, 0x3F54DB30}, {0x5A012345, 0x3F6C835C}, {0x5AFFFFFF, 0xBF3504F0},
    {0x5A812345, 0xBF3504F0}, {0xDA812345, 0x3F3504F0}, {0x5B012345, 0x3F800000}, {0xDB012345, 0xBF800000},
    {0x5BFFFFFF, 0x80000000}, {0x5B812345, 0x80000000}, {0xDB812345, 0x00000000}, {0x5C012345, 0x00000000},
    {0xDC012345, 0x80000000}, {0x60012345, 0xBCE4BBA0}, {0x7F012345, 0x00000000}, {0xFF012345, 0x80000000},
};
constexpr Pair kRoots[] = {
    {0x3F8920FE, 0x3F847C60}, {0x3F892100, 0x3F847C5C}, {0x3F8F6BFE, 0x3F877DE0}, {0x3F8F6C00, 0x3F877DDC},
    {0x3F93F37E, 0x3F899D50}, {0x3F93F380, 0x3F899D4C}, {0x3F9DB8FE, 0x3F8E1614}, {0x3F9DB900, 0x3F8E1610},
    {0x3F9F4B7E, 0x3F8ECAEC}, {0x3F9F4B80, 0x3F8ECAE8}, {0x3FA1ACFE, 0x3F8FDB18}, {0x3FA1AD00, 0x3F8FDB14},
    {0x3FA3C0FE, 0x3F90C704}, {0x3FA3C100, 0x3F90C700}, {0x3FB38FFE, 0x3F979AD0}, {0x3FB39000, 0x3F979ACC},
    {0x3FC1CDFE, 0x3F9D809C}, {0x3FC1CE00, 0x3F9D8098}, {0x3FE353FE, 0x3FAA94D4}, {0x3FE35400, 0x3FAA94D0},
    {0x3FFFF57E, 0x3FB5013C}, {0x3FFFF580, 0x3FB50138},
};
constexpr Pair kLogarithms[] = {
    {0x3F000000, 0xBF800000}, {0x3F800000, 0x00000000}, {0x3FC00000, 0x3F15C018}, {0x40000000, 0x3F800000},
    {0x40200000, 0x3FA934F0}, {0x40400000, 0x3FCAE00C}, {0x40600000, 0x3FE75768}, {0x40800000, 0x40000000},
    {0x40900000, 0x400AE00C}, {0x42000000, 0x40A00000}, {0x42800000, 0x40C00000}, {0x3F400000, 0xBED48000},
    {0x42F6E9DF, 0x40DE54E2}, {0x47F4D200, 0x41877C0E}, {0x44400009, 0x41195C02}, {0x4440002C, 0x41195C06},
    {0x3CA3D70A, 0xC0B49A80}, {0x3E800000, 0xC0000000}, {0x3F0EA192, 0xBF580800}, {0x3E8EA192, 0xBFEC0400},
    {0x3E0EA192, 0xC0360200}, {0x3F8EA192, 0x3E1FE470}, {0x400EA192, 0x3F93FC8E}, {0x408EA192, 0x4009FE46},
    {0x410EA192, 0x4049FE46}, {0x418EA192, 0x4084FF22}, {0x420EA192, 0x40A4FF22}, {0x428EA192, 0x40C4FF22},
    {0x3E400000, 0xC01A9000}, {0x3EC00000, 0xBFB52000}, {0x40C00000, 0x40257006}, {0x41400000, 0x40657006},
    {0x41C00000, 0x4092B802}, {0x42400000, 0x40B2B802}, {0x42C00000, 0x40D2B802}, {0x47C34F80, 0x4184E082},
    {0x48434F80, 0x418CE082}, {0x7E800000, 0x42FC0000}, {0x7F000000, 0x42FE0000}, {0x7EC00000, 0x42FD2B80},
    {0x7F400000, 0x42FF2B80}, {0x00FFFFFF, 0xC2FA0000}, {0x00812345, 0xC2FBF974}, {0x01012345, 0xC2F9F974},
    {0x01FFFFFF, 0xC2F60000}, {0x1F812345, 0xC27FF2E8}, {0x1FFFFFFF, 0xC27C0000}, {0x2F812345, 0xC1FFE5D0},
    {0x2FFFFFFF, 0xC1F80000}, {0x34012345, 0xC1B7E5D0}, {0x4082F833, 0x40021E18}, {0x4082F433, 0x40021B46},
};
constexpr Sum kSums[] = {
    {{0x3F9B4343, 0x3FB1846E, 0x3FDA3EE6, 0x3FA86ECD}, {0x3FF63AE5, 0x3FDDCE4B, 0x3FEA52FB, 0x3FE97736}, 0x41242110},
    {{0xB12C0E2C, 0x74FA9C94, 0x1CA54258, 0x2EFED155}, {0x0F7027B8, 0x8034B405, 0xB6783494, 0x13100FDA}, 0x93A03A36},
    {{0x3FFC61DC, 0xBFF89168, 0x3FCCF333, 0xBFB2568D}, {0x3F96A6F6, 0x3FD751AD, 0x3FC1E0AC, 0x3F87EC90}, 0xB9968000},
    {{0x3FA39FDD, 0xBFADE9F1, 0x3F895754, 0xBFFAA8D7}, {0xBFAF3F38, 0x3F8C2B11, 0x3F82B407, 0xBF8A380E}, 0xBCE38680},
    {{0x436BC047, 0x3E60F33D, 0x3E0E6B98, 0xBF0ECFC6}, {0x3E17EDDC, 0x3E195F84, 0xC3796A9A, 0xBCF19312}, 0x3EAD04C0},
    {{0x8734BC63, 0x790A85BD, 0x5E1FFE2F, 0x29A7E99C}, {0x5652339A, 0xDD5E6698, 0x7825E624, 0x64D691D7}, 0xFF800000},
    {{0x807F03C5, 0x998202F6, 0xA1F645EB, 0x0901537F}, {0x679D62BD, 0x1C81979D, 0x9015AA23, 0x21B8A257}, 0x80000000},
    {{0x8C27625E, 0x197CDF42, 0x901B74E4, 0xA5906E67}, {0x8ACBF7F8, 0x994988E5, 0x00DB8ADC, 0x8664E2C3}, 0x80000000},
    {{0x43D34AE3, 0xFD86ED86, 0xD68EB7AF, 0x159F17AE}, {0x048305A2, 0x007977ED, 0x1CD67A87, 0xA11E91A8}, 0xB3EF23B6},
    {{0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, {0x3F800000, 0xB33B4F2C, 0xBF800000, 0xB361F657}, 0x80000000},
    {{0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000}, {0x3F800000, 0x3413ED04, 0xBF800000, 0xB450053A}, 0x80000000},
    {{0x3F7C0840, 0x3F7D9B52, 0, 0}, {0x3F80B7C9, 0xBF7CC525, 0, 0}, 0x3C427B80},
    {{0x3F8CF05A, 0x3F7C7048, 0, 0}, {0x3F75C3A5, 0xBF882634, 0, 0}, 0x3C063500},
    {{0x3F8001E3, 0x3F7FFFB7, 0, 0}, {0x3F8001EF, 0xBF80013B, 0, 0}, 0x38AF0000},
    {{0x3F800001, 0x3F800001, 0, 0}, {0x3F800003, 0xBF7FFFFF, 0, 0}, 0x35000000},
    {{0x23000C5E, 0x23000878, 0, 0}, {0x23000C10, 0xA3000531, 0, 0}, 0x00AC6000},
    {{0x42800C5E, 0x42800878, 0, 0}, {0x42800C10, 0xC2800531, 0, 0}, 0x3FAC6000},
    {{0x5F000C5E, 0x5F000878, 0, 0}, {0x5F000C10, 0xDF000531, 0, 0}, 0x78AC6000},
    {{0x5F800C5E, 0x5F800878, 0, 0}, {0x5F800C10, 0xDF800531, 0, 0}, 0x79AC6000},
    {{0x62800C5E, 0x62800878, 0, 0}, {0x62800C10, 0xE2800531, 0, 0}, 0x7F800000},
    {{0x3F800014, 0x3F80000C, 0, 0}, {0x3F7FFFCD, 0xBF80002B, 0, 0}, 0xB6F40000},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xC0BB4F2C, kOne | kSign, 0xC0E1F657}, 0xC14EA2C2},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xC03B4F2C, kOne | kSign, 0xC061F657}, 0xC0CEA2C2},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xBFBB4F2C, kOne | kSign, 0xBFE1F657}, 0xC04EA2C2},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xB43B4F2C, kOne | kSign, 0xB461F657}, 0xB4C00000},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xB3BB4F2C, kOne | kSign, 0xB3E1F657}, 0xB4000000},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xB33B4F2C, kOne | kSign, 0xB361F657}, 0x80000000},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xB2BB4F2C, kOne | kSign, 0xB2E1F657}, 0x00000000},
    {{kOne, kOne, kOne, kOne}, {kOne, 0xB23B4F2C, kOne | kSign, 0xB261F657}, 0x00000000},
    {{0xBF651192, 0x3EE494A2, 0x3B8E0839, 0xBDD6F418}, {0xBF65119F, 0x3EE494AE, 0x3B8E0840, 0}, kOne},
};

void vfpu_exact_sums() {
    for (const Sum& s : kSums)
        CHECK(dot(s.a, s.b) == s.sum && dot(s.b, s.a) == s.sum);
    // One product alone is not what times gives: two bits are cut off first.
    CHECK(dot({0x3F800001, 0, 0, 0}, {0x3FC00000, 0, 0, 0}) == 0x3FC00001 &&
          times(0x3F800001, 0x3FC00000) == 0x3FC00002);
    const std::uint32_t endless[4] = {kInfinity, kOne, kOne, kOne};
    CHECK(dot(endless, {kOne, kOne, kOne, kOne}) == kInfinity);
    CHECK(dot(endless, {kOne | kSign, kOne, kOne, kOne}) == (kInfinity | kSign));
    CHECK(dot(endless, {kOne, kInfinity | kSign, 0, 0}) == kNan);
    CHECK(dot(endless, {1, kOne, kOne, kOne}) == kNan);  // by a denormal, which is nothing
    CHECK(dot({kAny | kSign, 0, 0, 0}, {kOne, 0, 0, 0}) == kNan);
    CHECK(dot({kSign, kSign, kSign, kSign}, {kOne, kOne, kOne, kOne}) == 0);
    // Against the second implementation, half of them with exponents that are near each other.
    std::uint64_t hash = 0xCBF29CE484222325;
    std::uint32_t x = 1;
    const auto next = [&](bool near) {
        x = x * 69069 + 1;
        return near ? (x & 0x83FFFFFF) | 0x3C000000 : x;
    };
    for (int i = 0; i < 20000; i++) {
        std::uint32_t a[4], b[4];
        for (int k = 0; k < 4; k++) {
            a[k] = next(i & 1);
            b[k] = next(i & 1);
        }
        hash = (hash ^ dot(a, b)) * 0x100000001B3;
    }
    CHECK(hash == 0x2204DE5413AF4A46);
}

void vfpu_exact_products() {
    CHECK(times(0x40400000, 0xC0000000) == 0xC0C00000 && over(0x40C00000, 0xC0000000) == 0xC0400000);
    // Below the least normal number is nothing, but what rounds up to it is not.
    CHECK(times(0x00800000, 0x3F7FFFFF) == 0 && times(0x80800000, 0x3F7FFFFF) == kSign);
    CHECK(times(0x00800001, 0x3F7FFFFF) == 0x00800000 && times(0x00800000, kOne) == 0x00800000);
    CHECK(times(0x007FFFFF, 0x40000000) == 0 && times(0x807FFFFF, 0x7F000000) == kSign);  // nor is a denormal anything
    CHECK(over(0x00800000, 0x40000000) == 0 && over(kOne, 0x00000001) == kInfinity);
    CHECK(times(0x7F000000, 0xC0800000) == (kInfinity | kSign) && over(kOne, 0) == kInfinity);
    CHECK(times(kInfinity, kSign) == (kNan | kSign) && over(0, 0) == kNan &&
          over(kInfinity, kInfinity | kSign) == (kNan | kSign));
    CHECK(times(kAny, kOne | kSign) == (kNan | kSign) && times(kAny | kSign, kOne | kSign) == kNan);
    CHECK(plus(kOne, 0x33800000) == kOne && plus(kOne, 0x33800001) == 0x3F800001);
    CHECK(plus(0x00800001, 0x80800000) == 0 && plus(1, 1) == 0 && plus(kSign, kSign) == kSign &&
          plus(kOne, kOne | kSign) == 0);
    CHECK(plus(kInfinity, kInfinity | kSign) == kNan && plus(kAny | kSign, 0) == kNan &&
          plus(kInfinity, kOne) == kInfinity);
}

std::uint64_t check_sum(std::uint32_t (*f)(std::uint32_t)) {
    std::uint64_t hash = 0xCBF29CE484222325;
    std::uint32_t x = 1;
    for (int i = 0; i < 20000; i++) {
        x = x * 69069 + 1;
        for (const std::uint32_t v : {x, (x >> 7) + 0x3E800000})  // any number, and one from 1/4 to 4
            hash = (hash ^ f(v)) * 0x100000001B3;
    }
    return hash;
}

void vfpu_exact_functions() {
    for (const Pair& p : kSines)
        CHECK(sine(p.in) == p.out);
    for (const Pair& p : kRoots)
        CHECK(root(p.in) == p.out);
    for (const Pair& p : kLogarithms)
        CHECK(logarithm(p.in) == p.out);
    CHECK(check_sum(reciprocal) == 0x2AAD4A4C018ADDCD && check_sum(root) == 0xFAF27BA3B24F46A1);
    CHECK(check_sum(reciprocal_root) == 0xB02ACA43DAB90689 && check_sum(power) == 0x142CDF8253943ABD);
    CHECK(check_sum(logarithm) == 0x7C54544BF55CA743 && check_sum(sine) == 0xC6D9842914E744E9);
    CHECK(check_sum(cosine) == 0xADDDF565D3B7C869 && check_sum(arcsine) == 0xF4F805DFD137C6D8);

    CHECK(reciprocal(kOne) == kOne && root(kOne) == kOne && reciprocal_root(kOne) == kOne);
    CHECK(reciprocal(0x7E800000) == 0x00800000 && reciprocal(0x7E800001) == 0 &&
          reciprocal(kInfinity | kSign) == kSign);
    CHECK(reciprocal(kSign) == (kInfinity | kSign) && reciprocal(0x007FFFFF) == kInfinity &&
          reciprocal(kAny | kSign) == (kNan | kSign));
    CHECK(root(kSign) == 0 && root(kOne | kSign) == kNan && root(kInfinity) == kInfinity && root(kAny) == kNan);
    CHECK(reciprocal_root(kSign) == (kInfinity | kSign) && reciprocal_root(kOne | kSign) == (kNan | kSign));
    CHECK(reciprocal_root(kInfinity) == 0 && reciprocal_root(kAny) == kNan);
    CHECK(power(0) == kOne && power(0x41200000) == 0x44800000 && power(0xC2FC0000) == 0 &&
          power(0x43000000) == kInfinity);
    CHECK(power(kAny) == kNan && power(kInfinity | kSign) == 0);
    CHECK(logarithm(0x3F7FFEF6) == 0xB8000000 && logarithm(0x3F7FFEF7) == kSign);  // cut towards nothing below 1
    CHECK(cosine(kOne) == kSign && cosine(0) == kOne && cosine(0x40000000) == (kOne | kSign) &&
          cosine(kAny | kSign) == kNan);
    CHECK(arcsine(kOne) == kOne && arcsine(0xBF800001) == (kNan | kSign) && arcsine(0x3F7FA732) == 0x3F7C7714);
}

void vfpu_exact_random() {
    const auto is = [](const Random& state, const Random& expected) {
        for (int i = 0; i < 8; i++)
            if (state[i] != expected[i])
                return false;
        return true;
    };
    Random r;
    seed(r, 0x3FB33333);
    CHECK(is(r, {0x3F833333, 0x3F833333, 0x3F833333, 0x3F833333, 0x3F833FB3, 0x3F8B3FB3, 0x3F8F3FB3, 0x3F833FB3}));
    CHECK((draw(r) & 0x7FFFFF) == 0x13E89D);
    CHECK(is(r, {0x3F8096D8, 0x3F8084F9, 0x3F803333, 0x3F80CCCC, 0x3F804F4C, 0x3F80637A, 0x3F803FB3, 0x3F80FECC}));
    CHECK((draw(r) & 0x7FFFFF) == 0x74AC2F);
    CHECK(is(r, {0x3F80C2F9, 0x3F801C6B, 0x3F80CCCC, 0x3F80CCCB, 0x3F80FAD5, 0x3F804F52, 0x3F80FECC, 0x3F803D4C}));
    seed(r, 0);
    for (const std::uint32_t v :
         {0x00000001u, 0x00010DCEu, 0x1C5983F7u, 0xC35937CCu, 0x2E130A5Du, 0xE723057Au, 0xE3CC94B3u, 0x63132A58u})
        CHECK(draw(r) == v);
    seed(r, kOne);
    for (int i = 0; i < 4; i++)
        draw(r);
    for (const std::uint32_t v : {0xBD70ECE5u, 0xC0463FBFu, 0x76501414u, 0x16E87BF7u})
        CHECK(draw(r) == v);
    CHECK(is(r, {0x3F802A58, 0x3F805181, 0x3F80000C, 0x3F80001E, 0x3F809293, 0x3F80C8D5, 0x3F800B00, 0x3F80BB80}));
    start(r);
    CHECK(is(r, {0x3F800001, 0x3F800002, 0x3F800004, 0x3F800008, kOne, kOne, kOne, kOne}));
    for (int i = 0; i < 4; i++)
        draw(r);
    CHECK(is(r, {0x3F800A5D, 0x3F80B906, 0x3F800074, 0x3F800118, 0x3F802E13, 0x3F806398, kOne, kOne}));
    CHECK(kept(0xFFFFFFFF) == 0x3F8FFFFF && kept(0) == kOne);
}

}  // namespace

void register_vfpu_exact_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(vfpu_exact_sums);
    T(vfpu_exact_products);
    T(vfpu_exact_functions);
    T(vfpu_exact_random);
#undef T
}
