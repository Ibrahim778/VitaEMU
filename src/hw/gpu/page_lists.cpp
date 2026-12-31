#include "hw/gpu/page_lists.h"

#include <algorithm>
#include <utility>

namespace vitaemu {

void PageLists::reset() { *this = {}; }

void PageLists::split(bool apart) {
    if (apart && !apart_)
        lists_[Picture] = lists_[Geometry];
    apart_ = apart;
}

void PageLists::store(unsigned scene, const Place& where) {
    if (held(scene)) {
        kept_[where] = held_[scene & 1];
    } else {
        kept_.erase(where);
    }
}

void PageLists::fetch(unsigned scene, const Place& where) {
    clear(scene);
    if (const auto found = kept_.find(where); found != kept_.end()) {
        held_[scene & 1] = std::move(found->second);
        kept_.erase(found);
    }
}

bool PageLists::take(unsigned scene, GpuMemory& memory, std::uint32_t table, std::uint32_t most) {
    List& list = lists_[Geometry];
    if (list.taken >= most || list.first == list.last)
        return false;
    held_[scene & 1].push_back(static_cast<std::uint16_t>(list.first));
    list.first = memory.word(table + 4 * list.first) & 0xFFFF;
    list.taken++;
    return true;
}

void PageLists::give_back(unsigned scene, Side to, GpuMemory& memory, std::uint32_t table) {
    List& list = lists_[apart_ ? to : Geometry];
    for (const std::uint32_t page : held_[scene & 1]) {
        memory.set_word(table + 4 * list.last, page | list.before << 16);
        list.before = std::exchange(list.last, page);
    }
    list.taken -= std::min(list.taken, static_cast<std::uint32_t>(held(scene)));
    clear(scene);
}

}  // namespace vitaemu
