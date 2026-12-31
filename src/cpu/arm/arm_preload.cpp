#include "cpu/arm/arm_preload.h"

#include <algorithm>
#include <utility>

namespace vitaemu {

namespace {
constexpr std::uint32_t kLine = 32, kPage = 0x1000;
}

std::vector<std::uint32_t> ArmPreload::lines(std::uint32_t address, std::uint32_t shape, const Page& page) {
    const std::uint32_t length = ((shape >> 18) + 1) * 4;
    const std::uint32_t stride = (shape >> 10 & 0xFF) * 4;
    const std::uint32_t blocks = (shape >> 2 & 0xFF) + 1;
    std::vector<std::uint32_t> result;
    std::uint32_t known = kNone;  // the page asked for last
    std::optional<Addr> base;
    address &= ~3u;
    for (std::uint32_t n = 0; n < blocks; n++) {
        // Without a stride a block begins where the last one ended; with one, that many words and one more behind its
        // start.
        const std::uint32_t from = address + n * (stride ? stride + 4 : length);
        for (std::uint32_t at = 0; at < (from & (kLine - 1)) + length; at += kLine) {
            const std::uint32_t line = (from & ~(kLine - 1)) + at;
            if (line / kPage != known) {
                known = line / kPage;
                base = page(line);
            }
            result.push_back(base ? static_cast<std::uint32_t>(*base | (line & (kPage - 1))) / kLine : kNone);
        }
    }
    return result;
}

void ArmPreload::settle(std::uint64_t now) {
    while (!paused_) {
        if (!active_) {
            if (waiting_.empty())
                return;
            active_ = std::move(waiting_.front());
            waiting_.pop_front();
        }
        for (; active_->next < active_->lines.size(); active_->next++, due_ += each_) {
            if (due_ > now)
                return;
            const std::uint32_t line = active_->lines[active_->next];
            (line == kNone ? counts_.skipped : counts_.asked)++;
            if (line != kNone && ask)
                ask(line, due_);
        }
        counts_.done++;
        active_.reset();
    }
}

void ArmPreload::program(std::vector<std::uint32_t> lines, std::uint32_t space, std::uint64_t now) {
    settle(now);
    if (waiting_.size() == kPlaces) {
        counts_.refused++;
        return;
    }
    if (!has())
        due_ = std::max(due_, now);
    counts_.programmed++;
    waiting_.push_back({std::move(lines), space, 0});
    settle(now);
}

void ArmPreload::flush(std::uint64_t now) {
    settle(now);
    waiting_.clear();
    active_.reset();
    counts_.flushed++;
}

void ArmPreload::pause(std::uint64_t now) {
    settle(now);
    paused_ = true;
}

void ArmPreload::resume(std::uint64_t now) {
    if (!paused_)
        return;
    paused_ = false;
    due_ = std::max(due_, now);
    settle(now);
}

void ArmPreload::kill(std::uint64_t now) {
    settle(now);
    active_.reset();
    settle(now);
}

void ArmPreload::forget(std::optional<std::uint32_t> space, std::uint64_t now) {
    settle(now);
    const auto gone = [&](const Channel& c) { return !space || c.space == *space; };
    std::erase_if(waiting_, gone);
    if (active_ && gone(*active_))
        active_.reset();
    settle(now);
}

void ArmPreload::set_pace(std::uint64_t each, std::uint64_t now) {
    settle(now);
    each_ = each;
}

void ArmPreload::reset() {
    waiting_.clear();
    active_.reset();
    paused_ = false;
    each_ = 1;
    due_ = 0;
    counts_ = Counts();
}

}  // namespace vitaemu
