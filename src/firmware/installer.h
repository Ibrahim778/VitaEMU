// The unpack pipeline: PUP -> packages -> payload images -> SLB2 files -> loader code.
// The directory layout matches sceutils, so results can be compared file for file.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

struct UnpackReport {
    std::vector<std::string> log;       // one line per step taken
    std::vector<std::string> failures;  // one line per item that could not be processed
};

// Writes under `out`:
//   PUP/<entry>                   every entry of the package, as stored
//   PUP_dec/<pkg>.segNN           decrypted package segments
//   PUP_dec/<kind>.bin            payload images, multi-part packages joined in part order
//   SLB2/<file>, SLB2_dec/...     see unpack_slb2
// A package or loader that cannot be decrypted is reported in `failures`; the rest are
// still processed. Throws only when the PUP itself cannot be read or parsed.
UnpackReport unpack_pup(const std::filesystem::path& pup, const std::filesystem::path& out, const KeyStore& keys);

// Writes under `out`:
//   SLB2/<file>                   every file of the SLB2 image, as stored
//   SLB2_dec/<loader>.bin         second_loader and secure_kernel with the factory layer removed (.enc only)
//   SLB2_dec/<file>.segNN         decrypted segments of kernel_boot_loader.self and prog_rvk.srvk
UnpackReport unpack_slb2(const std::filesystem::path& image, const std::filesystem::path& out, const KeyStore& keys);

// The parts of a PUP that go onto a console's storage, decrypted and joined in memory.
struct PupImages {              // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
    std::uint32_t version = 0;  // the PUP's firmware version, e.g. 0x03650000
    // "boot_slb2", "os0", "vs0", "sa0", "pd0": whichever the PUP holds.
    std::map<std::string, Bytes> images;
    // Packages that are not written to storage: firmware for other devices on the board.
    std::vector<std::string> skipped;
    // What the updater adds to vs0 once it is written (firmware/vs0_patch.h), in the order the
    // PUP has them: the tar archives and the lists that are for the model.
    std::vector<Bytes> vs0_tars, vs0_lists;
    // The syscon's packages with the SCE container removed, in the order the PUP has them,
    // one for each board. The blocks inside are still encrypted (firmware/syscon_update.h).
    std::vector<Bytes> syscon_updates;
    // The motion sensor chip's packages with the SCE container removed, by the board type
    // they are for (firmware/motion_update.h).
    std::map<std::uint32_t, Bytes> motion_updates;
    // The version of the program for a development kit's communication processor, which this
    // emulator does not run; 0 when there is none.
    std::uint32_t cp_version = 0;
    // The version of each package that goes onto storage, by the package's type.
    std::map<std::uint32_t, std::uint32_t> package_versions;
    UnpackReport report;
};

// Which console an update's additions to vs0 are taken for.
enum class ConsoleModel : std::uint8_t { Handheld = 1, Television = 2 };

// Payloads are the same bytes unpack_pup writes to PUP_dec. A package that cannot be
// decrypted is reported in `report.failures`. Throws only when the PUP cannot be read.
PupImages unpack_pup_to_memory(const std::filesystem::path& pup, const KeyStore& keys,
                               ConsoleModel model = ConsoleModel::Handheld);

}  // namespace vitaemu
