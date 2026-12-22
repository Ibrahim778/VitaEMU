# Milestone 3, stage 1: console format 2, machine core, MeP core

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A generated console whose idstorage and syscon storage pass `second_loader`'s checks, a machine framework with diagnostics, and a MeP-c5 interpreter proven on hand-encoded programs.

**Architecture:** Three independent pieces. (1) `src/boot` and `src/console` gain the data `second_loader` authenticates, built from constants read out of the decrypted loader image. (2) `src/core` is the bus, device, scheduler, CPU interface and diagnostics every later device uses. (3) `src/cpu/mep` is a fresh interpreter around mepulator's ported instruction table. No Sony code runs in this stage.

**Tech Stack:** C++20, MSVC (Visual Studio 2022 generator), CMake, CTest, mbedTLS 3.6.2. Build and test with `sh .superpowers/build.sh [ctest args]`; after editing `CMakeLists.txt` run `cmake -S . -B build` first.

**Spec:** `docs/superpowers/specs/2026-12-21-milestone-3-cmep-design.md` (parent: `2026-12-21-vitaemu-design.md`). Layouts: `docs/boot/snvs.md`, `docs/boot/idstorage.md` ("Leaves second_loader authenticates"), `docs/hardware/cmep-keyring.md`, `docs/hardware/bigmac.md`. Research: `.superpowers/research/m3-*.md`.

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, tests, logs, error messages, commit messages or chat. Published test vectors (FIPS, NIST, RFC, IEEE) are fine.
- Reference checkouts under the scratchpad `refs\` are untrusted: read only, never build or run them; Python that reads them or the user's key files runs with `-I`. In psp2, find constant tables by grep first and read function bodies by line range; never print table bytes.
- Never print the contents of `F:\Vita\sceutils-master\keys_page.txt`, `keys*.py`, or a console's `keyring.bin` / `smi_key.der`.
- Tests on Sony's files read `VITAEMU_KEYS` and `VITAEMU_FW_365` and exit 77 (skip) when unset.
- No guest patching. An unmapped access or unknown instruction stops the run and says where.
- Every departure from hardware goes in `docs/STANDINS.md`.
- mepulator (MIT) may be ported with attribution in `THIRD_PARTY_NOTICES.md`; nothing from psp2, QEMU, Vita3K, zeliboba, rl78prox or qemu-rl78 is copied.
- Tests live in `tests/tests_m3.cpp`, registered like `tests_m2.cpp` (`register_m3_tests` in `tests/test_util.h`, names added to the list in `CMakeLists.txt`).
- Commits: one per task on branch `milestone-3`, only if the user has approved committing; otherwise leave the work uncommitted and keep the ledger.

## Review Focus

1. A format 1 console directory given to `install` or `stage0`: refused with a message that says to create a new console; nothing in the directory is changed. (Task 3)
2. A `second_loader` image whose hash is not in the constants table (another firmware): refused naming the hash; the console and any image are untouched. (Task 1)
3. An interrupt arriving while a `repeat` loop is running, with the handler saving and restoring `$rpb`/`$rpe`/`$rpc`: the loop resumes and runs the right number of iterations. (Task 7)
4. A guest wait that never ends (polling one register forever): the run stops within the detector's window and names the address; a long loop that makes progress (touches other addresses or no MMIO) is not stopped. (Task 5)
5. A trace line for an access to a masked range: shows address and length, never the value, on every channel. (Task 5)

---

### Task 1: Constants from the loader image

**Files:**
- Create: `src/boot/image_constants.h`, `src/boot/image_constants.cpp`
- Create (outside the repository, git-ignored): `.superpowers/tools/find_offsets.py`
- Test: `tests/tests_m3.cpp`; modify `tests/test_util.h`, `tests/tests.cpp`, `CMakeLists.txt`

**Interfaces:**
- Consumes: `sha256(ByteSpan)`, `FormatError`.
- Produces:
  ```cpp
  struct ConsoleSeeds {            // constants second_loader derives console keys from
      Bytes slot204_seed;          // 16 bytes: source of slot 0 for the leaf MAC
      Bytes snvs_seeds;            // 0x60 bytes: sources of slots 0x502, 0x503, 0x504
      Bytes snvs_iv;               // 16 bytes
  };
  struct ImageConstantEntry { const char* name; std::uint32_t offset, size; };
  struct KnownImage { const char* sha256_hex; const char* label; std::vector<ImageConstantEntry> entries; };
  const std::vector<KnownImage>& known_second_loaders();
  // Throws FormatError "second_loader <hash> is not a known build ..." for an unknown body.
  ConsoleSeeds console_seeds_from(ByteSpan second_loader_body);
  ConsoleSeeds console_seeds_from(ByteSpan body, const std::vector<KnownImage>& table);  // for tests
  ```

- [ ] **Step 1: Write the failing tests** `image_constants_lookup` and `image_constants_unknown`: build a 0x400-byte ramp body; a one-entry table with its real SHA-256 and entries `slot204_seed@0x100+16`, `snvs_seeds@0x120+0x60`, `snvs_iv@0x180+16`; check the three fields equal those slices. Unknown: a body differing by one byte throws `FormatError` whose text contains the 64-hex hash and "not a known build". An entry reaching past the body throws `FormatError`.
- [ ] **Step 2: Run** `sh .superpowers/build.sh -R image_constants`. Expected: build fails, `console_seeds_from` undeclared.
- [ ] **Step 3: Implement** the two files. `known_second_loaders()` starts with an empty list.
- [ ] **Step 4: Run again.** Expected: 2 tests pass.
- [ ] **Step 5: Write `find_offsets.py`** (arguments: decrypted `second_loader.bin`, psp2 `second_loader` directory). It parses the byte arrays `s_idStorageKeyslot204Seed` (`slb2.c`), `s_snvsKeySeedsPrimary` and `s_snvsKeySeedsIv` (`snvs.c`) from the C source into memory, searches the binary for each, and prints only: the body's SHA-256, and per array its name, offset, length and match count. It must never print array or file bytes. Each array must match exactly once; otherwise it says so and exits 1.
- [ ] **Step 6: Run it** with `python -I` on `F:\Vita\sceutils-master\3.65-TOOL\SLB2_dec\second_loader.bin`. Expected: three lines with one match each. If an array does not match, the reconstruction's table differs from 3.65: stop and ledger a ruling (the Keys page section "Ernie SNVS Keys" is the fallback source; add a `KeysPage` accessor and use it instead of an image offset).
- [ ] **Step 7: Add the 3.65 TOOL entry** to `known_second_loaders()` (hash, label `"3.65 TOOL"`, three offsets). Add test `image_constants_real_365` (needs `VITAEMU_FW_365`): `console_seeds_from` on the real body returns fields of 16, 0x60 and 16 bytes, none all-zero.
- [ ] **Step 8: Run** `-R image_constants` with the environment set. Expected: 3 pass. **Commit.**

### Task 2: AES-CMAC and XTS

**Files:** Modify `src/crypto/crypto.h`, `src/crypto/crypto.cpp`. Test: `tests/tests_m3.cpp`.

**Interfaces — Produces:**
```cpp
Bytes aes_cmac(ByteSpan key, ByteSpan data);                       // key 16 or 32 bytes; 16-byte tag
// XTS-AES-128, one data unit; tweak is the 16-byte initial tweak value before encryption.
Bytes aes_xts128_encrypt(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data);
Bytes aes_xts128_decrypt(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data);
```

- [ ] **Step 1: Failing tests** `aes_cmac_vectors` (RFC 4493 examples 1-4 for AES-128; NIST SP 800-38B AES-256 examples for 0 and 40 bytes) and `aes_xts_vectors` (IEEE 1619-2007 vectors 1 and 4, 32-byte units; encrypt then decrypt round trip).
- [ ] **Step 2: Run** `-R "aes_cmac|aes_xts"`. Expected: build fails.
- [ ] **Step 3: Implement** over mbedTLS (`mbedtls_cipher_cmac`, `mbedtls_aes_crypt_xts`); enable `MBEDTLS_CMAC_C` and `MBEDTLS_CIPHER_MODE_XTS` in the mbedTLS configuration CMake passes if they are off. Data must be a multiple of 16 bytes and at least 16 for XTS; anything else throws `std::invalid_argument`.
- [ ] **Step 4: Run.** Expected: 2 pass. **Commit.**

### Task 3: Console format 2

**Files:**
- Create: `src/console/console_data.h`, `src/console/console_data.cpp`
- Modify: `src/console/console.{h,cpp}`, `src/console/idstorage.{h,cpp}`, `src/boot/install.{h,cpp}`, `tools/vitaemu-fw/main.cpp`, `tests/tests_m2.cpp` (call sites only)
- Test: `tests/tests_m3.cpp`

**Interfaces:**
- Consumes: `ConsoleSeeds`, `aes_cmac`, `aes_xts128_*`, `aes_ecb_*`, `aes_cbc_*`, `Console::slot`.
- Produces:
  ```cpp
  struct DerivedConsoleKeys { Bytes leaf_mac_key /*16*/, snvs_data /*32*/, snvs_tweak /*32*/, snvs_cmac /*32*/; };
  DerivedConsoleKeys derive_console_keys(const Console&, const ConsoleSeeds&);
  Bytes build_leaf_section(ByteSpan first16, const Console&, const DerivedConsoleKeys&);   // 0x100 bytes
  bool  verify_leaf_section(ByteSpan section, const Console&, const DerivedConsoleKeys&);
  Bytes seal_snvs_management(std::uint32_t flags, std::uint32_t status, const DerivedConsoleKeys&);   // 32 stored bytes
  Bytes seal_snvs_sector(std::uint32_t index, ByteSpan plain32, const DerivedConsoleKeys&);
  Bytes open_snvs_sector(std::uint32_t index, ByteSpan stored32, const DerivedConsoleKeys&);
  struct ConsoleDataReport { bool pscode_ok, openpsid_ok, snvs_management_ok; std::uint32_t os_version; };
  ConsoleDataReport verify_console_data(const Console&, const ConsoleSeeds&);               // the loader's checks, in host code
  // changed:
  void adopt_firmware(Console&, const PupImages&, const SmiKeys&, const ConsoleSeeds&);
  // Console: format() == 2; scratchpad() -> Bytes& (0x100, zero); psCode(), openPsId() accessors.
  ```
- Rules, all from `docs/boot/snvs.md` and `docs/boot/idstorage.md`:
  - `leaf_mac_key` = first 16 bytes of AES-128-ECB-encrypt(first 16 bytes of slot 0x204, `slot204_seed`). **Stand-in:** the real function `0x10000001` carries a key-size field of 0 whose meaning is unknown; 128-bit is chosen. Add to `docs/STANDINS.md`.
  - `snvs_*` = the three 32-byte thirds of AES-256-CBC-encrypt(slot 0x216, `snvs_iv`, `snvs_seeds`).
  - Leaf section: bytes 0-0x0F `first16`, 0x10-0xD7 zero, 0xD8-0xE7 = AES-128-ECB-encrypt(`leaf_mac_key`, AES-256-CMAC(slot 0x212, bytes 0-0xD7)), rest zero.
  - PsCode section at offset 0xA0 of leaf 0x44; OpenPSID section from offset 0x128 of leaf 0x46 into leaf 0x47 (first 0xD8 bytes in 0x46, the remaining 0x28 in 0x47).
  - Raw PsCode for the `dev` profile: company code 1, product code 0x0101, product sub code 0x0010, factory code 0, other bytes zero; record the choice in `docs/boot/idstorage.md` and check the product code against `docs/boot/kbl-param.md` (ledger a ruling if that page says otherwise). OpenPSID: 16 random bytes fixed at `Console::create`.
  - SNVS: sector 0 plain = 8 zero bytes, flags, status, CMAC-128(first 16 of `snvs_cmac`, bytes 0-0x0F followed by 48 zeros); sector 1 plain = eight LE words, words 0-3 the installed version, 4-7 `0xDEADBEEF`. Stored form: XTS-AES-128, data key first 16 of `snvs_data`, tweak key first 16 of `snvs_tweak`, tweak = `index << 1` little-endian. Sector `n` is at `nvs[n*0x20]`.
  - `adopt_firmware` writes the leaves, seals sectors 0 (flags 0, status 0) and 1, then does what it did before. NVS bytes 0x480, 0x481, 0x4A0 keep their milestone 2 values; add a comment at each citing the loader behaviour it selects (from the research file's command table), and fix the "QA token flag" comment the milestone 2 review flagged.
  - `console.json` `"format": 2`; `scratchpad.bin` saved and loaded (0x100 bytes); loading format 1 throws `FormatError` containing "format 1" and "console new". `save_state` writes `scratchpad.bin` too.
  - `vitaemu-fw install`: decrypt `second_loader.enc` from the PUP's `boot_slb2` with the existing loader-key path, call `console_seeds_from`, pass to `adopt_firmware`. All of this happens before any file is written.

- [ ] **Step 1: Failing tests:**
  - `console_keys_derive`: with fixed fake slots and seeds, the four keys have the stated sizes, differ from each other, and change when slot 0x204 or 0x216 changes (respectively only `leaf_mac_key`, only the three SNVS keys).
  - `leaf_section_roundtrip`: `verify_leaf_section(build_leaf_section(...))` is true; flipping any one of bytes 0, 0xD7, 0xD8, 0xE7 makes it false; flipping byte 0xE8 does not; another console's keys make it false.
  - `snvs_seal_open`: `open(seal(x)) == x` for sectors 1 and 21; sector 1's stored bytes differ from sector 2's for the same plaintext; management sector opens to a CMAC that verifies, and a flipped bit in its first 16 stored bytes fails.
  - `console_format2`: after `adopt_firmware` on the synthetic firmware with fake seeds, `verify_console_data` reports all three true and `os_version == 0x03650000`; the PsCode and OpenPSID read back through `IdStorage::leaf` at the stated offsets; save and load round-trips including `scratchpad.bin`.
  - `console_format1_refused`: a directory saved with `"format": 1` throws on load with both phrases; its files are byte-identical afterwards.
  - `install_unknown_loader`: the CLI-level helper given a PUP whose `second_loader` hash is unknown throws naming the hash, with the console directory and image path untouched.
- [ ] **Step 2: Run** `-R "console_keys|leaf_section|snvs_seal|console_format|install_unknown"`. Expected: build fails.
- [ ] **Step 3: Implement.** Update the milestone 2 tests' `adopt_firmware` calls with a `fake_console_seeds()` helper.
- [ ] **Step 4: Run the whole suite** with and without the environment. Expected: all pass or skip; `golden_365`, `stage0_365` still pass.
- [ ] **Step 5: Add `console_data_real_365`** (needs both variables): create a seeded console, adopt the real 3.65 PUP with seeds from the real loader, `verify_console_data` all true. Run it. Expected: pass.
- [ ] **Step 6: Update** `docs/STANDINS.md` entries 4 and 7 and README's console file table. **Commit.**

### Task 4: Bus, devices, scheduler, CPU interface

**Files:** Create `src/core/bus.{h,cpp}`, `src/core/device.h`, `src/core/scheduler.{h,cpp}`, `src/core/cpu.h`. Modify `CMakeLists.txt` (library `vitaemu_core`). Test: `tests/tests_m3.cpp`.

**Interfaces — Produces:**
```cpp
using Addr = std::uint32_t;
enum class Access { Read, Write, Execute };
struct BusFault { Addr addr; unsigned size; Access access; };           // unmapped or refused

