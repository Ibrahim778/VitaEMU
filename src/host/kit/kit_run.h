// One program of host0: from its start to its end: serves its files, shows its text, says
// how it ended. The connection is its owner's.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "host/kit/kit_files.h"
#include "host/kit/kit_text.h"
#include "hw/devkit/deci4p.h"

namespace vitaemu {

class KitRun {
public:
    // `line`: the text. `note`: what the tool itself has to say.
    using Line = std::function<void(const std::string&)>;
    KitRun(KitFiles files, std::string program, std::vector<std::string> arguments, Line line, Line note);

    // Takes a packet of the kit; gives what to send. The program is started once the kit's
    // file service and its loader are.
    std::vector<Bytes> packet(ByteSpan packet);
    // Asks for the program's end; none: it does not run.
    std::optional<Bytes> kill() const;
    // The kit is not ready yet: ask again after a second. True once for each refusal.
    bool wants_again() { return std::exchange(again_, false); }
    Bytes start() const;
    void flush() { text_.flush(); }

    // The program's own result, or 1 if it did not start or was killed; none: not over yet.
    std::optional<int> result() const { return result_; }

private:
    deci4p::Starter files_there_, loader_there_;
    KitFiles files_;
    const std::string program_;
    const std::vector<std::string> arguments_;
    Line note_;
    KitText text_;
    bool asked_ = false, again_ = false;
    std::optional<std::uint32_t> process_;
    std::optional<int> result_;
};

}  // namespace vitaemu
