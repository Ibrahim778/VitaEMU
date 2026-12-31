#include "host/net/net_record.h"
#include "host/net/router_part.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <share.h>
#endif

namespace vitaemu {

// The file: the magic and the version, then records. A record is the moment (8 bytes, picoseconds since the cable went
// in), the kind (1), the events (2), the length (4) and that many bytes of a frame. All little-endian. The events: for
// a frame of the console's, how many frames to it the network set while it took that one; for one of those, 1 if it was
// set at another time, in one of the router's ticks.
namespace {

constexpr std::array<std::uint8_t, 12> kHead = {'V', 'i', 't', 'a', 'N', 'e', 't', 0, 1, 0, 0, 0};
constexpr std::size_t kRecordHead = 15;
enum : std::uint8_t { kAttached = 1, kDetached = 2, kFromConsole = 3, kToConsole = 4 };
constexpr Picoseconds kLatest = Picoseconds{1} << 62;  // beyond any run, and no sum with it goes past 2^64

// The clock of whoever is asking, as the router takes it: a processor may be ahead of the scheduler in its turn.
Picoseconds asking(const Scheduler& scheduler, const NetLink::Turn& turn) {
    return turn.now ? std::max(turn.now(), scheduler.now()) : scheduler.now();
}

class Recorder : public NetLink {
public:
    Recorder(std::unique_ptr<NetLink> inside, const std::filesystem::path& file)
        : inside_(std::move(inside)), file_(make(file)) {
        if (!file_) {
            throw std::runtime_error(
                "the network's recording cannot be made: the file exists already, or cannot be written");
        }
        write(kHead);
        inside_->on_frame = [this](ByteSpan frame) {
            if (!scheduler_)
                return;
            // They come in the order in which they were set.
            const bool in_a_tick = loose_.empty() || loose_.front();
            if (!loose_.empty())
                loose_.pop_front();
            record(scheduler_->now(), kToConsole, frame, in_a_tick);
            if (on_frame)
                on_frame(frame);
        };
    }

    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    Recorder(Recorder&&) = delete;
    Recorder& operator=(Recorder&&) = delete;

    ~Recorder() override {  // NOLINT(bugprone-exception-escape): only for lack of memory, which may end the program
        detached();
        inside_->on_frame = nullptr;
        if (file_)
            std::fclose(file_);
    }

    void attached(Scheduler& scheduler, Turn turn) override {
        detached();
        scheduler_ = &scheduler;
        turn_ = turn;
        base_ = scheduler.now();
        record(base_, kAttached, {});
        // Who is told of an event is also counted: a replay sets its answers when these were set.
        inside_->attached(scheduler, {std::move(turn.now), [this] {
                                          ++set_;
                                          loose_.push_back(!sending_);
                                          if (turn_.on_alarm_set)
                                              turn_.on_alarm_set();
                                      }});
    }

    void detached() override {
        if (!scheduler_)
            return;
        record(asking(*scheduler_, turn_), kDetached, {});
        inside_->detached();
        scheduler_ = nullptr;
        turn_ = {};
        loose_.clear();
    }

    void send(ByteSpan frame) override {
        if (!scheduler_)
            return;
        const Picoseconds at = asking(*scheduler_, turn_);
        set_ = 0;
        sending_ = true;
        inside_->send(frame);  // nothing comes back before this returns
        sending_ = false;
        record(at, kFromConsole, frame, set_);
    }

private:
    // Only a file that is not there yet ("x"), and one that others may read while the run goes on.
    static std::FILE* make(const std::filesystem::path& file) {
#ifdef _WIN32
        return _wfsopen(file.c_str(), L"wbx", _SH_DENYWR);
#else
        return std::fopen(file.c_str(), "wbx");
#endif
    }

    // Flushed at once. A file that cannot be written any more is left as it is, and the run goes on.
    void write(ByteSpan data) {
        if (!file_ || (std::fwrite(data.data(), 1, data.size(), file_) == data.size() && std::fflush(file_) == 0))
            return;
        std::fprintf(stderr, "network: the recording cannot be written; it ends here\n");
        std::fclose(file_);
        file_ = nullptr;
    }

    void record(Picoseconds now, std::uint8_t kind, ByteSpan data, unsigned set = 0) {
        Bytes out(kRecordHead);
        wr64(out, 0, now - base_);
        out[8] = kind;
        wr16(out, 9, static_cast<std::uint16_t>(std::min(set, 0xFFFFu)));
        wr32(out, 11, static_cast<std::uint32_t>(data.size()));
        out.insert(out.end(), data.begin(), data.end());
        write(out);  // in one piece
    }

