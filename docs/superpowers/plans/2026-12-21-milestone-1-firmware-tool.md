# Milestone 1: firmware tool (`vitaemu-fw`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A command-line tool that unpacks and decrypts a PS Vita update package (PUP), unpacks its SLB2 boot partition, and removes the factory layer from the `.enc` loaders, with output byte-identical to the user's sceutils extraction.

**Architecture:** A static library `vitaemu_firmware` (container parsers and decryption, no file-system layout knowledge beyond `installer`), a thin crypto wrapper over mbedTLS and miniz, and the `vitaemu-fw` executable. Formats are ported from sceutils (MIT) and its Python 3 port in `F:\Vita\sceutils-master\3.65-TOOL\tools_py3`.

**Tech Stack:** C++20, CMake, MSVC (Visual Studio 2022, x64), mbedTLS v3.6.2 (AES), miniz 3.0.2 (inflate), CTest.

**Spec:** `docs/superpowers/specs/2026-12-21-vitaemu-design.md`

**Execution:** native, in the session that wrote this plan. The user approved the design and asked for milestone 1 to start.

## Global Constraints

- No key bytes, Sony code or firmware in the repository, documentation or logs. Keys are read at run time from the sceutils `keys_*.py` files in a directory given by `--keys` or `VITAEMU_KEYS`.
- No Windows-only API in `src/`.
- Tests that need firmware read `VITAEMU_FW_365` and `VITAEMU_FW_400` and are skipped (exit code 77) when unset.
- Configure with the Visual Studio generator: `cmake -S . -B build -G "Visual Studio 17 2022" -A x64` using the CMake bundled with Visual Studio 2022.
- Commits are made only when the user asks.

## Review Focus

1. A truncated or corrupt PUP (entry offset or size past the end of the file): the tool reports a format error naming the entry and exits non-zero; it does not crash or read out of bounds. Test: `pup_truncated`.
2. No key in the key directory decrypts a package: the error names the package and says no candidate key matched; the remaining packages are still processed and the exit code is non-zero. Test: `sce_no_matching_key`.
3. A PUP entry of unknown type that is not an SPKG: it is written as `unknown-0x<type>.pkg` and not decrypted. Test: `pup_names`.
4. A loader image whose factory key is not in the key files: `slsk_decrypt_factory` throws and the tool reports which loader was left encrypted. Test: `slsk_wrong_key`.
5. A key file with entries the parser does not recognise (new enum names, extra arguments): the entry is skipped with a warning and the rest load. Test: `keys_parse`.

---

## File structure

| File | Responsibility |
|---|---|
| `CMakeLists.txt` | Project, dependencies (FetchContent), targets, CTest |
| `src/common/bytes.h` | `Bytes`, bounds-checked little-endian readers, `FormatError` |
| `src/common/io.{h,cpp}` | `read_file`, `write_file` |
| `src/crypto/crypto.{h,cpp}` | AES-CBC encrypt/decrypt, AES-128-CTR, zlib inflate/deflate |
| `src/firmware/keys.{h,cpp}` | `KeyStore`: parse sceutils key files, candidate lookup |
| `src/firmware/pup.{h,cpp}` | PUP header and entry table, entry naming |
| `src/firmware/sce.{h,cpp}` | SCE header, SPKG/SRVK/SELF metadata, segment decryption |
| `src/firmware/slb2.{h,cpp}` | SLB2 directory |
| `src/firmware/slsk.{h,cpp}` | Loader image header, factory-layer decryption |
| `src/firmware/installer.{h,cpp}` | The unpack pipeline and its on-disk layout |
| `tools/vitaemu-fw/main.cpp` | Command line |
| `tests/tests.cpp` | All tests; `vitaemu_tests <name>` runs one |

## Interfaces (namespace `vitaemu`)

