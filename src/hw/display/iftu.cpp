#include "hw/display/iftu.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vitaemu {

namespace {

constexpr Addr kStart = 0x000, kState = 0x004, kStatus = 0x040, kEnable = 0x050, kPath = 0x058, kBackground = 0x080,
               kAlpha = 0x08C, kField = 0x090, kOwnAlpha = 0x0A0, kMatrixOn = 0x100, kFilter = 0x180;
// The two matrices, each two words of offsets and then its coefficients: for a source of Y, Cb
// and Cr, and for one of red, green and blue. Only the second has limits.
constexpr Addr kToRgb = 0x104, kFromRgb = 0x130;
constexpr std::uint32_t kFirstYCbCr = 0x10000;  // formats from here on have Y, Cb and Cr
constexpr std::uint32_t kFrame = 1;  // of the status: which bit it is is not known (docs/STANDINS.md, 99)
constexpr Addr kSelect[2] = {0x10, 0x18};
constexpr Addr kBlend = 0x20;
constexpr std::uint32_t kOver = 4, kOverMultiplied = 2;

Addr bank_at(unsigned bank) { return 0x200 + 0x100 * bank; }

std::int32_t coefficient(std::uint32_t v) { return static_cast<std::int32_t>(v << 20) >> 20; }  // 12 bits, 512 is 1

}  // namespace

bool IftuEngine::has(Addr o) {
    if (o >= 0x400 || (o & 3))
        return false;
    if (o >= 0x200) {
        o &= 0xFF;
        return o <= 0x08 || (o >= 0x20 && o <= 0x28) || (o >= 0x40 && o <= 0x4C) || o == 0x54 || o == 0x58 ||
               (o >= 0x60 && o <= 0x6C) || (o >= 0x80 && o <= 0x88) || (o >= 0xA0 && o <= 0xA8) || o == 0xB4 || o == 0xB8 ||
               (o >= 0xC0 && o <= 0xD4);
    }
    return o == kEnable || o == kPath || (o >= kBackground && o <= kField) || o == kOwnAlpha || (o >= kMatrixOn && o <= 0x168) ||
           o == kFilter;
}

bool IftuEngine::shows(unsigned bank) const {
    return !(at(bank_at(bank) + 0x4C) & 1) && at(bank_at(bank) + 0x44) && at(bank_at(bank) + 0x48);
}

Surface IftuEngine::source(unsigned bank) const {
    const Addr b = bank_at(bank);
    return {at(b + 0x40), at(b + 0x44), at(b + 0x48), {at(b), at(b + 4), at(b + 8)}, at(b + 0x54), at(b + 0x58)};
}

Surface IftuEngine::target(unsigned bank) const {
    const Addr b = bank_at(bank) + 0x80;
    return {at(b + 0x20), at(b + 0x24), at(b + 0x28), {at(b), at(b + 4), at(b + 8)}, at(b + 0x34), at(b + 0x38)};
}

const char* IftuEngine::matrix(bool to_rgb, Matrix& k) const {
    const Addr block = to_rgb ? kToRgb : kFromRgb;
    k.nothing = true;
    bool any = false;
    for (unsigned i = 0; i < 9; i++) {
        k.m[i] = coefficient(at(block + 8 + 4 * i));
        any = any || k.m[i];
        k.nothing = k.nothing && k.m[i] == (i % 4 == 0 ? 0x200 : 0);
    }
    for (unsigned i = 0; i < 3; i++) {
        const Addr clamp = 0x15C + (i ? 8 : 0);
        const std::int32_t offset = static_cast<std::int32_t>(at(block + (i ? 4 : 0)) & 0x3FF);
        k.less[i] = to_rgb ? offset : 0;
        k.add[i] = to_rgb ? 0 : offset;
        k.high[i] = to_rgb ? 0x3FF : static_cast<std::int32_t>(at(clamp) & 0x3FF);
        k.low[i] = to_rgb ? 0 : static_cast<std::int32_t>(at(clamp + 4) & 0x3FF);
        k.nothing = k.nothing && k.less[i] == 0 && k.add[i] == 0 && k.high[i] == 0x3FF && k.low[i] == 0;
        if (k.low[i] > k.high[i])
            return "limits the wrong way round";
    }
    if (to_rgb && !any)
        return "no matrix from Y, Cb and Cr to red, green and blue";
    return nullptr;
}