    std::unique_ptr<NetLink> inside_;
    std::FILE* file_ = nullptr;
    Scheduler* scheduler_ = nullptr;
    Turn turn_;
    Picoseconds base_ = 0;
    unsigned set_ = 0;
    bool sending_ = false;
    std::deque<bool> loose_;  // of the frames on their way to the console: not set by one of its own
};

const char* kind_name(std::uint8_t kind) {
    switch (kind) {
    case kFromConsole: return "a frame from the console";
    case kToConsole: return "a frame to the console";
    case kAttached: return "the cable going in";
    default: return "the cable coming out";
    }
}

struct Record {
    Picoseconds at;
    std::uint8_t kind;
    std::uint16_t set;
    Bytes data;
};

std::vector<Record> read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        throw std::runtime_error("the network's recording cannot be opened");
    const Bytes all{std::istreambuf_iterator<char>(in), {}};
    if (all.size() < kHead.size() || !std::equal(kHead.begin(), kHead.end(), all.begin()))
        throw std::runtime_error("not a recording of the network, or one of another version");
    std::vector<Record> out;
    bool in_cable = false;
    for (std::size_t at = kHead.size(); at < all.size();) {
        const auto refuse = [&](const char* why) {
            throw std::runtime_error("the network's recording, record " + std::to_string(out.size() + 1) + ": " + why);
        };
        if (all.size() - at < kRecordHead)
            refuse("cut off");
        const Picoseconds moment = rd64(all, at);
        const std::uint8_t kind = all[at + 8];
        const std::uint16_t set = rd16(all, at + 9);
        const std::size_t length = rd32(all, at + 11);
        at += kRecordHead;
        if (length > all.size() - at)
            refuse("cut off");
        if (kind < kAttached || kind > kToConsole || moment > kLatest ||
            (set && kind != kFromConsole && (kind != kToConsole || set != 1)))
            refuse("broken");
        // In, frames, out, and so on; the last need not have come out.
        if ((kind == kAttached) == in_cable || ((kind == kAttached || kind == kDetached) && length))
            refuse("broken");
        in_cable = kind != kDetached;
        const auto from = all.begin() + static_cast<std::ptrdiff_t>(at);
        out.push_back({moment, kind, set, Bytes(from, from + static_cast<std::ptrdiff_t>(length))});
        at += length;
    }
    return out;
}

class Replay : public NetLink {
public:
    Replay(std::vector<Record> records, std::function<void(const std::string&)> stop,
           std::function<void(const std::string&)> trace)
        : records_(std::move(records)), stop_(std::move(stop)), trace_(std::move(trace)) {}

    ~Replay() override { cancel(); }
    Replay(const Replay&) = delete;
    Replay& operator=(const Replay&) = delete;
    Replay(Replay&&) = delete;
    Replay& operator=(Replay&&) = delete;

    void attached(Scheduler& scheduler, Turn turn) override {
        detached();
        if (stopped_)
            return;
        scheduler_ = &scheduler;
        turn_ = std::move(turn);
        base_ = scheduler.now();
        // What the recording holds for this time with the cable in.
        outs_.clear();
        ins_.clear();
        sent_ = delivered_ = 0;
        answers_ = ticks_ = 0;
        std::size_t at = next_;
        for (at += at < records_.size(); at < records_.size() && records_[at].kind != kDetached; at++) {
            (records_[at].kind == kFromConsole ? outs_ : ins_).push_back(at);
        }
        end_ = at;
        tick();
    }

    void detached() override {
        if (!scheduler_)
            return;
        if (!stopped_ && (sent_ < outs_.size() || delivered_ < ins_.size())) {
            std::size_t first = records_.size();
            if (sent_ < outs_.size())
                first = outs_[sent_];
            if (delivered_ < ins_.size())
                first = std::min(first, ins_[delivered_]);
            differ(describe(first) + " was still to come when the cable came out, at " + moment(now()));
        } else {
            cancel();
            next_ = std::min(end_ + 1, records_.size());
        }
        scheduler_ = nullptr;
        turn_ = {};
    }

    void send(ByteSpan frame) override {
        if (!scheduler_ || stopped_)
            return;
        const Picoseconds at = now();
        const std::string what =
            "the console sent a frame of " + std::to_string(frame.size()) + " bytes at " + moment(at);
        if (sent_ == outs_.size()) {
            differ(what + (end_ < records_.size() ? " where the recording has none before " + describe(end_)
                                                  : " and the recording has no more"));
            return;
        }
        const Record& expected = records_[outs_[sent_]];
        const bool same = std::ranges::equal(frame, expected.data);
        if (at != expected.at || !same) {
            differ(what + (same ? "" : ", with other contents,") + " where the recording has " +
                   describe(outs_[sent_]));
            return;
        }
        if (trace_)
            trace_("net: out frame, " + std::to_string(frame.size()) + " bytes, as recorded");
        ++sent_;
        // Its answers are set now, as the recorded network did it: with the router's ticks there are the same events
        // at the same times, so the slices are the recorded run's.
        for (unsigned n = expected.set; n--;) {
            if (const std::size_t in = next_in(answers_, false); in < ins_.size())
                arm(ins_[in]);
        }
    }

private:
    Picoseconds now() const { return asking(*scheduler_, turn_) - base_; }

