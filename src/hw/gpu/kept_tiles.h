// Tiles of pictures that were drawn before, each with all that its colours came of. A program
// that waits for a finger draws the same picture sixty times a second: what follows from the
// same words is the same colours, and is copied instead of drawn. docs/hardware/gpu.md.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace vitaemu {

std::uint64_t hash_of(std::span<const std::uint32_t> words);  // only good for a first look

// Something for each different run of words. What has not been asked for in a long time goes.
template <typename Value>
class ByWords {
public:
    // The value of these words. It is a new one if made is set, and stays where it is until next().
    Value& of(std::span<const std::uint32_t> words, bool& made) {
        const std::uint64_t hash = hash_of(words);
        for (auto [it, end] = known_.equal_range(hash); it != end; ++it) {
            if (Known& known = it->second;
                std::equal(known.words.begin(), known.words.end(), words.begin(), words.end())) {
                known.asked = now_;
                made = false;
                return known.value;
            }
        }
        made = true;
        return known_.emplace(hash, Known{{words.begin(), words.end()}, now_, Value{}})->second.value;
    }
    void next() {  // one more picture
        constexpr std::uint64_t kEach = 16;
        constexpr std::uint64_t kLong = 64;
        if (++now_ % kEach == 0)
            std::erase_if(known_, [&](const auto& known) { return known.second.asked + kLong < now_; });
    }
    std::uint64_t now() const { return now_; }
    void clear() { known_.clear(); }

private:
    struct Known {
        std::vector<std::uint32_t> words;
        std::uint64_t asked = 0;
        Value value;
    };
    std::unordered_multimap<std::uint64_t, Known> known_;
    std::uint64_t now_ = 0;
};

// What is kept of one place on the screen. Different threads may have different ones.
class KeptTiles {
public:
    // The colours that came of the same words before, or nullptr. now grows from picture to picture.
    const std::uint32_t* find(std::span<const std::uint32_t> from, std::uint64_t now) {
        return find(hash_of(from), from, now);
    }
    const std::uint32_t* find(std::uint64_t hash, std::span<const std::uint32_t> from, std::uint64_t now);
    // After find() has found nothing: whether it saw the words before, so that they are worth
    // keeping, and then what came of them.
    bool wanted() const { return wanted_ != nullptr; }
    // How many more words of memory that has taken.
    std::size_t keep(std::span<const std::uint32_t> from, std::span<const std::uint32_t> colours);

private:
    struct Tile {
        std::uint64_t hash = 0, used = 0;
        std::vector<std::uint32_t> from, colours;  // both empty: only seen
    };
    static constexpr unsigned kMost = 8;  // a frame has a few pictures, one over the other
    std::vector<Tile> tiles_;
    Tile* wanted_ = nullptr;
};

}  // namespace vitaemu
