// A window with the panel's picture in it, on a thread of its own.
#pragma once

#include <functional>
#include <memory>

#include "hw/board/controls.h"
#include "hw/display/picture.h"

class Window {
public:
    struct State;
    Window();   // throws std::runtime_error if there cannot be one
    ~Window();  // closes it
    void show(const vitaemu::Picture& picture);
    vitaemu::Controls controls() const;  // what the keys and the mouse hold now
    bool wants_more() const;  // open, and the last picture has been up for half of 1/60 of a second
    bool closed() const;      // by the user

private:
    std::unique_ptr<State> state_;
};

// For a program that opens a Window: does its work and gives what that gives. Where the system
// wants windows on the program's first thread (macOS), the work is done on another one meanwhile.
int run_beside_window(const std::function<int()>& work);
