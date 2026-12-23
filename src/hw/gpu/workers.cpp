#include "hw/gpu/workers.h"

namespace vitaemu {

Workers::Workers(unsigned count) {
    for (unsigned n = 1; n < count; n++)
        threads_.emplace_back([this, n] { work(n); });
}

Workers::~Workers() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    start_.notify_all();
    for (std::thread& t : threads_)
        t.join();
}

void Workers::take(unsigned worker, std::unique_lock<std::mutex>& lock) {
    busy_++;
    while (next_ < jobs_) {
        const std::size_t n = next_++;
        lock.unlock();
        std::exception_ptr failure;
        try {
            (*job_)(worker, n);
        } catch (...) {
            failure = std::current_exception();
        }
        lock.lock();
        if (failure && (!failure_ || n < failed_)) {
            failure_ = failure;
            failed_ = n;
        }
    }
    if (--busy_ == 0)
        finished_.notify_all();
}

void Workers::work(unsigned worker) {
    std::unique_lock lock(mutex_);
    while (true) {
        start_.wait(lock, [&] { return stop_ || next_ < jobs_; });
        if (stop_)
            return;
        take(worker, lock);
    }
}

void Workers::run(std::size_t jobs, const std::function<void(unsigned, std::size_t)>& job) {
    std::unique_lock lock(mutex_);
    job_ = &job;
    next_ = 0;
    jobs_ = jobs;
    failure_ = nullptr;
    if (jobs > 1 && !threads_.empty())
        start_.notify_all();
    take(0, lock);
    finished_.wait(lock, [&] { return busy_ == 0; });
    jobs_ = next_ = 0;
    job_ = nullptr;
    if (failure_)
        std::rethrow_exception(std::exchange(failure_, nullptr));
}

}  // namespace vitaemu
