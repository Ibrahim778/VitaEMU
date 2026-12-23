// Draws what the GPU was asked to: the geometry of a scene is transformed as its commands
// come, and the picture is drawn tile by tile once the scene is complete.
// docs/hardware/gpu.md, STANDINS row 106.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/gpu_queues.h"
#include "hw/gpu/pds.h"
#include "hw/gpu/texture.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

class Workers;

class Renderer {
public:
    using Command = GpuQueues::Geometry;

    explicit Renderer(Bus& bus);
    ~Renderer();
    void reset();
    // Both throw GpuFault for memory that is not there and GpuUnknown for whatever is asked
    // that is not known.
    void geometry(Addr directory, const Command& command, const CodeBases& bases);
    void scene(Addr directory, const Command& command, const CodeBases& bases);

    static constexpr unsigned kTile = 32;

private:
    // The registers of the tiler, which the commands of a scene change as they go.
    struct State {
        std::uint32_t front = 0, bias = 0, stencil = 0;
        std::array<std::uint32_t, 3> back{};  // the same three for back faces, when the sides differ
        std::array<std::uint32_t, 3> shader{};  // the programs that fetch for the pixels
        std::array<std::uint32_t, 2> clip{};
        std::array<float, 6> viewport{};
        std::uint32_t outputs = 0, cull = 0, coordinates = 0, halves = 0;
        float least_w = 0;
    };
    struct Draw {
        State state;
        std::vector<float> vertices;  // stride floats each: x, y, z, w, then what is interpolated
        unsigned stride = 0;
        std::vector<std::uint32_t> triangles;
    };
    struct Target {
        State state;
        UsseMachine::Uniforms uniforms{};  // of the vertices
        std::vector<Draw> draws;
    };
    struct Shading;
    struct Triangle;
    struct Picture;
    struct Tile;

    void state_block(GpuView& memory, State& state, std::uint32_t at, unsigned words);
    void draw(GpuView& memory, const CodeBases& bases, Target& target, const std::array<std::uint32_t, 6>& words);
    void run_once(GpuView& memory, const CodeBases& bases, std::uint32_t shader, UsseMachine::Uniforms& uniforms);
    std::vector<const Texture*> textures_of(GpuView& memory, const UsseProgram& program, const UsseMachine::Uniforms& uniforms);
    Shading shading(GpuView& memory, const CodeBases& bases, const std::array<std::uint32_t, 3>& state, const State* of);
    // depth_step: the unit of a depth bias
    void set_up(const Draw& draw, unsigned number, float depth_step, std::vector<Triangle>& out) const;
    void draw_tile(const Picture& picture, unsigned x, unsigned y, Tile& tile) const;

    Bus& bus_;
    std::map<std::uint32_t, Target> targets_;  // by where the render target's own data are
    TextureCache textures_;
    std::unique_ptr<UsseMachine> machine_;  // for vertices and what is the same for all pixels
    std::unique_ptr<Workers> workers_;
    std::vector<std::unique_ptr<Tile>> tiles_;  // one for each worker
};

}  // namespace vitaemu
