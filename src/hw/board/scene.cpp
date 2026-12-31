#include "hw/board/scene.h"

#include <algorithm>
#include <numbers>

// No multiply and add in one: not every compiler rounds that the same.
#ifdef _MSC_VER
#pragma fp_contract(off)
#else
#pragma STDC FP_CONTRACT OFF
#endif

namespace vitaemu {

namespace {
// Side `s`: the axis s / 2, towards its positive end if s is even; across and along are the
// two axes after it.
Vec3 on_side(unsigned s, double across, double along) {
    double v[3];
    v[s / 2] = s % 2 ? -1 : 1;
    v[(s / 2 + 1) % 3] = across;
    v[(s / 2 + 2) % 3] = along;
    return {v[0], v[1], v[2]};
}

constexpr double magnitude(double v) { return v < 0 ? -v : v; }
}  // namespace

Scene::Scene(unsigned size, const Paint& paint)
    : size_(size), row_(size + 2), sides_(std::size_t{6} * row_ * row_ * 3) {
    std::uint8_t* to = sides_.data();
    const auto place = [&](unsigned i, unsigned part) { return (i - 0.75 + part * 0.5) * 2 / size_ - 1; };
    for (unsigned s = 0; s < 6; s++) {
        for (unsigned j = 0; j < row_; j++) {
            for (unsigned i = 0; i < row_; i++) {
                Colour sum{0.5, 0.5, 0.5};
                for (unsigned part = 0; part < 4; part++) {  // four a point, so that edges are soft
                    const Colour c = paint(on_side(s, place(i, part % 2), place(j, part / 2)));
                    for (unsigned k = 0; k < 3; k++)
                        sum[k] += c[k] / 4;
                }
                for (unsigned k = 0; k < 3; k++)
                    *to++ = static_cast<std::uint8_t>(std::clamp(sum[k], 0.0, 255.0));
            }
        }
    }
}

std::array<int, 3> Scene::at(const Vec3& direction) const {
    const double v[3] = {direction.x, direction.y, direction.z};
    unsigned axis = 0;
    for (unsigned n = 1; n < 3; n++) {
        if (magnitude(v[n]) > magnitude(v[axis]))
            axis = n;
    }
    const double scale = size_ / (2 * magnitude(v[axis]));
    const double middle = (size_ + 1) / 2.0;
    const int across = static_cast<int>((v[(axis + 1) % 3] * scale + middle) * 256);
    const int along = static_cast<int>((v[(axis + 2) % 3] * scale + middle) * 256);
    const int x = across % 256;
    const int y = along % 256;
    const std::uint8_t* p =
        sides_.data() + ((std::size_t{2 * axis + (v[axis] < 0)} * row_ + along / 256) * row_ + across / 256) * 3;
    const std::uint8_t* q = p + std::size_t{row_} * 3;
    std::array<int, 3> out{};
    for (unsigned k = 0; k < 3; k++)
        out[k] = ((p[k] * (256 - x) + p[k + 3] * x) * (256 - y) + (q[k] * (256 - x) + q[k + 3] * x) * y) / 256;
    return out;
}

namespace {
using Colour = Scene::Colour;

// Metres from the eye to the walls, the floor and the ceiling.
constexpr double kEast = 2.4, kWest = 2.9, kNorth = 2.6, kSouth = 2.2, kFloor = 1.3, kCeiling = 1.3;

long whole(double v) {
    const long n = static_cast<long>(v);
    return v < static_cast<double>(n) ? n - 1 : n;
}

// The same number from 0 to 1 for the same three, and nothing to do with its neighbours'.
double chance(long a, long b, unsigned which) {
    std::uint32_t h = static_cast<std::uint32_t>(a) * 0x9E37'79B1u ^ static_cast<std::uint32_t>(b) * 0x85EB'CA77u ^
                      which * 0xC2B2'AE3Du;
    h = (h ^ h >> 15) * 0x2C1B'3C6Du;
    h = (h ^ h >> 12) * 0x297A'2D39u;
    return (h ^ h >> 15) / 4294967296.0;
}

// Between the numbers of the four corners round it.
double cloud(double x, double y, unsigned which) {
    const long i = whole(x);
    const long j = whole(y);
    double u = x - static_cast<double>(i);
    double v = y - static_cast<double>(j);
    u = u * u * (3 - 2 * u);
    v = v * v * (3 - 2 * v);
    return (chance(i, j, which) * (1 - u) + chance(i + 1, j, which) * u) * (1 - v) +
           (chance(i, j + 1, which) * (1 - u) + chance(i + 1, j + 1, which) * u) * v;
}

Colour times(const Colour& c, double by) { return {c[0] * by, c[1] * by, c[2] * by}; }
Colour any_colour(long a, long b, unsigned which) {
    return {40 + 200 * chance(a, b, which), 40 + 200 * chance(a, b, which + 1), 40 + 200 * chance(a, b, which + 2)};
}

struct Box {
    double left, bottom, right, top;
    bool holds(double x, double y) const { return x >= left && x < right && y >= bottom && y < top; }
    bool edge(double x, double y, double by) const {
        return holds(x, y) && !Box{left + by, bottom + by, right - by, top - by}.holds(x, y);
    }
};

// A picture in a frame: patches of colour, and a disc on them.
bool picture(const Box& box, double x, double y, unsigned which, Colour& out) {
    if (!box.holds(x, y))
        return false;
    if (box.edge(x, y, 0.04)) {
        out = {90, 60, 30};
    } else if (box.edge(x, y, 0.08)) {
        out = {235, 230, 220};
    } else {
        const double mx = (box.left + box.right) / 2 + 0.1;
        const double my = (box.bottom + box.top) / 2;
        const double dx = x - mx;
        const double dy = y - my;
        out = any_colour(whole((x - box.left) / 0.13), whole((y - box.bottom) / 0.11), which);
        if (dx * dx + dy * dy < 0.012)
            out = {250, 220, 60};
    }
    return true;
}

// Books on boards 0.32 apart, each with a colour, a height and a stripe of its own.
bool shelf(const Box& box, double x, double y, unsigned which, Colour& out) {
    if (!box.holds(x, y))
        return false;
    const long board = whole((y - box.bottom) / 0.32);
    const double over = y - box.bottom - static_cast<double>(board) * 0.32;
    if (box.edge(x, y, 0.03) || over < 0.03) {
        out = {120, 80, 45};
        return true;
    }
    const double at = (x - box.left) / 0.045;
    const long book = whole(at);
    const double height = 0.18 + 0.1 * chance(book, board, which + 7);
    if (over > height) {
        out = {45, 32, 22};
        return true;
    }
    // Some beside each other are of one set
    out = any_colour(whole(at / 5 + chance(board, 0, which + 9)), board, which);
    out = times(out, 0.7 + 0.4 * chance(book, board, which + 6));
    const double stripe = 0.06 + 0.1 * chance(book, board, which + 8);
    if (over > stripe && over < stripe + 0.025)
        out = {240, 230, 190};
    if (at - static_cast<double>(book) < 0.12)
        out = times(out, 0.4);
    return true;
}

// Plaster with stains of every size, the large ones the strongest, as in most of what there is
// to see: programs that follow a picture go by these. Nothing in it repeats.
Colour plaster(double x, double y, const Colour& paint, unsigned which) {
    double light = 0.45;
    double size = 1.1;
    double much = 0.55;
    for (unsigned n = 0; n < 6; n++, size *= 2.1, much *= 0.55)
        light += much * cloud(x * size, y * size, which + n);
    Colour c = times(paint, light);
    // Leaves strewn on it, one in each square of 0.45, of any size and place
    const long i = whole(x / 0.45);
    const long j = whole(y / 0.45);
    const double r = 0.02 + 0.07 * chance(i, j, which + 10);
    const double fx = x - (static_cast<double>(i) + 0.2 + 0.6 * chance(i, j, which + 11)) * 0.45;
    const double fy = y - (static_cast<double>(j) + 0.2 + 0.6 * chance(i, j, which + 12)) * 0.45;
    const double lean = 1.4 * chance(i, j, which + 13) - 0.7;
    if (fx * fx * 3 + (fy - lean * fx) * (fy - lean * fx) < r * r)
        c = times(any_colour(i, j, which + 14), 0.75);
    if (y < -kFloor + 0.12)
        c = times({225, 220, 210}, light);
    return c;
}

// The walls, seen from inside: x to the right, y up, both from the point ahead.
Colour north_wall(double x, double y) {
    Colour c{};
    const Box window{-1.3, -0.35, 0.5, 0.95};
    if (window.holds(x, y)) {
        const bool bar = magnitude(x + 0.4) < 0.025 || magnitude(y - 0.4) < 0.02;
        if (window.edge(x, y, 0.06) || bar)
            return {240, 238, 230};
        const long house = whole(x / 0.17);
        const double roof = -0.2 + 0.55 * chance(house, 0, 90);
        if (y < roof) {
            const long floor = whole(y / 0.07);
            const bool lit = x / 0.17 - static_cast<double>(house) > 0.3 &&
                             y / 0.07 - static_cast<double>(floor) > 0.4 && chance(whole(x / 0.057), floor, 91) > 0.4;
            return lit ? Colour{250, 225, 140} : times(any_colour(house, 1, 92), 0.6);
        }
        const double white = cloud(x * 3, y * 6, 93);
        return {120 + 110 * white, 170 + 70 * white, 235};
    }
    if (picture({0.95, -0.1, 1.75, 0.6}, x, y, 100, c) || shelf({-2.7, -kFloor, -1.6, 0.7}, x, y, 110, c))
        return c;
    return plaster(x, y, {205, 190, 150}, 10);
}

Colour east_wall(double x, double y) {
    Colour c{};
    if (shelf({-1.9, -kFloor, 0.1, 0.95}, x, y, 130, c) || picture({0.6, 0.0, 1.2, 0.85}, x, y, 140, c) ||
        picture({1.45, -0.35, 2.1, 0.2}, x, y, 150, c))
        return c;
    return plaster(x, y, {150, 185, 170}, 20);
}

Colour south_wall(double x, double y) {
    Colour c{};
    const Box door{0.3, -kFloor, 1.2, 0.8};
    if (door.holds(x, y)) {
        const double kx = x - 1.1;
        const double ky = y + 0.25;
        if (kx * kx + ky * ky < 0.0012)
            return {230, 200, 90};
        const Box panels[] = {{0.42, -1.15, 0.72, -0.35},
                              {0.78, -1.15, 1.05, -0.35},
                              {0.42, -0.15, 0.72, 0.65},
                              {0.78, -0.15, 1.05, 0.65}};
        double by = 0.8 + 0.2 * cloud(x * 30, y * 2, 161);
        for (const Box& panel : panels) {
            if (panel.edge(x, y, 0.025)) {
                by *= 0.5;
            } else if (panel.holds(x, y)) {
                by *= 1.12;
            }
        }
        return times({165, 105, 60}, door.edge(x, y, 0.03) ? 0.5 : by);
    }
    if (picture({-1.7, -0.3, -0.7, 0.55}, x, y, 170, c) || picture({-0.45, 0.05, 0.0, 0.7}, x, y, 180, c) ||
        picture({1.5, -0.2, 2.2, 0.6}, x, y, 190, c))
        return c;
    return plaster(x, y, {200, 160, 150}, 30);
}

Colour west_wall(double x, double y) {
    Colour c{};
    // A clock at five to three
    const double dx = x - 0.2;
    const double dy = y - 0.65;
    const double r = dx * dx + dy * dy;
    if (r < 0.0625) {
        if (r > 0.052)
            return {40, 40, 45};
        const bool hour = magnitude(dy) < 0.012 && dx > 0 && dx < 0.13;
        const bool minute = magnitude(dx + dy * 0.5) < 0.01 && dy > 0 && dy < 0.17;
        const bool dot = r > 0.034 && r < 0.044 &&
                         (magnitude(dx) < 0.015 || magnitude(dy) < 0.015 ||
                          magnitude(magnitude(dx) - magnitude(dy) * std::numbers::egamma) < 0.013 ||
                          magnitude(magnitude(dy) - magnitude(dx) * std::numbers::egamma) < 0.013);
        return hour || minute || dot ? Colour{20, 20, 20} : Colour{245, 245, 240};
    }
    if (picture({-1.8, -0.4, -0.5, 0.6}, x, y, 200, c) || shelf({0.8, -kFloor, 2.0, 0.35}, x, y, 210, c) ||
        picture({-0.25, -0.5, 0.55, 0.1}, x, y, 220, c))
        return c;
    return plaster(x, y, {165, 170, 205}, 40);
}

Colour ground(double x, double y) {               // x east, y north
    if (Box{-1.6, -1.1, 1.1, 1.3}.holds(x, y)) {  // a carpet
        const long i = whole(x / 0.22);
        const long j = whole(y / 0.22);
        if (Box{-1.6, -1.1, 1.1, 1.3}.edge(x, y, 0.08))
            return {120, 30, 35};
        return times(any_colour(i, j, 50), (i + j) % 2 ? 0.9 : 0.6);
    }
    const long plank = whole(y / 0.12);
    const double along = x / 0.9 + chance(plank, 0, 60);
    const long piece = whole(along);
    const double gap =
        (y / 0.12 - static_cast<double>(plank) < 0.06) || along - static_cast<double>(piece) < 0.008 ? 0.45 : 1;
    return times({185, 135, 85}, gap * (0.6 + 0.35 * chance(plank, piece, 61) + 0.15 * cloud(x * 4, y * 40, 62)));
}

Colour above(double x, double y) {
    const double dx = x + 0.3;
    const double dy = y - 0.4;
    const double r = dx * dx + dy * dy;
    if (r < 0.09)
        return r < 0.075 ? Colour{255, 250, 225} : Colour{150, 140, 110};
    const long beam = whole((y + 0.15) / 0.8);
    if ((y + 0.15) / 0.8 - static_cast<double>(beam) < 0.2)
        return times({140, 95, 60}, 0.65 + 0.4 * cloud(x * 5, y * 45 + static_cast<double>(beam) * 7, 71));
    return times({225, 222, 212}, 0.7 + 0.3 * cloud(x * 6, y * 6, 72));
}
}  // namespace

Colour room_colour(const Vec3& d) {
    // How often the direction fits in before each pair of sides: the most is what is hit.
    const double x = d.x > 0 ? d.x / kEast : -d.x / kWest;
    const double y = d.y > 0 ? d.y / kNorth : -d.y / kSouth;
    const double z = d.z > 0 ? d.z / kCeiling : -d.z / kFloor;
    if (z >= x && z >= y)
        return d.z > 0 ? above(d.x / z, d.y / z) : ground(d.x / z, d.y / z);
    if (y >= x)
        return d.y > 0 ? north_wall(d.x / y, d.z / y) : south_wall(-d.x / y, d.z / y);
    return d.x > 0 ? east_wall(-d.y / x, d.z / x) : west_wall(d.y / x, d.z / x);
}

std::shared_ptr<const Scene> make_room() { return std::make_shared<Scene>(1024, room_colour); }

}  // namespace vitaemu
