// A host thread that does one job after the other, in the order they came. It begins with the
// first one. A job may wait for what a job of another lane makes, as long as none of them waits
// for the other in turn. It may not throw.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace vitaemu {

class Lane {
public:
    Lane() = default;
    Lane(const Lane&) = delete;
    Lane& operator=(const Lane&) = delete;
    Lane(Lane&&) = delete;
    Lane& operator=(Lane&&) = delete;
    ~Lane();  // does all that was posted

    void post(std::function<void()> job);
    void finish();  // returns when nothing is left to do

private:
    void work();

    std::mutex mutex_;
    std::condition_variable more_, idle_;
    std::deque<std::function<void()>> jobs_;  // the first one is being done
    bool over_ = false;
    std::thread thread_;
};

}  // namespace vitaemu
