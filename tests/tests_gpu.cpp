// The GPU: its memory, textures, small programs, shaders and pictures. docs/hardware/gpu.md.
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/gpu_queues.h"
#include "hw/gpu/pds.h"
#include "hw/gpu/renderer.h"
#include "hw/gpu/sgx.h"
#include "hw/gpu/texture.h"
#include "hw/gpu/usse.h"
#include "hw/gpu/workers.h"
#include "test_util.h"

using namespace vitaemu;

namespace {
using Words = std::vector<std::uint32_t>;

constexpr Addr kDram = 0x4000'0000;
constexpr std::uint32_t kGpu = 0x6000'0000;     // where the GPU sees the memory from kData on
constexpr Addr kData = kDram + 0x10'0000, kDirectory = kDram, kTable = kDram + 0x1000;
constexpr std::uint32_t kCode = kGpu + 0x1'0000;  // every code base

std::uint32_t bits(float v) { return std::bit_cast<std::uint32_t>(v); }

struct World {
    Bus bus;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x50'0000);
    CodeBases bases{};
    std::uint32_t free = kGpu + 0x2'0000, code = kCode;

    World() {
        bus.map_ram(kDram, ram, 0, 0x50'0000, "dram");
        bus.write(kDirectory + 4 * (kGpu >> 22), 4, kTable | 1);  // pages of 4 KiB
        for (Addr n = 0; n < 1024; n++)
            bus.write(kTable + 4 * n, 4, (kData + n * 0x1000) | 1);
        bases.fill(kCode);
    }
    GpuView view() { return GpuView(bus, kDirectory); }
    GpuMemory memory() { return GpuMemory(bus, kDirectory); }
    std::uint32_t put(const Words& words, std::uint32_t align = 16) {
        free = (free + align - 1) & ~(align - 1);
        const std::uint32_t at = free;
        memory().write(at, words.data(), words.size() * 4);
        free += static_cast<std::uint32_t>(words.size()) * 4;
        return at;
    }
    // Instructions, each as {high, low}; gives the name that a PDS program calls them by.
    std::uint32_t shader(const std::vector<std::array<std::uint32_t, 2>>& instructions) {
        const std::uint32_t name = (code - kCode) << 1;
        for (const auto& [high, low] : instructions) {
            const std::uint32_t words[2] = {low, high};
            memory().write(code, words, 8);
            code += 8;
        }
        return name;
    }
    // Data (in groups of four words) and code of a PDS program: its address, and its data's size.
    struct Small {
        std::uint32_t at, size;
    };
    Small small(Words data, const Words& program) {
        data.resize((data.size() + 3) / 4 * 4);
        const std::uint32_t size = static_cast<std::uint32_t>(data.size() / 4);
        data.insert(data.end(), program.begin(), program.end());
        data.push_back(0xAF00'0000);
        return {put(data), size};
    }
};

constexpr std::array<std::uint32_t, 2> kStart{0xFA44'0700, 0}, kEmitVertex{0xFB27'5000, 0xA020'0000}, kEnd{0xF804'0140, 0};

void gpu_view() {
    World w;
    GpuView view = w.view();
    const Words words{1, 2, 3, 4};
    w.memory().write(kGpu + 0x1FF8, words.data(), 16);  // over the end of a page
    CHECK((view.words<4>(kGpu + 0x1FF8) == std::array<std::uint32_t, 4>{1, 2, 3, 4}));
    CHECK(view.same(kGpu + 0x1FF8, words.data(), 16));
    w.bus.write(kData + 0x2004, 4, 5);
    CHECK(!view.same(kGpu + 0x1FF8, words.data(), 16) && view.word(kGpu + 0x2004) == 5);
    CHECK(throws<GpuFault>([&] { view.word(0x7000'0000); }));
    CHECK(w.bus.ram(kDram, 0x50'0000) && !w.bus.ram(kDram, 0x50'0001) && !w.bus.ram(0, 4));
}

void gpu_half_floats() {
    // Every one of them, by itself (never the host's own instructions) and in groups (which may).
    std::vector<std::uint32_t> all(65536), back(65536);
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
        const float a = from_half(n), b = n == 0x7BFF ? 65536.0f : from_half(n + 1), middle = (a + b) / 2;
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

void gpu_workers() {
    for (const unsigned count : {1u, 4u}) {
        Workers workers(count);
        CHECK(workers.count() == count);
        for (const std::size_t jobs : {std::size_t{0}, std::size_t{1}, std::size_t{1000}}) {
            std::vector<std::atomic<int>> done(jobs);
            workers.run(jobs, [&](unsigned worker, std::size_t n) {
                CHECK(worker < count);
                done[n]++;
            });
            for (const auto& times : done)
                CHECK(times == 1);
        }
        // The first that failed, whichever failed first.
        std::string what;
        try {
            workers.run(500, [](unsigned, std::size_t n) {
                if (n >= 100)
                    throw std::runtime_error(std::to_string(n));
            });
        } catch (const std::runtime_error& e) {
            what = e.what();
        }
        CHECK(what == "100");
        workers.run(3, [](unsigned, std::size_t) {});  // still works
    }
}

void gpu_pds() {
    World w;
    // A load and a shader; then what fetches for a pixel.
    const auto once = w.small({kGpu, 0x0203, 0, 0, 0x1230, 2, 0, 0}, {0x0700'0103, 0x0704'0185});
    GpuView view = w.view();
    PdsProgram program = read_pds(view, once.at, once.size);
    CHECK(program.loads.size() == 1 && program.loads[0].at == kGpu && program.loads[0].words == 4 && program.loads[0].reg == 2);
    CHECK(program.has_shader && program.shader == 0x1230 && program.inputs.empty());

    const auto pixel = w.small({0x0E40'0900, 0, 0, 0, 1, 2, 3, 4}, {0x0700'0012, 0x0704'1024, 0x0700'0185});
    program = read_pds(view, pixel.at, pixel.size);
    CHECK(program.inputs.size() == 1 && program.inputs[0].iterator == 0x0E40'0900 && program.inputs[0].value_registers == 2 &&
          program.inputs[0].texture_registers == 1);
    CHECK(program.inputs[0].textured && program.inputs[0].format == 2 && (program.inputs[0].texture == TextureWords{1, 2, 3, 4}));

    const auto vertex = w.small({kGpu + 8, 0x0402, 12, 20}, {0x6780'0270, 0x2F01'81A3});
    program = read_pds(view, vertex.at, vertex.size);
    CHECK(program.loads.size() == 1 && program.loads[0].stride == 20 && program.loads[0].words == 3 && program.loads[0].reg == 4);

    // The same for numbers of 32 bits, in two halves
    const auto wide = w.small({kGpu + 8, 0x0402, 12, 20}, {0x6780'0270, 0x6781'0230, 0xF730'1030, 0x4760'6070, 0x2F01'81A3});
    program = read_pds(view, wide.at, wide.size);
    CHECK(program.loads.size() == 1 && program.loads[0].stride == 20 && program.loads[0].words == 3 && !program.loads[0].by_copy);

    for (const Words& bad : {Words{0x6780'0070, 0x6781'0030, 0x2F01'81A3}, Words{0x6780'0070, 0x6781'0230}, Words{0x6781'0030}, Words{0x9000'0000}, Words{0x0700'0009}, Words{0x0704'0103}, Words{0x0700'0004}}) {
        const auto unknown = w.small({0, 0, 0, 0}, bad);
        CHECK(throws<GpuUnknown>([&] { read_pds(view, unknown.at, unknown.size); }));
    }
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

// An instruction of a group: its other fields, each as where it starts and its value.
std::array<std::uint32_t, 2> op(unsigned group, std::initializer_list<std::pair<unsigned, std::uint64_t>> fields) {
    std::uint64_t word = std::uint64_t{group} << 59;
    for (const auto& [at, value] : fields)
        word |= value << at;
    return {static_cast<std::uint32_t>(word >> 32), static_cast<std::uint32_t>(word)};
}
constexpr unsigned kPrimary = 2, kSecondary = 3, kImmediate = 2;  // as the second and third source
// Two registers from pa(from) to o(to), both even
std::array<std::uint32_t, 2> show(unsigned to, unsigned from) { return op(0x07, {{40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 3}, {18, to / 2}, {6, from / 2}}); }

void gpu_usse_arithmetic() {
    Lab lab;
    const Words in{bits(1.0f), bits(2.0f), bits(3.0f), bits(4.0f), bits(-5.0f), bits(6.0f), bits(7.0f), bits(8.0f)};
    // o0.xyzw = pa0.xyzw
    lab.run({{0x3800'0521, 0x8F00'0000}}, in);
    CHECK(lab.out(0) == in[0] && lab.out(3) == in[3]);
    // o4.xy = pa0.xy * pa4.xy + pa2.xy (all three in order)
    lab.run({{0x0020'9184 | 0x0000'0001, 2u << 30 | 2u << 28 | 2u << 22 | 0u << 12 | 2u << 6 | 1u}}, in);
    CHECK(lab.out(4) == bits(1.0f * -5.0f + 3.0f) && lab.out(5) == bits(2.0f * 6.0f + 4.0f));
    // o0.xyzw = pa0.xyzw op pa4.xyzw, for add, multiply, minimum, maximum; the first has 3 bits for each channel
    const std::uint32_t high = 0x0800'0000 | 4u << 12 | 15u << 7 | 1u << 2 | 1u, low = 2u << 30 | 2u << 28 | 1u << 18 | 2u;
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
}

void gpu_usse_slopes() {
    Lab lab;
    std::vector<std::array<std::uint32_t, 2>> program{kStart};
    const std::uint32_t high = 0x0800'0000 | 4u << 12 | 1u << 7 | 1u;
    program.push_back({high, 2u << 30 | 2u << 28 | 3u << 12});              // o0.x: how pa0.x changes across
    program.push_back({high, 2u << 30 | 2u << 28 | 4u << 12 | 1u << 22});   // o2.x: and down
    program.push_back(kEnd);
    GpuView view = lab.w.view();
    const UsseProgram decoded = read_usse(view, lab.w.bases, lab.w.shader(program), false);
    for (unsigned n = 0; n < 64; n++)
        lab.machine.primary[0][n] = bits(static_cast<float>(n % 32) * 3.0f + static_cast<float>(n / 32) * 5.0f);
    lab.machine.run(decoded, lab.uniforms, {}, 64);
    for (unsigned n = 0; n < 64; n++)
        CHECK(lab.machine.output[0][n] == bits(3.0f) && lab.machine.output[2][n] == bits(5.0f));
}

void gpu_usse_pack_and_bits() {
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
}

void gpu_usse_blend() {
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
void gpu_usse_lanes_agree() {
    using Bank = UsseOperand::Bank;
    using Of = UsseInstruction::Factor::Of;
    std::mt19937 random(1);
    std::vector<UsseInstruction> all;
    UsseInstruction op{};
    op.target.bank = Bank::Output;
    op.source[0].bank = op.source[1].bank = Bank::Primary;
    op.operation = UsseInstruction::Operation::Blend;
    op.source[1].reg = 1;
    for (unsigned meets = 0; meets < 4; meets++)
        for (unsigned a = 0; a < 5; a++)
            for (unsigned b = 0; b < 10; b++) {
                op.colour_meets = static_cast<std::uint8_t>(meets), op.alpha_meets = static_cast<std::uint8_t>(3 - meets);
                op.colour = {UsseInstruction::Factor{static_cast<Of>(a), b % 3 == 0}, UsseInstruction::Factor{static_cast<Of>(b / 2), b % 2 == 0}};
                op.alpha = {op.colour[1], op.colour[0]};
                op.mask = b == 9 ? 6 : 15;
                all.push_back(op);
            }
    op.operation = UsseInstruction::Operation::Pack;
    op.source[1] = op.source[2] = op.source[0];
    op.source[1].reg = 2;
    op.mask = 15;
    for (const UsseFormat to : {UsseFormat::U8, UsseFormat::S8, UsseFormat::U16, UsseFormat::S16})
        for (const bool normalize : {false, true}) {
            op.to = to, op.normalize = normalize, op.from = UsseFormat::F32;
            all.push_back(op);
        }
    const float odd[] = {0.0f, -0.0f, 0.5f, -0.5f, 1.0f, 2.0f, -3.0f, 1e20f, -1e20f, INFINITY, -INFINITY, NAN, 254.5f, 255.5f, 0.00196f, 127.5f};
    auto many = std::make_unique<UsseMachine>(), one = std::make_unique<UsseMachine>();
    UsseMachine::Uniforms uniforms{};
    for (const UsseInstruction& i : all) {
        const bool floats = i.operation == UsseInstruction::Operation::Pack;
        for (unsigned reg = 0; reg < 4; reg++)
            for (unsigned n = 0; n < 64; n++)
                many->primary[reg][n] = floats ? bits(n < 16 ? odd[n] : static_cast<float>(random() % 4000) / 1000.0f - 1.5f)
                                        : n < 4 ? (n & 1 ? 0xFFFF'FFFF : 0) : static_cast<std::uint32_t>(random());
        UsseProgram program;
        program.instructions = {i};
        many->run(program, uniforms, {}, 64);
        for (unsigned n = 0; n < 64; n++) {
            for (unsigned reg = 0; reg < 4; reg++)
                one->primary[reg][0] = many->primary[reg][n], one->output[reg][0] = 0;
            one->run(program, uniforms, {}, 1);
            for (unsigned reg = 0; reg < 2; reg++)
                CHECK(one->output[reg][0] == many->output[reg][n]);
        }
        for (auto& reg : many->output)
            reg.fill(0);
    }
}

void gpu_usse_functions() {
    Lab lab;
    // o0.x of pa0.x, pa1: 1/v, 1/root, the logarithm and the power, of 2
    const auto of = [&](std::uint64_t which, std::uint64_t modifier, std::uint64_t channel, float a, float b) {
        lab.run({op(0x06, {{41, which}, {37, modifier}, {35, channel}, {32, 1}, {30, kPrimary}, {0, 1}})}, {bits(a), bits(b)});
        return std::bit_cast<float>(lab.out(0));
    };
    CHECK(of(0, 0, 0, 4.0f, 9.0f) == 0.25f && of(1, 0, 0, 4.0f, 9.0f) == 0.5f && of(2, 0, 0, 4.0f, 9.0f) == 2.0f && of(3, 0, 0, 4.0f, 9.0f) == 16.0f);
    CHECK(of(3, 0, 1, 4.0f, 3.0f) == 8.0f && of(3, 1, 0, 2.0f, 0.0f) == 0.25f && of(2, 2, 0, -8.0f, 0.0f) == 3.0f);
    // The same value for two halves
    lab.run({op(0x06, {{53, 1}, {32, 1}, {30, kPrimary}, {0, 3}})}, {bits(4.0f)});
    CHECK(lab.out(0) == 0x3400'3400);

    // o0.xy = a test of pa0.xy ? pa2.xy : pa4.xy, each channel for itself
    const auto choose = [&](std::uint64_t two, std::uint64_t one, float a, float b) {
        lab.run({op(0x07, {{54, two}, {46, 1}, {40, 5}, {39, one}, {35, 4}, {34, 1}, {32, 1}, {30, kPrimary}, {28, kPrimary}, {24, 3}, {6, 1}, {0, 2}})},
                {bits(a), bits(b), 1, 2, 3, 4});
        return lab.out(0) * 10 + lab.out(1);
    };
    CHECK(choose(0, 0, 0.0f, 1.0f) == 14 && choose(0, 1, 0.0f, 1.0f) == 32);     // zero, not zero
    CHECK(choose(1, 0, -1.0f, 0.0f) == 14 && choose(1, 1, 0.0f, 1.0f) == 14 && choose(1, 1, -1.0f, -0.0f) == 12);  // below, not above
    CHECK(choose(1, 0, 1.0f, -2.0f) == 32);
}

void gpu_usse_repeats() {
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
    lab.run({{0xFA10'0002, 0x0101'0E01}, thrice, {0xFA14'0000, 0x0101'0101}, op(0x07, {{44, 1}, {40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 3}, {18, 4}})}, in);
    const unsigned order[] = {4, 5, 6, 7, 0, 1};
    for (unsigned n = 0; n < 6; n++)
        CHECK(lab.out(n) == in[order[n]]);
    for (unsigned n = 0; n < 4; n++)
        CHECK(lab.out(8 + n) == in[n]);
    // Backwards: o4, then o2, then o0
    lab.run({{0xFA10'0000, 0xFF01'0101}, op(0x07, {{44, 2}, {40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 3}, {18, 2}})}, in);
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
    CHECK(throws<GpuUnknown>([&] { lab.run({op(0x07, {{44, 1}, {40, 5}, {35, 4}, {30, kPrimary}, {24, 15}, {18, 60}})}, in); }));  // into internal ones
}

void gpu_usse_pairs() {
    Lab lab;
    Words in(12);
    for (unsigned n = 0; n < 12; n++)
        in[n] = bits(static_cast<float>(n + 1));
    const auto keep = [](unsigned internal, unsigned from) { return op(0x07, {{40, 5}, {35, 4}, {30, kPrimary}, {24, 15}, {18, 60 + internal}, {6, from / 2}}); };
    const auto shown = op(0x07, {{40, 5}, {35, 4}, {32, 1}, {24, 15}, {18, 2}, {6, 60}});  // o4 = i0
    // i0 = pa0 * i1 and, of what i0 was, o0.xy = i0 + i2
    const std::initializer_list<std::pair<unsigned, std::uint64_t>> pair{{48, 4}, {44, 3}, {38, 4}, {34, 4}, {32, 1}, {30, kPrimary}, {18, 4}, {14, 2}, {12, 1}, {7, 7}};
    lab.run({keep(0, 0), keep(1, 4), keep(2, 8), op(0x04, pair), shown}, in);
    CHECK(lab.out(0) == bits(1.0f + 9.0f) && lab.out(1) == bits(2.0f + 10.0f));
    CHECK(lab.out(4) == bits(1.0f * 5.0f) && lab.out(6) == bits(3.0f * 7.0f) && lab.out(7) == bits(4.0f));  // three channels
    // The other way round: o0.x = 1 / pa2.x and i0.xy = i0.yx-less, by a move
    lab.run({keep(0, 4), op(0x04, {{48, 0}, {44, 7}, {42, 1}, {38, 1}, {34, 4}, {32, 1}, {30, kPrimary}, {18, 5}, {7, 3}, {0, 3}}), shown}, in);
    CHECK(lab.out(0) == bits(1.0f / 4.0f) && lab.out(4) == in[5] && lab.out(5) == in[5] && lab.out(6) == in[6]);
}

void gpu_usse_branches() {
    // Whole numbers: p0 = pa(n) - value is not above zero
    const auto not_above = [](unsigned reg, unsigned value) {
        return op(0x09, {{48, 1}, {42, 1}, {40, 1}, {30, kPrimary}, {28, kImmediate}, {18, 1}, {14, 7}, {7, reg}, {0, value}});
    };
    const auto add = [](unsigned reg, unsigned value, bool less) {  // pa(n) = pa(n) * 1 +- value
        return op(0x14, {{53, less}, {49, 1}, {48, 1}, {42, 2}, {34, 1}, {32, kPrimary}, {30, kImmediate}, {28, kImmediate}, {21, reg}, {14, reg}, {7, 1}, {0, value}});
    };
    const auto branch = [](unsigned when, int by) { return op(0x1F, {{56, when}, {38, 1}, {0, static_cast<std::uint32_t>(by) & 0xF'FFFF}}); };
    Lab lab;
    // Every lane as often as its pa0 says
    for (unsigned n = 0; n < 64; n++)
        lab.machine.primary[0][n] = n * 7 % 20;
    lab.machine.primary[1].fill(100);
    lab.run({not_above(0, 0), branch(1, 4), add(1, 2, false), add(0, 1, true), branch(0, -4), show(0, 0)}, {}, 64);
    for (unsigned n = 0; n < 64; n++)
        CHECK(lab.machine.output[0][n] == 0 && lab.machine.output[1][n] == 100 + n * 7 % 20 * 2);
    // Only some lanes, without a branch; and an end that others go past
    auto some = show(0, 2), others = show(0, 4), last = show(2, 6);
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
    lab.run({op(0x09, {{47, 1}, {42, 2}, {40, 2}, {39, 1}, {30, kPrimary}, {28, kPrimary}, {14, 2}, {0, 1}}), others}, {bits(1.0f), 0, bits(-1.0f), 0, 8, 9});
    CHECK(lab.out(0) == 8);
    CHECK(throws<GpuUnknown>([&] { lab.run({branch(0, 0)}, {}); }));   // never over
    CHECK(throws<GpuUnknown>([&] { lab.run({branch(0, -9)}, {}); }));  // before its start
}

void gpu_usse_memory() {
    Lab lab;
    const std::uint32_t at = lab.w.put({10, 11, 12, 13, 14});
    // pa4 and pa5 from the address in pa0, one word on; the hardware adds another unless it is told not to
    const auto load = [](unsigned plain) {
        return op(0x1D, {{53, plain}, {49, 1}, {48, 1}, {44, 1}, {39, 1}, {34, 1}, {30, kImmediate}, {28, kImmediate}, {21, 4}, {7, 1}});
    };
    lab.run({load(0), show(0, 4)}, {at});
    CHECK(lab.out(0) == 12 && lab.out(1) == 13);
    lab.run({load(1), show(0, 4)}, {at});
    CHECK(lab.out(0) == 11 && lab.out(1) == 12);
    GpuView view = lab.w.view();
    const UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader({kStart, load(1), kEnd}), false);
    CHECK(throws<GpuUnknown>([&] { lab.machine.run(program, lab.uniforms, {}, 1); }));  // a pixel's
}

void gpu_usse_textures() {
    // A texture whose nearest pixel, or the mean of four, tells how it was read
    Lab lab;
    Texture texture;
    texture.width = texture.height = 2;
    texture.smooth_small = true;
    texture.u = texture.v = Texture::Outside::Clamp;
    texture.pixels = {0xFF, 0, 0, 0};
    const auto red = [&](std::uint64_t halves, std::uint64_t detail, const Words& primary) {
        GpuView view = lab.w.view();
        const auto sample = op(0x1C, {{42, 1}, {40, detail}, {39, 1}, {35, halves}, {34, 1}, {30, kSecondary}, {28, kPrimary}, {21, 6}, {0, detail ? 1 : 0}});
        const UsseProgram program = read_usse(view, lab.w.bases, lab.w.shader({kStart, sample, show(0, 6), kEnd}), false);
        for (std::size_t n = 0; n < primary.size(); n++)
            lab.machine.primary[n].fill(primary[n]);
        lab.machine.run(program, lab.uniforms, {&texture}, 1);
        return lab.out(0) & 255;
    };
    const float middle = 0.4999f;
    CHECK(red(0, 0, {bits(middle), bits(middle)}) == 255);                    // nothing says that it is small
    CHECK(red(0, 2, {bits(middle), bits(middle), bits(0.0f)}) == 255);        // the level
    CHECK(red(0, 2, {bits(middle), bits(middle), bits(1.0f)}) == 64);
    CHECK(red(0, 3, {bits(middle), bits(middle), 0, 0, 0, 0}) == 255);        // the slopes
    CHECK(red(0, 3, {bits(middle), bits(middle), 0, 0, 0, bits(0.6f)}) == 64);
    const std::uint32_t half = to_half(0.499f);
    CHECK(red(1, 2, {half << 16 | half, 0, 0x3C00}) == 64);
}

void gpu_usse_unknown() {
    Lab lab;
    for (const std::array<std::uint32_t, 2>& bad : {std::array<std::uint32_t, 2>{0xB800'0000, 0}, {0xF900'0000, 0}, {0x3F00'0521, 0x8F00'0000},
                                                   {0x3800'0721, 0x8F00'0000}, {0x0020'9385, 0}, {0xFB27'5000, 0}})
        CHECK(throws<GpuUnknown>([&] { lab.run({bad}, {}); }));
    // No end
    GpuView view = lab.w.view();
    const std::uint32_t name = lab.w.shader(std::vector<std::array<std::uint32_t, 2>>(5000, {0xF800'0140, 0}));
    CHECK(throws<GpuUnknown>([&] { read_usse(view, lab.w.bases, name, false); }));
}

// The words of a texture: its type, format, size, address and the order of its channels.
TextureWords texture_words(std::uint32_t type, std::uint32_t format, unsigned width, unsigned height, std::uint32_t at, std::uint32_t swizzle = 0) {
    const std::uint32_t size = type == 0 ? static_cast<std::uint32_t>(std::countr_zero(width)) << 16 | static_cast<std::uint32_t>(std::countr_zero(height))
                                         : (width - 1) << 12 | (height - 1);
    return {format & 0x80 ? 0x8000'0000 : 0, type << 29 | (format & 0x1F) << 24 | size, at, 0x8000'0000 | swizzle << 28};
}

void gpu_texture_layouts() {
    World w;
    GpuView view = w.view();
    TextureCache cache;
    Words pixels(64 * 64);
    for (std::uint32_t n = 0; n < pixels.size(); n++)
        pixels[n] = 0xFF00'0000 | n;
    const std::uint32_t at = w.put(pixels);
    const Texture& linear = cache.get(view, texture_words(3, 0x0C, 60, 10, at));  // lines of 64
    CHECK(linear.width == 60 && linear.height == 10 && linear.pixel(5, 3) == pixels[3 * 64 + 5]);
    const Texture& tiled = cache.get(view, texture_words(4, 0x0C, 64, 64, at));
    CHECK(tiled.pixel(33, 34) == pixels[3 * 1024 + 2 * 32 + 1]);
    const Texture& swizzled = cache.get(view, texture_words(0, 0x0C, 16, 4, at));
    CHECK(swizzled.width == 16 && swizzled.height == 4);
    CHECK(swizzled.pixel(0, 1) == pixels[1] && swizzled.pixel(1, 0) == pixels[2] && swizzled.pixel(2, 3) == pixels[13] && swizzled.pixel(4, 0) == pixels[16]);
    // The same words give the same texture until the memory changes, which is looked at once a scene.
    w.memory().set_word(at + 4, 7);
    CHECK(cache.get(view, texture_words(3, 0x0C, 60, 10, at)).pixel(1, 0) == pixels[1]);
    cache.next_scene();
    CHECK(cache.get(view, texture_words(3, 0x0C, 60, 10, at)).pixel(1, 0) == 7);
}

void gpu_texture_formats() {
    World w;
    GpuView view = w.view();
    const auto first = [&](std::uint32_t format, std::uint32_t swizzle, const Words& data) {
        TextureCache cache;
        return cache.get(view, texture_words(3, format, 8, 4, w.put(data), swizzle)).pixel(0, 0);
    };
    Words data(64, 0);
    data[0] = 0x4433'2211;
    CHECK(first(0x0C, 0, data) == 0x4433'2211 && first(0x0C, 1, data) == 0x4411'2233 && first(0x0C, 4, data) == 0xFF33'2211);
    CHECK(first(0x00, 7, data) == 0x11FF'FFFF && first(0x00, 3, data) == 0x1111'1111 && first(0x07, 2, data) == 0x2211'1111);
    data[0] = 0xF81F;
    CHECK(first(0x05, 0, data) == 0xFFFF'00FF);
    data[0] = 0x4321;
    CHECK(first(0x02, 0, data) == 0x4433'2211);
    // A block of 4 x 4: red and blue, and two between them
    data[0] = 0x001F'F800;
    data[1] = 0xE4;  // the first four pixels take one each
    TextureCache cache;
    const Texture& t = cache.get(view, texture_words(3, 0x85, 8, 4, w.put(data)));
    CHECK(t.pixel(0, 0) == 0xFF00'00FF && t.pixel(1, 0) == 0xFFFF'0000 && t.pixel(2, 0) == 0xFF55'00AA && t.pixel(3, 0) == 0xFFAA'0055);
    CHECK(throws<GpuUnknown>([&] { first(0x16, 0, data); }));

    // 16-bit floats: 1, 2, -0.5 and 0.25, and between two pixels of them
    using Four = std::array<float, 4>;
    data = Words(64, 0);
    data[0] = 0x4000'3C00;
    data[1] = 0x3400'B800;
    const auto floats = [&](std::uint32_t format, std::uint32_t swizzle, float u) {
        TextureCache kept;
        TextureWords words = texture_words(3, format, 8, 4, w.put(data), swizzle);
        words[0] |= u > 0.1f ? 0x1000 : 0;  // smooth
        float out[4][64];
        const float v = 0.125f;
        kept.get(view, words).sample(&u, &v, nullptr, out, 1);
        return Four{out[0][0], out[1][0], out[2][0], out[3][0]};
    };
    CHECK(floats(0x1B, 0, 0) == (Four{1, 2, -0.5f, 0.25f}) && floats(0x1B, 1, 0) == (Four{-0.5f, 2, 1, 0.25f}));
    CHECK(floats(0x1B, 2, 0) == (Four{0.25f, -0.5f, 2, 1}) && floats(0x1B, 3, 0) == (Four{2, -0.5f, 0.25f, 1}) && floats(0x1B, 6, 0) == (Four{0.25f, -0.5f, 2, 1}));
    CHECK(floats(0x1B, 0, 0.125f) == (Four{0.5f, 1, -0.25f, 0.125f}));
    CHECK(floats(0x0B, 0, 0) == (Four{1, 0, 0, 0}) && floats(0x0B, 2, 0) == (Four{1, 1, 1, 1}) && floats(0x0B, 4, 0) == (Four{1, 1, 1, 0}) && floats(0x0B, 6, 0) == (Four{0, 0, 0, 1}));
}

void gpu_texture_planes() {
    World w;
    GpuView view = w.view();
    // 16 x 4: Y is 100, 101 and so on; Cb is 128 and 130 for the first squares, Cr is 128, 128, 138.
    Bytes data(16 * 4 * 3 / 2, 128);
    for (unsigned n = 0; n < 64; n++)
        data[n] = static_cast<std::uint8_t>(100 + n);
    data[64 + 1] = 130;
    data[64 + 16 + 2] = 138;
    Words words(data.size() / 4);
    for (std::size_t n = 0; n < words.size(); n++)
        words[n] = rd32(data, 4 * n);
    const std::uint32_t at = w.put(words);
    TextureCache cache;
    CHECK(throws<GpuUnknown>([&] { cache.get(view, texture_words(3, 0x91, 16, 4, at)); }));
    // Red Y + 2 Cr, green Y - Cr, blue Y + 2 Cb, with 128 as the middle; the second one only has Y.
    const auto two = [](int low, int high, unsigned bits) { return (static_cast<std::uint32_t>(low) & ((1u << bits) - 1)) | (static_cast<std::uint32_t>(high) & ((1u << bits) - 1)) << 16; };
    cache.conversions = {{{two(512, 512, 12), two(512, 0, 12), two(0, 1024, 12), two(1024, -512, 12), two(0, -512, 13), two(256, -512, 13)},
                          {two(512, 512, 12), two(512, 0, 12), 0, 0, 0, 0}}};
    const Texture& t = cache.get(view, texture_words(3, 0x91, 16, 4, at));
    CHECK(t.pixel(0, 0) == 0xFF64'6464 && t.pixel(1, 1) == 0xFF75'7575);
    CHECK(t.pixel(2, 0) == 0xFF6A'6666 && t.pixel(3, 1) == 0xFF7B'7777 && t.pixel(2, 2) == 0xFF86'8686);
    CHECK(t.pixel(4, 0) == 0xFF68'5E7C);
    CHECK(cache.get(view, texture_words(3, 0x91, 16, 4, at, 1)).pixel(4, 0) == 0xFF7C'6868);
    CHECK(cache.get(view, texture_words(3, 0x91, 16, 4, at, 2)).pixel(4, 0) == 0xFF68'6868);
    cache.conversions[0] = cache.conversions[1];
    CHECK(cache.get(view, texture_words(3, 0x91, 16, 4, at)).pixel(4, 0) == 0xFF68'6868);
    CHECK(throws<GpuUnknown>([&] { cache.get(view, texture_words(3, 0x91, 8, 4, at)); }));
}

void gpu_texture_sampling() {
    Texture t;
    t.width = t.height = 2;
    t.pixels = {0, 255, 255, 0};  // red, in a chequered pattern
    float out[4][64];
    const float u[4] = {0.25f, 0.75f, 0.5f, 1.25f}, v[4] = {0.25f, 0.25f, 0.5f, 0.25f};
    t.sample(u, v, nullptr, out, 4);
    CHECK(out[0][0] == 0.0f && out[0][1] == 1.0f && out[0][2] == 0.0f && out[0][3] == 0.0f);
    t.smooth_large = true;
    t.u = Texture::Outside::Clamp;
    t.sample(u, v, nullptr, out, 4);
    CHECK(out[0][0] == 0.0f && out[0][1] == 1.0f && std::fabs(out[0][2] - 0.5f) < 1e-6f && out[0][3] == 1.0f);
}

// Eight pixels at once are the same as each alone, wherever they are and whatever is outside.
void gpu_texture_eight_agree() {
    using Outside = Texture::Outside;
    std::mt19937 random(1);
    float u[64], v[64], levels[64], many[4][64], one[4][64];
    for (const auto& [width, height] : {std::pair{8u, 4u}, std::pair{5u, 3u}, std::pair{1u, 1u}, std::pair{960u, 544u}})
        for (const Outside outside : {Outside::Repeat, Outside::Mirror, Outside::Clamp, Outside::MirrorOnce})
            for (unsigned kind = 0; kind < 8; kind++) {
                Texture t;
                t.width = width, t.height = height;
                t.u = outside, t.v = kind & 4 ? Outside::Clamp : outside;
                t.smooth_large = kind & 1, t.smooth_small = kind & 2;
                for (unsigned n = 0; n < width * height; n++)
                    if (kind == 7)
                        t.floats.push_back({static_cast<float>(random() % 1000) / 7.0f, 1.0f, -0.0f, static_cast<float>(n)});
                    else
                        t.pixels.push_back(static_cast<std::uint32_t>(random()));
                for (unsigned n = 0; n < 64; n++) {
                    u[n] = static_cast<float>(random() % 8000) / 1000.0f - 4.0f;
                    v[n] = static_cast<float>(random() % 8000) / 1000.0f - 4.0f;
                    levels[n] = n < 16 ? 1.0f : n < 32 ? static_cast<float>(n % 2) : -1.0f;
                }
                u[0] = NAN, v[1] = NAN, u[2] = INFINITY, v[3] = -INFINITY, u[4] = 1e9f, v[5] = -1e9f, u[6] = 1.0f, u[7] = -1.0f, u[8] = 0.0f, v[9] = -0.0f, u[10] = 0.5f;
                u[34] = NAN, v[35] = -1e9f;
                t.sample(u, v, levels, many, 64);
                for (unsigned n = 0; n < 64; n++) {
                    t.sample(u + n, v + n, levels + n, one, 1);
                    for (unsigned c = 0; c < 4; c++)
                        CHECK(bits(one[c][0]) == bits(many[c][n]));
                }
            }
}

// A texture whose memory changed is taken apart anew, with its smaller copies and its palette.
void gpu_texture_changes() {
    World w;
    GpuView view = w.view();
    TextureCache cache;
    TextureWords words = texture_words(3, 0x0C, 8, 8, w.put(Words(64 + 32, 1)));
    words[0] |= 1 << 17;
    for (const std::uint32_t shade : {1u, 7u, 9u}) {
        for (std::uint32_t n = 0; n < 96; n++)
            w.memory().set_word((words[2] & ~3u) + 4 * n, shade + (n >= 64));
        cache.next_scene();
        const Texture& t = cache.get(view, words);
        CHECK(t.pixels == std::vector<std::uint32_t>(64, shade) && t.smaller.size() == 1);
        CHECK(t.smaller[0].pixels == std::vector<std::uint32_t>(16, shade + 1) && t.smaller[0].floats.empty() && t.smaller[0].width == 4);
    }
}

void gpu_texture_levels() {
    // 16 x 8 pixels and behind them their copies of 8 x 4, 4 x 2 and 2 x 1, each of one shade of red
    World w;
    GpuView view = w.view();
    const auto shades = [&](std::uint32_t type, std::uint32_t filters, unsigned count) {
        Words pixels;
        for (unsigned n = 0; n < count; n++) {
            const unsigned wide = type == 3 ? std::max(16u >> n, 8u) : 16u >> n;  // lines of at least 8
            pixels.resize(pixels.size() + wide * (8u >> n), 51 * (n + 1));
        }
        TextureWords words = texture_words(type, 0x0C, 16, 8, w.put(pixels));
        words[0] |= (count - 1) << 17 | filters;
        TextureCache cache;
        const Texture& t = cache.get(view, words);
        CHECK(t.asks_level() && t.smaller.size() == count - 1);
        const float at[6] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}, levels[6] = {-1.0f, 0.0f, 0.4f, 1.75f, 9.0f, NAN};
        float out[4][64];
        t.sample(at, at, levels, out, 6);
        std::array<int, 6> tenths{};  // of a level: 0 is the largest picture
        for (unsigned n = 0; n < 6; n++)
            tenths[n] = static_cast<int>(std::lround((out[0][n] * 5.0f - 1.0f) * 100.0f));
        return tenths;
    };
    constexpr std::uint32_t kNoBias = 31u << 21, kMixes = 0x200;
    for (const std::uint32_t type : {0u, 3u}) {
        CHECK((shades(type, kNoBias, 4) == std::array<int, 6>{0, 0, 0, 200, 300, 0}));
        CHECK((shades(type, kNoBias | kMixes, 4) == std::array<int, 6>{0, 0, 40, 175, 300, 0}));
    }
    CHECK(shades(0, kNoBias, 2)[4] == 100);

    // How large it is shown: the longer of the ways to the next pixel and to the next line, and what is added
    Texture t;
    t.width = 16, t.height = 8;
    CHECK(t.level(1.0f / 16, 0, 0, 1.0f / 8) == 0.0f && t.level(1.0f / 16, 0, 0, 4.0f / 8) == 2.0f && t.level(2.0f / 16, 0, 0, 0) == 1.0f);
    CHECK(std::fabs(t.level(3.0f / 16, 4.0f / 8, 0, 0) - std::log2(5.0f)) < 1e-5f);
    t.bias = 0.5f;
    CHECK(t.level(1.0f / 16, 0, 0, 0) == 0.5f);

    const auto stops = [&](std::uint32_t type, unsigned width, std::uint32_t more, std::uint32_t last) {
        TextureWords words = texture_words(type, 0x0C, width, 8, w.put(Words(4096)));
        words[0] |= more, words[3] |= last;
        TextureCache cache;
        return throws<GpuUnknown>([&] { cache.get(view, words); });
    };
    CHECK(!stops(3, 20, 15 << 17, 0) && !stops(3, 16, 1 << 17, 0) && !stops(3, 20, 1 << 17, 0) && stops(4, 32, 1 << 17, 0) && stops(3, 16, 5 << 17, 0) && !stops(3, 16, 1 << 17, 0x0400'0000));
}

// A scene: a black background, and triangles of three vertices {x, y, z, w, r, g, b, a}.
struct Scene : World {
    static constexpr unsigned kWidth = 80, kHeight = 48;
    Renderer renderer{bus};
    std::uint32_t picture = put(Words(kWidth * kHeight, 0x1234'5678), 4096);
    std::uint32_t front = 0x00C0'0000 | 0x10'0000;  // nearer or as near passes; the depth stays
    std::uint32_t cull = 0, format = 0x1'0000;
    std::uint32_t samples = 0, places = 0x88, mean = 0;  // one in the middle of each pixel
    std::array<std::uint32_t, 2> clip{0, 0};
    // What a vertex has, and which of it is the pixels' colour: at first four values as colour 0
    std::uint32_t outputs = 8u << 24 | 0x1800, coordinates = 0, halves = 0, colour = 0xA;
    // What a pixel is given instead, how, and its program
    std::uint32_t iterator = 0, iterate = 0x0700'0052;
    std::vector<std::array<std::uint32_t, 2>> pixels{kStart, {0x40A0'0A3E, 0xA01D'8000}, {0x8084'8ADD, 0x9000'0000}};
    Words stream;

    void draw(const Words& vertices, const Words& indices, std::uint32_t shape = 0) {
        // For the pixels: colour 0 as four 16-bit floats, made into bytes, laid over what is there
        const auto nothing = small({}, {});
        const std::uint32_t shade = shader(pixels);
        const auto pixel = small({iterator ? iterator : 0x2EC0'000F | colour << 12, 0, 0, 0, shade, 0, 0, 0}, {iterate, 0x0704'0185});
        const std::uint32_t block = put({1u << 0 | 1u << 6 | 1u << 7 | 1u << 8 | 1u << 10 | 1u << 12 | 1u << 14 | 1u << 15, front, nothing.at >> 4 | nothing.size << 27, 0,
                                         pixel.at >> 4 | pixel.size << 27, clip[0], clip[1], bits(kWidth / 2.0f), bits(kWidth / 2.0f), bits(kHeight / 2.0f),
                                         bits(kHeight / -2.0f), bits(0.5f), bits(0.5f), outputs, cull, coordinates, halves});
        const auto state = small({block, 16, 0, 0}, {0x0700'0103});
        stream.insert(stream.end(), {0x4000'0000 | state.at >> 4, state.size << 27 | 0x2000});
        // For the vertices: their eight registers as they are
        const std::uint32_t copy = shader({kStart, {0x3800'0521, 0x8F00'0000}, {0x3800'0521, 0x8F08'0080}, kEmitVertex});
        const auto fetch = small({put(vertices), 7, 32, 0, copy, 0, 0, 0}, {0x6780'0070, 0x2F01'81A3, 0x0304'0185});
        stream.insert(stream.end(), {0x81C0'0000 | shape << 26 | static_cast<std::uint32_t>(indices.size()), put(indices), 0x0100'0000, 0, fetch.at >> 4, 0x100 | fetch.size});
    }
    // The last that was drawn, but so many times: its places by the vertex and its colours by the copy
    void repeat(const Words& vertices, const Words& colours, std::uint32_t indices) {
        const std::uint32_t copy = shader({kStart, {0x3800'0521, 0x8F00'0000}, {0x3800'0521, 0x8F08'0080}, kEmitVertex});
        const auto fetch = small({put(vertices), 3, 32, 16, put(colours), 3 | 4 << 8, 0, 0, copy, 0, 0, 0},
                                 {0x6780'0070, 0x2F01'81A3, 0x6782'0270, 0x2F05'81A3, 0x0308'0185});
        std::uint32_t* const words = &stream[stream.size() - 6];
        words[0] += indices * (static_cast<std::uint32_t>(colours.size()) / 4 - 1);
        words[3] = indices;
        words[4] = fetch.at >> 4;
        words[5] = 0x100 | fetch.size;
    }
    std::uint32_t at(unsigned x, unsigned y) { return memory().word(picture + 4 * (y * kWidth + x)); }
    Renderer::Command command() {
        stream.push_back(0xC000'0000);
        const std::uint32_t black = shader({kStart, {0x5005'0609, 2u << 28 | 1u << 14 | 0x7F}});
        const auto nothing = small({}, {}), background = small({black, 0, 0, 0}, {0x0700'0185});
        const std::array<std::uint32_t, 6> surface{format, picture, kWidth / 2 - 1, 0, 0, (kWidth - 1) | (kHeight - 1) << 12};
        std::vector<std::array<std::uint32_t, 2>> end{kStart};
        for (std::uint32_t n = 0; n < 6; n++)
            end.push_back({0xFCA0'0000 | (surface[n] >> 21 & 31) << 4 | (surface[n] >> 26) << 12, n << 21 | (surface[n] & 0x1F'FFFF)});
        end.push_back({0xFB24'0000, 0x0120'0082 | mean});
        Words details(48, 0);
        details[32] = bits(1.0f);
        details[39] = put({shader(end), 0, 0, 0});
        details[40] = 1;
        Renderer::Command c{};
        c[1] = 3;
        c[2] = nothing.at >> 4 | nothing.size << 27;
        c[4] = background.at >> 4 | background.size << 27;
        c[16] = put(details);
        c[19] = 1;
        c[148] = put(stream);
        c[142] = samples;
        c[160] = (kWidth - 1) | (kHeight - 1) << 12;
        c[165] = places;
        stream.clear();
        return c;
    }
    void render() {
        const Renderer::Command c = command();
        renderer.geometry(kDirectory, c, bases);
        renderer.scene(kDirectory, c, bases);
    }
};

Words corner(float x, float y, float z, float w, float r, float g, float b, float a) {
    return {bits(x), bits(y), bits(z), bits(w), bits(r), bits(g), bits(b), bits(a)};
}
Words corners(std::initializer_list<Words> all) {
    Words out;
    for (const Words& v : all)
        out.insert(out.end(), v.begin(), v.end());
    return out;
}
// A rectangle over part of the screen, all of one colour and depth.
Words sheet(float left, float bottom, float right, float top, float z, float r, float g, float b, float a) {
    return corners({corner(left, bottom, z, 1, r, g, b, a), corner(right, bottom, z, 1, r, g, b, a), corner(left, top, z, 1, r, g, b, a), corner(right, top, z, 1, r, g, b, a)});
}

void gpu_picture() {
    Scene s;
    s.draw(sheet(-1, -1, 0, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);  // the left half red, as a strip
    s.draw(sheet(0, 0, 1, 1, 0, 0, 0, 1, 0.5f), {0, 1, 2, 2, 1, 3});  // the upper right quarter blue, by half
    s.render();
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++) {
            const std::uint32_t p = s.at(x, y);
            CHECK(p == (x < 40 ? 0xFF00'00FF : y < 24 ? 0xFF80'0000 : 0xFF00'0000));  // each pixel once, up to its edge
        }
    CHECK(s.memory().word(s.picture + 4 * s.kWidth * s.kHeight) != 0xFF00'0000);
    // Nothing is left of it for the next scene
    s.render();
    CHECK(s.at(0, 0) == 0xFF00'0000);
}

void gpu_picture_copies() {
    // The same six indices three times, blended by half: each copy has its own colour, and the last is on top
    Scene s;
    const Words left = sheet(-1, -1, 0, 1, 0, 0, 0, 0, 0);
    s.draw(left, {0, 1, 2, 2, 1, 3});
    s.repeat(left, {bits(1.0f), 0, 0, bits(1.0f), 0, bits(1.0f), 0, bits(1.0f), 0, 0, bits(1.0f), bits(0.5f)}, 6);
    s.render();
    CHECK(s.at(5, 5) == 0xFF80'7F00 && s.at(60, 5) == 0xFF00'0000);
    s.draw(left, {0, 1, 2, 3}, 3);
    s.repeat(left, Words(8, bits(1.0f)), 4);
    CHECK(throws<GpuUnknown>([&] { s.render(); }));  // copies of a strip
}

void gpu_picture_samples() {
    const auto four = [](Scene& s) { s.samples = 0xC000'0000, s.places = 0xEAA2'6E26, s.mean = 0x40'0000; };  // at x = 6, 14, 2 and 10 sixteenths
    const auto across = [](float pixels) { return pixels / 40.0f - 1.0f; };
    for (const auto [edge, red] : {std::pair{10.25f, 0x40u}, {10.5f, 0x80u}, {10.75f, 0xBFu}, {11.0f, 0xFFu}}) {
        Scene s;
        four(s);
        s.draw(sheet(-1, -1, across(edge), 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        s.render();
        CHECK(s.at(9, 20) == 0xFF00'00FF && s.at(10, 20) == (0xFF00'0000 | red) && s.at(11, 20) == 0xFF00'0000);
    }
    {
        // Each sample has its own depth, and its own colour under what is laid over it
        Scene s;
        four(s);
        s.front = 0x00C0'0000;  // the depth is kept
        s.draw(sheet(-1, -1, across(10.5f), 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        s.draw(sheet(-1, -1, 1, 0, 0.5f, 0, 1, 0, 1), {0, 1, 2, 3}, 3);         // behind it, in the lower half
        s.draw(sheet(-1, -1, 1, 1, -0.5f, 0, 0, 1, 0.5f), {0, 1, 2, 3}, 3);     // before all, by half
        s.render();
        CHECK(s.at(10, 10) == 0xFF80'0040 && s.at(9, 10) == 0xFF80'007F && s.at(11, 10) == 0xFF80'0000);
        CHECK(s.at(10, 40) == 0xFF80'4040 && s.at(9, 40) == 0xFF80'007F && s.at(11, 40) == 0xFF80'7F00);
    }
    const auto stops = [&](std::uint32_t samples, std::uint32_t places, std::uint32_t mean) {
        Scene s;
        s.samples = samples, s.places = places, s.mean = mean;
        return throws<GpuUnknown>([&] { s.render(); });
    };
    CHECK(stops(0x8000'0000, 0xEAA2'6E26, 0x40'0000) && stops(0xC000'0000, 0xEAA2'6E26, 0) && stops(0, 0x88, 0x40'0000) && stops(0, 0x84, 0) && !stops(0, 0x88, 0));
}

void gpu_picture_interpolates() {
    // Red grows from left to right: evenly on a flat sheet, and not on one that leads away
    for (const float far : {1.0f, 3.0f}) {
        Scene s;
        s.draw(corners({corner(-1, -1, 0, 1, 0, 0, 0, 1), corner(far, -far, 0, far, 1, 0, 0, 1), corner(-1, 1, 0, 1, 0, 0, 0, 1), corner(far, far, 0, far, 1, 0, 0, 1)}), {0, 1, 2, 2, 1, 3});
        s.render();
        for (unsigned x = 0; x < s.kWidth; x += 7) {
            const float across = (static_cast<float>(x) + 0.5f) / s.kWidth, value = across / far / ((1 - across) + across / far);
            const int red = static_cast<int>(s.at(x, 20) & 0xFF);
            CHECK(std::abs(red - static_cast<int>(std::lround(value * 255))) <= 1);
        }
    }
}

void gpu_picture_coordinates() {
    // The same vertices, with their last values as texture coordinates of other kinds
    struct {
        std::uint32_t outputs, coordinates, colour, picture;
    } const cases[] = {{8u << 24 | 0x1000, 7, 0, 0xFF66'3300},       // four values
                       {7u << 24 | 0x1000, 3 << 6, 0, 0xFFFF'8000},  // three, and the fourth is one
                       {8u << 24 | 0x1000, 1 | 1 << 3, 1, 0xFF00'66FF},   // twice two, and the pixels take the second
                       {9u << 24 | 0x1900, 0, 0xA, 0xFF66'3300}};    // a size for points, which these are not
    for (const auto& c : cases) {
        Scene s;
        s.outputs = c.outputs, s.coordinates = c.coordinates, s.colour = c.colour;
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0.5f, 1, 0.4f), {0, 1, 2, 3}, 3);
        s.render();
        if (s.at(40, 20) != c.picture)
            std::printf("  %x %x: %08x\n", c.outputs, c.coordinates, s.at(40, 20));
        CHECK(s.at(40, 20) == c.picture);
    }
    // Coordinates kept as 16-bit floats: a little less than a half becomes one
    for (const std::uint32_t halves : {0u, 1u, 2u}) {
        Scene s;
        s.outputs = 8u << 24 | 0x1000, s.coordinates = 7 << 3, s.halves = halves;
        s.iterator = 0x0EC0'000F, s.iterate = 0x0700'0032, s.pixels = {kStart, {0x40A4'0C3D, 0xA01D'8002}};
        s.draw(sheet(-1, -1, 1, 1, 0, 0.49999f, 0.49999f, 0.49999f, 0.49999f), {0, 1, 2, 3}, 3);
        s.render();
        CHECK(s.at(40, 20) == (halves == 2 ? 0x8080'8080 : 0x7F7F'7F7F));
    }
    {
        Scene s;
        s.halves = 1u << 10;
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { s.render(); }));
    }
    Scene s;
    s.outputs = 8u << 24 | 0x1000, s.coordinates = 2, s.colour = 0;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    CHECK(throws<GpuUnknown>([&] { s.render(); }));
}

void gpu_picture_formats() {
    // The same colour as 32-bit floats and as bytes; and where on the screen the pixel is
    const struct {
        std::uint32_t iterator, iterate;
        std::array<std::uint32_t, 2> shade;
        std::uint32_t picture;
    } cases[] = {{0x0ED0'A00F, 0x0700'0032, {0x40A4'0C3D, 0xA01D'8002}, 0x80FF'6633},
                 {0x0EC0'A00F, 0x0700'0002, {0x5004'0001, 0xA000'0000}, 0x80FF'6633},
                 {0x0E40'D00F, 0x0700'0012, {0x40A4'0C3D, 0xA009'0002}, 0x1529'1529}};
    for (const auto& c : cases) {
        Scene s;
        s.iterator = c.iterator, s.iterate = c.iterate, s.pixels = {kStart, c.shade};
        s.draw(sheet(-1, -1, 1, 1, 0, 0.2f, 0.4f, 1, 0.5f), {0, 1, 2, 3}, 3);
        s.render();
        if (s.at(40, 20) != c.picture)
            std::printf("  %x: %08x\n", c.iterator, s.at(40, 20));
        CHECK(s.at(40, 20) == c.picture);
    }
    // A picture of 16-bit floats, eight bytes a pixel: the same colour in the four orders
    const std::uint32_t orders[4][2] = {{0x3400'0000, 0x3800'3C00}, {0x3400'3C00, 0x3800'0000}, {0x3C00'3800, 0x0000'3400}, {0x0000'3800, 0x3C00'3400}};
    for (std::uint32_t n = 0; n < 4; n++) {
        Scene s;
        s.format = 0x0101'0000 | n << 20;
        s.picture = s.put(Words(Scene::kWidth * Scene::kHeight * 2, 0), 4096);
        s.pixels = {kStart, {0x5000'0001, 0xA000'0000}, {0x5004'0001, 0xA020'0081}};
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0.25f, 1, 0.5f), {0, 1, 2, 3}, 3);
        s.render();
        const std::uint32_t at = s.picture + 8 * (20 * Scene::kWidth + 40);
        if (s.memory().word(at) != orders[n][0] || s.memory().word(at + 4) != orders[n][1])
            std::printf("  %u: %08x %08x\n", n, s.memory().word(at), s.memory().word(at + 4));
        CHECK(s.memory().word(at) == orders[n][0] && s.memory().word(at + 4) == orders[n][1]);
    }
    // Too few registers, a fixed-point value, a depth
    for (const auto& [iterator, iterate] : {std::pair{0x0ED0'A00Fu, 0x0700'0012u}, {0x1EC0'A00Fu, 0x0700'0032u}, {0x0E80'D00Fu, 0x0700'0022u}}) {
        Scene s;
        s.iterator = iterator, s.iterate = iterate;
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 1, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { s.render(); }));
    }
}

void gpu_picture_depth_and_clip() {
    Scene s;
    s.front = 0x0040'0000;  // nearer passes, and is kept
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.draw(sheet(-1, -1, 1, 1, 0.5f, 0, 1, 0, 1), {0, 1, 2, 3}, 3);   // behind it
    s.draw(sheet(-1, -1, 0, 1, -0.5f, 0, 0, 1, 1), {0, 1, 2, 3}, 3);  // before it, on the left
    s.clip = {0x8000'0000 | 2u << 16 | 2, 1u << 16 | 1};              // only the third tile of the second row
    s.front = 0x01C0'0000 | 0x10'0000;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 1, 1, 1), {0, 1, 2, 3}, 3);
    s.cull = 1;
    s.clip = {0, 0};
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 1, 1, 1), {0, 1, 2}, 0);  // turns away or not, by the order of its corners
    s.cull = 2;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 1, 1, 1), {0, 2, 1}, 0);
    s.render();
    CHECK(s.at(10, 47) == s.at(10, 40));
    CHECK(s.at(70, 40) == 0xFFFF'FFFF && s.at(39, 0) == 0xFFFF'0000 && s.at(40, 0) == 0xFF00'00FF && s.at(63, 10) == 0xFF00'00FF);
}

void gpu_picture_behind_the_eye() {
    // One corner is behind the eye: from the two others the triangle widens downwards without end.
    Scene s;
    s.draw(corners({corner(-1, 0, 0, 1, 1, 0, 0, 1), corner(1, 0, 0, 1, 1, 0, 0, 1), corner(0, -1, 0, -0.5f, 1, 0, 0, 1)}), {0, 1, 2});
    s.render();
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++)
            CHECK(s.at(x, y) == (y < s.kHeight / 2 ? 0xFF00'0000 : 0xFF00'00FF));
}

void gpu_picture_unknown() {
    for (const std::uint32_t front : {0x00C0'0800u, 0x00C0'4000u, 0x00C0'8000u, 0x06C0'0000u}) {
        Scene s;
        s.front = front;
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { s.render(); }));
    }
    Scene s;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 1);  // lines
    CHECK(throws<GpuUnknown>([&] { s.render(); }));
    Scene other;
    Renderer::Command c = other.command();
    c[142] = 2;
    other.renderer.geometry(kDirectory, c, other.bases);
    CHECK(throws<GpuUnknown>([&] { other.renderer.scene(kDirectory, c, other.bases); }));
    c[19] = 9;
    CHECK(throws<GpuUnknown>([&] { other.renderer.scene(kDirectory, c, other.bases); }));
}
// The registers, and the commands that the driver gives to the program that does not run here.
void gpu_microkernel() {
    World w;
    Diagnostics diag;
    Picoseconds now = 0;
    Sgx gpu(w.bus, diag, [&] { return now; });
    bool line = false;
    gpu.on_interrupt = [&](bool level) { line = level; };
    GpuMemory memory = w.memory();
    const std::uint32_t host = w.put(Words(16)), ring = w.put(Words(2)), commands = w.put(Words(8 * 256));
    const std::uint32_t control = w.put(Words(64)), program = w.put({0, 0, 0, 0, control});
    memory.set_word(control + 0x04, host);
    memory.set_word(control + 0x08, ring);
    memory.set_word(control + 0xB4, commands);
    gpu.write(0xC84, 4, kDirectory);
    gpu.write(0xA68, 4, program);
    CHECK(gpu.read(0xB10, 4) == 0);
    for (Addr core = 1; core < 6; core++)
        CHECK(gpu.read(core * 0x4000 + 8, 4) == 0);  // no clock is on, asked before the power goes
    gpu.write(0x8AC0, 4, 1);
    now = 5'000'000'000;
    CHECK(memory.word(host) == 1 && gpu.read(0xB10, 4) == 5 && !diag.stopped());
    // Two commands: to forget a context, and to go idle
    memory.set_word(commands, 0x113);
    memory.set_word(commands + 32, 0x08A);
    memory.set_word(commands + 32 + 12, 2);
    memory.set_word(ring, 2);
    gpu.write(0x8AC8, 4, 1);
    CHECK(memory.word(ring + 4) == 2 && memory.word(host + 8) == 1 && memory.word(host + 4) == 4 && !diag.stopped() && !line);
    CHECK(throws<UnmappedOffset>([&] { (void)gpu.read(0x018, 4); }) && throws<UnmappedOffset>([&] { gpu.write(0xC84, 2, 0); }));
    memory.set_word(commands + 64, 0x7);
    memory.set_word(ring, 3);
    gpu.write(0x8AC8, 4, 1);
    CHECK(diag.stopped() && diag.report().kind == "gpu" && memory.word(ring + 4) == 2);
}

// A scene waits for what it reads, and the next scene of its target waits for it.
void gpu_queue_order() {
    World w;
    GpuMemory memory = w.memory();
    GpuQueues queues(w.bus);
    std::vector<std::string> done;
    queues.on_geometry = [&](GpuMemory&, const GpuQueues::Geometry& c) { done.push_back("geometry " + std::to_string(c[148])); };
    queues.on_scene = [&](GpuMemory&, const GpuQueues::Geometry& c) { done.push_back("scene " + std::to_string(c[148])); };
    const std::uint32_t pointers = w.put(Words(2)), ring = w.put(Words(2 * 256)), context = w.put({0, 0, static_cast<std::uint32_t>(kDirectory), ring, pointers});
    const std::uint32_t source = w.put(Words(2)), status = w.put(Words(1)), target = w.put(Words(33)), targets = w.put(Words(4)), lock = w.put({1});
    Words details(66);
    details[65] = lock;
    const std::uint32_t details_at = w.put(details);
    memory.set_word(target + 4 * 31, status);
    memory.set_word(target + 4 * 32, 0x10);  // no scene is under way
    for (std::uint32_t n = 0; n < 2; n++) {
        Words c(256);
        c[0] = 1024;       // bytes
        c[1] = 1 | 2;      // the first of its scene, and the last
        c[16] = details_at;
        c[18] = targets;
        c[19] = target;
        c[22] = 1;
        c[148] = n;
        if (n == 0) {      // reads what has been written once
            c[33] = 1;
            c[34] = 0;
            c[36] = 1;
            c[37] = source;
        }
        memory.write(ring + 1024 * n, c.data(), 1024);
        queues.geometry(memory, context);
    }
    queues.run();
    CHECK((done == std::vector<std::string>{"geometry 0"}) && memory.word(lock) == 1);
    memory.set_word(source, 1);
    queues.run();
    CHECK((done == std::vector<std::string>{"geometry 0", "scene 0", "geometry 1", "scene 1"}));
    CHECK(memory.word(pointers + 4) == 2048 && memory.word(lock) == 0 && memory.word(status) == 1 && memory.word(target + 4 * 32) == 0x10);
}

}  // namespace

void register_gpu_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["gpu_view"] = gpu_view;
    tests["gpu_microkernel"] = gpu_microkernel;
    tests["gpu_queue_order"] = gpu_queue_order;
    tests["gpu_half_floats"] = gpu_half_floats;
    tests["gpu_workers"] = gpu_workers;
    tests["gpu_pds"] = gpu_pds;
    tests["gpu_usse_arithmetic"] = gpu_usse_arithmetic;
    tests["gpu_usse_slopes"] = gpu_usse_slopes;
    tests["gpu_usse_pack_and_bits"] = gpu_usse_pack_and_bits;
    tests["gpu_usse_blend"] = gpu_usse_blend;
    tests["gpu_usse_lanes_agree"] = gpu_usse_lanes_agree;
    tests["gpu_usse_functions"] = gpu_usse_functions;
    tests["gpu_usse_repeats"] = gpu_usse_repeats;
    tests["gpu_usse_pairs"] = gpu_usse_pairs;
    tests["gpu_usse_branches"] = gpu_usse_branches;
    tests["gpu_usse_memory"] = gpu_usse_memory;
    tests["gpu_usse_textures"] = gpu_usse_textures;
    tests["gpu_usse_unknown"] = gpu_usse_unknown;
    tests["gpu_texture_layouts"] = gpu_texture_layouts;
    tests["gpu_texture_formats"] = gpu_texture_formats;
    tests["gpu_texture_planes"] = gpu_texture_planes;
    tests["gpu_texture_sampling"] = gpu_texture_sampling;
    tests["gpu_texture_eight_agree"] = gpu_texture_eight_agree;
    tests["gpu_texture_changes"] = gpu_texture_changes;
    tests["gpu_texture_levels"] = gpu_texture_levels;
    tests["gpu_picture"] = gpu_picture;
    tests["gpu_picture_copies"] = gpu_picture_copies;
    tests["gpu_picture_samples"] = gpu_picture_samples;
    tests["gpu_picture_interpolates"] = gpu_picture_interpolates;
    tests["gpu_picture_formats"] = gpu_picture_formats;
    tests["gpu_picture_coordinates"] = gpu_picture_coordinates;
    tests["gpu_picture_depth_and_clip"] = gpu_picture_depth_and_clip;
    tests["gpu_picture_behind_the_eye"] = gpu_picture_behind_the_eye;
    tests["gpu_picture_unknown"] = gpu_picture_unknown;
}
