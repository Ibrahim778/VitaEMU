// The shader processor: its instructions, built word by word. docs/hardware/gpu.md.
#include <cmath>
#include <cstring>
#include <random>
#include <utility>

#include "gpu_world.h"
#include "hw/gpu/chip_floats.h"
#include "hw/gpu/lanes.h"
#include "hw/gpu/usse.h"
#include "random_shaders.h"
#include "test_util.h"

namespace vitaemu {

using namespace gpu_test;

namespace {
TEST(gpu_half_floats) {
    // Every one of them, by itself (never the host's own instructions) and in groups (which may).
    std::vector<std::uint32_t> all(65536);
    std::vector<std::uint32_t> back(65536);
    std::vector<float> values(65536);
    for (std::uint32_t n = 0; n < 65536; n++)
        all[n] = n << 16 | (n ^ 0xFFFF);
    from_halves(all.data(), 1, values.data(), 65536);
    to_halves(values.data(), back.data(), 65536);
    for (std::uint32_t n = 0; n < 65536; n++) {
        const bool nan = (n & 0x7C00) == 0x7C00 && (n & 0x3FF);
        CHECK(bits(from_half(n)) == bits(values[n]));
        CHECK(to_half(values[n]) == back[n]);
        CHECK(nan ? std::isnan(values[n]) : back[n] == n);
    }
    CHECK(from_half(0x3C00) == 1.0f && from_half(0xC000) == -2.0f && from_half(1) == 1.0f / 16777216.0f);
    // Between two of them: the nearest, or the even one; and what is too large or too small.
    std::vector<float> between;
    for (std::uint32_t n = 0; n < 0x7C00; n++) {
        const float a = from_half(n);
        const float b = n == 0x7BFF ? 65536.0f : from_half(n + 1);
        const float middle = (a + b) / 2;
        between.insert(between.end(), {middle, std::nextafter(middle, 0.0f), std::nextafter(middle, 1e9f)});
    }
    between.insert(between.end(), {65519.0f, 65520.0f, 1e9f, 1e-9f, -1e-9f, 0.0f, -0.0f, INFINITY});
    std::vector<std::uint32_t> out(between.size());
    to_halves(between.data(), out.data(), static_cast<unsigned>(between.size()));
    for (std::size_t n = 0; n < between.size(); n++)
        CHECK(to_half(between[n]) == out[n]);
    for (std::uint32_t n = 0; n < 0x7C00; n++)
        CHECK(out[3 * n] == n + (n & 1) && out[3 * n + 1] == n && out[3 * n + 2] == n + 1);
}

// Runs one instruction with the given primary registers for one lane; gives the output registers.
struct Lab {
    World w;
    UsseMachine machine;
    UsseMachine::Uniforms uniforms{};
    void run(std::vector<std::array<std::uint32_t, 2>> instructions, const Words& primary, unsigned lanes = 1) {
        instructions.insert(instructions.begin(), kStart);
        instructions.push_back(kEnd);
        GpuView view = w.view();
        const UsseProgram program = read_usse(view, w.bases, w.shader(instructions), false);
        for (std::size_t n = 0; n < primary.size(); n++)
            machine.primary[n].fill(primary[n]);
        machine.run(program, uniforms, {}, lanes, &view);
    }
    std::uint32_t out(unsigned n) const { return machine.output[n][0]; }
};

TEST(gpu_usse_arithmetic) {
    Lab lab;
    const Words in{bits(1.0f), bits(2.0f), bits(3.0f), bits(4.0f), bits(-5.0f), bits(6.0f), bits(7.0f), bits(8.0f)};
    // o0.xyzw = pa0.xyzw
    lab.run({{0x3800'0521, 0x8F00'0000}}, in);
    CHECK(lab.out(0) == in[0] && lab.out(3) == in[3]);
    // o4.xy = pa0.xy * pa4.xy + pa2.xy (all three in order)
    lab.run({{0x0020'9184 | 0x0000'0001, 2u << 30 | 2u << 28 | 2u << 22 | 0u << 12 | 2u << 6 | 1u}}, in);
    CHECK(lab.out(4) == bits(1.0f * -5.0f + 3.0f) && lab.out(5) == bits(2.0f * 6.0f + 4.0f));
    // o0.xyzw = pa0.xyzw op pa4.xyzw, for add, multiply, minimum, maximum; the first has 3 bits for each channel
    const std::uint32_t high = 0x0800'0000 | 4u << 12 | 15u << 7 | 1u << 2 | 1u;
    const std::uint32_t low = 2u << 30 | 2u << 28 | 1u << 18 | 2u;
    const std::uint32_t w3 = 1u << 21 | 1u << 18;  // the fourth of the first operand is w
    const auto each = [&](std::uint32_t operation, float (*f)(float, float)) {
        lab.run({{high | w3, low | operation << 12}}, in);
        for (unsigned n = 0; n < 4; n++)
            CHECK(lab.out(n) == bits(f(std::bit_cast<float>(in[n]), std::bit_cast<float>(in[4 + n]))));
    };
    each(0, [](float a, float b) { return a * b; });
    each(1, [](float a, float b) { return a + b; });
    each(5, [](float a, float b) { return a < b ? a : b; });
    each(6, [](float a, float b) { return a > b ? a : b; });
    lab.run({{high | w3, low | 7u << 12}}, in);
    CHECK(lab.out(0) == bits(-5.0f + 12.0f + 21.0f + 32.0f) && lab.out(3) == lab.out(0));
    // The same with 16-bit floats, and |a| and -a
    const Words halves{0x4000'3C00, 0x4400'4200, 0x4600'C500, 0x4800'4700};  // 1 2 3 4, -5 6 7 8
    lab.run({{0x1000'0000 | (high & 0x07FF'FFFF) | w3 | 1u << 5, (low & ~2u) | 1u | 1u << 12}}, halves);
    CHECK(lab.out(0) == (0x4400u << 16 | 0xC600) && lab.out(1) == (0x4400u << 16 | 0x4400));
    // o0 = pa0 * pa2 + pa4 of 16-bit floats: a bit for each pair of channels, or for all four
    const auto fused = [&](unsigned mask) {
        for (auto& reg : lab.machine.output)
            reg.fill(0);
        lab.run({op(0x00, {{58, 1},
                           {53, 1},
                           {44, 1},
                           {47, 1},
                           {39, mask},
                           {34, 1},
                           {32, 1},
                           {30, kPrimary},
                           {28, kPrimary},
                           {6, 1},
                           {0, 2}})},
                {0x4000'3C00, 0x4400'4200, 0x4000'4000, 0xBC00'4000, 0x3C00'3800,
                 0x3C00'0000});  // 1 2 3 4, 2 2 2 -1, 0.5 1 0 1
        return std::array{lab.out(0), lab.out(1)};
    };
    CHECK((fused(1) == std::array{0x4500'4100u, 0u}) && (fused(4) == std::array{0u, 0xC200'4600u}));
    CHECK((fused(5) == std::array{0x4500'4100u, 0xC200'4600u}) && fused(15) == fused(5));
    CHECK(throws<GpuUnknown>([&] { fused(3); }) && throws<GpuUnknown>([&] { fused(6); }));
}

TEST(gpu_usse_slopes) {
    Lab lab;
    std::vector<std::array<std::uint32_t, 2>> program{kStart};
    const std::uint32_t high = 0x0800'0000 | 4u << 12 | 1u << 7 | 1u;
    program.push_back({high, 2u << 30 | 2u << 28 | 3u << 12});             // o0.x: how pa0.x changes across
    program.push_back({high, 2u << 30 | 2u << 28 | 4u << 12 | 1u << 22});  // o2.x: and down
    program.push_back(kEnd);
    GpuView view = lab.w.view();
    const UsseProgram decoded = read_usse(view, lab.w.bases, lab.w.shader(program), false);
    for (unsigned n = 0; n < 64; n++) {
        const unsigned across = n % 8 + n / 16 * 8;
        const unsigned down = n % 16 / 8;
        lab.machine.primary[0][n] = bits(static_cast<float>(across) * 3.0f + static_cast<float>(down) * 5.0f);
    }
    lab.machine.run(decoded, lab.uniforms, {}, 64);
    for (unsigned n = 0; n < 64; n++)
        CHECK(lab.machine.output[0][n] == bits(3.0f) && lab.machine.output[2][n] == bits(5.0f));
    // One for all four of a group: across in its upper line, down in its left column
    for (unsigned n = 0; n < 64; n++)
        lab.machine.primary[0][n] = bits(static_cast<float>(n * n));
    lab.machine.run(decoded, lab.uniforms, {}, 64);
    for (unsigned n = 0; n < 64; n++) {
        const auto first = static_cast<float>(n & ~9u);
        CHECK(lab.machine.output[0][n] == bits(2 * first + 1) && lab.machine.output[2][n] == bits(16 * first + 64));
    }
    // The chip's difference, which a PC has as 0x40077342
    lab.machine.primary[0][0] = 0xBF80'003C;
    lab.machine.primary[0][1] = 0x3F8E'E647;
    lab.machine.run(decoded, lab.uniforms, {}, 64);
    CHECK(lab.machine.output[0][0] == 0x4007'7341);
    lab.machine.primary[0][0] = 0;
    lab.machine.primary[0][1] = bits(1.0f);
    // Of vertices, four that follow each other are such a group; what one lacks is no slope
    lab.machine.run(decoded, lab.uniforms, {}, 62, nullptr, false);
    for (unsigned n = 0; n < 62; n++) {
        const auto first = static_cast<float>(n & ~3u);
        CHECK(lab.machine.output[0][n] == bits(2 * first + 1) &&
              lab.machine.output[2][n] == (n < 60 ? bits(4 * first + 4) : 0));
    }
}

TEST(gpu_usse_pack_and_bits) {
    Lab lab;
    // Four 16-bit floats to bytes: held between 0 and 1, to the nearest
    lab.run({{0x40A4'0A3D, 0xA01D'8000}}, {0x3800'3C00, 0x4000'BC00});
    CHECK(lab.out(0) == 0xFF00'80FF);
    // A colour made of an immediate: 0xFF turned left by 24
    lab.run({{0x5001'0609, 2u << 28 | 1u << 14 | 0x7F}}, {});
    CHECK(lab.out(0) == 0xFF00'0000);
    // Its opposite, and with a register
    lab.run({{0x5001'0E01, 2u << 30 | 2u << 28 | 1u << 14 | 0x7F}}, {0x1234'5678});
    CHECK(lab.out(0) == 0x0034'5678);
    // A pack that repeats: i0 = pa0 to pa3, i1 = pa2 to pa5; then o0 to o3 = i1
    lab.run({{0x40C0'1DBC, 0xAF99'8002}, op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 15}, {6, 61}})}, {1, 2, 3, 4, 5, 6});
    for (unsigned n = 0; n < 4; n++)
        CHECK(lab.out(n) == n + 3);
    // An internal register has all four channels, so the second source has none of them. The
    // compiler puts a 0 there: pa0, pa1 = i0 as 16-bit floats, then o0, o1 = the y and w of i2
    lab.run({{0x40C0'1DBC, 0xAF99'8002}, {0x4081'0D7E, 0x2019'BC00}},
            {bits(1.0f), bits(2.0f), bits(-1.0f), bits(0.5f), 0, 0});
    CHECK(lab.machine.primary[0][0] == 0x4000'3C00 && lab.machine.primary[1][0] == 0x3800'BC00);
    lab.run({{0x40C0'1DBC, 0xAFD9'8002}, {0x40C1'0D8D, 0x2003'3E01}},
            {bits(1.0f), bits(2.0f), bits(-1.0f), bits(0.5f), 0, 0});
    CHECK(lab.out(0) == bits(2.0f) && lab.out(1) == bits(0.5f));
}

// A multiply-and-add into an internal register: all four channels, each operand in each of its eight orders.
TEST(gpu_usse_orders_of_four) {
    static constexpr const char* kOrders[3][8] = {{"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzxw", "xyww", "zwxy"},
                                                  {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xyyz", "yyww", "wyzw"},
                                                  {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xzww", "xxyz", "xyzz"}};
    static constexpr std::array<float, 6> kValues{1, 2, 3, 5, 7, 11};
    Lab lab;
    Words in;
    for (const float value : kValues)
        in.push_back(bits(value));
    const auto channel = [](const char* order, unsigned c) { return order[c] == 'w' ? 3u : order[c] - unsigned{'x'}; };
    for (unsigned n = 0; n < 8 * 8 * 8; n++) {
        const unsigned a = n % 8, b = n / 8 % 8, c = n / 64;
        // i0 = pa0 to pa3 and i1 = pa2 to pa5; i2 = i0 * i1 + i0; o0 to o3 = i2
        lab.run({{0x40C0'1DBC, 0xAF99'8002},
                 op(0x00, {{39, 15},
                           {22, 62},
                           {53, a >> 2},
                           {18, a & 3},
                           {12, 60},
                           {44, b >> 2},
                           {20, b & 3},
                           {6, 61},
                           {47, c >> 2},
                           {45, c & 3},
                           {0, 60}}),
                 op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 15}, {6, 62}})},
                in);
        for (unsigned k = 0; k < 4; k++) {
            CHECK(lab.out(k) == bits(kValues[channel(kOrders[0][a], k)] * kValues[2 + channel(kOrders[1][b], k)] +
                                     kValues[channel(kOrders[2][c], k)]));
        }
    }
}

TEST(gpu_usse_blend) {
    // o0 = pa0 * its alpha + o0 * the rest; the alphas add up without that
    Lab lab;
    lab.machine.output[0].fill(0xFF00'80FF);
    lab.run({{0x8080'8ADD, 0x9000'0000}}, {0x80FF'0000});
    const auto over = [](unsigned above, unsigned below) { return (above * 0x80 + below * 0x7F + 127) / 255; };
    CHECK(lab.out(0) == (over(0, 0xFF) | over(0, 0x80) << 8 | over(0xFF, 0) << 16 | 0xFFu << 24));
    // Only some channels: red and blue of pa0
    lab.machine.output[0].fill(0x1111'1111);
    lab.run({{0x90B0'0601 | 10u << 11, 2u << 30 | 2u << 28}}, {0xFFEE'DDCC});
    CHECK(lab.out(0) == 0x11EE'11CC);
}

// Many lanes at once take another way through the code than one: both must give the same bits.
TEST(gpu_usse_lanes_agree) {
    using Bank = UsseOperand::Bank;
    using Of = UsseInstruction::Factor::Of;
    std::mt19937 random(1);
    std::vector<UsseInstruction> all;
    UsseInstruction op{};
    op.target.bank = Bank::Output;
    op.source[0].bank = op.source[1].bank = Bank::Primary;
    op.operation = UsseInstruction::Operation::Blend;
    op.source[1].reg = 1;
    for (unsigned meets = 0; meets < 4; meets++) {
        for (unsigned a = 0; a < 5; a++) {
            for (unsigned b = 0; b < 10; b++) {
                op.colour_meets = static_cast<std::uint8_t>(meets);
                op.alpha_meets = static_cast<std::uint8_t>(3 - meets);
                op.colour = {UsseInstruction::Factor{static_cast<Of>(a), b % 3 == 0},
                             UsseInstruction::Factor{static_cast<Of>(b / 2), b % 2 == 0}};
                op.alpha = {op.colour[1], op.colour[0]};
                op.mask = b == 9 ? 6 : 15;
                all.push_back(op);
            }
        }
    }
    op.operation = UsseInstruction::Operation::Pack;
    op.source[1] = op.source[2] = op.source[0];
    op.source[1].reg = 2;
    op.mask = 15;
    for (const UsseFormat to : {UsseFormat::U8, UsseFormat::S8, UsseFormat::U16, UsseFormat::S16}) {
        for (const bool normalize : {false, true}) {
            op.to = to;
            op.normalize = normalize;
            op.from = UsseFormat::F32;
            all.push_back(op);
        }
    }
    const float odd[] = {0.0f,   -0.0f,    0.5f,      -0.5f, 1.0f,   2.0f,   -3.0f,    1e20f,
                         -1e20f, INFINITY, -INFINITY, NAN,   254.5f, 255.5f, 0.00196f, 127.5f};
    auto many = std::make_unique<UsseMachine>();
    auto one = std::make_unique<UsseMachine>();
    UsseMachine::Uniforms uniforms{};
    for (const UsseInstruction& i : all) {
        const bool floats = i.operation == UsseInstruction::Operation::Pack;
        const auto number = [&](unsigned n) -> std::uint32_t {
            if (floats)
                return bits(n < 16 ? odd[n] : static_cast<float>(random() % 4000) / 1000.0f - 1.5f);
            if (n < 4)
                return n & 1 ? 0xFFFF'FFFF : 0;
            return static_cast<std::uint32_t>(random());
        };
        for (unsigned reg = 0; reg < 4; reg++) {
            for (unsigned n = 0; n < 64; n++)
                many->primary[reg][n] = number(n);
        }
        UsseProgram program;
        program.instructions = {i};
        many->run(program, uniforms, {}, 64);
        for (unsigned n = 0; n < 64; n++) {
            for (unsigned reg = 0; reg < 4; reg++) {
                one->primary[reg][0] = many->primary[reg][n];
                one->output[reg][0] = 0;
            }
            one->run(program, uniforms, {}, 1);
            for (unsigned reg = 0; reg < 2; reg++)
                CHECK(one->output[reg][0] == many->output[reg][n]);
        }
        for (auto& reg : many->output)
            reg.fill(0);
    }
}

// What is looked up before and done for eight lanes at a time gives what the plain way gives, and
// so does a processor without AVX2: random programs, run in all three ways from the same registers.
TEST(gpu_usse_eights_agree) {
    using Operation = UsseInstruction::Operation;
    using Bank = UsseOperand::Bank;
    RandomShaders shaders(7);
    const auto below = [&](unsigned n) { return shaders.below(n); };
    auto quick = std::make_unique<UsseMachine>();
    auto plain = std::make_unique<UsseMachine>();
    auto bare = std::make_unique<UsseMachine>();
    UsseMachine::Uniforms uniforms{};
    unsigned done = 0;
    unsigned taken = 0;
    std::array<unsigned, 64> of{};  // how many of each operation had a quick way
    for (unsigned round = 0; round < 6000; round++) {
        const bool halves = below(2) != 0;
        for (unsigned reg = 0; reg < 12; reg++) {
            uniforms[reg] = shaders.number(halves);
            for (unsigned n = 0; n < 64; n++) {
                bare->temporary[reg][n] = quick->temporary[reg][n] = plain->temporary[reg][n] = shaders.number(halves);
                bare->primary[reg][n] = quick->primary[reg][n] = plain->primary[reg][n] = shaders.number(halves);
                bare->output[reg][n] = quick->output[reg][n] = plain->output[reg][n] = shaders.number(halves);
            }
        }
        UsseProgram program;
        const unsigned count = 1 + below(5);
        for (unsigned k = 0; k < count; k++) {
            program.instructions.push_back(
                shaders.instruction(halves, k && program.instructions[k - 1].with_next, k + 1 < count));
        }
        // What comes after a pair's first is one that computes, and only what computes is a pair's.
        for (unsigned k = 1; k < count; k++) {
            if (program.instructions[k - 1].with_next && !RandomShaders::computes(program.instructions[k]))
                program.instructions[k - 1].with_next = false;
        }
        if (below(4) == 0) {  // some of the lanes only
            UsseInstruction i{};
            i.operation = Operation::Test;
            i.source[0].bank = Bank::Primary;
            i.sign = 1;
            program.instructions.insert(program.instructions.begin(), i);
            program.splits = true;
            for (std::size_t k = 1; k < program.instructions.size(); k++)
                program.instructions[k].when = 0;
        }
        RandomShaders::finish(program);
        const unsigned lanes = below(3) ? 16 * (1 + below(4)) : 1 + below(64);
        plain->run(program, uniforms, {}, lanes);
        allow_eights(false);
        UsseMachine::prepare(program);
        CHECK(program.eights.empty());
        bare->run(program, uniforms, {}, lanes);
        allow_eights(true);
        UsseMachine::prepare(program);
        done += static_cast<unsigned>(program.instructions.size());
        for (std::size_t k = 0; k < program.eights.size(); k++) {
            if (program.eights[k].kernel) {
                taken++;
                of[static_cast<unsigned>(program.instructions[k].operation)]++;
            }
        }
        quick->run(program, uniforms, {}, lanes);
        for (const UsseMachine* const other : {quick.get(), bare.get()}) {
            for (unsigned reg = 0; reg < 12; reg++) {
                CHECK(std::equal(plain->temporary[reg].begin(), plain->temporary[reg].begin() + lanes,
                                 other->temporary[reg].begin()) &&
                      std::equal(plain->primary[reg].begin(), plain->primary[reg].begin() + lanes,
                                 other->primary[reg].begin()) &&
                      std::equal(plain->output[reg].begin(), plain->output[reg].begin() + lanes,
                                 other->output[reg].begin()));
            }
            for (unsigned n = 0; n < lanes; n++) {
                CHECK(plain->killed(n) == other->killed(n));
                float depths[2] = {};
                CHECK(plain->replaced(n, depths[0]) == other->replaced(n, depths[1]) &&
                      bits(depths[0]) == bits(depths[1]));
            }
        }
    }
    CHECK(done > 15000);
    if (eights()) {
        CHECK(taken > 10000);
        for (const Operation o : {Operation::Mad,
                                  Operation::Mul,
                                  Operation::Add,
                                  Operation::Fraction,
                                  Operation::Min,
                                  Operation::Max,
                                  Operation::Dot,
                                  Operation::Move,
                                  Operation::Reciprocal,
                                  Operation::ReciprocalRoot,
                                  Operation::Log2,
                                  Operation::Exp2,
                                  Operation::Pack,
                                  Operation::Blend,
                                  Operation::And,
                                  Operation::Or,
                                  Operation::Xor,
                                  Operation::ShiftLeft,
                                  Operation::RotateLeft,
                                  Operation::ShiftRight,
                                  Operation::ShiftRightSigned,
                                  Operation::Test,
                                  Operation::CompareMask,
                                  Operation::Choose,
                                  Operation::Select,
                                  Operation::Kill,
                                  Operation::Depth,
                                  Operation::Mad32,
                                  Operation::Mad16,
                                  Operation::MadShort,
                                  Operation::MadFour})
            CHECK(of[static_cast<unsigned>(o)] > 100);
    }
}

// Zeros, denormals, infinities and what is not a number, as a dev kit's shader processor has them.
TEST(gpu_usse_special_values) {
    using Operation = UsseInstruction::Operation;
    using Bank = UsseOperand::Bank;
    auto machine = std::make_unique<UsseMachine>();
    UsseMachine::Uniforms uniforms{};
    const auto result = [&](Operation operation, std::uint32_t a, std::uint32_t b, bool half) {
        UsseProgram program;
        UsseInstruction i{};
        i.operation = operation;
        i.from = UsseFormat::F32;
        i.to = half ? UsseFormat::F16 : UsseFormat::F32;
        i.mask = 1;
        i.single = operation >= Operation::Reciprocal && operation <= Operation::Exp2;
        i.target.bank = Bank::Output;
        i.source[0].bank = i.source[1].bank = i.source[2].bank = Bank::Primary;
        i.source[1].reg = 1;
        i.source[2].reg = 2;
        if (operation == Operation::Dot)  // a * b + b * a
        {
            i.channels = 2;
            i.source[0].swizzle = i.source[1].swizzle = {0, 1, 2, 3};
        }
        program.instructions = {i};
        machine->primary[0].fill(a);
        machine->primary[1].fill(b);
        machine->primary[2].fill(a);
        std::uint32_t given[2];
        for (const bool quick : {false, true}) {
            if (quick)
                UsseMachine::prepare(program);
            machine->output[0].fill(0);
            machine->run(program, uniforms, {}, 8);
            given[quick] = machine->output[0][0];
        }
        CHECK(given[0] == given[1]);
        return given[0];
    };
    struct One {
        std::uint32_t in, reciprocal, root, log2, exp2, fraction;
    };
    constexpr std::uint32_t kNone = 0x7FFF'FFFF;
    constexpr std::uint32_t kMost = 0x7F80'0000;
    constexpr std::uint32_t kLeast = 0xFF80'0000;
    constexpr std::uint32_t kOne = 0x3F80'0000;
    for (const One& t :
         {One{0, kMost, kMost, kLeast, kOne, 0}, One{0x8000'0000, kLeast, kLeast, kLeast, kOne, 0},
          One{1, kMost, kMost, kLeast, kOne, 0}, One{0x8000'0001, kLeast, kLeast, kLeast, kOne, 0},
          One{0x007F'FFFF, kMost, kMost, kLeast, kOne, 0}, One{0x807F'FFFF, kLeast, kLeast, kLeast, kOne, 0},
          One{0x8080'0000, 0xFE80'0000, kNone, kNone, kOne, kOne},
          One{0xBF80'0000, 0xBF80'0000, kNone, kNone, 0x3F00'0000, 0},
          One{0xFF7F'FFFF, 0x8000'0000, kNone, kNone, 0, 0}, One{kMost, 0, 0, kMost, kMost, kNone},
          One{kLeast, 0x8000'0000, kNone, kNone, 0, kNone}, One{0x7FC0'0000, kNone, kNone, kNone, kNone, kNone},
          One{0xFF81'2345, kNone, kNone, kNone, kNone, kNone}}) {
        CHECK(result(Operation::Reciprocal, t.in, 0, false) == t.reciprocal &&
              result(Operation::ReciprocalRoot, t.in, 0, false) == t.root);
        CHECK(result(Operation::Log2, t.in, 0, false) == t.log2 && result(Operation::Exp2, t.in, 0, false) == t.exp2);
        CHECK(result(Operation::Fraction, t.in, t.in, false) == t.fraction &&
              result(Operation::Move, t.in, 0, false) == t.in);
    }
    // What a dev kit gives for these, in all of which a PC's last bits are others
    CHECK(result(Operation::Mul, 0x3F80'2110, 0x4060'6A71, false) == 0x4060'A469 &&
          result(Operation::Add, 0x3F80'003C, 0x3F8E'E647, false) == 0x4007'7341);
    CHECK(result(Operation::Mad, 0x3F80'020E, 0x3F93'26D4, false) == 0x4009'959F &&
          result(Operation::Dot, 0x3F80'2110, 0x4060'6A71, false) == 0x40E0'A469);
    CHECK(result(Operation::Reciprocal, 0x3F80'067D, 0, false) == 0x3F7F'F306 &&
          result(Operation::ReciprocalRoot, 0x3F80'003C, 0, false) == 0x3F7F'FFC3);
    CHECK(result(Operation::Log2, 0x3F80'003C, 0, false) == 0x3732'0000 &&
          result(Operation::Exp2, 0x3F80'003C, 0, false) == 0x4000'0029);
    CHECK(result(Operation::Reciprocal, 0x7F7F'FFFF, 0, false) == 0 &&
          result(Operation::Exp2, 0x477F'E000, 0, false) == kMost);
    CHECK(result(Operation::Mul, 0x3F7F'FFFF, 0x0080'0000, false) == 0 &&
          result(Operation::Mul, 0x3F7F'FFFF, 0x8080'0000, false) == 0x8000'0000);
    CHECK(result(Operation::Mul, 0, kMost, false) == kNone && result(Operation::Add, kMost, kLeast, false) == kNone);
    CHECK(result(Operation::Add, 0x007F'FFFF, 0x007F'FFFF, false) == 0 &&
          result(Operation::Mad, 0x0080'0000, 0x3F7F'FFFF, false) == 0x0080'0000);
    // The smaller and the larger: 0 is above -0, a number goes before what is none, and the second of two such stays as
    // it is
    struct Two {
        std::uint32_t a, b, least, most;
    };
    for (const Two& t :
         {Two{0x8000'0000, 0, 0x8000'0000, 0}, Two{0, 0x8000'0000, 0x8000'0000, 0}, Two{0x807F'FFFF, 1, 0x8000'0000, 0},
          Two{0x007F'FFFF, 0x8000'0001, 0x8000'0000, 0}, Two{0x007F'FFFF, kOne, 0, kOne},
          Two{0x7FC0'0000, 0x807F'FFFF, 0x8000'0000, 0x8000'0000}, Two{kOne, 0x7FC1'2345, kOne, kOne},
          Two{0xFF81'2345, kLeast, kLeast, kLeast}, Two{0x7F81'2345, 0x7FC0'0000, 0x7FC0'0000, 0x7FC0'0000},
          Two{0x7FFF'FFFF, 0x7FC1'2345, 0x7FC1'2345, 0x7FC1'2345}, Two{kMost, kLeast, kLeast, kMost},
          Two{0x3F80'0001, kOne, kOne, 0x3F80'0001}})
        CHECK(result(Operation::Min, t.a, t.b, false) == t.least && result(Operation::Max, t.a, t.b, false) == t.most);
    // As 16-bit floats: the nearest, the largest one for all that is larger, and one pattern with its sign for what is
    // no number
    constexpr std::uint32_t kHalves[][2] = {{0, 0},
                                            {0x8000'0000, 0x8000},
                                            {0x007F'FFFF, 0},
                                            {0x3380'0000, 1},
                                            {0x3300'0000, 0},
                                            {0x387F'C000, 0x3FF},
                                            {0x3F7F'FFFF, 0x3C00},
                                            {0x477F'E000, 0x7BFF},
                                            {0x477F'EFFF, 0x7BFF},
                                            {0x477F'F000, 0x7C00},
                                            {0x477F'FFFF, 0x7C00},
                                            {0x4780'0000, 0x7BFF},
                                            {0x7F7F'FFFF, 0x7BFF},
                                            {0xFF7F'FFFF, 0xFBFF},
                                            {kMost, 0x7C00},
                                            {kLeast, 0xFC00},
                                            {0x7FC0'0000, 0x7FFF},
                                            {0xFFC0'0000, 0xFFFF},
                                            {0x7F81'2345, 0x7FFF},
                                            {0xFF81'2345, 0xFFFF}};
    for (const auto& [value, half] : kHalves)
        CHECK(result(Operation::Move, value, 0, true) == half);
    CHECK(result(Operation::Reciprocal, 0x0080'0000, 0, true) == 0x7BFF &&
          result(Operation::Reciprocal, 1, 0, true) == 0x7C00 &&
          result(Operation::ReciprocalRoot, 0xBF80'0000, 0, true) == 0x7FFF);
}

// A move of 16-bit floats keeps the bits of what is not a number, which any arithmetic makes one of its own.
TEST(gpu_usse_moved_halves) {
    Lab lab;
    GpuView view = lab.w.view();
    UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader({kStart, {0x3880'0421, 0x8500'0000}, kEnd}),
                                    false);  // mov.f16 o0, pa0
    for (const bool quick : {false, true}) {
        if (quick)
            UsseMachine::prepare(program);
        for (const std::uint32_t both : {0xFE00'7E00u, 0x7FFF'7E12u, 0xFFFF'7C00u, 0x8001'0001u, 0xFBFF'7BFFu}) {
            lab.machine.primary[0].fill(both);
            lab.machine.run(program, lab.uniforms, {}, 8, &view);
            CHECK(lab.out(0) == both);
        }
    }
}

// The numbers of the core and of the pipe, with which programs find memory of their own: there is one of each here
TEST(gpu_usse_which_core) {
    Lab lab;
    GpuView view = lab.w.view();
    // sa17 = the low half of sa16 * the core's number + the pipe's
    const UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader({{0xA883'0086, 0x5224'36D1}, kEnd}), true);
    lab.uniforms[16] = 0x1234;
    lab.uniforms[17] = ~0u;
    lab.machine.run(program, lab.uniforms, {}, 1, &view, false);
    CHECK(program.asks_where && lab.uniforms[17] == 0);
    lab.uniforms[UsseMachine::kCore] = 2;
    lab.uniforms[UsseMachine::kPipe] = 3;
    lab.machine.run(program, lab.uniforms, {}, 1, &view, false);
    CHECK(lab.uniforms[17] == 2 * 0x1234 + 3);
}

// The two index registers: a number for each lane, that the number of another register is counted from
TEST(gpu_usse_index_registers) {
    // Which of them get pa(from), 1 the lower and 2 the higher; and o(to) = the bank's register `at` past one of them
    const auto set = [](unsigned which, unsigned from) {
        return op(0x0A, {{35, 1}, {51, 1}, {32, 2}, {21, which}, {30, kPrimary}, {7, from}, {48, 1}, {28, kImmediate}});
    };
    const auto get = [](unsigned to, unsigned bank, unsigned at, bool higher) {
        return op(0x0A, {{35, 1},
                         {32, 1},
                         {21, to},
                         {49, 1},
                         {30, higher ? 3 : 0},
                         {7, bank << 5 | at},
                         {48, 1},
                         {28, kImmediate}});
    };
    for (const bool quick : {false, true}) {
        Lab lab;
        GpuView view = lab.w.view();
        const auto run = [&](std::vector<std::array<std::uint32_t, 2>> steps) {
            steps.insert(steps.begin(), kStart);
            steps.push_back(kEnd);
            UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader(steps), false);
            if (quick)
                UsseMachine::prepare(program);
            for (unsigned n = 0; n < 16; n++) {
                lab.machine.primary[0][n] = n % 4;
                lab.machine.primary[1][n] = 8 - n % 3;
                for (unsigned r = 2; r < 32; r++)
                    lab.machine.primary[r][n] = r << 8 | n;
            }
            for (unsigned r = 0; r < 64; r++)
                lab.uniforms[r] = 0x1'0000 + r;
            lab.machine.run(program, lab.uniforms, {}, 16, &view);
        };
        run({set(1, 0), set(2, 1), get(0, kSecondary, 5, false), get(1, kPrimary, 12, true),
             get(2, kPrimary, 31, false)});
        for (unsigned n = 0; n < 16; n++) {
            CHECK(lab.machine.output[0][n] == 0x1'0005 + n % 4 && lab.machine.output[1][n] == ((20 - n % 3) << 8 | n));
            CHECK(lab.machine.output[2][n] == (n % 4 ? lab.machine.primary[31 + n % 4][n] : 31u << 8 | n));
        }
        // Both at once, and as the place of a result
        run({set(3, 0), get(4, kSecondary, 0, true),
             op(0x0A,
                {{35, 1}, {32, 3}, {21, kPrimary << 5 | 20}, {30, kPrimary}, {7, 9}, {48, 1}, {28, kImmediate}})});
        for (unsigned n = 0; n < 16; n++) {
            CHECK(lab.machine.output[4][n] == 0x1'0000 + n % 4);
            for (unsigned r = 20; r < 24; r++)
                CHECK(lab.machine.primary[r][n] == ((r == 20 + n % 4 ? 9 : r) << 8 | n));
        }
        // What is past the last register is none
        const std::vector<std::array<std::uint32_t, 2>> beyond{set(1, 2), get(0, kSecondary, 0, false)};
        CHECK(throws<GpuUnknown>([&] { run(beyond); }));
        // Unless a lane asks for it that does not matter
        UsseMachine::Register counts{};
        counts[1] = ~0u;
        lab.machine.primary[2].fill(500);
        lab.machine.primary[2][1] = 7;
        const UsseProgram program =
            read_usse(view, lab.w.bases, lab.w.shader({kStart, beyond[0], beyond[1], kEnd}), false);
        lab.machine.run(program, lab.uniforms, {}, 8, &view, true, &counts);
        CHECK(lab.machine.output[0][1] == 0x1'0007 && lab.machine.output[0][0] == 0);
    }
    // The number that tells for which of a pixel's samples it runs: whoever runs it says that
    Lab lab;
    GpuView view = lab.w.view();
    const UsseProgram program = read_usse(
        view, lab.w.bases,
        lab.w.shader(
            {kStart, op(0x0A, {{35, 1}, {32, 1}, {49, 1}, {30, 1}, {7, 84}, {48, 1}, {28, kImmediate}}), kEnd}),
        false);
    lab.uniforms[UsseMachine::kSample] = 4;
    lab.machine.run(program, lab.uniforms, {}, 1, &view);
    CHECK(program.asks_sample && !program.asks_where && lab.out(0) == 4);
}

// Whatever works with floats counts pairs of registers from an index register, whole numbers count single ones
TEST(gpu_usse_index_of_floats) {
    Lab lab;
    GpuView view = lab.w.view();
    constexpr unsigned kLanes = 16;
    const auto number = [](unsigned r) { return bits(static_cast<float>(r) + 0.5f); };
    const auto run = [&](std::vector<std::array<std::uint32_t, 2>> steps) {
        steps.insert(steps.begin(), kStart);
        steps.push_back(kEnd);
        for (unsigned n = 0; n < kLanes; n++) {
            lab.machine.primary[0][n] = 0x7000'0000 | n % 4;  // the upper half does not count
            lab.machine.primary[1][n] = 0x10000 - n % 3;      // 0, -1, -2
            lab.machine.primary[2][n] = bits(static_cast<float>(n % 5));
            lab.machine.primary[3][n] = bits(0.0f);
            for (unsigned r = 4; r < 64; r++)
                lab.machine.primary[r][n] = bits(static_cast<float>(100 * r + n));
        }
        for (unsigned r = 0; r < 128; r++)
            lab.uniforms[r] = number(r);
        for (auto& reg : lab.machine.output)
            reg.fill(0);
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader(steps), false), lab.uniforms, {}, kLanes, &view);
    };
    const auto all = [&](auto&& right) {
        for (unsigned n = 0; n < kLanes; n++) {
            if (!right(n))
                return false;
        }
        return true;
    };
    const auto out = [&](unsigned r, unsigned n) { return lab.machine.output[r][n]; };
    const auto pa = [](unsigned r, unsigned n) { return static_cast<float>(100 * r + n); };
    // The lower or the higher one = pa(from), by three kinds of instructions
    const auto low = op(0x0A, {{35, 1}, {51, 1}, {32, 2}, {21, 1}, {30, kPrimary}, {7, 0}, {48, 1}, {28, kImmediate}});
    const auto high = op(0x14, {{51, 1},
                                {32, 2},
                                {21, 2},
                                {34, 1},
                                {14, 1},
                                {49, 1},
                                {30, kImmediate},
                                {7, 1},
                                {48, 1},
                                {28, kImmediate}});  // pa1 * 1 + 0
    const auto packed = op(0x08, {{51, 1},
                                  {32, 2},
                                  {21, 1},
                                  {34, 3},
                                  {38, 3},
                                  {41, 6},
                                  {30, kPrimary},
                                  {8, 1},
                                  {28, kPrimary},
                                  {1, 1}});  // of pa2.xx
    // o0.xy = sa[low * 2 + 10].xy + pa4.xy, and the same with sa[high * 2 + 10]
    const auto add = [](unsigned to, unsigned bank, unsigned number) {
        return op(0x01, {{39, 3},
                         {32, 1},
                         {22, to / 2},
                         {18, 1},
                         {49, 1},
                         {30, bank},
                         {6, number},
                         {12, 1},
                         {44, 4},
                         {28, kPrimary},
                         {0, 2}});
    };
    run({low, high, add(0, 0, 3 << 4 | 5), add(2, 3, 3 << 4 | 5)});
    CHECK(all([&](unsigned n) {
        const unsigned at = 10 + 2 * (n % 4);
        const unsigned back = 10 - 2 * (n % 3);
        return out(0, n) == bits(static_cast<float>(at) + 0.5f + pa(4, n)) &&
               out(1, n) == bits(static_cast<float>(at) + 1.5f + pa(5, n)) &&
               out(2, n) == bits(static_cast<float>(back) + 0.5f + pa(4, n)) &&
               out(3, n) == bits(static_cast<float>(back) + 1.5f + pa(5, n));
    }));
    // Moves that repeat, of primary registers: o0 to o3 = pa[low * 2 + 8] to [... + 11]
    run({packed, op(0x07, {{44, 1}, {40, 5}, {35, 4}, {49, 1}, {30, 0}, {6, 2 << 4 | 4}, {24, 3}, {32, 1}})});
    CHECK(all([&](unsigned n) {
        return out(0, n) == bits(pa(8 + 2 * (n % 5), n)) && out(3, n) == bits(pa(11 + 2 * (n % 5), n));
    }));
    // The first multiply-and-add, one function of one value, and bytes, which count single registers
    run({low,
         op(0x00, {{39, 1},
                   {32, 1},
                   {34, 1},
                   {12, 2},
                   {49, 1},
                   {30, 0},
                   {6, 3 << 4 | 1},
                   {28, kPrimary},
                   {0, 3}}),  // o0.x = pa4.x * sa[... + 2].x + pa6.x
         op(0x06, {{32, 1}, {21, 2}, {0, 1}, {49, 1}, {30, 0}, {7, 3 << 5 | 6}}),  // o4.x = 1 / sa[... + 12].x
         op(0x08, {{32, 1},
                   {21, 6},
                   {34, 1},
                   {38, 6},
                   {41, 0},
                   {49, 1},
                   {30, 0},
                   {7, 3 << 5 | 7},
                   {0, 2}})});  // o6.x = the third byte of sa[low + 7]
    CHECK(all([&](unsigned n) {
        const unsigned i = n % 4;
        return out(0, n) == bits(pa(4, n) * (static_cast<float>(2 + 2 * i) + 0.5f) + pa(6, n)) &&
               std::fabs(std::bit_cast<float>(out(4, n)) * (static_cast<float>(12 + 2 * i) + 0.5f) - 1.0f) < 1e-6f &&
               out(6, n) == bits(static_cast<float>(number(7 + i) >> 16 & 255));
    }));
    // A test of a float. Only where it holds the next is done, and there it puts its result
    run({low,
         op(0x09, {{47, 1},
                   {42, 1},
                   {40, 2},
                   {39, 1},
                   {49, 1},
                   {30, 0},
                   {7, 3 << 5},
                   {28, kPrimary},
                   {0, 1},
                   {14, 14}}),  // p0 = sa[low * 2].x < pa2.x
         op(0x07,
            {{56, 1}, {40, 5}, {35, 4}, {32, 3}, {18, 1 << 4 | 3}, {30, kPrimary}, {6, 4}, {24, 3}})});  // o[low * 2 +
                                                                                                         // 6].xy =
                                                                                                         // pa8.xy
    CHECK(all([&](unsigned n) {
        for (unsigned r = 0; r < 20; r++) {
            const unsigned at = 6 + 2 * (n % 4);
            const bool there = 2 * (n % 4) < n % 5 && (r == at || r == at + 1);
            if (out(r, n) != (there ? bits(pa(8 + r - at, n)) : 0))
                return false;
        }
        return true;
    }));
    // As the place of one of a pair: i0 = i0 + i1, o[low * 2 + 4].xy = sa0.xy
    run({low, op(0x05, {{38, 4},
                        {34, 4},
                        {48, 4},
                        {44, 4},
                        {42, 0},
                        {32, 3},
                        {30, kSecondary},
                        {28, 0},
                        {21, 1 << 5 | 2},
                        {18, 5},
                        {16, 2},
                        {7, 7},
                        {12, 1}})});
    CHECK(all([&](unsigned n) {
        return out(4 + 2 * (n % 4), n) == number(0) && out(5 + 2 * (n % 4), n) == number(1) && out(0, n) == 0;
    }));
    // Which texture is read cannot depend on the lane, and no index register takes a float
    CHECK(
        throws<GpuUnknown>([&] { run({low, op(0x1C, {{49, 1}, {30, 0}, {46, 3}, {42, 1}, {39, 1}, {7, 3 << 5}})}); }));
    CHECK(throws<GpuUnknown>(
        [&] { run({op(0x07, {{40, 5}, {35, 4}, {51, 1}, {32, 2}, {18, 1}, {30, kPrimary}, {24, 3}})}); }));
}

// A test can keep what it has worked out as well; and bits, functions and stores repeat with steps of their own
TEST(gpu_usse_kept_and_stepped) {
    for (const bool quick : {false, true}) {
        Lab lab;
        GpuView view = lab.w.view();
        const auto run = [&](std::vector<std::array<std::uint32_t, 2>> steps, const Words& in) {
            steps.insert(steps.begin(), kStart);
            steps.push_back(kEnd);
            UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader(steps), false);
            if (!quick) {
                program.eights.clear();
                program.steps.clear();
                program.direct = false;
            }
            for (std::size_t r = 0; r < in.size(); r++)
                lab.machine.primary[r].fill(in[r]);
            for (auto& reg : lab.machine.output)
                reg.fill(0xAAAA'AAAA);
            lab.machine.run(program, lab.uniforms, {}, 8, &view);
        };
        const auto tested = [](unsigned what, bool wide, unsigned to) {  // p0 = (pa0 what pa2) < 0, and o(to) = that
            return op(0x09, {{47, wide ? 1 : 0},
                             {42, 1},
                             {40, 2},
                             {39, 1},
                             {32, 1},
                             {21, to / 2},
                             {30, kPrimary},
                             {28, kPrimary},
                             {20, 1},
                             {14, what},
                             {0, 1}});
        };
        const auto shows = op(
            0x0A,
            {{56, 1}, {35, 1}, {32, 1}, {21, 8}, {30, kPrimary}, {7, 4}, {48, 1}, {28, kImmediate}});  // p0: o8 = pa4
        const Words in{bits(-3.0f), 0, bits(2.0f), 0, 55, 66, 77, 88, 99};
        const std::pair<unsigned, float> each[] = {{2, -1.0f}, {9, -3.0f}, {10, 2.0f}, {13, -6.0f}, {14, -5.0f}};
        for (const auto& [what, result] : each) {
            run({tested(what, true, 0), shows}, in);
            CHECK(lab.out(0) == bits(result) && lab.out(1) == 0xAAAA'AAAA &&
                  lab.out(8) == (result < 0 ? 55 : 0xAAAA'AAAA));
        }
        run({tested(13, false, 0), shows}, {0x4000'C200, 0, 0x4400'4000, 0, 55});  // -3 * 2 of 16-bit floats
        CHECK((lab.out(0) & 0xFFFF) == 0xC600 && lab.out(8) == 55);
        // The same of a whole number's bits: p0 = (pa0 >> 24) is not 0, and o3 = that
        const auto top = op(0x09, {{40, 2},
                                   {39, 1},
                                   {32, 1},
                                   {21, 3},
                                   {30, kPrimary},
                                   {48, 1},
                                   {28, kImmediate},
                                   {20, 1},
                                   {18, 3},
                                   {14, 4},
                                   {0, 24}});
        for (const std::uint32_t of : {0x8512'3456u, 0x0012'3456u}) {
            run({top, shows}, {of, 0, 0, 0, 55});
            CHECK(lab.out(3) == of >> 24 && lab.out(2) == 0xAAAA'AAAA && lab.out(4) == 0xAAAA'AAAA &&
                  lab.out(8) == (of >> 24 ? 55 : 0xAAAA'AAAA));
        }
        // It writes one of its own operands, and is itself only done where the predicate says so that it sets
        run({op(0x07, {{40, 5}, {35, 4}, {30, kPrimary}, {24, 3}}),
             op(0x09, {{47, 1}, {42, 1}, {40, 2}, {39, 1}, {30, 0}, {28, kPrimary}, {20, 1}, {14, 13}, {0, 1}}),
             op(0x09,
                {{56, 1}, {47, 1}, {42, 2}, {40, 2}, {39, 1}, {30, 0}, {28, kPrimary}, {20, 1}, {14, 13}, {0, 0}}),
             op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 3}}), shows},
            in);  // r0 = -3, * 2 < 0, * -3 > 0
        CHECK(lab.out(0) == bits(18.0f) && lab.out(8) == 55);
        // o0, o2, o4 = pa6, pa5, pa4 | 0; then by lists: o0, o3, o1 = pa5, pa4, pa7
        const auto thrice = [](unsigned from) {
            return op(0x0A, {{44, 2}, {35, 1}, {32, 1}, {30, kPrimary}, {7, from}, {48, 1}, {28, kImmediate}});
        };
        run({{0xFA10'0000, 0x0201'FF01}, thrice(6)}, in);
        CHECK(lab.out(0) == 77 && lab.out(2) == 66 && lab.out(4) == 55 && lab.out(1) == 0xAAAA'AAAA);
        run({{0xFA10'000A, 0x1C01'3101}, thrice(4)}, in);
        CHECK(lab.out(0) == 66 && lab.out(3) == 55 && lab.out(1) == 88);
        // o0.x = 1 / pa2.x and o2.x = 1 / pa2.x; without steps the second is of pa4
        const auto twice = op(0x06, {{44, 1}, {32, 1}, {30, kPrimary}, {7, 1}, {0, 1}});
        run({{0xFA10'0000, 0x0101'0001},
             twice,
             {0xFA10'0000, 0x0101'0101},
             op(0x06, {{44, 1}, {32, 1}, {21, 2}, {30, kPrimary}, {7, 1}, {0, 1}})},
            {0, 0, bits(2.0f), 0, bits(4.0f)});
        CHECK(lab.out(0) == bits(0.5f) && lab.out(2) == bits(0.5f) && lab.out(4) == bits(0.5f) &&
              lab.out(6) == bits(0.25f));
        // Three words to local memory: one base, places and values one after the other; and read again
        lab.uniforms[8] = 0x1000;
        for (unsigned n = 0; n < 3; n++)
            lab.uniforms[10 + n] = 0x0100'0000 | 4 * n;
        std::vector<std::array<std::uint32_t, 2>> local{
            {0xFA10'0000, 0x0100'0101},
            {0xF0A4'2404 | 0x1'0000, 3u << 30 | 2u << 28 | 8u << 14 | 10u << 7 | 4u},
            {0xFA10'0000, 0x0101'0101}};
        local[1][0] &= ~0x1'0000u;
        for (unsigned n = 0; n < 3; n++) {
            local.push_back({0xE8A5'0404, 3u << 30 | 2u << 28 | n << 21 | 8u << 14 | (10 + n) << 7});
            local.push_back(op(0x0A, {{35, 1}, {32, 1}, {21, n}, {7, n}, {48, 1}, {28, kImmediate}}));
        }
        run(local, in);
        CHECK(lab.out(0) == 55 && lab.out(1) == 66 && lab.out(2) == 77);
        // Registers further on for the second and third operand of a choice: o0 = pa0 ? pa(1 + 4) : pa(2 + 6)
        const auto choice = op(0x07, {{46, 2},
                                      {40, 2},
                                      {39, 1},
                                      {35, 4},
                                      {32, 1},
                                      {24, 15},
                                      {34, 1},
                                      {30, kPrimary},
                                      {6, 1},
                                      {28, kPrimary},
                                      {0, 2}});
        for (const std::uint32_t first : {0u, 1u}) {
            run({{0xFB10'0000, 4u << 12 | 6},
                 choice,
                 {0xFB10'0000, 0},
                 op(0x0A, {{35, 1}, {32, 1}, {21, 1}, {30, kPrimary}, {7, 6}, {48, 1}, {28, kImmediate}})},
                {first, 11, 22, 33, 44, 55, 66, 77, 88});
            CHECK((lab.out(0) == 55 || lab.out(0) == 88) && lab.out(1) == 66);
        }
        // So have tests of whole numbers and what works on bits, whose first operand is the second of a choice:
        // o0 = pa(1 + 4) | pa(2 + 6)
        for (const auto& [high, low] :
             {op(0x0A, {{35, 1}, {32, 1}, {21, 0}, {30, kPrimary}, {7, 1}, {28, kPrimary}, {0, 2}}),
              op(0x0A, {{35, 1}, {32, 1}, {21, 0}, {30, kPrimary}, {7, 5}, {28, kPrimary}, {0, 8}})}) {
            const bool moved = (low & 0x7F) == 2;
            run({{0xFB14'0000, moved ? 4u << 12 | 6 : 0u}, {high, low}}, {0, 11, 22, 33, 44, 0x50, 66, 77, 0x0F});
            CHECK(lab.out(0) == 0x5F);
        }
        // o0 = pa1 * pa(1 + 4) + pa(2 + 6), of 32 bits: the first of the three stays where it is
        for (const bool moved : {false, true}) {
            run({{0xFB10'0000, moved ? 4u << 12 | 6 : 0u},
                 op(0x1A, {{54, 1},
                           {44, 0},
                           {35, 0},
                           {34, 1},
                           {32, 1},
                           {21, 0},
                           {30, kPrimary},
                           {28, kPrimary},
                           {14, 1},
                           {7, moved ? 1 : 5},
                           {0, moved ? 2 : 8}})},
                {0, 11, 22, 33, 44, 0x50, 66, 77, 0x0F});
            CHECK(lab.out(0) == 11 * 0x50 + 0x0F);
        }
        // p0 = pa(1 + 4) < sa(2 + 6), of numbers with a sign; o0 = pa0, or pa1 where that is so
        for (const std::uint32_t it : {7u, 8u, 9u}) {
            const auto first = [](std::uint32_t predicate, std::uint32_t from) {
                return op(0x07, {{56, predicate}, {40, 5}, {35, 4}, {32, 1}, {24, 1}, {30, kPrimary}, {6, from}});
            };
            std::array<std::uint32_t, 2> found{};
            for (const bool moved : {false, true}) {
                lab.uniforms[8] = 8;
                run({{0xFB10'0000, moved ? 4u << 12 | 6 : 0u},
                     {0x4888'0681, 0xB007'8000 | (moved ? 1u << 7 | 2 : 5u << 7 | 8)},
                     {0xFB10'0000, 0},
                     first(0, 0),
                     first(1, 1)},
                    {100, 101, 102, 103, 104, it});
                found[moved] = lab.out(0);
            }
            lab.uniforms[8] = 0;
            CHECK(found[0] == found[1] && found[0] == (it < 8 ? 102u : 100u));
        }
        CHECK(throws<GpuUnknown>([&] { run({{0xFB10'0000, 4u << 12}, thrice(4)}, in); }));
        // What has no such operand does not mind, and a list of steps can wait for what repeats
        run({{0xFB10'0000, 6},
             {0xFA10'0002, 0x0101'5401},
             op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 3}, {30, kPrimary}, {6, 2}})},
            in);
        CHECK(lab.out(0) == 55 && lab.out(1) == 66);
        CHECK(throws<GpuUnknown>([&] {
            run({{0xFA10'0002, 0x0101'5501}, op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 3}, {30, kPrimary}, {6, 2}})},
                in);
        }));
    }
}

#if VITAEMU_EIGHTS
// Of eight numbers each: `which` is the operation, as in the test below.
VITAEMU_AVX2 __m256 eight_of(char which, const __m256 (&v)[8], unsigned pairs) {
    namespace eights = chip::eights;
    switch (which) {
    case '*': return eights::product(v[0], v[4]);
    case '+': return eights::sum(v[0], v[4]);
    case '.': return eights::sum_of_products(v, v + 4, pairs);
    case '1': return eights::reciprocal(v[0]);
    case 'r': return eights::reciprocal_root(v[0]);
    case 'l': return eights::log2(v[0]);
    default: return eights::exp2(v[0]);
    }
}
#endif

// Sums, products and functions of 32-bit floats: hashes of what a dev kit's shaders gave for the same
// numbers, by programs of our own, for one number at a time and for eight. Of the products and sums
// that is every fourth of 65,536 answers to each of five sets of numbers.
VITAEMU_AVX2 void eight_floats(char which, const float* const in[8], unsigned pairs, float* out, std::size_t count) {
#if VITAEMU_EIGHTS
    for (std::size_t n = 0; n < count; n += 8) {
        __m256 v[8]{};
        for (unsigned k = 0; k < 8; k++) {
            if (in[k])
                v[k] = _mm256_loadu_ps(in[k] + n);
        }
        _mm256_storeu_ps(out + n, eight_of(which, v, pairs));
    }
    _mm256_zeroupper();
#endif
}

TEST(gpu_shader_floats) {
    constexpr std::uint32_t kOdd[32] = {
        0,           0x8000'0000, 1,           0x8000'0001, 0x007F'FFFF, 0x807F'FFFF, 0x0080'0000, 0x8080'0000,
        0x3F80'0000, 0xBF80'0000, 0x3F80'0001, 0x3F7F'FFFF, 0x4000'0000, 0x4040'0000, 0x3DCC'CCCD, 0x3380'0000,
        0x387F'C000, 0x3300'0000, 0x477F'E000, 0x4780'0000, 0x7F7F'FFFF, 0xFF7F'FFFF, 0x7F80'0000, 0xFF80'0000,
        0x7FC0'0000, 0xFFC0'0000, 0x7FC1'2345, 0x7F81'2345, 0xFF81'2345, 0x7FFF'FFFF, 0xFFFF'FFFF, 0x4B80'0001};
    constexpr unsigned kCount = 65536 / 4;
    using Numbers = std::vector<float>;
    std::vector<std::array<Numbers, 8>> sets(5);
    std::uint32_t seed = 4711;
    const auto next = [&] {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        return seed ^= seed << 5;
    };
    for (unsigned set = 0; set < 5; set++) {
        for (Numbers& numbers : sets[set]) {
            for (unsigned n = 0; n < 65536; n++) {
                const std::uint32_t v = next();
                const std::uint32_t spread = std::array{0u, 2u, 6u, 14u, 3u}[set];
                const std::uint32_t is = set ? (set == 4 ? 0 : v & 0x8000'0000) |
                                                   (127 - spread + next() % (2 * spread + 1)) << 23 | (v & 0x7F'FFFF)
                                             : kOdd[v >> 8 & 31];
                if (n % 4 == 0)
                    numbers.push_back(std::bit_cast<float>(is));
            }
        }
    }

    const auto one = [](char which, const float* a, const float* b, unsigned pairs) {
        switch (which) {
        case '*': return chip::product(*a, *b);
        case '+': return chip::sum(*a, *b);
        case '.': return chip::sum_of_products(a, b, pairs);
        case '1': return chip::reciprocal(*a);
        case 'r': return chip::reciprocal_root(*a);
        case 'l': return chip::log2(*a);
        default: return chip::exp2(*a);
        }
    };
    const auto run = [&](bool eight, char which, const float* const in[8], unsigned pairs, std::size_t count) {
        Numbers out(count);
        if (eight) {
            const FlushDenormals flush;
            eight_floats(which, in, pairs, out.data(), count);
        } else {
            for (std::size_t n = 0; n < count; n++) {
                float v[8]{};
                for (unsigned k = 0; k < 8; k++)
                    v[k] = in[k] ? in[k][n] : 0.0f;
                out[n] = one(which, v, v + 4, pairs);
            }
        }
        return out;
    };
    const auto hash = [](std::uint64_t& all, const Numbers& numbers) {
        for (const float v : numbers)
            all = (all ^ bits(v)) * 0x100'0000'01B3;
    };
    constexpr std::uint64_t kEmpty = 0xCBF2'9CE4'8422'2325;
    allow_eights(true);
    for (const bool eight : {false, true}) {
        if (eight && !eights())
            break;
        // The numbers of a set are a to h.
        const auto of_all = [&](char which, std::array<int, 8> places, unsigned pairs = 0) {
            std::uint64_t all = kEmpty;
            for (auto& set : sets) {
                Numbers sizes = set[0];
                for (float& v : sizes)
                    v = std::bit_cast<float>(bits(v) & 0x7FFF'FFFF);
                // Where the numbers of a place are: none below 0, their sizes at 8.
                const auto numbers_at = [&](int place) -> const float* {
                    if (place < 0)
                        return nullptr;
                    return place == 8 ? sizes.data() : set[static_cast<std::size_t>(place)].data();
                };
                const float* in[8]{};
                for (unsigned k = 0; k < 8; k++)
                    in[k] = numbers_at(places[k]);
                hash(all, run(eight, which, in, pairs, kCount));
            }
            return all;
        };
        CHECK(of_all('*', {0, -1, -1, -1, 1, -1, -1, -1}) == 0x1556'6B36'17BF'7F56);
        CHECK(of_all('+', {0, -1, -1, -1, 1, -1, -1, -1}) == 0xC502'BAE4'7AD0'8B00);
        CHECK(of_all('.', {0, 2, -1, -1, 1, 3, -1, -1}, 3) == 0x083C'04EB'76AF'CD11);  // a * b + c * d + 0 * 0
        CHECK(of_all('.', {0, 1, -1, -1, 2, 3, -1, -1}, 3) == 0x6C72'BE78'26BA'2C31);
        CHECK(of_all('.', {0, 1, 2, -1, 3, 4, 5, -1}, 3) == 0xD9FC'F329'061F'5C4E);
        CHECK(of_all('.', {0, 1, 2, 3, 4, 5, 6, 7}, 4) == 0xC075'FFD9'1467'E33B);
        CHECK(of_all('1', {0, -1, -1, -1, -1, -1, -1, -1}) == 0xCF68'1033'9F17'CDDC);
        CHECK(of_all('r', {8, -1, -1, -1, -1, -1, -1, -1}) == 0x6F74'692F'45CD'F940);
        CHECK(of_all('l', {8, -1, -1, -1, -1, -1, -1, -1}) == 0x0885'A343'CF47'FB59);
        CHECK(of_all('e', {1, -1, -1, -1, -1, -1, -1, -1}) == 0x495D'A0F7'44F8'1771);
        // A product and a third number are a sum of the product
        std::uint64_t all = kEmpty;
        for (auto& set : sets) {
            const float* const factors[8] = {set[0].data(), nullptr, nullptr, nullptr, set[1].data()};
            const Numbers products = run(eight, '*', factors, 0, kCount);
            const float* const summands[8] = {products.data(), nullptr, nullptr, nullptr, set[2].data()};
            hash(all, run(eight, '+', summands, 0, kCount));
        }
        CHECK(all == 0x6485'8CDE'A154'8BF0);

        // The functions at places side by side: every 16th that a float has from 1 to 2, or to 4,
        // and every 16th of 1,048,576 steps from a start
        const auto places = [&](char which, std::uint64_t& sum_of_all, std::size_t count, auto&& place) {
            Numbers in(count);
            for (std::size_t n = 0; n < count; n++)
                in[n] = place(n);
            const float* const from[8] = {in.data()};
            hash(sum_of_all, run(eight, which, from, 0, count));
        };
        std::uint64_t reciprocals = kEmpty;
        std::uint64_t roots = kEmpty;
        std::uint64_t logarithms = kEmpty;
        std::uint64_t powers = kEmpty;
        const auto dense = [](std::size_t n) {
            return std::bit_cast<float>(0x3F80'0000 + 16 * static_cast<std::uint32_t>(n));
        };
        places('1', reciprocals, 1u << 19, dense);
        places('r', roots, 1u << 20, dense);
        const auto steps = [&](char which, std::uint64_t& to, float start, float step) {
            places(which, to, 65536, [&](std::size_t n) { return start + step * static_cast<float>(16 * n); });
        };
        for (const auto& [start, step] :
             {std::pair{1.0f, 0x1p-20f}, {0.5f, 0x1p-21f}, {4.0f, 0x1p-18f}, {1.3125f, 0x1p-23f}, {0.9375f, 0x1p-24f}})
            steps('l', logarithms, start, step);
        for (const auto& [start, step] : {std::pair{0.0f, 0x1p-20f},
                                          {-1.0f, 0x1p-20f},
                                          {5.0f, 0x1p-20f},
                                          {0.5f, 0x1p-24f},
                                          {0.0f, 0x1p-30f},
                                          {-160.0f, 0x1p-11f}})
            steps('e', powers, start, step);
        CHECK(reciprocals == 0xB3B6'48E3'E788'C1FF);
        CHECK(roots == 0x437D'6E09'0BB7'BFAE);
        CHECK(logarithms == 0x506F'94D1'9B58'D2DB);
        CHECK(powers == 0x2A4B'E726'1849'1AC4);
    }
    // Eight at a time give what one gives, of anything at all
    if (eights()) {
        std::mt19937 random(11);
        const auto any = [&] {
            return std::bit_cast<float>(random() % 8 ? static_cast<std::uint32_t>(random()) : kOdd[random() % 32]);
        };
        const auto near = [&] {
            return std::bit_cast<float>((static_cast<std::uint32_t>(random()) & 0x807F'FFFF) |
                                        (120 + static_cast<std::uint32_t>(random() % 16)) << 23);
        };
        std::array<Numbers, 8> in;
        const float* from[8];
        for (unsigned k = 0; k < 8; k++) {
            for (unsigned n = 0; n < 65536; n++)
                in[k].push_back(n % 16 < 8 ? any() : near());
            from[k] = in[k].data();
        }
        for (const char which : {'*', '+', '.', '1', 'r', 'l', 'e'}) {
            for (const unsigned pairs : {2u, 3u, 4u}) {
                const Numbers a = run(false, which, from, pairs, 65536);
                const Numbers b = run(true, which, from, pairs, 65536);
                CHECK(std::memcmp(a.data(), b.data(), a.size() * 4) == 0);
            }
        }
    }
}

// The logarithm and the power of 2: close to what 64 bits give, exact where that is a whole number.
TEST(gpu_usse_powers) {
    const auto near = [](float got, double wanted) {
        const auto right = static_cast<float>(wanted);
        if (got == right)
            return true;
        const float step = std::max(std::abs(std::nextafter(right, INFINITY) - right), 0x1p-149f);
        return std::abs(static_cast<double>(got) - wanted) <= 3.0 * step;
    };
    std::mt19937 random(5);
    for (unsigned n = 0; n < 200000; n++) {
        const auto any = std::bit_cast<float>(static_cast<std::uint32_t>(random()) & 0x7FFF'FFFF);
        const float one = 0.5f + static_cast<float>(random() % 1000001) / 1000000.0f;
        for (const float v : {any, one}) {
            if (std::isfinite(v) && v > 0)
                CHECK(near(log2_of(v), std::log2(static_cast<double>(v))));
        }
        const float power = static_cast<float>(static_cast<int>(random() % 2800001) - 1500000) / 10000.0f;
        CHECK(near(exp2_of(power), std::exp2(static_cast<double>(power))) || power >= 128.0f);
        CHECK(power < 128.0f || exp2_of(power) == INFINITY);
    }
    for (int n = -149; n < 128; n++) {
        CHECK(log2_of(std::ldexp(1.0f, n)) == static_cast<float>(n) &&
              exp2_of(static_cast<float>(n)) == std::ldexp(1.0f, n));
    }
    CHECK(log2_of(0.0f) == -INFINITY && log2_of(-0.0f) == -INFINITY && log2_of(INFINITY) == INFINITY &&
          std::isnan(log2_of(-1.0f)) && std::isnan(log2_of(NAN)));
    CHECK(exp2_of(INFINITY) == INFINITY && exp2_of(-INFINITY) == 0.0f && exp2_of(-1e30f) == 0.0f &&
          exp2_of(1e30f) == INFINITY && std::isnan(exp2_of(NAN)));
}

// What is the same for all pixels is worked out before: the output registers are what the whole
// program gives, wherever they are said to be, and what they are said not to need is not needed.
TEST(gpu_usse_settled) {
    if (!eights())
        return;
    using Operation = UsseInstruction::Operation;
    using Bank = UsseOperand::Bank;
    std::mt19937 random(11);
    const auto below = [&](unsigned n) { return static_cast<unsigned>(random() % n); };
    constexpr Operation kSome[] = {Operation::Move, Operation::Move,  Operation::Mad, Operation::Mul,
                                   Operation::Or,   Operation::Or,    Operation::And, Operation::RotateLeft,
                                   Operation::Pack, Operation::Blend, Operation::Dot, Operation::Reciprocal};
    auto machine = std::make_unique<UsseMachine>();
    auto plain = std::make_unique<UsseMachine>();
    UsseMachine::Uniforms uniforms{};
    unsigned same = 0;
    unsigned untouched = 0;
    unsigned elsewhere = 0;
    unsigned unneeded = 0;
    unsigned shorter = 0;
    for (unsigned round = 0; round < 6000; round++) {
        UsseProgram program;
        const unsigned count = 1 + below(6);
        const unsigned fixed = below(4);
        for (unsigned k = 0; k < count; k++) {
            UsseInstruction i{};
            i.operation = kSome[below(12)];
            const bool words =
                i.operation == Operation::Or || i.operation == Operation::And || i.operation == Operation::RotateLeft;
            i.from = below(2) ? UsseFormat::F32 : UsseFormat::F16;
            if (i.operation == Operation::Pack) {
                i.to = UsseFormat::U8;
            } else {
                i.to = below(2) ? UsseFormat::F32 : UsseFormat::F16;
            }
            const unsigned whole = i.to == UsseFormat::F32 ? 1 : 15;
            i.mask = static_cast<std::uint8_t>(below(2) ? 1 + below(15) : whole);
            i.normalize = true;
            i.single = i.operation == Operation::Reciprocal;
            i.channels = 2;
            i.repeat = static_cast<std::uint8_t>(words ? 1 + below(2) : 1);
            for (UsseOperand& o : i.source) {
                constexpr Bank kBanks[] = {Bank::Immediate, Bank::Secondary, Bank::Temporary,
                                           Bank::Output,    Bank::Primary,   Bank::Internal};
                o.bank = kBanks[below(3) ? below(6) : below(fixed + 1)];
                o.reg = static_cast<std::uint8_t>(below(3));
                o.value = below(3) ? random() : 0;
                if (below(2)) {
                    o.swizzle = {static_cast<std::uint8_t>(below(4)), static_cast<std::uint8_t>(below(4)),
                                 static_cast<std::uint8_t>(below(4)), static_cast<std::uint8_t>(below(4))};
                }
            }
            i.source[1].swizzle = i.source[0].swizzle;
            if (words && below(2)) {
                i.source[1] = i.source[0];
                i.source[1].bank = Bank::Immediate;
                i.source[1].value = 0;
            }
            constexpr Bank kTargets[] = {Bank::Output, Bank::Temporary, Bank::Output, Bank::Primary, Bank::Internal};
            i.target.bank = kTargets[below(i.operation == Operation::Pack || i.operation == Operation::Blend ? 4 : 5)];
            i.target.reg = static_cast<std::uint8_t>(below(3));
            using Of = UsseInstruction::Factor::Of;
            for (auto* const side : {&i.colour, &i.alpha}) {
                for (auto& f : *side)
                    f = {static_cast<Of>(below(5)), below(2) != 0};
            }
            program.instructions.push_back(i);
        }
        program.temporaries = 8;
        for (std::uint32_t& u : uniforms)
            u = below(2) ? bits(static_cast<float>(below(100)) / 50.0f) : random();
        UsseMachine::prepare(program);
        CHECK(program.direct && program.steps.size() == count);
        UsseProgram settled = program;
        machine->settle(settled, uniforms);
        for (unsigned reg = 0; reg < 8; reg++) {
            for (unsigned n = 0; n < 64; n++) {
                machine->primary[reg][n] = plain->primary[reg][n] = random();
                machine->output[reg][n] = plain->output[reg][n] = random();
            }
        }
        for (unsigned o = 0; o < 2; o++) {  // so that whoever needs it after all is found out
            if (const auto& r = settled.results[o]; !r.needs_there && !r.untouched) {
                machine->output[o].fill(0xDEAD'0000 + o);
                unneeded++;
            }
        }
        program.eights.clear();
        program.direct = false;
        const unsigned lanes = 16 * (1 + below(4));
        plain->run(program, uniforms, {}, lanes);
        machine->run(settled, uniforms, {}, lanes);
        for (unsigned o = 0; o < 2; o++) {
            const auto& r = settled.results[o];
            const std::uint32_t* const got = machine->result(settled, o);
            for (unsigned n = 0; n < lanes; n++)
                CHECK((r.same ? r.value : got[n]) == plain->output[o][n]);
            same += r.same;
            untouched += r.untouched;
            elsewhere += !r.same && got != machine->output[o].data();
        }
        shorter += settled.steps.size() < count;
    }
    CHECK(same > 300 && untouched > 300 && elsewhere > 100 && unneeded > 1000 && shorter > 1000);
}

// Each of these once with AVX2, if there is, and once without it.
TEST(gpu_lanes) {
    std::mt19937 random(3);
    const auto some = [&] { return static_cast<float>(random() % 20000) / 100.0f - 100.0f; };
    const auto unit = [&] { return static_cast<float>(random() % 1400) / 1000.0f - 0.2f; };
    const auto any = [&] {
        return random() % 16
                   ? unit()
                   : std::bit_cast<float>(static_cast<std::uint32_t>(random() % 2 ? random() : 0x7F80'0000 | random()));
    };
    unsigned narrow = 0;
    std::uint64_t both[2]{};
    for (const bool allowed : {true, false}) {
        random.seed(3);
        std::uint64_t& products = both[allowed];
        for (unsigned round = 0; round < 200; round++) {
            allow_eights(allowed);
            CHECK(allowed || !eights());
            // Values between the corners, with 15 bits after the first; what is no number has all of them
            const double none = std::numeric_limits<double>::quiet_NaN();
            const TilePlane value{round % 9 ? some() : -none, some() / 64.0, round % 13 ? some() / 64.0 : 0.0};
            const auto shorter = [](double v) {
                int up = 0;
                const double part = std::frexp(v, &up);
                return v != v ? 0x7FFF'FF00
                              : bits(static_cast<float>(std::ldexp(std::trunc(std::ldexp(part, 16)), up - 16)));
            };
            float x[64];
            float y[64];
            float w[64];
            float out[64];
            float over[64];
            for (unsigned n = 0; n < 64; n++) {
                x[n] = static_cast<float>(random() % 512) / 16;
                y[n] = static_cast<float>(random() % 512) / 16;
            }
            for (const unsigned lanes : {64u, 24u, 13u}) {
                interpolate(value, x, y, out, lanes);
                for (unsigned n = 0; n < lanes; n++)
                    CHECK(bits(out[n]) == shorter(value.start + value.across * x[n] + value.down * y[n]));
            }
            // Over another one: nearly right, and exactly by a power of two. Where that is 0, has no
            // end or is no number, or the outcome is, as it is with floats.
            const auto shortened = [&](float v) { return std::bit_cast<float>(shorter(v)); };
            for (unsigned n = 0; n < 64; n++) {
                const auto odd = [&] {
                    return std::array{0.0f,
                                      -0.0f,
                                      INFINITY,
                                      -INFINITY,
                                      std::bit_cast<float>(0x7FFF'FF00u),
                                      shortened(3e38f),
                                      shortened(2e-38f)}[random() % 7];
                };
                const auto divisor = [&]() -> float {
                    if (random() % 8)
                        return shortened(some());
                    if (random() % 4)
                        return std::ldexp(random() % 2 ? 1.0f : -1.0f, static_cast<int>(random() % 9) - 4);
                    return odd();
                };
                w[n] = divisor();
                out[n] = random() % 16 ? shortened(some()) : odd();
            }
            for (const unsigned lanes : {64u, 24u, 8u, 5u}) {
                Divisors by{};
                find_divisors(w, by, lanes);
                std::copy_n(out, 64, over);
                divide(over, by, lanes);
                for (unsigned n = 0; n < 64; n++) {
                    const float plain = out[n] * (1.0f / w[n]);
                    const float size = std::abs(plain);
                    int power = 0;
                    if (n >= lanes) {
                        CHECK(bits(over[n]) == bits(out[n]));
                    } else if (std::abs(std::frexp(w[n], &power)) == 0.5f || !(size > 1e-37f && size < INFINITY)) {
                        CHECK(bits(over[n]) == shorter(plain) || size < 1e-37f);
                    } else {
                        CHECK((bits(over[n]) & 0xFF) == 0 && std::abs(over[n] / plain - 1) < 1e-4f);
                    }
                    products = (products ^ (n < lanes ? bits(over[n]) : 0)) * 0x100'0000'01B3;
                }
            }
            const unsigned pixel = random() % 4096;
            middles(pixel, out);
            for (unsigned n = 0; n < 8; n++)
                CHECK(out[n] == static_cast<float>(pixel + n) + 0.5f);
            // Numbers of the size that a triangle across the guard band has
            std::int64_t start[3];
            std::int64_t across[3];
            for (unsigned n = 0; n < 3; n++) {
                across[n] = (static_cast<std::int64_t>(random() % 2'000'001) - 1'000'000) * (round % 2 ? 1 : 4096);
                start[n] = round % 4 == 3 ? 0 : -across[n] * static_cast<std::int64_t>(random() % 40);
            }
            const std::uint32_t inside = inside_sides(start, across);
            Sides sides{{start[0], start[1], start[2]},
                        {across[0], across[1], across[2]},
                        {across[1] / 3, across[2] / 5, -across[0]},
                        false};
            const auto side = [&](unsigned k, unsigned x_at, unsigned y_at) {
                return sides.start[k] + sides.across[k] * x_at + sides.down[k] * y_at;
            };
            sides.narrow = true;
            for (unsigned k = 0; k < 3; k++) {
                for (const unsigned x_at : {0u, 31u}) {
                    for (const unsigned y_at : {0u, 31u})
                        sides.narrow &= std::abs(side(k, x_at, y_at)) < 1 << 30;
                }
            }
            narrow += sides.narrow;
            const std::uint32_t columns = round % 3 ? ~0u >> (random() % 32) << (random() % 32) : ~0u;
            const unsigned first = random() % 32;
            const unsigned last = first + random() % (32 - first);
            std::uint32_t lines[32];
            inside_lines(sides, first, last, columns, lines);
            for (unsigned y_at = first; y_at <= last; y_at++) {
                for (unsigned x_at = 0; x_at < 32; x_at++) {
                    if (columns >> x_at & 1) {
                        CHECK((lines[y_at] >> x_at & 1) ==
                              (side(0, x_at, y_at) >= 0 && side(1, x_at, y_at) >= 0 && side(2, x_at, y_at) >= 0 ? 1u
                                                                                                                : 0u));
                    }
                }
            }
            for (unsigned n = 0; n < 32; n++) {
                CHECK((inside >> n & 1) ==
                      (start[0] + across[0] * n >= 0 && start[1] + across[1] * n >= 0 && start[2] + across[2] * n >= 0
                           ? 1u
                           : 0u));
            }

            // Values as 16-bit floats and as bytes
            float four[4][64];
            for (auto& channel : four) {
                for (float& v : channel)
                    v = any();
            }
            std::uint32_t words[64];
            for (const unsigned lanes : {64u, 16u, 5u}) {
                // What is not a number always has the same bits, without a sign
                four[0][round % 5] = -std::numeric_limits<float>::quiet_NaN();
                four[1][(round + 2) % 5] = std::numeric_limits<float>::quiet_NaN();
                as_halves(four[0], four[1], words, lanes);
                const auto half = [](float v) { return v == v ? to_half(v) : 0x7FFF; };
                for (unsigned n = 0; n < lanes; n++)
                    CHECK(words[n] == (half(four[0][n]) | half(four[1][n]) << 16));
                as_halves(four[2], nullptr, words, lanes);
                for (unsigned n = 0; n < lanes; n++)
                    CHECK(words[n] == half(four[2][n]));
                const unsigned count = 1 + round % 4;
                const float* from[4] = {};
                std::copy_n(std::initializer_list<const float*>{four[0], four[1], four[2], four[3]}.begin(), count,
                            from);
                as_bytes(from, words, lanes);
                for (unsigned n = 0; n < lanes; n++) {
                    for (unsigned c = 0; c < 4; c++) {
                        const float v = four[c][n];
                        const auto byte = [&]() -> unsigned {
                            if (c >= count || !(v > 0.0f))
                                return 0;
                            if (v >= 1.0f)
                                return 255;
                            // NOLINTNEXTLINE(bugprone-incorrect-roundings): std::lround differs just below a half
                            return static_cast<unsigned>(v * 255.0f + 0.5f);
                        };
                        CHECK((words[n] >> (8 * c) & 255) == byte());
                    }
                }
            }

            // The depth of a row
            DepthRow row{{unit(), some() / 5000.0f, some() / 5000.0f},
                         static_cast<float>(random() % 16) / 16,
                         static_cast<float>(random() % 512) / 16,
                         static_cast<std::uint32_t>(round % 8),
                         round % 16 > 7};
            if (round % 11 == 0)
                row.plane.across = row.plane.down = 0;
            if (round % 23 == 0)
                row.plane.start = none;
            float kept[32];
            float was[32];
            for (unsigned n = 0; n < 32; n++) {  // cut off to a float
                const double exact =
                    row.plane.start + row.plane.down * row.y + row.plane.across * (static_cast<float>(n) + row.x);
                const float z = row.depth_at(n);
                CHECK(exact != exact ? z != z
                                     : std::abs(z) <= std::abs(exact) &&
                                           std::abs(std::nextafter(z, exact < 0 ? -9.0f : 9.0f)) > std::abs(exact));
            }
            const auto depth_at = [&](unsigned n) { return row.depth_at(n); };
            for (unsigned n = 0; n < 32; n++)
                was[n] = kept[n] = random() % 3 ? unit() : std::max(depth_at(n), 0.0f);
            const std::uint32_t bits_of = random() % 5 ? random() : ~0u;
            const std::uint32_t passed = test_depth(row, bits_of, kept);
            for (unsigned n = 0; n < 32; n++) {
                const float z = std::max(depth_at(n), 0.0f);
                const bool passes =
                    (bits_of >> n & 1) && ((row.compare & 1 && z < was[n]) || (row.compare & 2 && z == was[n]) ||
                                           (row.compare & 4 && z > was[n]));
                CHECK((passed >> n & 1) == (passes ? 1u : 0u) &&
                      bits(kept[n]) == bits(passes && !row.stays ? z : was[n]));
            }
            std::uint32_t to[8];
            std::uint32_t from[8];
            for (unsigned n = 0; n < 8; n++) {
                to[n] = n;
                from[n] = 100 + n;
            }
            place_eight(to, from, round & 255);
            for (unsigned n = 0; n < 8; n++)
                CHECK(to[n] == (round >> n & 1 ? 100 + n : n));

            // Rows of 32 pixels: one colour for some, where two differ, and the mean of four
            std::uint32_t rows[4][32];
            std::uint32_t mixed[32];
            for (unsigned n = 0; n < 32; n++) {
                rows[0][n] = random();
                rows[2][n] = random();
                rows[3][n] = random();
                rows[1][n] = bits_of >> n & 1 ? rows[0][n] : rows[0][n] ^ 1u << (random() % 32);
            }
            CHECK(unlike(rows[0], rows[1]) == ~bits_of);
            std::copy_n(rows[0], 32, mixed);
            mean_of_bytes(mixed, rows[1], rows[2], rows[3]);
            for (unsigned n = 0; n < 32; n++) {
                for (unsigned at = 0; at < 32; at += 8) {
                    unsigned sum = 0;
                    for (const auto& row_of : rows)
                        sum += row_of[n] >> at & 255;
                    CHECK((mixed[n] >> at & 255) == sum / 4);
                }
            }
            place_colour(rows[2], 0x1234'5678, bits_of);
            for (unsigned n = 0; n < 32; n++)
                CHECK((bits_of >> n & 1) == 0 || rows[2][n] == 0x1234'5678);
            place_colour(rows[3], 7, 0);
            CHECK(rows[3][0] != 7 && rows[3][31] != 7);
        }
    }
    allow_eights(true);
    CHECK(both[0] == both[1]);
    CHECK(narrow > 50 && narrow < 350);
}

TEST(gpu_usse_functions) {
    Lab lab;
    // o0.x of pa0.x, pa1: 1/v, 1/root, the logarithm and the power, of 2
    const auto of = [&](std::uint64_t which, std::uint64_t modifier, std::uint64_t channel, float a, float b) {
        lab.run({op(0x06, {{41, which}, {37, modifier}, {35, channel}, {32, 1}, {30, kPrimary}, {0, 1}})},
                {bits(a), bits(b)});
        return std::bit_cast<float>(lab.out(0));
    };
    CHECK(of(0, 0, 0, 4.0f, 9.0f) == 0.25f && of(1, 0, 0, 4.0f, 9.0f) == 0.5f && of(3, 0, 0, 4.0f, 9.0f) == 16.0f);
    CHECK(of(3, 0, 1, 4.0f, 3.0f) == 8.0f && of(3, 1, 0, 2.0f, 0.0f) == 0.25f && of(3, 0, 0, 0.0f, 0.0f) == 1.0f);
    CHECK(bits(of(2, 0, 0, 4.0f, 9.0f)) == 0x4000'0001 && bits(of(2, 2, 0, -8.0f, 0.0f)) == 0x4040'0001 &&
          of(2, 0, 0, 1.0f, 0.0f) == 0.0f);  // the chip's logarithms of 4 and 8 are a step off
    // The same value for two halves
    lab.run({op(0x06, {{53, 1}, {32, 1}, {30, kPrimary}, {0, 3}})}, {bits(4.0f)});
    CHECK(lab.out(0) == 0x3400'3400);

    // o0.xy = a test of pa0.xy ? pa2.xy : pa4.xy, each channel for itself
    const auto choose = [&](std::uint64_t two, std::uint64_t one, float a, float b) {
        lab.run({op(0x07, {{54, two},
                           {46, 1},
                           {40, 5},
                           {39, one},
                           {35, 4},
                           {34, 1},
                           {32, 1},
                           {30, kPrimary},
                           {28, kPrimary},
                           {24, 3},
                           {6, 1},
                           {0, 2}})},
                {bits(a), bits(b), 1, 2, 3, 4});
        return lab.out(0) * 10 + lab.out(1);
    };
    CHECK(choose(0, 0, 0.0f, 1.0f) == 14 && choose(0, 1, 0.0f, 1.0f) == 32);  // zero, not zero
    CHECK(choose(1, 0, -1.0f, 0.0f) == 14 && choose(1, 1, 0.0f, 1.0f) == 14 &&
          choose(1, 1, -1.0f, -0.0f) == 12);  // below, not above
    CHECK(choose(1, 0, 1.0f, -2.0f) == 32);
}

TEST(gpu_usse_repeats) {
    Lab lab;
    Words in(16);
    for (unsigned n = 0; n < 16; n++)
        in[n] = bits(static_cast<float>(n + 1));
    // Three moves of two registers
    const auto thrice = op(0x07, {{44, 2}, {40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 3}});
    lab.run({thrice}, in);
    for (unsigned n = 0; n < 6; n++)
        CHECK(lab.out(n) == in[n]);
    // The source by a list: the third pair, the fourth, the first. Then in order again.
    lab.run({{0xFA10'0002, 0x0101'0E01},
             thrice,
             {0xFA14'0000, 0x0101'0101},
             op(0x07, {{44, 1}, {40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 3}, {18, 4}})},
            in);
    const unsigned order[] = {4, 5, 6, 7, 0, 1};
    for (unsigned n = 0; n < 6; n++)
        CHECK(lab.out(n) == in[order[n]]);
    for (unsigned n = 0; n < 4; n++)
        CHECK(lab.out(8 + n) == in[n]);
    // Backwards: o4, then o2, then o0
    lab.run(
        {{0xFA10'0000, 0xFF01'0101}, op(0x07, {{44, 2}, {40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 3}, {18, 2}})},
        in);
    for (unsigned n = 0; n < 6; n++)
        CHECK(lab.out(n) == in[4 - n / 2 * 2 + n % 2]);
    // A row of the matrix after the other: i0 = pa0.xyzw, o0.xyzw = sa(4n) . i0
    for (unsigned n = 0; n < 16; n++)
        lab.uniforms[n] = bits(static_cast<float>(n * n));
    lab.run({op(0x07, {{40, 5}, {35, 4}, {30, kPrimary}, {24, 15}, {18, 60}}),
             op(0x03, {{52, 1}, {44, 3}, {39, 1}, {32, 1}, {30, kSecondary}, {18, 4}, {15, 3}, {12, 2}, {9, 1}})},
            in);
    for (unsigned row = 0; row < 4; row++) {
        float sum = 0;
        for (unsigned n = 0; n < 4; n++)
            sum += static_cast<float>((4 * row + n) * (4 * row + n)) * static_cast<float>(n + 1);
        CHECK(lab.out(row) == bits(sum));
    }
    // The other operand goes on instead, or both do: o0.x = pa0.xyz . i0, o0.y = pa0.xyz . i1 or pa4.xyz . i1
    const auto keep = [](unsigned internal, unsigned from) {
        return op(0x07, {{40, 5}, {35, 4}, {30, kPrimary}, {24, 15}, {18, 60 + internal}, {6, from / 2}});
    };
    for (const unsigned way : {1u, 2u}) {
        lab.run({keep(0, 8), keep(1, 12),
                 op(0x03, {{47, way}, {44, 1}, {39, 1}, {32, 1}, {30, kPrimary}, {18, 4}, {12, 2}, {9, 1}})},
                in);
        const float row = way == 1 ? 1.0f : 5.0f;
        CHECK(lab.out(0) == bits(1.0f * 9 + 2.0f * 10 + 3.0f * 11) &&
              lab.out(1) == bits(row * 13 + (row + 1) * 14 + (row + 2) * 15));
    }
    // Into internal ones, which move one by one: i1 = pa2 to pa5, then o4 to o7 = i1
    lab.run({op(0x07, {{44, 1}, {40, 5}, {35, 4}, {30, kPrimary}, {24, 15}, {18, 60}}),
             op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 15}, {18, 2}, {6, 61}})},
            in);
    for (unsigned n = 0; n < 4; n++)
        CHECK(lab.out(4 + n) == in[2 + n]);
}

TEST(gpu_usse_pairs) {
    Lab lab;
    Words in(12);
    for (unsigned n = 0; n < 12; n++)
        in[n] = bits(static_cast<float>(n + 1));
    const auto keep = [](unsigned internal, unsigned from) {
        return op(0x07, {{40, 5}, {35, 4}, {30, kPrimary}, {24, 15}, {18, 60 + internal}, {6, from / 2}});
    };
    const auto shown = op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 15}, {18, 2}, {6, 60}});  // o4 = i0
    // i0 = pa0 * i1 and, of what i0 was, o0.xy = i0 + i2
    const std::initializer_list<std::pair<unsigned, std::uint64_t>> pair{
        {48, 4}, {44, 3}, {38, 4}, {34, 4}, {32, 1}, {30, kPrimary}, {18, 4}, {14, 2}, {12, 1}, {7, 7}};
    lab.run({keep(0, 0), keep(1, 4), keep(2, 8), op(0x04, pair), shown}, in);
    CHECK(lab.out(0) == bits(1.0f + 9.0f) && lab.out(1) == bits(2.0f + 10.0f));
    CHECK(lab.out(4) == bits(1.0f * 5.0f) && lab.out(6) == bits(3.0f * 7.0f) &&
          lab.out(7) == bits(4.0f));  // three channels
    // The other way round: o0.x = 1 / pa2.x and i0.xy = i0.yx-less, by a move
    lab.run({keep(0, 4),
             op(0x04, {{48, 0}, {44, 7}, {42, 1}, {38, 1}, {34, 4}, {32, 1}, {30, kPrimary}, {18, 5}, {7, 3}, {0, 3}}),
             shown},
            in);
    CHECK(lab.out(0) == bits(1.0f / 4.0f) && lab.out(4) == in[5] && lab.out(5) == in[5] && lab.out(6) == in[6]);
}

TEST(gpu_usse_branches) {
    // Whole numbers: p0 = pa(n) - value is not above zero
    const auto not_above = [](unsigned reg, unsigned value) {
        return op(
            0x09,
            {{48, 1}, {42, 1}, {40, 1}, {30, kPrimary}, {28, kImmediate}, {18, 1}, {14, 7}, {7, reg}, {0, value}});
    };
    const auto add = [](unsigned reg, unsigned value, bool less) {  // pa(n) = pa(n) * 1 +- value
        return op(0x14, {{53, less},
                         {49, 1},
                         {48, 1},
                         {42, 2},
                         {34, 1},
                         {32, kPrimary},
                         {30, kImmediate},
                         {28, kImmediate},
                         {21, reg},
                         {14, reg},
                         {7, 1},
                         {0, value}});
    };
    const auto branch = [](unsigned when, int by) {
        return op(0x1F, {{56, when}, {38, 1}, {0, static_cast<std::uint32_t>(by) & 0xF'FFFF}});
    };
    Lab lab;
    // Every lane as often as its pa0 says
    for (unsigned n = 0; n < 64; n++)
        lab.machine.primary[0][n] = n * 7 % 20;
    lab.machine.primary[1].fill(100);
    lab.run({not_above(0, 0), branch(1, 4), add(1, 2, false), add(0, 1, true), branch(0, -4), show(0, 0)}, {}, 64);
    for (unsigned n = 0; n < 64; n++)
        CHECK(lab.machine.output[0][n] == 0 && lab.machine.output[1][n] == 100 + n * 7 % 20 * 2);
    // Only some lanes, without a branch; and an end that others go past
    auto some = show(0, 2);
    auto others = show(0, 4);
    auto last = show(2, 6);
    some[0] |= 1u << 24;    // where p0 is true
    others[0] |= 5u << 24;  // where it is not
    for (unsigned n = 0; n < 64; n++)
        lab.machine.primary[0][n] = n;
    for (unsigned r = 2; r < 8; r++)
        lab.machine.primary[r].fill(r);
    lab.run({not_above(0, 9), some, others}, {}, 64);
    for (unsigned n = 0; n < 64; n++)
        CHECK(lab.machine.output[0][n] == (n <= 9 ? 2u : 4u));
    some = show(0, 2);
    some[0] |= 1u << 18;  // and the program is over
    lab.machine.output[2].fill(0);
    lab.run({not_above(0, 9), branch(5, 2), some, show(0, 4), last}, {}, 64);
    for (unsigned n = 0; n < 64; n++)
        CHECK(lab.machine.output[0][n] == (n <= 9 ? 2u : 4u) && lab.machine.output[2][n] == (n <= 9 ? 0u : 6u));
    // The slopes and sums of floats too: p0 = pa0 + pa2 is above zero, 32 bits
    lab.run({op(0x09, {{47, 1}, {42, 2}, {40, 2}, {39, 1}, {30, kPrimary}, {28, kPrimary}, {14, 2}, {0, 1}}), others},
            {bits(1.0f), 0, bits(-1.0f), 0, 8, 9});
    CHECK(lab.out(0) == 8);
    CHECK(throws<GpuUnknown>([&] { lab.run({branch(0, 0)}, {}); }));   // never over
    CHECK(throws<GpuUnknown>([&] { lab.run({branch(0, -9)}, {}); }));  // before its start
}

// A test of whole numbers into p0: what is compared, of which unit and which operation, pa1 and sa2.
std::array<std::uint32_t, 2> whole_test(unsigned unit, unsigned operation, unsigned sign, unsigned zero,
                                        unsigned both) {
    return op(0x09, {{14, operation},
                     {18, unit},
                     {30, kPrimary},
                     {7, 1},
                     {28, kSecondary},
                     {0, 2},
                     {39, both},
                     {40, zero},
                     {42, sign}});
}

TEST(gpu_usse_whole_numbers) {
    Lab lab;
    // pa3 = 0x84a12345, its parts in three places of the word
    lab.run({{0xFCA2'1052, 0x0061'2345}}, {});
    CHECK(lab.machine.primary[3][0] == 0x84A1'2345);
    // p0 by the test, then pa10 = 1 where it holds
    const std::array<std::uint32_t, 2> mark =
        op(0x1F, {{58, 1}, {53, 1}, {55, 1}, {41, 1}, {32, kPrimary}, {21, 10}, {0, 1}});
    const auto holds = [&](std::array<std::uint32_t, 2> test, std::uint32_t a, std::uint32_t b) {
        lab.uniforms[2] = b;
        lab.machine.primary[10][0] = 0;
        lab.run({test, mark}, {0, a});
        return lab.machine.primary[10][0] == 1;
    };
    const auto less = whole_test(1, 14, 1, 2, 1);   // cmp.lt.i32
    const auto above = whole_test(1, 15, 2, 1, 0);  // cmp.ge.u32
    const auto differ = whole_test(1, 7, 0, 2, 1);  // cmp.ne.i16
    const auto common = whole_test(3, 0, 0, 2, 1);  // and.nezero.u32
    CHECK(holds(less, 0xFFFF'FFFB, 3));             // -5 < 3
    CHECK(!holds(less, 0x7FFF'FFFF, 0xFFFF'FFFF));  // exact: no difference wraps round
    CHECK(holds(above, 0xFFFF'FFFB, 3));            // the same bits are large without a sign
    CHECK(!holds(above, 3, 0xFFFF'FFFF));
    CHECK(!holds(differ, 0x0001'0007, 7));  // only the low half
    CHECK(holds(differ, 0x0001'0007, 8));
    CHECK(!holds(common, 4, 3));
    CHECK(holds(common, 6, 3));
}

TEST(gpu_usse_selects) {
    Lab lab;
    const auto f = [](float v) { return bits(v); };
    // pa2 = a byte for each of four channels, and pa3 = 0: pa0.xyzw > sa4.xyzw. Of the second
    // operand only two 32-bit numbers are read, the other two are 0. This and what follows is
    // what a dev kit gives.
    constexpr float kSecond[4] = {2.0f, 2.0f, -2.0f, 6.0f};
    for (unsigned n = 0; n < 4; n++)
        lab.uniforms[4 + n] = f(kSecond[n]);
    const Words four{f(3), f(1), f(-1), f(5)};
    lab.run({{0x7800'8A82, 0xB033'8002}}, four);
    CHECK(lab.machine.primary[2][0] == 0xFF00'00FF && lab.machine.primary[3][0] == 0 && lab.machine.primary[4][0] == 0);
    // A register for each of the first two: all ones (gt), or the number 1 (ge). The others stay.
    lab.machine.primary[4].fill(7);
    lab.run({{0x7800'8A92, 0xB033'8002}}, four);
    CHECK(lab.machine.primary[2][0] == ~0u && lab.machine.primary[3][0] == 0 && lab.machine.primary[4][0] == 7);
    lab.run({{0x7800'8922, 0xB033'8002}}, four);
    CHECK(lab.machine.primary[2][0] == f(1) && lab.machine.primary[3][0] == 0 && lab.machine.primary[4][0] == 7);
    // Four 16-bit floats, all of them read: 1, 2, 3, 4 > 2, 1, 4, 3
    lab.uniforms[4] = 0x3C00'4000;
    lab.uniforms[5] = 0x4200'4400;
    const auto halves = [&](unsigned way) {
        lab.run({{0x7800'0A82 | way << 4, 0xB033'8002}}, {0x4000'3C00, 0x4400'4200, 9, 9});
        return std::array{lab.machine.primary[2][0], lab.machine.primary[3][0]};
    };
    CHECK((halves(0) == std::array{0xFF00'FF00u, 0u}) && (halves(1) == std::array{0xFFFF'0000u, 0xFFFF'0000u}) &&
          (halves(2) == std::array{0x3C00'0000u, 0x3C00'0000u}));
    CHECK(throws<GpuUnknown>([&] { halves(3); }));
    // One whole number: pa3 = pa1 < sa2
    lab.uniforms[2] = 7;
    const auto whole = [&](unsigned way) {
        lab.run({{0x7800'0682 | way << 4, 0xB077'8082}}, {0, 6});
        return lab.machine.primary[3][0];
    };
    CHECK(whole(0) == 0xFF && whole(1) == ~0u && whole(2) == 1);
    // cmov8.i32: pa10 = sa3 or pa2, all of it by the first byte of pa1
    lab.uniforms[3] = 0x4433'2211;
    lab.run({{0x3800'82A6, 0xBF28'1083}}, {0, 0x0000'0001, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0xAABB'CCDD);
    lab.run({{0x3800'82A6, 0xBF28'1083}}, {0, 0xFFFF'FF00, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0x4433'2211);
    // With bit 18 it is the last of its program, and what is tested is the same register: what follows does not run
    lab.run({{0x3804'82A6, 0xBF28'1083}, {0xFFFF'FFFF, 0xFFFF'FFFF}}, {0, 0x0000'0001, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0xAABB'CCDD);
    // cmov.i32: all of it, by the whole register
    lab.run({{0x3800'42A6, 0xBF28'1083}}, {0, 0x0000'0100, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0xAABB'CCDD);
    lab.run({{0x3800'42A6, 0xBF28'1083}}, {0, 0, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0x4433'2211);
    // cmov.i16: each half by itself
    lab.run({{0x3800'41A6, 0xB328'1083}}, {0, 0x0000'0001, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0x4433'CCDD);
    // cmov8.f32: pa8 and pa9 are pa4, pa5 or sa6, sa7, each as its own byte of pa2 says
    lab.uniforms[6] = f(6.0f);
    lab.uniforms[7] = f(7.0f);
    lab.run({{0x3800'85A6, 0xB310'1083}}, {0, 0, 0x0000'FF00, 0, f(4), f(5)});
    CHECK(lab.machine.primary[8][0] == f(6) && lab.machine.primary[9][0] == f(5));
    // cmov8.i8 with the mask x and z: the other bytes of pa10 stay
    lab.machine.primary[10][0] = 0x1111'1111;
    lab.run({{0x3800'80A6, 0xB528'1083}}, {0, 0x0000'00FF, 0xAABB'CCDD});
    CHECK(lab.machine.primary[10][0] == 0x1133'11DD);
}

TEST(gpu_usse_kill) {
    Lab lab;
    // p1 = pa0 <= sa0, then kill where it is not: the words that the compiler made of
    // `if (x > a) discard`
    GpuView view = lab.w.view();
    const UsseProgram program = read_usse(
        view, lab.w.bases, lab.w.shader({kStart, {0x4888'8505, 0xB003'8000}, {0xF930'0406, 0xF000'0102}, kEnd}), false);
    lab.uniforms[0] = bits(1.5f);
    for (unsigned n = 0; n < 4; n++)
        lab.machine.primary[0][n] = bits(static_cast<float>(n));
    lab.machine.run(program, lab.uniforms, {}, 4);
    CHECK(!lab.machine.killed(0) && !lab.machine.killed(1) && lab.machine.killed(2) && lab.machine.killed(3));
    lab.uniforms[0] = bits(10.0f);
    lab.machine.run(program, lab.uniforms, {}, 4);
    CHECK(!lab.machine.killed(3));
    // Of a program that gives the depth too the compiler makes no kill: it gives it where p1 is so, and no other
    // pixel stays. r0 = 0.75.
    const UsseProgram deep = read_usse(
        view, lab.w.bases,
        lab.w.shader(
            {kStart, {0x4888'8505, 0xB003'8000}, {0xFCA0'F1A0, 0}, {0xFB30'0400, 0xF000'0000 | 6u << 7 | 6}, kEnd}),
        false);
    lab.uniforms[0] = bits(1.5f);
    lab.machine.run(deep, lab.uniforms, {}, 4);
    for (unsigned n = 0; n < 4; n++) {
        float z = 0;
        lab.machine.replaced(n, z);
        CHECK(lab.machine.killed(n) == (n > 1) && (n > 1 || z == 0.75f));
    }
}

// a * b + c of whole numbers: pa0 = a, pa1 = b, pa2 = c.
TEST(gpu_usse_whole_mads) {
    Lab lab;
    // mad.u32.s0 pa3 = the low half of pa0 * pa1 + pa2, then s1 adds the high half's
    const std::initializer_list<std::pair<unsigned, std::uint64_t>> wide{
        {32, kPrimary}, {21, 3}, {34, 1}, {30, kPrimary}, {28, kPrimary}, {7, 1}, {0, 2}};
    const std::initializer_list<std::pair<unsigned, std::uint64_t>> upper{
        {52, 1}, {32, kPrimary}, {21, 3}, {34, 1}, {30, kPrimary}, {28, kPrimary}, {7, 1}, {0, 3}};
    lab.run({op(0x1A, wide)}, {0x0003'0005, 0x0000'0007, 100});
    CHECK(lab.machine.primary[3][0] == 5 * 7 + 100);
    lab.run({op(0x1A, wide), op(0x1A, upper)}, {0x0003'0005, 0x0000'0007, 100});
    CHECK(lab.machine.primary[3][0] == 0x0003'0005u * 7 + 100);
    // Halves: the second of pa0 and the first of pa1, with and without a sign
    const auto halves = [](unsigned with_sign) {
        return op(0x15, {{56, 1},
                         {43, with_sign},
                         {32, kPrimary},
                         {21, 3},
                         {34, 1},
                         {30, kPrimary},
                         {28, kPrimary},
                         {7, 1},
                         {0, 2}});
    };
    lab.run({halves(0)}, {0xFFFF'0000, 0x0000'0002, 1});
    CHECK(lab.machine.primary[3][0] == 0xFFFF * 2 + 1);
    lab.run({halves(1)}, {0xFFFF'0000, 0x0000'0002, 1});
    CHECK(lab.machine.primary[3][0] == 0xFFFF'FFFF);
}

TEST(gpu_usse_memory) {
    Lab lab;
    const std::uint32_t at = lab.w.put({10, 11, 12, 13, 14});
    // pa4 and pa5 from the address in pa0, one word on; the hardware adds another to a fetch, and
    // one word alone without the fetch has none added
    const auto load = [](unsigned plain) {
        return op(0x1D, {{53, plain},
                         {49, 1},
                         {48, 1},
                         {44, plain ? 0 : 1},
                         {39, 1},
                         {34, 1},
                         {30, kImmediate},
                         {28, kImmediate},
                         {21, 4},
                         {7, 1}});
    };
    lab.run({load(0), show(0, 4)}, {at});
    CHECK(lab.out(0) == 12 && lab.out(1) == 13);
    lab.run({load(1), show(0, 4)}, {at});
    CHECK(lab.out(0) == 11);
    // An offset in a register counts bytes: pa1. A third operand is no part of it: here pa2
    const auto at_registers = [](unsigned plain, unsigned second) {
        return op(0x1D, {{53, plain},
                         {48, second ? 0 : 1},
                         {39, 1},
                         {34, 1},
                         {30, kPrimary},
                         {28, second ? kPrimary : kImmediate},
                         {21, 4},
                         {7, 1},
                         {0, second ? 2 : 0}});
    };
    lab.run({at_registers(0, 0), show(0, 4)}, {at, 8});
    CHECK(lab.out(0) == 13);
    // Several words: only the low half is the offset. A compiler puts a 1 above it for a table with an index.
    lab.run({at_registers(0, 0), show(0, 4)}, {at, 0x0001'0008});
    CHECK(lab.out(0) == 13);
    lab.run({at_registers(1, 0), show(0, 4)}, {at, 8});
    CHECK(lab.out(0) == 12);
    lab.run({at_registers(0, 1), show(0, 4)}, {at, 8, 0x4B52'99D0});
    CHECK(lab.out(0) == 13);
    lab.run({at_registers(1, 1), show(0, 4)}, {at, 8, 0x4B52'99D0});
    CHECK(lab.out(0) == 12);
    // One that is held to a limit is not known
    auto limited = at_registers(1, 0);
    limited[0] |= 0x40;
    CHECK(throws<GpuUnknown>([&] { lab.run({limited, show(0, 4)}, {at, 8}); }));
    GpuView view = lab.w.view();
    const UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader({kStart, load(1), kEnd}), false);
    CHECK(throws<GpuUnknown>([&] { lab.machine.run(program, lab.uniforms, {}, 1); }));  // a pixel's
}

TEST(gpu_usse_textures) {
    // A texture whose nearest pixel, or the mean of four, tells how it was read
    Lab lab;
    Texture texture;
    texture.width = texture.height = 2;
    texture.smooth_small = true;
    texture.u = texture.v = Texture::Outside::Clamp;
    texture.pixels = {0xFF, 0, 0, 0};
    const auto red = [&](std::uint64_t halves, std::uint64_t detail, const Words& primary) {
        GpuView view = lab.w.view();
        const auto sample = op(0x1C, {{42, 1},
                                      {40, detail},
                                      {39, 1},
                                      {35, halves},
                                      {34, 1},
                                      {30, kSecondary},
                                      {28, kPrimary},
                                      {21, 6},
                                      {0, detail ? 1 : 0}});
        const UsseProgram program =
            read_usse(view, lab.w.bases, lab.w.shader({kStart, sample, show(0, 6), kEnd}), false);
        for (std::size_t n = 0; n < primary.size(); n++)
            lab.machine.primary[n].fill(primary[n]);
        lab.machine.run(program, lab.uniforms, {&texture}, 1);
        return lab.out(0) & 255;
    };
    const float middle = 0.4999f;
    CHECK(red(0, 0, {bits(middle), bits(middle)}) == 68);  // without neighbours the level is 0, which counts as small
    CHECK(red(0, 2, {bits(middle), bits(middle), bits(-0.1f)}) == 255);  // the level
    CHECK(red(0, 2, {bits(middle), bits(middle), bits(0.0f)}) == 68);
    CHECK(red(0, 2, {bits(middle), bits(middle), bits(1.0f)}) == 68);   // 33 of 64 steps twice, rounded
    CHECK(red(0, 3, {bits(middle), bits(middle), 0, 0, 0, 0}) == 255);  // the slopes
    CHECK(red(0, 3, {bits(middle), bits(middle), 0, 0, 0, bits(0.6f)}) == 68);
    const std::uint32_t half = to_half(0.499f);
    CHECK(red(1, 2, {half << 16 | half, 0, 0x3C00}) == 68);
}

// The other ways to read a texture, and what the program is given.
TEST(gpu_usse_texture_forms) {
    Lab lab;
    // pa10 = the texture at pa0..2, with a level or slopes from pa2 on; dimension 1 to 3, format
    // 0 as stored, 2 16-bit floats, 3 32-bit ones
    const auto sample = [&](const Texture& texture, unsigned dimension, unsigned detail, unsigned format, bool partial,
                            unsigned lanes = 1) {
        GpuView view = lab.w.view();
        const auto read = op(0x1C, {{51, partial},
                                    {46, format},
                                    {42, dimension - 1},
                                    {40, detail},
                                    {39, 1},
                                    {34, 1},
                                    {30, kSecondary},
                                    {28, kPrimary},
                                    {21, 10},
                                    {0, detail ? 1u : 0u}});
        const UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader({kStart, read, kEnd}), false);
        lab.machine.run(program, lab.uniforms, {&texture}, lanes);
    };
    const auto set = [&](unsigned reg, float value) { lab.machine.primary[reg].fill(bits(value)); };
    const auto got = [&](unsigned n) { return lab.machine.primary[10 + n][0]; };
    const auto clamped = [](Texture& t) { t.u = t.v = Texture::Outside::Clamp; };
    // The four pixels around a place, and how much each counts: as a shadow is asked for. What
    // counts comes in the opposite order. Here of 32-bit depths, which are mixed nowhere else.
    {
        Texture depths;
        depths.width = 4;
        depths.height = 2;
        clamped(depths);
        depths.kind = Texture::Kind::Words;
        depths.smooth_small = depths.smooth_large = true;
        depths.for_four = depths.for_fewer = {{1, {0}}, {2, {0, 1}}};
        for (unsigned n = 0; n < 8; n++)
            depths.floats.push_back({static_cast<float>(n * n), 9, 9, 9});
        depths.most = {1, 1, 1, 1};
        const auto shadow = [&](const Texture& texture, float u, float v, unsigned format = 3) {
            GpuView view = lab.w.view();
            set(0, u);
            set(1, v);
            const auto read = op(
                0x1C, {{46, format}, {42, 1}, {39, 1}, {37, 3}, {34, 1}, {30, kSecondary}, {28, kPrimary}, {21, 10}});
            lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader({kStart, read, kEnd}), false), lab.uniforms,
                            {&texture}, 1);
        };
        shadow(depths, 0.5f, 0.375f);  // between the second and third across, a quarter into the first line
        const float across = 0.5f;
        const float down = 0.25f;
        const float share[4] = {(1 - across) * (1 - down), across * (1 - down), (1 - across) * down, across * down};
        const float pixel[4] = {1, 4, 25, 36};
        for (unsigned n = 0; n < 4; n++) {
            CHECK(got(n) == bits(pixel[n]) &&
                  from_half(got(4 + (3 - n) / 2) >> 16 * ((3 - n) % 2) & 0xFFFF) == share[n]);
        }
        shadow(depths, 0, 0);  // held at the corner
        CHECK(got(0) == 0 && got(1) == 0 && got(2) == 0 && got(3) == 0);
        CHECK(throws<GpuUnknown>([&] { shadow(depths, 0, 0, 2); }));
        depths.smooth_large = false;
        CHECK(throws<GpuUnknown>([&] { shadow(depths, 0, 0); }));
    }
    const auto plain = [&](unsigned size, std::uint32_t colour) {
        Texture t;
        t.width = t.height = size;
        clamped(t);
        t.pixels.assign(size * size, colour);
        return t;
    };
    // A cube map: the face n is all n, and its copy of one pixel is 0x80 more
    Texture cube = plain(2, 0);
    cube.smaller.push_back(plain(1, 0x80));
    for (std::uint32_t n = 1; n < 6; n++) {
        Texture face = plain(2, n);
        face.smaller.push_back(plain(1, 0x80 + n));
        cube.sides.push_back(face);
    }
    for (unsigned n = 2; n < 10; n++)
        set(n, 0);
    set(0, -1);
    set(1, 0.5f);
    set(2, 0);
    sample(cube, 3, 0, 0, false);
    CHECK(got(0) == 1);
    set(0, 0.25f);
    set(1, -2);
    set(2, 0);
    sample(cube, 3, 0, 0, false);
    CHECK(got(0) == 3);
    // A level that is given, one that is added to the neighbours' (here none, so 0), and slopes:
    // three values across at pa2 and three down at pa6
    set(0, 1);
    set(1, 0);
    set(2, 0);
    set(2, 1.0f);  // as the third coordinate: the direction is (1, 0, 1), still +x
    set(2, 0);
    const auto level = [&](unsigned detail) {
        sample(cube, 3, detail, 0, false);
        return got(0);
    };
    CHECK(level(2) == 0);  // pa2 holds the level
    set(2, 2);
    CHECK(level(2) == 0x84);  // and is the third coordinate too: towards +z
    CHECK(level(1) == 0x84);
    set(2, 0);
    // They count as ways across and down the face, whose width is 1, and not as ways of the
    // direction: how far that points is all the same, and so is a way out of the face.
    set(4, 0.6f);
    CHECK(level(3) == 0);
    set(4, 0.8f);
    CHECK(level(3) == 0x80);
    set(4, 0);
    set(8, 0.8f);
    CHECK(level(3) == 0x80);
    set(8, 0);
    set(0, 100);
    CHECK(level(3) == 0);
    set(4, 0.8f);
    CHECK(level(3) == 0x80);
    set(4, 0);
    set(0, 1);
    set(6, 100);
    CHECK(level(3) == 0);
    set(6, 0);
    // The level of the neighbours: the direction turns by far from one pixel to the next
    for (const float step : {0.001f, 0.9f}) {
        for (unsigned n = 0; n < 64; n++) {
            lab.machine.primary[0][n] = bits(1.0f);
            lab.machine.primary[1][n] = bits(0.0f);
            lab.machine.primary[2][n] = bits(n % 2 ? step : -step);
        }
        sample(cube, 3, 0, 0, false, 64);
        CHECK(lab.machine.primary[10][0] == (step < 0.1f ? 0u : 0x80u));
    }
    // Across an edge it hangs on the face of the first of the four pixels, as a dev kit has it
    Texture large = plain(64, 0);
    for (unsigned n = 1; n < 6; n++)
        large.sides.push_back(plain(64, n));
    CHECK(std::abs(large.cube_level_between({0.47457123f, 0.16547394f, -0.52853394f},
                                            {0.47621155f, 0.11103249f, -0.63705444f},
                                            {0.3965149f, 0.17546082f, -0.3550415f}) -
                   3.25f) <= 1.0f / 32);
    CHECK(std::abs(large.cube_level_between({0.32173157f, 0.07656097f, -0.39860535f},
                                            {0.32337189f, 0.022118568f, -0.50712585f},
                                            {0.24367523f, 0.08654594f, -0.22511673f}) -
                   3.5f) <= 1.0f / 32);
    const auto steps = [&](std::array<float, 9> v) {
        return static_cast<int>(
            std::floor(large.cube_level_between({v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]}) * 64));
    };
    CHECK(steps({-0.217880249f, -0.0845813751f, -0.733596802f, -0.214889526f, -0.0745620728f, -0.732772827f,
                 -0.197288513f, -0.0589418411f, -0.722930908f}) == 30);
    CHECK(steps({0.802871704f, -0.944015503f, -0.851501465f, 0.835159302f, -0.954071045f, -0.878448486f, 0.818634033f,
                 -0.957733154f, -0.862228394f}) == 5);
    CHECK(steps({1.17453003f, 1.09140015f, 0.909988403f, 1.22897339f, 1.1736145f, 0.874313354f, 1.15097046f,
                 1.10107422f, 0.881378174f}) == 77);
    CHECK(steps({0.9243927f, 0.985107422f, 0.809707642f, 0.97883606f, 1.06735229f, 0.774047852f, 0.900848389f,
                 0.994812012f, 0.781112671f}) == 110);
    // Two coordinates: the level is added to as well
    Texture flat = plain(2, 7);
    flat.smaller.push_back(plain(1, 9));
    set(0, 0.5f);
    set(1, 0.5f);
    set(2, 1.0f);
    sample(flat, 2, 1, 0, false);
    CHECK(got(0) == 9);
    set(2, -1.0f);
    sample(flat, 2, 1, 0, false);
    CHECK(got(0) == 7);
    // One coordinate
    Texture line = plain(1, 0);
    line.width = 4;
    line.pixels = {10, 11, 12, 13};
    set(0, 0.6f);
    sample(line, 1, 0, 0, false);
    CHECK(got(0) == 12);
    line.height = 2;
    line.width = 2;
    CHECK(throws<GpuUnknown>([&] { sample(line, 1, 0, 0, false); }));

    // What a program is given. 32-bit values as their bits, with the sign of zero and any not-a-number
    Texture words = plain(1, 0);
    words.pixels.clear();
    words.kind = Texture::Kind::Words;
    words.raw = Texture::Raw::Word;
    words.raw_bits = 32;
    words.for_fewer.floats = {2, {0, 1}};
    words.for_four.floats = {4, {1, 0, 2, 3}};
    words.floats = {{std::bit_cast<float>(0x8000'0000u), std::bit_cast<float>(0x7FA0'0001u), 0, 0}};
    for (const unsigned format : {0u, 3u}) {
        lab.machine.primary[12].fill(77);
        sample(words, 2, 0, format, true);
        CHECK(got(0) == 0x8000'0000 && got(1) == 0x7FA0'0001 && got(2) == 77);  // two channels, and no more
    }
    words.for_fewer.floats = {1, {0}};
    lab.machine.primary[11].fill(77);
    sample(words, 2, 0, 3, true);
    CHECK(got(0) == 0x8000'0000 && got(1) == 77);
    // All four channels where the program asks for four
    sample(words, 2, 0, 3, false);
    CHECK(got(0) == 0x7FA0'0001 && got(1) == 0x8000'0000 && got(2) == 0);
    // As stored: 16 bits with a sign, two to a register; bytes with a sign
    Texture pair = plain(1, 0);
    pair.pixels.clear();
    pair.kind = Texture::Kind::Halves;  // as they are here
    pair.floats = {{-1.0f, 0.5f, 0.25f, -0.25f}};
    pair.raw = Texture::Raw::Signed;
    pair.raw_bits = 16;
    pair.raw_scale = 32767;
    pair.for_four.halves = {2, {0, 1}};
    lab.machine.primary[11].fill(77);
    sample(pair, 2, 0, 0, false);
    CHECK(got(0) == 0x4000'8001 && got(1) == 77);
    pair.raw_bits = 8;
    pair.raw_scale = 127;
    pair.for_four.halves = {};
    sample(pair, 2, 0, 0, false);
    CHECK(got(0) == 0xE020'4081);
    // 16-bit floats: two to a register, one channel with the last of the four
    sample(pair, 2, 0, 2, false);
    CHECK(got(0) == 0x3800'BC00 && got(1) == 0xB400'3400);
    pair.for_fewer.halves = {2, {0, 3}};
    lab.machine.primary[11].fill(77);
    sample(pair, 2, 0, 2, true);
    CHECK(got(0) == 0xB400'BC00 && got(1) == 77);
    pair.raw = Texture::Raw::None;
    CHECK(throws<GpuUnknown>([&] { sample(pair, 2, 0, 0, false); }));
}

// 10-bit fixed point, 1.0 as 255: three channels in a register, the fourth in the next. The words
// for the two vectors are those that the compiler writes for them.
TEST(gpu_usse_fixed_point) {
    Lab lab;
    const auto run = [&](std::array<std::uint32_t, 2> word) {
        GpuView view = lab.w.view();
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader({kStart, word, kEnd}), false), lab.uniforms, {}, 1);
    };
    const auto pack = [&](float x, float y, float z, float w) {
        const float values[4] = {x, y, z, w};
        for (unsigned n = 0; n < 4; n++)
            lab.machine.primary[n].fill(bits(values[n]));
        run({0x4080'0DFE, 0xA019'8002});  // pa0.xyzw as fixed point from the floats at pa0
        return std::pair{lab.machine.primary[0][0], lab.machine.primary[1][0]};
    };
    // What is not written stays
    CHECK((pack(1.99f, -1, 0.125f, 1) == std::pair{0xC20C'05FBu, (bits(-1.0f) & ~0xFFu) | 0x3F}));
    CHECK((pack(1, 1, 0, -2).first == 0x8003'FCFFu && (lab.machine.primary[1][0] & 0xFF) == 0x80));
    CHECK((pack(10, -10, NAN, 0).first & 0x3FFF'FFFF) == (510u | 514u << 10));
    CHECK((pack(0.5f, 1.5f, -1.5f, 0).first & 0x3FFF'FFFF) ==
          (128u | 382u << 10 | (1024u - 382) << 20));  // of two that are as near, the even one
    lab.machine.primary[0].fill(0x820C'05FB);
    lab.machine.primary[1].fill(0xABCD'EF80);
    run({0x4081'0F7E, 0xA01D'8000});  // and back as 16-bit floats
    CHECK(lab.machine.primary[0][0] == (to_half(507 / 255.0f) | to_half(-1.0f) << 16));
    CHECK(lab.machine.primary[1][0] == (to_half(32 / 255.0f) | to_half(-510 / 255.0f) << 16));
    CHECK(throws<GpuUnknown>([&] { run({0x4081'0F7E, 0xA019'8000}); }));  // read without the bit of normalizing
}

// Four numbers of 10-bit fixed point, one behind the other in 40 bits of two registers.
std::array<std::uint32_t, 2> tens(int x, int y, int z, int w) {
    std::uint64_t all = 0;
    for (const int v : {w, z, y, x})
        all = all << 10 | (static_cast<std::uint32_t>(v) & 0x3FF);
    return {static_cast<std::uint32_t>(all), static_cast<std::uint32_t>(all >> 32)};
}
// a / 255 to the nearest whole number, for any sign
int over_255(int v) { return static_cast<int>(std::floor((v + 127) / 255.0)); }

// Sums and products of 10-bit fixed point: register numbers from 64 on, of what are bytes otherwise.
TEST(gpu_usse_fixed_sums) {
    Lab lab;
    const std::array<int, 4> a{510, -510, 100, -77};
    const std::array<int, 4> b{255, 200, -300, 33};
    const std::array<int, 4> c{-5, 400, 510, -255};
    const auto put = [&](unsigned reg, const std::array<int, 4>& v) {
        const auto words = tens(v[0], v[1], v[2], v[3]);
        lab.machine.primary[reg].fill(words[0]);
        lab.machine.primary[reg + 1].fill(words[1] | 0x5A5A'5A00);
    };
    const auto run = [&](std::array<std::uint32_t, 2> word) {
        put(0, a);
        put(2, b);
        put(4, c);
        for (auto& reg : lab.machine.output)
            reg.fill(0x1234'5678);
        GpuView view = lab.w.view();
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader({kStart, word, kEnd}), false), lab.uniforms, {}, 5);
    };
    // o0 = the numbers that f gives; what is behind the 40 bits stays
    const auto is = [&](auto&& f) {
        std::array<int, 4> v{};
        for (unsigned n = 0; n < 4; n++)
            v[n] = std::clamp(f(n), -510, 510);
        const auto words = tens(v[0], v[1], v[2], v[3]);
        return lab.out(0) == words[0] && lab.out(1) == (0x1234'5600 | words[1]) && lab.machine.output[0][4] == words[0];
    };
    // o0 = pa0 * the first factor, then + or -, or the smaller or the larger, pa2 * the second
    const auto two = [](unsigned meets, unsigned first, unsigned first_less, unsigned second, unsigned second_less) {
        return op(0x12, {{32, 1},
                         {21, 64},
                         {30, kPrimary},
                         {7, 64},
                         {28, kPrimary},
                         {0, 64 + 2},
                         {43, 15},
                         {52, meets},
                         {41, meets},
                         {38, first},
                         {56, first_less},
                         {35, second},
                         {47, second_less}});
    };
    run(two(0, 0, 1, 0, 1));
    CHECK(is([&](unsigned n) { return a[n] + b[n]; }));
    run(two(1, 0, 1, 0, 1));
    CHECK(is([&](unsigned n) { return a[n] - b[n]; }));
    run(two(2, 0, 1, 0, 1));
    CHECK(is([&](unsigned n) { return std::min(a[n], b[n]); }));
    run(two(3, 0, 1, 0, 1));
    CHECK(is([&](unsigned n) { return std::max(a[n], b[n]); }));
    run(two(0, 6, 0, 0, 0));
    CHECK(is([&](unsigned n) { return over_255(a[n] * b[n]); }));
    run(two(0, 3, 0, 7, 1));  // by the first alpha, and by 1 less the second
    CHECK(is([&](unsigned n) { return over_255(a[n] * a[3] + b[n] * (255 - b[3])); }));
    // The same to bytes, held between 0 and 255
    auto bytes = two(0, 0, 1, 0, 1);
    bytes[1] ^= 64u << 21;
    run(bytes);
    CHECK(lab.out(0) == 0x0000'00FF && lab.out(1) == 0x1234'5678);
    // Three sources: o0 = pa0 * pa4 + pa2, and pa0 * pa4 + pa2 * (1 - pa4)
    const auto three = [](unsigned second, unsigned second_less) {
        return op(0x11, {{32, 1},
                         {21, 64},
                         {34, 1},
                         {14, 64 + 4},
                         {30, kPrimary},
                         {7, 64},
                         {28, kPrimary},
                         {0, 64 + 2},
                         {38, 4},
                         {35, second},
                         {47, second_less},
                         {44, 1}});
    };
    run(three(0, 1));
    CHECK(is([&](unsigned n) { return over_255(a[n] * c[n]) + b[n]; }));
    run(three(4, 1));
    CHECK(is([&](unsigned n) { return over_255(a[n] * c[n] + b[n] * (255 - c[n])); }));
    // No number counts for more than 510, whatever the 10 bits say
    lab.machine.primary[6].fill(tens(-512, 511, -511, 0)[0]);
    lab.machine.primary[7].fill(0);
    auto least = two(0, 0, 1, 0, 0);
    least[1] += 6 << 7;
    run(least);
    CHECK(is([](unsigned n) { return std::array{-510, 510, -510, 0}[n]; }));
    // Moves: pa2.z to o0.y alone, and all four in another order
    run(op(0x08, {{41, 7}, {38, 7}, {34, 2}, {32, 1}, {30, kPrimary}, {7, 2}, {0, 2}}));
    CHECK(lab.out(0) == ((0x1234'5678 & ~(0x3FFu << 10)) | (static_cast<std::uint32_t>(b[2]) & 0x3FF) << 10));
    run(op(0x07, {{40, 3}, {35, 0}, {32, 1}, {30, kPrimary}, {24, 15}, {6, 1}}));
    CHECK(is([&](unsigned) { return b[0]; }));
    // p0: whether pa0.x is below pa4.x, with their signs; then o0 = 1
    const auto below = [&](unsigned channel, unsigned first, unsigned second) {
        lab.machine.output[0].fill(0);
        const auto test = op(0x09, {{50, 1},
                                    {42, 1},
                                    {40, 2},
                                    {39, 1},
                                    {36, channel},
                                    {30, kPrimary},
                                    {7, 64 + first},
                                    {28, kPrimary},
                                    {18, 2},
                                    {14, 8},
                                    {0, 64 + second}});
        const auto mark = op(0x1F, {{58, 1}, {53, 1}, {55, 1}, {41, 1}, {32, 1}, {0, 1}});
        put(0, a);
        put(2, b);
        put(4, c);
        GpuView view = lab.w.view();
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader({kStart, test, mark, kEnd}), false), lab.uniforms, {},
                        1);
        return lab.out(0) == 1;
    };
    for (unsigned channel = 0; channel < 4; channel++)
        CHECK(below(channel, 0, 4) == (a[channel] < c[channel]) && below(channel, 4, 0) == (c[channel] < a[channel]));
}

// Four bytes at once: a * b + c of whole numbers, and the factors of colours as they are numbered.
TEST(gpu_usse_four_bytes) {
    Lab lab;
    const std::uint32_t a = 0x80FE'1003;
    const std::uint32_t b = 0x0203'0405;
    const std::uint32_t c = 0xFF01'0A7F;
    const auto byte = [](std::uint32_t v, unsigned n) { return static_cast<int>(v >> (8 * n) & 255); };
    const auto run = [&](std::array<std::uint32_t, 2> word) {
        lab.machine.output[0].fill(0x1234'5678);
        lab.run({word}, {a, b, c});
    };
    const auto is = [&](auto&& f) {
        for (unsigned n = 0; n < 4; n++) {
            if (byte(lab.out(0), n) != (f(n) & 255))
                return false;
        }
        return true;
    };
    // o0 = pa0 * pa1 + pa2, and what else a bit says
    const auto mad = [](std::initializer_list<std::pair<unsigned, std::uint64_t>> more) {
        auto word = op(0x13, {{32, 1}, {30, kPrimary}, {7, 0}, {28, kPrimary}, {0, 1}, {34, 1}, {14, 2}});
        for (const auto& [at, value] : more)
            word[0] |= static_cast<std::uint32_t>(value << (at - 32));
        return word;
    };
    run(mad({}));
    CHECK(is([&](unsigned n) { return byte(a, n) * byte(b, n) + byte(c, n); }));
    run(mad({{35, 1}}));
    CHECK(is([&](unsigned n) { return byte(a, n) * byte(b, n) - byte(c, n); }));
    run(mad({{43, 1}}));  // held at 255
    CHECK(is([&](unsigned n) { return std::min(byte(a, n) * byte(b, n) + byte(c, n), 255); }));
    run(mad({{56, 1}, {40, 1}, {42, 1}}));  // 1 less the first's colour, the second's alpha, the third's colour
    CHECK(is([&](unsigned n) {
        return n < 3 ? (255 - byte(a, n)) * byte(b, n) + 255 - byte(c, n)
                     : byte(a, n) * (255 - byte(b, n)) + byte(c, n);
    }));
    run(mad({{37, 1}, {36, 1}}));  // the colours of both are their alphas
    CHECK(is([&](unsigned n) { return byte(a, 3) * byte(b, 3) + byte(c, n); }));
    run(mad({{52, 1}}));  // the first is added to its own product, but for the alpha; then that alone
    CHECK(is([&](unsigned n) { return byte(a, n) * byte(b, n) + byte(n < 3 ? a : c, n); }));
    run(mad({{41, 1}, {52, 2}}));
    CHECK(is([&](unsigned n) { return byte(a, n) * byte(b, n) + (n < 3 ? byte(c, 3) : byte(a, 3)); }));
    // Twice, with the steps that an instruction before it gives: of the target, c, a and b
    lab.run({{0xFA10'0000, 0x0101'0000}, mad({{44, 1}})}, {a, b, c, 0x0101'0101});
    CHECK(is([&](unsigned n) { return byte(a, n) * byte(b, n) + byte(c, n); }));
    CHECK(byte(lab.out(1), 1) == ((byte(a, 1) * byte(b, 1) + 1) & 255));

    // o0 = pa0 * the first factor + pa1 * the second: which is which by its number
    const auto over = [](int v) { return (v + 127) / 255; };
    const auto shared = [&](unsigned first, unsigned second) {
        run(op(0x12, {{32, 1}, {30, kPrimary}, {28, kPrimary}, {0, 1}, {43, 15}, {38, first}, {35, second}}));
    };
    shared(6, 0);
    CHECK(is([&](unsigned n) { return over(byte(a, n) * byte(b, n)); }));
    shared(2, 0);
    CHECK(is([&](unsigned n) { return over(byte(a, n) * byte(a, n)); }));
    shared(3, 7);
    CHECK(is([&](unsigned n) { return over(byte(a, n) * byte(a, 3) + byte(b, n) * byte(b, 3)); }));
    CHECK(throws<GpuUnknown>([&] { shared(4, 0); }));
    CHECK(throws<GpuUnknown>([&] { shared(0, 5); }));
    // The other form: the smaller of the first alpha and 1 less the second, for the colour; and 1 less the first
    const auto separate = [&](std::initializer_list<std::pair<unsigned, std::uint64_t>> more) {
        auto word = op(0x10, {{32, 1}, {30, kPrimary}, {28, kPrimary}, {0, 1}});
        for (const auto& [at, value] : more)
            word[at / 32 ^ 1] |= static_cast<std::uint32_t>(value << (at % 32));
        run(word);
    };
    separate({{38, 5}, {52, 1}});
    CHECK(is(
        [&](unsigned n) { return over(byte(a, n) * (n < 3 ? std::min(byte(a, 3), 255 - byte(b, 3)) : byte(a, 3))); }));
    separate({{20, 1}, {38, 2}, {52, 2}});
    CHECK(is([&](unsigned n) { return over((n < 3 ? 255 - byte(a, n) : byte(a, n)) * byte(b, n)); }));
    // The colours' difference one way, that of the alphas the other way
    separate({{18, 1}, {16, 1}, {14, 1}, {56, 1}, {47, 1}, {43, 1}, {34, 1}});
    CHECK(is([&](unsigned n) { return std::max(n < 3 ? byte(a, n) - byte(b, n) : byte(b, n) - byte(a, n), 0); }));
    separate({{16, 1}, {14, 1}, {43, 1}, {34, 1}});
    CHECK(byte(lab.out(0), 3) == 0);
    lab.run({op(0x10, {{32, 1}, {30, kPrimary}, {28, kPrimary}, {0, 1}, {16, 1}, {14, 1}, {43, 1}, {34, 1}})}, {b, a});
    CHECK(byte(lab.out(0), 3) == byte(a, 3) - byte(b, 3));
    CHECK(throws<GpuUnknown>([&] { separate({{38, 6}}); }));
    CHECK(throws<GpuUnknown>([&] { separate({{14, 1}}); }));  // nothing is taken from anything
    CHECK(throws<GpuUnknown>([&] { separate({{15, 1}}); }));
    // The saturated factor for all four: that of an alpha is 1
    shared(1, 0);
    CHECK(
        is([&](unsigned n) { return n < 3 ? over(byte(a, n) * std::min(byte(a, 3), 255 - byte(b, 3))) : byte(a, 3); }));
    run(op(0x12, {{32, 1}, {30, kPrimary}, {28, kPrimary}, {0, 1}, {43, 15}, {38, 1}, {56, 1}, {35, 0}}));
    CHECK(
        is([&](unsigned n) { return n < 3 ? over(byte(a, n) * (255 - std::min(byte(a, 3), 255 - byte(b, 3)))) : 0; }));
}

// The word in front of each phase of a program: what it says of how the phase runs changes nothing
// here, but a phase may have no instructions of its own, and the last one as well.
TEST(gpu_usse_phases) {
    Lab lab;
    const auto put = [](unsigned to, unsigned number) {
        return op(0x1F, {{58, 1}, {53, 1}, {55, 1}, {32, 1}, {21, to}, {0, number}});
    };
    const auto run = [&](const std::vector<std::array<std::uint32_t, 2>>& program) {
        for (auto& reg : lab.machine.output)
            reg.fill(0);
        GpuView view = lab.w.view();
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader(program), false), lab.uniforms, {}, 1);
        return lab.out(0) | lab.out(1) << 8 | lab.out(2) << 16;
    };
    // Three phases, each naming the place of the next, that put 1, 2 and 3 into a byte each
    const auto phases = [&](std::uint32_t first, std::uint32_t middle) {
        const std::uint32_t at = (lab.w.code - kCode) / 8;
        return run({{first, at + 3}, put(0, 1), kEnd, {middle, at + 6}, put(1, 2), kEnd, kStart, put(2, 3), kEnd});
    };
    for (const std::uint32_t kind :
         {0xFA44'0000u, 0xFA44'0100u, 0xFA44'2100u, 0xFA44'0800u, 0xFA44'2000u, 0xFA44'2800u})
        CHECK(phases(kind, kind) == 0x0003'0201);
    for (const std::uint32_t kind : {0xFA4C'0000u, 0xFA4C'0100u, 0xFA4C'0800u, 0xFA4C'2800u})
        CHECK(phases(0xFA44'0000, kind) == 0x0003'0001);
    // The last without instructions: the program is over
    CHECK(run({{0xFA4C'0700, 0}, put(0, 1), kEnd}) == 0);
    CHECK(phases(0xFA44'0100, 0xFA4C'0700) == 1);
    CHECK(throws<GpuUnknown>([&] { run({{0xFA44'0900, 0}, kEnd}); }));
    CHECK(throws<GpuUnknown>([&] { run({{0xFA54'0700, 0}, kEnd}); }));
}

// What a dev kit gave: the order in which a pack names its channels, how it rounds, and where the
// whole numbers lie that go into an internal register.
TEST(gpu_usse_packs_as_measured) {
    Lab lab;
    enum : unsigned { U8 = 0, S8 = 1, U16 = 3, S16 = 4, F16 = 5, F32 = 6 };
    constexpr unsigned kOutput = 1;
    constexpr unsigned kInternal0 = 124;
    // From pa0 on, or from pa0 alone, to the register of that bank; parts: one for each channel that is written
    const auto packing = [](unsigned from, unsigned to, unsigned mask, std::array<unsigned, 4> parts,
                            unsigned normalize = 0, unsigned bank = 1, unsigned reg = 0) {
        const bool wide = from == F32;
        return op(0x08, {{41, from},
                         {38, to},
                         {34, mask},
                         {32, bank},
                         {21, reg},
                         {30, kPrimary},
                         {28, kPrimary},
                         {1, wide ? 1 : 0},
                         {0, wide ? parts[0] & 1 : parts[0]},
                         {7, wide ? parts[0] >> 1 : 0},
                         {16, parts[1]},
                         {14, parts[2]},
                         {19, parts[3]},
                         {18, normalize}});
    };
    const auto of_floats = [&](unsigned to, float x, float y, unsigned normalize = 0) {
        lab.machine.output[0].fill(0);
        lab.run({packing(F32, to, 3, {0, 1, 0, 0}, normalize)}, {bits(x), bits(y), 0, 0});
        return lab.out(0);
    };
    // y and z of the target get the first two that are named
    lab.machine.output[0].fill(0x1111'1111);
    lab.run({packing(F32, U8, 6, {3, 0, 1, 1})}, {bits(1.0f), bits(2.0f), bits(3.0f), bits(4.0f)});
    CHECK(lab.out(0) == 0x1101'0411);
    lab.machine.output[0].fill(0x1111'1111);
    lab.run({packing(U8, U8, 9, {2, 1, 3, 3})}, {0x4433'2211});
    CHECK(lab.out(0) == 0x2211'1133);
    // From float to float w gets the fourth name, not the first. Not measured: Sony's compiler writes them so
    lab.machine.output[0].fill(0x1111'1111);
    lab.machine.output[1].fill(0x1111'1111);
    lab.run({packing(F16, F16, 8, {0, 0, 0, 3})}, {0x2222'3333, 0x4444'5555});
    CHECK(lab.out(0) == 0x1111'1111 && lab.out(1) == 0x4444'1111);
    lab.machine.output[1].fill(0x1111'1111);
    lab.run({packing(F32, F16, 12, {0, 0, 1, 2})}, {bits(1.0f), bits(2.0f), bits(-1.0f), bits(0.5f)});
    CHECK(lab.out(1) == 0xBC00'4000);
    // And where 10-bit fixed point becomes a float; but not where it is moved
    constexpr unsigned C10 = 7;
    const auto [low, high] = tens(255, 51, -255, 128);
    lab.machine.output[0].fill(0x1111'1111);
    lab.machine.output[1].fill(0x1111'1111);
    lab.run({packing(C10, F16, 6, {0, 3, 0, 0}, 1)}, {low, high});
    CHECK(lab.out(0) == (0x1111u | to_half(128 / 255.0f) << 16) && lab.out(1) == (0x1111'0000u | to_half(1.0f)));
    lab.machine.output[0].fill(0x1111'1111);
    lab.run({packing(C10, C10, 6, {3, 0, 0, 0})}, {low, high});
    CHECK(lab.out(0) == ((0x1111'1111u & 0xC000'03FF) | 128u << 10 | 255u << 20));
    // To the nearest, of two to the even one
    CHECK(of_floats(U8, 0.5f, 1.5f) == 0x0200 && of_floats(U8, 2.5f, 254.5f) == 0xFE02);
    CHECK(of_floats(U16, 31528.5f, 3.5f) == 0x0004'7B28 && of_floats(S16, -0.5f, -1.5f) == 0xFFFE'0000);
    // The least of a signed number, but not where 1.0 is the greatest; and what is no number
    CHECK(of_floats(S16, -40000.0f, 40000.0f) == 0x7FFF'8000 && of_floats(S16, -2.0f, 2.0f, 1) == 0x7FFF'8001);
    CHECK(of_floats(S8, -1000.0f, 1000.0f) == 0x7F80 && of_floats(S8, -2.0f, 2.0f, 1) == 0x7F81);
    CHECK(of_floats(S16, NAN, -NAN) == 0 && of_floats(U8, NAN, 1.0f) == 0x0100);
    // A whole number that no 16-bit float reaches
    lab.run({packing(U16, F16, 3, {0, 1, 0, 0})}, {0xFFEF'FFF0});
    CHECK(lab.out(0) == 0x7BFF'7C00);
    // i0 has them as an ordinary register would: one behind the other
    const auto show_i0 = op(0x0A, {{35, 1}, {32, kOutput}, {7, kInternal0}, {48, 1}, {28, kImmediate}});
    lab.run({packing(F32, U16, 3, {0, 1, 0, 0}, 0, 0, kInternal0), show_i0}, {bits(258.0f), bits(772.0f), 0, 0});
    CHECK(lab.out(0) == 0x0304'0102);
    lab.run({op(0x07, {{40, 1}, {35, 4}, {24, 2}, {18, 60}, {30, kPrimary}, {6, 1}}), show_i0},
            {0, 0x8765'4321});  // mov.i16 i0.y, pa1.y
    CHECK(lab.out(0) == 0x8765'0000);
    lab.run({op(0x07, {{40, 2}, {35, 4}, {24, 15}, {18, 60}, {30, kPrimary}, {6, 1}}), show_i0},
            {0, 0x8765'4321});  // mov.i32
    CHECK(lab.out(0) == 0x8765'4321);
    // And gives them back so: the bytes of i0, the last first
    lab.run(
        {op(0x07, {{40, 2}, {35, 4}, {24, 15}, {18, 60}, {30, kPrimary}, {6, 1}}),
         op(0x08, {{41, U8}, {38, U8}, {34, 15}, {32, kOutput}, {7, kInternal0}, {0, 3}, {16, 2}, {14, 1}, {19, 0}})},
        {0, 0x8765'4321});
    CHECK(lab.out(0) == 0x2143'6587);
}

// Shifts of whole registers and of their halves, and numbers of 16 bits.
TEST(gpu_usse_shorts) {
    Lab lab;
    const auto bits_of = [&](unsigned group, unsigned second, std::uint32_t a, std::uint32_t b, unsigned halves = 0,
                             unsigned inverted = 0) {
        lab.run(
            {op(group, {{35, second}, {34, halves}, {43, inverted}, {32, 1}, {30, kPrimary}, {28, kPrimary}, {0, 1}})},
            {a, b});
        return lab.out(0);
    };
    // Nothing is left after 32 steps, whatever the higher bits of the number are; a turn goes round
    CHECK(bits_of(0x0C, 0, 0x8000'0001, 31) == 0x8000'0000 && bits_of(0x0C, 0, ~0u, 32) == 0 &&
          bits_of(0x0C, 0, ~0u, 0x6322'900C) == 0);
    CHECK(bits_of(0x0D, 0, ~0u, 31) == 1 && bits_of(0x0D, 0, ~0u, 33) == 0);
    CHECK(bits_of(0x0D, 1, 0x8000'0000, 40) == ~0u && bits_of(0x0D, 1, 0x7FFF'FFFF, 0xFFFF'FFFF) == 0);
    CHECK(bits_of(0x0C, 1, 0x8000'0001, 33) == 3);
    // The second one with every bit the other way
    CHECK(bits_of(0x0A, 0, 0xFFFF'0000, 0x0F0F'0F0F, 0, 1) == 0xF0F0'0000 &&
          bits_of(0x0A, 1, 0xFFFF'0000, 0x0F0F'0F0F, 0, 1) == 0xFFFF'F0F0);
    // Halves, each by its own number
    CHECK(bits_of(0x0C, 0, 0x8001'8001, 0x0001'0004, 1) == 0x0002'0010 &&
          bits_of(0x0D, 0, 0x8001'8001, 0x000F'0010, 1) == 0x0001'0000);
    CHECK(bits_of(0x0D, 1, 0x8000'7000, 0x0004'0004, 1) == 0xF800'0700);
    // A number of 16 bits in the instruction is there for both
    lab.run({op(0x0A, {{34, 1}, {32, 1}, {30, kPrimary}, {48, 1}, {28, kImmediate}, {0, 0x1F}, {14, 0x3E}})},
            {0xFFFF'FFFF});
    CHECK(lab.out(0) == 0x1F1F'1F1F);
    CHECK(throws<GpuUnknown>([&] {
        lab.run({op(0x0A, {{34, 1}, {32, 1}, {30, kPrimary}, {48, 1}, {38, 4}, {28, kImmediate}, {0, 0x1F}})}, {});
    }));  // and turned: not known

    // p0 by a test, then o0 = 1: 16 bits are compared as the numbers they are
    const auto lower = [&](unsigned operation, std::uint32_t a, std::uint32_t b) {
        lab.uniforms[2] = b;
        lab.machine.output[0].fill(0);
        lab.run({whole_test(1, operation, 1, 2, 1), op(0x1F, {{58, 1}, {53, 1}, {55, 1}, {41, 1}, {32, 1}, {0, 1}})},
                {0, a});
        return lab.out(0) == 1;
    };
    CHECK(lower(10, 0, 1) && lower(10, 1, 0xFFFF) && !lower(10, 0xFFFF, 1));
    CHECK(lower(7, 0x8000, 1) && !lower(7, 0x7FFF, 0x8000));
    // a * b + c in both halves, and with only the low bytes of b and c
    const auto mad = [&](std::initializer_list<std::pair<unsigned, std::uint64_t>> more) {
        auto word = op(0x14, {{43, 1}, {32, 1}, {34, 1}, {30, kPrimary}, {7, 1}, {28, kPrimary}, {0, 2}});
        for (const auto& [at, value] : more)
            word[0] |= static_cast<std::uint32_t>(value << (at - 32));
        lab.run({word}, {0xFFFF'0102, 0x0002'0103, 0x0005'FFFF});
        return lab.out(0);
    };
    CHECK(mad({}) == (((0xFFFFu * 2 + 5) & 0xFFFF) << 16 | ((0x102u * 0x103 - 1) & 0xFFFF)));
    CHECK(mad({{53, 1}}) == (((0xFFFFu * 2 - 5) & 0xFFFF) << 16 | ((0x102u * 0x103 + 1) & 0xFFFF)));
    CHECK(mad({{38, 1}, {40, 1}}) == (((0xFFFFu * 2 + 5) & 0xFFFF) << 16 | ((0x102u * 3 + 0xFF) & 0xFFFF)));
}

// The memory that is each instance's own. The words are a compiler's: stl32 [sa8, r0], r2 and
// ldl32 r4, [sa8, pa1].
TEST(gpu_usse_local_memory) {
    Lab lab;
    constexpr std::array<std::uint32_t, 2> kStore = {0xF0A4'0404, 0x0002'0002};
    constexpr std::array<std::uint32_t, 2> kLoad = {0xE8A5'0404, 0xA082'0080};
    const auto run = [&](const std::vector<std::array<std::uint32_t, 2>>& code, unsigned lanes) {
        GpuView view = lab.w.view();
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader(code), false), lab.uniforms, {}, lanes, nullptr);
    };
    lab.uniforms[8] = 0x1000;
    for (unsigned n = 0; n < 2; n++)
        lab.machine.primary[1][n] = 0x0180'0008;  // 8 into a part of 0x180 bytes
    // Temporaries start at none: so the offset is set by an instruction
    const auto set = [](unsigned reg, std::uint32_t value) {
        return std::array<std::uint32_t, 2>{0xFCA0'0000 | (value >> 26) << 12 | (value >> 21 & 31) << 4,
                                            (reg << 21) | (value & 0x1F'FFFF)};
    };
    const auto offset = set(0, 0x0180'0008);
    auto value = set(2, 77);
    value[0] &= ~0x0080'0000u;  // the other form of the same instruction
    run({kStart, offset, value, kStore, kLoad, kEnd}, 2);
    CHECK(lab.machine.temporary[4][0] == 77 && lab.machine.temporary[4][1] == 77);
    // Both in one number: the word in four bits, and above it how many pairs of words the part has.
    // stl32 [sa8, 0x45], r2 and ldl32 r4, [sa8, 0x42]; bit 22 is set in the second of two in a row.
    constexpr std::array<std::uint32_t, 2> kStoreAt = {0xF0A6'0404, 0x8002'2282};
    constexpr std::array<std::uint32_t, 2> kLoadAt = {0xE8A7'0404, 0xA082'2100};
    for (const std::uint32_t second : {0u, 0x40'0000u}) {
        run({kStart, set(0, 0x0020'0008), value, {kStore[0] | second, kStore[1]}, kLoadAt, kEnd}, 2);
        CHECK(lab.machine.temporary[4][0] == 77 && lab.machine.temporary[4][1] == 77);
        lab.machine.primary[1][0] = lab.machine.primary[1][1] = 0x0020'0014;
        run({kStart, value, {kStoreAt[0] | second, kStoreAt[1]}, kLoad, kEnd}, 2);
        CHECK(lab.machine.temporary[4][0] == 77 && lab.machine.temporary[4][1] == 77);
    }
    CHECK(throws<GpuUnknown>([&] { run({kStart, value, {kStoreAt[0], 0x8002'2402}, kEnd}, 1); }));  // word 8 of 8
    // Each instance keeps its own: the program reads what the other program wrote nowhere
    CHECK(throws<GpuUnknown>([&] { run({kStart, kLoad, kEnd}, 2); }));
    // Beyond the part of an instance
    CHECK(throws<GpuUnknown>([&] { run({kStart, set(0, 0x0008'0008), value, kStore, kEnd}, 1); }));
}

// A compiler's cmp.ne.u8 p0, pa10.x, sa85.x, and the same for "lower": one byte against another.
TEST(gpu_usse_byte_tests) {
    Lab lab;
    // o0 is left at 0 unless p0 holds, then a number is put there
    const auto holds = [&](std::uint32_t high, std::uint32_t x, std::uint32_t y) {
        GpuView view = lab.w.view();
        lab.machine.primary[10].fill(x);
        lab.uniforms[85] = y;
        lab.machine.temporary[0].fill(0);
        constexpr std::array<std::uint32_t, 2> kSet = {0xFCA0'0200, 1};  // p0 mov.u32 r0, 1
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader({kStart, {high, 0xB00A'0555}, kSet, kEnd}), false),
                        lab.uniforms, {}, 1);
        return lab.machine.temporary[0][0] == 1;
    };
    constexpr std::uint32_t kDiffers = 0x4808'0281;
    constexpr std::uint32_t kLower = 0x4808'0681;
    CHECK(holds(kDiffers, 1, 0));
    CHECK(!holds(kDiffers, 0xFFFF'FF00, 0x0000'0000));  // only the lowest byte counts
    CHECK(holds(kLower, 1, 0x80));                      // and it has no sign
    CHECK(!holds(kLower, 0x80, 1));
}

// A bit of a number by the sign that a shift gives it: p0 where bit 0 is not set, and a mask where bit 8 is.
TEST(gpu_usse_bit_at_sign) {
    Lab lab;
    const auto run = [&](std::array<std::uint32_t, 2> what, std::uint32_t x) {
        GpuView view = lab.w.view();
        lab.machine.primary[0].fill(x);
        lab.machine.temporary[1].fill(0);
        constexpr std::array<std::uint32_t, 2> kSet = {0xFCA0'0200, 1u << 21 | 1};  // p0 mov.u32 r1, 1
        const bool test = what[0] >> 27 == 9;
        lab.machine.run(
            read_usse(view, lab.w.bases,
                      test ? lab.w.shader({kStart, what, kSet, kEnd}) : lab.w.shader({kStart, what, kEnd}), false),
            lab.uniforms, {}, 1);
        return lab.machine.temporary[1][0];
    };
    for (const std::uint32_t x : {0u, 1u, 0x100u, 0xFFFF'FFFEu, 0xFFFF'FEFFu, 0x8000'0000u, 0xFFFF'FFFFu}) {
        CHECK((run({0x4889'0881, 0xA00C'C01F}, x) == 1) == !(x & 1));
        CHECK((run({0x7881'0490, 0xA03C'C017}, x) != 0) == ((x >> 8 & 1) != 0));
    }
}

// Which registers are further on after FB10, for instructions that a compiler puts behind it. Under which number it
// writes a value and under which it reads it says so, and so do two of its programs that differ in nothing else.
TEST(gpu_usse_further_on) {
    Lab lab;
    GpuView view = lab.w.view();
    using Word = std::array<std::uint32_t, 2>;
    struct Case {
        Word by, what;
        std::array<int, 4> on;  // the target and the sources
    };
    const Case cases[] = {
        {{0xFB10'0000, 0x0000'7000}, {0x3880'82A6, 0xAF18'CFC6}, {0, 0, 7, 0}},     // a choice
        {{0xFB14'0000, 0x0000'7000}, {0x3880'82A6, 0xAF18'CFC6}, {0, 0, 7, 0}},     // FB14 is the same
        {{0xFB10'00E0, 0x0F00'4010}, {0x3880'82A6, 0xAFFF'FFFF}, {14, 15, 4, 16}},  // all four
        {{0xFB10'0000, 0x0000'2000}, {0x3800'52A0, 0xFF14'1BEF}, {0, 0, 2, 0}},     // one that repeats
        {{0xFB10'0000, 0x0900'4000}, {0xD081'0084, 0xAF8B'0101}, {0, 9, 4, 0}},     // a * b + c, and c is a number
        {{0xFB10'0000, 0x0000'4000}, {0x6041'0000, 0x2F80'0090}, {0, 4, 0, 0}},     // a shift: it has no a
        {{0xFB14'0000, 0x0000'2000}, {0x68C1'0008, 0x2F80'3E09}, {0, 2, 0, 0}},     // of an internal register
        {{0xFB10'0000, 0x0000'1001}, {0x4908'0181, 0x3007'8132}, {0, 1, 1, 0}},     // a test
        {{0xFB10'0000, 0x0000'1001}, {0x4809'C291, 0xD003'8180}, {0, 1, 0, 0}},     // of floats, with a constant
        {{0xFB10'0000, 0x0000'7000}, {0x7800'9910, 0x3037'8387}, {0, 0, 0, 0}},     // a mask: not the first of the two,
        {{0xFB14'0000, 0x0000'0002}, {0x7880'8190, 0x2F97'BE2F}, {0, 0, 2, 0}},     // but the second
        {{0xFB10'0000, 0x0000'7000}, {0x3880'0D08, 0x81F0'0080}, {0, 14, 0, 0}},    // floats count in pairs
        {{0xFB10'0150, 0}, {0x0880'1082, 0xA580'011F}, {42, 0, 0, 0}}};
    for (const Case& c : cases) {
        const auto read = [&](Word by) {
            return read_usse(view, lab.w.bases, lab.w.shader({kStart, by, c.what, kEnd}), false).instructions;
        };
        const auto plain = read({0xFB10'0000, 0});
        const auto moved = read(c.by);
        CHECK(!plain.empty() && plain.size() == moved.size());
        for (std::size_t n = 0; n < plain.size() && n < moved.size(); n++) {
            CHECK(moved[n].target.bank == plain[n].target.bank && moved[n].target.reg == plain[n].target.reg + c.on[0]);
            for (unsigned k = 0; k < 3; k++) {
                CHECK(moved[n].source[k].bank == plain[n].source[k].bank &&
                      moved[n].source[k].reg == plain[n].source[k].reg + c.on[k + 1]);
            }
        }
    }
    // For others it is not known
    CHECK(throws<GpuUnknown>([&] {
        read_usse(view, lab.w.bases, lab.w.shader({kStart, {0xFB10'0010, 0}, {0xD081'0084, 0xAF8B'0101}, kEnd}), false);
    }));
}

// Whether four bytes in a register from 64 on are 10-bit fixed point in one from 0 on
TEST(gpu_usse_high_registers_of_bytes) {
    Lab lab;
    using Word = std::array<std::uint32_t, 2>;
    constexpr Word kMove = {0x9101'1002,
                            0xE000'3080};  // the first byte of pa0 = that of sa97, or of fixed point in sa33
    constexpr Word kOff = {0xFD10'0000, 0}, kOther = {0xFD10'0000, 0x100}, kAwayOne = {0xF900'0040, 2};
    lab.uniforms[33] = 0;
    lab.uniforms[97] = 0x80FE'1003;
    const auto run = [&](const std::vector<Word>& before) {
        GpuView view = lab.w.view();
        std::vector<Word> all{kStart};
        all.insert(all.end(), before.begin(), before.end());
        all.insert(all.end(), {kMove, kEnd});
        lab.machine.primary[0].fill(0);
        lab.machine.run(read_usse(view, lab.w.bases, lab.w.shader(all), false), lab.uniforms, {}, 1);
        return lab.machine.primary[0][0];
    };
    CHECK(run({}) == 0);
    CHECK(run({kOff}) == 3 && run({{0xFD14'0000, 0}}) == 3);
    CHECK(run({kOther, kOff}) == 3);
    CHECK(throws<GpuUnknown>([&] { run({kOff, kOther}); }));  // what that turns on is not known
    CHECK(throws<GpuUnknown>([&] { run({{0xFD10'0000, 1}}); }));
    // Where two ways meet it counts what each of them brings
    CHECK(run({kOther, kAwayOne, kOther, kOff}) == 3);
    CHECK(throws<GpuUnknown>([&] { run({kOff, kAwayOne, kOther}); }));
}

TEST(gpu_usse_unknown) {
    Lab lab;
    for (const std::array<std::uint32_t, 2>& bad : {std::array<std::uint32_t, 2>{0xB800'0000, 0},
                                                    {0xF900'0000, 0},
                                                    {0x3F00'0521, 0x8F00'0000},
                                                    {0x3800'0721, 0x8F00'0000},
                                                    {0x0020'9385, 0},
                                                    {0xFB27'5000, 0}})
        CHECK(throws<GpuUnknown>([&] { lab.run({bad}, {}); }));
    // No end
    GpuView view = lab.w.view();
    const std::uint32_t name = lab.w.shader(std::vector<std::array<std::uint32_t, 2>>(5000, {0xF800'0140, 0}));
    CHECK(throws<GpuUnknown>([&] { read_usse(view, lab.w.bases, name, false); }));
}

}  // namespace

}  // namespace vitaemu
