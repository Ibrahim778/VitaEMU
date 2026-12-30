// Draws what the GPU was asked to: the geometry of a scene is transformed as its commands
// come, and the picture is drawn tile by tile once the scene is complete.
// docs/hardware/gpu.md, STANDINS row 106.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <thread>
#include <vector>

#include "core/ram_gate.h"
#include "hw/gpu/geometry_size.h"
#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/gpu_queues.h"
#include "hw/gpu/gpu_time.h"
#include "hw/gpu/kept_tiles.h"
#include "hw/gpu/pds.h"
#include "hw/gpu/programs.h"
#include "hw/gpu/texture.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

class Crew;
class Workers;

class Renderer {
public:
    using Command = GpuQueues::Geometry;

    // workers: how many host threads draw; 0 for as many as suit this PC. The picture is the same.
    explicit Renderer(Bus& bus, unsigned workers = 0);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    Renderer& operator=(Renderer&&) = delete;
    void reset();
    // A page of geometry memory that the tiler needs: before which shape of which of the draws that its
    // target has so far, after how many of the clocks, for which core and which part of the picture.
    struct Page {
        std::uint32_t draw, shape;
        std::uint64_t clocks;
        std::uint8_t core, part;
    };
    // Both throw GpuFault for memory that is not there and GpuUnknown for whatever is asked
    // that is not known. What it is for the GPU, by gpu_time.h. pages: gets those that it needs.
    GpuWork geometry(Addr directory, const Command& command, const CodeBases& bases,
                     std::vector<Page>* pages = nullptr);
    GpuWork scene(Addr directory, const Command& command, const CodeBases& bases);
    // The same as the units have it. target: which geometry; details: what the registers of the pixels'
    // part are set to, in the driver's order; background: what the picture has where nothing is drawn.
    using Details = std::array<std::uint32_t, 64>;
    struct Background {
        std::array<std::uint32_t, 3> state{};  // its programs
        std::uint32_t width = 0,
                      height = 0;  // in pixels, across which its texture coordinates go from 0 to 1; 0: not so
    };
    // Of a picture that is drawn in parts: only what comes before this shape of this draw is, and the
    // rest waits. keeps: the depth of what is drawn goes to memory, for the parts that follow.
    struct Part {
        std::uint32_t draw, shape;
        bool keeps;
    };
    GpuWork scene(Addr directory, std::uint32_t of, const Background& background, const Details& details,
                  const CodeBases& bases, const Part* part = nullptr);
    // The pages that the draws need which wait, on their own
    std::vector<Page> pages(Addr directory, std::uint32_t of);

    // Apart: scene() only prepares a picture, and another thread draws it: one the small ones (quick),
    // which geometry is made from, one all others. A picture waits for those before it that it
    // has memory or a texture in common with. Until it is drawn, the memory that it is drawn to
    // is closed (core/ram_gate.h), so that nobody can tell.
    // A picture whose programs read memory or write to it, or that goes to memory without gates,
    // is drawn at once.
    void apart(bool on);
    void set_clock(std::uint64_t hz) { mhz_ = static_cast<double>(hz) / 1e6; }  // for how many clocks memory takes
    double mhz() const { return mhz_; }
    void have_retail_memory() { shop_ = true; }  // of a console from a shop
    // The start of a new frame: waits for the pictures from before the last one, and throws
    // what was thrown for the first of them that failed. The same for all pictures.
    void frame();
    void finish();
    // For whoever copies later from memory that pictures are drawn to: between the pictures so far and those to come.
    // It may outlive this. nullptr: nothing is drawn apart.
    std::shared_ptr<ram_gate::Turn> turn(std::span<const std::span<const std::uint8_t>> of);

