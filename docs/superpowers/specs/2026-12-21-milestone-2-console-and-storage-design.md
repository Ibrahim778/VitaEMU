# Milestone 2: console identity, eMMC image, stage 0 loader check

Date: 2026-12-21. Status: approved 2026-12-21 and built. Results and stand-ins: `docs/STANDINS.md`, `docs/boot/key-material.md`. Parent design:
`2026-12-21-vitaemu-design.md`. References: `docs/boot/key-material.md`,
`docs/boot/idstorage.md`, `docs/hardware/cmep-keyring.md`, `docs/hardware/bigmac.md`,
`docs/hardware/ernie.md`.

## Intent

Milestone 1 can take a PUP apart. Milestone 2 turns that into something a machine can
boot from: an emulated console with its own identity, and storage holding the firmware
the way a console's eMMC holds it. It ends with host code doing first_loader's job on
that storage and getting back the exact bytes of `second_loader`, which is the input
milestone 3's Cmep core will run.

## Goals

- Create a console: its per-console key slots, its idstorage, its syscon NVS.
- Install a PUP onto that console as an eMMC image, with the two loaders personalised
  for it (`.enc` to `.enp`).
- Offer the same storage straight from a PUP, with no image file written first.
- Stage 0: read the loader the way first_loader does, run every check first_loader
  runs, and return the plain loader with the keyring state first_loader leaves.
- Read the common key material from the user's files, never from the repository.

## Non-goals

- Running any guest code. No CPU, no bus, no devices.
- Formatting empty user partitions (ur0, ux0, vd0, tm0, ud0). They are created at
  their sizes and left blank.
- The encrypted SNVS wire protocol and the eMMC crypto block; both belong to the
  devices in milestone 3.
- ConsoleId and OpenPSID certificate leaves. Their protection is not documented in
  what we hold; milestone 3's design reads it from psp2.

## Anti-goals

- Key, seed, IV or modulus values in the repository, tests, logs or error messages.
- A console directory that silently works on a real console's data without saying
  which parts are generated.
- Stand-ins that are not written down.

## Constraints

- Same toolchain and dependencies as milestone 1 (C++20, MSVC, mbedTLS, miniz).
- Tests that need Sony files or key files skip when the environment variables are
  unset.
- The console directory lives outside the repository; `.gitignore` already excludes
  firmware and key patterns and gains the console file names.

## Approaches

1. **Import a real console.** No stand-in, but needs a matching dump of idstorage,
   keyring slots and NVS from one console.
2. **Generated identity with one recorded stand-in** (chosen by the user). Everything
   per-console is invented. second_loader checks Sony's RSA signature on the SMI
   leaf, which an invented console cannot satisfy, so that one check gets a stand-in.
3. **Both**, import as the main path. Most work; rejected for now.

The stand-in, my call: the console gets its own RSA-2048 key pair and signs its own
SMI leaf. When stage 0 places `second_loader` in Cmep memory (milestone 3), it
replaces Sony's SMI modulus in the image with the console's, found by exact match
against the value in the user's key file. The guest's own verification code then runs
unchanged and passes. This is better than forcing the result of the check, because
every instruction still executes; it is the single place guest bytes are altered, and
it is recorded in `docs/STANDINS.md`. If the modulus is not found exactly once, stage 0
refuses to continue. Milestone 2 builds the leaf and the key pair; milestone 3 applies
the replacement.

The file layout keeps import possible later: a console is a directory of plain files,
so a real dump can be dropped in and the stand-in switched off.

## Design

### Key material (`src/firmware/keys`)

`KeyStore` gains a second loader: the saved wikitext of the psdevwiki "Keys" page. The
parser walks `==`-style headings and the `<pre>` block under each, accepts hex with or
without spaces, and ignores trailing `<- comment` text. It exposes items by name:

- common slots `0x208`-`0x20D` (both published sets), the `0x300` block as slots
  `0x300`-`0x3FF` of 32 bytes each, `0x605`, the `0x700` RSA moduli;
- seeds for slots 8, 9 and `0x20`; IVs for the slot 8 and slot 9 layers; the six
  per-revision loader key IVs; the loader body IV; the stored-HMAC IV;
- the SMI modulus, SMI seeds and IVs;
- syscon handshake keysets `0xB` and `0xF`.

A missing item is an error naming the item and the page section expected, never the
bytes. The file is found as `keys_page.txt` (my call) in the `--keys` directory.

### Console (`src/console`)

A console is a directory:

| File | Contents |
|---|---|
| `console.json` | profile (`dev`), creation time, which parts are generated, format version |
| `keyring.bin` | per-console slots `0x200`-`0x207`, `0x20E`-`0x217`, `0x600`-`0x602`, `0x606`, `0x607`, 32 bytes each, random |
| `idstorage.bin` | the 512 KiB partition |
| `nvs.bin` | syscon NVS, logical (unencrypted) content, 0xC20 bytes |
| `smi_key.der` | the console's RSA private key for the SMI stand-in |

`console new <dir>` creates one. Random values come from the host's secure random
source; a `--seed` option makes creation reproducible for tests.

idstorage: 32-sector mapping table, leaves all `0xFF` except: 0x000-0x03F and
0x050-0x07D and 0x07F zero as documented; 0x080 the SMI leaf; 0x115 product type
`PDEL100000010000`; 0x116-0x11C the documented values for a fat console. Leaves
0x040-0x04F and 0x07E are present and zero, and `console.json` lists them as "not
generated".

