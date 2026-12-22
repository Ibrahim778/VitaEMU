// The made-up firmware and keys of tests_m2.cpp, for the other test files.
#pragma once

#include "boot/install.h"
#include "boot/loader_image.h"
#include "console/console.h"
#include "console/console_data.h"
#include "console/idstorage.h"
#include "firmware/installer.h"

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

}  // namespace testfw