    static constexpr unsigned kTile = 32;
    // How many tiles were not drawn, because the same had been drawn there before
    std::uint64_t tiles_copied() const { return tiles_copied_; }
    // The memory for that. When a picture has passed the limit, all is forgotten before the next one.
    std::size_t kept_bytes() const { return kept_words_ * 4; }
    void keep_at_most(std::size_t bytes) { keep_at_most_ = bytes; }

private:
    // The registers of the tiler, which the commands of a scene change as they go.
    struct State {
        std::uint32_t front = 0, bias = 0, stencil = 0;
        std::array<std::uint32_t, 3> back{};    // the same three for back faces, when the sides differ
        std::array<std::uint32_t, 3> shader{};  // the programs that fetch for the pixels
        std::array<std::uint32_t, 2> clip{};
        std::array<float, 6> viewport{};
        std::uint32_t outputs = 0, cull = 0, coordinates = 0, halves = 0;
        float least_w = 0;
    };
    struct Draw {
        State state;
        std::vector<float> vertices;               // stride floats each: x, y, z, w, then what is interpolated
        std::vector<std::array<float, 2>> places;  // of the vertices in the picture, about: for measure()
        unsigned stride = 0;
        unsigned values = 0;                 // how many are interpolated: those after the place
        unsigned size_at = 0;                // of a point's size among them, if they have one
        unsigned planes_at = 0, planes = 0;  // of the distances to the planes that it is cut at
        unsigned ends = 3;                   // of a triangle; 2 of a line, 1 of a point
        bool sprites = false;                // its pixels ask for their place in a point
        std::vector<std::uint32_t> corners;  // so many vertices for each
        std::vector<std::uint8_t> sides;     // of triangles with marked edges: which are there, a bit each
        // Of the picture, about: how many of its shapes are in it, their pixels and the tiles that they touch
        std::uint32_t seen = 0;
        double pixels = 0, tiles = 0;
        double within = 0;                   // tiles of the smallest box that has all of its shapes
        unsigned bytes = 0;                  // that its values take in the geometry memory, for each vertex
        std::uint64_t began = 0, ended = 0;  // in clocks of its geometry
        std::uint64_t at(std::size_t shape) const {
            return began + (corners.empty() ? 0 : (ended - began) * shape * ends / corners.size());
        }
    };
    // Once a program asks where it runs: its uniforms on every other pipe, for they may follow from that. Those of
    // pipe 0 of core 0 are apart, and all there is for programs that do not ask.
    using Elsewhere = std::vector<UsseMachine::Uniforms>;
    static void spread(const UsseMachine::Uniforms& uniforms, Elsewhere& elsewhere);
    // Of a picture that is drawn in parts: whether memory has the depth of 32 x 32 samples, line by line
    using DepthParts = std::vector<std::uint8_t>;
    struct Target {
        State state;
        UsseMachine::Uniforms uniforms{};  // of the vertices
        Elsewhere elsewhere;
        std::vector<Draw> draws;
        std::uint32_t screen = 0, samples = 0, places = 0;
        GeometrySize size;
        std::shared_ptr<DepthParts> depths;  // what of the depth the parts before this one have left
    };
    struct Shading;
    struct Triangle;
    struct Portion;
    struct Picture;
    struct Tile;
    struct Job;
    class Turn;
    struct Alive {  // for turns that are left when the renderer has gone
        std::shared_mutex mutex;
        Renderer* renderer = nullptr;
    };
    struct Hand;  // what a thread that draws pictures has for itself

