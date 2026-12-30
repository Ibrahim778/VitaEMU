#include "host/debug/programs.h"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace vitaemu {

namespace {

constexpr std::uint32_t kPage = 0x1000, kKernelEnd = 0x4000'0000;
constexpr std::size_t kMostThreads = 512;

// Of a thread's object, from where TPIDRPRW points
constexpr std::uint32_t kThreadId = 0x08, kContext = 0x0C, kStackTop = 0x30, kProcess = 0x38, kSaved = 0x44,
                        kNext = 0x90, kUserId = 0x98, kState = 0x9C, kPriority = 0xB8, kStack = 0xD4, kStackSize = 0xD8,
                        kEntry = 0xE0, kThreadSize = 0xE4;
// Of an entry in the table of all objects: the thread's own begins so much before
constexpr std::uint32_t kContextSize = 0xC8;  // of the part that has the registers
constexpr std::uint32_t kEntrySize = 0x20, kEntryId = 0x10, kEntryName = 0x1C, kBefore = 0x28;
// Of a module's object
constexpr std::uint32_t kModuleSize = 0x100, kModuleId = 0x18, kModuleProcess = 0x1C, kModuleName = 0x24,
                        kModulePath = 0x70, kSegments = 0x74, kSegment = 0x78, kSegmentSize = 0x14, kModuleEntry = 0xBC;

bool printable(std::uint8_t c) { return c >= 0x20 && c < 0x7F; }

}  // namespace

std::optional<std::uint32_t> Programs::physical(std::uint32_t address, std::uint32_t process_table) const {
    const std::uint32_t table = address < kKernelEnd ? kernel_table_ : process_table;
    if (!table)
        return std::nullopt;
    const auto at = [&](std::uint32_t where) -> std::uint32_t {
        const std::uint8_t* const page = page_(where & ~(kPage - 1));
        return page ? rd32({page, kPage}, where % kPage) : 0;
    };
    const std::uint32_t first = at(table + (address >> 20) * 4);
    if ((first & 3) == 1) {
        const std::uint32_t second = at((first & ~0x3FFu) + (address >> 12 & 0xFF) * 4);
        if ((second & 3) == 0)
            return std::nullopt;
        return second & 2 ? (second & ~0xFFFu) | (address & 0xFFF) : (second & ~0xFFFFu) | (address & 0xFFFF);
    }
    if ((first & 2) == 0)
        return std::nullopt;
    const std::uint32_t within = first & 1u << 18 ? 0xFF'FFFF : 0xF'FFFF;
    return (first & ~within) | (address & within);
}

Bytes Programs::read(std::uint32_t address, std::uint32_t size, std::uint32_t process_table) const {
    Bytes out;
    while (out.size() < size) {
        const std::uint32_t at = address + static_cast<std::uint32_t>(out.size());
        const auto where = physical(at, process_table);
        const std::uint8_t* const page = where ? page_(*where & ~(kPage - 1)) : nullptr;
        if (!page)
            break;
        const std::uint32_t from = at % kPage;
        const std::uint32_t some = std::min(kPage - from, size - static_cast<std::uint32_t>(out.size()));
        out.insert(out.end(), page + from, page + from + some);
    }
    return out;
}

std::optional<std::uint32_t> Programs::word(std::uint32_t address, std::uint32_t process_table) const {
    const Bytes four = read(address, 4, process_table);
    return four.size() == 4 ? std::optional(rd32(four, 0)) : std::nullopt;
}

std::string Programs::text(std::uint32_t address, std::size_t most) const {
    std::string out;
    if (address && address < kKernelEnd) {
        for (const std::uint8_t c : read(address, static_cast<std::uint32_t>(most), 0)) {
            if (!printable(c))
                return c ? std::string() : out;
            out += static_cast<char>(c);
        }
    }
    return {};
}

std::optional<ProgramThread> Programs::thread(std::uint32_t object) const {
    if (!object || object % 4 || object >= kKernelEnd)
        return std::nullopt;
    const Bytes all = read(object, kThreadSize, 0);
    if (all.size() != kThreadSize)
        return std::nullopt;
    ProgramThread t;
    t.object = object;
    t.kernel_id = rd32(all, kThreadId);
    t.id = rd32(all, kUserId);
    t.process = rd32(all, kProcess);
    t.state = rd32(all, kState);
    t.priority = rd32(all, kPriority);
    t.entry = rd32(all, kEntry);
    t.stack = rd32(all, kStack);
    t.stack_size = rd32(all, kStackSize);
    const std::uint32_t top = rd32(all, kStackTop);
    const std::uint32_t saved = rd32(all, kSaved);
    // The kernel's own have no number for a program. The rest is there to tell something else from a thread.
    if (!(t.kernel_id & 1) || t.id >> 30 != 1 || !(t.process & 1) || t.state > 0x80 || t.priority > 0xFF)
        return std::nullopt;
    if (saved && top - saved == kFrame)
        t.saved = saved;
    t.context = rd32(all, kContext);
    return t;
}

