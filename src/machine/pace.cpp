#include "machine/pace.h"

namespace vitaemu {

Pace::Time Pace::wait(Picoseconds machine, Time host) {
    const Time shows{static_cast<Time::rep>(machine / 1000)};
    if (!start_)
        start_ = host - shows;
    const Time ahead = *start_ + shows - host;
    if (ahead >= Time::zero() && ahead <= kLongest)
        return ahead;
    if (ahead > kLongest) {
        start_ = host - shows;
    } else if (ahead < -kSlack) {
        start_ = host - shows - kSlack;
    }
    return Time::zero();
}

}  // namespace vitaemu