class Device {
public:
    virtual ~Device() = default;
    virtual const char* name() const = 0;
    virtual std::uint32_t read(Addr offset, unsigned size) = 0;          // size 1, 2 or 4; little-endian value
    virtual void write(Addr offset, unsigned size, std::uint32_t value) = 0;
    virtual void reset() {}
};
class UnmappedOffset : public std::runtime_error { /* thrown by a device for an offset it does not model */ };

class Ram { public: explicit Ram(std::size_t size); Bytes& bytes(); };   // shared by pointer between mappings

class Bus {
public:
    void map_ram(Addr base, std::shared_ptr<Ram> ram, std::size_t ram_offset, std::size_t size, const char* name);
    void map_device(Addr base, Addr size, std::shared_ptr<Device> dev);
    // Return false and fill *fault on an unmapped address or a device's UnmappedOffset; never a default value.
    bool read(Addr addr, unsigned size, std::uint32_t& value, BusFault* fault);
    bool write(Addr addr, unsigned size, std::uint32_t value, BusFault* fault);
    bool read_block(Addr addr, std::span<std::uint8_t> out);              // RAM only; for DMA and loaders
    bool write_block(Addr addr, ByteSpan data);
    const char* region_name(Addr addr) const;                             // "unmapped" if none
    void set_observer(class BusObserver*);                                // sees every device access (Task 5)
};

