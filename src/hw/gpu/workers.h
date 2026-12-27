// Host threads that share a list of jobs which do not depend on each other: what comes out
// is the same however many there are.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace vitaemu {

class Workers {
public:
    explicit Workers(unsigned count);  // 1: only the thread that calls run()
    ~Workers();
    Workers(const Workers&) = delete;
    Workers& operator=(const Workers&) = delete;
    Workers(Workers&&) = delete;
    Workers& operator=(Workers&&) = delete;
    unsigned count() const { return static_cast<unsigned>(threads_.size()) + 1; }
    // Calls job(worker, n) for every n below jobs and returns when all are done; throws what
    // the first of them that failed threw.
    void run(std::size_t jobs, const std::function<void(unsigned worker, std::size_t n)>& job);

private:
    void work(unsigned worker);
    void take(unsigned worker, std::unique_lock<std::mutex>& lock);

    std::mutex mutex_;
    std::condition_variable start_, finished_;
    const std::function<void(unsigned, std::size_t)>* job_ = nullptr;
    // Each thread takes the next job without the lock; the lock is for beginning and ending.
    std::atomic<std::size_t> next_{0};
    std::size_t jobs_ = 0, busy_ = 0;
    std::exception_ptr failure_;
    std::size_t failed_ = 0;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

}  // namespace vitaemu
