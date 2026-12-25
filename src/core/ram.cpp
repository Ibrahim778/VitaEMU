// Memory from the host, in pages it hands over when they are first touched. Not
// std::vector or calloc: MSVC's debug heap writes all of what it gives, and an emulated
// console has a gigabyte of which the loaders touch a few megabytes.
#include <algorithm>
#include <atomic>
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
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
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
    std::vector<std::uint16_t> closed;  // how many times, by what the host takes away at once
    std::size_t pages = 0;              // of those, that are closed
};

std::size_t host_grain() {
#ifdef VITAEMU_GATE_GRAIN  // to try larger pages than this host's
    return VITAEMU_GATE_GRAIN;
#elif defined(_WIN32)
    return ram_gate::kPage;
#else
    return std::max(ram_gate::kPage, static_cast<std::size_t>(sysconf(_SC_PAGESIZE)));
#endif
}

struct Gates {
    std::mutex mutex;
    std::condition_variable opened;
    std::vector<Gated> all;
    bool handled = false;  // on_fault is there
    const std::size_t grain = host_grain();

    Gated* of(const void* p) {
        const auto* at = static_cast<const std::uint8_t*>(p);
        for (Gated& g : all)
            if (at >= g.outside && at < g.outside + g.size)
                return &g;
        return nullptr;
    }
    std::uint16_t& closed(Gated& g, const void* p) { return g.closed[static_cast<std::size_t>(static_cast<const std::uint8_t*>(p) - g.outside) / grain]; }
    // For a thread that has touched this byte in vain: false if no gate was the reason, else true
    // once the byte is there again. Nothing in the emulator touches a gated page from outside
    // while it holds this mutex, or one that whoever is to open the page waits for.
    bool wait(const void* at) {
        std::unique_lock lock(mutex);
        if (!of(at))
            return false;
        opened.wait(lock, [&] {
            Gated* g = of(at);
            return !g || !closed(*g, at);
        });
        return true;
    }
};
Gates& gates() {
    static Gates g;
    return g;
}

#ifdef _WIN32
LONG CALLBACK on_fault(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& e = *info->ExceptionRecord;
    if (e.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e.NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    return gates().wait(reinterpret_cast<const void*>(e.ExceptionInformation[1])) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

void handle_faults() { AddVectoredExceptionHandler(1, on_fault); }

bool allow(std::uint8_t* first, std::size_t bytes, bool access) {
    DWORD before;
    return VirtualProtect(first, bytes, access ? PAGE_READWRITE : PAGE_NOACCESS, &before);
}

// The two views of a new section, or nothing.
std::pair<std::uint8_t*, std::uint8_t*> two_views(std::size_t size) {
    const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT, static_cast<DWORD>(std::uint64_t{size} >> 32),
                                              static_cast<DWORD>(size), nullptr);
    if (!section)
        return {};
    auto* const outside = static_cast<std::uint8_t*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size));
    auto* const inside = outside ? static_cast<std::uint8_t*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size)) : nullptr;
    CloseHandle(section);  // the views keep it
    if (inside)
        return {outside, inside};
    if (outside)
        UnmapViewOfFile(outside);
    return {};
}

void drop_view(std::uint8_t* view, std::size_t) { UnmapViewOfFile(view); }
#else
// Linux says SIGSEGV for a page that is taken away, macOS SIGBUS.
struct sigaction before_segv, before_bus;

// The signal comes from the very instruction that touched the page, which runs again after this
// returns. It interrupts nothing else, so that it may wait here like any other code.
void on_fault(int number, siginfo_t* info, void* context) {
    const int error = errno;
    const bool ours = gates().wait(info->si_addr);
    errno = error;
    if (ours)
        return;
    const struct sigaction& before = number == SIGSEGV ? before_segv : before_bus;
    if (before.sa_flags & SA_SIGINFO)
        before.sa_sigaction(number, info, context);
    else if (before.sa_handler == SIG_DFL || before.sa_handler == SIG_IGN)
        signal(number, SIG_DFL);  // the instruction runs again and ends the program
    else
        before.sa_handler(number);
}

void handle_faults() {
    struct sigaction action {};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, &before_segv);
    sigaction(SIGBUS, &action, &before_bus);
}

bool allow(std::uint8_t* first, std::size_t bytes, bool access) { return mprotect(first, bytes, access ? PROT_READ | PROT_WRITE : PROT_NONE) == 0; }

