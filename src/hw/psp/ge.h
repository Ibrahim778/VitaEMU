// The PSP's graphics engine (GE): it reads a list of commands from memory and makes pictures in
// its 2 MiB of video RAM (design 2026-12-23-allegrex, stage 4). It knows nothing of who owns it:
// it takes a bus of physical addresses, a clock, and says when its interrupt line changes.
// The command numbers are those of the reconstruction; what each does is from general knowledge
// of the PSP, written from memory, and every rule of it is an assumption.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "core/bus.h"
#include "core/device.h"
#include "core/scheduler.h"
#include "hw/psp/ge_texture_clock.h"

namespace vitaemu {

class RegisterList;
class Workers;

// A command, value or address the engine does not know: the run stops and says which.
struct GeUnknown : std::runtime_error {
    explicit GeUnknown(const std::string& what) : std::runtime_error("GE: " + what) {}
};

namespace ge {

// The commands that are acted on by name; the rest only keep their value.
namespace cmd {
inline constexpr unsigned vadr = 0x01, iadr = 0x02, prim = 0x04, bezier = 0x05, spline = 0x06, bbox = 0x07, jump = 0x08,
                          bjump = 0x09, call = 0x0A, ret = 0x0B, end = 0x0C, signal = 0x0E, finish = 0x0F, base = 0x10,
                          vtype = 0x12, offset = 0x13, origin = 0x14, region1 = 0x15, region2 = 0x16, lte = 0x17,
                          le0 = 0x18, cle = 0x1C, bce = 0x1D, tme = 0x1E, fge = 0x1F, dte = 0x20, abe = 0x21,
                          ate = 0x22, zte = 0x23, ste = 0x24, aae = 0x25, pce = 0x26, cte = 0x27, loe = 0x28,
                          bonen = 0x2A, boned = 0x2B, weight0 = 0x2C, divide = 0x36, ppm = 0x37, pface = 0x38,
                          worldn = 0x3A, worldd = 0x3B, viewn = 0x3C, viewd = 0x3D, projn = 0x3E, projd = 0x3F,
                          tgenn = 0x40, tgend = 0x41, sx = 0x42, sy = 0x43, sz = 0x44, tx = 0x45, ty = 0x46, tz = 0x47,
                          su = 0x48, sv = 0x49, tu = 0x4A, tv = 0x4B, offsetx = 0x4C, offsety = 0x4D, shade = 0x50,
                          nrev = 0x51, material = 0x53, mec = 0x54, mac = 0x55, mdc = 0x56, msc = 0x57, maa = 0x58,
                          mk = 0x5B, ac = 0x5C, aa = 0x5D, lmode = 0x5E, ltype0 = 0x5F, lx0 = 0x63, ldx0 = 0x6F,
                          lka0 = 0x7B, lks0 = 0x87, lko0 = 0x8B, lac0 = 0x8F, cull = 0x9B, fbp = 0x9C, fbw = 0x9D,
                          zbp = 0x9E, zbw = 0x9F, tbp0 = 0xA0, tbw0 = 0xA8, cbp = 0xB0, cbw = 0xB1, xbp1 = 0xB2,
                          xbw1 = 0xB3, xbp2 = 0xB4, xbw2 = 0xB5, tsize0 = 0xB8, tmap = 0xC0, tshade = 0xC1,
                          tmode = 0xC2, tpf = 0xC3, cload = 0xC4, clut = 0xC5, tfilter = 0xC6, twrap = 0xC7,
                          tlevel = 0xC8, tfunc = 0xC9, tec = 0xCA, tflush = 0xCB, tsync = 0xCC, fog1 = 0xCD,
                          fog2 = 0xCE, fc = 0xCF, tslope = 0xD0, fpf = 0xD2, cmode = 0xD3, scissor1 = 0xD4,
                          scissor2 = 0xD5, minz = 0xD6, maxz = 0xD7, ctest = 0xD8, cref = 0xD9, cmsk = 0xDA,
                          atest = 0xDB, stest = 0xDC, sop = 0xDD, ztest = 0xDE, blend = 0xDF, fixa = 0xE0, fixb = 0xE1,
                          dith1 = 0xE2, lop = 0xE6, zmsk = 0xE7, pmsk1 = 0xE8, pmsk2 = 0xE9, xstart = 0xEA,
                          xpos1 = 0xEB, xpos2 = 0xEC, xsize = 0xEE, ap2 = 0xF7;
}

inline constexpr Addr kVideoRam = 0x04000000;
inline constexpr std::uint32_t kVideoRamSize = 2 * 1024 * 1024;

// One level of a texture, decoded: red in the lowest byte. Of a larger one only the first 512
// texels each way are there, which its coordinates never leave.
struct Image {
    unsigned width = 0, height = 0, full_width = 0, full_height = 0;
    std::vector<std::uint32_t> texels;
};

// A vertex as it is read, before any transformation.
struct Source {
    float weight[8] = {};
    float uv[2] = {};
    float color[4] = {};
    float normal[3] = {};
    float position[3] = {};
};

// A vertex in clip space: what the clipper interpolates, all floats.
struct Clip {
    enum { x, y, z, w, r, g, b, a, sr, sg, sb, u, v, q, fog, count };
    float f[count] = {};
};

// A vertex in the drawing area: x and y in sixteenths of a pixel.
struct Screen {
    std::int32_t x = 0, y = 0;
    float z = 0, iw = 1;
    float r = 0, g = 0, b = 0, a = 0, sr = 0, sg = 0, sb = 0;
    float u = 0, v = 0, q = 1;  // u and v in texels of level 0, before the division by q
    float fog = 1;
};

// What the pixels of a primitive need, taken from the registers as the primitive comes.
struct State {
    std::uint32_t fb = 0, zb = 0;  // offsets in the video RAM
    unsigned fb_width = 0, zb_width = 0, format = 0;
    int left = 0, top = 0, right = -1, bottom = -1;  // inclusive
    unsigned minz = 0, maxz = 0xFFFF;
    bool clear = false, clear_color = false, clear_alpha = false, clear_depth = false;
    bool textured = false, fogged = false, dithered = false, blended = false;
    bool alpha_test = false, depth_test = false, stencil_test = false, color_test = false, logic = false;
    bool depth_write = false, through = false, specular = false;
    // texture
    std::vector<std::shared_ptr<const Image>> levels;
    std::vector<GeTextureClock::Level> memory;  // of the levels, if `clock`
    GeTextureClock* clock = nullptr;            // is told of each texel
    unsigned function = 0;
    bool texture_alpha = false, doubled = false, clamp_u = false, clamp_v = false;
    unsigned min_filter = 0, mag_filter = 0, level_mode = 0;
    int bias = 0;  // sixteenths of a level
    float slope = 0;
    std::uint32_t env = 0, fog_color = 0;
    // tests and writes
    unsigned alpha_func = 0, alpha_ref = 0, alpha_mask = 0xFF;
    unsigned stencil_func = 0, stencil_ref = 0, stencil_mask = 0xFF;
    unsigned sfail = 0, zfail = 0, zpass = 0, depth_func = 0, color_func = 0, logic_op = 0;
    std::uint32_t color_ref = 0, color_mask = 0;
    unsigned source_factor = 0, dest_factor = 0, equation = 0;
    std::uint32_t fix_a = 0, fix_b = 0, keep = 0;  // keep: bits of the pixel that are not written
    std::array<std::int8_t, 16> dither{};
    // Only with --psp-exact, and set only with `exact`:
    bool exact = false, antialiased = false;
    std::uint32_t depth_order = 0;  // of the depth buffer in memory (ge_exact::depth_place)
    int shift_x = 0, shift_y = 0;   // what region 1 takes off, and whether pixels go by fours the other way round
    bool reversed = false;
};

struct Primitive {
    enum class Kind : std::uint8_t { triangle, sprite, line, point };
    Kind kind = Kind::triangle;
    std::uint32_t state = 0;
    Screen v[3];
};

}  // namespace ge

class Ge : public Device {
public:
    static constexpr std::uint64_t kClockHz = 166'000'000;
    // Workers: how many host threads draw; 0 for as many as the software SGX takes. The picture
    // is the same with any number. `now` is the time of the access being made; bus and
    // scheduler must outlive the engine.
    Ge(Bus& bus, Scheduler& scheduler, std::function<Picoseconds()> now, unsigned workers = 0);
    ~Ge() override;
    Ge(const Ge&) = delete;
    Ge& operator=(const Ge&) = delete;
    Ge(Ge&&) = delete;
    Ge& operator=(Ge&&) = delete;

