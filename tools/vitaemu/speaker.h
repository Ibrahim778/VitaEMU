// The computer's own speaker. On Windows each sound is kept until it is over, and then played, as the machine may be
// slower than a console and its sound come in too slowly to be heard as it is made. A Mac plays it as it comes.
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
