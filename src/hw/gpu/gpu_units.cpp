#include "hw/gpu/gpu_units.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <tuple>
#include <utility>

#include "common/numbers.h"
#include "hw/gpu/texture.h"  // GpuUnknown
#include "hw/gpu/transfer.h"

namespace vitaemu {

namespace {
// Banks of 0x4000 bytes: every core at once, what the cores share, then each core's own.
constexpr Addr kBankSize = 0x4000, kShared = 1, kFirstCore = 2, kSize = 0x20000;
constexpr unsigned kCores = 4;
constexpr Addr kClocks = 0x008, kClockStatus = 0x010, kSharedClocks = 0x4008, kSharedClocks2 = 0x4024;
constexpr std::uint32_t kHiddenClock = 1;  // of kClocks: the unit that finds what is hidden

// What has happened, by a bit each, and where a bit is taken back. Two for the driver, which each have
// a mask for the interrupt; the others are only looked at.
constexpr Addr kStatus = 0x12C, kEnable = 0x130, kClear = 0x134, kStatus2 = 0x118, kEnable2 = 0x110, kClear2 = 0x114;
constexpr Addr kSharedStatus = 0x412C, kSharedClear = 0x4134;
constexpr Addr kCacheStatus = 0x138, kCacheClear = 0x140, kSharedCacheStatus = 0x4D10, kSharedCacheClear = 0x4D14;
constexpr Addr kSharedTilerStatus = 0x436C, kSharedTilerClear = 0x4370;

constexpr Addr kTimer = 0x144, kTasks = 0xB10, kStart = 0x8AC0, kKick = 0x8AC8, kCountdown = 0x8ACC;
constexpr Addr kEventProgram = 0x8A68, kEventRows = 0x8A6C, kSupervisor = 0x8BA0, kLoopback = 0xB04;
constexpr Addr kBanks = 0xC78, kDirectory0 = 0xC84, kDirectory1 = 0xC38, kInvalidate = 0xC34, kCodeBase = 0xA0C;
constexpr std::uint32_t kCounts = 1u << 24;  // of the countdown

// What the memory unit says of a page that is not there: of a core, and beside it of what the cores share. Who asked
// for it, by a bit, what was missing, the entry of the page or that of the directory, in which address space and where.
constexpr Addr kFaultOf = 0xC04, kFaultAt = 0xC08;
constexpr std::uint32_t kNoPage = 1u << 16, kNoTable = 1u << 18;
constexpr unsigned kSpaces = 8;
// The units are reset by what the cores share. And a window to a hundred words within a core that the driver looks at
// when the GPU hangs: which one, and what it has. Of these only the first is known, that says what is being done.
constexpr Addr kResets = 0x4080, kLooksAt = 0x090, kSees = 0x070;
constexpr std::uint32_t kLooks = 0x7F, kDrawsGeometry = 1, kDrawsPixels = 2;

// Events, in the first word of the PDS, and in the second
constexpr std::uint32_t kTimerEvent = 0x2, kHostEvent = 0x40;

// The unit that hands out geometry memory (page_lists.h), for what is being made and for what is being
// drawn. The lists of free pages come from the first registers and are read back from the others.
constexpr Addr kListLoads[2] = {0x684, 0x680}, kListAt[2] = {0x61C, 0x604}, kListBefore[2] = {0x648, 0x64C},
               kListTaken[2] = {0x638, 0x660};
constexpr Addr kListNow[2] = {0x700, 0x70C}, kListNowBefore[2] = {0x710, 0x71C}, kListPages[2] = {0x724, 0x728},
               kListAllPages[2] = {0x72C, 0x730};
constexpr Addr kTables[2] = {0x618, 0x600}, kListsDiffer = 0x664;
constexpr std::uint32_t kBothDiffer = 2;  // the other bits are for a third user, the driver, which has none
// How many pages may be taken; and where a scene's pages are noted, and which of the two scenes at hand
// that is about, is drawn, and is made
constexpr Addr kMostPages = 0x624, kStates = 0x694, kStatesAt = 0x62C, kScenes = 0x630, kStatesOf = 0xC74;
constexpr std::uint32_t kOfPicture = 0x200;  // the address space there is that of the picture
constexpr unsigned state_scene(std::uint32_t v) { return v & 1; }
constexpr unsigned drawn_scene(std::uint32_t v) { return v >> 1 & 1; }
constexpr unsigned made_scene(std::uint32_t v) { return v >> 2 & 1; }
// Which pages a picture gives back at its end; and a scene's all at once
constexpr Addr kPictureGives = 0x63C, kGivesBack = 0x6A0;
// The picture is one part of several, by a bit; and the depth is kept for the next one
constexpr Addr kInParts = 0x4800, kKeepsDepth = 0x658;
constexpr std::uint32_t kIsPart = 0x8000'0000;
// It has run out: where that was, by the part of the picture and the core. What is done about it is said to
// the core, and to all of them: to go on, or to end what was begun so that it can be drawn.
constexpr Addr kRanOut = 0x720, kThen = 0x69C, kSharedThen = 0x469C, kEndsReady = 0x260;
constexpr std::uint32_t kGoOn = 1, kEnd = 4, kOutStatus = 4, kOutEvent = 0x200, kEndStatus = 0x1000, kEndEvent = 0x20;

// What a request is answered with: a bit in a status register, once it is done. What was asked for is there at
// once, the bit a little later, in clocks: STANDINS row 389.
constexpr std::uint64_t kAnswer = 100;
struct Answer {
    Addr asked;
    std::uint32_t with;
    Addr status;
    std::uint32_t bit;
};
constexpr Answer kAnswers[] = {
    {0x380, 1, kStatus2, 0x20},  // the region headers are ready
    // What a scene has of the geometry memory (kStates) stored, cleared, loaded; the same for the control
    // stream, and for the transformation of vertices
    {0x694, 1, kStatus, 0x10},
    {0x694, 2, kStatus, 0x40},
    {0x694, 4, kStatus, 0x20},
    {0x698, 1, kStatus, 0x80},
    {0x698, 2, kStatus, 0x200},
    {0x698, 4, kStatus, 0x100},
    {0x24C, 4, kStatus, 0x8'0000},
    {0x24C, 1, kStatus, 0x10'0000},
    {0x24C, 2, kStatus, 0x20'0000},
    // Where the tail of each tile's list is, written back or forgotten; and a scene's memory given back
    {0x224, 0x4000'0000, kStatus, 0x400},
    {0x224, 0x8000'0000, kStatus, 0x800},
    {kGivesBack, 1, kStatus, 0x100'0000},
    // Caches: of what was fetched for textures, for the shaders' memory
    {0x810, 1, kStatus2, 0x80},
    {0x808, 1, kStatus, 0x400'0000},
    // Those of the data masters: programs' code, constants, and what is kept of either for pixels
    {0xAE0, 1, kCacheStatus, 1},
    {0xAD0, 1, kCacheStatus, 2},
    {0xAD4, 1, kCacheStatus, 4},
    // The counters of the control stream's batches
    {0x435C, 1, 0x4360, 1},
    {0x4368, 1, kSharedTilerStatus, 1},
    // What the parts that the cores share have of a scene, stored where 0x4804 says and loaded from there
    {0x4368, 4, kSharedTilerStatus, 4},
    {0x4368, 2, kSharedTilerStatus, 2},
};
// Those that each core may be asked on its own, with the answer in a status of its own
constexpr Addr kAskedOfCore[] = {0x24C, 0x698};
// What needs no answer: resets, caches that are forgotten at once, counters
constexpr Addr kRevision = 0x024;  // of the chip, which the driver compares with what the microkernel is made for
constexpr Addr kNoMatter[] = {0x040, 0x080, 0x320, 0x43C, 0xA08, 0xE80, 0x4320};

constexpr Addr kGeometryStarts = 0x200, kPictureStarts = 0x428, kCopies = 0x4180, kStateStarts = 0x24C;
constexpr std::uint32_t kGeometryDone = 0x2000, kGeometryEvent = 0x10, kPictureDone = 0x4'0000 | 1,
                        kPictureEvent = 0x4 | 0x8;
constexpr std::uint32_t kCopyDone = 0x800'0000, kCopyEvent = 0x1000;

// The words of a geometry command that the registers have, for the renderer
constexpr unsigned kFlags = 1, kPrimitiveControl = 7, kTarget = 19, kTilerControl = 147;
constexpr struct {
    unsigned word;
    Addr offset;
} kGeometry[] = {{kTarget, 0x821C}, {142, 0x204}, {143, 0x208}, {144, 0x20C}, {147, 0x218}, {148, 0x238},
                 {149, 0x23C},      {158, 0x240}, {159, 0x244}, {160, 0x248}, {161, 0xA04}, {165, 0x250}};
constexpr Addr kMasters = 0xA74;
constexpr std::uint32_t kHoldGeometry = 1, kHoldOthers = 6;  // the pixels', and one more that always goes with them
// A command has two values for these: for geometry that starts, with one bit more, and for what is taken
// up again. And what the microkernel adds to the tiler's: how it starts.
constexpr std::uint32_t kMastersOfPrimitives = 0x3400'0000, kTilerStarts = 0x0130'0000;

// And those of a picture's details, in their order
constexpr Addr kDetails[] = {
    0x084C0, 0x0C4C0, 0x104C0, 0x144C0, 0x0CAC,  0x0CB0,  0x0400,  0x0414,  0x042C,  0x0424,  0x044C,  0x0408,  0x4510,
    0x4514,  0x4518,  0x451C,  0x00528, 0x00520, 0x00524, 0x00148, 0x0418,  0x041C,  0x0420,  0x850C,  0xC50C,  0x1050C,
    0x1450C, 0x0480,  0x0484,  0x0488,  0x048C,  0x0490,  0x004B8, 0x004BC, 0x004C4, 0x004CC, 0x04C8,  0x04DC,  0x0800,
    0x0A5C,  0x0A60,  0x0A64,  0x0A84,  0x0A88,  0x0A8C,  0x0A90,  0x0A94,  0x0A98,  0x00B20, 0x00B24, 0x00B28, 0x00A9C,
    0x081C,  0x0820,  0x0824,  0x0828,  0x0834,  0x0838,  0x083C,  0x0840,  0x082C,  0x0844,  0x0830,  0x0848};
constexpr Addr kPictureOf = 0x408, kBackground = 0x4C4;

// The registers that keep what is written: ranges, each from the first to the last
constexpr Addr kKept[][2] = {
    {0x000, 0x004},       {0x01C, 0x01C},     {0x020, 0x024},       {0x078, 0x078},   {0x090, 0x09C},
    {kEnable2, kEnable2}, {kEnable, kEnable}, {0x13C, 0x13C},       {0x148, 0x148},   {0x204, 0x220},
    {0x228, 0x248},       {0x250, 0x250},     {0x388, 0x388},       {0x400, 0x424},   {0x42C, 0x42C},
    {0x44C, 0x44C},       {0x480, 0x490},     {0x4B8, 0x4DC},       {0x50C, 0x50C},   {0x520, 0x528},
    {0x600, 0x604},       {0x614, 0x63C},     {0x648, 0x64C},       {0x658, 0x664},   {0x700, 0x750},
    {0x800, 0x804},       {0x814, 0x848},     {0xA00, 0xA04},       {0xA0C, 0xA48},   {0xA58, 0xA74},
    {0xA7C, 0xA80},       {0xA84, 0xAA0},     {0xAB8, 0xABC},       {0xAC4, 0xAC4},   {0xB20, 0xB30},
    {0xBB4, 0xBB4},       {0xC00, kFaultAt},  {kDirectory1, 0xC50}, {0xC74, 0xC78},   {kDirectory0, kDirectory0},
    {0xC90, 0xC90},       {0xCAC, 0xCB0},     {0x4000, 0x4004},     {0x4020, 0x4020}, {0x4080, 0x4080},
    {0x4144, 0x4144},     {0x414C, 0x414C},   {0x4258, 0x425C},     {0x4324, 0x4324}, {0x4360, 0x4360},
    {0x4408, 0x4408},     {0x4510, 0x451C},   {0x4670, 0x4670},     {0x4754, 0x4754}, {0x4800, 0x4830},
    {0x4A58, 0x4A58},     {0x4C00, 0x4C08},   {0x4D00, 0x4D04},
};
constexpr Addr kKeptByCores[][2] = {
    {0x090, 0x09C}, {kStatus, kStatus}, {0x21C, 0x23C}, {0x258, 0x260},     {0x274, 0x274}, {0x310, 0x310},
    {0x4C0, 0x4C0}, {0x50C, 0x50C},     {0x634, 0x634}, {kRanOut, kRanOut}, {0xA44, 0xA44}, {0xA58, 0xA58},
    {0xA68, 0xA70}, {0xAE8, 0xAE8},     {0xB44, 0xB44}, {0xB7C, 0xB7C},     {0xBA0, 0xBA0}, {kFaultOf, kFaultAt}};

// How long a part works was measured from the driver's request to the answer, with what the microkernel does before
// and after it. What comes after, up to the answer, in its instructions; what comes before is counted.
constexpr std::uint64_t kAfterGeometry = 108, kAfterPicture = 310, kAfterCopy = 150;

// What changes while a part works, by which the microkernel tells that it still does: within the
// first bank or one of a core's. The counters of a core's tasks say above whether all have ended,
// which the microkernel waits for once it holds a part back (kMasters): then it is so.
constexpr Addr kCounters = 0xB08, kLastCounter = 0xB98;
constexpr std::uint32_t kAllEnded = 0x1'0000;
constexpr struct {
    Addr first, last;
    GpuPart part;
} kProgress[] = {
    {0x900, 0x90C, GpuPart::Geometry}, {0x910, 0x924, GpuPart::Pixels},   {0xB08, 0xB08, GpuPart::Pixels},
    {0xB0C, 0xB0C, GpuPart::Geometry}, {0xB14, 0xB14, GpuPart::Pixels},   {0xB18, 0xB18, GpuPart::Geometry},
    {0xB88, 0xB88, GpuPart::Pixels},   {0xB8C, 0xB8C, GpuPart::Geometry}, {0xB94, 0xB94, GpuPart::Pixels},
    {0xB98, 0xB98, GpuPart::Geometry}, {0x4E4, 0x4E4, GpuPart::Pixels},   {0x2A00, 0x2A00, GpuPart::Geometry}};
constexpr struct {
    Addr offset;
    GpuPart part;
} kSharedProgress[] = {{0x4334, GpuPart::Geometry}, {0x417C, GpuPart::Transfers}};
// Two bits for each of a core's 16 tasks, in several units: 2, it does nothing, or 1, it runs. In the first of
// them the one that looks finds itself at work.
constexpr Addr kWhatRuns = 0xAA4, kTasksOfOthers[] = {0xAA8, 0xB80, 0xB84};
constexpr std::uint32_t kAtRest = 0xAAAA'AAAA, kTask = 3, kRuns = 1;

}  // namespace

GpuUnits::GpuUnits(Bus& bus, Scheduler& scheduler, GpuParts& parts, Renderer& renderer,
                   std::function<Picoseconds()> now)
    : bus_(bus),
      scheduler_(scheduler),
      parts_(parts),
      renderer_(renderer),
      now_(std::move(now)),
      regs_(kSize / 4),
      known_(kSize / 4) {
    const auto keep = [this](Addr first, Addr last) {
        for (Addr at = first; at <= last; at += 4)
            known_[at / 4] = true;
    };
    for (const auto& [first, last] : kKept)
        keep(first, last);
    for (const auto& [first, last] : kKeptByCores) {
        for (Addr core = kFirstCore; core < kFirstCore + kCores; core++)
            keep(core * kBankSize + first, core * kBankSize + last);
    }
    for (const Addr status : {kStatus, kStatus2, kSharedStatus, kCacheStatus, kSharedCacheStatus, kSharedTilerStatus})
        known_[status / 4] = true;
    reset();
}

void GpuUnits::drop_work() {
    if (timer_)
        scheduler_.cancel(std::exchange(timer_, 0));
    if (next_)
        scheduler_.cancel(std::exchange(next_, 0));
    free_ = began_ = held_ = 0;
    core_.reset();
    forget_pages();
    pending_ = {};
    waiting_ = false;
    kicks_ = 0;
    answers_.clear();
    copy_.clear();
    making_ = {};
}

void GpuUnits::note(const GpuFault& fault) {
    std::uint32_t space = 0;
    while (space < kSpaces - 1 && directory(space) != fault.directory())
        space++;
    const GpuAsker& asker = fault.asker();
    const auto say = [&](Addr bank) {
        reg(bank * kBankSize + kFaultOf) = 1u << asker.unit | kNoPage | (fault.in_directory() ? kNoTable : 0);
        reg(bank * kBankSize + kFaultAt) =
            (fault.at() & ~(GpuView::kPage - 1)) | std::uint32_t{asker.what} << 4 | space;
    };
    say(0);  // where the microkernel looks for those of the copies too, which are not a core's
    say(asker.shared ? kShared : kFirstCore);
    faulted_ = true;
}

void GpuUnits::fault(const GpuFault& fault, GpuPart part) {
    static constexpr const char* kNames[] = {"the geometry", "the picture", "the copy"};
    on_event(std::string("a page fault, ") + kNames[static_cast<unsigned>(part)] + " waits for good: " + fault.what());
    note(fault);
    parts_.stop(part);
}

void GpuUnits::fault(const GpuFault& fault) {
    on_event(std::string("a page fault, the microkernel hangs: ") + fault.what());
    note(fault);
    parts_.reset();
    drop_work();
    hung_ = true;
}

template <typename Work>
void GpuUnits::attempt(GpuPart part, const Work& work) {
    try {
        work();
    } catch (const GpuFault& missing) {
        fault(missing, part);
        parts_.begin(part, {}, [] {});  // which it never comes to
    }
}

void GpuUnits::reset_units() {
    drop_work();
    parts_.reset();
    lists_.reset();
    running_ = inside_ = hung_ = fresh_ = faulted_ = false;
    for (Addr bank = 0; bank < kFirstCore + kCores; bank++)
        reg(bank * kBankSize + kFaultOf) = reg(bank * kBankSize + kFaultAt) = 0;
}

void GpuUnits::reset() {
    std::ranges::fill(regs_, 0);
    reset_units();
    reg(0x4754) = 7;  // the unit for geometry memory has nothing to do
    reg(kRevision) = 0x20106;
    events_ = instructions_ = 0;
}

void GpuUnits::set_clock(std::uint64_t hz) { hz_ = hz; }

std::uint32_t GpuUnits::read(Addr offset) const {
    const Addr bank = offset / kBankSize;
    const Addr in_bank = offset % kBankSize;
    // The driver waits here until no clock is on any more, and the microkernel for one after a picture: that of the
    // unit that finds what is hidden, the first of a core's. Which of the others are on is not known: all, or none.
    if (offset == kSharedClocks || offset == kSharedClocks2 ||
        (bank >= kFirstCore && bank < kFirstCore + kCores && (in_bank == kClockStatus || in_bank == kClocks))) {
        const bool pixels = parts_.busy(GpuPart::Pixels);
        const bool any =
            pixels || inside_ || works() || parts_.busy(GpuPart::Geometry) || parts_.busy(GpuPart::Transfers);
        return (any ? ~0u : 0) & (in_bank == kClocks && bank >= kFirstCore && !pixels ? ~kHiddenClock : ~0u);
    }
    if (offset == kTasks)  // how many tasks there were, and whether none is left. One that looks does not see itself
        return (!inside_ && works() ? 0 : kAllEnded) | (events_ & 0xFFFF);
    if (offset == kTasks + 0xC)
        return 0;
    if (offset == kTimer)
        return static_cast<std::uint32_t>(time() / 100'000);  // STANDINS row 103
    if (offset >= kSize || (!known_[offset / 4] && !faulted_))
        throw UnmappedOffset("gpu", offset);
    if (bank >= kFirstCore && in_bank == kSees)
        return looked_into(bank);
    if (!known_[offset / 4] && !reg(offset) && bank < kFirstCore + kCores)
        return reg(in_bank);  // what is written to the first bank all are told
    std::uint32_t value = reg(offset);
    for (const Coming& answer : answers_) {
        if (answer.status == offset && time() >= answer.at)
            value |= answer.bit;
    }
    return value;
}

void GpuUnits::write(Addr offset, std::uint32_t value) {
    take_answers();
    switch (offset) {
    case kClear: reg(kStatus) &= ~(value & 0x7FFF'FFFF); return;
    case kClear2: reg(kStatus2) &= ~value; return;
    case kStart:
        if (value & 1) {
            running_ = true;
            hung_ = false;
            raise(0, 0);
        }
        return;
    case kKick:
        if (value & 1) {
            kicks_++;
            raise(0, kHostEvent);
        }
        return;
    default:
        if (offset >= kSize || (!known_[offset / 4] && !faulted_))
            throw UnmappedOffset("gpu", offset);
        if (offset == kResets && value)
            reset_units();
        reg(offset) = value;
    }
}

std::uint32_t GpuUnits::looked_into(Addr bank) const {
    if (reg(bank * kBankSize + kLooksAt) & kLooks)
        return 0;
    return (parts_.busy(GpuPart::Geometry) ? kDrawsGeometry : 0) | (parts_.busy(GpuPart::Pixels) ? kDrawsPixels : 0);
}

bool GpuUnits::interrupt() const { return (reg(kStatus) & reg(kEnable)) || (reg(kStatus2) & reg(kEnable2)); }

Addr GpuUnits::directory(unsigned which) const { return reg(which ? kDirectory1 + 4 * (which - 1) : kDirectory0); }

GpuView& GpuUnits::view() {
    const Addr now = directory(reg(kBanks) & 15);
    if (!view_ || view_->directory() != now) {
        code_ = nullptr;
        const auto known = std::ranges::find_if(views_, [&](const auto& view) { return view->directory() == now; });
        view_ = (known != views_.end() ? *known : views_.emplace_back(std::make_unique<GpuView>(bus_, now))).get();
    }
    return *view_;
}

void GpuUnits::forget_pages() {
    views_.clear();
    view_ = nullptr;
    code_ = nullptr;
}

std::uint32_t GpuUnits::word(std::uint32_t at) { return view().word(at); }
std::uint64_t GpuUnits::instruction(std::uint32_t at) {
    GpuView& memory = view();
    if (!code_ || at / GpuView::kPage != code_page_) {
        code_ = asking(kAsksCode, [&] { return memory.page(at); });
        code_page_ = at / GpuView::kPage;
    }
    std::uint64_t both;
    std::memcpy(&both, code_ + at % GpuView::kPage, sizeof both);
    return both;
}
void GpuUnits::set_word(std::uint32_t at, std::uint32_t value) {
    // A page may be a device's: the driver of a kit in development mode maps the performance monitor.
    GpuMemory memory(bus_, view().directory());
    const std::optional<Addr> where = memory.physical(at);
    if (!where || bus_.ram(*where, sizeof value)) {
        memory.set_word(at, value);
    } else if (!bus_.write(*where, sizeof value, value)) {
        throw GpuUnknown("the microkernel writes " + hex_number(at, 1) + ", and nothing at " + hex_number(*where, 1) +
                         " takes it");
    }
}

void GpuUnits::raise(std::uint32_t first, std::uint32_t second) {
    if (hung_)
        return;
    pending_[0] |= first;
    pending_[1] |= second;
    if (!running_)
        throw GpuUnknown("an event, and the GPU's microkernel has not started");
    waiting_ = true;
    if (!inside_)
        run();
}

// It works ahead by so many instructions at most, or up to the next write that is timed, and goes on when the
// time for that is over. So what it leaves in memory may be there a little early.
void GpuUnits::run() {
    constexpr std::uint64_t kAhead = 256;
    constexpr std::uint64_t kAheadBeside = 64;  // a picture, which may end meanwhile
    struct Inside {
        bool& on;
        explicit Inside(bool& flag) : on(flag) { on = true; }
        ~Inside() { on = false; }
        Inside(const Inside&) = delete;
        Inside& operator=(const Inside&) = delete;
        Inside(Inside&&) = delete;
        Inside& operator=(Inside&&) = delete;
    };
    while (works()) {
        const Picoseconds now = now_();
        if (now < free_) {
            if (!next_ && more()) {
                next_ = scheduler_.schedule(free_ - scheduler_.now(), [this] {
                    next_ = 0;
                    on_later([this] { run(); });
                });
            }
            return;
        }
        const Inside inside(inside_);
        if (!core_.stopped()) {
            if (!copy_.empty())
                attempt(GpuPart::Transfers, [this] { copy(); });
            if (!std::exchange(waiting_, false))
                return;
            began_ = now;
            held_ = 0;
            core_.set_code(code_bases(), reg(kSupervisor));
            const auto events = std::exchange(pending_, {});
            // The microkernel takes one command from its queue for each of the driver's events: were two told as
            // one, the last command would stay there until the next, and the queue fill up over time.
            if (events[1] & kHostEvent) {
                kicks_--;
                if (kicks_ > 0) {
                    pending_[1] |= kHostEvent;
                    waiting_ = true;
                }
            }
            core_.event(reg(kEventProgram), reg(kEventRows), events);
            events_++;
        }
        std::uint64_t done = 0;
        {
            const Inside running(runs_);
            holds_ = parts_.holds();
            done = core_.run(holds_ > 0 ? kAheadBeside : kAhead);
        }
        instructions_ += done;
        free_ = now + done * EventCore::kClocks * clock() + held();
        held_ += held();
    }
}

Picoseconds GpuUnits::time() const {
    return now_() + (runs_ ? core_.done() * EventCore::kClocks * clock() + held() : 0);
}
std::uint64_t GpuUnits::spent() const { return (time() - began_ - held_ - (runs_ ? held() : 0)) / clock(); }

void GpuUnits::answer(Addr status, std::uint32_t bit) { answers_.push_back({time() + kAnswer * clock(), status, bit}); }

void GpuUnits::take_answers() {
    std::erase_if(answers_, [&](const Coming& answer) {
        if (time() < answer.at)
            return false;
        reg(answer.status) |= answer.bit;
        return true;
    });
}

bool GpuUnits::timed(std::uint32_t offset) const {
    static constexpr Addr kTimed[] = {kGeometryStarts, kPictureStarts, kThen, kMasters, kCountdown, kStatus, kStatus2};
    return std::ranges::find(kTimed, offset) != std::end(kTimed);
}

std::uint32_t GpuUnits::progress(GpuPart part) const {
    return parts_.goes_on(part) ? static_cast<std::uint32_t>(time() / 1'000'000) : 0;
}

std::uint32_t GpuUnits::tasks() const {
    std::uint32_t all = kAtRest;
    unsigned task = 1;
    for (const GpuPart part : {GpuPart::Geometry, GpuPart::Pixels}) {
        if (parts_.goes_on(part))
            all ^= (kRuns ^ (kAtRest & kTask)) << (2 * task);
        task++;
    }
    return all;
}

CodeBases GpuUnits::code_bases() const {
    CodeBases bases;  // each with what kind of task uses it, above the address
    for (Addr n = 0; n < bases.size(); n++)
        bases[n] = (reg(kCodeBase + 4 * n) & 0x03FF'FFFF) << 6;
    return bases;
}

std::uint32_t GpuUnits::read_register(std::uint32_t offset) {
    if (offset == kLoopback)
        return 1;  // a task can be started
    for (const auto& [at, part] : kSharedProgress) {
        if (offset == at)
            return progress(part);
    }
    const Addr bank = offset / kBankSize;
    const Addr in_bank = offset % kBankSize;
    const bool of_core = bank >= kFirstCore && bank < kFirstCore + kCores;
    if (!bank || of_core) {
        for (const auto& [first, last, part] : kProgress) {
            if (in_bank >= first && in_bank <= last) {
                return in_bank < kCounters || in_bank > kLastCounter
                           ? progress(part)
                           : (progress(part) & 0xFFFF) | (parts_.goes_on(part) ? 0 : kAllEnded);
            }
        }
    }
    if (of_core && in_bank == kWhatRuns)
        return tasks() | (bank == kFirstCore ? kRuns : 0);
    if (of_core && std::ranges::find(kTasksOfOthers, in_bank) != std::end(kTasksOfOthers))
        return tasks();
    try {
        return read(offset);
    } catch (const UnmappedOffset&) {
        throw GpuUnknown("the microkernel reads register " + hex_number(offset, 1));
    }
}

void GpuUnits::write_register(std::uint32_t offset, std::uint32_t value) {
    take_answers();
    static constexpr Addr kCleared[][2] = {{kClear, kStatus},
                                           {kClear2, kStatus2},
                                           {kSharedClear, kSharedStatus},
                                           {kCacheClear, kCacheStatus},
                                           {kSharedCacheClear, kSharedCacheStatus},
                                           {kSharedTilerClear, kSharedTilerStatus}};
    for (const auto& [clear, status] : kCleared) {
        if (offset == clear) {
            reg(status) &= ~value;
            for (unsigned core = 0; clear == kClear && core < kCores; core++)  // what is said to all
                reg(of_core(status, core)) &= ~value;
            return;
        }
    }
    if (offset >= of_core(0, 0) && offset % kBankSize == kClear) {
        reg(offset - kClear + kStatus) &= ~value;
        return;
    }
    if (offset == kStatus || offset == kStatus2) {  // for the driver to see
        reg(offset) |= value;
        return;
    }
    if (work_on_memory(offset, value) || work(offset, value))
        return;
    if (offset >= kSize || !known_[offset / 4])
        throw GpuUnknown("the microkernel sets register " + hex_number(offset, 1) + " to " + hex_number(value, 1));
    reg(offset) = value;
}

bool GpuUnits::work(std::uint32_t offset, std::uint32_t value) {
    if (offset == kStateStarts && value == 1)
        fresh_ = true;
    const Addr in_bank = offset % kBankSize;
    const bool of_one = offset >= of_core(0, 0) && std::ranges::find(kAskedOfCore, in_bank) != std::end(kAskedOfCore);
    for (const Answer& answer : kAnswers) {
        if ((of_one ? in_bank : offset) == answer.asked && value == answer.with) {
            this->answer(answer.status + (of_one ? offset - in_bank : 0), answer.bit);
            return true;
        }
    }
    for (const Addr at : kNoMatter) {
        if (offset == at)
            return true;
    }
    switch (offset) {
    case kGeometryStarts: attempt(GpuPart::Geometry, [this] { draw_geometry(); }); return true;
    case kPictureStarts: attempt(GpuPart::Pixels, [this] { draw_picture(); }); return true;
    case kCopies: copy_.push_back(value); return true;
    // Both kinds of the shared cache's work are one bit each, whatever it is that is written back or forgotten
    case 0x4D2C: answer(kSharedCacheStatus, 2); return true;
    case 0x4D28: answer(kSharedCacheStatus, 1); return true;
    case 0x435C:  // with the second bit: a count is taken up again
        answer(0x4360, value & 3);
        return true;
    case kInvalidate: forget_pages(); return true;
    case kCountdown: set_timer(value); return true;
    case kMasters:
        if ((value & kHoldOthers) && (value & kHoldOthers) != kHoldOthers)
            throw GpuUnknown("one of the shader cores' sources stopped without the other: " + hex_number(value, 1));
        parts_.hold(GpuPart::Geometry, value & kHoldGeometry);
        parts_.hold(GpuPart::Pixels, value & kHoldOthers);
        return false;  // it is kept as well
    default: return false;
    }
}

bool GpuUnits::work_on_memory(std::uint32_t offset, std::uint32_t value) {
    const std::uint32_t scenes = reg(kScenes);
    for (const PageLists::Side side : {PageLists::Geometry, PageLists::Picture}) {
        if (offset == kListLoads[side] && value == 1) {
            const std::uint32_t at = reg(kListAt[side]);
            const std::uint32_t taken = reg(kListTaken[side]);
            lists_.load(side, {at & 0xFFFF, at >> 16, reg(kListBefore[side]) >> 16, taken & 0xFFFF, taken >> 16});
            show_lists();
            answer(kStatus2, side + 1);
            return true;
        }
    }
    switch (offset) {
    case kListsDiffer:
        reg(offset) = value;
        lists_.split(value & kBothDiffer);
        show_lists();
        return true;
    case kStates: {
        const PageLists::Place where{
            static_cast<std::uint32_t>(directory(reg(kBanks) >> (reg(kStatesOf) & kOfPicture ? 12 : 4) & 15)),
            reg(kStatesAt)};
        if (value == 1) {
            lists_.store(state_scene(scenes), where);
        } else if (value == 2) {
            lists_.clear(made_scene(scenes));
        } else if (value == 4) {
            lists_.fetch(state_scene(scenes), where);
        }
        return false;  // the answer is with the others
    }
    case kGivesBack: {
        GpuMemory memory(bus_, directory(reg(kBanks) >> 4 & 15));
        lists_.give_back(made_scene(scenes), PageLists::Picture, memory, reg(kTables[PageLists::Picture]));
        show_lists();
        return false;
    }
    case kThen:
        if (value != kGoOn)
            return false;
        if (std::exchange(making_.waits, false))
            go_on();
        return true;
    case kSharedThen:
        if (value != kEnd)
            return false;
        reg(kStatus) |= kEndStatus;
        reg(of_core(kStatus, reg(kRanOut) >> 5 & 3)) |= kEndStatus;
        raise(kEndEvent, 0);
        return true;
    default: break;
    }
    if (offset >= of_core(0, 0) && offset % kBankSize == kThen && (value == kGoOn || value == kEnd)) {
        reg(offset - kThen + kEndsReady) = value == kEnd;
        return true;
    }
    return false;
}

void GpuUnits::show_lists() {
    for (const PageLists::Side side : {PageLists::Geometry, PageLists::Picture}) {
        const PageLists::List& list = lists_.list(side);
        const unsigned half = side == PageLists::Geometry ? 16 : 0;  // of two registers
        reg(kListNow[side]) = list.first | list.last << 16;
        reg(kListNowBefore[side]) = list.before;
        reg(kListPages[side]) = list.taken << half;
        reg(kListAllPages[side]) = list.outside << half;
    }
}

void GpuUnits::begin(GpuPart part, const GpuWork& work, Addr status, std::uint32_t bits, std::uint32_t event) {
    parts_.begin(part, work, [this, status, bits, event] {
        on_later([&] {
            reg(status) |= bits;
            raise(event, 0);
        });
    });
}

namespace {
// What is left of the time that was measured for all of it
std::uint64_t less(std::uint64_t clocks, std::uint64_t before, std::uint64_t after) {
    const std::uint64_t others = before + after * EventCore::kClocks;
    return clocks > others ? clocks - others : 0;
}
}  // namespace

void GpuUnits::draw_geometry() {
    Renderer::Command command{};
    for (const auto& [word, offset] : kGeometry)
        command[word] = reg(offset);
    command[kFlags] = std::exchange(fresh_, false);
    command[kPrimitiveControl] = reg(kMasters) & kMastersOfPrimitives;
    command[kTilerControl] &= ~kTilerStarts;
    making_ = {.directory = directory(reg(kBanks) >> 4 & 15), .target = command[kTarget]};
    making_.done = spent();
    const GpuWork work = renderer_.geometry(making_.directory, command, code_bases(), &making_.pages);
    making_.clocks = making_.done + less(work.clocks, making_.done, kAfterGeometry);
    making_.tasks = work.tasks;
    go_on();
}

void GpuUnits::go_on() {
    while (making_.has < making_.pages.size() && page_for_it()) {
    }
    show_lists();
    const bool all = making_.has == making_.pages.size();
    const std::uint64_t until =
        std::max(all ? making_.clocks : std::min(making_.pages[making_.has].clocks, making_.clocks), making_.done);
    const GpuWork work{.clocks = until - making_.done, .tasks = making_.tasks};
    if (all) {
        begin(GpuPart::Geometry, work, kStatus, kGeometryDone, kGeometryEvent);
        return;
    }
    parts_.begin(GpuPart::Geometry, work, [this, until] {
        making_.done = until;
        on_later([this] {
            if (page_for_it()) {  // a picture has given some back meanwhile
                go_on();
            } else {
                out_of_memory();
            }
        });
    });
}

bool GpuUnits::page_for_it() {
    GpuMemory memory(bus_, making_.directory);
    const bool there =
        lists_.take(made_scene(reg(kScenes)), memory, reg(kTables[PageLists::Geometry]), reg(kMostPages));
    making_.has += there;
    return there;
}

void GpuUnits::out_of_memory() {
    const Renderer::Page& next = making_.pages[making_.has];
    making_.waits = true;
    reg(kRanOut) = std::uint32_t{next.core} << 5 | next.part;
    reg(kStatus) |= kOutStatus;
    raise(kOutEvent, 0);
}

void GpuUnits::draw_picture() {
    Renderer::Details details{};
    static_assert(std::size(kDetails) == std::tuple_size_v<Renderer::Details>);
    for (unsigned n = 0; n < details.size(); n++)
        details[n] = reg(kDetails[n]);
    // What is where nothing is drawn has the form of any other object: its programs, texture coordinates for
    // three corners, two words of flags, and the corners' places and depths. The places are in sixteenths of a pixel.
    const Addr from = directory(reg(kBanks) >> 12 & 15);
    const auto object = GpuView(bus_, from).words<17>(reg(kBackground) << 4);
    Renderer::Background background{{object[0], object[1], object[2]}};
    constexpr std::uint32_t kOrigin = 1024 * 16;
    constexpr std::uint32_t kOne = 0x3F80'0000;
    const std::uint32_t corner = object[11];
    const std::uint32_t right = object[13];
    const std::uint32_t lower = object[15];
    if (std::equal(&object[3], &object[9], std::array<std::uint32_t, 6>{0, 0, kOne, 0, 0, kOne}.begin()) &&
        corner == (kOrigin << 16 | kOrigin) && right >> 16 > kOrigin && (lower & 0xFFFF) > kOrigin) {
        background.width = ((right >> 16) - kOrigin) / 16;
        background.height = ((lower & 0xFFFF) - kOrigin) / 16;
    }
    const std::uint32_t name = reg(kPictureOf);
    GpuWork work;
    if (reg(kInParts) & kIsPart) {  // of what is being made that for which there was memory
        const bool more = making_.is(from, name) && making_.has < making_.pages.size();
        const Renderer::Page end = more ? making_.pages[making_.has] : Renderer::Page{UINT32_MAX, 0, 0, 0, 0};
        const Renderer::Part part{end.draw, end.shape, (reg(kKeepsDepth) & 1) != 0};
        work = renderer_.scene(from, name, background, details, code_bases(), &part);
        if (more) {
            making_.pages = renderer_.pages(from, name);
            making_.has = 0;
        }
    } else {
        work = renderer_.scene(from, name, background, details, code_bases());
    }
    work.clocks = less(work.clocks, spent(), kAfterPicture);
    parts_.begin(GpuPart::Pixels, work,
                 [this, from, scene = drawn_scene(reg(kScenes)), gives = reg(kPictureGives),
                  table = reg(kTables[PageLists::Picture])] {
                     on_later([&] {
                         if (gives) {
                             GpuMemory memory(bus_, from);
                             lists_.give_back(scene, PageLists::Picture, memory, table);
                             show_lists();
                         }
                         reg(kStatus) |= kPictureDone;
                         raise(kPictureEvent, 0);
                     });
                 });
}

void GpuUnits::copy() {
    GpuView memory(bus_, directory(reg(kBanks) >> 16 & 15));
    const std::uint64_t clocks =
        asking(kAsksCopies, [&] { return transfer(memory, std::exchange(copy_, {}), static_cast<double>(hz_) / 1e6); });
    begin(GpuPart::Transfers, {.clocks = less(clocks, spent(), kAfterCopy)}, kSharedStatus, kCopyDone, kCopyEvent);
}

void GpuUnits::set_timer(std::uint32_t value) {
    if (timer_)
        scheduler_.cancel(std::exchange(timer_, 0));
    reg(kCountdown) = value;
    if (value & kCounts)
        timer_ = scheduler_.schedule((value & (kCounts - 1)) * (1'000'000'000'000 / hz_), [this] { timer(); });
}

void GpuUnits::timer() {
    timer_ = 0;
    set_timer(reg(kCountdown));
    on_later([this] { raise(kTimerEvent, 0); });
}

}  // namespace vitaemu
