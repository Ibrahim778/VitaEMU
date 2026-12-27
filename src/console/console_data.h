// The console data second_loader authenticates before it will boot: the idstorage
// leaves holding the PsCode and OpenPSID, and the syscon's secure storage (SNVS)
// sectors. Layouts: docs/boot/idstorage.md and docs/boot/snvs.md.
#pragma once

#include <cstdint>
#include <map>

#include "common/bytes.h"

namespace vitaemu {

class Console;

// Constants second_loader derives a console's data keys from. They live in its image;
// see boot/image_constants.h for how they are obtained.
struct ConsoleSeeds {
    Bytes slot204_seed;  // 16 bytes: source of slot 0, the key the leaf MAC is stored under
    Bytes snvs_seeds;    // 0x60 bytes: sources of slots 0x502, 0x503 and 0x504
    Bytes snvs_iv;       // 16 bytes
};

// The keys second_loader ends up with. Kept in memory only.
struct DerivedConsoleKeys {
    Bytes leaf_mac_key;  // 16 bytes: slot 0 after the slot 0x204 derivation
    Bytes snvs_data;     // 32 bytes: slot 0x502 (XTS data key in its first 16)
    Bytes snvs_tweak;    // 32 bytes: slot 0x503 (XTS tweak key in its first 16)
    Bytes snvs_cmac;     // 32 bytes: slot 0x504 (CMAC key in its first 16)
};
DerivedConsoleKeys derive_console_keys(const Console& console, const ConsoleSeeds& seeds);

inline constexpr std::size_t kLeafSectionSize = 0x100;
// first16 is the PsCode or the OpenPSID. Returns the 0x100-byte section with its MAC.
Bytes build_leaf_section(ByteSpan first16, const Console& console, const DerivedConsoleKeys& keys);
bool verify_leaf_section(ByteSpan section, const Console& console, const DerivedConsoleKeys& keys);

inline constexpr std::size_t kSnvsSectorSize = 0x20;
inline constexpr std::uint32_t kQaRecordSector = 21;  // what a QA token is checked against
// Stored (encrypted) form of a sector, and back.
Bytes seal_snvs_sector(std::uint32_t index, ByteSpan plain32, const DerivedConsoleKeys& keys);
Bytes open_snvs_sector(std::uint32_t index, ByteSpan stored32, const DerivedConsoleKeys& keys);
// Sector 0 with the given flags and status and its CMAC, in stored form.
Bytes seal_snvs_management(std::uint32_t flags, std::uint32_t status, const DerivedConsoleKeys& keys);
bool snvs_management_ok(ByteSpan stored32, const DerivedConsoleKeys& keys);

// Writes the authenticated leaves and SNVS sectors 0 to 20 into the console. packages holds
// the version of each package that was installed, by type, as an updater records it, and
// boot_digest the SHA-256 it keeps of what it put into the boot banks (empty: not set).
// Sector 21 too, for a console with a QA token (Console::qa_record).
void seal_console_data(Console& console, const ConsoleSeeds& seeds, std::uint32_t firmware_version,
                       const std::map<std::uint32_t, std::uint32_t>& packages = {}, ByteSpan boot_digest = {});

// second_loader's checks as this project understands them, in host code, for tests and
// for diagnosing a console. It shares its formulas with the code that builds the data, so
// it proves consistency, not that the loader agrees; that is known once the loader runs.
struct ConsoleDataReport {
    bool pscode_ok = false, openpsid_ok = false, snvs_management_ok = false;
    std::uint32_t os_version = 0;  // word 0 of SNVS sector 1
};
ConsoleDataReport verify_console_data(const Console& console, const ConsoleSeeds& seeds);

}  // namespace vitaemu
