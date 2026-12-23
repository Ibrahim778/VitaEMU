// Memory from the host, in pages it hands over when they are first touched. Not
// std::vector or calloc: MSVC's debug heap writes all of what it gives, and an emulated
// console has a gigabyte of which the loaders touch a few megabytes.
#include <cstdlib>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "core/bus.h"

namespace vitaemu {

Ram::Ram(std::size_t size) : data_(nullptr), size_(size) {
    if (size == 0)
        throw std::logic_error("Ram: no size");
#ifdef _WIN32
    data_ = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    data_ = static_cast<std::uint8_t*>(std::calloc(size, 1));
#endif
    if (!data_) {
        const std::size_t mib = (size >> 20) + ((size & 0xFFFFF) != 0);
        throw std::runtime_error("cannot get " + std::to_string(mib) + " MiB of memory for the emulated console");
    }
}

Ram::~Ram() {
#ifdef _WIN32
    VirtualFree(data_, 0, MEM_RELEASE);
#else
    std::free(data_);
#endif
}

}  // namespace vitaemu