const char* IftuEngine::convert(Bus& bus, unsigned bank, std::vector<Pixel>& out, const VipMemory& vip_memory) const {
    const Addr b = bank_at(bank);
    Surface from = source(bank);
    const Surface to = target(bank);
    if (kind_of(from.format) == PixelKind::Unknown || kind_of(to.format) == PixelKind::Unknown)
        return "a pixel format that is not modelled";
    if (!to.width || !to.height || to.width > 4096 || to.height > 4096)
        return "a target without a size";
    if (from.format == kVipPicture) {
        const unsigned space = static_cast<unsigned>(from.at[0] >> 29);
        if (space > 1 || !vip_memory)
            return "a picture of the VIP in a memory that is not known";
        from.at[1] = vip_memory(space);
    }
    std::vector<Pixel> in;
    if (!load_surface(bus, from, in))
        return "a source that is not all memory";

    // The source's pixels are converted, not what is left of the target around them.
    if (kind_of(from.format) != kind_of(to.format)) {
        Matrix k;
        if (const char* why = matrix(from.format >= kFirstYCbCr && kind_of(to.format) == PixelKind::Plain, k))
            return why;
        if (!k.nothing)
            for (Pixel& p : in) {
                const std::int32_t v[3] = {p.c[0] - k.less[0], p.c[1] - k.less[1], p.c[2] - k.less[2]};
                for (unsigned i = 0; i < 3; i++)
                    p.c[i] = static_cast<std::uint16_t>(
                        std::clamp(((k.m[3 * i] * v[0] + k.m[3 * i + 1] * v[1] + k.m[3 * i + 2] * v[2]) >> 9) + k.add[i], k.low[i], k.high[i]));
            }
    }

    const std::uint32_t top = at(b + 0x60), bottom = at(b + 0x64), left = at(b + 0x68), right = at(b + 0x6C);
    if (top + bottom >= from.height || left + right >= from.width)
        return "a source with nothing left of it";
    const std::int64_t across = from.width - left - right, down = from.height - top - bottom;
    const std::int64_t step_x = at(b + 0xC0), step_y = at(b + 0xC4), to_x = at(b + 0xC8), to_y = at(b + 0xCC);
    if (!step_x || !step_y || at(b + 0xD0) || at(b + 0xD4))
        return "a scale of 0, or an offset of the samples";
    const bool smooth = (at(kFilter) & 1) && (step_x != 0x10000 || step_y != 0x10000);

    Pixel background{};
    for (unsigned i = 0; i < 3; i++)
        background.c[i] = static_cast<std::uint16_t>(at(kBackground + 4 * i) & 0x3FF);
    background.alpha = 255;
    out.assign(std::size_t{to.width} * to.height, background);
    for (std::int64_t y = 0; y < to.height - to_y && y * step_y >> 16 < down; y++)
        for (std::int64_t x = 0; x < to.width - to_x && x * step_x >> 16 < across; x++) {
            Pixel& p = out[static_cast<std::size_t>((y + to_y) * to.width + x + to_x)];
            if (!smooth) {
                p = in[static_cast<std::size_t>(((y * step_y >> 16) + top) * from.width + (x * step_x >> 16) + left)];
                continue;
            }
            // Between the middles of the four around it.
            const std::int64_t sx = std::clamp<std::int64_t>(x * step_x + (step_x - 0x10000) / 2, 0, (across - 1) << 16);
            const std::int64_t sy = std::clamp<std::int64_t>(y * step_y + (step_y - 0x10000) / 2, 0, (down - 1) << 16);
            const std::int64_t x0 = sx >> 16, y0 = sy >> 16, x1 = std::min(x0 + 1, across - 1), y1 = std::min(y0 + 1, down - 1);
            const std::int64_t fx = sx >> 8 & 0xFF, fy = sy >> 8 & 0xFF;
            const auto near = [&](std::int64_t px, std::int64_t py) -> const Pixel& {
                return in[static_cast<std::size_t>((py + top) * from.width + px + left)];
            };
            const Pixel &a = near(x0, y0), &c = near(x1, y0), &d = near(x0, y1), &e = near(x1, y1);
            const auto mix = [&](std::uint16_t va, std::uint16_t vc, std::uint16_t vd, std::uint16_t ve) {
                return static_cast<std::uint16_t>(((va * (256 - fx) + vc * fx) * (256 - fy) + (vd * (256 - fx) + ve * fx) * fy + 0x8000) >> 16);
            };
            for (unsigned i = 0; i < 3; i++)
                p.c[i] = mix(a.c[i], c.c[i], d.c[i], e.c[i]);
            p.alpha = mix(a.alpha, c.alpha, d.alpha, e.alpha);
        }

    return nullptr;
}

