// Which places of a program have been translated: a map of all, and a small table before it that
// translated code looks into by itself.
#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "cpu/jit/x64_emitter.h"

namespace vitaemu {

// A place's name is a number of up to 32 bits: an address, and whatever else its translation
// depends on. `Drop`: how many of the lowest bits are the same in all names.
template <unsigned Drop>
class Places {
public:
    static constexpr std::uint32_t kNowhere = 0xFFFFFFFF, kNever = 0xFFFFFFFF;
    struct Place {
        std::uint32_t name = kNowhere;
        std::uint32_t seen = 0;  // how often it was reached; kNever: not to be translated
        const std::uint8_t* code = nullptr;
    };

    Place& find(std::uint32_t name) {
        Place& place = table_[index(name)];
        if (place.name != name) {
            const auto it = codes_.find(name);
            place = {name, 0, nullptr};
            if (it != codes_.end()) {
                place.code = it->second;
                place.seen = it->second ? 0 : kNever;
            }
        }
        return place;
    }
    void set(std::uint32_t name, const std::uint8_t* code) {  // nullptr: not to be translated
        codes_[name] = code;
        table_[index(name)] = {name, code ? 0 : kNever, code};
    }
    void drop(std::uint32_t name) {  // as if nobody had been there
        codes_.erase(name);
        table_[index(name)] = {name, 0, nullptr};
    }
    bool translated(std::uint32_t name) const {
        const auto it = codes_.find(name);
        return it != codes_.end() && it->second;
    }
    void forget() {
        std::fill(table_.begin(), table_.end(), Place{});
        codes_.clear();
    }
    // Goes on at the place whose name is in eax, or behind this, with eax as it is. Changes ecx and edx.
    void write_jump(x64::Emitter& e) const {
        using x64::Alu, x64::If, x64::Mem, x64::Shift;
        using x64::rax, x64::rcx, x64::rdx;
        static_assert(sizeof(Place) == 16);
        x64::Emitter::Label unknown;
        e.mov(rcx, rax);
        e.shift(Shift::Shr, rcx, kBits - 1);
        e.mov(rdx, rax);
        e.shift(Shift::Shr, rdx, Drop);
        e.alu(Alu::Xor, rcx, rdx);
        e.alu(Alu::And, rcx, kPlaces - 1);
        e.shift(Shift::Shl, rcx, 4);
        e.address(rdx, table_.data());
        e.alu64(Alu::Add, rdx, rcx);
        e.alu(Alu::Cmp, rax, Mem{rdx, 0});
        e.jump(If::NotEqual, unknown);
        e.load64(rdx, Mem{rdx, 8});
        e.test64(rdx, rdx);
        e.jump(If::Equal, unknown);
        e.jump(rdx);
        e.bind(unknown);
    }

private:
    static constexpr unsigned kBits = 12, kPlaces = 1u << kBits;
    static std::uint32_t index(std::uint32_t name) { return (name >> (kBits - 1) ^ name >> Drop) & (kPlaces - 1); }

    std::vector<Place> table_ = std::vector<Place>(kPlaces);  // stays where it is: translated code knows its address
    std::unordered_map<std::uint32_t, const std::uint8_t*> codes_;
};

}  // namespace vitaemu