using Picoseconds = std::uint64_t;
class Scheduler {
public:
    Picoseconds now() const;
    void advance(Picoseconds dt);                                         // fires due events in time order
    std::uint64_t schedule(Picoseconds delay, std::function<void()> fn);  // returns id
    void cancel(std::uint64_t id);
    Picoseconds until_next_event() const;                                 // UINT64_MAX if none
};

enum class StopReason { Budget, Sleep, Fault, Requested };
struct RunResult { std::uint64_t cycles; StopReason reason; };
class Cpu {
public:
    virtual ~Cpu() = default;
    virtual RunResult run(std::uint64_t max_cycles) = 0;
    virtual void set_irq(unsigned line, bool level) = 0;
    virtual void reset() = 0;
    virtual std::uint32_t pc() const = 0;
};
```
- Overlapping mappings are a programming error: `map_*` throws `std::logic_error`.
- A multi-byte access must lie inside one mapping; one that straddles two is a fault.
- RAM mapped at two addresses is one storage.

- [ ] **Step 1: Failing tests** `bus_ram_alias` (write at one alias, read at the other, all three sizes, little-endian), `bus_device` (a counting test device sees offset, size and value; `UnmappedOffset` becomes a fault with the full address), `bus_unmapped` (read and write fault with address, size, access; no value returned; straddling access faults), `bus_overlap_throws`, `bus_blocks` (block copy across RAM, refused across a device), `scheduler_order` (events at equal and different times fire in time then insertion order; `cancel`; an event scheduling another during `advance` fires if due).
- [ ] **Step 2: Run** `-R "bus_|scheduler_"`. Expected: build fails.
- [ ] **Step 3: Implement.** Region lookup by sorted vector and binary search.
- [ ] **Step 4: Run.** Expected: 6 pass. **Commit.**

### Task 5: Diagnostics

**Files:** Create `src/core/diagnostics.{h,cpp}`. Test: `tests/tests_m3.cpp`.

**Interfaces — Produces:**
```cpp
enum class Channel { Mmio, Uart, Mailbox, Emmc, Syscon, Event };
struct MmioRecord { std::uint32_t pc; Addr addr; unsigned size; bool write; std::uint32_t value; bool masked; };
struct StopReport { std::string kind;      // "unmapped access", "unknown instruction", "stuck wait", "guest failure"
                    std::uint32_t pc; std::string detail; std::vector<MmioRecord> recent; };

