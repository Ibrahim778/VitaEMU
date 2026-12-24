// Memory from the host, in pages it hands over when they are first touched. Not
// std::vector or calloc: MSVC's debug heap writes all of what it gives, and an emulated
// console has a gigabyte of which the loaders touch a few megabytes.
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "core/bus.h"
#include "core/ram_gate.h"

namespace vitaemu {

#ifdef _WIN32
namespace {

// One section of memory that is seen twice: the first view is Ram::bytes(), whose pages are
// taken away while they are closed; the second is for the thread that they are closed for.
struct Gated {
    std::uint8_t *outside, *inside;
    std::size_t size;
    std::vector<std::uint16_t> closed;  // how many times, by page
    std::size_t pages = 0;              // that are closed
};

struct Gates {
    std::mutex mutex;
    std::condition_variable opened;
    std::vector<Gated> all;
    void* handler = nullptr;

    Gated* of(const void* p) {
        const auto* at = static_cast<const std::uint8_t*>(p);
        for (Gated& g : all)
            if (at >= g.outside && at < g.outside + g.size)
                return &g;
        return nullptr;
    }
};
Gates& gates() {
    static Gates g;
    return g;
}

LONG CALLBACK on_fault(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& e = *info->ExceptionRecord;
    if (e.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e.NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    const void* at = reinterpret_cast<const void*>(e.ExceptionInformation[1]);
    Gates& all = gates();
    std::unique_lock lock(all.mutex);
    if (!all.of(at))
        return EXCEPTION_CONTINUE_SEARCH;
    all.opened.wait(lock, [&] {
        const Gated* g = all.of(at);
        return !g || !g->closed[static_cast<std::size_t>(static_cast<const std::uint8_t*>(at) - g->outside) / ram_gate::kPage];
    });
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Calls work(first, bytes) for each run of pages that lie together and that change(count) says are to change.
template <typename Change>
void protect(std::span<std::uint8_t* const> pages, DWORD to, Change&& change) {
    Gates& all = gates();
    std::uint8_t* first = nullptr;
    std::size_t bytes = 0;
    const auto flush = [&] {
        DWORD before;
        if (bytes && !VirtualProtect(first, bytes, to, &before))
            throw std::runtime_error("the host does not protect a page of the emulated memory");
        bytes = 0;
    };
    Gated* g = nullptr;
    for (std::uint8_t* page : pages) {
        if (!g || page < g->outside || page >= g->outside + g->size)
            g = all.of(page);
        if (!g)
            throw std::logic_error("a gate for a page that has none");
        if (!change(*g, g->closed[static_cast<std::size_t>(page - g->outside) / ram_gate::kPage]))
            continue;
        if (page != first + bytes || !bytes) {
            flush();
            first = page;
        }
        bytes += ram_gate::kPage;
    }
    flush();
}

}  // namespace

std::uint8_t* ram_gate::inside(std::uint8_t* p) {
    const std::lock_guard lock(gates().mutex);
    const Gated* g = gates().of(p);
    return g ? g->inside + (p - g->outside) : nullptr;
}

void ram_gate::close(std::span<std::uint8_t* const> pages) {
    const std::lock_guard lock(gates().mutex);
    protect(pages, PAGE_NOACCESS, [](Gated& g, std::uint16_t& closed) { return closed++ == 0 && ++g.pages; });
}

void ram_gate::open(std::span<std::uint8_t* const> pages) {
    {
        const std::lock_guard lock(gates().mutex);
        protect(pages, PAGE_READWRITE, [](Gated& g, std::uint16_t& closed) { return --closed == 0 && (g.pages--, true); });
    }
    gates().opened.notify_all();
}

std::vector<bool> ram_gate::closed(std::span<std::uint8_t* const> pages) {
    std::vector<bool> out;
    out.reserve(pages.size());
    Gates& all = gates();
    const std::lock_guard lock(all.mutex);
    const Gated* g = nullptr;
    for (const std::uint8_t* page : pages) {
        if (!g || page < g->outside || page >= g->outside + g->size)
            g = all.of(page);
        out.push_back(g && g->closed[static_cast<std::size_t>(page - g->outside) / ram_gate::kPage]);
    }
    return out;
}
#else
std::uint8_t* ram_gate::inside(std::uint8_t*) { return nullptr; }
std::vector<bool> ram_gate::closed(std::span<std::uint8_t* const> pages) { return std::vector<bool>(pages.size()); }
void ram_gate::close(std::span<std::uint8_t* const>) {}
void ram_gate::open(std::span<std::uint8_t* const>) {}
#endif

Ram::Ram(std::size_t size, [[maybe_unused]] Kind kind) : data_(nullptr), size_(size) {
    if (size == 0)
        throw std::logic_error("Ram: no size");
#ifdef _WIN32
    if (kind == Kind::Gated) {
        const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT, static_cast<DWORD>(std::uint64_t{size} >> 32),
                                                  static_cast<DWORD>(size), nullptr);
        if (section) {
            data_ = static_cast<std::uint8_t*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size));
            auto* inside = data_ ? static_cast<std::uint8_t*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size)) : nullptr;
            CloseHandle(section);  // the views keep it
            if (inside) {
                Gates& all = gates();
                const std::lock_guard lock(all.mutex);
                if (!all.handler)
                    all.handler = AddVectoredExceptionHandler(1, on_fault);
                all.all.push_back({data_, inside, size, std::vector<std::uint16_t>((size + ram_gate::kPage - 1) / ram_gate::kPage)});
                gated_ = true;
            } else if (data_) {
                UnmapViewOfFile(std::exchange(data_, nullptr));
            }
        }
    } else {
        data_ = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    }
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
    if (gated_) {
        Gates& all = gates();
        std::unique_lock lock(all.mutex);
        const auto mine = [&] { return std::find_if(all.all.begin(), all.all.end(), [&](const Gated& g) { return g.outside == data_; }); };
        all.opened.wait(lock, [&] { return mine()->pages == 0; });
        UnmapViewOfFile(mine()->inside);
        UnmapViewOfFile(data_);
        all.all.erase(mine());
        return;
    }
    VirtualFree(data_, 0, MEM_RELEASE);
#else
    std::free(data_);
#endif
}

}  // namespace vitaemu
