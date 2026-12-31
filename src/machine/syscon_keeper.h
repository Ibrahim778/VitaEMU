#pragma once
#include <optional>

#include "hw/syscon/ernie_board.h"

namespace vitaemu {

// Says when the syscon's memory is to be kept while the console runs, so that a run that is killed loses nothing: the
// first setup's end is there, and without it the console asks for everything again. Its clock alone is no change, as it
// goes on from any moment that was kept.
class SysconKeeper {
public:
    // To be asked now and then with what the syscon holds. The firmware may be in the middle of writing, so
    // a change counts once it is the same twice.
    bool wants(const ErnieBoard::Memory& now) {
        const bool settled = seen_ && same(*seen_, now);
        seen_ = now;
        if (!settled || (kept_ && same(*kept_, now)))
            return false;
        kept_ = now;
        return true;
    }

private:
    static bool same(const ErnieBoard::Memory& a, const ErnieBoard::Memory& b) {
        return a.nvs == b.nvs && a.scratchpad == b.scratchpad;
    }
    std::optional<ErnieBoard::Memory> seen_, kept_;
};

}  // namespace vitaemu
