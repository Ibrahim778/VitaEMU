// Putting a firmware update onto a console's storage, and reading the loader back
// the way the Cmep's first loader does (stage 0).
#pragma once

#include <filesystem>
#include <functional>
#include <string>

#include <array>
#include <vector>
#include "boot/image_constants.h"

#include "boot/loader_image.h"
#include "console/console.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "storage/block_device.h"
#include "storage/emmc_layout.h"

namespace vitaemu {

struct InstallResult {
    MasterBlock layout;
    std::vector<std::string> log;
    Bytes content_digest;  // SHA-256 over what was written (a formatted partition by its table entry)
};

// Takes sa0 and pd0, whichever `data` holds, into an update without them. Sony has the fonts ("systemdata") and what
// a factory puts on a shop console ("preinst") in packages of their own. Throws FormatError when it has neither.
void add_system_data(PupImages& pup, PupImages data);

// The size of device this firmware needs, in sectors.
std::uint32_t required_sectors(const PupImages& pup);

// The one-time part of an installation: records the firmware version in the console
// (SMI leaf, the syscon's version sectors) and gives it the update's syscon firmware and
// motion sensor chip, if there are any for its boards. Call before write_firmware.
void adopt_firmware(Console& console, const PupImages& pup, const SmiKeys& keys, const ConsoleSeeds& seeds,
                    const LoaderKeys& loader);

// Puts the program of this decrypted package into the console's motion sensor chip. The
// chip's calibration stays; where it has none, it gets ours. FormatError for a bad package.
void give_motion_chip(Console& console, ByteSpan package);

// The constants this update's second_loader derives console keys from. The loader is
// decrypted the way stage 0 does it. Throws FormatError for a loader build the
// emulator does not know (boot/image_constants.h), before anything is written.
ConsoleSeeds console_seeds_for(const PupImages& pup, const Console& console, const LoaderKeys& keys);
ConsoleSeeds console_seeds_for(const PupImages& pup, const Console& console, const LoaderKeys& keys,
                               const std::vector<KnownImage>& table);

// The boot banks as Sony's updater leaves them, or as VitaEMU wrote them before 2026-12-27: the
// personalised loader over the update's .enp file, and the banks' two words in the master
// block the other way round. Both start. An overlay file goes with the one it was made over.
enum class BootBanks { Updater, Former };

// Writes the master block, the boot partition with both loaders personalised for this
// console, the system partitions and the console's idstorage. Reads the console and
// never changes it, so the same storage can be rebuilt from the PUP at any time.
// Throws FormatError when the PUP lacks a boot partition or a loader, or the loader is
// longer than the first loader reads.
InstallResult write_firmware(const PupImages& pup, const Console& console, const LoaderKeys& keys, BlockDevice& dev,
                             BootBanks banks = BootBanks::Updater);

// What the updater adds to vs0 (PupImages' archives and lists), put on every vs0 partition the
// master block names; write_firmware leaves vs0 as the packages have it. As the updater does
// it: in the order of the list, dated as the list says, and a directory that is there stays as
// it is. Returns a line for each partition, none when the update adds nothing. Doing it again
// changes nothing. FormatError for a bad archive or list, and for a listed file that no archive
// has, before anything is written.
std::vector<std::string> apply_vs0_patches(const PupImages& pup, BlockDevice& dev);

// Writes a complete eMMC image file. The image is built beside `path`; `before_commit`
// runs once it is complete (the place to save the console), and only then does it take
// the place of whatever was at `path`. If anything throws, the old file is untouched.
InstallResult install_image(const PupImages& pup, const Console& console, const LoaderKeys& keys,
                            const std::filesystem::path& path, const std::function<void()>& before_commit);

// The whole of `install --image`: works out the console data for this firmware,
// builds the image, and only then saves the console to `console_dir` and replaces
// `image`. A loader build whose constants are not known is refused before anything
// changes, in memory or on disk.
InstallResult install_console_image(Console& console, const std::filesystem::path& console_dir, const PupImages& pup,
                                    const LoaderKeys& keys, const SmiKeys& smi, const std::filesystem::path& image);

// Identifies installed storage and the console it was made for: everything
// write_firmware wrote, and the console's fingerprint. An overlay file is tied to it.
Bytes base_fingerprint(const InstallResult& installed, const Console& console);

// The overlay of an installed console over its storage, rebuilt from the PUP. Throws
// std::runtime_error when the console has another firmware or there is no such file,
// FormatError when the overlay was made for other storage.
std::shared_ptr<BlockDevice> open_overlay(const PupImages& pup, const Console& console, const LoaderKeys& keys,
                                          const std::filesystem::path& file);

enum class LoaderName { SecondLoader, SecureKernel };

// Stage 0. SecondLoader is read from the sectors the master block names, as the first
// loader reads it; SecureKernel from the active boot partition by name, as
// second_loader does later. Throws FormatError when the storage is not a usable
// image, Stage0Error when a check on the loader fails.
LoadedLoader run_stage0(BlockDevice& dev, const Console& console, const LoaderKeys& keys,
                        LoaderName which = LoaderName::SecondLoader);

// The removable-media key seed read from os0:sm/rmauth_sm.self on an installed eMMC image,
// decrypted with `keys` (firmware/card_seed). Throws when the image has no os0, no
// rmauth_sm.self there, or no key fits. The only key material it yields is these 32 bytes,
// which an emulated genuine card needs; they never belong in the repo, a log, or output.
std::array<std::uint8_t, 32> rmauth_seed_from_emmc(BlockDevice& emmc, const KeyStore& keys);

}  // namespace vitaemu
