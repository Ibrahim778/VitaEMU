// The work that the driver leaves in its contexts' rings, in the order in which the
// microkernel would start it, and what is written once it is done.
// docs/hardware/gpu.md, STANDINS row 103.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "core/bus.h"
#include "hw/gpu/gpu_memory.h"

namespace vitaemu {

class GpuQueues {
public:
    // A command of a render context: some of a scene's geometry, and what its picture needs.
    static constexpr unsigned kGeometryWords = 191;
    using Geometry = std::array<std::uint32_t, kGeometryWords>;

    explicit GpuQueues(Bus& bus) : bus_(bus) {}

    void reset();
    void geometry(const GpuMemory& microkernel, std::uint32_t context);  // one more command in its ring
    void transfer(const GpuMemory& microkernel, std::uint32_t context);
    void run();  // whatever has nothing left to wait for

    // What does the work; memory is what the context sees.
    std::function<void(GpuMemory& memory, const Geometry& command)> on_geometry;
    std::function<void(GpuMemory& memory, const Geometry& command)> on_scene;
    std::function<void(GpuMemory& memory, const std::vector<std::uint32_t>& words)> on_transfer;
    std::function<void()> on_done;

private:
    struct Context {
        std::uint32_t at;
        Addr directory;
        bool transfers;
        unsigned commands;
    };
    struct Scene {
        std::uint32_t context;
        Addr directory;
        Geometry command;
    };
    bool run_geometry(Context& context);
    bool run_transfer(Context& context);
    bool run_scene(const Scene& scene);
    void add(const GpuMemory& microkernel, std::uint32_t context, bool transfers);

    Bus& bus_;
    std::vector<Context> contexts_;
    std::vector<Scene> scenes_;
};

}  // namespace vitaemu
