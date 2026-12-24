// Programs that were decoded before, found again by their words: drivers copy them to a new
// place for every picture. And what UsseMachine::settle made of them for the same uniforms.
#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <vector>

#include "hw/gpu/kept_tiles.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

class ProgramCache {
public:
    // A program, and a number that no other program has
    struct Known {
        std::shared_ptr<const UsseProgram> program;
        std::uint64_t number = 0;
    };
    // Throws what read_usse throws.
    Known get(GpuView& memory, const CodeBases& bases, std::uint32_t program, bool secondary);
    // The number is that of the program with these uniforms. machine is one to do it on.
    Known settled(const Known& program, const UsseMachine::Uniforms& uniforms, UsseMachine& machine);
    void next_scene();
    void clear();

private:
    struct Read {
        Known known;
        bool secondary, eights;
        std::uint32_t start, base;   // where it was, and what its other phases are counted from
        std::vector<UsseCode> code;  // all that was read of it, in that order
        unsigned unused = 0;         // for so many scenes
    };
    std::list<Read> read_;  // the last one that was asked for comes first
    ByWords<Known> settled_;
    std::uint64_t numbers_ = 0;
    std::vector<std::uint32_t> words_;  // for the time of a call
};

}  // namespace vitaemu
