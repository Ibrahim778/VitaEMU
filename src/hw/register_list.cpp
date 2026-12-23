#include "hw/register_list.h"

#include <utility>

namespace vitaemu {

RegisterList::RegisterList(const char* name, std::map<Addr, Kind> registers)
    : name_(name), registers_(std::move(registers)) {}

RegisterList::Kind RegisterList::kind(Addr offset, unsigned size) const {
    const auto it = registers_.find(offset);
    if (size != 4 || it == registers_.end())
        throw UnmappedOffset(name_, offset);
    return it->second;
}

std::uint32_t RegisterList::read(Addr offset, unsigned size) {
    if (kind(offset, size) == Kind::WriteOnly)
        throw UnmappedOffset(name_, offset);
    return peek(offset);
}

void RegisterList::write(Addr offset, unsigned size, std::uint32_t value) {
    kind(offset, size);
    values_[offset] = value;
}

void RegisterList::reset() { values_.clear(); }

std::uint32_t RegisterList::peek(Addr offset) const {
    const auto it = values_.find(offset);
    return it == values_.end() ? 0 : it->second;
}

}  // namespace vitaemu
