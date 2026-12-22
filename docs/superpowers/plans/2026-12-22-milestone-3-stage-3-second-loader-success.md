# Milestone 3 Stage 3: second_loader Reaches Success — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task (the user chose Native execution). Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Sony's 3.65 `second_loader` runs on the emulated security processor from stage 0 to its success exit: the kernel boot loader is loaded and verified in memory, `secure_kernel.enp` is at its shared address, the ARM reset is released and the core sleeps.

**Architecture:** The devices stage 2 left out are added behind the same `Device`/`Bus` interfaces: the SD host controller with an eMMC card over the installed `BlockDevice`, SPI 0 with a host model of the syscon, the bignum unit, the DDR controller. The stage is a bring-up against one binary, so every task ends by running the real loader and comparing where it stops with a stop predicted beforehand from the loader's source.

**Tech Stack:** C++20, MSVC (VS 2022), CMake, mbedTLS (already vendored), the project's own test runner (`tests/tests.cpp`).

**Spec:** `docs/superpowers/specs/2026-12-21-milestone-3-cmep-design.md` (stage 3 row of "Stages and acceptance"; "Devices"; "Syscon host model"). Hardware facts: `.superpowers/research/m3-second-loader-hardware.md` (git-ignored working notes), sections 2 to 7.

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents, logs, error messages, tests or commit messages. Real material is read at run time from `VITAEMU_KEYS` and `VITAEMU_FW_365`; tests needing them exit 77 (skipped) when unset.
- psp2 is read as specification only, through the table-row filter, by line range; no code or constant copied. Its key tables are never read.
- No guest patching beyond the recorded SMI modulus swap. No device answer chosen because "it makes the loader continue": each behaviour cites the loader source line or a document, or is recorded in `docs/STANDINS.md` as a stand-in.
- No silent tolerance: an unmapped access, an unknown register, an unknown device function or an unknown card or syscon command stops the run (the syscon's documented "unknown command" result is the one exception the spec allows, and it is reported).
- Traces never show syscon or eMMC payload bytes, bignum operands or key-bearing values: lengths only.
- **Bring-up rule.** Each task states the stop it predicts for the real run. A different stop is a finding: it is ledgered with the loader source line that explains it before any model changes.
- **A Bigmac refusal in the real run is a finding about this project's slot rules.** It is resolved from the source and the keyring page, never by loosening a rule until the loader passes.
- **If the loader rejects the SMI leaf despite the modulus swap, stop and report to the user** (spec).
- Work stays uncommitted until the user asks. Never push.
- Build and test: `sh .superpowers/build.sh [ctest args]`; after `CMakeLists.txt` changes, re-run CMake configure. Every new behaviour gets its own test function.

## Decisions settled before code

**Address inventory** (research section 3 against `cmepmap`). Already built: keyring, read-out window, Bigmac, mailbox word, boot status, status block, eMMC engine `+0/+8/+0x14`, GPIO 0/1, UART, the pervasive registers of the tables' first block. Missing, by task:

| Address | What | Task |
|---|---|---|
| `0xE0B00000` | SDIF 0 | 2 |
| `0xE0A00000` | SPI 0 | 3 |
| `0xE6000000`-`0xE60083FF` | DDR controller | 4 |
| `0xE0070004` | eMMC engine status (bit 0 must read 0) | 4 |
| `0xE31000C0`, `0xE3104000`-`0xE31040AC` | pervasive bus-idle handshake, VID read-backs | 4 |
| `0xE0040000` | bignum; done flag at `0xE0020020` | 5 |
| `0xE0020100`-`0xE002013C` | 16 key words (already masked storage) | - |

**Stage 0 defect found by this inventory.** Stage 0 leaves slot 0x501 word 0 = 1. first_loader writes `(mode & 0x40 ? 3 : 0) | (mode == 0x20 ? 1 : 0) | (mode & 4 ? 8 : 0)` (fl/boot.c:482-484); a normal eMMC boot is mode 0x22 (the external-boot probe returns 0 when its request line is low, fl/boot.c:2240-2243, 631-633), so word 0 is 0. second_loader refuses anything else at step 'D' (`0xE0062020 & 7`, sl/boot.c:635). Fixed in Task 1.

**Bigmac functions the remaining steps use.** Built: copy `0x2080`, fill `0x208C`, AES-128/256 ECB and CBC with slot or external key, CMAC-128/256, SHA-256, HMAC-SHA256 in pieces, `0x10000001`. Missing: **AES-CTR** (chain mode 4, function `0x21A1`), which decrypts every SELF segment (sl/self_auth.c:1022-1027). The loader byte-reverses the 16-byte counter before the call and again after it, and carries the result to the next piece (sl/self_auth.c:1161-1186), so the device takes the counter least significant byte first and leaves the advanced counter in the IV buffer. Added in Task 1.

**Syscon profile (`dev`).** Version `0x01000306` (devkit on 3.60-3.68, `docs/hardware/ernie.md`); hardware info `0x00416000` (PDEL-1000, `docs/boot/kbl-param.md`); status bit 6 clear. What these select in the loader:

| Check | Source | Outcome |
|---|---|---|
| version > `0x000802FF` | sl/boot.c:158 | passes |
| version ≥ `0x01000004` | sl/syscon.c:201 | command `0x0080` payload `0x12` |
| model `0x41` in the devkit list | sl/boot.c:138-151 | POST codes on GPIO 0, DIP switches read from the scratchpad |
| model ≤ `0x7F` | sl/boot.c:167 | `0xE3100180 = 0x10` |
| hardware info bit 5 clear | sl/syscon.c:232 | command `0x0006` fails, tolerated |
| version ≥ `0x00090903`, status bit 6 clear | sl/snvs.c:265-266 | handshake 0x0F runs; SNVS through command `0x00D2` |
| wake-up factor bit 7 clear | sl/boot.c:189 | cold boot |

**Handshake keys.** The syscon model takes them from the Keys page (`KeysPage::keyset`), the loader from tables in its image. An env-gated test compares the two by equality only before the long run depends on it.

**Expected KBL contents.** `%VITAEMU_FW_365%\SLB2_dec\kernel_boot_loader.self.seg00`-`seg03` are sceutils' extraction; the sizes add up to the SELF's, so segments are not compressed. The acceptance test hashes guest memory at each segment's load address against these files and skips the comparison (not the test) when the directory lacks them.

**Mailbox.** The acceptance test asserts the sequence of values written to `0xE0000000`, not the final read value; the write rule is then recorded from what the binary does.

**Run length.** Delays are real timer waits (4 ms before each syscon command, 10 ms polls), so the run is tens to hundreds of millions of instructions. Task 2 measures the Debug interpreter's speed; if the full run would exceed two minutes, the real-firmware tests are registered for a RelWithDebInfo build of the test runner instead.

## Review Focus

1. A syscon reply that is late, malformed or carries the retry bit: the transport must resend as the loader does, not hang or accept garbage. Pinned by `syscon_transport_retry` (Task 3).
2. A card command outside the modelled set, or a read past the end of the device: a stop naming the command, never zeros. Pinned by `emmc_card_unknown_stops` (Task 2).
3. An ADMA2 table that points outside RAM or never ends: a stop, with no partial host-side allocation. Pinned by `sdif_adma_bad_table` (Task 2).
4. Syscon and eMMC payloads, bignum operands in traces: lengths only. Pinned by `stage3_traces_masked` (Task 6).
5. A console that was not sealed for this firmware (wrong SNVS version word, missing leaves): the loader's own failure path runs to its power-off and the tool exits 1 with the UART text. Pinned by `second_loader_rejects_unsealed_console` (Task 6).

---

### Task 1: Corrections and load-bearing carry-forwards

**Files:** modify `src/machine/stage0.cpp`, `src/hw/cmep/bigmac.cpp`, `src/hw/soc/gpio.cpp`, `src/cpu/mep/mep_control_bus.cpp`, `src/core/diagnostics.{h,cpp}`, `docs/boot/stage0.md`, `docs/hardware/bigmac.md`; tests in `tests/tests_hw.cpp`, `tests/tests_machine.cpp`, `tests/tests_core.cpp` (or wherever the existing timer and stuck-wait tests live).

**Produces:** slot 0x501 word 0 = 0; Bigmac function field mode 4 = AES-CTR; `Gpio::on_output` fires on any change of a driven level; a stuck-wait detector that sees "poll, delay, repeat".

- [ ] Tests first, each its own function, each watched failing:
  - `stage0_boot_parameters_normal_boot`: after `machine_stage0`, slot 0x501 reads word 0 = 0 and word 7 = revision << 28 through the read-out window.
  - `bigmac_aes_ctr`: function `0x21A1` with the NIST SP 800-38A F.5.1 key, counter (written byte-reversed into the IV buffer) and four blocks gives the published ciphertext; the IV buffer then holds the byte-reversed counter advanced by four; two calls of two blocks give the same bytes; a slot destination is refused; a length that is not whole blocks is refused.
  - `gpio_output_edge_on_direction`: a pin latched high that becomes an output fires `on_output(pin, true)`; becoming an input again fires nothing.
  - `timer_compare_not_above_count`: starting the timer with compare ≤ count sets status bit 0 at the next tick (the loader's delay of 0 µs must end).
  - `stuck_wait_sees_poll_with_delay`: a guest loop that reads one device register, runs a timer delay through the control bus, and repeats, stops as a stuck wait once the window passes; the same loop whose register changes value does not.
- [ ] Implement. Stuck-wait rule: control-bus timer accesses do not count as "another address"; a window is stuck when every memory-mapped access in it is a read of the same one or two addresses returning unchanged values.
- [ ] Run the suite with and without the firmware variables. Expected: all pass; the real run still stops at `0xE0B0002F`.
- [ ] Record the stage 0 correction in `docs/boot/stage0.md` and CTR in `docs/hardware/bigmac.md` (with its STANDINS row: counter byte order and write-back inferred from the caller).

### Task 2: SD host controller and eMMC card

**Files:** create `src/hw/soc/sdif.{h,cpp}`, `src/hw/emmc/card.{h,cpp}`, `tests/tests_storage_hw.cpp`, `docs/hardware/sdif-emmc.md`; modify `src/machine/cmep_machine.{h,cpp}` (`void attach_emmc(BlockDevice&)`, SDIF 0 at `cmepmap::sdif0`, size 0x100), `src/machine/run_command.cpp`, `CMakeLists.txt`.

**Interfaces:**
- `class EmmcCard { explicit EmmcCard(BlockDevice&, EventSink); struct Reply { enum Kind { None, R1, R2, R3 } kind; std::array<std::uint32_t,4> words; bool busy; }; bool command(unsigned index, std::uint32_t arg, Reply&); bool read_data(std::span<std::uint8_t>); ... }` — state machine for CMD0, 1, 2, 3, 6, 7, 8, 9, 12, 13, 16, 17, 18, 23 per research section 4; CID, CSD and EXT_CSD generated for the device's sector count (EXT_CSD bytes 212-215 sector count, byte 196 = 3, CSD SPEC_VERS 4); OCR ready on the first CMD1.
- `class Sdif : public Device { Sdif(Bus&, Diagnostics&, EventSink); void attach(EmmcCard*); }` — registers of the research's SDIF table: software reset `+0x2F` self-clearing; present state `+0x24` (card present and stable when a card is attached; inhibits clear); clock `+0x2C` bit 1 follows bit 0; power, host control, timeout stored; command write at `+0x0E` runs the command at once and sets normal status bits (command complete; transfer complete; buffer read ready for PIO); status `+0x30/+0x32` write-one-to-clear; PIO at `+0x20`; ADMA2 walk from `+0x58` through the bus (8-byte entries; attribute bits valid, end, act = transfer).
- Any register or width outside the table stops the run ("unknown sdif register").

- [ ] Tests first (`tests_storage_hw.cpp`), each watched failing: `emmc_card_identification` (CMD0-CMD3-CMD9-CMD7 replies and state bits); `emmc_card_ext_csd` (512 bytes, sector count field equals the device's); `emmc_card_switch_and_status` (CMD6 then CMD13 ready); `emmc_card_reads` (CMD17, CMD23+CMD18 return the device's sectors; CMD12 ends an open read); `emmc_card_unknown_stops` (CMD24, CMD5, a read past the end, a command in the wrong state: each a stop naming the command); `sdif_reset_and_clock`; `sdif_command_status_bits` (W1C; R2 packed as the loader unpacks it, sl/sdif_emmc.c:812-829); `sdif_pio_read`; `sdif_adma_read` (two descriptors, data lands at both targets); `sdif_adma_bad_table` (target outside RAM; no end bit within 0x100 bytes; block count larger than the table: each a stop, guest memory untouched); `sdif_unknown_register_stops`.
- [ ] Implement card, host, machine wiring; `run_second_loader` attaches the installed image.
- [ ] **Predicted real stop:** an unmapped access in `0xE0A00000`-`0xE0A000FF` (SPI 0: syscon init runs inside the first CMD1, sl/sdif_emmc.c:174-177). Run it; ledger the stop and the instruction count; measure instructions per second.
- [ ] Update `second_loader_reaches_sdif` → `second_loader_reaches_spi` with the new single stop. Write `docs/hardware/sdif-emmc.md`.

### Task 3: SPI 0, the syscon transport and the plain commands

**Files:** create `src/hw/soc/spi.{h,cpp}`, `src/hw/syscon/syscon_model.{h,cpp}`, `tests/tests_syscon.cpp`, `docs/hardware/syscon-model.md`; modify `src/hw/soc/gpio.cpp` (status semantics as sl/gpio.c:33-239 reads them), `src/machine/cmep_machine.{h,cpp}`, `src/machine/run_command.{h,cpp}`, `docs/STANDINS.md`, `CMakeLists.txt`.

**Interfaces:**
- `struct SysconProfile { std::uint32_t version = 0x01000306, hardware_info = 0x00416000; std::string build = ...; std::uint32_t wakeup_factor; ... };`
- `struct SysconInputs { SysconProfile profile; Bytes nvs; Bytes scratchpad; SysconKeyset keyset_b, keyset_f; };`
- `class SysconModel { SysconModel(SysconInputs, Random&, Diagnostics&, EventSink); Bytes exchange(ByteSpan tx); bool powered_off() const; }` — one call per SPI transfer: parses `[cmd lo, cmd hi, len, payload, ~sum]`, answers `[status, x, len, result, data, ~sum]`. Two-phase commands answer "busy" on the first send, set status bit 5 on the `0x0000` poll, and give the result on the resend (sl/syscon.c:1013-1044). A bad checksum gets the syscon's checksum-error result. An unknown command gets the unknown-command result and an event.
- `class Spi : public Device { Spi(Diagnostics&, EventSink); std::function<Bytes(ByteSpan)> on_transfer; void start(); }` — registers of the research's SPI row; the transfer happens when GPIO 0 pin 3 rises (`Gpio::on_output`), after which GPIO 0 pin 4 is raised and the reply sits in the RX FIFO.
- `CmepMachine::attach_syscon(SysconInputs)`.

Commands in this task: `0x0000`, `0x0001`, `0x0002`, `0x0005`, `0x0006` (error result: hardware info bit 5 clear), `0x0003`, `0x0010`, `0x0080`, `0x0100`, `0x0800`, `0x088E`, `0x0888`, `0x00B2`, `0x00C0` (event "power off"; the run ends), `0x0090` (scratchpad), `0x1082` (NVS), `0x1100`. Handshakes and `0x00D2` are Task 5; until then they stop the run ("syscon command not built yet"), so the predicted stop below holds.

- [ ] Tests first, each watched failing: `spi_fifo_registers`; `spi_transfer_on_request_line` (pin 3 rise runs the transfer, pin 4 status latches, RX count falls to 0 as words are read); `syscon_packet_format` (checksums both ways; reply length rule); `syscon_two_phase` (busy, poll, resend); `syscon_transport_retry` (bad checksum → error result; the model never answers a truncated packet with data); `syscon_version_and_info`; `syscon_nvs_and_scratchpad_reads` (bounds: a read past the store is the syscon's error result); `syscon_unknown_command` (result plus event); `syscon_power_off_ends_run`; `gpio_status_semantics` (interrupt mode 3 latch and acknowledge as the loader uses them).
- [ ] Implement.
- [ ] **Predicted real stop:** an unmapped access in the DDR controller, `0xE6000000`-`0xE60083FF` (step 7, sl/ddrc.c), after POST codes A, C, D, E in order on GPIO 0. Run; ledger.
- [ ] Update the real-firmware test to the new stop and assert the POST code sequence so far. Write `docs/hardware/syscon-model.md`; STANDINS rows for the model and its profile values.

### Task 4: DDR controller, engine status, pervasive live registers

**Files:** create `src/hw/soc/ddrc.{h,cpp}`; modify `src/hw/soc/pervasive.cpp`, `src/hw/cmep/cmep_io.cpp` (engine `+4` reads 0), `src/machine/cmep_machine.{h,cpp}`, `tests/tests_hw.cpp`, `docs/hardware/pervasive.md`, `docs/hardware/cmep-io.md`, new `docs/hardware/ddrc.md`, `docs/STANDINS.md`.

**Interfaces:** `class Ddrc : public Device { Ddrc(std::uint64_t dram_bytes, Diagnostics&); }` — exact read-back of the table registers; channel state command bytes at `0x8000 + 8i` setting the status nibbles at `0x8020`; mode-register write `0x8100 + 8ch`, read `0x8120 + 8ch` returning MR5 and MR8 for a part matching the DRAM size and the revision word's channel count (sl/ddrc.c:264-322); `0x8180`. Pervasive: `0xC0` bus-idle handshake (reads 1 until 1 is written, then 0), VID read-backs at `0x4008` and `0x40A4` holding what command `0x088E` last set (wired from the syscon model) — zero is tolerated by the loader, so they read 0 until set.

- [ ] Tests first, each watched failing: `ddrc_table_readback`; `ddrc_channel_states` (cold sequence 2→2, 1→1); `ddrc_mode_registers` (512 MiB: the vendor and density codes the loader accepts for its channel count); `ddrc_unknown_register_stops`; `pervasive_bus_idle_handshake`; `emmc_engine_status_reads_zero`.
- [ ] Implement.
- [ ] **Predicted real stop:** an unmapped access in the bignum unit, `0xE0040000`-`0xE0040FFF`, after POST codes R and T (the SMI leaf's signature check, sl/rsa_srvk.c:280-341). Run; ledger. If the stop is instead a syscon command not built yet, the order in the research table is wrong: ledger which.
- [ ] Update the real-firmware test; documents; STANDINS (DRAM part identity is a profile choice).

### Task 5: Bignum, handshakes, SNVS

**Files:** create `src/hw/cmep/bignum.{h,cpp}`; modify `src/hw/syscon/syscon_model.cpp`, `src/hw/cmep/cmep_io.cpp` (done flag at status block `+0x20`, write-one-to-clear), `src/crypto/crypto.{h,cpp}` if a modular exponentiation helper is missing, `tests/tests_hw.cpp`, `tests/tests_syscon.cpp`, `docs/hardware/bignum.md`, `docs/hardware/syscon-model.md`.

**Interfaces:** `class Bignum : public Device { Bignum(Diagnostics&, StatusBlock&); }` — operands at `+0x108` (base), `+0x400` (modulus), result at `+0x508`, 64 words each in the device's order (most significant word first, each word byte-swapped: sl/rsa_srvk.c:280-282, 325-331); control `+0x800` = `(words << 18) | (exp_words << 9) | 0x90000000`; status `+0x804`: bit 26 asks for an exponent word, written at `+0x808`; when the last is in, the result is computed, bits 23:16 give its word count and the done flag is raised. Syscon: commands `0x00A0` and `0x00D0` (handshake steps of research section 5 with the Keys page keysets), `0x00D2` (SNVS read envelope under the session key; sector bytes from `nvs.bin` as stored).

- [ ] Tests first, each watched failing: `bignum_modexp_small` (a 2048-bit operation against `mbedtls_mpi_exp_mod` on made-up numbers, through the register protocol); `bignum_protocol_errors` (control with a word count other than 64, exponent word without request: stops); `syscon_handshake_b` (a host-side peer doing the loader's side with a made-up keyset completes steps 0-3; a wrong key fails with the syscon's error result); `syscon_handshake_f_session_key` (both sides derive the same session key); `syscon_snvs_read` (request envelope checked: sequence number, checksum; reply decrypts to the stored sector; a replayed sequence number is refused); `syscon_keyset_matches_image` (env-gated: the Keys page keysets 0xB and 0xF equal the loader image's tables in the field order the model assumes; reports equality only).
- [ ] Implement.
- [ ] **Predicted real result:** no stop before the loader's exit; if one occurs it is a Bigmac refusal (first real use of `0x2309` into slots 0x502-0x504 and 0x514/0x515, and of CBC with constant IVs) or the leaf or SNVS checks failing. Each is a finding handled under the Global Constraints. Run; ledger every stop with its cause.

### Task 6: Success exit, acceptance, tool, documents

**Files:** modify `src/hw/cmep/cmep_io.cpp` (mailbox write rule as observed), `src/machine/run_command.{h,cpp}` (exit status: 0 only for the success end state), `tools/vitaemu/main.cpp`, `tests/tests_machine.cpp`, `README.md`, `docs/boot/second-loader.md`, `docs/boot/secure-kernel.md` (the eight corrections listed in the research), `docs/STANDINS.md` (rows 9, 31, 33, 35 settled or restated from what the run showed).

- [ ] Tests first:
  - `second_loader_reaches_success` (env-gated; replaces the "reaches" test): POST codes in the research's order ending '@'; the writes to `0xE0000000` are, in order, a value with bits `0x604` set and then `0x700`; the ARM reset register's last write is 0; the run ends idle (asleep, no interrupt possible); no stop; no "bigmac refused" event; no UART error line; guest memory at each KBL segment's load address hashes equal to `SLB2_dec/kernel_boot_loader.self.segNN` (comparison skipped with a printed note if the files are absent); `secure_kernel.enp` at `0x1F850000` equals the SLB2 entry's bytes; slots 0x502-0x57F report no read or write permission.
  - `second_loader_fails_on_other_console` (env-gated): the image installed for console A with console B's directory is refused at stage 0 with step `Signature`.
  - `second_loader_rejects_unsealed_console` (env-gated): a console whose SNVS version word differs runs the loader's failure path: mailbox gains `0x608`, the syscon model sees power-off, exit status 1.
  - `stage3_traces_masked`: with every trace channel on, a synthetic run doing a syscon exchange, an eMMC read and a bignum operation prints no payload byte (a marker pattern placed in each must not appear).
  - `run_command_exit_status`: synthetic runs for success, failure code, stop, budget.
- [ ] Implement; run the full suite with and without the firmware variables; run `vitaemu run` by hand on a fresh console and installation.
- [ ] Documents: what runs today, the mailbox write rule, the observed order of device use, the final STANDINS state; README status "stage 3 of 4".
- [ ] Final review by one fresh reviewer (model pinned to Fable; no firmware, no key files, no psp2, no network, read-only), then one fix pass, each fix test-first.
