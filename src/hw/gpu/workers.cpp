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
    busy_++;  // until it is less again, nobody changes the jobs
    const auto& job = *job_;
    const std::size_t jobs = jobs_;
    lock.unlock();
    std::exception_ptr failure;
    std::size_t failed = 0;
    for (std::size_t n; (n = next_.fetch_add(1, std::memory_order_relaxed)) < jobs;) {
        try {
            job(worker, n);
        } catch (...) {
            if (!failure) {  // its later ones have higher numbers
                failure = std::current_exception();
                failed = n;
            }
        }
    }
    lock.lock();
    if (failure && (!failure_ || failed < failed_)) {
        failure_ = failure;
        failed_ = failed;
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
    if (jobs > threads_.size()) {
        start_.notify_all();
    } else {
        for (std::size_t n = 1; n < jobs; n++)
            start_.notify_one();
    }
    take(0, lock);
    finished_.wait(lock, [&] { return busy_ == 0; });
    jobs_ = next_ = 0;
    job_ = nullptr;
    if (failure_)
        std::rethrow_exception(std::exchange(failure_, nullptr));
}

}  // namespace vitaemu