```cpp
// common/bytes.h
using Bytes = std::vector<std::uint8_t>;
using ByteSpan = std::span<const std::uint8_t>;
struct FormatError : std::runtime_error { using std::runtime_error::runtime_error; };
std::uint8_t  rd8 (ByteSpan, std::size_t off);   // all throw FormatError past the end
std::uint16_t rd16(ByteSpan, std::size_t off);
std::uint32_t rd32(ByteSpan, std::size_t off);
std::uint64_t rd64(ByteSpan, std::size_t off);
ByteSpan sub(ByteSpan, std::uint64_t off, std::uint64_t size);

// crypto/crypto.h
Bytes aes_cbc_decrypt(ByteSpan key, ByteSpan iv, ByteSpan data);   // key 16/24/32, data % 16 == 0
Bytes aes_cbc_encrypt(ByteSpan key, ByteSpan iv, ByteSpan data);
Bytes aes128_ctr(ByteSpan key, ByteSpan iv, ByteSpan data);        // 128-bit big-endian counter
Bytes zlib_inflate(ByteSpan data);                                 // trailing bytes ignored
Bytes zlib_deflate(ByteSpan data);

// firmware/keys.h
enum class KeyType { Metadata = 0, Npdrm = 1 };
enum class SceType { Self = 1, Srvk = 2, Spkg = 3 };
enum class SelfType { None = 0, Kernel = 7, App = 8, Boot = 9, Secure = 0xB, User = 0xD };
struct KeyIv { Bytes key, iv; };
class KeyStore {
public:
    static KeyStore load_sceutils_dir(const std::filesystem::path&, std::vector<std::string>* warnings = nullptr);
    void load_sceutils_text(std::string_view text, std::vector<std::string>* warnings = nullptr);
    std::vector<KeyIv> candidates(KeyType, SceType, std::uint64_t sysver, int keyrev, SelfType) const;
    const std::vector<KeyIv>& loader_keys() const;   // ENC_KEY/ENC_IV and XXX_KEY/XXX_IV pairs, in file order
};

// firmware/pup.h
struct PupEntry { std::uint64_t type, offset, size; std::string name; };
struct Pup { std::uint32_t format_version, firmware_version, build; std::vector<PupEntry> entries; };
Pup parse_pup(ByteSpan file);

// firmware/sce.h
struct SceSegment { int index; Bytes data; };
struct SpkgInfo { std::uint32_t type; std::uint64_t update_version, part_index, total_parts; };
std::vector<SceSegment> sce_decrypt(ByteSpan file, const KeyStore&);
SpkgInfo spkg_info(ByteSpan file);

// firmware/slb2.h
struct Slb2Entry { std::string name; std::uint64_t offset, size; };   // bytes
std::vector<Slb2Entry> parse_slb2(ByteSpan image);

// firmware/slsk.h
struct SlskHeader { std::uint32_t magic, image_size, first_part_size, second_part_size, decoded_size;
                    std::uint16_t key_index, signing_key_index; };
SlskHeader parse_slsk(ByteSpan file);                                 // magic 0x64B2C8E5
Bytes slsk_decrypt_factory(ByteSpan file, const std::vector<KeyIv>& candidates);

// firmware/installer.h
struct UnpackReport { std::vector<std::string> log, failures; };
UnpackReport unpack_pup(const std::filesystem::path& pup, const std::filesystem::path& out, const KeyStore&);
UnpackReport unpack_slb2(const std::filesystem::path& image, const std::filesystem::path& out, const KeyStore&);
```

Format facts the bodies depend on:

