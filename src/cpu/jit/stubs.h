// The parts of a translation that are written behind its main path, as they are seldom needed.
#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <utility>

namespace vitaemu {

class Stubs {
public:
    void add(std::function<void()> stub) { stubs_.push_back(std::move(stub)); }
    std::size_t size() const { return stubs_.size(); }
    void shrink(std::size_t size) { stubs_.resize(size); }  // forgets those that came last
    void clear() { stubs_.clear(); }
    // Writes all in the order in which they came. One may add others: they are written as well.
    void write() {
        while (!stubs_.empty()) {
            const std::function<void()> stub = std::move(stubs_.front());
            stubs_.pop_front();
            stub();
        }
    }

private:
    std::deque<std::function<void()>> stubs_;
};

}  // namespace vitaemu
