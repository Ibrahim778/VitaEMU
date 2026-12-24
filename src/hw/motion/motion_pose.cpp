#include "hw/motion/motion_pose.h"

namespace vitaemu {

void MotionPose::set(const Controls::Motion& target) { target_ = target; }
void MotionPose::advance(Picoseconds) {}
Vec3 MotionPose::gravity() const { return {0, 0, -1}; }
Vec3 MotionPose::rate() const { return {}; }
Vec3 MotionPose::field() const { return {}; }

}  // namespace vitaemu
