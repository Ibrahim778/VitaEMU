#include "hw/gpu/programs.h"
#include "core/ram_gate.h"

#include <algorithm>
#include <cstring>

#include "hw/gpu/lanes.h"

namespace vitaemu {

namespace {
// Stops at the first page that differs: what comes after the end of a shorter program may be no memory.
bool same(GpuView& memory, std::uint32_t at, const std::vector<std::uint32_t>& words) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(words.data());
    for (std::size_t done = 0, size = words.size() * 4; done < size;) {
        const std::uint32_t here = at + static_cast<std::uint32_t>(done);
        const std::uint32_t inside = here % GpuView::kPage;
        const std::size_t length = std::min<std::size_t>(size - done, GpuView::kPage - inside);
        if (std::memcmp(ram_gate::readable(memory.page(here) + inside, length), bytes + done, length) != 0)
            return false;
        done += length;
    }
    return true;
}
}  // namespace

ProgramCache::Known ProgramCache::get(GpuView& memory, const CodeBases& bases, std::uint32_t program, bool secondary) {
    const std::uint32_t start = usse_address(bases, program);
    const std::uint32_t base = bases[program & 15];
    // Only the distances between its parts count for what a program does, not where it is.
    const auto found = std::ranges::find_if(read_, [&](const Read& r) {
        return r.secondary == secondary && r.eights == eights() &&
               (r.code.size() == 1 || start - base == r.start - r.base) &&
               std::ranges::all_of(
                   r.code, [&](const UsseCode& code) { return same(memory, code.at - r.start + start, code.words); });
    });
    if (found != read_.end()) {
        read_.splice(read_.begin(), read_, found);
        found->unused = 0;
        return found->known;
    }
    Read read{{}, secondary, eights(), start, base, {}};
    read.known.program = std::make_shared<const UsseProgram>(read_usse(memory, bases, program, secondary, &read.code));
    read.known.number = ++numbers_;
    return read_.emplace_front(std::move(read)).known;
}

ProgramCache::Known ProgramCache::settled(const Known& program, const UsseMachine::Uniforms& uniforms,
                                          UsseMachine& machine) {
    words_.assign(uniforms.begin(), uniforms.end());
    words_.push_back(static_cast<std::uint32_t>(program.number));
    words_.push_back(static_cast<std::uint32_t>(program.number >> 32));
    bool made = false;
    Known& known = settled_.of(words_, made);
    if (made) {
        auto settled = std::make_shared<UsseProgram>(*program.program);
        machine.settle(*settled, uniforms);
        known = {std::move(settled), ++numbers_};
    }
    return known;
}

void ProgramCache::next_scene() {
    constexpr unsigned kScenes = 120;
    settled_.next();
    for (Read& r : read_)
        r.unused++;
    std::erase_if(read_, [](const Read& r) { return r.unused > kScenes; });
}

void ProgramCache::clear() {
    read_.clear();
    settled_.clear();
}

}  // namespace vitaemu