    std::function<void(bool)> on_interrupt;  // the line's level changed
    std::function<void()> on_alarm_set;      // an access has made something due

    // The registers at 0xBD400000, 4 KiB.
    const char* name() const override { return "GE"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;
    // The video RAM's control at 0xBD500000, 4 KiB.
    std::shared_ptr<Device> edram_control() const;

    // Since the engine was made: what its time is counted from.
    std::uint64_t pixels() const { return pixels_; }
    // The engine runs at this clock, which may change, and waits for its textures (docs/hardware/psp.md, "Time").
    void take_time(std::function<std::uint64_t()> clock_hz);
    // Vertices, pixels and memory as a PSP has them, bit for bit where that is known (docs/hardware/psp.md, "Exactly").
    void be_exact() { exact_ = true; }
    // Where what is at `offset` of a mirror of the video RAM is, with be_exact. The second mirror, and the last
    // (`wide`) undo the order of a depth buffer.
    std::uint32_t mirrored(std::uint32_t offset, bool wide) const;
    std::uint64_t vertices() const { return vertices_; }
    unsigned workers() const;
    // Whether they are there: they come with the first picture that is worth sharing.
    bool has_threads() const { return workers_ != nullptr; }

private:
    struct Format;  // of a vertex
    struct Lights;

    // ge.cpp
    void run_list();
    bool command(std::uint32_t word);  // false: the list is over
    void matrix(unsigned number_command, float* values, unsigned count, std::uint32_t arg);
    Addr address(std::uint32_t arg) const;  // of VADR, IADR, JUMP and the like
    void settle();                          // the work is done: interrupts, and the run bit
    void update_line();
    void transfer();
    void read_memory(Addr addr, void* out, std::size_t size);
    std::uint8_t* memory(Addr addr, std::size_t size);  // nullptr: not there in one piece
    void write_memory(Addr addr, const void* data, std::size_t size);
    Addr in_video(Addr addr, std::size_t& size) const;
    void copy_within(Addr from, Addr to, std::size_t size);
    std::uint32_t arg(unsigned command) const { return regs_[command] & 0xFFFFFF; }
    bool on(unsigned command) const { return regs_[command] & 1; }
    float value(unsigned command) const;  // a 24-bit float

    // ge_vertex.cpp
    Format vertex_format() const;
    ge::Source fetch(const Format& format, unsigned index);
    std::vector<ge::Source> fetch_all(const Format& format, unsigned count);  // and moves VADR or IADR on
    ge::Clip transform(const Format& format, const ge::Source& source, const Lights* lights);
    ge::Screen project(const ge::Clip& clip) const;
    static ge::Screen through(const Format& format, const ge::Source& source);
    std::unique_ptr<Lights> lights() const;
    static void light(const Lights& lights, const float* position, const float* normal, const float* vertex_color,
                      ge::Clip& out);
    void primitive(std::uint32_t arg);
    void patch(std::uint32_t arg, bool spline);
    void bounding_box(std::uint32_t arg);
    // `order`: indices into `source`, taken as the primitive type says. `patched`: the triangles of
    // a curve, which have their own switch for culling.
    void assemble(const Format& format, const std::vector<ge::Source>& source, const std::vector<std::uint32_t>& order,
                  unsigned type, bool patched);
    void triangle(const Format& format, ge::Clip a, ge::Clip b, ge::Clip c, unsigned cull);
    void triangle(ge::Screen a, ge::Screen b, ge::Screen c,
                  unsigned cull);  // cull: 0 none, 1 keep clockwise, 2 the other

    // ge_exact_vertex.cpp: the same with the engine's own numbers
    struct Exact;
    ge::Source exact_fetch(const Format& format, const std::uint8_t* bytes);
    ge::Clip exact_place(const Format& format, const ge::Source& source) const;
    bool exact_project(const ge::Clip& clip, ge::Screen& out) const;
    void exact_assemble(const Format& format, const std::vector<ge::Source>& source,
                        const std::vector<std::uint32_t>& order, unsigned type, bool patched);
    void exact_triangle(const ge::Clip (&v)[3], unsigned cull);
    void exact_patch(std::uint32_t arg, bool spline);

    // ge_texture.cpp
    void load_clut(std::uint32_t arg);
    struct Kept {
        std::shared_ptr<const ge::Image> image;
        std::uint32_t from = 0, to = 0;  // in video RAM; empty for main memory
    };
    Kept texture_level(unsigned level);
    void forget_textures(std::uint32_t from, std::uint32_t to);  // those made from this part of video RAM

    // ge_draw.cpp
    std::uint32_t make_state(bool through);  // the number of the state in the batch
    void add(const ge::Primitive& primitive);
    void flush();
    bool pending_overlaps(std::uint32_t from, std::uint32_t to) const;  // offsets in video RAM
    // The part of the video RAM that the frame or the depth buffer has there, up to that pixel.
    std::pair<std::uint32_t, std::uint32_t> extent(const ge::State& state, bool depth, std::uint64_t right,
                                                   std::uint64_t bottom) const;
    std::uint32_t depth_order() const;
    std::uint32_t target_offset(unsigned pointer, unsigned width) const;

    Bus& bus_;
    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;
    std::unique_ptr<Workers> workers_;
    unsigned worker_count_ = 0;
    std::shared_ptr<RegisterList> edram_;

    std::array<std::uint32_t, 256> regs_{};
    std::array<float, 96> bone_{};
    std::array<float, 12> world_{}, view_{}, tgen_{};
    std::array<float, 16> proj_{};

    std::uint32_t list_ = 0, stall_ = 0, vadr_ = 0, iadr_ = 0, oadr_ = 0, oadr1_ = 0, oadr2_ = 0, radr1_ = 0,
                  radr2_ = 0;
    bool running_ = false, visible_ = false;
    unsigned depth_ = 0;  // of CALL
    std::uint32_t pending_ = 0, enabled_ = 0, raised_ = 0;
    std::uint32_t geometry_clock_ = 0, edram_size_ = 4;
    bool line_ = false, ended_ = false;
    std::uint64_t event_ = 0;  // in the scheduler; 0: none
    Picoseconds busy_until_ = 0;

    // what waits to be drawn
    std::vector<ge::State> states_;
    std::vector<ge::Primitive> batch_;
    bool state_fresh_ = false;                          // states_.back() is what the registers say
    std::uint32_t dirty_right_ = 0, dirty_bottom_ = 0;  // of the batch, in pixels

    std::array<std::uint8_t, 1024> clut_{};
    std::uint32_t clut_version_ = 0;
    using Key = std::tuple<Addr, unsigned, unsigned, unsigned, unsigned, bool, std::uint32_t>;
    std::map<Key, Kept> textures_;

    std::uint64_t pixels_ = 0, vertices_ = 0, commands_ = 0;
    std::function<std::uint64_t()> clock_hz_;  // with it, and only then:
    std::unique_ptr<GeTextureClock> texture_clock_;

    bool exact_ = false;                 // with it, and only then:
    std::array<float, 2> carried_uv_{};  // of the last vertex that had them
    std::array<float, 3> carried_normal_{};
    int zero_normal_ = 1;  // which way a normal of nothing looks
};

}  // namespace vitaemu