class Diagnostics : public BusObserver {
public:
    void enable(Channel, bool on);
    void set_sink(std::function<void(const std::string& line)>);          // default: discard
    void mask_range(Addr base, Addr size);                                 // values in here are never formatted
    void on_access(std::uint32_t pc, Addr addr, unsigned size, bool write, std::uint32_t value) override;
    void note_instructions(std::uint64_t n);                               // called by the CPU loop
    void event(Channel, const std::string& text);                          // text must not contain payload bytes
    void payload(Channel, const std::string& what, std::size_t length);    // "<what>: <length> bytes"
    void stop(std::string kind, std::uint32_t pc, std::string detail);
    bool stopped() const; const StopReport& report() const;
    void set_stuck_window(std::uint64_t instructions);                     // default 50'000'000
    static std::string format(const MmioRecord&);                          // masked: "R32 e0030000 <masked>"
};
```
- Stuck-wait rule: within a window of `stuck_window` instructions, at least one MMIO access happened, every access was a read, and at most two distinct addresses were read. Then `stop("stuck wait", ...)` naming them. Any write, or a third address, restarts the window.
- `recent` keeps the last 16 accesses; masked ones keep `value == 0`.
- `StopReport::detail` and every formatted line are built only from addresses, sizes, names and lengths.

- [ ] **Step 1: Failing tests** `diag_mask` (a masked access formats without its value on the sink and in `recent`; an unmasked one shows it; channel off means no line), `diag_stuck_wait` (one address polled past the window stops and names it; two addresses likewise; a loop reading three addresses, a loop with one write per window, and a loop with no MMIO at all do not stop), `diag_stop_report` (first stop wins; `recent` has the last 16 in order).
- [ ] **Step 2: Run** `-R diag_`. Expected: build fails.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: 3 pass. **Commit.**

### Task 6: MeP decoder and base instructions

**Files:**
- Create: `src/cpu/mep/mep.h`, `src/cpu/mep/mep.cpp`, `src/cpu/mep/mep_insn.inc` (the ported table), `src/cpu/mep/mep_decode.cpp`
- Create: `docs/hardware/mep.md`
- Modify: `THIRD_PARTY_NOTICES.md`, `CMakeLists.txt` (library `vitaemu_mep`)
- Test: `tests/tests_m3.cpp`, with a small assembler helper `tests/mep_asm.h` (functions returning encodings for the instructions the tests need)

**Interfaces:**
- Consumes: `Bus`, `Cpu`, `Diagnostics`.
- Produces:
  ```cpp
  class MepCpu : public Cpu {
  public:
      MepCpu(Bus&, Diagnostics&);
      std::uint32_t gpr[16];                 // 13 tp, 14 gp, 15 sp
      std::uint32_t ctrl[32];                // 0 pc, 1 lp, 2 sar, 4 rpb, 5 rpe, 6 rpc, 7 hi, 8 lo, 16 psw, 17 id, 18 tmp, 19 epc, 20 exc, 21 cfg, 23 npc, 26 opt, 27 rcfg, 28 ccfg
      RunResult run(std::uint64_t max_cycles) override;
      void set_irq(unsigned line, bool level) override;
      void reset() override;
      std::uint32_t pc() const override;
      void set_pc(std::uint32_t);
      std::uint64_t instructions() const;
  };
  ```
- Source: mepulator `src/insn.in` (140 patterns: bit string, fields, body). Port every pattern into `mep_insn.inc` as a static table of `{mask, match, length, handler}` plus handler bodies, keeping its semantics. The Python generator is not used; the table is checked in. Keep a comment per entry with the mnemonic.
- Decode: a 65536-entry table indexed by the first 16-bit word, built once from the masks (most specific match wins, as mepulator's sort does); 32-bit instructions fetch the second word in the handler.
- A word that matches nothing: this task stops the run through `Diagnostics::stop("unknown instruction", pc, hex of the word)`. (Task 7 adds the exception.)
- A bus fault on fetch, load or store: `Diagnostics::stop("unmapped access", pc, ...)`, `StopReason::Fault`.
- `fsft` and a taken branch in the two-instruction tail of a `repeat`: settle both from the binutils CGEN description of MeP (`cpu/mep-core.cpu` in the binutils-gdb repository, fetched read-only) or Toshiba's MeP core documentation, not from mepulator and not from memory. Write what was found, with the source, in `docs/hardware/mep.md`; where mepulator differs, follow the documentation and say so there.
- One cycle per instruction.
- The control register numbers in the comment above are from memory of the MeP register map: check each against the documentation before relying on it, and correct the comment if one is wrong.

- [ ] **Step 1: Read** mepulator's `tests/mepulator_tests.cpp` instruction cases (it has published AES/SHA vectors near lines 705-826 for its device tests: skip that range) and list the instruction cases to port.
- [ ] **Step 2: Failing tests**, hand-encoded programs run to a `Budget` stop, checking registers and memory:
  - `mep_moves_arith` (mov, add, add3, advck3, sub, sbvck3, neg, slt3, sltu3, and, or, xor, nor, shifts by register and immediate, extb/exth/extub/extuh, movu, movh)
  - `mep_load_store` (sb/sh/sw/lb/lh/lw/lbu/lhu with every addressing form in the table: register, sp-relative, tp-relative, 16-bit displacement, absolute 24-bit), little-endian
  - `mep_branches` (bra, beqz, bnez, beqi, bnei, blti, bgei, beq, bne, bsr 12 and 24-bit, jmp, jsr, ret; lp set correctly)
  - `mep_optional_groups` (bit ops bsetm/bclrm/bnotm/btstm/tas, mul/mulu/mulr/mulru/madd, div/divu, abs, ave, min/max, clip, sadd/ssub, ldz, fsft per the documentation)
  - `mep_ctrl_regs` (stc/ldc round trip for every writable control register; read-only and masked bits behave per the MeP documentation)
  - `mep_unknown_stops` (an unassigned encoding stops with kind "unknown instruction" and the right pc), `mep_fetch_fault` (running into unmapped memory stops with "unmapped access")
  - `mep_decode_total`: every one of the 65536 first words either decodes to exactly one table entry or to none, and each of the 140 entries is reached by at least one word.
- [ ] **Step 3: Run** `-R mep_`. Expected: build fails.
- [ ] **Step 4: Implement** the table, decoder and interpreter loop.
- [ ] **Step 5: Run.** Expected: all `mep_` tests pass. Add the MIT notice. **Commit.**

### Task 7: MeP exceptions, interrupts, control bus, repeat, sleep

**Files:** Modify `src/cpu/mep/mep.{h,cpp}`; create `src/cpu/mep/mep_control_bus.{h,cpp}`. Test: `tests/tests_m3.cpp`.

**Interfaces — Produces (added to `MepCpu`):**
```cpp
std::uint32_t control_bus_read(std::uint32_t reg);     // ldcb
void control_bus_write(std::uint32_t reg, std::uint32_t value);   // stcb
void set_clock_hz(std::uint64_t hz);                   // for the timer; default 56'000'000
bool sleeping() const;
```
- Vectors (4 bytes apart) at the base `$cfg` bit 4 selects: +0x00 reset, +0x04 NMI, +0x08 reserved instruction, +0x0C zero divide, +0x10 break, +0x14 software interrupt, +0x18 debug, +0x1C DSP, +0x20 coprocessor, +0x30 + 4n hardware interrupt n. The two bases and every `$psw`/`$epc`/`$npc`/`$exc` detail come from the MeP documentation (same source as Task 6), written into `docs/hardware/mep.md`. `secure_kernel`'s use (research file A2, A4) is the cross-check, not the definition.
- Reserved instruction and zero divide raise their exceptions. `Diagnostics` gets an `event` for each; a machine option `stop_on_reserved_instruction` (default on) also stops the run, since no code in this milestone is expected to take that exception deliberately.
- Interrupt controller on control-bus registers 0 and 2 to 7, as `secure_kernel` and `second_loader` use them (research A2 step 4, A4): enable, per-line level fields, the current priority, and register 0 exposing the active interrupt number in bits 7:3 until the handler writes it. An interrupt is taken only when `$psw` allows it and its level beats the current one.
- `repeat`/`erepeat`: the loop is defined only by `$rpb`, `$rpe`, `$rpc` and the documented `$psw`/`$opt` state; there is no host-side "in repeat" flag. Saving those registers, running other code, and restoring them resumes the loop.
- Timer on control-bus registers 0x400 to 0x405 as `second_loader/timer.c` uses it (research §3 "Non-MMIO", §7): counts with executed cycles at `clock_hz`; 0x404 bit 0 sets on expiry.
- `sleep`: `run` returns `StopReason::Sleep` and `sleeping()` is true until an enabled interrupt is pending; then execution continues at the handler, and `reti` returns after the `sleep`.
- `swi n`, `halt`, `syncm`, `ei`, `di`, `reti`, `break`, `dret` per the documentation.

- [ ] **Step 1: Failing tests:**
  - `mep_exception_ri` and `mep_exception_zdiv`: vector taken, `$epc` and `$exc` per the documentation, handler `reti`s to the documented address; with `stop_on_reserved_instruction` on, the run stops after entering the handler state is recorded.
  - `mep_swi`: `swi 0..3` vector to +0x14 with the right `$exc` field; masked when `$psw` disables it, per the documentation.
  - `mep_irq_basic`: line 8 raised with interrupts enabled vectors to +0x50; disabled, it stays pending and is taken at `ei`.
  - `mep_irq_priority`: a lower-level line does not preempt a higher one; a higher one nests.
  - `mep_irq_active_number`: inside the handler for line 5, `ldcb` of register 0 gives 5 in bits 7:3, and still does after the line drops; after the handler's write it clears. (Mepulator defect 1.)
  - `mep_repeat_basic`: `repeat` and `erepeat` run the documented number of iterations, including a count of 0 and 1.
  - `mep_repeat_context_switch`: an interrupt during a loop whose handler saves `$rpb/$rpe/$rpc`, zeroes them, runs its own `repeat`, restores and `reti`s: the outer loop completes with the right count. (Defect 2; Review Focus 3.)
  - `mep_repeat_tail_branch`: the documented behaviour for a taken branch in the tail. (Defect 3.)
  - `mep_sleep_wake`: `sleep` returns `Sleep`; a masked line does not wake it; an enabled one does and execution resumes after `reti`.
  - `mep_timer`: programmed for N microseconds at 56 MHz and at 111 MHz, bit 0 of 0x404 sets after the matching cycle count and not before.
  - `mep_cfg_vector_base`: both settings of `$cfg` bit 4.
- [ ] **Step 2: Run** `-R mep_`. Expected: the new tests fail (unknown instruction or wrong state).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the whole suite**, with and without the environment. Expected: all pass or skip.
- [ ] **Step 5: Docs:** finish `docs/hardware/mep.md` (what is implemented, the two settled points, the stand-ins: `$ccfg` reports no cache, one cycle per instruction); add those two to `docs/STANDINS.md`; README status line. **Commit.**

---

## After the last task

One fresh reviewer on the most capable model over the whole stage (plan, spec, Review Focus, ledger rulings), then fix Critical and Important findings test-first. Stage 2's plan is written only after that.