    static std::string moment(Picoseconds at) { return std::to_string(at) + " ps"; }

    // Which record, never what is in it.
    std::string describe(std::size_t n) const {
        const Record& r = records_[n];
        std::string out = "record " + std::to_string(n + 1) + " (" + kind_name(r.kind) + " at " + moment(r.at);
        if (r.kind == kFromConsole || r.kind == kToConsole)
            out += ", " + std::to_string(r.data.size()) + " bytes";
        return out + ")";
    }

    // In how long the scheduler is at `at` from the cable's going in.
    Picoseconds until(Picoseconds at) const {
        const Picoseconds due = base_ + at;
        const Picoseconds clock = scheduler_->now();
        return due > clock ? due - clock : 0;
    }

    // The next from `at` on that a tick set, or that a frame of the console's did; `at` goes behind it.
    std::size_t next_in(std::size_t& at, bool by_tick) const {
        while (at < ins_.size() && (records_[ins_[at]].set != 0) != by_tick)
            at++;
        return at < ins_.size() ? at++ : at;
    }

    void arm(std::size_t n) {
        events_[n] = scheduler_->schedule(until(records_[n].at), [this, n] { deliver(n); });
        if (turn_.on_alarm_set)
            turn_.on_alarm_set();
    }

    // The router's: it comes at the same moments, and sets what is due before the next.
    void tick() {
        const Picoseconds clock = scheduler_->now() - base_;
        if (sent_ < outs_.size() && records_[outs_[sent_]].at < clock) {
            missing();
            return;
        }
        tick_ = scheduler_->schedule(net::kRouterTick, [this] { tick(); });
        for (std::size_t in = next_in(ticks_, true); in < ins_.size(); in = next_in(ticks_, true)) {
            if (records_[ins_[in]].at > clock + net::kRouterTick) {
                ticks_ = in;  // at a later one
                break;
            }
            arm(ins_[in]);
        }
    }

    void missing() { differ("the console did not send " + describe(outs_[sent_])); }

    void deliver(std::size_t n) {
        events_.erase(n);
        // Its moment has passed by another's: it cannot be sent at its own any more.
        if (sent_ < outs_.size() && records_[outs_[sent_]].at < records_[n].at) {
            missing();
            return;
        }
        ++delivered_;
        if (trace_)
            trace_("net: in  frame, " + std::to_string(records_[n].data.size()) + " bytes, as recorded");
        if (on_frame)
            on_frame(records_[n].data);
    }

    void cancel() {
        if (!scheduler_)
            return;
        for (const auto& [n, id] : events_)
            scheduler_->cancel(id);
        events_.clear();
        if (tick_)
            scheduler_->cancel(std::exchange(tick_, 0));
    }

    void differ(const std::string& why) {
        cancel();
        stopped_ = true;
        if (stop_)
            stop_("network replay differs from the recording: " + why);
    }

    const std::vector<Record> records_;
    const std::function<void(const std::string&)> stop_, trace_;
    Scheduler* scheduler_ = nullptr;
    Turn turn_;
    Picoseconds base_ = 0;
    bool stopped_ = false;
    std::size_t next_ = 0;  // the record of the next time the cable goes in
    // Of this time with the cable in: the records of each way, how far they are, and the record behind them.
    std::vector<std::size_t> outs_, ins_;
    std::size_t sent_ = 0, delivered_ = 0, end_ = 0;
    std::size_t answers_ = 0, ticks_ = 0;          // in ins_: how far those of each kind have been set
    std::map<std::size_t, std::uint64_t> events_;  // by record
    std::uint64_t tick_ = 0;
};

}  // namespace

std::unique_ptr<NetLink> make_net_recorder(std::unique_ptr<NetLink> inside, const std::filesystem::path& file) {
    return std::make_unique<Recorder>(std::move(inside), file);
}

std::unique_ptr<NetLink> make_net_replay(const std::filesystem::path& file,
                                         std::function<void(const std::string& why)> stop,
                                         std::function<void(const std::string& line)> trace) {
    return std::make_unique<Replay>(read(file), std::move(stop), std::move(trace));
}

}  // namespace vitaemu
