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
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <format>
#endif

#include "core/bus.h"
#include "core/ram_gate.h"

namespace vitaemu {

namespace {

// One section of memory that is seen twice: the first view is Ram::bytes(), whose pages are
// taken away while they are closed; the second is for the thread that they are closed for.
struct Gated {
    std::uint8_t *outside, *inside;
    std::size_t size;
    std::vector<std::uint16_t> closed;       // how many times, by page
    std::vector<std::uint16_t> changing;     // and of these, how many times because all of it may change
    std::vector<ram_gate::Part> parts;       // those of which a part may
    std::vector<std::uint32_t> host_closed;  // how many times any of its pages were, by page of the host
    std::size_t pages = 0;                   // of the host that are closed
    std::size_t place(const void* p) const {
        return static_cast<std::size_t>(static_cast<const std::uint8_t*>(p) - outside);
    }
    std::uint16_t& closed_at(const void* p) { return closed[place(p) / ram_gate::kPage]; }
    std::uint16_t& changing_at(const void* p) { return changing[place(p) / ram_gate::kPage]; }
    std::uint32_t& host_closed_at(const void* p) { return host_closed[place(p) / ram_gate::host_page()]; }
};

struct Gates {
    std::mutex mutex;
    std::condition_variable opened;
    std::vector<Gated> all;
    bool handled = false;  // on_fault is there

    Gated* of(const void* p) {
        const auto* at = static_cast<const std::uint8_t*>(p);
        for (Gated& g : all) {
            if (at >= g.outside && at < g.outside + g.size)
                return &g;
        }
        return nullptr;
    }
};
Gates& gates() {
    static Gates g;
    return g;
}

// Waits until what was touched is open. false: no page of ours.
bool wait_for(const void* at) {
    Gates& all = gates();
    std::unique_lock lock(all.mutex);
    if (!all.of(at))
        return false;
    all.opened.wait(lock, [&] {
        Gated* g = all.of(at);
        return !g || !g->host_closed_at(at);
    });
    return true;
}

#ifdef _WIN32
LONG CALLBACK on_fault(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& e = *info->ExceptionRecord;
    if (e.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e.NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto* at = reinterpret_cast<const void*>(  // NOLINT(performance-no-int-to-ptr): the system gives a number
        e.ExceptionInformation[1]);
    return wait_for(at) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

bool allow(std::uint8_t* first, std::size_t bytes, bool open) {
    DWORD before;
    return VirtualProtect(first, bytes, open ? PAGE_READWRITE : PAGE_NOACCESS, &before) != 0;
}

bool handle_faults() { return AddVectoredExceptionHandler(1, on_fault) != nullptr; }

bool map_twice(std::size_t size, std::uint8_t*& outside, std::uint8_t*& inside) {
    HANDLE section =
        CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT,
                           static_cast<DWORD>(std::uint64_t{size} >> 32), static_cast<DWORD>(size), nullptr);
    if (!section)
        return false;
    outside = static_cast<std::uint8_t*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size));
    inside = outside ? static_cast<std::uint8_t*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size)) : nullptr;
    CloseHandle(section);  // the views keep it
    if (outside && !inside)
        UnmapViewOfFile(outside);
    return inside != nullptr;
}

void unmap(const Gated& g) {
    UnmapViewOfFile(g.inside);
    UnmapViewOfFile(g.outside);
}
#else
struct sigaction before_segv, before_bus;  // macOS has the second for a page that is closed, Linux the first

// Runs on the thread that touched the page, which holds none of our locks: nothing here touches a page that can be
// closed.
void on_fault(int signal, siginfo_t* info, void*) {
    const int error = errno;
    if (!wait_for(info->si_addr))
        sigaction(signal, signal == SIGBUS ? &before_bus : &before_segv, nullptr);  // whose it is: it comes again
    errno = error;
}

bool allow(std::uint8_t* first, std::size_t bytes, bool open) {
    return mprotect(first, bytes, open ? PROT_READ | PROT_WRITE : PROT_NONE) == 0;
}

