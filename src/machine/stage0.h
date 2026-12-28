// Stage 0, machine form: leaves the Cmep machine as the first loader (a ROM this
// project does not have) leaves it when it jumps into a loader. docs/boot/stage0.md.
#pragma once

#include <vector>

#include "boot/loader_image.h"
#include "common/bytes.h"
#include "console/console.h"
#include "firmware/keys_page.h"
#include "machine/cmep_machine.h"

namespace vitaemu {

// The key material that is the same in every console.
struct MachineKeys {
    LoaderKeys loader;             // slots 0x208-0x20D and the RSA moduli (slots 0x700 on)
    std::vector<Bytes> rom_slots;  // slots 0x300, 0x301, ...: as many as are known
    Bytes slot_605;
    Bytes smi_modulus;                // SCE's, 256 bytes, big-endian
    SysconKeyset syscon_b, syscon_f;  // the syscon model's handshake keys (keysets 0xB and 0xF)
};
MachineKeys machine_keys_from(const KeysPage& page);

// A 2048-bit RSA modulus with its most significant byte first, whichever way round it
// was given: a modulus is odd and has its top bit set. Throws FormatError when both
// ends fit both descriptions, or neither does.
Bytes modulus_big_endian(ByteSpan modulus);

struct Stage0Inputs {
    const Console& console;
    const MachineKeys& keys;
    const LoadedLoader& loader;  // from run_stage0, which made first_loader's checks
    // second_loader only: put the console's SMI modulus where SCE's is (STANDINS 6).
    bool swap_smi_modulus = false;
};

// Throws FormatError when the loader does not fit, a key has the wrong size, or the
// SMI modulus is not found exactly once. The machine is not changed in that case.
void machine_stage0(CmepMachine& machine, const Stage0Inputs& in);

// first_loader's second load, after the ARM side has reset the Cmep (psp2
// security/first_loader/boot.c, the `bootMode & 1` branch): the image is taken from
// memory at the address in the ARM's mailbox word, checked as on the first start, and
// left at 0x40000 with its keys; the boot parameters in slot 0x501 are kept and marked.
// Needs the machine as machine_stage0 and a Cmep reset left it: fuses and ROM in the
// keyring. Throws FormatError or Stage0Error and leaves the machine untouched if there
// is no posted address, no image there, or the image fails a check.
void machine_stage0_reload(CmepMachine& machine, const MachineKeys& keys);

// Replaces `from` (256 bytes) in `image` with `to`, or the byte-reversed `from` with
// the byte-reversed `to`. There must be exactly one match in all, or FormatError;
// the message holds no bytes of either. Returns true when it was the reversed form.
bool swap_smi_modulus(Bytes& image, ByteSpan from, ByteSpan to);

}  // namespace vitaemu
