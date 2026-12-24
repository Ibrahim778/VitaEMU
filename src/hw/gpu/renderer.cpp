#include "hw/gpu/renderer.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <numeric>
#include <optional>
#include <thread>
#include <utility>

#include "core/ram_gate.h"
#include "hw/gpu/lanes.h"
#include "hw/gpu/surface.h"
#include "hw/gpu/workers.h"

namespace vitaemu {

namespace {
// A geometry command, in words, and the details of its picture, which it points at.
constexpr unsigned kFlags = 1, kBackground = 2, kDetails = 16, kTarget = 19, kSamples = 142, kStream = 148, kScreen = 160, kPlaces = 165;
// Samples: a bit for twice as many across, one for twice as many down.
constexpr std::uint32_t kFirst = 1, kTwoSamples = 0x4000'0000, kFourSamples = 0xC000'0000, kMiddle = 0x88;
constexpr unsigned kVisibilityAt = 0, kDepthBase = 5, kDepthControl = 27, kDepthAt = 28, kDepthStart = 32, kStencilStart = 33, kTileProgram = 39, kTileData = 40, kConversions = 52;
constexpr std::uint32_t kMaskStart = 0x100;    // of the word that has the stencil's start
constexpr std::uint32_t kDepthKept = 6;        // of the depth control: read before the scene, written after it
constexpr unsigned kCounters = 0x4000;         // of visibility
constexpr unsigned kDiscard = 2, kMaskUpdate = 3, kDepthReplace = 5;  // pass types; below them opaque and translucent

// Of the tiler's word about hidden surfaces.
constexpr std::uint32_t kStencilTest = 0x100, kTwoSided = 0x800, kVisibility = 0x4000, kLines = 0x38000, kSetVisible = 0x4'0000,
                        kDepthStays = 0x10'0000, kNoShader = 0x20'0000;
// Of the same word, for lines: the polygon mode that a line list has, whether its last pixel is
// filled as well, and where the width less one starts.
constexpr std::uint32_t kAsLines = 0x8000, kLastPixel = 0x8'0000;
constexpr unsigned kWidthAt = 28;
constexpr std::uint32_t kUnnamedFront = 0x400;      // a bit of it that nothing sets
constexpr std::uint32_t kBiasKnown = 0x03FF'0FFF;   // of the bias word: an index, then units and slope
constexpr std::uint32_t kNoViewport = 0x1'0000;     // of the cull word: the vertices are on the screen already
constexpr std::uint32_t kCullKnown = 0x3 | 0x8000 | kNoViewport;  // which side is culled, and the least w
constexpr std::uint32_t kNoOutputs = 0x00FF'E000;   // no vertex has these
constexpr std::uint32_t kClipKnown[2] = {0xC0FF'00FF, 0x00FF'00FF};

// The registers that the driver sets for the tiler with every command, as it always does.
constexpr unsigned kPrimitiveControl = 7, kTilerControl = 147, kCutControl = 149, kTileSampling = 158, kRedirect = 161;
constexpr std::uint32_t kPrimitives = 0x0400'0000, kTilerKnown = 0x02C8'0000, kCutting = 0xA2, kTileSamples = 0x3586'37BD;
// The words of the details that have one value in all that the library sends.
constexpr struct {
    unsigned at;
    std::uint32_t value, loose;  // bits that may be set
} kAlways[] = {{6, 0x80, 0},                                // the pixel back end
               {7, 0, 0x100},                               // of a picture that is drawn in parts
               {9, 0xE9, 0},                                // the bias of a whole scene
               {21, 0x1E3C'E508, 0}, {22, 0x1E3C'E508, 0},  // what counts as standing on edge
               {35, 0x188, 0},       {38, 0x10, 0}};

constexpr unsigned kLanes = UsseMachine::kLanes, kTile = Renderer::kTile;
constexpr int kFine = 16;             // steps of a pixel that a corner is moved to
constexpr float kGuard = 8192.0f;     // corners further out than this are cut off first

std::string hex(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(v));
    return text;
}

// Which of the counters of visible samples a primitive has
std::uint32_t counter_of(std::uint32_t front, std::uint32_t bias) { return (front >> 12 & 3) << 12 | (bias & 0xFFF); }
}  // namespace

// What a draw's pixels need, all of it the same for each of them.
struct Renderer::Shading {
    struct Input {
        int value = -1;             // where among a vertex's floats it starts, or -1; 0 is the pixel's place on the screen
        unsigned channels = 0;      // that are wanted of it
        unsigned given = 0;         // that there are
        UsseFormat format = UsseFormat::F32;  // and how: bytes, 16-bit or 32-bit floats
        const Texture* texture = nullptr;
        int place = -1;             // of the texture; -1: the pixel's own place on the screen
        unsigned divisor = 0;       // of its coordinates: which of them they are divided by, if any
        bool cube = false;
        Texture::As as = Texture::As::Stored;
        unsigned values = 4;        // of the texel that are wanted
        unsigned registers = 0;     // that it takes
    };
    bool shades = true;
    bool late = false;          // the program says which pixels stay, or how deep they are
    bool needs_there = true;    // what it gives depends on the colour that is there
    bool plain = false;         // it gives one colour, or none, whatever comes in
    bool reads_memory = false;
    UsseProgram program;
    UsseMachine::Uniforms uniforms{};
    std::vector<const Texture*> textures;
    std::vector<Input> inputs;
};

struct Renderer::Triangle {
    std::uint32_t front, stencil;   // of the face that is seen
    std::uint32_t index;            // of its visibility counter, the low bits
    const Shading* shading;
    int x[3], y[3];                 // in steps of a sixteenth of a pixel, clockwise
    int left, top, right, bottom;   // pixels, the last ones included
    float x0, y0;                   // where the planes start
    bool flat;                      // the same w everywhere
    std::uint8_t turned;            // the ends of a line that runs back: 1 those that stand, 2 those that lie
    float w[3], z[3];               // 1 / w and z: at the start, and per pixel across and down
    std::size_t values;             // in the picture's: the same three for whatever is interpolated, over w
};

struct Renderer::Picture {
    unsigned width, height;
    unsigned pixel = 4;             // bytes of one
    unsigned samples = 1;           // of a pixel; memory gets their mean
    // How much finer than the pixels the samples lie
    unsigned fine_x() const { return samples == 4 ? 2 : 1; }
    unsigned fine_y() const { return samples > 1 ? 2 : 1; }
    std::array<int, 4> sample_x{}, sample_y{};  // where they are, in sixteenths of the pixel
    float depth = 1;
    std::uint32_t stencil = 0;
    bool mask = true;               // where nothing says otherwise
    bool masked = false;            // some pixel may be masked
    ColourSurface colour;
    DepthSurface surface;
    Addr directory = 0;
    bool reads_memory = false;
    std::atomic<std::uint32_t>* counts = nullptr;  // of visible samples
    Shading background;
    std::vector<Shading> shadings;
    std::vector<Triangle> triangles;
    std::vector<float> values;
    // The triangles of each tile, in order: those of tile n from starts[n] up to starts[n + 1]
    std::vector<std::uint32_t> binned, starts;
};

// A picture, and all that it needs until it is drawn.
struct Renderer::Job {
    Picture picture;
    Shading none;  // for what only changes the mask or the depth
    struct Counter {
        std::uint8_t* at = nullptr;  // nullptr: there is no memory
        std::uint32_t address = 0;
        bool used = false, set = false;  // set to 1 rather than added to
    };
    std::vector<std::atomic<std::uint32_t>> counts;
    std::vector<Counter> counters;
    std::vector<Draw> draws;
    struct Shaded {
        const Shading* shading = nullptr;
        std::exception_ptr failure;  // which only matters if one of its triangles is seen
    };
    std::vector<Shaded> shaded;  // for each draw
    TextureCache::Later later;
    std::vector<std::shared_ptr<const Texture>> textures;
    std::vector<std::uint8_t*> closed;  // pages, while it is drawn apart
};

struct Renderer::Tile {
    static constexpr unsigned kSamples = 4;
    // Of two lines of a tile, a bit for each pixel that is covered
    using Covered = std::array<std::uint32_t, 2>;

    // The pixels that a program runs for: pieces of 8 x 2 of these two lines (lanes.h), those of
    // which something is covered.
    struct Group {
        unsigned line = 0, pieces = 0;
        std::array<unsigned, 4> piece{};  // counted from the left

        void choose(unsigned of_line, std::uint32_t covered) {
            line = of_line;
            pieces = 0;
            for (unsigned n = 0; n < 4; n++)
                if (covered >> (8 * n) & 255)
                    piece[pieces++] = n;
        }
        unsigned lanes() const { return pieces * kPiece; }
        // Calls work(first lane, line of the two, first pixel of the line) for each eight of them
        template <typename Work>
        void eights(Work&& work) const {
            for (unsigned n = 0; n < pieces; n++)
                for (unsigned row = 0; row < 2; row++)
                    work(n * kPiece + row * kBelow, row, 8 * piece[n]);
        }
    };

