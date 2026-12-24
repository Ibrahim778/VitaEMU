#include "core/scheduler.h"

namespace vitaemu {

std::uint64_t Scheduler::schedule(Picoseconds delay, std::function<void()> fn) {
    const std::uint64_t id = next_id_++;
    events_.emplace(std::make_pair(now_ + delay, id), std::move(fn));
    look();
    return id;
}

void Scheduler::cancel(std::uint64_t id) {
    for (auto it = events_.begin(); it != events_.end(); ++it)
        if (it->first.second == id) {
            events_.erase(it);
            look();
            return;
        }
}

void Scheduler::look() { next_ = events_.empty() ? UINT64_MAX : events_.begin()->first.first; }

void Scheduler::fire(Picoseconds end) {
    while (!events_.empty() && events_.begin()->first.first <= end) {
        auto node = events_.extract(events_.begin());
        look();
        now_ = node.key().first;  // an event sees the time it was due at
        node.mapped()();
    }
    now_ = end;
}

}  // namespace vitaemu
