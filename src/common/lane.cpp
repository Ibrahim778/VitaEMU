#include "common/lane.h"

#include <utility>

namespace vitaemu {

Lane::~Lane() {
    {
        const std::lock_guard lock(mutex_);
        over_ = true;
    }
    more_.notify_one();
    if (thread_.joinable())
        thread_.join();
}

void Lane::post(std::function<void()> job) {
    {
        const std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    more_.notify_one();
    if (!thread_.joinable())
        thread_ = std::thread([this] { work(); });
}

void Lane::finish() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return jobs_.empty(); });
}

void Lane::work() noexcept {
    std::unique_lock lock(mutex_);
    for (;;) {
        more_.wait(lock, [this] { return over_ || !jobs_.empty(); });
        if (jobs_.empty())
            return;
        const std::function<void()>& job = jobs_.front();  // it stays where it is while others come
        lock.unlock();
        job();
        lock.lock();
        jobs_.pop_front();
        if (jobs_.empty())
            idle_.notify_all();
    }
}

}  // namespace vitaemu
