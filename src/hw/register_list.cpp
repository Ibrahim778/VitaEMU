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
    switch (kind(offset, size)) {
    case Kind::WriteOnly: throw UnmappedOffset(name_, offset);
    case Kind::ReadZero:
    case Kind::Starts: return 0;
    case Kind::Refresh: return peek(offset) & 0x10 ? 0x30 : 0;
    default: return peek(offset);
    }
}

void RegisterList::write(Addr offset, unsigned size, std::uint32_t value) {
    if (kind(offset, size) == Kind::ReadZero)
        throw UnmappedOffset(name_, offset);
    if (before_write)
        before_write();
    values_[offset] = value;
}

void RegisterList::reset() { values_.clear(); }

std::uint32_t RegisterList::peek(Addr offset) const {
    const auto it = values_.find(offset);
    return it == values_.end() ? 0 : it->second;
}

}  // namespace vitaemu
