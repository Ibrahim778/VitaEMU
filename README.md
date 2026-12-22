# VitaEMU

A hardware-level PS Vita emulator: it runs Sony's firmware on emulated chips instead of
reimplementing the operating system. Target firmware is 3.65.

Status: milestone 3, stage 1 of 4, of the [design](docs/superpowers/specs/2026-12-21-vitaemu-design.md).
The firmware tool can unpack an update, create an emulated console, install the update
onto it as an eMMC image, and read the first loader stage back the way the console's
boot ROM does. The machine framework (bus, scheduler, diagnostics) and the Toshiba MeP
core ([docs/hardware/mep.md](docs/hardware/mep.md)) exist and pass their own tests on
hand-assembled programs; no Sony code runs on them yet. That is stage 2.

This repository holds no Sony code, firmware or keys. You supply an update package (PUP)
and a directory of key files (below). An emulated console is generated, not a copy of a
real one; [docs/STANDINS.md](docs/STANDINS.md) lists every place that matters.

## Key files

One directory, named with `--keys` or `VITAEMU_KEYS`, holding:

- the [sceutils](https://github.com/TeamMolecule/sceutils) key files (`keys_external.py`,
  `keys_internal.py`, `keys_proto.py` or `keys.py`), for unpacking;
- `keys_page.txt`, for `install` and `stage0`: open
  https://www.psdevwiki.com/vita/edit/Keys, select everything in the edit box, and save
  it as plain text. It must be the wikitext, not the rendered page.
  [docs/boot/key-material.md](docs/boot/key-material.md) lists what is read from it.

Keep this directory, and every console directory, outside the repository.

## Build

Windows, Visual Studio 2022 (use its bundled CMake, or a developer shell):

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The first configure downloads mbedTLS and miniz.

## vitaemu-fw

```
vitaemu-fw info    <PSP2UPDAT.PUP>
vitaemu-fw unpack  <PSP2UPDAT.PUP> <out-dir> [--keys <dir>]
vitaemu-fw slb2    <slb2-image>    <out-dir> [--keys <dir>]
vitaemu-fw console new <console-dir> [--seed <text>]
vitaemu-fw install <PSP2UPDAT.PUP> --console <dir> (--image <file> | --overlay <file>) [--keys <dir>]
vitaemu-fw stage0  --console <dir> (--image <file> | --pup <PUP> --overlay <file>)
                   [--loader second_loader|secure_kernel] [--out <file>] [--keys <dir>]
```

### An emulated console

```powershell
vitaemu-fw console new D:\vita\console1
vitaemu-fw install PSP2UPDAT.PUP --console D:\vita\console1 --image D:\vita\emmc.img
vitaemu-fw stage0 --console D:\vita\console1 --image D:\vita\emmc.img --out second_loader.bin
```

`console new` writes a directory (it never overwrites one; on Windows, do not name it
`con`):

| File | Contents |
|---|---|
| `console.json` | format, installed firmware, and which parts are generated or missing |
| `keyring.bin` | the console's own key slots, random |
| `idstorage.bin` | the idstorage partition |
| `nvs.bin` | the syscon's storage |
| `scratchpad.bin` | the syscon's scratchpad |
| `smi_key.der` | the key the console signs its own SMI leaf with |

`--seed` makes the console reproducible, for tests.

Consoles are format 2. One made by an earlier build (format 1) is refused: create a new
one and install again. `install` works only with a `second_loader` build it knows
(3.65 TOOL so far), because part of the console's data is derived from constants in
that loader.

`install` personalises both loaders for that console and lays the update out as an eMMC:
idstorage, two boot partitions, two os0, vs0, sa0, and blank user partitions (about
1.2 GiB, stored sparse). With `--overlay` no image is written: the storage is rebuilt
from the PUP each time and only later changes go to the overlay file, which is tied to
that PUP and console.

`stage0` does what the boot ROM does: reads the loader from where the master block
says, removes the console's layer, checks the header's HMAC against its RSA signature,
checks the body's HMAC, and decrypts. Each failure names its step. Another console's
storage fails at the signature step.

The image is in the format sceutils' `emmc_extract.py` reads. Checked by hand on the
3.65 TOOL update (2026-12-21): it lists the 13 partitions, and the extracted os0, vs0,
sa0 and idstorage match what was installed.

`unpack` writes the same layout as sceutils:

| Directory | Contents |
|---|---|
| `PUP/` | every entry of the package, as stored |
| `PUP_dec/` | decrypted package segments, and payload images (`os0.bin`, `vs0.bin`, `sa0.bin`, `boot_slb2-00.bin`, ...) |
| `SLB2/` | the files of the boot partition |
| `SLB2_dec/` | `second_loader.bin` and `secure_kernel.bin` (from the `.enc` images), and the segments of `kernel_boot_loader.self` and `prog_rvk.srvk` |

Not done yet: converting SELFs to ELFs, unpacking ARZL data, extracting the FAT images
to files, formatting the blank partitions, applying the `vs0_tarpatch` and `vs0_chmod`
packages, and installing firmware for the other chips on the board (those packages are
listed as skipped).

## Tests

```powershell
ctest --test-dir build -C Release --output-on-failure
```

Tests on Sony's files compare the tool's output with an existing sceutils extraction and
run the real update through install and stage 0. They run when these are set, and are
skipped otherwise:

- `VITAEMU_KEYS`: the key directory above
- `VITAEMU_FW_365`: a folder holding `PSP2UPDAT.PUP` and its sceutils output (`PUP`, `PUP_dec`, `SLB2`, `SLB2_dec`, `tools_py3`)
- `VITAEMU_FW_400`: a folder holding a raw `slb2` image with `extracted\slb2`, `decrypted\slb2` and `tools_py3`
