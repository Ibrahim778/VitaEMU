#include "core/scheduler.h"

namespace vitaemu {

std::uint64_t Scheduler::schedule(Picoseconds delay, std::function<void()> fn) {
    const std::uint64_t id = next_id_++;
    events_.emplace(std::make_pair(now_ + delay, id), std::move(fn));
    return id;
}

void Scheduler::cancel(std::uint64_t id) {
    for (auto it = events_.begin(); it != events_.end(); ++it)
        if (it->first.second == id) {
            events_.erase(it);
            return;
        }
}

Picoseconds Scheduler::until_next_event() const {
    if (events_.empty())
        return UINT64_MAX;
    const Picoseconds at = events_.begin()->first.first;
    return at > now_ ? at - now_ : 0;
}

void Scheduler::advance(Picoseconds dt) {
    const Picoseconds end = now_ + dt;
    while (!events_.empty() && events_.begin()->first.first <= end) {
        auto node = events_.extract(events_.begin());
        now_ = node.key().first;  // an event sees the time it was due at
        node.mapped()();
    }
    now_ = end;
}

}  // namespace vitaemu