std::pair<std::uint8_t*, std::uint8_t*> two_views(std::size_t size) {
#ifdef __linux__
    const int section = memfd_create("vitaemu", MFD_CLOEXEC);
#else
    static std::atomic<unsigned> number{0};
    const std::string name = "/vitaemu-" + std::to_string(getpid()) + "-" + std::to_string(number++);  // at most 31 characters
    const int section = shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
    if (section >= 0)
        shm_unlink(name.c_str());  // only the views keep it
#endif
    if (section < 0)
        return {};
    void *outside = MAP_FAILED, *inside = MAP_FAILED;
    if (ftruncate(section, static_cast<off_t>(size)) == 0) {
        outside = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, section, 0);
        inside = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, section, 0);
    }
    close(section);
    if (outside != MAP_FAILED && inside != MAP_FAILED)
        return {static_cast<std::uint8_t*>(outside), static_cast<std::uint8_t*>(inside)};
    for (void* view : {outside, inside})
        if (view != MAP_FAILED)
            munmap(view, size);
    return {};
}

void drop_view(std::uint8_t* view, std::size_t size) { munmap(view, size); }
#endif

// Calls change(gated, count) for each page's place, once for each page that is given, and protects
// the runs of those that it says are to change.
template <typename Change>
void protect(std::span<std::uint8_t* const> pages, bool access, Change&& change) {
    Gates& all = gates();
    std::uint8_t* first = nullptr;
    std::size_t bytes = 0;
    const auto flush = [&] {
        if (bytes && !allow(first, bytes, access))
            throw std::runtime_error("the host does not protect a page of the emulated memory");
        bytes = 0;
    };
    Gated* g = nullptr;
    for (std::uint8_t* page : pages) {
        if (!g || page < g->outside || page >= g->outside + g->size)
            g = all.of(page);
        if (!g)
            throw std::logic_error("a gate for a page that has none");
        if (!change(*g, all.closed(*g, page)))
            continue;
        page = g->outside + static_cast<std::size_t>(page - g->outside) / all.grain * all.grain;
        if (page != first + bytes || !bytes) {
            flush();
            first = page;
        }
        bytes += all.grain;
    }
    flush();
}

}  // namespace

std::size_t ram_gate::grain() { return gates().grain; }

std::uint8_t* ram_gate::inside(std::uint8_t* p) {
    const std::lock_guard lock(gates().mutex);
    const Gated* g = gates().of(p);
    return g ? g->inside + (p - g->outside) : nullptr;
}

void ram_gate::close(std::span<std::uint8_t* const> pages) {
    const std::lock_guard lock(gates().mutex);
    protect(pages, false, [](Gated& g, std::uint16_t& closed) { return closed++ == 0 && ++g.pages; });
}

void ram_gate::open(std::span<std::uint8_t* const> pages) {
    {
        const std::lock_guard lock(gates().mutex);
        protect(pages, true, [](Gated& g, std::uint16_t& closed) { return --closed == 0 && (g.pages--, true); });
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
        out.push_back(g && all.closed(*g, page));
    }
    return out;
}

Ram::Ram(std::size_t size, Kind kind) : data_(nullptr), size_(size) {
    if (size == 0)
        throw std::logic_error("Ram: no size");
    if (kind == Kind::Gated) {
        Gates& all = gates();
        const std::size_t whole = (size + all.grain - 1) / all.grain * all.grain;
        const auto [outside, inside] = two_views(whole);
        if (outside) {
            data_ = outside;
            const std::lock_guard lock(all.mutex);
            if (!std::exchange(all.handled, true))
                handle_faults();
            all.all.push_back({outside, inside, whole, std::vector<std::uint16_t>(whole / all.grain)});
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
        const auto mine = [&] { return std::find_if(all.all.begin(), all.all.end(), [&](const Gated& g) { return g.outside == data_; }); };
        all.opened.wait(lock, [&] { return mine()->pages == 0; });
        const Gated gone = *mine();
        all.all.erase(mine());
        drop_view(gone.inside, gone.size);
        drop_view(gone.outside, gone.size);
        return;
    }
#ifdef _WIN32
    VirtualFree(data_, 0, MEM_RELEASE);
#else
    std::free(data_);
#endif
}

}  // namespace vitaemu