bool IftuEngine::words(Bus& bus, unsigned bank, std::vector<std::uint32_t>& out) const {
    const Addr b = bank_at(bank);
    const Surface from = source(bank), to = target(bank);
    const bool red_low = from.format == 0x10 || from.format == 0x2000;
    if ((!red_low && from.format != 0x20 && from.format != 0x1000) || kind_of(to.format) == PixelKind::Unknown ||
        from.width != to.width || from.height != to.height || !to.width || !to.height || to.width > 4096 || to.height > 4096 ||
        at(b + 0xC0) != 0x10000 || at(b + 0xC4) != 0x10000)
        return false;
    for (const Addr other : {0x60, 0x64, 0x68, 0x6C, 0xC8, 0xCC, 0xD0, 0xD4})
        if (at(b + other))
            return false;
    if (Matrix k; kind_of(from.format) != kind_of(to.format) && (matrix(false, k) || !k.nothing))
        return false;
    const std::size_t width = to.width;
    out.resize(width * to.height);
    for (unsigned y = 0; y < to.height; y++)
        if (!bus.read_block(from.at[0] + static_cast<Addr>(y * (4 * width + from.padding)),
                            {reinterpret_cast<std::uint8_t*>(out.data() + y * width), 4 * width}))
            return false;
    if (!red_low)
        for (std::uint32_t& w : out)
            w = (w & 0xFF00FF00) | (w & 0xFF) << 16 | (w >> 16 & 0xFF);
    return true;
}

IftuHead::IftuHead(unsigned head, Bus& bus, Diagnostics& diag) : name_("iftu " + std::to_string(head)), bus_(bus), diag_(diag) {}

void IftuHead::reset() {
    for (unsigned p = 0; p < 2; p++) {
        planes_[p].engine.clear();
        planes_[p].bank = 0;
        planes_[p].status = 0;
        line(p);
    }
    control_.fill(0);
}

void IftuHead::line(unsigned plane) {
    Plane& p = planes_[plane];
    const bool level = (p.status & p.engine.at(kEnable)) != 0;
    if (level != std::exchange(p.level, level) && on_interrupt)
        on_interrupt(plane, level);
}

void IftuHead::stop(unsigned plane, const char* why) {
    const Surface s = planes_[plane].engine.source(planes_[plane].bank);
    char text[160];
    std::snprintf(text, sizeof text, "%s: plane %c, format 0x%x, %u by %u at 0x%08x: %s", name(), "AB"[plane],
                  static_cast<unsigned>(s.format), s.width, s.height, static_cast<unsigned>(s.at[0]), why);
    diag_.stop("unknown picture", text);
}

void IftuHead::fetch() {
    if (!(control_[0] & 1))
        return;
    for (unsigned p = 0; p < 2; p++) {
        planes_[p].bank = control_[kSelect[p] / 4] & 1;
        planes_[p].status |= kFrame;
        line(p);
    }
}

bool IftuHead::picture(Picture& out) {
    if (!(control_[0] & 1))
        return false;
    std::vector<Pixel> shown, above;
    const auto plane = [&](unsigned p, std::vector<Pixel>& pixels) {
        const char* why = planes_[p].engine.convert(bus_, planes_[p].bank, pixels, vip_memory);
        if (why)
            stop(p, why);
        return !why;
    };
    const IftuEngine &a = planes_[0].engine, &b = planes_[1].engine;
    const bool b_shows = b.shows(planes_[1].bank);
    const Surface screen = a.target(planes_[0].bank);
    // Plane B over A (docs/STANDINS.md, 99). Its alpha is each pixel's own, or the
    // register's; it has yet to multiply B's colours, or has already.
    const bool blend = control_[1] & 1;
    const std::uint32_t way = control_[kBlend / 4], own = b.at(kOwnAlpha) & 1, all = b.at(kAlpha) & 0xFF;
    const auto over = [&](std::uint32_t above, std::uint32_t under, std::uint32_t alpha) {
        const std::uint32_t share = way == kOverMultiplied ? 255 : alpha;
        return std::min(1023u, (above * share + under * (255 - alpha) + 127) / 255);
    };

    const bool a_shows = a.shows(planes_[0].bank);
    if (!a_shows)
        out.pixels.assign(std::size_t{screen.width} * screen.height, 0);
    if ((!a_shows || a.words(bus_, planes_[0].bank, out.pixels)) && !out.pixels.empty() &&
        (!b_shows || ((!blend || way == kOver || way == kOverMultiplied) && b.words(bus_, planes_[1].bank, above_) && above_.size() == out.pixels.size()))) {
        out.width = screen.width;
        out.height = screen.height;
        const auto wide = [](std::uint32_t w, unsigned k) { return (w >> 8 * k & 0xFF) << 2 | (w >> 8 * k & 0xFF) >> 6; };
        for (std::size_t i = 0; i < out.pixels.size(); i++) {
            std::uint32_t& p = out.pixels[i];
            if (b_shows) {
                const std::uint32_t w = above_[i], alpha = !blend ? 255 : own ? w >> 24 : all;
                if (alpha == 255)
                    p = w;
                else if (alpha != 0 || (way == kOverMultiplied && (w & 0xFFFFFF)))
                    p = over(wide(w, 0), wide(p, 0), alpha) >> 2 | over(wide(w, 1), wide(p, 1), alpha) >> 2 << 8 |
                        over(wide(w, 2), wide(p, 2), alpha) >> 2 << 16;
            }
            p |= 0xFF000000;
        }
        return true;
    }

    if (a_shows) {
        if (!plane(0, shown))
            return false;
    } else {
        shown.assign(std::size_t{screen.width} * screen.height, Pixel{});
    }
    if (b_shows) {
        if (!plane(1, above))
            return false;
        if (above.size() != shown.size())
            return stop(1, "planes of two sizes"), false;
        if (blend && way != kOver && way != kOverMultiplied)
            return stop(1, "a way of blending that is not modelled"), false;
        for (std::size_t i = 0; i < shown.size(); i++) {
            const unsigned alpha = !blend ? 255 : own ? above[i].alpha : all;
            for (unsigned k = 0; k < 3; k++)
                shown[i].c[k] = static_cast<std::uint16_t>(over(above[i].c[k], shown[i].c[k], alpha));
        }
    }
    out.width = screen.width;
    out.height = screen.height;
    out.pixels.resize(shown.size());
    for (std::size_t i = 0; i < shown.size(); i++)
        out.pixels[i] = shown[i].c[0] >> 2 | std::uint32_t{shown[i].c[1]} >> 2 << 8 | std::uint32_t{shown[i].c[2]} >> 2 << 16 | 0xFF000000;
    return !shown.empty();
}

