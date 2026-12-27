#include "hw/display/dsi.h"

#include <cstdio>
#include <utility>

namespace vitaemu {

namespace {

constexpr Addr kControl = 0x000, kMode = 0x004, kAcross = 0x008, kDown = 0x00C, kActive = 0x01C, kActiveSecond = 0x020,
               kFetch = 0x040, kPending = 0x048, kPosition = 0x04C, kStatus = 0x050, kEnable = 0x054,
               kFieldStart = 0x05C, kActiveStart = 0x060, kSecond = 0x008, kFieldControl = 0x06C,
               kFieldControlSecond = 0x070, kLink = 0x410, kLinkInterrupt = 0x414, kProgram = 0x500, kReset = 0x504,
               kProgramStart = 0x508, kLinkClear = 0x50C, kCommand = 0x510, kDrop = 0x514, kCommandMode = 0x51C;
constexpr std::uint32_t kReady = 0x100000, kNothingReceived = 0x20;
constexpr std::uint32_t kBlanked = 1u << 24, kBlank = 0x18000001;  // the end of the program that stops the link
constexpr std::uint32_t kLine = 0x1FFF;
constexpr std::size_t kLongestProgram = 1024;

// Where a status comes: once in a picture, or once in each of its two fields.
struct Mark {
    Addr word, second;
    std::uint32_t status;
};
constexpr Mark kMarks[] = {{kFieldStart, kFieldStart + kSecond, 2},
                           {kActiveStart, kActiveStart + kSecond, 4},
                           {kFieldControl, kFieldControlSecond, 8}};

std::string hex(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(v));
    return text;
}

bool setting(Addr o) {
    return (o >= kMode && o <= kFetch) || o == kEnable || (o >= kFieldStart && o <= 0x078) || o == 0x40C ||
           o == 0x418 || o == 0x438 || o == 0x43C || o == 0x444 || o == 0x448 || o == 0x450 || o == 0x454 ||
           o == kCommandMode || o == 0x518 || o == 0x804 || (o >= 0x810 && o <= 0x83C) || (o >= 0x900 && o <= 0x90C) ||
           (o >= 0x940 && o <= 0x94C);
}

}  // namespace

Dsi::Dsi(unsigned head, Picoseconds clock, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now)
    : name_("dsi " + std::to_string(head)),
      clock_{clock, 1},
      diag_(diag),
      scheduler_(scheduler),
      now_(std::move(now)) {}

Dsi::~Dsi() { stop_running(); }

void Dsi::reset() {
    stop_running();
    regs_.fill(0);
    program_.clear();
    commands_.clear();
    status_ = link_ = 0;
    line();
}

void Dsi::unknown(const std::string& what) { diag_.stop("unknown dsi setting", name_ + ": " + what); }

void Dsi::line() {
    const bool level = (status_ & at(kEnable)) != 0;
    if (level != std::exchange(level_, level) && on_interrupt)
        on_interrupt(level);
}

std::uint64_t Dsi::place(std::uint32_t position) const {
    const std::uint32_t row = position >> 16 & kLine;
    const std::uint32_t column = position & kLine;
    return std::uint64_t{row ? row - 1 : 0} * at(kAcross) + (column ? column - 1 : 0);
}

// An access may be a little ahead of the clock the events run by, or behind it.
std::uint64_t Dsi::count() const {
    const Picoseconds now = now_();
    return now < began_ ? 0 : (now - began_) * clock_.under / clock_.over;
}

std::uint32_t Dsi::rows() const { return (fields() ? at(kDown) >> 16 : at(kDown)) & kLine; }

bool Dsi::scanning() const {
    if (!running_)
        return false;
    const std::uint64_t at_now = count();
    const auto between = [&](std::uint32_t fetch, std::uint32_t active) {
        return at_now >= place((fetch & kLine) << 16) && at_now < std::uint64_t{active & kLine} * at(kAcross);
    };
    return between(at(kFetch), at(kActive)) || (fields() && between(at(kFetch) >> 16, at(kActiveSecond)));
}

// The next place at which something happens, after the one that was last.
void Dsi::arrange() {
    if (event_)
        scheduler_.cancel(std::exchange(event_, 0));
    if (!running_)
        return;
    const std::uint64_t whole = std::uint64_t{lines_} * at(kAcross);
    const std::uint64_t from = next_;
    std::uint64_t to = whole;
    const auto consider = [&](std::uint64_t p) {
        if (p >= from && p < to)
            to = p;
    };
    for (const Mark& m : kMarks) {
        for (const Addr word : {m.word, m.second}) {
            if (at(word) && (word == m.word || fields()))
                consider(place(at(word)));
        }
    }
    consider(place((at(kFetch) & kLine) << 16));
    if (fields())
        consider(place(at(kFetch) & kLine << 16));
    next_ = to;
    const Picoseconds when = began_ + span(to);
    const Picoseconds now = scheduler_.now();
    event_ = scheduler_.schedule(when > now ? when - now : 0, [this] { due(); });
    if (on_alarm_set)
        on_alarm_set();
}