bool handle_faults() {
    struct sigaction ours{};
    ours.sa_sigaction = on_fault;
    ours.sa_flags = SA_SIGINFO;
    sigemptyset(&ours.sa_mask);
    return sigaction(SIGSEGV, &ours, &before_segv) == 0 && sigaction(SIGBUS, &ours, &before_bus) == 0;
}

bool map_twice(std::size_t size, std::uint8_t*& outside, std::uint8_t*& inside) {
    static std::atomic<unsigned> count = 0;
    const std::string name = std::format("/vitaemu.{}.{}", getpid(), count++);
    const int file = shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (file < 0)
        return false;
    shm_unlink(name.c_str());  // it goes with the last view
    void *first = MAP_FAILED, *second = MAP_FAILED;
    if (ftruncate(file, static_cast<off_t>(size)) == 0) {
        first = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
        second = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    }
    close(file);
    if (first != MAP_FAILED && second != MAP_FAILED) {
        outside = static_cast<std::uint8_t*>(first);
        inside = static_cast<std::uint8_t*>(second);
        return true;
    }
    for (void* one : {first, second})
        if (one != MAP_FAILED)
            munmap(one, size);
    return false;
}

void unmap(const Gated& g) {
    munmap(g.inside, g.size);
    munmap(g.outside, g.size);
}
#endif

// Counts each page, and opens or closes those of the host for which that is the last or the first time, runs of them
// that lie together at once.
void protect(std::span<std::uint8_t* const> pages, bool open, ram_gate::Changes changes) {
    Gates& all = gates();
    const std::size_t whole = ram_gate::host_page();
    std::uint8_t* first = nullptr;
    std::size_t bytes = 0;
    const auto flush = [&] {
        if (bytes && !allow(first, bytes, open))
            throw std::runtime_error("the host does not protect a page of the emulated memory");
        bytes = 0;
    };
    Gated* g = nullptr;
    for (std::uint8_t* page : pages) {
        if (!g || page < g->outside || page >= g->outside + g->size)
            g = all.of(page);
        if (!g)
            throw std::logic_error("a gate for a page that has none");
        // readable() looks at both without the lock
        const auto count = [&](auto& times) {
            return std::atomic_ref(times).fetch_add(
                static_cast<std::remove_reference_t<decltype(times)>>(open ? -1 : 1), std::memory_order_acq_rel);
        };
        if (changes == ram_gate::Changes::All)
            count(g->changing_at(page));
        count(g->closed_at(page));
        if (count(g->host_closed_at(page)) != (open ? 1u : 0u))
            continue;
        g->pages += open ? -1 : 1;
        page = g->outside + g->place(page) / whole * whole;
        if (page != first + bytes || !bytes) {
            flush();
            first = page;
        }
        bytes += whole;
    }
    flush();
}

}  // namespace

std::size_t ram_gate::host_page() {
#ifdef _WIN32
    return kPage;
#else
    static const std::size_t size = std::max(kPage, static_cast<std::size_t>(sysconf(_SC_PAGESIZE)));
    return size;
#endif
}

std::uint8_t* ram_gate::inside(std::uint8_t* p) {
    const std::lock_guard lock(gates().mutex);
    const Gated* g = gates().of(p);
    return g ? g->inside + (p - g->outside) : nullptr;
}

std::uint8_t* ram_gate::readable(std::uint8_t* p, std::size_t size) {
    std::uint8_t* const now = steady(p, size);
    return now ? now : p;
}