    static void state_block(GpuView& memory, State& state, const PdsProgram& from);
    // The vertices of a draw that are still to be worked out, with all that is needed for it.
    struct Vertices;
    struct Same {  // for all vertices of the draws between two changes
        UsseMachine::Uniforms uniforms;
        Elsewhere elsewhere;
    };
    // A draw goes through these one after the other: its command is read; which vertices it has; the vertices, a few at
    // a time; then what follows from their places. The last three can be on any thread, each with a machine of its own.
    void draw(GpuView& memory, const CodeBases& bases, Target& target, const std::array<std::uint32_t, 6>& words,
              Vertices& of);
    void number(Vertices& of, unsigned worker, Addr directory);
    void work_out(Vertices& of, unsigned worker, std::size_t number, Addr directory);
    struct Line;  // all draws on their way
    static void place(Draw& draw, std::size_t first, std::size_t count);
    // Of what a draw covers in the picture; shapes: gets those that the tiler takes memory for
    struct InPicture {
        std::uint32_t corner;                   // the first of its corners
        std::int16_t left, top, right, bottom;  // in the tiler's tiles
        bool several;  // whether it is a triangle in more than one tile each way: `at` says where
        std::array<std::array<float, 2>, 3> at;
    };
    static void measure(const Target& target, Draw& draw, std::vector<InPicture>* shapes);
    // The memory for them, which depends on those before: gives the pages that they need.
    static void take_memory(Target& target, std::size_t number, const std::vector<InPicture>& shapes,
                            std::vector<Page>& pages);
    // Takes those that come before a part's end from a target
    static std::vector<Draw> first_draws(Target& target, const Part& part);
    // each_tile: gets the program if it asks for the tile, so that it has to run again for each
    void run_once(GpuView& memory, const CodeBases& bases, std::uint32_t shader, UsseMachine::Uniforms& uniforms,
                  Elsewhere& elsewhere, std::shared_ptr<const UsseProgram>* each_tile = nullptr);
    std::vector<const Texture*> textures_of(GpuView& memory, const UsseProgram& program,
                                            const UsseMachine::Uniforms& uniforms, const Elsewhere& elsewhere,
                                            TextureCache::Later* later);
    // own: the picture that is given this as its background, and that
    Shading shading(GpuView& memory, const CodeBases& bases, const std::array<std::uint32_t, 3>& words, const State* of,
                    TextureCache::Later& later, const Picture* own = nullptr, const Background* background = nullptr,
                    bool behind = false, unsigned samples = 1);
    // depth_step: the unit of a depth bias
    static void set_up(const Draw& draw, unsigned number, const Picture& picture, Portion& portion);
    static void prepare(Job& job, Hand& hand);  // its triangles, from the vertices
    static void prepare(Job& job, Portion& portion);
    void draw_picture(Job& job, Hand& hand);
    void hand_over(std::unique_ptr<Job>& job);  // which is still there if it is drawn at once
    void wait_for(std::uint64_t picture);       // and all before it
    void wait_for_loads(std::uint64_t picture);
    void draw_jobs(bool quick);  // what the other threads do
    void number_looks(Job& job);
    void draw_tile(Picture& picture, unsigned x, unsigned y, Tile& tile, KeptTiles* kept) const;

    Bus& bus_;
    std::map<std::array<std::uint32_t, 2>, Target> targets_;  // by the address space and what names it there
    TextureCache textures_;
    ProgramCache programs_;
    // For vertices, on threads of their own: others may be drawing meanwhile. The first is
    // also for what is the same for all of a draw.
    struct Corners;
    std::atomic<unsigned> urgent_{0};  // what the console's thread will soon wait for: vertices and small pictures
    std::unique_ptr<Line> line_;
    std::unique_ptr<Crew> corner_workers_;                   // which look at that
    std::vector<std::unique_ptr<Corners>> corner_machines_;  // one for each worker
    // Of draw_picture: what was drawn before at each tile of the largest picture there can be, and
    // the numbers of what the tiles of a picture share
    static constexpr unsigned kTilesAcross = 4096 / kTile;
    std::vector<KeptTiles> kept_tiles_;
    mutable std::atomic<std::size_t> kept_words_{0};
    std::atomic<std::size_t> keep_at_most_{128u << 20};
    ByWords<std::uint64_t> looks_;
    std::uint64_t looks_given_ = 0;
    mutable std::atomic<std::uint64_t> tiles_copied_{0};

    // The pictures that are drawn apart, numbered from 1 on.
    bool apart_ = false;
    double mhz_ = 111;
    bool shop_ = false;
    std::uint64_t handed_ = 0, last_frame_ = 0;
    std::mutex mutex_;  // of all that follows
    std::condition_variable more_, drawn_;
    std::deque<std::unique_ptr<Job>> jobs_;                 // in their order, from the first one that is not drawn
    std::vector<Turn*> turns_;                              // that somebody has
    std::vector<std::shared_ptr<const Texture>> released_;  // for this thread to give back
    std::uint64_t finished_ = 0, failed_ = 0;               // up to which all are drawn, and the first that failed
    std::exception_ptr failure_;
    bool stop_ = false;
    std::array<std::unique_ptr<Hand>, 2> hands_;  // the second one for small pictures
    std::array<std::thread, 2> artists_;
    std::shared_ptr<Alive> alive_;
};

}  // namespace vitaemu
