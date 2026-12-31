// What is round the console, for its cameras to see: drawn once onto the six sides of a cube
// and looked up from there. It is far away: only the direction counts, not where the console
// is. No host mathematics: a run repeats on every compiler. docs/hardware/camera.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "hw/motion/motion_pose.h"

namespace vitaemu {

class Scene {
public:
    using Colour = std::array<double, 3>;                        // red, green, blue, 0 to 255
    using Paint = std::function<Colour(const Vec3& direction)>;  // of any length; x east, y north, z up

    Scene(unsigned size, const Paint& paint);  // `size`: points along an edge of the cube
    // Red, green and blue in 256ths, from the four points round it.
    std::array<int, 3> at(const Vec3& direction) const;

private:
    unsigned size_, row_;  // a side has one point more at each end, so that there are no seams
    std::vector<std::uint8_t> sides_;
};

// A furnished room of 5.3 by 4.8 by 2.6 metres, with something different in every direction.
Scene::Colour room_colour(const Vec3& direction);
std::shared_ptr<const Scene> make_room();

}  // namespace vitaemu
