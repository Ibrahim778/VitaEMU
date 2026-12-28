// The computer's own speaker. The machine is slower than a console, so its sound comes in too
// slowly to be heard as it is made: each sound is kept until it is over, and then played.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

class Speaker {
public:
    Speaker();  // with no speaker in the computer, it is silent
    ~Speaker();
    Speaker(const Speaker&) = delete;
    Speaker& operator=(const Speaker&) = delete;
    Speaker(Speaker&&) = delete;
    Speaker& operator=(Speaker&&) = delete;
    void play(const std::vector<std::int16_t>& samples);  // the track, silence included

private:
    struct State;
    std::unique_ptr<State> state_;
};