- **PUP:** magic `SCEUF`; `u32` format version at 0x08, firmware at 0x10, build at 0x14, entry count at 0x18; entries of four `u64` (type, offset, size, unused) from 0x80. Plain names: 0x100 `version.txt`, 0x101 `license.xml`, 0x200 `psp2swu.self`, 0x204 `cui_setupper.self`, 0x400 `package_scewm.wm`, 0x401 `package_sceas.as`, 0x2005 `UpdaterES1.CpUp`, 0x2006 `UpdaterES2.CpUp`. Any other entry whose data starts with SCE magic 0x00454353, version 3 and `(u32 at 8 & 0xFFFF00FF) == 0x30040` is `<kind>-<NN>.pkg`, where kind is indexed by the byte at `header_length + 4` in the 28-name table in `pup_extract.py`, and NN counts per kind. Anything else is `unknown-0x<type>.pkg`.
- **SCE header (32 bytes):** magic, version, platform `u8`, key revision `u8`, type `u16`, metadata offset `u32`, header length `u64`, data length `u64`.
- **System version for key lookup:** SELF: `u64` at `appinfo_offset + 0x10`, with SELF type `u32` at `appinfo_offset + 0x0C`, and `appinfo_offset` the `u64` at file offset 0x38. SRVK: `u64` at `header_length + 8`. SPKG: `(u64 at header_length + 0x10) << 16`.
- **Metadata:** bytes `[metadata_offset + 48, header_length)`. The first 64 are decrypted with a candidate key (AES-CBC): key = bytes 0..16, IV = bytes 32..48, and bytes 16..32 and 48..64 must be zero, else the candidate is wrong. The rest is AES-128-CBC with that key and IV: a 32-byte header (`section_count` at 0x0C, `key_count` at 0x10), then 48-byte sections (offset `u64`, size `u64`, type, segment index, hash type, hash index, encryption, key index, IV index, compression, all 32-bit), then 16-byte vault entries. A section with encryption 3 is AES-128-CTR with vault key and IV; compression 2 means zlib. Segments are numbered by section position.
- **SPKG header (at `header_length`):** type `u32` at 0x04, update version `u64` at 0x10, part index `u64` at 0x60, total parts `u64` at 0x68.
- **SLB2:** 0x200-byte header, magic 0x32424C53, entry count `u32` at 0x0C; entries of 0x30 bytes from 0x20: sector offset `u32`, size `u32`, name (C string) at +0x10. Sector size 0x200.
- **Loader image:** header as in `SlskHeader` (five `u32`, two `u16`); the body is `decoded_size` bytes at `image_size`, AES-128-CBC. A candidate is accepted when the SHA-256 of the result equals the 32 bytes at header offset 0x20 (checked on all four 3.65 and 4.00 `.enc` images; this replaced an entropy test after review).
- **Layout written by `unpack_pup`** (same as sceutils): `PUP/<name>`; `PUP_dec/<name>.segNN`; joined payloads `PUP_dec/<kind>.bin` for multi-part packages in part order and `PUP_dec/<name-without-.pkg>.bin` for single ones, skipping `vs0_tarpatch`, then `os0`/`vs0`/`sa0`/`pd0` lone `-00.bin` renamed to `<kind>.bin`; `SLB2/<entry>`; `SLB2_dec/<loader>.bin`, `SLB2_dec/kernel_boot_loader.self.segNN`, `SLB2_dec/prog_rvk.srvk.segNN`.

## Tasks

### Task 1: Build skeleton, byte helpers, crypto wrapper

**Files:** `CMakeLists.txt`, `.gitignore`, `src/common/*`, `src/crypto/*`, `tests/tests.cpp`

- [ ] Tests `aes_cbc` (NIST SP 800-38A F.2.1/F.2.2 and F.2.5/F.2.6 first block), `aes_ctr` (F.5.1 first block), `inflate_roundtrip`, `bytes_bounds` (`rd32` past the end throws `FormatError`).
- [ ] Implement, configure, build, run `ctest`; all pass.

### Task 2: Key store

**Files:** `src/firmware/keys.*`

- [ ] Test `keys_parse`: text with two `SCE_KEYS.register(...)` blocks (one with all eight arguments, one with five), an `ENC_KEY`/`ENC_IV` pair made of zero bytes, and one malformed block. Expect version-range and key-revision filtering to work, one loader pair, one warning.
- [ ] Implement.

### Task 3: PUP container

**Files:** `src/firmware/pup.*`

- [ ] Tests `pup_names` (synthetic PUP: a 0x100 entry, an SPKG-shaped entry of kind 1, an entry of garbage) and `pup_truncated`.
- [ ] Implement.

### Task 4: SCE decryption

**Files:** `src/firmware/sce.*`

- [ ] Tests `sce_roundtrip` (the test builds an SPKG-shaped file with made-up keys using `aes_cbc_encrypt`, one compressed CTR section) and `sce_no_matching_key`.
- [ ] Implement.

### Task 5: SLB2 and loader images

**Files:** `src/firmware/slb2.*`, `src/firmware/slsk.*`

- [ ] Tests `slb2_parse`, `slsk_roundtrip` (wrong candidate first, right one second), `slsk_wrong_key`.
- [ ] Implement.

### Task 6: Pipeline, command line, golden tests

**Files:** `src/firmware/installer.*`, `tools/vitaemu-fw/main.cpp`

- [ ] `vitaemu-fw info <pup>`, `vitaemu-fw unpack <pup> <out> [--keys dir]`, `vitaemu-fw slb2 <image> <out> [--keys dir]`.
- [ ] Test `golden_365`: unpack `%VITAEMU_FW_365%\PSP2UPDAT.PUP` to a temporary directory and compare every file it wrote under `PUP`, `PUP_dec`, `SLB2` and `SLB2_dec` with the file of the same name under `%VITAEMU_FW_365%`. Expected: no file differs, none is missing from the reference, and `SLB2_dec/second_loader.bin` and `secure_kernel.bin` are among them.
- [ ] Test `golden_400`: `unpack_slb2` on `%VITAEMU_FW_400%\slb2`, compared with `extracted\slb2` and `decrypted\slb2`.
- [ ] Run the whole suite with both variables set.