void Dsi::due() {
    event_ = 0;
    const std::uint64_t whole = std::uint64_t{lines_} * at(kAcross);
    if (next_ >= whole) {
        began_ += span(whole);
        lines_ = rows();
        next_ = 0;
        arrange();
        return;
    }
    const std::uint64_t here = next_++;
    const auto comes = [&](Addr word) { return at(word) && place(at(word)) == here; };
    for (const Mark& m : kMarks) {
        if (comes(m.word) || (fields() && comes(m.second)))
            status_ |= m.status;
    }
    line();
    if (place((at(kFetch) & kLine) << 16) == here && on_fetch)
        on_fetch(fields() ? Lines::Upper : Lines::All);
    if (fields() && place(at(kFetch) & kLine << 16) == here && on_fetch)
        on_fetch(Lines::Lower);
    arrange();
}

void Dsi::start() {
    if (count_clock)
        clock_ = count_clock();
    if (!clock_.over) {
        unknown(count_clock ? "started without a clock" : "started, and nothing is connected to it");
        return;
    }
    if ((at(kMode) & 3) == 1 || (at(kMode) & 3) == 2) {
        unknown("one of the two bits for a picture in fields");
        return;
    }
    if (at(kAcross) < 16 || rows() < 2) {
        unknown("started without a size");
        return;
    }
    running_ = true;
    began_ = now_();
    lines_ = rows();
    next_ = 0;
    arrange();
}

void Dsi::stop_running() {
    running_ = false;
    if (event_)
        scheduler_.cancel(std::exchange(event_, 0));
}

std::uint32_t Dsi::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case kControl: return 0;
    case kPending: return 0;  // what was queued has gone out
    case kPosition: {
        if (!running_)
            return 0;
        const std::uint64_t whole = std::uint64_t{lines_} * at(kAcross);
        const std::uint64_t p = count() % whole;
        const std::uint32_t row = static_cast<std::uint32_t>(p / at(kAcross)) + 1;
        const std::uint32_t column = static_cast<std::uint32_t>(p % at(kAcross)) + 1;
        const auto within = [&](std::uint32_t active) {
            return row > (active >> 16 & kLine) && row < (active & kLine);
        };
        const bool shows = (within(at(kActive)) || (fields() && within(at(kActiveSecond)))) &&
                           column > (at(0x14) >> 16) && column < (at(0x14) & 0xFFFF);
        return (shows ? 1u << 31 : 0) | row << 16 | column;
    }
    case kStatus: return status_;
    case kLink: return kReady | kNothingReceived;
    case kLinkInterrupt: return link_;
    case kReset: return 0;
    default: break;
    }
    if (!setting(offset))
        throw UnmappedOffset(name(), offset);
    return at(offset);
}

void Dsi::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case kControl:
        if (value > 4) {
            unknown("control written with " + hex(value));
            return;
        }
        if (value && !running_) {
            start();
        } else if (!value) {
            stop_running();
        }
        return;
    case kStatus:
        status_ &= ~value;
        line();
        return;
    case kProgram:
    case kCommand: {
        auto& queue = offset == kProgram ? program_ : commands_;
        if (queue.size() == kLongestProgram) {
            unknown("a program that does not end");
            return;
        }
        queue.push_back(value);
        // Settings of the link that a program writes: all, set some bits, clear some.
        const Addr where = 0x400 + 4 * (value >> 24 & 0x1F);
        switch (value >> 29) {
        case 4: at(where) = value & 0xFFFFFF; break;
        case 5: at(where) |= value & 0xFFFFFF; break;
        case 6: at(where) &= ~(value & 0xFFFFFF); break;
        default: break;
        }
        return;
    }
    case kReset: return;
    case kProgramStart:
        if (!program_.empty() && program_.back() == kBlank)
            link_ |= kBlanked;
        return;
    case kLinkClear: link_ &= ~value; return;
    case kDrop:
        program_.clear();
        commands_.clear();
        return;
    case kCommandMode:
        if (value == 0 && !commands_.empty()) {
            unknown("a command for the panel over the link");
            return;
        }
        at(offset) = value;
        return;
    default: break;
    }
    if (!setting(offset) || (offset >= 0x400 && offset < 0x500))
        throw UnmappedOffset(name(), offset);
    at(offset) = value;
    if (offset == kEnable) {
        line();
    } else if (running_ && offset <= 0x078 && offset != kDown) {
        arrange();
    }
}

}  // namespace vitaemu