std::optional<std::array<std::uint32_t, 17>> Programs::registers(const ProgramThread& of) const {
    constexpr std::uint32_t kMode = 0x1F;
    constexpr std::uint32_t kUser = 0x10;
    constexpr std::uint32_t kThumb = 0x20;
    std::array<std::uint32_t, 17> r{};
    if (of.saved) {
        const Bytes frame = read(of.saved, kFrame, 0);
        if (frame.size() != kFrame)
            return std::nullopt;
        for (unsigned n = 0; n < r.size(); n++)
            r[n] = rd32(frame, frame_register(n));
        return (r[16] & kMode) == kUser ? std::optional(r) : std::nullopt;
    }
    const Bytes context = read(of.context, kContextSize, 0);
    if (!of.context || context.size() != kContextSize)
        return std::nullopt;
    for (unsigned n = 0; n < 15; n++)
        r[n] = rd32(context, n < 13 ? 4 + 4 * n : 0x38 + 4 * (n - 13));
    r[15] = rd32(context, 0xC0);
    r[16] = rd32(context, 0xC4);
    if ((r[16] & kMode) == kUser)
        return r;
    r = {};
    r[13] = of.stack + of.stack_size;
    r[15] = of.entry & ~1u;
    r[16] = kUser | (of.entry & 1 ? kThumb : 0);
    return r;
}

std::optional<ProgramThread> Programs::look(const Core& core) {
    if (core.kernel_table & ~0x7Fu)
        kernel_table_ = core.kernel_table & ~0x7Fu;
    std::optional<ProgramThread> it = thread(core.thread);
    if (!it || core.context >> 8 != it->kernel_id)
        return std::nullopt;  // or a change of thread is under way
    seen_[it->process] = {core.process_table & ~0x7Fu, it->object};
    return it;
}

void Programs::forget() {
    kernel_table_ = 0;
    seen_.clear();
    names_.clear();
}

std::uint32_t Programs::table(std::uint32_t process) const {
    const auto it = seen_.find(process);
    return it == seen_.end() ? 0 : it->second.table;
}

std::vector<std::uint32_t> Programs::processes() const {
    std::vector<std::uint32_t> all;
    std::ranges::copy(std::views::keys(seen_), std::back_inserter(all));
    return all;
}

std::optional<std::uint32_t> Programs::process_of(std::uint32_t table) const {
    for (const auto& [process, how] : seen_) {
        if (how.table == (table & ~0x7Fu))
            return process;
    }
    return std::nullopt;
}

// They are in a ring, with the process in it.
std::vector<ProgramThread> Programs::threads(std::uint32_t process) const {
    std::vector<ProgramThread> all;
    const auto it = seen_.find(process);
    if (it == seen_.end())
        return all;
    const std::uint32_t first = it->second.thread + kNext;
    std::uint32_t at = first;
    for (std::size_t n = 0; n < kMostThreads; n++) {
        if (const auto t = thread(at - kNext); t && t->process == process)
            all.push_back(*t);
        const auto next = word(at);
        if (!next || !*next || *next == first)
            break;
        at = *next;
    }
    std::ranges::sort(all, {}, &ProgramThread::id);
    return all;
}

void Programs::each_page(const std::function<void(std::uint32_t, const std::uint8_t*)>& told) const {
    for (std::uint32_t at = 0; at < kKernelEnd;) {
        const auto where = physical(at, 0);
        if (const std::uint8_t* const page = where ? page_(*where & ~(kPage - 1)) : nullptr)
            told(at, page);
        at += kPage;
    }
}

void Programs::name(std::vector<ProgramThread>& all) {
    std::map<std::uint32_t, std::uint32_t> wanted;  // by its object as the table has it
    for (const ProgramThread& t : all) {
        if (!names_.contains(t.kernel_id))
            wanted[t.object - kBefore] = t.kernel_id;
    }
    if (!wanted.empty()) {
        for (const auto& [object, id] : wanted)
            names_[id] = "";
        each_page([&](std::uint32_t /*at*/, const std::uint8_t* page) {
            for (std::uint32_t n = 0; n < kPage; n += kEntrySize) {
                const ByteSpan entry(page + n, kEntrySize);
                const auto it = wanted.find(rd32(entry, 0));
                if (it != wanted.end() && rd32(entry, kEntryId) == it->second) {
                    if (std::string is = text(rd32(entry, kEntryName), 32); !is.empty())
                        names_[it->second] = std::move(is);
                }
            }
        });
    }
    for (ProgramThread& t : all)
        t.name = names_[t.kernel_id];
}

std::vector<ProgramModule> Programs::modules(std::uint32_t process) const {
    std::vector<ProgramModule> all;
    each_page([&](std::uint32_t /*at*/, const std::uint8_t* page) {
        for (std::uint32_t n = 0; n < kPage; n += kModuleSize) {
            const ByteSpan it(page + n, kModuleSize);
            const std::uint32_t segments = rd32(it, kSegments);
            if (rd32(it, kModuleProcess) != process || rd32(it, kModuleId) >> 30 != 1 || segments < 1 || segments > 3)
                continue;
            ProgramModule m;
            m.id = rd32(it, kModuleId);
            m.name = text(rd32(it, kModuleName), 32);
            m.path = text(rd32(it, kModulePath), 256);
            m.entry = rd32(it, kModuleEntry);
            for (std::uint32_t k = 0; k < segments; k++) {
                const std::uint32_t segment = kSegment + k * kSegmentSize;
                m.segments.push_back({rd32(it, segment + 12), rd32(it, segment + 4)});
            }
            if (!m.name.empty() && std::ranges::none_of(m.segments, [](const auto& s) { return s.from < kKernelEnd; }))
                all.push_back(std::move(m));
        }
    });
    std::ranges::sort(all, {}, &ProgramModule::id);
    return all;
}

}  // namespace vitaemu