SMI leaf: magic, version 1, minimum firmware in both places set to the installed PUP's
version (written by `install`; `0x03650000` for 3.65), zero padding; payload area
inner-encrypted, signature (PKCS#1 v1.5, SHA-256 over bytes 0-0xFF at that point)
made with `smi_key.der`, then payload and signature areas outer-encrypted. Keys derive
from the console's slot `0x213` with the SMI seeds and IVs from the key file. The
function is tested by running the documented decryption steps over its output.

NVS: all `0xFF`, with the documented defaults (0x480 = 1, 0x4C4 = 0). SNVS sectors
hold logical content: management data (initialised, no manufacturing mode) and the
version sector with the installed version in the four version words. The host syscon
model encrypts on the wire in milestone 3.

### Storage (`src/storage`)

`BlockDevice`: `read(lba, count, out)`, `write(lba, count, in)`, `sector_count()`.
Three implementations:

- `FileBlockDevice`: an image file.
- `MemoryBlockDevice`: for tests.
- `OverlayBlockDevice`: a read-only base plus a sparse copy-on-write file of changed
  sectors. Direct-from-PUP is this over a base built in memory from the PUP.

`EmmcLayout` builds and parses the master block exactly as sceutils
`emmc_extract.py` reads it: 0x200 bytes, magic `Sony Computer Entertainment Inc.`,
version 3, size in sectors, 0x11-byte partition entries from 0x50 (offset, size, code,
type, active, flags), boot signature `0xAA55`.

Partitions written, in this order: idstorage (code 1, raw), SLB2 active and inactive
(code 2, raw; both hold the same image), os0 active and inactive (3, FAT16), vs0 (4,
FAT16), vd0 (5), tm0 (6), ur0 (7), ux0 (8), ud0 (0xB), sa0 (0xC, FAT16), pd0 (0xE).
Sizes: each PUP-supplied partition is at least the size of its image, rounded up to
1 MiB; blank ones get fixed sizes chosen by the builder for a 4 GiB device. Blank
partitions are zero-filled and sparse in the file.

Stored unencrypted. Whether a real eMMC is encrypted at rest through the crypto block
is open and is milestone 3's question; `BlockDevice` sits below that either way.

### Install (`vitaemu-fw install <pup> --console <dir> --keys <dir> [--image <file>]`)

1. Unpack and decrypt the PUP in memory (milestone 1 code).
2. Take `boot_slb2`, personalise `second_loader.enc` and `secure_kernel.enc` into
   `.enp` entries, and rebuild the SLB2 with the same entry order, names and
   alignment as the input. If the input SLB2 already holds `.enp` entries they are
   replaced by the newly personalised ones.
3. Lay out the partitions, copy `os0`, `vs0`, `sa0`, `pd0` images where the PUP has
   them, and write the console's idstorage.
4. Update the console's SMI leaf and NVS version sector to the PUP's version.

Without `--image`, the same steps produce the in-memory base for `OverlayBlockDevice`
and nothing but the overlay file is written.

Personalise: slot 8 = AES-256-ECB encryption of the slot-8 seed under the console's
slot `0x206`; AES-128-CBC encrypt, with its first 16 bytes and the slot-8 IV, the
`body size + 0x1E0` bytes from offset 0xE0. Everything else is copied unchanged.

Devkit-only packages (CP firmware, touch, motion, syscon) are not installed anywhere;
`install` lists them as skipped.

### Stage 0 (`src/boot/stage0`)

`Stage0Result run_stage0(BlockDevice&, const Console&, const KeyStore&)`:

1. Parse the master block, pick the active SLB2 partition, find `second_loader.enp`.
2. Check the header limits first_loader checks.
3. Derive slot 8, remove the personalisation layer.
4. Derive slot `0x20` from slot `0x344`; HMAC-SHA256 over the header; verify the RSA
   signature with the first `0x700` key and the PKCS#1 layout first_loader expects.
5. Derive slots `0xA`-`0xF` from the metadata seeds under slot `0x208 + revision`,
   trying both published sets and keeping the one whose result makes step 6 pass.
6. Decrypt the stored HMAC with slot `0xA`, compare with HMAC-SHA256 of the encrypted
   body.
7. Decrypt the body; compare its SHA-256 with the digest at 0x20 (a check first_loader
   does not make; ours is free and catches a bad key file).
8. Return the body, the header's key revision, and a `KeyringState`: slot values and
   the protection flags first_loader leaves (per `docs/hardware/cmep-keyring.md`).

Each failed check is a distinct error that names the step. `vitaemu-fw stage0
--console <dir> --keys <dir> [--image <file> | --pup <file>] [--out <file>]` runs it.
The same function loads `secure_kernel.enp` when asked by name.

## Acceptance

- `emmc_extract.py` on an installed image lists the partitions above and extracts
  `os0`, `vs0`, `sa0`, `slb2` and `idstorage` byte-identical to what went in.
- Stage 0 on the installed 3.65 image returns bytes identical to
  `3.65-TOOL\SLB2_dec\second_loader.bin`, and likewise `secure_kernel.bin`; steps 4
  and 6 pass on Sony's own images, which proves the common key material is right.
- The same through direct-from-PUP, with only an overlay file created.
- Two consoles made from different seeds produce different `.enp` bytes for the same
  PUP, and each one's image fails stage 0 under the other console at step 4.
- A corrupted body, header, or key file fails at the step that should catch it.
- With no key files and no firmware, the suite passes with those tests skipped;
  everything else (layout, idstorage, SMI round trip, overlay, parser on a synthetic
  page) runs on made-up data.

## Risks and open points

- The Keys page labels the slot 8/9/0x20 seeds and IVs "Proto". Steps 4 to 6 on real
  images confirm the 0x20 seed and the loader IVs. The slot 8 seed and IV are only
  self-consistent until a real first_loader ROM runs; if they are wrong for retail,
  installed images need re-personalising then.
- If the RSA or HMAC check fails on Sony's images with the published values, stage 0
  reports it and the check that failed becomes a recorded stand-in rather than being
  skipped silently.
- second_loader may check more of idstorage than the SMI leaf. Found in milestone 3,
  each such case either gets generated data or its own recorded stand-in.

## Settled after the builder check

Where this section and the text above differ, this section holds. Items marked
"my call" were decided by the author, not the user.

Storage and layout:

- Partition size is the larger of the image and the volume size its boot sector
  declares (os0 16 MiB, vs0 256 MiB, sa0 96 MiB on 3.65), SLB2 4 MiB. Blank
  partitions: FAT16 type for all but ux0, which is exFAT type; unverified, my call.
- Unused master block entries are all zero. The first partition starts at sector
  0x200, flags are 0, exactly one of each SLB2 and os0 pair is active, and both os0
  copies hold the image (my calls).
- The master block also carries the loader location first_loader reads (offset and
  count at 0x30) and the boot-bank fields second_loader reads. Stage 0 follows those
  fields, as first_loader does, instead of searching by name. Field offsets come from
  psp2's `mbr.h` when the plan is written.
- "Byte-identical" for an extracted partition means the image-length prefix matches
  and the rest is zero. The `emmc_extract.py` check runs on a layout with a small ux0
  and is a manual step, not a CTest test; a C++ parser test covers the same ground.
- No SLB2 rebuild: `.enp` and `.enc` are the same size, so the personalised bytes
  overwrite the `.enp` entry in place. A size mismatch is an error.
- This PUP has no pd0 payload; pd0 is blank. `vs0_chmod` joins the skipped list.

Stage 0:

- The header HMAC covers 0x00 to 0x1C0. The RSA key is `0x700 + 8 * signature
  revision`; the slot 0x603 mask is treated as all keys allowed and recorded as such.
- The body limit is psp2's rule (`body + header` below 0x1BC00), and `slsk.cpp` is
  brought in line.
- Signature layout is standard PKCS#1 v1.5 with SHA-256, exponent 65537; Sony's
  images confirm or refute it. Whether mode 0x301 fills 16 or 32 bytes of slot 0x20
  is settled the same way.
- Slots 0xB to 0xF and the protection flags are returned but marked unverified;
  nothing in this milestone can test them.
- Which check catches what: body damage, step 6; bytes 0x18-0x1BF or the signature,
  step 4; bytes 0x00-0x17, step 2 or 4; the wrong 0x208 set, step 6.
- If step 4 or 6 fails on Sony's own images with the published values, that is a
  failed acceptance to bring back to the user, not an automatic stand-in.

Console:

- The console directory is authoritative for idstorage and NVS. `install` copies
  idstorage into the image and updates the console's SMI leaf and NVS in both modes;
  "only the overlay is written" refers to storage. Reinstalling sets the minimum
  firmware to the new PUP's version (my call).
- Leaves 0x000-0x007 and their copy hold PSP certificates we do not have; they are
  zero and listed as "not generated", as are 0x116 and 0x118. Leaves map
  sequentially from sector 32.
- `nvs.bin` is 0xB60 bytes, the part the SoC can reach.
- SNVS management data is stored as plain fields with no CMAC; its on-wire form is
  milestone 3's.
- Whether the SMI outer layer is one CBC chain over 0x80-0x1FF is read from psp2
  (`slb2.c` decrypts 0x180 bytes in one call, so: one chain).

Code changes the plan must include: AES-ECB, HMAC-SHA256, RSA sign/verify/keygen and
a seedable generator in `crypto`; an in-memory unpack path in `installer`; a Keys page
loader that works without sceutils files; `.gitignore` entries for `keys_page.txt`,
`*.der`, `console.json` and console `*.bin` files. Directory names follow this
document, not the parent design.

Accepted limit: the slot 8 seed and IV are proven only self-consistent here.

## Left to the builder

- Sizes of the blank partitions; JSON library or hand-written writer for
  `console.json`; overlay file format; test names.
- Whether `Console` keeps secrets in memory in a wiping container.
