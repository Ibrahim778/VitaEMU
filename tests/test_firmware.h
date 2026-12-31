// The made-up firmware and keys of tests_m2.cpp, for the other test files.
#pragma once

#include <filesystem>
#include <utility>
#include <vector>

#include "boot/install.h"
#include "boot/loader_image.h"
#include "console/console.h"
#include "console/console_data.h"
#include "console/idstorage.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "firmware/keys_page.h"
#include "machine/stage0.h"
#include "storage/block_device.h"
#include "test_util.h"

namespace vitaemu::testfw {

struct Firmware {
    Bytes second_loader, secure_kernel;  // the loaders' code
    PupImages pup;
};
// With `second_loader` given, that is the second loader's code.
Firmware firmware(const Bytes* second_loader = nullptr);
// A complete .enc image of this code that passes first_loader's checks, made for the
// same common keys as the made-up second loader.
Bytes signed_loader(const Bytes& body);
LoaderKeys loader_keys();
SmiKeys smi_keys();
ConsoleSeeds console_seeds();
const Console& console_a();
const Console& console_b();

// A made-up update: a package of it, the whole file from its packages by number, and the keys that open them.
Bytes update_package(const Bytes& payload, std::uint8_t kind, std::uint64_t part, std::uint64_t total);
Bytes update_file(const std::vector<std::pair<std::uint64_t, Bytes>>& entries);
KeyStore update_keys();

// What the real-firmware tests start from: the 3.65 update installed for console A,
// with these DIP switches on (docs/boot/kbl-param.md). Reads the update and the key
// files; the tests that use it skip without them.
struct RealFirmware {
    KeysPage page;
    MachineKeys keys;
    PupImages pup;
    Console console;
    MemoryBlockDevice dev;
    RealFirmware(const std::filesystem::path& fw, const std::filesystem::path& key_dir,
                 const std::vector<unsigned>& dip_switches = {})
        : page(KeysPage::load(key_dir / "keys_page.txt")),
          keys(machine_keys_from(page)),
          pup(unpack_pup_to_memory(fw / "PSP2UPDAT.PUP", KeyStore::load_sceutils_dir(key_dir))),
          console(console_a()),
          dev(required_sectors(pup)) {
        CHECK(pup.report.failures.empty() && pup.version == 0x03650000);
        for (unsigned n : dip_switches)
            console.set_dip_switch(n, true);
        adopt_firmware(console, pup, smi_keys_from(page), console_seeds_for(pup, console, keys.loader), keys.loader);
        write_firmware(pup, console, keys.loader, dev);
    }
};

}  // namespace vitaemu::testfw
