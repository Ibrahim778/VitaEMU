# Milestone 5, stage 1: the syscon's flash image from the update. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the
> main session (the user's decision). No implementer or reviewer agents and no advisor
> calls; the final whole-branch review is done in the session too. Subagents only for
> work that can really run in parallel. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** the 3.65 update's syscon packages are read, decrypted with the key named in the user's
key file, checked against their own SHA-1, and turned into the 256 KiB flash image of board
`0x00416000`. Nothing runs it yet.

**Architecture:** the key page gets one more accessor. A new file, `syscon_update`, knows the
package format and knows nothing of update files or key pages. The unpacker keeps the packages it
now throws away. One new command of `vitaemu-fw` shows the result.

**Tech Stack:** C++20, MSVC, mbedTLS (already linked), the existing `KeysPage`, `KeyStore`, `Pup`.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-5-syscon-design.md` (waiting for
approval). Format: `Research/wiki/syscon-update.wiki`. Evidence:
`Research/m5-syscon-research.md`.

Helper scripts, in the session's scratchpad `$S`: `bt.sh <test>...` builds Debug and runs the named
tests side by side; `full.sh` builds and runs the whole suite with firmware.

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents, logs,
  tests, commit messages or chat. Versions, board numbers, block numbers and sizes may be shown.
- No tool or test writes a decrypted syscon image to disk, or prints any of its bytes.
- The update key comes from the user's `keys_page.txt`, by heading. Not from psp2.
- psp2 and the wiki are read for facts, never copied.
- The next free number in `docs/STANDINS.md` is 83.
- Branch `syscon`, from `master` once `emmc-arm` is merged. Commit at the end of each task; never push.
- The suite passes with and without `VITAEMU_FW_365` and `VITAEMU_KEYS`.

## The package, as the tests and the code use it

Seen in all four packages of 3.65. A run of packets, each starting with: type (1 byte), offset of its
data (1 byte), data size (2 bytes, **most significant first**). Everything else is little-endian.

| Type | Contents | Length |
|---|---|---|
| `0x01` | `+4` firmware version, `+8` hardware info; data size 0 | `0x10` |
| `0x02` | `+4` 0, `+8` firmware type (1); data size 0 | `0x10` |
| `0x10` | `+4` block number, `+8` data size again (`0x400`), data at `+0x10` | `0x410` |
| `0x20` | `+4` SHA-1, 20 bytes; data offset `0x18`; data size 0 | `0x18`, the end of the file |

- Order: `0x01`, `0x02`, the blocks, `0x20`. Block number times `0x400` is the flash address.
- Only the data of `0x10` packets is encrypted: AES-128-CBC, **one chain over all blocks in file
  order**. The SHA-1 is of the decrypted blocks, joined in file order.
- Flash address `0xF00` holds the hardware info, then the version. Both equal packet `0x01`'s.

## Review Focus

1. **A `key:` line in a section other than these.** The page's other sections parse exactly as
   before: the parser itself does not change, only the lookup does. (Task 1)
2. **"Ernie Updater" is not "Ernie Update".** The page has headings of both kinds with different
   keys. (Task 1)
3. **The wrong key, or a damaged package:** an error naming the board and the heading to look at. No
   partly decrypted block is returned. (Task 2)
4. **A made-up block number**, such as `0xFFFFFFFF`, must be refused before it is multiplied or
   used as an address. (Tasks 2 and 3)
5. **An update with packages for boards without a key here** (PS TV, slim): they are listed as not
   checked, and `install` and `run` go on as today. (Task 4)

## Files

| File | Change |
|---|---|
| `src/crypto/crypto.{h,cpp}` | `sha1` |
| `src/firmware/keys_page.{h,cpp}` | `syscon_update_key` |
| `src/firmware/syscon_update.{h,cpp}` | new: the package and the flash image |
| `src/firmware/installer.{h,cpp}` | `PupImages::syscon_updates` |
| `tools/vitaemu-fw/main.cpp`, `README.md` | the command `syscon` |
| `tests/tests_syscon_update.cpp` | new; registered as `register_syscon_update_tests` in `tests/test_util.h` and `tests/tests.cpp` |
| `tests/tests_m2.cpp` | SHA-1, the key page, the unpacker |
| `CMakeLists.txt` | the two new sources, the new tests in the list |
| `docs/boot/key-material.md`, `docs/hardware/ernie.md`, `docs/STANDINS.md` | see the tasks |

---

### Task 1: SHA-1, and the update key by name

**Files:** Modify `src/crypto/crypto.{h,cpp}`, `src/firmware/keys_page.{h,cpp}`,
`docs/boot/key-material.md`, `CMakeLists.txt`. Test: `tests/tests_m2.cpp`.

**Interfaces:**
- Consumes: `KeyIv` (`firmware/keys.h`), `KeysPage::get`, `parse_line`.
- Produces:

```cpp
Bytes sha1(ByteSpan data);  // 20 bytes. Only for formats that ask for it

// KeysPage. The key and IV a syscon update for this board is encrypted with. `hardware_info`
// as in the package, e.g. 0x00416000. Throws KeyError when the page lacks it, or when this
// project knows no heading for the board.
KeyIv syscon_update_key(std::uint32_t hardware_info) const;
```

- [ ] **Step 1: Write the failing tests.**

`sha1_vectors` (FIPS 180 examples):

```cpp
CHECK(sha1(text("abc")) == hex("a9993e364706816aba3e25717850c26c9cd0d89d"));
CHECK(sha1({}) == hex("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
CHECK(sha1(Bytes(1000000, 'a')) == hex("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
```

`synthetic_keys_page` gets three sections of level 3, the first a decoy, in the page's own form
(a `<pre>` block with the lines `key: <32 hex digits>` and `iv : <32 hex digits>`):

| Heading | key | iv |
|---|---|---|
| `Ernie Updater AES128CBC Key 0x10/0x30/0x31/0x40/0x41 (PHAT)` | `ramp(16, 0x11)` | `ramp(16, 0x12)` |
| `Ernie Update AES128CBC Key 0x10/0x30/0x31/0x40/0x41 (PHAT)` | `ramp(16, 0x13)` | `ramp(16, 0x14)` |
| `Ernie Update AES128CBC Key 0x60 (PHAT)` | `ramp(16, 0x15)` | `ramp(16, 0x16)` |

`keys_page_syscon_update` (new), on the page with either kind of line end:

```cpp
for (std::uint32_t board : {0x00102603u, 0x00301000u, 0x00311000u, 0x00401000u, 0x00415200u, 0x00416000u}) {
    const KeyIv k = page.syscon_update_key(board);
    CHECK(k.key == ramp(16, 0x13) && k.iv == ramp(16, 0x14));
}
CHECK(page.syscon_update_key(0x00601000).key == ramp(16, 0x15));
CHECK(page.syscon_update_key(0x00601000).iv == ramp(16, 0x16));
CHECK(throws<KeyError>([&] { page.syscon_update_key(0x00703030); }));  // PS TV: no heading known here
CHECK(throws<KeyError>([&] { page.syscon_update_key(0x00823000); }));  // slim
CHECK(throws<KeyError>([&] { page.syscon_update_key(0x01416000); }));  // the top byte counts too
```

`keys_page_errors`, added: with the first *Update* section omitted, the message for `0x00416000` contains
`syscon update key` and the heading, and `!has_hex_run(message)`; the `0x60` key is still there. A page
whose `key:` value has 30 digits gives a `KeyError` without a hex run.

`keys_page_real`, added: for `0x00416000` and `0x00601000`, key and IV are 16 bytes each, and the two
keys differ.

- [ ] **Step 2: Run them**: `bash $S/bt.sh sha1_vectors keys_page_parse keys_page_syscon_update keys_page_errors keys_page_real`.
  Expected: compile errors for `sha1` and `syscon_update_key`.

- [ ] **Step 3: Implement.** `sha1` uses `mbedtls_sha1`. For the page, do **not** touch `parse_line`: a
  line such as `key: ...` already arrives whole in `Line::label`, because its first word is not hex.
  Add a helper beside `labelled_line`,
  `Bytes named_value(const Sections&, const std::string& section, const std::string& name)`: the first
  line whose label is `name`, optional spaces, `:`; the value is `parse_line(rest).hex`. Two items for each
  heading go through `add`, named `syscon update key (<family>)` and `syscon update IV (<family>)`, where the
  family is the heading's own text, `0x10/0x30/0x31/0x40/0x41` or `0x60`. The board's family is
  `hardware_info >> 16`.

- [ ] **Step 4: Run them again.** Expected: PASS; `keys_page_real` with `VITAEMU_KEYS` set.

- [ ] **Step 5: Documents.** `key-material.md`: a row in each of its two tables. Item "Syscon update key and
  IV", used by "the syscon's firmware (milestone 5)", not per console, with both headings, and a
  note that the "Ernie Updater" headings are something else.

- [ ] **Step 6: Commit** `Key page: the syscon update key; SHA-1`

### Task 2: the package

**Files:** Create `src/firmware/syscon_update.{h,cpp}`, `tests/tests_syscon_update.cpp`. Modify
`tests/test_util.h`, `tests/tests.cpp`, `CMakeLists.txt`.

**Interfaces:**
- Consumes: `sha1` (Task 1), `aes_cbc_decrypt`, `KeyIv`, `FormatError`, `KeyError`.
- Produces:

```cpp
// The syscon's firmware as an update carries it: packets, each block of flash encrypted.
namespace vitaemu {

inline constexpr std::size_t kSysconBlockSize = 0x400;

struct SysconUpdateHeader {
    std::uint32_t version = 0;        // e.g. 0x0100060D
    std::uint32_t hardware_info = 0;  // the board it is for, e.g. 0x00416000
    std::uint32_t firmware_type = 0;  // 1 on every board this project knows
};
struct SysconUpdate {
    SysconUpdateHeader header;
    std::map<std::uint32_t, Bytes> blocks;  // decrypted, by block number
};

// What the package says of itself. Needs no key. Throws FormatError.
SysconUpdateHeader syscon_update_header(ByteSpan package);

// Decrypts every block and compares the package's SHA-1. Throws FormatError when it is not laid
// out as a package, KeyError when the checksum does not match (the wrong key, or damage).
SysconUpdate decrypt_syscon_update(ByteSpan package, const KeyIv& key);

}  // namespace vitaemu
```

- [ ] **Step 1: Write the test's builder**, in `tests_syscon_update.cpp`:

```cpp
struct Made {
    std::uint32_t version = 0x01020304, hardware_info = 0x00416000, firmware_type = 1;
    std::vector<std::pair<std::uint32_t, Bytes>> blocks;  // in file order, not encrypted
};
const KeyIv& made_key();      // two ramps
Made made_update();           // blocks 0x30, 0x00, 0x03, 0xEE, in that order
Bytes made_package(const Made& made, const KeyIv& key = made_key());
```

`made_update`: block 0 begins with 64 words, word `n` being `0xC000 + 2 * n`, the rest a ramp. Block 3 has
the hardware info at `+0x300` and the version at `+0x304`. Blocks `0x30` and `0xEE` have **the same**
contents. `made_package` encrypts all blocks joined, in one call, then cuts the result up.

- [ ] **Step 2: Write the failing tests.**

`syscon_update_decrypts`:

```cpp
const Made made = made_update();
const Bytes package = made_package(made);
CHECK(package.size() == 0x20 + 4 * 0x410 + 0x18);
const SysconUpdateHeader h = syscon_update_header(package);
CHECK(h.version == 0x01020304 && h.hardware_info == 0x00416000 && h.firmware_type == 1);
const SysconUpdate u = decrypt_syscon_update(package, made_key());
CHECK(u.header.version == h.version && u.blocks.size() == 4);
for (const auto& [number, data] : made.blocks)
    CHECK(u.blocks.at(number) == data);
```

(A chain restarted at each block, or run in order of block number, fails this.)

`syscon_update_wrong_key`: another key gives `KeyError`; so does the right key with another IV, one bit
changed in the data of the last block, and one bit changed in the SHA-1. The message contains `0x00416000`
and `checksum`. It does not contain the key's hex digits, upper or lower case.

`syscon_update_bad_layout`: each of these gives `FormatError` from `decrypt_syscon_update`, and nothing else:

| Package | Said |
|---|---|
| empty; three bytes | too short |
| cut inside the last block; cut inside the `0x20` packet | outside the package |
| one byte after the `0x20` packet | bytes after the end |
| no `0x01`; no `0x02`; no `0x20`; no block at all | which is missing |
| `0x01` twice; a block before `0x02` | out of order |
| a packet of type `0x03`, or `0x77` | the type and its offset in the file |
| a block with `+8` = `0x3F0`, or whose two sizes differ | the block number |
| a data offset of 0, or of `0x11`, in a block | the block number |
| block number `0x180`; `0xFFFFFFFF` | the block number |
| the same block number twice | the block number |

`syscon_update_header` also refuses the first two rows' empty and three-byte files, a missing `0x01`
and a missing `0x02`. It does not look at the blocks.

- [ ] **Step 3: Run them**: `bash $S/bt.sh syscon_update_decrypts syscon_update_wrong_key syscon_update_bad_layout`.
  Expected: does not compile, no `syscon_update.h`.

- [ ] **Step 4: Implement.** One walk over the packets, with `sub` for every read. The walk checks
  everything before anything is decrypted. The highest block number the format allows is `0x17F`
  (wiki). A comment says why the 16-bit size is read with its high byte first.

- [ ] **Step 5: Run them again.** Expected: PASS.

- [ ] **Step 6: Commit** `Syscon update: read, decrypt and check the package`

### Task 3: the flash image

**Files:** Modify `src/firmware/syscon_update.{h,cpp}`, `tests/tests_syscon_update.cpp`, `CMakeLists.txt`,
`docs/hardware/ernie.md`, `docs/STANDINS.md` (row 83).

**Interfaces:**
- Consumes: `SysconUpdate` (Task 2).
- Produces:

```cpp
inline constexpr std::size_t kSysconFlashSize = 0x40000;          // 256 KiB: the 78K0R boards
inline constexpr std::uint32_t kSysconBoard = 0x00416000;         // the board VitaEMU emulates

// The chip's whole flash with these blocks in place and 0xFF, erased, everywhere else (STANDINS 83).
// Throws FormatError when a block lies outside it, when the version and board stored at 0xF00
// are not the package's, or when the reset vector does not point into a block that is there.
Bytes syscon_flash_image(const SysconUpdate& update);
```

- [ ] **Step 1: Write the failing test** `syscon_flash_image_built`:

```cpp
const SysconUpdate u = decrypt_syscon_update(made_package(made_update()), made_key());
const Bytes image = syscon_flash_image(u);
CHECK(image.size() == 0x40000);
for (std::uint32_t b = 0; b < 0x100; b++) {
    const Bytes got(image.begin() + b * 0x400, image.begin() + (b + 1) * 0x400);
    CHECK(got == (u.blocks.count(b) ? u.blocks.at(b) : Bytes(0x400, 0xFF)));
}
```

Then, each from a changed copy of `u`, `FormatError`: block `0x100` added; block 0 removed; block 3 removed;
the header's version one higher; the header's board `0x00415200`; the reset vector (the first word)
`0x1000`, a block that is not there; the reset vector `0xFFFF`. The message names what was wrong.

- [ ] **Step 2: Run it.** Expected: does not compile.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run it again.** Expected: PASS.

- [ ] **Step 5: Documents.** `ernie.md`: a part "The update package and the flash", with the package table
  above and the design's table of what the flash holds. STANDINS 83:

  > The syscon's flash holds the blocks the update has. The rest is erased (0xFF): the resident updater
  > at `0x1000`-`0xBFFF`, and what lies between and behind the update's blocks | What a real chip has
  > there | `syscon_flash_image` (`src/firmware/syscon_update.cpp`). Nothing runs it yet | A dump of a
  > development kit's syscon

- [ ] **Step 6: Commit** `Syscon update: the 256 KiB flash image`

### Task 4: from the update file, and the tool

**Files:** Modify `src/firmware/installer.{h,cpp}`, `tools/vitaemu-fw/main.cpp`, `README.md`,
`tests/tests_m2.cpp`, `tests/tests_syscon_update.cpp`, `CMakeLists.txt`.

**Interfaces:**
- Consumes: Tasks 1-3, `spkg_info`, `sce_decrypt`.
- Produces, on `PupImages`:

```cpp
// The syscon's packages with the SCE container removed, in the order the PUP has them, one
// for each board. The blocks inside are still encrypted (firmware/syscon_update.h).
std::vector<Bytes> syscon_updates;
```

- [ ] **Step 1: Write the failing test** `unpack_syscon_updates`, in `tests_m2.cpp`: a PUP with an os0
  package and two of type `0x08` with different payloads (`tu_pup`, `tu_spkg(payload, 0x08, 1, 1)`).

```cpp
CHECK(mem.report.failures.empty() && mem.images.size() == 1);
CHECK(mem.syscon_updates == (std::vector<Bytes>{first, second}));
CHECK(std::count(mem.skipped.begin(), mem.skipped.end(), "pervasive8") == 1);  // still not installed
```

With an empty `KeyStore`: `syscon_updates` is empty and there is one failure for each of the three packages.
`unpack_memory_matches_disk` gets `CHECK(mem.syscon_updates.empty())`.

- [ ] **Step 2: Run them**: `bash $S/bt.sh unpack_syscon_updates unpack_memory_matches_disk`. Expected: does not compile.

- [ ] **Step 3: Implement.** In `unpack_pup_to_memory`, `pervasive8` stays in `skipped` (nothing puts it on a
  console before stage 5) and its payload, segment 2, goes to `syscon_updates`. The file names
  `unpack` writes do not change: `golden_365` compares them.

- [ ] **Step 4: Run them again, and `golden_365`, `golden_400`.** Expected: PASS.

- [ ] **Step 5: Write the real test** `syscon_update_real`, with `env_or_skip` for both variables. Expected, written
  down before it is run:

| Board | Version | Blocks |
|---|---|---|
| `0x00102603` | `0x01000306` | 146 |
| `0x00415200` | `0x0100060D` | 145 |
| `0x00416000` | `0x0100060D` | 145 |
| `0x00601000` | `0x0100060B` | 144 |

  In this order. Each decrypts with `page.syscon_update_key(header.hardware_info)`, has firmware type 1, and
  gives an image. For `kSysconBoard`: the blocks are exactly `0x00`-`0x03`, `0x30`-`0xBB` and `0xEE`;
  each of the 64 vector words at address 0 points into one of them; the reset vector is `0xC000`
  or higher. The test prints board, version and number of blocks, and a failed check
  shows no contents.

- [ ] **Step 6: Run it** with the variables, then without. Expected: PASS, then skipped (77).

- [ ] **Step 7: The tool.** `vitaemu-fw syscon <PSP2UPDAT.PUP> [--keys <dir>]`: one line for each package, such as

```
board 0x00416000  version 0x0100060D  145 blocks  checksum good
board 0x00823000  version 0x........  not checked: no update key is known for this board
```

  Status 0 when every package with a known key is good and there is at least one package; 1 otherwise, with the reason
  on stderr. It writes no file. Add it to `usage()` and the README's list. Run it by hand on the 3.65
  update: four lines, all good, status 0. With `--keys` naming a directory without `keys_page.txt`:
  the key page's own message, status 1.

- [ ] **Step 8: Whole suite** with firmware (`full.sh`) and without. All pass, and nothing in `run`
  or `install` behaves differently. **Commit** `vitaemu-fw syscon: the update's syscon packages`

- [ ] **Step 9: Final review** of the branch in the session, against Review Focus. Search the diff for runs of
  32 or more hex digits: only the three published SHA-1 vectors may turn up.

## What stage 2 starts from

`decrypt_syscon_update` and `syscon_flash_image` give the interpreter its memory. The mirror, the RAM and
the journal at `0x3C000` are not part of the image and belong to stage 3.
