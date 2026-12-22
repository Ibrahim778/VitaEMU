# Milestone 2: Console, eMMC Image and Stage 0 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Create an emulated console, install a PUP onto it as an eMMC image with the loaders personalised, and have host code do first_loader's job and return the exact `second_loader` bytes.

**Architecture:** Four new libraries beside `vitaemu_firmware`: `vitaemu_storage` (block devices, master block), `vitaemu_console` (identity files, idstorage, SMI leaf), `vitaemu_boot` (stage 0), and additions to `vitaemu_crypto` and `firmware/keys`. `vitaemu-fw` gains `console new`, `install` and `stage0`. No guest code runs.

**Tech Stack:** C++20, CMake with the Visual Studio 17 2022 generator (x64), mbedTLS 3.6.2 (`mbedcrypto`), miniz, CTest.

**Spec:** `docs/superpowers/specs/2026-12-21-milestone-2-console-and-storage-design.md` (its section "Settled after the builder check" overrides the text above it). Parent: `docs/superpowers/specs/2026-12-21-vitaemu-design.md`.

## Global Constraints

- No key, seed, IV or modulus value in the repository, tests, logs, error messages or commit messages. Tests on real material read `VITAEMU_KEYS` (a directory holding the sceutils key files and `keys_page.txt`) and `VITAEMU_FW_365`, and return 77 (skip) when either is unset.
- Never print the contents of `keys_page.txt`, `keys_*.py`, `keys.py`, `SLSK_DECRYPTION.txt` or the console's `keyring.bin` / `smi_key.der`.
- Synthetic tests make their own keys with the seeded generator.
- Build and test with the Visual Studio CMake:
  `& "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build F:\VitaEMU\build --config Debug`, then `ctest.exe` from the same folder with `--test-dir F:\VitaEMU\build -C Debug`.
- Tests are functions in `tests/tests.cpp` registered by name, run as `vitaemu_tests <name>`, and listed in `CMakeLists.txt`; follow the existing harness.
- Commit only when the user asks. The "commit" step of each task is: build clean, all tests pass.
- All multi-byte fields are little-endian unless stated.

## Review Focus

- **A truncated or shorter-than-layout image file:** stage 0 and `EmmcLayout::parse` report "image ends before partition X", not a crash or zero-filled read. (Task 3, Task 4)
- **`keys_page.txt` saved from the rendered page, not the wikitext:** the loader says no headings were found and names the edit URL. (Task 2)
- **A console directory with a missing or wrong-size file:** `Console::load` names the file and the expected size. (Task 6)
- **`install` onto a console already installed with another PUP:** it replaces the image and updates the SMI leaf; it never reuses stale `.enp` bytes. (Task 8)
- **An overlay opened over a base built from a different PUP or console:** refused with a message naming the mismatch; the overlay header stores a SHA-256 of the base's sector 0 and of the console's `keyring.bin`. (Task 3, Task 9)
- **An SLB2 whose `.enp` entry differs in size from the personalised `.enc`:** `install` stops with an error naming both sizes. (Task 8)

---

### Task 1: Crypto additions

**Files:** Modify `src/crypto/crypto.h`, `src/crypto/crypto.cpp`; Test `tests/tests.cpp`.

**Produces:**

```cpp
Bytes aes_ecb_encrypt(ByteSpan key, ByteSpan data);   // no padding, multiple of 16
Bytes aes_ecb_decrypt(ByteSpan key, ByteSpan data);
Bytes hmac_sha256(ByteSpan key, ByteSpan data);       // 32 bytes

struct RsaPublicKey  { Bytes modulus; std::uint32_t exponent = 65537; };  // modulus big-endian, 256 bytes
struct RsaPrivateKey { Bytes der; RsaPublicKey pub; };                    // PKCS#1 DER

// Raw RSA public operation: signature^e mod n, 256 bytes out, big-endian.
Bytes rsa_public(const RsaPublicKey&, ByteSpan signature);
// PKCS#1 v1.5 signature over a SHA-256 digest (DigestInfo for SHA-256).
Bytes rsa_sign_sha256(const RsaPrivateKey&, ByteSpan digest32);
bool  rsa_verify_sha256(const RsaPublicKey&, ByteSpan digest32, ByteSpan signature);
RsaPrivateKey rsa_generate_2048(class Random&);
RsaPrivateKey rsa_load_der(ByteSpan der);

class Random {                       // HMAC-DRBG (mbedtls_hmac_drbg, SHA-256)
public:
    static Random from_host();       // seeded from mbedtls_entropy
    static Random from_seed(ByteSpan seed);   // reproducible
    void fill(std::span<std::uint8_t> out);
    Bytes bytes(std::size_t n);
};
```