    UsseMachine machine;
    // For each sample of the pixels
    struct alignas(32) Sample {
        std::array<std::uint32_t, kTile * kTile * 2> colour;  // the second half: what else 8 bytes hold
        std::array<float, kTile * kTile> depth;
        std::array<std::uint8_t, kTile * kTile> stencil, mask;
    };
    std::optional<GpuView> view;  // for programs that read memory
    std::array<Sample, kSamples> sample;
    std::array<Covered, kSamples> covered;
    Group group;           // that the program ran for last
    std::uint32_t inside[kSamples][kTile];  // of the triangle at hand, line by line
    float texels[4][kLanes];
    unsigned words = 1;    // of a pixel
    unsigned samples = 1;  // that are used
    const float* values = nullptr;  // of the picture's triangles

    // Two lines of pixels, where they are covered; after is called for each sample once the
    // program has run for it, and may take pixels away.
    template <typename After>
    void shade(const Shading& shading, const Triangle* triangle, unsigned x, unsigned y, unsigned line, After&& after);
    // The colours that they get where those of one sample are there
    void run(const Shading& shading, const Triangle* triangle, unsigned x, unsigned y, const Sample& there);
    bool same_in_all(unsigned line) const;
};

// How many values the kinds of texture coordinates have: all vertex programs of the 3.65
// firmware agree on it, and have only these.
unsigned coordinate_values(unsigned kind) {
    switch (kind) {
    case 1:
        return 2;
    case 3:
        return 3;
    case 7:
        return 4;
    default:
        throw GpuUnknown("texture coordinates of kind " + std::to_string(kind));
    }
}

struct Renderer::Corners {
    UsseMachine machine;
    std::optional<GpuView> view;  // of the geometry at hand
};

Renderer::Renderer(Bus& bus, unsigned workers) : bus_(bus) {
    constexpr unsigned kMost = 24;
    workers_ = std::make_unique<Workers>(workers ? workers : std::clamp(std::thread::hardware_concurrency() * 3 / 4, 1u, kMost));
    for (unsigned n = 0; n < workers_->count(); n++)
        tiles_.push_back(std::make_unique<Tile>());
    corner_workers_ = std::make_unique<Workers>(workers ? workers : std::clamp(std::thread::hardware_concurrency() / 4, 1u, 8u));
    for (unsigned n = 0; n < corner_workers_->count(); n++)
        corner_machines_.push_back(std::make_unique<Corners>());
    textures_.wait = [this](std::uint64_t picture) { wait_for(std::min(picture, handed_)); };
}
Renderer::~Renderer() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    more_.notify_one();
    if (artist_.joinable())
        artist_.join();  // once it has drawn all
}

void Renderer::reset() {
    wait_for(handed_);
    {
        const std::lock_guard lock(mutex_);
        failure_ = nullptr;
    }
    targets_.clear();
    textures_.clear();
}

void Renderer::state_block(GpuView& memory, State& state, std::uint32_t at, unsigned count) {
    // A word that says what follows, then those words.
    constexpr unsigned kMost = 25;
    if (!count || count > kMost)
        throw GpuUnknown("a state block of " + std::to_string(count) + " words");
    std::array<std::uint32_t, kMost> words{};
    memory.read(at, words.data(), count * 4);
    const std::uint32_t what = words[0];
    unsigned n = 1;
    const auto next = [&] { return n < count ? words[n++] : throw GpuUnknown("a state block that is too short"); };
    const auto take = [&](unsigned bit, std::uint32_t& to) {
        if (what >> bit & 1)
            to = next();
    };
    take(0, state.front);
    take(1, state.bias);
    take(2, state.stencil);
    for (unsigned k = 0; k < 3; k++)
        take(3 + k, state.back[k]);
    if (what >> 6 & 1)
        for (std::uint32_t& w : state.shader)
            w = next();
    if (what >> 7 & 1)
        for (std::uint32_t& w : state.clip)
            w = next();
    if (what >> 8 & 1)
        for (float& v : state.viewport)
            v = std::bit_cast<float>(next());
    std::uint32_t none = 0;  // the two words that the library keeps at 0
    take(9, none);
    take(10, state.outputs);
    if (what >> 11 & 1)
        state.least_w = std::bit_cast<float>(next());
    take(12, state.cull);
    take(13, none);
    take(14, state.coordinates);
    take(15, state.halves);
    if (state.halves >> 10 || what >> 16 || none || state.coordinates >> 30 || (state.clip[0] & ~kClipKnown[0]) || (state.clip[1] & ~kClipKnown[1]))
        throw GpuUnknown("state " + hex(what) + " with " + hex(state.halves) + " " + hex(none) + " " + hex(state.clip[0]) + " " + hex(state.clip[1]));
}

void Renderer::run_once(GpuView& memory, const CodeBases& bases, std::uint32_t shader, UsseMachine::Uniforms& uniforms) {
    const UsseProgram program = read_usse(memory, bases, shader, true);
    if (program.textures)
        throw GpuUnknown("a texture that is read once for all pixels");
    corner_machines_[0]->machine.run(program, uniforms, {}, 1, &memory, false);
}

std::vector<const Texture*> Renderer::textures_of(GpuView& memory, const UsseProgram& program, const UsseMachine::Uniforms& uniforms,
                                                  TextureCache::Later* later) {
    std::vector<const Texture*> out;
    for (const UsseInstruction& op : program.instructions)
        if (op.operation == UsseInstruction::Operation::Texture) {
            TextureWords texture;
            std::copy_n(&uniforms[op.source[1].reg], 4, texture.begin());
            out.push_back(&textures_.get(memory, texture, later));
        }
    return out;
}