std::uint32_t IftuHead::read(Addr offset, unsigned size) {
    if (size == 4 && offset < 0x2000) {
        const Plane& p = planes_[offset >> 12];
        const Addr o = offset & 0xFFF;
        if (o == kState)
            return p.bank << 1 | (scanning && scanning() ? 0x101 : 0);
        if (o == kStatus)
            return p.status;
        if (IftuEngine::has(o))
            return p.engine.at(o);
    } else if (size == 4 && offset < 0x2024 && !(offset & 3) && (offset & 0xFF) != 0x08 && (offset & 0xFF) != 0x0C) {
        return control_[(offset & 0xFF) / 4];
    }
    throw UnmappedOffset(name(), offset);
}

void IftuHead::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && offset < 0x2000) {
        Plane& p = planes_[offset >> 12];
        const Addr o = offset & 0xFFF;
        if (o == kStatus)
            p.status = 0;  // whatever is written: the driver writes 0
        else if (IftuEngine::has(o))
            p.engine.at(o) = value;
        else
            throw UnmappedOffset(name(), offset);
        return line(offset >> 12);
    }
    if (size != 4 || offset >= 0x2024 || (offset & 3) || (offset & 0xFF) == 0x08 || (offset & 0xFF) == 0x0C)
        throw UnmappedOffset(name(), offset);
    control_[(offset & 0xFF) / 4] = value;
}

void IftuConverter::reset() {
    engine_.clear();
    status_ = 0;
    line();
}

void IftuConverter::line() {
    const bool level = (status_ & engine_.at(kEnable)) != 0;
    if (level != std::exchange(level_, level) && on_interrupt)
        on_interrupt(level);
}

std::uint32_t IftuConverter::read(Addr offset, unsigned size) {
    if (size == 4 && offset == kStart)
        return 0;  // done as it is started
    if (size == 4 && offset == kStatus)
        return status_;
    if (size != 4 || !IftuEngine::has(offset) || offset >= 0x300)
        throw UnmappedOffset(name(), offset);
    return engine_.at(offset);
}

void IftuConverter::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && offset == kStart) {
        if (value == 0)
            return;
        std::vector<Pixel> pixels;
        const char* why = value != 1 || engine_.at(kField) ? "a mode for fields" : engine_.convert(bus_, 0, pixels, vip_memory);
        if (!why) {
            for (Pixel& p : pixels)
                p.alpha = static_cast<std::uint16_t>(engine_.at(kAlpha) & 0xFF);
            if (!store_surface(bus_, engine_.target(0), pixels))
                why = "a target that is not all memory";
        }
        if (why) {
            const Surface s = engine_.source(0), t = engine_.target(0);
            char text[200];
            std::snprintf(text, sizeof text, "iftu 2: format 0x%x, %u by %u at 0x%08x to format 0x%x, %u by %u at 0x%08x: %s",
                          static_cast<unsigned>(s.format), s.width, s.height, static_cast<unsigned>(s.at[0]),
                          static_cast<unsigned>(t.format), t.width, t.height, static_cast<unsigned>(t.at[0]), why);
            return diag_.stop("unknown picture", text);
        }
        status_ |= kFrame;
        return line();
    }
    if (size == 4 && offset == kStatus)
        status_ = 0;
    else if (size == 4 && IftuEngine::has(offset) && offset < 0x300)
        engine_.at(offset) = value;
    else
        throw UnmappedOffset(name(), offset);
    line();
}

}  // namespace vitaemu