- [ ] **Step 1: Write failing tests** `aes_ecb` (FIPS-197 AES-256 vector C.3 and round trip), `hmac_sha256` (RFC 4231 test case 2), `rsa_roundtrip` (generate from `Random::from_seed("t")`, sign a digest, verify true; flip one signature byte, verify false; `rsa_public` output starts `00 01 FF` and ends with the digest), `random_seeded` (same seed gives the same 64 bytes, different seed differs). Add the four names to `CMakeLists.txt`.
- [ ] **Step 2:** Build; the tests fail to compile or fail.
- [ ] **Step 3:** Implement with mbedTLS (`mbedtls_aes_crypt_ecb`, `mbedtls_md_hmac`, `mbedtls_rsa_*`, `mbedtls_pk_write_key_der` / `mbedtls_pk_parse_key`, `mbedtls_hmac_drbg`). If the mbedTLS config in use lacks a module, enable it through the FetchContent options, not by editing the fetched tree.
- [ ] **Step 4:** Build; all tests pass.

### Task 2: Keys page loader

**Files:** Create `src/firmware/keys_page.h`, `src/firmware/keys_page.cpp`; Modify `CMakeLists.txt`; Test `tests/tests.cpp`.

**Produces:**

```cpp
struct SysconKeyset { Bytes key_a, key_b, master, data; };  // SharedKey_x_A, SharedKey_x_B, SharedKey_F_Master, SharedData_x; empty when the page has none

class KeysPage {
public:
    static KeysPage load(const std::filesystem::path& file);  // throws KeyError
    static KeysPage parse(std::string_view wikitext);

    // Slots 0x208-0x20D: index 0 is the "Type 2" set, 1 the "Type 3" set.
    const Bytes& common_slot(int set, std::uint32_t slot) const;
    const Bytes& rom_slot(std::uint32_t slot) const;        // 0x300-0x3FF, 32 bytes
    const Bytes& slot_605() const;
    const Bytes& rsa_modulus(unsigned index) const;         // index = slot - 0x700, in 8-slot steps: block n
    std::size_t rsa_modulus_count() const;
    const Bytes& seed_slot8() const;  const Bytes& seed_slot9() const;  const Bytes& seed_slot20() const;
    const Bytes& iv_layer_slot8() const;  const Bytes& iv_layer_slot9() const;
    const Bytes& iv_loader_key(unsigned revision) const;    // 0-5, section "SLSK KEY IVs"
    const Bytes& iv_aux_key(unsigned index) const;          // 0-4, section "Auxiliary IVs": slots 0xB-0xF
    const Bytes& iv_body() const;
    const Bytes& iv_stored_hmac() const;
    const Bytes& smi_modulus() const;
    const Bytes& smi_outer_seed() const;  const Bytes& smi_outer_key_iv() const;  const Bytes& smi_outer_iv() const;
    const Bytes& smi_inner_seed() const;  const Bytes& smi_inner_key_iv() const;  const Bytes& smi_inner_iv() const;
    const SysconKeyset& keyset(unsigned id) const;           // 0xB, 0xF
};
```

Headings and line labels are exactly those in `docs/boot/key-material.md`, "Headings the parser reads". Parsing: a heading is a line of `=`-delimited text; the item is the next `<pre>` block (or, for the HMAC IV, the block after `* iv`). Hex is collected from each line up to the first non-hex token, so `<- note`, `Index 3` and `(2F5C)` trailers are dropped. The `0x3XX` block is split into 32-byte slots in order; the RSA section into 0x100-byte blocks.

Every accessor throws `KeyError("keys page: <item> not found (section \"<heading>\")")` when missing or the wrong length. `parse` on text with no `==` heading throws `KeyError` saying the file is not wikitext and naming `https://www.psdevwiki.com/vita/edit/Keys`.

- [ ] **Step 1: Write failing tests** `keys_page_parse`: build a synthetic page in the test with the real heading strings and made-up bytes (include a `<- note` trailer, an `Index n` trailer, spaced and unspaced hex, a two-line 32-byte value); assert each accessor returns the made-up bytes and that `rom_slot(0x344)` is slot 0x44 of the block. `keys_page_errors`: empty text, rendered-page text with no headings, a page missing "SLSK IV (Confirmed)"; assert the message names the item and contains no hex run of 8 or more digits. `keys_page_real` (skips without `VITAEMU_KEYS`): load `keys_page.txt`; assert sizes only (32-byte slots, 256-byte moduli, at least one RSA modulus, six loader IVs, five auxiliary IVs, 256 ROM slots).
- [ ] **Step 2:** Build; tests fail.
- [ ] **Step 3:** Implement.
- [ ] **Step 4:** Build; tests pass (`keys_page_real` passes with `VITAEMU_KEYS=F:\Vita\sceutils-master`).

### Task 3: Block devices

**Files:** Create `src/storage/block_device.h`, `src/storage/block_device.cpp`; Modify `CMakeLists.txt` (library `vitaemu_storage`); Test `tests/tests.cpp`.

**Produces:**

