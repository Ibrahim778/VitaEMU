// The made-up firmware and keys of tests_m2.cpp, for the other test files.
#pragma once

#include <filesystem>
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

namespace testfw {

struct Firmware {
    vitaemu::Bytes second_loader, secure_kernel;  // the loaders' code
    vitaemu::PupImages pup;
};
// With `second_loader` given, that is the second loader's code.
Firmware firmware(const vitaemu::Bytes* second_loader = nullptr);
// A complete .enc image of this code that passes first_loader's checks, made for the
// same common keys as the made-up second loader.
vitaemu::Bytes signed_loader(const vitaemu::Bytes& body);
vitaemu::LoaderKeys loader_keys();
vitaemu::SmiKeys smi_keys();
vitaemu::ConsoleSeeds console_seeds();
const vitaemu::Console& console_a();
const vitaemu::Console& console_b();

// What the real-firmware tests start from: the 3.65 update installed for console A,
// with these DIP switches on (docs/boot/kbl-param.md). Reads the update and the key
// files; the tests that use it skip without them.
struct RealFirmware {
    vitaemu::KeysPage page;
    vitaemu::MachineKeys keys;
    vitaemu::PupImages pup;
    vitaemu::Console console;
    vitaemu::MemoryBlockDevice dev;
    RealFirmware(const std::filesystem::path& fw, const std::filesystem::path& key_dir,
                 const std::vector<unsigned>& dip_switches = {})
        : page(vitaemu::KeysPage::load(key_dir / "keys_page.txt")),
          keys(vitaemu::machine_keys_from(page)),
          pup(vitaemu::unpack_pup_to_memory(fw / "PSP2UPDAT.PUP", vitaemu::KeyStore::load_sceutils_dir(key_dir))),
          console(console_a()),
          dev(vitaemu::required_sectors(pup)) {
        CHECK(pup.report.failures.empty() && pup.version == 0x03650000);
        for (unsigned n : dip_switches)
            console.set_dip_switch(n, true);
        vitaemu::adopt_firmware(console, pup, vitaemu::smi_keys_from(page),
                                vitaemu::console_seeds_for(pup, console, keys.loader), keys.loader);
        vitaemu::write_firmware(pup, console, keys.loader, dev);
    }
};

}  // namespace testfw