void Renderer::geometry(Addr directory, const Command& command, const CodeBases& bases) {
    Target& target = targets_[command[kTarget]];
    if (command[kFlags] & kFirst)
        target = {};
    textures_.next_scene();      // what it reads may have changed since the last picture
    textures_.conversions = {};  // which come with the picture
    if (command[kPrimitiveControl] != kPrimitives || (command[kTilerControl] & ~kTilerKnown) || command[kCutControl] != kCutting ||
        command[kTileSampling] != kTileSamples || command[kTileSampling + 1] != kTileSamples || command[kRedirect] || command[kRedirect + 1])
        throw GpuUnknown("a tiler set up with " + hex(command[kPrimitiveControl]) + " " + hex(command[kTilerControl]) + " " + hex(command[kCutControl]) + " " +
                         hex(command[kTileSampling]) + " " + hex(command[kRedirect]));
    GpuView memory(bus_, directory);
    for (const auto& corners : corner_machines_)
        corners->view.reset();
    std::uint32_t at = command[kStream];
    constexpr unsigned kLongest = 1'000'000;
    for (unsigned n = 0; n < kLongest; n++) {
        const std::uint32_t word = memory.word(at);
        if (word == 0xC000'0000)
            return;
        switch (word >> 28) {
        case 0x0:
        case 0x1:
        case 0x2:
        case 0x3:  // go on elsewhere
            at = word << 2;
            break;
        case 0x4:
        case 0x6: {  // run a program that sets something up
            const std::uint32_t how = memory.word(at + 4);
            const PdsProgram program = read_pds(memory, (word & 0x0FFF'FFFF) << 4, how >> 27);
            if ((how & 0xF000) == 0x2000) {
                for (const PdsLoad& load : program.loads)
                    state_block(memory, target.state, load.at, load.words);
            } else if ((how & 0xF000) == 0xE000) {
                for (const PdsLoad& load : program.loads)
                    memory.read(load.at, &target.uniforms[load.reg], std::min(load.words, UsseMachine::kRegisters - load.reg) * 4);
                if (program.has_shader)
                    run_once(memory, bases, program.shader, target.uniforms);
            } else {
                throw GpuUnknown("a state command " + hex(how));
            }
            at += 8;
            break;
        }
        case 0x8:
        case 0x9:
        case 0xA:
        case 0xB:
            draw(memory, bases, target, memory.words<6>(at));
            at += 24;
            break;
        default:
            throw GpuUnknown("a geometry command " + hex(word));
        }
    }
    throw GpuUnknown("a geometry stream without an end");
}

void Renderer::draw(GpuView& memory, const CodeBases& bases, Target& target, const std::array<std::uint32_t, 6>& words) {
    enum Shape { Triangles = 0, Lines = 1, Strip = 3, Fan = 4 };
    const unsigned shape = words[0] >> 26 & 15, count = words[0] & 0x3F'FFFF;
    const State& state = target.state;
    // The same few indices again and again: a copy of the shape each time
    const unsigned each = words[3] ? words[3] : count;
    if ((shape != Triangles && shape != Lines && shape != Strip && shape != Fan) || (words[2] & 0x0EFF'FFFF))
        throw GpuUnknown("a primitive " + hex(words[0]) + " " + hex(words[2]) + " " + hex(words[3]));
    // A point's size comes last, and only points have a use for it.
    const bool sized = (state.outputs & 0x100) && !state.coordinates;
    const bool two_sided = state.front & kTwoSided;
    // A line list has the polygon mode Line and nothing else has it: the other modes draw
    // triangles as lines or points. Of lines no side, depth bias or filled last pixel is known.
    const std::uint32_t mode = shape == Lines ? kAsLines : 0;
    if ((state.front & (kLines | kUnnamedFront)) != mode ||
        (shape == Lines && (two_sided || (state.front & kLastPixel) || (state.bias & 0x03FF'0000))) ||
        (two_sided && (state.back[0] & (kLines | kUnnamedFront))) ||
        (state.outputs & (kNoOutputs | (sized ? 0x2FF : 0x3FF))) || (state.cull & ~kCullKnown) || (state.bias & ~kBiasKnown) ||
        (two_sided && (state.back[1] & ~kBiasKnown)))
        throw GpuUnknown("a primitive with " + hex(state.front) + ", " + hex(state.bias) + ", " + hex(state.outputs) + " and " + hex(state.cull));

    Draw& draw = target.draws.emplace_back();
    draw.state = state;
    draw.lines = shape == Lines;
    draw.stride = 4 + (state.outputs & 0x800 ? 4 : 0) + (state.outputs & 0x400 ? 4 : 0) + (sized ? 1 : 0);
    std::vector<unsigned> halves;  // the values that are kept as 16-bit floats
    for (unsigned n = 0; n < 10; n++)
        if (const unsigned kind = state.coordinates >> (3 * n) & 7)
            for (const unsigned end = draw.stride + coordinate_values(kind); draw.stride < end; draw.stride++)
                if (state.halves >> n & 1)
                    halves.push_back(draw.stride);
    if (draw.stride > state.outputs >> 24)
        throw GpuUnknown("a vertex of " + std::to_string(state.outputs >> 24) + " values that should be " + std::to_string(draw.stride));

    // Each vertex once, in the order in which they come up.
    const bool wide = words[2] >> 24 & 1;  // 32 bits each, of which 24 count
    std::vector<std::uint8_t> raw(std::size_t{std::min(count, each)} * (wide ? 4 : 2));
    memory.read(words[1], raw.data(), raw.size());
    struct Number {
        std::uint32_t vertex, copy;
    };
    // For each number one more than the place of its vertex, or 0. Those of the copies before are
    // not above where the copy at hand began.
    known_.clear();
    std::vector<Number> numbers;
    std::vector<std::uint32_t> order(count);
    std::uint32_t began = 0;
    for (unsigned all = 0; all < count; all++) {
        const unsigned n = all % each;
        const Number number{wide ? static_cast<std::uint32_t>(raw[4 * n]) | raw[4 * n + 1] << 8 | raw[4 * n + 2] << 16
                                 : static_cast<std::uint32_t>(raw[2 * n] | raw[2 * n + 1] << 8), all / each};
        if (n == 0)
            began = static_cast<std::uint32_t>(numbers.size());
        if (number.vertex >= known_.size())
            known_.resize(number.vertex + 1);
        std::uint32_t& found = known_[number.vertex];  // one more than its place
        if (found <= began) {
            numbers.push_back(number);
            found = static_cast<std::uint32_t>(numbers.size());
        }
        order[all] = found - 1;
    }

    const PdsProgram fetch = read_pds(memory, (words[4] & 0x0FFF'FFFF) << 4, words[5] & 0xFF);
    if (!fetch.has_shader || !fetch.inputs.empty())
        throw GpuUnknown("a vertex program that does not start one");
    const UsseProgram program = read_usse(memory, bases, fetch.shader, false);
    const std::vector<const Texture*> textures = textures_of(memory, program, target.uniforms, nullptr);
    draw.vertices.resize(numbers.size() * draw.stride);
    // Registers that nothing is loaded into are 0, whoever had the machine before.
    std::array<bool, UsseMachine::kRegisters> loaded{};
    for (const PdsLoad& load : fetch.loads) {
        if (load.reg + load.words > UsseMachine::kRegisters)
            throw GpuUnknown("a vertex with too many registers");
        std::fill_n(loaded.begin() + load.reg, load.words, true);
    }
    const auto group = [&](unsigned worker, std::size_t number) {
        Corners& corners = *corner_machines_[worker];
        if (!corners.view)
            corners.view.emplace(bus_, memory.directory());
        GpuView& view = *corners.view;
        UsseMachine& machine = corners.machine;
        const std::size_t first = number * kLanes;
        const unsigned lanes = static_cast<unsigned>(std::min<std::size_t>(kLanes, numbers.size() - first));
        for (std::size_t r = 0; r < program.primaries; r++)
            if (!loaded[r])
                machine.primary[r].fill(0);
        for (unsigned v = 0; v < draw.stride; v++)
            machine.output[v].fill(0);
        std::array<std::uint32_t, UsseMachine::kRegisters> words;
        for (const PdsLoad& load : fetch.loads)
            for (unsigned lane = 0; lane < lanes; lane++) {
                const Number& of = numbers[first + lane];
                view.read(load.at + (load.by_copy ? of.copy : of.vertex) * load.stride, words.data(), load.words * 4);
                for (unsigned w = 0; w < load.words; w++)
                    machine.primary[load.reg + w][lane] = words[w];
            }
        machine.run(program, target.uniforms, textures, lanes, &view, false);
        for (unsigned lane = 0; lane < lanes; lane++) {
            float* const to = &draw.vertices[(first + lane) * draw.stride];
            for (unsigned v = 0; v < draw.stride; v++)
                to[v] = std::bit_cast<float>(machine.output[v][lane]);
            for (const unsigned v : halves)
                to[v] = from_half(to_half(to[v]));
        }
    };
    constexpr std::size_t kFew = 4;  // groups that are done before another thread is awake
    const std::size_t groups = (numbers.size() + kLanes - 1) / kLanes;
    if (groups > kFew)
        corner_workers_->run(groups, group);
    else
        for (std::size_t n = 0; n < groups; n++)
            group(0, n);

    for (unsigned first = 0; first < count; first += each)  // each copy is a shape of its own
        if (shape == Lines) {
            for (unsigned n = 0; n + 1 < std::min(each, count - first); n += 2)
                draw.triangles.insert(draw.triangles.end(), {order[first + n], order[first + n + 1]});
        } else {
            for (unsigned n = 0; n + 2 < std::min(each, count - first); n += shape == Triangles ? 3 : 1) {
                const unsigned turned = shape == Strip && (n & 1);  // every second one of a strip runs the other way
                draw.triangles.push_back(order[first + (shape == Fan ? 0 : n + turned)]);
                draw.triangles.push_back(order[first + (shape == Fan ? n + 1 : n + 1 - turned)]);
                draw.triangles.push_back(order[first + n + 2]);
            }
        }
}

Renderer::Shading Renderer::shading(GpuView& memory, const CodeBases& bases, const std::array<std::uint32_t, 3>& words, const State* of,
                                     TextureCache::Later& later) {
    Shading out;
    const auto place = [&](unsigned word, std::uint32_t top) { return (words[word] & 0x07FF'FFFF) << 4 | (words[1] & top ? 0x8000'0000 : 0); };
    const PdsProgram once = read_pds(memory, place(0, 0x4000), words[0] >> 27);
    for (const PdsLoad& load : once.loads)
        memory.read(load.at, &out.uniforms[load.reg], std::min(load.words, UsseMachine::kRegisters - load.reg) * 4);
    if (once.has_shader)
        run_once(memory, bases, once.shader, out.uniforms);

    const PdsProgram fetch = read_pds(memory, place(2, 0x2000), words[2] >> 27);
    if (!fetch.has_shader || !fetch.loads.empty())
        throw GpuUnknown("a pixel program that does not start one");
    out.program = read_usse(memory, bases, fetch.shader, false);
    out.textures = textures_of(memory, out.program, out.uniforms, &later);
    for (const UsseInstruction& op : out.program.instructions) {
        out.late |= op.operation == UsseInstruction::Operation::Kill || op.operation == UsseInstruction::Operation::Depth;
        out.reads_memory |= op.operation == UsseInstruction::Operation::Load;
    }

    // Where a vertex has the n-th of its texture coordinates, or its colours.
    const auto varying = [&](std::uint32_t which, int& at, unsigned& given) {
        const std::uint32_t outputs = of ? of->outputs : 0, coordinates = of ? of->coordinates : 0;
        int from = 4;
        if (which == 0xA || which == 0xB) {
            if (!(outputs & (which == 0xA ? 0x800 : 0x400)))
                throw GpuUnknown("a colour that no vertex has");
            at = from + (which == 0xB && (outputs & 0x800) ? 4 : 0);
            given = 4;
            return;
        }
        from += (outputs & 0x800 ? 4 : 0) + (outputs & 0x400 ? 4 : 0);
        std::uint32_t n = 0;
        for (unsigned c = 0; c < 10; c++)
            if (const unsigned kind = coordinates >> (3 * c) & 7) {
                given = coordinate_values(kind);
                at = from;
                if (n++ == which)
                    return;
                from += static_cast<int>(given);
            }
        throw GpuUnknown("texture coordinates that no vertex has: " + std::to_string(which));
    };
    for (const PdsInput& input : fetch.inputs) {
        const std::uint32_t it = input.iterator;
        Shading::Input i;
        const bool whole_screen = it == 0xF800 && input.textured && input.format <= 2;
        if (!whole_screen) {
            // Two bits only say that nothing follows: 25 no value, 11 no texture.
            const std::uint32_t value = it >> 12 & 15, sampled = it & 15, top = it >> 16;
            const bool iterated = value != 15, colour = value == 0xA || value == 0xB;
            // How the texture's coordinates are taken: 1 as they are, 2 divided by the fourth, 3 as a direction.
            const std::uint32_t taken = it >> 8 & 3;
            if (input.textured != (sampled != 15) || (it & 0x4F0) || input.textured != (taken != 0) || (iterated ? (top & 0xCD2F) != 0x0C00 : top != 0))
                throw GpuUnknown("an interpolation " + hex(it));
            if (iterated) {
                i.channels = (it >> 22 & 3) + 1;
                const std::uint32_t how = top >> 4 & 0x301;
                if (how == 0x200)
                    i.format = UsseFormat::F16;
                else if (how == (colour ? 1u : 0u))
                    i.format = UsseFormat::F32;
                else if (how == 0 && colour)
                    i.format = UsseFormat::U8;
                else
                    throw GpuUnknown("an interpolation " + hex(it));
                if (value == 0xD) {
                    if (i.channels > 2)
                        throw GpuUnknown("the depth of a pixel for its program");
                    i.value = 0;
                    i.given = 2;
                } else {
                    varying(value, i.value, i.given);
                }
                const unsigned registers = i.format == UsseFormat::F32 ? i.channels : i.format == UsseFormat::F16 ? (i.channels + 1) / 2 : 1;
                if (registers != input.value_registers)
                    throw GpuUnknown("an interpolation " + hex(it) + " for " + std::to_string(input.value_registers) + " registers");
            }
            if (input.textured) {
                unsigned given = 0;
                varying(sampled, i.place, given);
                i.cube = taken == 3;
                i.divisor = taken == 2 ? 3 : 0;
                if ((taken == 2 && given != 4) || (taken == 3 && given < 3))
                    throw GpuUnknown("an interpolation " + hex(it) + " of " + std::to_string(given) + " coordinates");
            }
        }
        if (input.textured) {
            i.texture = &textures_.get(memory, input.texture, &later);
            if (input.format == 1)
                throw GpuUnknown("a texture of format 1");
            i.as = static_cast<Texture::As>(input.format);
            i.registers = input.texture_registers;
            // A query of fewer than four channels: as many as the registers hold and the texture has.
            unsigned needed;
            if (i.as == Texture::As::Stored) {
                needed = i.texture->raw == Texture::Raw::Byte || i.texture->raw == Texture::Raw::None ? 1 : (i.texture->channels * i.texture->raw_bits + 31) / 32;
            } else {
                const unsigned holds = i.registers * (i.as == Texture::As::Half ? 2 : 1);
                i.values = input.partial ? std::min<unsigned>(holds, i.texture->channels) : 4;
                needed = i.as == Texture::As::Half ? (i.values + 1) / 2 : i.values;
            }
            if (needed > i.registers)
                throw GpuUnknown("a texture of format " + std::to_string(input.format) + " for " + std::to_string(input.texture_registers) + " registers");
        }
        out.inputs.push_back(i);
    }
    corner_machines_[0]->machine.settle(out.program, out.uniforms);
    const auto& results = out.program.results;
    out.needs_there = results[0].needs_there || results[1].needs_there;
    out.plain = out.inputs.empty() && out.program.direct && out.program.steps.empty() && (results[0].same || results[0].untouched) && (results[1].same || results[1].untouched);
    return out;
}

void Renderer::set_up(const Draw& draw, unsigned number, float depth_step, Picture& picture) {
    // Corners on the screen, still times w; what lies behind the eye or far outside is cut off.
    const State& state = draw.state;
    const unsigned stride = draw.stride;
    const auto& vp = state.viewport;
    std::vector<float>& places = corners_;  // where all the corners are that there have been
    std::vector<std::size_t>& corners = corners_left_;
    const unsigned ends = draw.lines ? 2 : 3;
    places.resize(std::size_t{stride} * ends);
    corners.assign({0, stride});
    if (!draw.lines)
        corners.push_back(std::size_t{stride} * 2);
    const bool placed = state.cull & kNoViewport;
    for (unsigned n = 0; n < ends; n++) {
        const float* const v = &draw.vertices[std::size_t{draw.triangles[ends * number + n]} * stride];
        float* const c = &places[std::size_t{n} * stride];
        std::copy_n(v, stride, c);
        c[0] = v[0] * vp[1] + v[3] * vp[0];
        c[1] = v[1] * vp[3] + v[3] * vp[2];
        c[2] = v[2] * vp[5] + v[3] * vp[4];
        if (placed) {
            // Whether it is divided by w first is not known; with a w of 1 it makes no difference.
            if (v[3] != 1.0f || !(v[0] >= -1024 && v[0] <= 7167 && v[1] >= -1024 && v[1] <= 7167))
                throw GpuUnknown("a vertex on the screen already, outside the guard band or with a w that is not 1");
            c[0] = v[0], c[1] = v[1], c[2] = v[2];
        }
        for (unsigned k = 0; k < 4; k++)
            if (!std::isfinite(c[k]))
                return;
    }
    const float least = state.cull & 0x8000 && state.least_w > 0 ? state.least_w : 1e-6f;
    const auto cut_if = [&](auto&& inside) {
        if (std::none_of(corners.begin(), corners.end(), [&](std::size_t c) { return inside(&places[c]) < 0; }))
            return;
        std::vector<std::size_t>& kept = corners_kept_;
        kept.clear();
        for (std::size_t n = 0; n < corners.size(); n++) {
            const std::size_t a = corners[n], b = corners[(n + 1) % corners.size()];
            const float da = inside(&places[a]), db = inside(&places[b]);
            if (da >= 0)
                kept.push_back(a);
            if ((da >= 0) != (db >= 0) && !(draw.lines && n)) {  // a line does not come back
                const std::size_t c = places.size();
                kept.push_back(c);
                places.resize(c + stride);
                const float t = da / (da - db);
                for (unsigned k = 0; k < stride; k++)
                    places[c + k] = places[a + k] + (places[b + k] - places[a + k]) * t;
            }
        }
        corners.swap(kept);
    };
    if (!placed) {  // without the viewport nothing is clipped
        cut_if([&](const float* c) { return c[3] - least; });
        cut_if([&](const float* c) { return c[0] + kGuard * c[3]; });
        cut_if([&](const float* c) { return kGuard * c[3] - c[0]; });
        cut_if([&](const float* c) { return c[1] + kGuard * c[3]; });
        cut_if([&](const float* c) { return kGuard * c[3] - c[1]; });
    }

    const auto on_screen = [&](const float* c, unsigned axis) { return static_cast<int>(std::lround(c[axis] / c[3] * kFine)); };
    // A triangle with these corners and, on the screen, at these places
    const auto add = [&](std::array<const float*, 3> c, std::array<int, 3> x, std::array<int, 3> y, unsigned culled, std::uint8_t turned) {
        Triangle t{};
        t.turned = turned;
        const std::int64_t area = std::int64_t{x[1] - x[0]} * (y[2] - y[0]) - std::int64_t{x[2] - x[0]} * (y[1] - y[0]);
        if (!area || (culled == 1 && area > 0) || (culled == 2 && area < 0))
            return;
        // Front faces are the ones that run against the clock.
        const bool back = (state.front & kTwoSided) && area > 0;
        const std::uint32_t bias = back ? state.back[1] : state.bias;
        t.front = back ? state.back[0] : state.front;
        t.stencil = back ? state.back[2] : state.stencil;
        t.index = bias & 0xFFF;
        if (area < 0) {
            std::swap(x[1], x[2]);
            std::swap(y[1], y[2]);
            std::swap(c[1], c[2]);
        }
        for (unsigned n = 0; n < 3; n++) {
            t.x[n] = x[n];
            t.y[n] = y[n];
        }
        const auto [x_low, x_high] = std::minmax({x[0], x[1], x[2]});
        const auto [y_low, y_high] = std::minmax({y[0], y[1], y[2]});
        t.left = std::max(x_low >> 4, 0);
        t.top = std::max(y_low >> 4, 0);
        t.right = x_high >> 4;
        t.bottom = y_high >> 4;
        t.x0 = static_cast<float>(x[0]) / kFine;
        t.y0 = static_cast<float>(y[0]) / kFine;
        const double twice = static_cast<double>(std::abs(area)) / (kFine * kFine);
        const double x1 = static_cast<double>(x[1] - x[0]) / kFine, y1 = static_cast<double>(y[1] - y[0]) / kFine;
        const double x2 = static_cast<double>(x[2] - x[0]) / kFine, y2 = static_cast<double>(y[2] - y[0]) / kFine;
        const auto plane = [&](double a, double b, double d, float* to) {
            to[0] = static_cast<float>(a);
            to[1] = static_cast<float>(((b - a) * y2 - (d - a) * y1) / twice);
            to[2] = static_cast<float>(((d - a) * x1 - (b - a) * x2) / twice);
        };
        double over[3];
        for (unsigned n = 0; n < 3; n++)
            over[n] = 1.0 / c[n][3];
        plane(over[0], over[1], over[2], t.w);
        plane(c[0][2] * over[0], c[1][2] * over[1], c[2][2] * over[2], t.z);
        // A bias: so many of the least steps of depth, and so much of the steeper slope.
        const auto signed_five = [](std::uint32_t v) { return static_cast<float>(static_cast<int>(v & 31) - static_cast<int>(v & 16) * 2); };
        t.z[0] += signed_five(bias >> 16) * depth_step + signed_five(bias >> 21) * std::max(std::abs(t.z[1]), std::abs(t.z[2]));
        t.flat = c[0][3] == c[1][3] && c[0][3] == c[2][3];
        t.values = picture.values.size();
        picture.values.resize(t.values + std::size_t{stride - 4} * 3);
        float* const values = picture.values.data() + t.values;
        for (unsigned k = 4; k < stride; k++) {
            if (t.flat)
                plane(c[0][k], c[1][k], c[2][k], &values[(k - 4) * 3]);
            else
                plane(c[0][k] * over[0], c[1][k] * over[1], c[2][k] * over[2], &values[(k - 4) * 3]);
        }
        picture.triangles.push_back(t);
    };

    if (draw.lines) {
        // Two triangles: so many pixels as the line is wide, across the longer of its ways, with
        // the values of each end all across it. No side of them is culled.
        if (corners.size() != 2)
            return;
        const float* const a = &places[corners[0]];
        const float* const b = &places[corners[1]];
        const int ax = on_screen(a, 0), ay = on_screen(a, 1), bx = on_screen(b, 0), by = on_screen(b, 1);
        const bool steep = std::abs(by - ay) > std::abs(bx - ax);
        const int half = static_cast<int>((state.front >> kWidthAt) + 1) * (kFine / 2);
        const int dx = steep ? half : 0, dy = steep ? 0 : half;
        // The pixel at the second end is not filled, also when the line runs left or up
        const std::uint8_t turned = steep ? (by < ay ? 2 : 0) : (bx < ax ? 1 : 0);
        add({a, b, b}, {ax - dx, bx - dx, bx + dx}, {ay - dy, by - dy, by + dy}, 0, turned);
        add({a, b, a}, {ax - dx, bx + dx, ax + dx}, {ay - dy, by + dy, ay + dy}, 0, turned);
        return;
    }
    for (std::size_t fan = 1; fan + 1 < corners.size(); fan++) {
        const float *a = &places[corners[0]], *b = &places[corners[fan]], *c = &places[corners[fan + 1]];
        add({a, b, c}, {on_screen(a, 0), on_screen(b, 0), on_screen(c, 0)}, {on_screen(a, 1), on_screen(b, 1), on_screen(c, 1)}, state.cull & 3, 0);
    }
}

void Renderer::scene(Addr directory, const Command& command, const CodeBases& bases) {
    const auto found = targets_.find(command[kTarget]);
    if (found == targets_.end())
        throw GpuUnknown("a picture without any geometry");
    Target& target = found->second;
    GpuView memory(bus_, directory);
    textures_.next_scene();
    const auto details = memory.words<64>(command[kDetails]);
    for (unsigned n = 0; n < 2; n++) {
        const unsigned at = kConversions + 4 * n;
        textures_.conversions[n] = {details[at], details[at + 1], details[at + 2], details[at + 3], details[kConversions + 8 + n], details[kConversions + 10 + n]};
    }
    for (const auto& word : kAlways)
        if ((details[word.at] & ~word.loose) != word.value)
            throw GpuUnknown("details with " + hex(details[word.at]) + " in word " + std::to_string(word.at));
    // The tiler's samples are the picture's.
    if (details[36] != command[kPlaces] || details[8] != (command[kSamples] ? 2u : 0u))
        throw GpuUnknown("details with samples " + hex(details[36]) + " and " + hex(details[8]));
    auto job = std::make_unique<Job>();
    job->later.picture = handed_ + 1;
    {
        const std::lock_guard lock(mutex_);
        job->later.drawn = finished_;
    }
    Picture& picture = job->picture;
    picture.width = (command[kScreen] & 0xFFF) + 1;
    picture.height = (command[kScreen] >> 12 & 0xFFF) + 1;
    picture.depth = std::bit_cast<float>(details[kDepthStart]);
    picture.stencil = details[kStencilStart] & 0xFF;
    picture.mask = details[kStencilStart] & kMaskStart;
    picture.directory = directory;
    if (command[kSamples] && command[kSamples] != kTwoSamples && command[kSamples] != kFourSamples)
        throw GpuUnknown("a picture with " + hex(command[kSamples]) + " for its samples");
    picture.samples = !command[kSamples] ? 1 : command[kSamples] == kTwoSamples ? 2 : 4;
    if (picture.samples == 1 && command[kPlaces] != kMiddle)
        throw GpuUnknown("a sample at " + hex(command[kPlaces]));
    for (unsigned n = 0; n < picture.samples; n++) {
        picture.sample_x[n] = static_cast<int>(command[kPlaces] >> (8 * n) & 15);
        picture.sample_y[n] = static_cast<int>(command[kPlaces] >> (8 * n + 4) & 15);
    }

    // The program at the end of a tile gives six words to what writes it to memory.
    {
        if (!details[kTileData])
            throw GpuUnknown("a picture without a program for the end of a tile");
        std::uint32_t at = usse_address(bases, memory.word(details[kTileProgram]));
        std::array<std::uint32_t, 6> surface{};
        if (memory.words<2>(at) != std::array<std::uint32_t, 2>{0, 0xFA44'0700})
            throw GpuUnknown("a program for the end of a tile");
        for (std::uint32_t n = 0; n < 6; n++) {
            const auto [low, high] = memory.words<2>(at += 8);
            if ((high & 0xFFFC'0E0F) != 0xFCA0'0000 || low >> 21 != n)
                throw GpuUnknown("an instruction for the end of a tile: " + hex(high) + " " + hex(low));
            surface[n] = (low & 0x1F'FFFF) | (high >> 4 & 31) << 21 | (high >> 12 & 63) << 26;
        }
        // It gives the mean of a pixel's samples; nobody has asked for the samples themselves.
        if (memory.words<2>(at + 8) != std::array<std::uint32_t, 2>{picture.samples == 1 ? 0x0120'0082u : 0x0160'0082u, 0xFB24'0000})
            throw GpuUnknown("how the program for the end of a tile ends");
        picture.colour.set_up(memory, surface, picture.width, picture.height);
        picture.pixel = picture.colour.bytes();
        if (picture.samples > 1 && picture.colour.written() && !picture.colour.has_mean())
            throw GpuUnknown("the mean of samples of a picture of format " + hex(surface[0]));
    }

    if ((details[kDepthControl] & kDepthKept) && details[kDepthBase])
        throw GpuUnknown("a depth surface from " + hex(details[kDepthBase]));
    picture.surface.set_up(memory, details[kDepthControl], {details[kDepthAt], details[kDepthAt + 1], details[kDepthAt + 2], details[kDepthAt + 3]},
                           picture.width * picture.fine_x(), picture.height * picture.fine_y());
    picture.masked = !picture.mask || picture.surface.keeps_mask();

    picture.background = shading(memory, bases, {command[kBackground], command[kBackground + 1], command[kBackground + 2]}, nullptr, job->later);
    // What the triangles need of the memory. The triangles themselves are set up by whoever
    // draws the picture, so it is not known yet which of a draw's sides are seen.
    job->draws = std::move(target.draws);
    job->shaded.resize(job->draws.size());
    picture.shadings.reserve(job->draws.size());
    job->none.shades = false;
    for (std::size_t n = 0; n < job->draws.size(); n++) {
        const Draw& draw = job->draws[n];
        const State& state = draw.state;
        if (state.clip[0] >> 30 == 1 || draw.triangles.empty())
            continue;
        bool shades = false;
        const auto side = [&](std::uint32_t front, std::uint32_t bias) {
            shades |= (front >> 25 & 7) != kMaskUpdate && !(front & kNoShader);
            if (!(front & kVisibility))
                return;
            if (job->counts.empty()) {
                job->counts = std::vector<std::atomic<std::uint32_t>>(kCounters);
                job->counters.resize(kCounters);
                picture.counts = job->counts.data();
            }
            job->counters[counter_of(front, bias)].used = true;
        };
        side(state.front, state.bias);
        if (state.front & kTwoSided)
            side(state.back[0], state.back[1]);
        if (!shades)
            continue;
        try {
            job->shaded[n].shading = &picture.shadings.emplace_back(shading(memory, bases, state.shader, &state, job->later));
            picture.reads_memory |= job->shaded[n].shading->reads_memory;
        } catch (...) {
            job->shaded[n].failure = std::current_exception();
        }
    }
    // Visibility goes to the first core's table.
    for (std::uint32_t n = 0; n < job->counters.size(); n++)
        if (Job::Counter& counter = job->counters[n]; counter.used) {
            counter.address = details[kVisibilityAt] + 4 * n;
            try {
                counter.at = memory.page(counter.address) + counter.address % GpuView::kPage;
            } catch (const GpuFault&) {  // which only matters if there is something to write
            }
        }
    targets_.erase(found);
    hand_over(std::move(job));
}

void Renderer::prepare(Job& job) {
    Picture& picture = job.picture;
    const unsigned across = (picture.width + kTile - 1) / kTile, down = (picture.height + kTile - 1) / kTile;
    for (std::size_t d = 0; d < job.draws.size(); d++) {
        const Draw& draw = job.draws[d];
        const State& state = draw.state;
        const std::uint32_t clip = state.clip[0] >> 30;
        if (clip == 3)
            throw GpuUnknown("a primitive that is clipped by " + hex(state.clip[0]));
        if (clip == 1)
            continue;  // to nothing
        for (unsigned n = 0; n < draw.triangles.size() / (draw.lines ? 2 : 3); n++) {
            const std::size_t first = picture.triangles.size();
            set_up(draw, n, picture.surface.step(), picture);
            for (std::size_t k = first; k < picture.triangles.size(); k++) {
                Triangle& t = picture.triangles[k];
                const std::uint32_t pass = t.front >> 25 & 7;
                if (pass > kMaskUpdate && pass != kDepthReplace)
                    throw GpuUnknown("a primitive with " + hex(t.front));
                if (pass == kMaskUpdate) {
                    picture.masked = true;
                    t.shading = &job.none;
                } else if (t.front & kNoShader) {
                    t.shading = &job.none;
                } else {
                    if (job.shaded[d].failure)
                        std::rethrow_exception(job.shaded[d].failure);
                    t.shading = job.shaded[d].shading;
                }
                if (t.front & kVisibility)
                    job.counters[counter_of(t.front, t.index)].set = (t.front & kSetVisible) != 0;
                t.right = std::min(t.right, static_cast<int>(picture.width) - 1);
                t.bottom = std::min(t.bottom, static_cast<int>(picture.height) - 1);
                if (clip == 2) {
                    t.left = std::max(t.left, static_cast<int>((state.clip[0] >> 16 & 0xFF) * kTile));
                    t.top = std::max(t.top, static_cast<int>((state.clip[1] >> 16 & 0xFF) * kTile));
                    t.right = std::min(t.right, static_cast<int>(((state.clip[0] & 0xFF) + 1) * kTile) - 1);
                    t.bottom = std::min(t.bottom, static_cast<int>(((state.clip[1] & 0xFF) + 1) * kTile) - 1);
                }
            }
        }
    }
    // Counted, then put in place
    const auto tiles_of = [&](const Triangle& t, auto&& work) {
        for (int y = t.top / 32; y <= t.bottom / 32 && t.top <= t.bottom; y++)
            for (int x = t.left / 32; x <= t.right / 32 && t.left <= t.right; x++)
                work(static_cast<std::size_t>(y) * across + static_cast<std::size_t>(x));
    };
    picture.starts.assign(std::size_t{across} * down + 1, 0);
    for (const Triangle& t : picture.triangles)
        tiles_of(t, [&](std::size_t tile) { picture.starts[tile + 1]++; });
    std::partial_sum(picture.starts.begin(), picture.starts.end(), picture.starts.begin());
    picture.binned.resize(picture.starts.back());
    std::vector<std::uint32_t> next = picture.starts;
    for (std::size_t k = 0; k < picture.triangles.size(); k++)
        tiles_of(picture.triangles[k], [&](std::size_t tile) { picture.binned[next[tile]++] = static_cast<std::uint32_t>(k); });
}

void Renderer::draw_picture(Job& job) {
    job.later.load();
    prepare(job);
    const Picture& picture = job.picture;
    const unsigned across = (picture.width + kTile - 1) / kTile;
    workers_->run(picture.starts.size() - 1, [&](unsigned worker, std::size_t n) {
        draw_tile(picture, static_cast<unsigned>(n % across), static_cast<unsigned>(n / across), *tiles_[worker]);
    });
    for (std::size_t n = 0; n < job.counts.size(); n++)
        if (const std::uint32_t seen = job.counts[n].load()) {
            const Job::Counter& counter = job.counters[n];
            if (!counter.at)
                throw GpuFault("it needs " + hex(counter.address) + " for what is visible, which is no memory");
            std::uint32_t value = 1;
            if (!counter.set) {
                std::memcpy(&value, counter.at, 4);
                value += seen;
            }
            std::memcpy(counter.at, &value, 4);
        }
}

void Renderer::hand_over(std::unique_ptr<Job> job) {
    Picture& picture = job->picture;
    // Every place that the picture is drawn to, or read from while it is drawn
    const auto for_places = [&](auto&& work) {
        picture.colour.for_pages(work);
        picture.surface.for_pages(work);
        for (Job::Counter& counter : job->counters)
            if (counter.at)
                work(counter.at);
    };
    bool gated = apart_ && !picture.reads_memory && !picture.background.reads_memory;
    if (gated)
        for_places([&](std::uint8_t*& at) { gated = gated && ram_gate::inside(at); });
    if (!gated) {
        finish();
        return draw_picture(*job);
    }
    for_places([&](std::uint8_t*& at) {
        job->closed.push_back(reinterpret_cast<std::uint8_t*>(reinterpret_cast<std::uintptr_t>(at) & ~std::uintptr_t{ram_gate::kPage - 1}));
        at = ram_gate::inside(at);
    });
    job->closed.insert(job->closed.end(), job->later.pages.begin(), job->later.pages.end());
    std::sort(job->closed.begin(), job->closed.end());
    job->closed.erase(std::unique(job->closed.begin(), job->closed.end()), job->closed.end());
    job->textures = textures_.used();
    constexpr std::uint64_t kWaiting = 16;  // pictures, each with its triangles
    if (handed_ >= kWaiting)
        wait_for(handed_ + 1 - kWaiting);
    ram_gate::close(job->closed);
    handed_++;
    std::vector<std::shared_ptr<const Texture>> released;
    {
        const std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
        released.swap(released_);
    }
    more_.notify_one();
}

void Renderer::draw_jobs() {
    std::unique_lock lock(mutex_);
    while (true) {
        more_.wait(lock, [&] { return stop_ || !jobs_.empty(); });
        if (jobs_.empty())
            return;
        std::unique_ptr<Job> job = std::move(jobs_.front());
        jobs_.pop_front();
        lock.unlock();
        std::exception_ptr failure;
        try {
            draw_picture(*job);
        } catch (...) {
            failure = std::current_exception();
        }
        ram_gate::open(job->closed);
        std::vector<std::shared_ptr<const Texture>> textures = std::move(job->textures);
        job.reset();
        lock.lock();
        std::move(textures.begin(), textures.end(), std::back_inserter(released_));
        finished_++;
        if (failure && !failure_) {
            failure_ = failure;
            failed_ = finished_;
        }
        drawn_.notify_all();
    }
}

void Renderer::wait_for(std::uint64_t picture) {
    std::unique_lock lock(mutex_);
    drawn_.wait(lock, [&] { return finished_ >= picture; });
}

void Renderer::frame() {
    if (!handed_)
        return;
    const std::uint64_t before = std::exchange(last_frame_, handed_);
    wait_for(before);
    const std::lock_guard lock(mutex_);
    if (failure_ && failed_ <= before)
        std::rethrow_exception(std::exchange(failure_, nullptr));
}

void Renderer::finish() {
    wait_for(handed_);
    const std::lock_guard lock(mutex_);
    if (failure_)
        std::rethrow_exception(std::exchange(failure_, nullptr));
}

void Renderer::apart(bool on) {
    finish();
    apart_ = on;
    if (on && !artist_.joinable())
        artist_ = std::thread([this] { draw_jobs(); });
}

bool Renderer::Tile::same_in_all(unsigned line) const {
    for (unsigned row = 0; row < 2; row++) {
        std::uint32_t any = 0;
        for (unsigned k = 0; k < samples; k++)
            any |= covered[k][row];
        for (unsigned o = 0; o < words; o++) {
            const std::size_t at = std::size_t{(o * kTile + line + row) * kTile};
            for (unsigned k = 1; k < samples; k++)
                if (unlike(&sample[0].colour[at], &sample[k].colour[at]) & any)
                    return false;
        }
    }
    return true;
}

template <typename After>
void Renderer::Tile::shade(const Shading& shading, const Triangle* t, unsigned tile_x, unsigned tile_y, unsigned line, After&& after) {
    const auto& results = shading.program.results;
    if (shading.plain) {
        for (unsigned k = 0; k < samples; k++)
            for (unsigned o = 0; o < words; o++)
                for (unsigned row = 0; row < 2 && results[o].same; row++)
                    place_colour(&sample[k].colour[(o * kTile + line + row) * kTile], results[o].value, covered[k][row]);
        return;
    }
    // A pixel's samples only differ in what is there already: mostly they are shaded once.
    const bool once = samples == 1 || !shading.needs_there || same_in_all(line);
    // A program that reads memory runs for all pixels, for it could fail for any.
    const std::uint32_t least = shading.reads_memory ? ~0u : 0;
    std::uint32_t any = least;
    for (unsigned k = 0; k < samples; k++)
        any |= covered[k][0] | covered[k][1];
    for (unsigned k = 0; k < samples; k++) {
        const Covered& here = covered[k];
        if (!once && !(here[0] | here[1]))
            continue;
        if (k == 0 || !once) {
            group.choose(line, once ? any : least | here[0] | here[1]);
            run(shading, t, tile_x, tile_y, sample[k]);
        }
        after(k);
        for (unsigned o = 0; o < words; o++) {
            if (results[o].untouched)
                continue;
            if (results[o].same) {
                for (unsigned row = 0; row < 2; row++)
                    place_colour(&sample[k].colour[(o * kTile + line + row) * kTile], results[o].value, here[row]);
                continue;
            }
            const std::uint32_t* const colours = machine.result(shading.program, o);
            group.eights([&](unsigned lane, unsigned row, unsigned x) {
                std::uint32_t* const to = &sample[k].colour[(o * kTile + line + row) * kTile + x];
                const std::uint32_t* const from = colours + lane;
                const unsigned bits = here[row] >> x & 255;
                if (bits == 255)
                    std::memcpy(to, from, 8 * sizeof *to);
                else if (bits)
                    place_eight(to, from, bits);
            });
        }
    }
}

void Renderer::Tile::run(const Shading& s, const Triangle* t, unsigned tile_x, unsigned tile_y, const Sample& there) {
    const unsigned lanes = group.lanes(), line = group.line;
    alignas(32) float px[kLanes], py[kLanes], w[kLanes], place[3][kLanes], value[4][kLanes];
    // Where the pixels are: on the screen, or from where the planes start
    const auto places = [&](float x0, float y0, float* x, float* y) {
        group.eights([&](unsigned lane, unsigned row, unsigned first) {
            const float down = static_cast<float>(tile_y * kTile + line + row) + 0.5f - y0;
            for (unsigned n = 0; n < 8; n++) {
                x[lane + n] = static_cast<float>(static_cast<int>(tile_x * kTile + first + n)) + 0.5f - x0;
                y[lane + n] = down;
            }
        });
    };
    if (t) {
        places(t->x0, t->y0, px, py);
        if (!t->flat) {
            vitaemu::interpolate(t->w, px, py, nullptr, w, lanes);
            for (unsigned n = 0; n < lanes; n++)
                w[n] = 1.0f / w[n];
        }
    }
    const auto interpolate = [&](int from, float* to) {
        if (from >= 4)
            return vitaemu::interpolate(values + t->values + static_cast<std::size_t>(from - 4) * 3, px, py, t->flat ? nullptr : w, to, lanes);
        alignas(32) float x[kLanes], y[kLanes];
        places(0.0f, 0.0f, x, y);
        std::copy_n(from ? y : x, lanes, to);
    };
    const auto registers = [&](unsigned reg) { return reinterpret_cast<std::uint32_t(*)[kLanes]>(&machine.primary[reg]); };
    unsigned reg = 0;
    for (const Shading::Input& i : s.inputs) {
        if (i.value >= 0) {
            for (unsigned c = 0; c < i.channels; c++) {
                float* const to = i.format == UsseFormat::F32 ? reinterpret_cast<float*>(machine.primary[reg + c].data()) : value[c];
                if (c < i.given)
                    interpolate(i.value + static_cast<int>(c), to);
                else
                    std::fill_n(to, lanes, c == 3 ? 1.0f : 0.0f);
            }
            if (i.format == UsseFormat::F32) {
                reg += i.channels;
            } else if (i.format == UsseFormat::F16) {
                for (unsigned c = 0; c < i.channels; c += 2)
                    as_halves(value[c], c + 1 < i.channels ? value[c + 1] : nullptr, machine.primary[reg++].data(), lanes);
            } else {
                const float* const from[4] = {value[0], i.channels > 1 ? value[1] : nullptr, i.channels > 2 ? value[2] : nullptr, i.channels > 3 ? value[3] : nullptr};
                as_bytes(from, machine.primary[reg++].data(), lanes);
            }
        }
        if (!i.texture)
            continue;
        const Texture& texture = *i.texture;
        if (i.place < 0) {  // the pixel of the same place
            const bool as_is = i.as == Texture::As::Stored && texture.raw == Texture::Raw::Byte && texture.floats.empty();
            group.eights([&](unsigned lane, unsigned row, unsigned first) {
                const unsigned y = std::min(tile_y * kTile + line + row, texture.height - 1), left = tile_x * kTile + first;
                if (as_is && left + 8 <= texture.width) {
                    std::memcpy(&machine.primary[reg][lane], &texture.pixels[std::size_t{y} * texture.width + left], 8 * sizeof(std::uint32_t));
                    return;
                }
                for (unsigned n = 0; n < 8; n++) {
                    const unsigned x = std::min(left + n, texture.width - 1);
                    if (as_is)
                        machine.primary[reg][lane + n] = texture.pixel(x, y);
                    else
                        texture.pixel(x, y, lane + n, texels);
                }
            });
            if (!as_is)
                texture.registers(i.as, i.values, texels, registers(reg), lanes);
        } else {
            for (int c = 0; c < (i.cube ? 3 : 2); c++)
                interpolate(i.place + c, place[c]);
            if (i.divisor) {
                interpolate(i.place + static_cast<int>(i.divisor), value[0]);
                for (unsigned c = 0; c < 2; c++)
                    for (unsigned n = 0; n < lanes; n++)
                        place[c][n] /= value[0][n];
            }
            alignas(32) float levels[kLanes];
            const bool asks = texture.asks_level();
            if (i.cube) {
                if (asks)
                    cube_levels_of(texture, place[0], place[1], place[2], levels, lanes);
                texture.sample_cube(place[0], place[1], place[2], asks ? levels : nullptr, texels, lanes);
                texture.registers(i.as, i.values, texels, registers(reg), lanes);
            } else {
                if (asks)
                    levels_of(texture, place[0], place[1], levels, lanes);
                texture.read(i.as, i.values, place[0], place[1], asks ? levels : nullptr, registers(reg), lanes);
            }
        }
        reg += i.registers;
    }
    for (unsigned o = 0; o < words && s.needs_there; o++)
        group.eights([&](unsigned lane, unsigned row, unsigned first) {
            std::memcpy(&machine.output[o][lane], &there.colour[(o * kTile + line + row) * kTile + first], 8 * sizeof(std::uint32_t));
        });
    machine.run(s.program, const_cast<UsseMachine::Uniforms&>(s.uniforms), s.textures, lanes, view ? &*view : nullptr);
}

namespace {
// The eight tests in their order: never, less, equal, less or equal, and what is not any of these.
template <typename T>
bool passes(std::uint32_t test, T value, T kept) {
    return (test & 1 && value < kept) || (test & 2 && value == kept) || (test & 4 && value > kept);
}

std::uint8_t changed(std::uint32_t how, std::uint8_t kept, std::uint8_t reference) {
    switch (how) {
    case 0:
        return kept;
    case 1:
        return 0;
    case 2:
        return reference;
    case 3:
        return kept == 255 ? kept : static_cast<std::uint8_t>(kept + 1);
    case 4:
        return kept == 0 ? kept : static_cast<std::uint8_t>(kept - 1);
    case 5:
        return static_cast<std::uint8_t>(~kept);
    case 6:
        return static_cast<std::uint8_t>(kept + 1);
    default:
        return static_cast<std::uint8_t>(kept - 1);
    }
}

// The mean of four samples of two 16-bit floats.
std::uint32_t mean(const std::array<std::uint32_t, 4>& of) {
    std::uint32_t out = 0;
    for (unsigned c = 0; c < 2; c++) {
        float sum = 0;
        for (const std::uint32_t v : of)
            sum += from_half(v >> (16 * c) & 0xFFFF);
        out |= static_cast<std::uint32_t>(to_half(sum * 0.25f)) << (16 * c);
    }
    return out;
}
}  // namespace

void Renderer::draw_tile(const Picture& picture, unsigned tile_x, unsigned tile_y, Tile& tile) const {
    tile.words = picture.pixel > 4 ? 2 : 1;
    tile.samples = picture.samples;
    const std::size_t here = std::size_t{tile_y} * ((picture.width + kTile - 1) / kTile) + tile_x;
    // What of the samples is looked at at all. The background gives every pixel its colour.
    bool depths = picture.surface.loads() || picture.surface.stores(), marks = depths;
    for (std::uint32_t at = picture.starts[here]; at < picture.starts[here + 1] && !(depths && marks); at++) {
        const Triangle& t = picture.triangles[picture.binned[at]];
        const std::uint32_t front = t.front;
        depths |= (front >> 22 & 7) != 7 || !(front & kDepthStays) || (front & (kStencilTest | kVisibility)) || t.shading->late;
        marks |= (front & kStencilTest) || picture.masked;
    }
    depths |= picture.masked;
    for (unsigned k = 0; k < picture.samples; k++) {
        if (picture.background.needs_there)
            tile.sample[k].colour.fill(0);
        if (depths)
            tile.sample[k].depth.fill(picture.depth);
        if (marks) {
            tile.sample[k].stencil.fill(static_cast<std::uint8_t>(picture.stencil));
            tile.sample[k].mask.fill(picture.mask);
        }
    }
    tile.view.reset();
    if (picture.reads_memory || picture.background.reads_memory)
        tile.view.emplace(bus_, picture.directory);
    // The samples of the tile's pixels, and where the surface in memory has them.
    const unsigned wide = std::min(kTile, picture.width - tile_x * kTile), high = std::min(kTile, picture.height - tile_y * kTile);
    const auto for_samples = [&](auto&& work) {
        for (unsigned k = 0; k < picture.samples; k++) {
            const unsigned fine_x = picture.fine_x(), fine_y = picture.fine_y();
            const unsigned right = fine_x > 1 && picture.sample_x[k] >= kFine / 2, lower = fine_y > 1 && picture.sample_y[k] >= kFine / 2;
            for (unsigned y = 0; y < high; y++)
                for (unsigned x = 0; x < wide; x++)
                    work(tile.sample[k], y * kTile + x, (tile_x * kTile + x) * fine_x + right, (tile_y * kTile + y) * fine_y + lower);
        }
    };
    if (picture.surface.loads())
        for_samples([&](Tile::Sample& s, std::size_t at, unsigned x, unsigned y) {
            DepthSurface::Sample value{s.depth[at], s.stencil[at], s.mask[at]};
            picture.surface.load(x, y, value);
            s.depth[at] = value.depth;
            s.stencil[at] = value.stencil;
            s.mask[at] = value.mask;
        });
    const auto nothing = [](unsigned) {};
    for (unsigned line = 0; line < kTile; line += 2) {
        for (unsigned k = 0; k < picture.samples; k++)
            tile.covered[k].fill(~0u);
        tile.shade(picture.background, nullptr, tile_x, tile_y, line, nothing);
    }

    const int left = static_cast<int>(tile_x * kTile), top = static_cast<int>(tile_y * kTile);
    tile.values = picture.values.data();
    for (std::uint32_t at = picture.starts[here]; at < picture.starts[here + 1]; at++) {
        const std::uint32_t number = picture.binned[at];
        const Triangle& t = picture.triangles[number];
        // Each side: its value at the samples of the tile's first pixel, and per pixel across and down.
        std::int64_t start[Tile::kSamples][3], across[3], down[3], furthest = 0;
        bool outside = false, everywhere = t.left <= left && t.top <= top && t.right >= left + 31 && t.bottom >= top + 31;
        for (unsigned n = 0; n < 3; n++) {
            const unsigned m = (n + 1) % 3;
            const std::int64_t dx = t.x[m] - t.x[n], dy = t.y[m] - t.y[n];
            bool owns = dy < 0 || (dy == 0 && dx > 0);  // a pixel right on a left or an upper side
            if (t.turned && !(t.turned == 1 ? dx : dy))  // of the two ends of such a line, the other one
                owns = !owns;
            across[n] = -dy * kFine;
            down[n] = dx * kFine;
            bool all_outside = true;
            for (unsigned k = 0; k < picture.samples; k++) {
                start[k][n] = dx * (top * kFine + picture.sample_y[k] - t.y[n]) - dy * (left * kFine + picture.sample_x[k] - t.x[n]) - (owns ? 0 : 1);
                const std::int64_t most = start[k][n] + std::max<std::int64_t>(across[n], 0) * 31 + std::max<std::int64_t>(down[n], 0) * 31;
                const std::int64_t least = start[k][n] + std::min<std::int64_t>(across[n], 0) * 31 + std::min<std::int64_t>(down[n], 0) * 31;
                all_outside &= most < 0;
                everywhere &= least >= 0;
                furthest = std::max({furthest, most, -least});
            }
            outside |= all_outside;
        }
        if (outside)
            continue;
        const std::uint32_t front = t.front, compare = front >> 22 & 7, pass = front >> 25 & 7;
        const bool deep = compare != 7 || !(front & kDepthStays), stencils = front & kStencilTest, visible = front & kVisibility;
        const bool tested = deep || stencils || visible || picture.masked;
        const std::uint32_t counter = (front >> 12 & 3) << 12;  // the rest of the index is below

        // Of the pixels of a sample that are covered, those that pass mask, stencil and depth.
        // What changes them is done as well. ran: whether the program has said what stays.
        const auto test = [&](unsigned k, unsigned line, bool ran) {
            Tile::Covered& covered = tile.covered[k];
            Tile::Sample& sample = tile.sample[k];
            std::uint32_t seen = 0;
            const float in_x = static_cast<float>(picture.sample_x[k]) / kFine - t.x0, in_y = static_cast<float>(picture.sample_y[k]) / kFine - t.y0;
            for (unsigned row = 0; row < 2; row++) {
                const std::size_t first = std::size_t{line + row} * kTile;
                if (picture.masked)
                    for (unsigned n = 0; n < kTile; n++)
                        covered[row] &= ~(std::uint32_t{!sample.mask[first + n]} << n);
                const float y = static_cast<float>(top + static_cast<int>(line + row)) + in_y;
                if (!stencils && !ran) {
                    covered[row] = test_depth({t.z[0], t.z[1], t.z[2], static_cast<float>(left), in_x, y, compare, (front & kDepthStays) != 0}, covered[row],
                                              &sample.depth[first]);
                    seen += static_cast<std::uint32_t>(std::popcount(covered[row]));
                    continue;
                }
                const auto one = [&](unsigned n, unsigned lane) {
                    if (ran && tile.machine.killed(lane))
                        return false;
                    const std::size_t at = first + n;
                    float z = t.z[0] + t.z[1] * (static_cast<float>(left + static_cast<int>(n)) + in_x) + t.z[2] * y;
                    if (ran)
                        tile.machine.replaced(lane, z);
                    z = std::clamp(z, 0.0f, 1.0f);
                    const std::uint32_t s = t.stencil, compared = s >> 8 & 0xFF;
                    const std::uint8_t reference = static_cast<std::uint8_t>(front);
                    std::uint8_t& kept = sample.stencil[at];
                    const bool stays = !stencils || passes<std::uint32_t>(s >> 25 & 7, reference & compared, kept & compared);
                    const bool nearer = stays && passes(compare, z, sample.depth[at]);
                    if (stencils) {
                        const std::uint8_t now = changed(!stays ? s >> 22 & 7 : !nearer ? s >> 19 & 7 : s >> 16 & 7, kept, reference);
                        kept = static_cast<std::uint8_t>((kept & ~s) | (now & s));
                    }
                    if (nearer && !(front & kDepthStays))
                        sample.depth[at] = z;
                    return nearer;
                };
                // The lanes that the program had, or just the pixels where it has not run
                Tile::Group all;
                all.choose(line, ~0u);
                std::uint32_t stay = 0;
                (ran ? tile.group : all).eights([&](unsigned lane, unsigned of, unsigned from) {
                    for (unsigned n = 0; of == row && n < 8; n++)
                        if ((covered[row] >> (from + n) & 1) && one(from + n, lane + n))
                            stay |= 1u << (from + n);
                });
                covered[row] = stay;
                seen += static_cast<std::uint32_t>(std::popcount(stay));
            }
            if (visible && seen)
                picture.counts[counter | t.index].fetch_add(seen, std::memory_order_relaxed);
            return covered[0] | covered[1];
        };

        const int from_x = std::max(t.left - left, 0), to_x = std::min(t.right - left, 31);
        const std::uint32_t columns = from_x > to_x ? 0 : (~0u >> (31 - (to_x - from_x))) << from_x;
        const int first = std::max(t.top - top, 0) & ~1, last = std::min(t.bottom - top, 31);
        if (!everywhere && first <= last && columns)
            for (unsigned k = 0; k < picture.samples; k++) {
                Sides sides{{start[k][0], start[k][1], start[k][2]}, {across[0], across[1], across[2]}, {down[0], down[1], down[2]}, furthest < 1 << 30};
                inside_lines(sides, static_cast<unsigned>(first), static_cast<unsigned>(last), columns, tile.inside[k]);
            }
        for (int line = first; line <= last; line += 2) {
            std::uint32_t any = 0;
            for (unsigned k = 0; k < picture.samples; k++) {
                Tile::Covered& covered = tile.covered[k];
                std::uint32_t some = 0;
                if (everywhere) {
                    covered.fill(~0u);
                    some = 1;
                } else {
                    for (int row = 0; row < 2; row++) {
                        const bool in_rows = line + row >= t.top - top && line + row <= t.bottom - top;
                        covered[static_cast<std::size_t>(row)] = in_rows && columns ? tile.inside[k][line + row] & columns : 0;
                    }
                    some = covered[0] | covered[1];
                }
                // A mask update sets or clears the mask, without any test.
                if (pass == kMaskUpdate) {
                    for (unsigned n = 0; n < 2 * kTile; n++)
                        if (covered[n / kTile] >> (n % kTile) & 1)
                            tile.sample[k].mask[static_cast<std::size_t>(line) * kTile + n] = t.stencil >> 25 & 1;
                    continue;
                }
                if (some && tested && !t.shading->late)
                    some = test(k, static_cast<unsigned>(line), false);
                any |= some;
            }
            if (!any || !t.shading->shades)
                continue;
            if (t.shading->late)  // the program first, then the tests
                tile.shade(*t.shading, &t, tile_x, tile_y, static_cast<unsigned>(line), [&](unsigned k) { test(k, static_cast<unsigned>(line), true); });
            else
                tile.shade(*t.shading, &t, tile_x, tile_y, static_cast<unsigned>(line), nothing);
        }
    }

    if (picture.surface.stores())
        for_samples([&](Tile::Sample& s, std::size_t at, unsigned x, unsigned y) { picture.surface.store(x, y, {s.depth[at], s.stencil[at], s.mask[at]}); });
    if (!picture.colour.written())
        return;
    if (picture.samples > 1 && picture.pixel != 8) {
        const unsigned third = picture.samples == 4 ? 2 : 0, fourth = picture.samples == 4 ? 3 : 1;  // of two samples, each counts twice
        for (unsigned n = 0; n < tile.words * kTile * kTile; n += kTile)
            mean_of_bytes(&tile.sample[0].colour[n], &tile.sample[1].colour[n], &tile.sample[third].colour[n], &tile.sample[fourth].colour[n]);
    } else if (picture.samples > 1) {
        for (unsigned y = 0; y < high; y++)
            for (unsigned o = 0; o < tile.words; o++)
                for (unsigned x = 0; x < wide; x++) {
                    const std::size_t at = std::size_t{o * kTile + y} * kTile + x;
                    // Of two samples, each counts twice
                    const unsigned third = picture.samples == 4 ? 2 : 0, fourth = picture.samples == 4 ? 3 : 1;
                    tile.sample[0].colour[at] =
                        mean({tile.sample[0].colour[at], tile.sample[1].colour[at], tile.sample[third].colour[at], tile.sample[fourth].colour[at]});
                }
    }
    picture.colour.store(tile.sample[0].colour.data(), tile_x, tile_y);
}

}  // namespace vitaemu