```cpp
inline constexpr std::size_t kSectorSize = 512;

class BlockDevice {
public:
    virtual ~BlockDevice() = default;
    virtual std::uint64_t sector_count() const = 0;
    virtual void read(std::uint64_t lba, std::uint32_t count, std::span<std::uint8_t> out) = 0;
    virtual void write(std::uint64_t lba, std::uint32_t count, ByteSpan in) = 0;
    Bytes read_bytes(std::uint64_t byte_offset, std::size_t size);   // helper over read()
};

class MemoryBlockDevice final : public BlockDevice { public: explicit MemoryBlockDevice(std::uint64_t sectors); /* sparse: map of written sectors, zero elsewhere */ };
class FileBlockDevice   final : public BlockDevice { public: static std::unique_ptr<FileBlockDevice> open(const std::filesystem::path&, bool writable); static std::unique_ptr<FileBlockDevice> create(const std::filesystem::path&, std::uint64_t sectors); };
class OverlayBlockDevice final : public BlockDevice { public: OverlayBlockDevice(std::shared_ptr<BlockDevice> base, const std::filesystem::path& overlay_file); };
```

Reads or writes past `sector_count()` throw `std::out_of_range` naming the LBA. `FileBlockDevice::open` throws `FormatError` if the file size is not a multiple of 512. `FileBlockDevice::create` sets the length without writing zeros (sparse where the filesystem allows; on NTFS mark the file sparse with `FSCTL_SET_SPARSE`). Overlay file format (builder's choice, suggested): 8-byte magic `VEMUOVL1`, a 32-byte base fingerprint supplied by the caller (constructor takes `ByteSpan fingerprint`; a mismatch on open throws `FormatError`), then records of 8-byte LBA plus 512 bytes, appended; the last record for an LBA wins; a torn final record is ignored on load.

- [ ] **Step 1: Write failing tests** `blockdev_memory` (zero by default, write/read back, out-of-range throws), `blockdev_file` (create 64 sectors in the scratch dir, write, reopen, read back; a 513-byte file fails to open), `blockdev_overlay` (base unchanged after writes; reopening the overlay shows the writes; a second write to the same LBA wins; truncating the overlay file mid-record still loads the earlier records; reopening with another fingerprint throws).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement. **Step 4:** Build; pass.

### Task 4: eMMC master block and layout

**Files:** Create `src/storage/emmc_layout.h`, `src/storage/emmc_layout.cpp`; Test `tests/tests.cpp`.

**Consumes:** Task 3.

**Produces:**

```cpp
enum class PartCode : std::uint8_t { Empty=0, IdStorage=1, Slb2=2, Os0=3, Vs0=4, Vd0=5, Tm0=6, Ur0=7, Ux0=8, Gro0=9, Grw0=0xA, Ud0=0xB, Sa0=0xC, MediaId=0xD, Pd0=0xE };
enum class PartType : std::uint8_t { None=0, Fat16=6, ExFat=7, Unknown=0xB, Raw=0xDA };

struct Partition { std::uint32_t offset, size; PartCode code; PartType type; bool active; std::uint32_t flags; };  // sectors

struct MasterBlock {
    std::uint32_t version = 3, size = 0;                 // size in sectors
    std::uint32_t loader_start = 0, loader_count = 0;    // 0x30, 0x34
    std::uint32_t current_bl_lba = 0, bl_bank0_lba = 0, bl_bank1_lba = 0, current_os_lba = 0;  // 0x38..0x44
    std::vector<Partition> partitions;                   // at most 16
    Bytes serialise() const;                             // 0x200 bytes
    static MasterBlock parse(ByteSpan sector0);          // throws FormatError
    const Partition* find(PartCode, bool active) const;
};

struct LayoutRequest { PartCode code; PartType type; bool active; std::uint32_t min_sectors; };
// Lays partitions out in order from sector 0x200, each aligned to 1 MiB (0x800 sectors).
MasterBlock make_layout(const std::vector<LayoutRequest>&, std::uint32_t total_sectors);
```

Byte layout: magic `"Sony Computer Entertainment Inc."` (32 bytes, no terminator) at 0x00; version 0x20; size 0x24; 8 zero bytes; the six words above from 0x30; 8 zero bytes; sixteen 0x11-byte entries from 0x50 (`u32 offset, u32 size, u8 code, u8 type, u8 active, u32 flags, u16 zero`); unused entries all zero; 94 zero bytes; a standard 64-byte partition table at 0x1BE left zero; `55 AA` at 0x1FE. Meaning of the words at 0x30-0x47, from psp2: first_loader (`first_loader/boot.c`, `readSecondLoaderFromEmmc`) reads `loader_count` sectors starting at absolute sector `loader_start` and expects the loader image itself there; the count must be 1 to 0xDE. second_loader (`second_loader/partition.c`) takes the active SLB2's first sector from `current_bl_lba`, treats it as the first bank when it equals the word at 0x40, and takes the active os0 as the first os0 entry if that entry's `active` bit is set, else the second. `parse` rejects a wrong magic, version other than 3, a missing signature, an unknown code or type, a partition past `size`, and overlapping partitions.

`make_layout` throws `std::invalid_argument` when the partitions do not fit `total_sectors` or number more than 16.

- [ ] **Step 1: Write failing tests** `mbr_roundtrip` (serialise then parse returns equal fields; byte at 0x1FE is 0x55, 0x1FF is 0xAA; entry 0 is at 0x50 and entry 1 at 0x61; bytes 0x30-0x47 hold the six words), `mbr_rejects` (each rejection above, by corrupting one field of a good block), `layout_basic` (first offset 0x200, every offset a multiple of 0x800 except the first, no overlap, 17 requests throws, too-small device throws).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement. **Step 4:** Build; pass.

### Task 5: idstorage and the SMI leaf

**Files:** Create `src/console/idstorage.h`, `src/console/idstorage.cpp`; Modify `CMakeLists.txt` (library `vitaemu_console`); Test `tests/tests.cpp`.

**Consumes:** Task 1.

**Produces:**

```cpp
inline constexpr std::size_t kIdStorageSize = 512 * 1024;   // 1024 sectors, 32-sector table

class IdStorage {
public:
    IdStorage();                                   // table: 32 x 0xFFF5, rest 0xFFFF; all sectors 0xFF
    static IdStorage from_bytes(ByteSpan);         // throws FormatError on a wrong size or table
    const Bytes& bytes() const;
    void set_leaf(std::uint16_t id, ByteSpan data);          // up to 512 bytes; pads with 0xFF; reuses the leaf's sector or takes the next free one from 32
    std::optional<Bytes> leaf(std::uint16_t id) const;       // 512 bytes
};

struct SmiKeys {   // from KeysPage in real use, made up in tests
    Bytes outer_seed, outer_key_iv, outer_iv, inner_seed, inner_key_iv, inner_iv;
};

// Builds leaf 0x80. Layout and order: design spec, "SMI leaf", and docs/boot/idstorage.md.
Bytes build_smi_leaf(std::uint32_t min_fw, ByteSpan slot213, const SmiKeys&, const RsaPrivateKey& signer);

struct SmiContents { std::uint32_t min_fw; bool signature_ok; };
// Performs second_loader's steps: checks, outer decrypt, verify, inner decrypt. Throws FormatError
// when the magic, version or zero padding is wrong.
SmiContents open_smi_leaf(ByteSpan leaf, ByteSpan slot213, const SmiKeys&, const RsaPublicKey& verifier);

// The generated leaves of a new `dev` console (everything except 0x80).
void write_default_leaves(IdStorage&);
```

SMI details, pinned from psp2 `second_loader/slb2.c:351-413`: bytes 0-3 `SMI\0`, u16 version 1 at 4, u16 zero at 6, u32 min_fw at 8, 0x74 zero bytes from 0x0C; payload area 0x80-0xFF holds u32 min_fw then zeros. Each derived key = AES-256-CBC **decrypt** of the 32-byte seed with key `slot213` and the derivation IV (the same direction when building and when opening). The loader checks the signature with a PKCS#1 v1.5 routine that parses the DigestInfo (hash index 4, exponent from its own table); the builder emits a standard SHA-256 PKCS#1 v1.5 signature, and whether that routine accepts it is confirmed only when second_loader runs in milestone 3. Build order: inner-encrypt 0x80-0xFF (AES-256-CBC, inner key, inner IV); signature = `rsa_sign_sha256(SHA-256 of bytes 0-0xFF)` placed at 0x100; outer-encrypt 0x80-0x1FF as one CBC chain (outer key, outer IV).

`write_default_leaves`: leaves 0x000-0x07F present; 0x000-0x07F all zero (0x000-0x007, 0x020-0x027, 0x040-0x04F and 0x07E are the "not generated" ones); 0x115 = `PDEL100000010000` then 0xFF; 0x116 four zero bytes; 0x117 four zero bytes; 0x118 `00`; 0x11A `01`; 0x11B `00`; 0x11C `00`. Other documented leaves are absent.

- [ ] **Step 1: Write failing tests** `idstorage_table` (fresh table values; `set_leaf(0x80)` lands in sector 32 and table entry 32 is 0x0080; setting it again reuses sector 32; `leaf(0x81)` is empty; `from_bytes` of the bytes round-trips; a 1000-byte buffer throws), `smi_roundtrip` (made-up keys and a seeded RSA key: `open_smi_leaf(build_smi_leaf(0x03650000, ...))` gives min_fw 0x03650000 and signature_ok true; bytes 0x0C-0x7F of the built leaf are zero and bytes 8-11 hold min_fw; a different slot213 gives signature_ok false; a different verifier gives false; a corrupted byte at 0x10 throws), `idstorage_defaults` (leaf 0x115 starts with the product string; leaf 0x100 absent; leaf 0x07E present and zero).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement. **Step 4:** Build; pass.

### Task 6: Console directory

**Files:** Create `src/console/console.h`, `src/console/console.cpp`; Modify `.gitignore`; Test `tests/tests.cpp`.

**Consumes:** Tasks 1, 5.

**Produces:**

```cpp
inline constexpr std::size_t kNvsSize = 0xB60;

class Console {
public:
    static Console create(Random&);                               // in memory, not yet saved
    static Console load(const std::filesystem::path& dir);        // throws FormatError naming the file
    void save(const std::filesystem::path& dir) const;            // creates the directory

    ByteSpan slot(std::uint32_t id) const;        // 32 bytes; throws std::out_of_range for a slot the console does not own
    IdStorage& idstorage();  const IdStorage& idstorage() const;
    Bytes& nvs();            const Bytes& nvs() const;
    const RsaPrivateKey& smi_key() const;
    std::uint32_t installed_version() const;      // 0 when nothing is installed
    void set_installed_version(std::uint32_t fw, const SmiKeys&); // rewrites leaf 0x80 and the SNVS version sector
    Bytes fingerprint() const;                    // SHA-256 of keyring.bin; names nothing secret
};
```

Owned slots, in file order in `keyring.bin` (32 bytes each): 0x200-0x207, 0x20E-0x217, 0x600-0x602, 0x606, 0x607 (23 slots, 736 bytes). Files: `console.json`, `keyring.bin`, `idstorage.bin`, `nvs.bin`, `smi_key.der`.

`console.json` (hand-written writer and a minimal reader are enough): `{"format":1,"profile":"dev","installed_version":"0x03650000","generated":["keyring","idstorage","nvs","smi_key"],"not_generated":["idstorage leaves 0x000-0x007 (PSP certificates)","idstorage leaves 0x040-0x04F (PSP2 certificates)","idstorage leaf 0x07E (certificate signature)","SNVS management CMAC"],"standins":["SMI leaf signed by smi_key.der, not by SCE"]}`.

NVS on create: all 0xFF; byte 0x480 = 1; byte 0x4C4 = 0. SNVS sectors (0x20 bytes each from offset 0), logical content: sector 0 = sixteen zero bytes (magic, version, status, flags all zero: SNVS and QAF initialised, no manufacturing or SD mode) then sixteen zero bytes for the CMAC; sector 1 = four u32 version words, all `installed_version`, then zeros. The magic and version fields of sector 0 are unknown and left zero; this is listed in `not_generated`.

Add to `.gitignore`: `keys_page.txt`, `console.json`, `keyring.bin`, `idstorage.bin`, `nvs.bin`, `smi_key.der`, `*.vemu-overlay`.

- [ ] **Step 1: Write failing tests** `console_create` (two consoles from different seeds differ in slot 0x206; same seed gives identical `keyring.bin` bytes; `slot(0x208)` throws; NVS bytes 0x480 and 0x4C4 as above and 0x400 is 0xFF), `console_save_load` (save to the scratch dir, load, every file byte-equal on re-save; deleting `nvs.bin` makes `load` throw a message containing `nvs.bin`; truncating `keyring.bin` throws a message containing `keyring.bin` and `736`), `console_install_version` (after `set_installed_version(0x03650000, keys)`, `open_smi_leaf` on leaf 0x80 with slot 0x213 gives that version and a good signature, and NVS bytes 0x20-0x2F are four copies of the version).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement. **Step 4:** Build; pass.

### Task 7: Loader crypto: personalise and first_loader's checks

**Files:** Create `src/boot/loader_image.h`, `src/boot/loader_image.cpp`; Modify `src/firmware/slsk.h`, `src/firmware/slsk.cpp`, `CMakeLists.txt` (library `vitaemu_boot`); Test `tests/tests.cpp`.

**Consumes:** Tasks 1, 2.

**Produces:**

```cpp
struct LoaderKeys {            // what first_loader needs; from KeysPage in real use
    Bytes seed_slot8, iv_layer_slot8, seed_slot20, slot_344;
    std::array<std::array<Bytes, 6>, 2> slot_208;   // [set][revision]
    std::array<Bytes, 6> iv_loader_key;
    std::array<Bytes, 5> iv_aux_key;
    Bytes iv_stored_hmac, iv_body;
    std::vector<Bytes> rsa_moduli;                  // index = signature key revision
};
LoaderKeys loader_keys_from(const KeysPage&);
SmiKeys smi_keys_from(const KeysPage&);         // declared in console/idstorage.h's terms; lives here because it needs KeysPage

Bytes derive_slot8(ByteSpan slot206, const LoaderKeys&);            // 32 bytes
Bytes personalise(ByteSpan enc_image, ByteSpan slot8);              // .enc -> .enp
Bytes depersonalise(ByteSpan enp_image, ByteSpan slot8);            // .enp -> .enc

enum class Stage0Step { Header = 2, Layer = 3, Signature = 4, LoaderKey = 5, BodyHmac = 6, Body = 7 };
class Stage0Error : public std::runtime_error { public: Stage0Step step; /* what() names the step */ };

struct KeyringSlot { Bytes value; bool verified; };   // verified: a check on Sony's images depends on this value
struct LoadedLoader {
    Bytes body;
    std::uint16_t key_revision, signature_revision;
    int slot208_set;                                // which published set matched
    std::map<std::uint32_t, KeyringSlot> keyring;   // slots 8, 0x20, 0xA-0xF as first_loader leaves them
    std::vector<std::uint32_t> protect_commands;    // the words first_loader writes to the keyring control register, in order
};
// Runs first_loader's checks on an .enp image. Throws Stage0Error.
LoadedLoader load_loader(ByteSpan enp_image, ByteSpan slot206, const LoaderKeys&);
```

All of this is pinned from psp2 `first_loader/boot.c` (`checkSecondLoaderHeader`, `prepareSecondLoaderKeys`, `verifySecondLoaderSignature`, `verifySecondLoaderPayload`, `processSecondLoader`). Let `H` = header size (0x2C0 on 3.65) and `A = H - 0x1E0` (the authentication block: six 0x20-byte seeds, the stored HMAC at `A + 0xC0`, the signature at `A + 0xE0`; the body starts at `H`). The layer region is `[A, A + body_size + 0x1E0)`, AES-128-CBC with `slot8[0..16)` and `iv_layer_slot8`.

A new function `void check_first_loader_limits(const SlskHeader&)` in `slsk.h` (not inside `parse_slsk`, which also reads the 4.00 images and milestone 1's synthetic headers): header size from 0x2B0 to 0xFFFF; version-string size and revoke-block size each below the header size, and their sum plus 0x2B0 equal to it; body size below 0x1BC00 and body size + header size below 0x1BC00; signature revision below 16; key revision below 6. A violation throws `FormatError`, which `load_loader` reports as step `Header`.

Checks in `load_loader`, after removing the layer:

- **Signature:** `slot20 = AES-256-ECB-encrypt(slot_344, seed_slot20)`; HMAC-SHA256 over bytes `[0, H - 0x100)`; `rsa_public(rsa_moduli[signature_revision], bytes [A + 0xE0, A + 0x1E0))`, exponent 65537, must be exactly: `00 01`, `FF` at offsets 2 to 0xCC, `00` at 0xCD, the 18-byte prefix `30 30 30 0C 06 08 2A 86 48 86 F7 0D 02 09 05 00 04 20` at 0xCE (a DigestInfo naming HMAC-SHA256, not the usual SHA-256 one, so a library PKCS#1 verify will not do), and that HMAC at 0xE0. The byte order of the modulus and signature as the hardware sees them is not stated in the source: treat both as big-endian first, and if no check passes on a synthetic image built the same way that is a bug; on Sony's image, also try the modulus byte-reversed before reporting failure, and log which worked. Try the HMAC key as all 32 bytes of slot20 first, then its first 16; record which matched in a log line. Neither matching is step `Signature`.
- **Loader key:** for set 0 then 1: `slotA = AES-256-CBC-decrypt(slot_208[set][rev], iv_loader_key[rev], seed0)` where seeds are the six 0x20-byte blocks at 0xE0; slots 0xB-0xF = the same decrypt of seeds 1-5 under the same `slot_208[set][rev]` with `iv_aux_key[0..4]` (marked `verified = false`; nothing in this milestone checks them).
- **Body HMAC:** `AES-256-CBC-decrypt(slotA, iv_stored_hmac, bytes [A + 0xC0, A + 0xE0))` equals HMAC-SHA256 (same key form that matched above) of the encrypted body. If no set matches, step `BodyHmac`.
- **Body:** `AES-128-CBC-decrypt(slotA[0..16), iv_body, body)`; its SHA-256 must equal bytes `[0x20, 0x40)`, else step `Body` (our check, not first_loader's).

`protect_commands`, in first_loader's order (high half is the mask, low half the slot): `0x1C1E0008`, `0x1C1F0009`, `0x1C1F0206`, `0x1C1F0207`, `0x1C1F0344`, `0x10000700` to `0x1000077F`, `0x1C1F0208` to `0x1C1F020D`, `0x1C1F0020`. Slot 0xA gets none here. The image's own key policy block (applied by first_loader after these) is not interpreted in this milestone; `load_loader` returns its raw bytes in `LoadedLoader::key_policy` (add the field: `Bytes key_policy`, the 0x90 bytes after the version string plus the records after it) for milestone 3.

- [ ] **Step 1: Write failing tests.** Add a test helper `build_signed_loader(body, LoaderKeys, RsaPrivateKey, revisions)` that builds a complete `.enc` with made-up keys (the inverse of the checks above). Tests: `personalise_roundtrip` (`depersonalise(personalise(x))` is `x`; bytes `[0, 0xE0)` and the tail after the region are unchanged; two slot-8 values give different output), `loader_checks_pass` (`load_loader` on a personalised synthetic image returns the body, revisions, and `slot208_set` equal to the set the helper used, for set 0 and for set 1), `loader_checks_fail` (flip a body byte: `BodyHmac`; flip byte 0x50: `Signature`; flip a signature byte: `Signature`; another console's slot 0x206: `Signature`; a wrong `slot_344`: `Signature`; a wrong `slot_208` in both sets: `BodyHmac`; header size field corrupted: `Header`; key revision 6: `Header`; no `what()` contains a hex run of 8 or more digits), `slsk_limits` (each rule of `check_first_loader_limits`; `parse_slsk` still accepts milestone 1's synthetic headers).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement. **Step 4:** Build; all tests pass, including milestone 1's `slsk_*` and both goldens.

### Task 8: In-memory unpack, `install`, `console new`

**Files:** Modify `src/firmware/installer.h`, `src/firmware/installer.cpp`, `src/firmware/slb2.h`, `src/firmware/slb2.cpp`, `tools/vitaemu-fw/main.cpp`; Create `src/boot/install.h`, `src/boot/install.cpp`; Test `tests/tests.cpp`.

**Consumes:** Tasks 3-7.

**Produces:**

```cpp
// installer.h
struct PupImages {
    std::uint32_t version;                         // from the PUP header
    std::map<std::string, Bytes> images;           // "boot_slb2", "os0", "vs0", "sa0", "pd0", ... joined payloads
    std::vector<std::string> skipped;              // packages not installed: device firmware ("devkit_cp", "touch11", "motionC", "pervasive8") and vs0 post-processing ("vs0_chmod", "vs0_tarpatch")
    UnpackReport report;
};
PupImages unpack_pup_to_memory(const std::filesystem::path& pup, const KeyStore& keys);   // unpack_pup is rewritten on top of this; its outputs must not change

// slb2.h
// Replaces one entry's bytes in place. Throws FormatError if the entry is missing or `data` differs in size.
void slb2_replace(Bytes& image, std::string_view name, ByteSpan data);
Bytes slb2_read(ByteSpan image, std::string_view name);

// install.h
struct InstallResult { MasterBlock layout; std::vector<std::string> log; std::vector<std::string> skipped; };
// Writes the whole layout to `dev`. Reads the console; never changes it.
InstallResult write_firmware(const PupImages&, const Console&, const KeysPage&, BlockDevice& dev);
// The one-time step of `install`: console.set_installed_version(pup.version, smi_keys_from(page)).
// Call it before write_firmware so the image gets the updated idstorage.
void adopt_firmware(Console&, const PupImages&, const KeysPage&);
std::uint32_t required_sectors(const PupImages&);   // for creating the device
```

`write_firmware`: personalise `second_loader.enc` and `secure_kernel.enc` from `boot_slb2` and `slb2_replace` them over `second_loader.enp` and `secure_kernel.enp`. Layout requests in order: IdStorage (Raw, 1024 sectors), Slb2 active, Slb2 inactive (Raw, 0x2000 sectors each), Os0 active, Os0 inactive (Fat16), Vs0 (Fat16), Vd0 (Fat16, 32 MiB), Tm0 (Fat16, 32 MiB), Ur0 (Fat16, 256 MiB), Ux0 (ExFat, 256 MiB), Ud0 (Fat16, 256 MiB), Sa0 (Fat16), Pd0 (Fat16, 16 MiB if the PUP has none). A PUP-supplied partition's minimum is the larger of its image and the volume size in its boot sector (u16 at 0x13, or u32 at 0x20 when that is zero, times the bytes-per-sector u16 at 0x0B). The active SLB2 and the active os0 are the first of each pair. Master block: `loader_start` = absolute sector of the active SLB2's `second_loader.enp` entry, `loader_count` = its size in sectors rounded up (error if not 1 to 0xDE); `current_bl_lba` (0x38) and the word at 0x40 = active SLB2 offset; the word at 0x3C = inactive SLB2 offset (unverified: no reader of it was found); `current_os_lba` = active os0 offset. Both SLB2 and both os0 copies hold the image. The console's idstorage is written to its partition. Blank partitions are not written.

CLI:

- `vitaemu-fw console new <dir> [--seed <text>]`: refuses an existing non-empty directory.
- `vitaemu-fw install <pup> --console <dir> --keys <dir> --image <file>`: `adopt_firmware`, creates the image with `required_sectors`, `write_firmware`, saves the console. Prints the partition table and the skipped packages.
- `vitaemu-fw install <pup> --console <dir> --keys <dir> --overlay <file>`: `adopt_firmware`, saves the console, builds the base in a `MemoryBlockDevice` with `write_firmware`, creates an empty overlay with the base fingerprint (SHA-256 of base sector 0 followed by `console.fingerprint()`); prints that the base is rebuilt from the PUP on each run.

Exit codes follow milestone 1: 0 success, 1 failure with one line on stderr.

- [ ] **Step 1: Write failing tests** `slb2_replace` (synthetic SLB2: replace keeps directory bytes and other entries; a different size throws; a missing name throws), `unpack_memory_matches_disk` (the synthetic PUP from `unpack_join`: `unpack_pup_to_memory` images equal the files `unpack_pup` writes), `install_synthetic` (synthetic PUP with a made-up signed loader pair, an os0 image with a boot sector declaring a larger volume, and an `.enp` entry already present: after install, `MasterBlock::parse` of sector 0 succeeds; os0 partition is at least the declared size; both SLB2 partitions hold identical bytes; the idstorage partition equals `console.idstorage().bytes()`; `loader_start` points at bytes that `load_loader` accepts with this console and rejects with another; the console's installed version is the PUP's; installing a second PUP with another version over the same device and console updates leaf 0x80 and the stored `.enp`; `write_firmware` alone leaves every console file byte-identical), `install_size_mismatch` (an `.enp` entry of a different size: error naming both sizes).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement. **Step 4:** Build; all tests pass, including `golden_365` and `golden_400` unchanged.

### Task 9: Stage 0 over a block device, CLI, real-firmware acceptance

**Files:** Create `src/boot/stage0.h`, `src/boot/stage0.cpp`; Modify `tools/vitaemu-fw/main.cpp`, `CMakeLists.txt`; Test `tests/tests.cpp`.

**Consumes:** Tasks 3, 4, 6, 7, 8.

**Produces:**

```cpp
enum class LoaderName { SecondLoader, SecureKernel };
// SecondLoader: follows the master block's loader_start/loader_count, as first_loader does.
// SecureKernel: reads secure_kernel.enp from the SLB2 at current_bl_lba.
LoadedLoader run_stage0(BlockDevice&, const Console&, const KeysPage&, LoaderName = LoaderName::SecondLoader);
```

`stage0 --pup --overlay` rebuilds the base with `write_firmware` only (the console is not touched) and opens the overlay with the fingerprint; a mismatch is an error telling the user to run `install` again. A device shorter than the master block's size, or a loader range past the end, throws `FormatError` "image ends before ...". CLI: `vitaemu-fw stage0 --console <dir> --keys <dir> (--image <file> | --pup <file> --overlay <file>) [--loader second_loader|secure_kernel] [--out <file>]` prints the loader name, body size, key and signature revisions and which slot-0x208 set matched; never key bytes.

- [ ] **Step 1: Write failing tests** `stage0_synthetic` (install the synthetic PUP of Task 8 into a `MemoryBlockDevice`; `run_stage0` returns the made-up bodies for both loaders; through an `OverlayBlockDevice` the same; a device truncated to half its sectors throws the "image ends before" error; an overlay made for another console is refused; overwriting one byte of the stored `.enp` body gives `Stage0Step::BodyHmac`), `stage0_365` (skips without `VITAEMU_KEYS` and `VITAEMU_FW_365`: console from a fixed seed, install `PSP2UPDAT.PUP` into a `MemoryBlockDevice`, `run_stage0` body equals `SLB2_dec\second_loader.bin` and the secure_kernel one equals `SLB2_dec\secure_kernel.bin`; a second console from another seed fails at `Signature` on the first console's device; extracted os0/vs0/sa0 partition prefixes equal `PUP_dec\os0.bin`, `vs0.bin`, `sa0.bin` and the remainder is zero).
- [ ] **Step 2:** Build; fail. **Step 3:** Implement.
- [ ] **Step 4:** Build; run the whole suite with `VITAEMU_KEYS=F:\Vita\sceutils-master`, `VITAEMU_FW_365=F:\Vita\sceutils-master\3.65-TOOL`, `VITAEMU_FW_400=F:\Vita\sceutils-master\4.00`, then with none set (those tests skip, the rest pass).
- [ ] **Step 5: If `stage0_365` fails at `Signature` or `BodyHmac`,** stop and report which step and which variants were tried (HMAC key 16 or 32 bytes, both slot-0x208 sets, modulus byte order). Do not weaken or skip the check; the design sends this back to the user.
- [ ] **Step 6: Manual check with sceutils** in the scratchpad: `vitaemu-fw console new`, `install --image`, then run `python -I F:\Vita\sceutils-master\emmc_extract.py <image>` from an empty scratch directory. Expected: the partition list prints with no exception and `os0_active.bin`, `vs0.bin`, `sa0.bin`, `slb2_active.bin`, `idstorage.bin` appear. Compare the image-length prefixes with the inputs. Record the result in the README.

### Task 10: Documentation

**Files:** Create `docs/STANDINS.md`; Modify `README.md`, `docs/superpowers/specs/2026-12-21-vitaemu-design.md` (milestone table status, open questions settled by the run), `docs/boot/key-material.md` (which slot-0x208 set matched, the HMAC key width, whether the "Proto" 0x20 seed verified).

- [ ] **Step 1:** `docs/STANDINS.md`: one entry per stand-in with what it replaces, why, where it is applied, and what removes it: first_loader in host code (stage 0); keyring contents from files; generated idstorage, NVS and their "not generated" parts; the SMI signature key (applied in milestone 3 by replacing the modulus in `second_loader`, refused unless found exactly once); slot 0x603 treated as all keys allowed; storage unencrypted at rest; `vs0_tarpatch` and `vs0_chmod` not applied to vs0; the image's key policy block not applied.
- [ ] **Step 2:** README: the three new commands with an example each, the console directory's files, how to save `keys_page.txt`, the environment variables, the manual sceutils check and its result, and what is still not done.
- [ ] **Step 3:** Update the design docs with what Task 9 established. State results as measured; anything not run is listed as not run.