std::uint8_t* ram_gate::steady(std::uint8_t* p, std::size_t size) {
    // Without the lock, for every word that the GPU reads comes through here. Only this thread closes pages and makes
    // or ends a Ram, and it waits for those that help it. Another may open the page meanwhile: then either name will
    // do, and if the host does not have it open yet, on_fault waits for that.
    Gated* const g = gates().of(p);
    if (!g || !std::atomic_ref(g->host_closed_at(p)).load(std::memory_order_acquire))
        return p;
    if (std::atomic_ref(g->changing_at(p)).load(std::memory_order_acquire))
        return nullptr;
    if (std::atomic_ref(g->closed_at(p)).load(std::memory_order_acquire)) {
        const std::size_t from = g->place(p) % kPage;
        const std::uint8_t* const page = p - from;
        const std::lock_guard lock(gates().mutex);
        for (const Part& part : g->parts) {
            if (part.page == page && from < part.to && part.from < from + size)
                return nullptr;
        }
    }
    return g->inside + (p - g->outside);
}

void ram_gate::close(std::span<std::uint8_t* const> pages, Changes changes) {
    const std::lock_guard lock(gates().mutex);
    protect(pages, false, changes);
}

void ram_gate::open(std::span<std::uint8_t* const> pages, Changes changes) {
    {
        const std::lock_guard lock(gates().mutex);
        protect(pages, true, changes);
    }
    gates().opened.notify_all();
}

void ram_gate::close(std::span<const Part> parts) {
    const std::lock_guard lock(gates().mutex);
    for (const Part& part : parts) {
        protect({&part.page, 1}, false, Changes::None);  // which has found out that there is a gate
        gates().of(part.page)->parts.push_back(part);
    }
}

void ram_gate::open(std::span<const Part> parts) {
    {
        const std::lock_guard lock(gates().mutex);
        for (const Part& part : parts) {
            std::vector<Part>& all = gates().of(part.page)->parts;
            all.erase(std::ranges::find(all, part));
            protect({&part.page, 1}, true, Changes::None);
        }
    }
    gates().opened.notify_all();
}

std::vector<bool> ram_gate::closed(std::span<std::uint8_t* const> pages) {
    std::vector<bool> out;
    out.reserve(pages.size());
    Gates& all = gates();
    const std::lock_guard lock(all.mutex);
    Gated* g = nullptr;
    for (const std::uint8_t* page : pages) {
        if (!g || page < g->outside || page >= g->outside + g->size)
            g = all.of(page);
        out.push_back(g && g->closed_at(page));
    }
    return out;
}

Ram::Ram(std::size_t size, Kind kind) : size_(size) {
    if (size == 0)
        throw std::logic_error("Ram: no size");
    if (kind == Kind::Gated) {
        std::uint8_t* outside = nullptr;
        std::uint8_t* inside = nullptr;
        Gates& all = gates();
        const std::lock_guard lock(all.mutex);
        all.handled = all.handled || handle_faults();
        if (all.handled && map_twice(size, outside, inside)) {
            data_ = outside;
            const auto count = [&](std::size_t page) { return (size + page - 1) / page; };
            all.all.push_back({outside,
                               inside,
                               size,
                               std::vector<std::uint16_t>(count(ram_gate::kPage)),
                               std::vector<std::uint16_t>(count(ram_gate::kPage)),
                               {},
                               std::vector<std::uint32_t>(count(ram_gate::host_page()))});
            gated_ = true;
        }
    } else {
#ifdef _WIN32
        data_ = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
        data_ = static_cast<std::uint8_t*>(std::calloc(size, 1));
#endif
    }
    if (!data_) {
        const std::size_t mib = (size >> 20) + ((size & 0xFFFFF) != 0);
        throw std::runtime_error("cannot get " + std::to_string(mib) + " MiB of memory for the emulated console");
    }
}

Ram::~Ram() {
    if (gated_) {
        Gates& all = gates();
        std::unique_lock lock(all.mutex);
        const auto mine = [&] {
            return std::ranges::find_if(all.all, [&](const Gated& g) { return g.outside == data_; });
        };
        all.opened.wait(lock, [&] { return mine()->pages == 0; });
        unmap(*mine());
        all.all.erase(mine());
        return;
    }
#ifdef _WIN32
    VirtualFree(data_, 0, MEM_RELEASE);
#else
    std::free(data_);
#endif
}

}  // namespace vitaemu
