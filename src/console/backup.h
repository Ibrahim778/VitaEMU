// A backup of a console's identity made by psp2etoi (github.com/SKGleba/psp2etoi): a folder
// with output.cfg and nvs.bin, and udi.bin if it was made too.
// docs/superpowers/specs/2026-12-24-console-import-design.md has what is in them.
#pragma once

#include <filesystem>
#include <optional>

#include "common/bytes.h"

namespace vitaemu {

struct ConsoleBackup {
    Bytes ps_code, open_psid;  // 16 bytes each
    // What second_loader checks before it grants QA flags, as the console had it.
    struct QaToken {
        Bytes token;      // 0x80 bytes, NVS 0x400
        Bytes signature;  // 0x100 bytes, NVS 0x5A0
        Bytes record;     // 0x20 bytes, SNVS sector 21, not encrypted
    };
    std::optional<QaToken> qa;  // none: the console has no QA flags
};

// Throws FormatError for a folder that is not a whole and undamaged backup of a development kit
// with the board this emulator has. No message has an ID or anything else of the backup in it.
ConsoleBackup read_psp2etoi_backup(const std::filesystem::path& dir);

}  // namespace vitaemu
