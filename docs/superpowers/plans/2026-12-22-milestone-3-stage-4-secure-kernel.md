# Milestone 3 stage 4: secure_kernel boots and answers a request

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** after a scripted Cmep reset, Sony's unmodified 3.65 `secure_kernel` sends 0x101 and 0x102, sleeps with interrupt 8 enabled, and answers one request delivered by interrupt with a success code.

**Architecture:** the mailbox gains its ARM-facing words and drives MeP interrupt 8; the machine gains a Cmep reset distinct from power-on; stage 0 gains first_loader's second load path (image taken from guest memory at the address the ARM posted); a host-side ARM stand-in does only what ARM code could do through hardware.

**Tech Stack:** C++20, the existing `Device`/`Diagnostics`/`CmepMachine` framework, mbedtls. No new dependency.

**Spec:** `docs/superpowers/specs/2026-12-21-milestone-3-cmep-design.md` (sections "Keyring across resets", "ARM stand-in", "Tool", stage 4 row).

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents, logs, tests, commit messages or chat. Real-firmware tests read `VITAEMU_KEYS` and `VITAEMU_FW_365` and exit 77 without them.
- No guest patching beyond STANDINS 6. No silent tolerance: an unmapped access, unknown register or unknown device function stops the run.
- Every assumption about hardware gets a row in `docs/STANDINS.md`. The ARM stand-in is scaffolding and is listed there.
- Traces never show key-bearing values.
- Each task predicts where the real `secure_kernel` stops; a different stop is a finding ledgered with the source line.
- Every build and test call runs under a hard timeout; no program may open a dialog.

## Review Focus

1. A keyring slot whose flags after the Cmep reset differ from what `secure_kernel` requires (`0x18000003`, `0x10000007`): the kernel must report 0x802F through the mailbox, and the test must show the flags come from the reset rule, not a per-slot patch. Pinned by `secure_kernel_handover_state` (Task 3).
2. The ARM never posts an address, or posts one outside RAM, or the image there is damaged or for another console: second-path stage 0 refuses and names the check; nothing runs. Pinned by `machine_stage0_reload_refusals` (Task 3).
3. A request posted while the kernel is not asleep, two requests at once, or a request word without the valid bit: the mailbox holds the word and interrupt 8 follows the valid bit; nothing is lost or delivered twice. Pinned by `mailbox_arm_words` and `machine_int8_wakes_sleeper` (Task 1).
4. A guest that polls the mailbox for an ARM that never answers: a stuck-wait stop naming the mailbox, not a hang. Pinned by `arm_standin_absent_stops` (Task 4).
5. `vitaemu run --arm-script` when second_loader fails, when the kernel reports 0x802F, or when the request is refused: exit 1 with the reason. Pinned by `run_command_arm_script` (Task 4).

---

### Task 1: Mailbox words, interrupt 8, and what "asleep" means

**Files:** modify `src/hw/cmep/cmep_io.{h,cpp}`, `src/machine/cmep_machine.{h,cpp}`, `src/machine/run_command.cpp`; tests in `tests/tests_hw.cpp`, `tests/tests_machine.cpp`; `docs/hardware/cmep-io.md`.

**Interfaces (produces):**
- `Mailbox`: `+0x00` Cmep-to-ARM word (Cmep reads and writes; `void arm_clear(std::uint32_t bits)`; as built there is no `on_to_arm` callback: nothing but a test used it, and `writes()` records what the Cmep wrote); `+0x10` ARM-to-Cmep word (`void arm_post(std::uint32_t)`, `std::uint32_t from_arm() const`; a Cmep write clears the bits written as 1; `std::function<void(bool)> on_request_line` follows bit 0); `+0x40` accepts a write of `0xFFFFFFFF`. Other offsets: `UnmappedOffset`.
- `CmepMachine::End::Waiting`: asleep with at least one interrupt channel enabled. `Idle` keeps its meaning (nothing can wake it).

- [ ] Tests first, each watched failing: `mailbox_arm_words`, `mailbox_unknown_offsets_stop` (as built: its cases are inside `cmep_io_words`), `machine_int8_wakes_sleeper` (a guest enables channel 8 and sleeps → `Waiting`; `arm_post(0x101)` → its handler runs once, reads the word, clears it; asleep again; a second post is a second delivery; a word without bit 0 raises nothing), `machine_idle_vs_waiting`.
- [ ] Implement. `run_second_loader` treats `Waiting` like `Idle` for the stage 3 verdict.

### Task 2: Cmep reset

**Files:** modify `src/machine/cmep_machine.{h,cpp}`; tests in `tests/tests_machine.cpp`; `docs/boot/stage0.md`, `docs/STANDINS.md`.

**Interfaces (produces):** `void CmepMachine::cmep_reset()`: processor and its control bus reset, general registers zero; `keyring.cmep_reset()`; Bigmac, bignum and the status block reset; mailbox Cmep-to-ARM word, write history and verdict flags cleared, ARM-to-Cmep word kept; boot status 0. Everything else (RAM, DRAM, pervasive, GPIO, UART, SDIF and card, SPI and syscon, DDR controller, eMMC engine) is untouched. Adds the event `cmep reset`.

- [ ] Test first, watched failing: `machine_cmep_reset` (each item above, on a machine put in a known non-reset state).
- [ ] Implement; STANDINS row for what a real Cmep reset does to each block.

### Task 3: Stage 0, second load path

**Files:** modify `src/machine/stage0.{h,cpp}`, `src/boot/loader_image.{h,cpp}` if a size-from-header helper is missing; tests in `tests/tests_machine.cpp`; `docs/boot/stage0.md`.

**Interfaces (produces):** `void machine_stage0_reload(CmepMachine&, const Console&, const MachineKeys&)` — first_loader's `bootMode & 1` branch (fl/boot.c:606-681): requires slot 0x501 to exist and hold a value; requires bit 0 of the ARM-to-Cmep word, else `Stage0Error`-style refusal "the ARM has posted no address"; reads the image from guest memory at `word & ~3` (header first, then the length the header gives); runs `load_loader` (slot 8 layer: mode 0x21); then eMMC key locks and engine, loader keys, first_loader's protect commands, key policy, slot 0xA lock; boot parameters: the slot's own eight words with word 0 `|= 4` and the top nibble of word 7 replaced by the key revision, then write-by-Cmep removed; body at `0x40000`, zeros to `0x5C000`; mailbox word 1; boot status `0x80000005`; pc `0x40000`. A refusal leaves the machine untouched.

- [ ] Tests first, watched failing: `machine_stage0_reload_synthetic` (made-up firmware: state above, word by word), `machine_stage0_reload_refusals` (no post; address outside RAM; damaged image; image for another console; before any first boot), `secure_kernel_handover_state` (env-gated: real second_loader run → `cmep_reset` → post → reload; slot 0x501 status `0x10000007` and `(word0 & ~0xB) == 4`; slots 0x502-0x504, 0x506-0x510, 0x513-0x515 status exactly `0x18000003`; slot 0x50E word 0 `0x03650000`; `0xE0010004 == 0x80000005`; `0xE0020004 & ~0x10 == 0`).
- [ ] Implement.
- [ ] **Predicted real stop** (running the kernel with no ARM stand-in): a stuck wait on the mailbox at `0xE0000000`, the kernel's first spin (SK/main.c:26-27). Run; ledger.

### Task 4: ARM stand-in, acceptance, tool

**Files:** create `src/machine/arm_standin.{h,cpp}`; modify `src/machine/run_command.{h,cpp}`, `tools/vitaemu/main.cpp`, `CMakeLists.txt`; tests in `tests/tests_machine.cpp`.

**Interfaces (produces):** `class ArmStandIn { ArmStandIn(CmepMachine&, const Console&, const MachineKeys&); struct Result { bool kernel_up, ready, request_answered; std::uint32_t reply; std::vector<std::uint32_t> messages; std::string log_text, failure; }; Result boot_secure_kernel(std::uint64_t max_instructions); }`. It reads the kernel's address and size from the KBL parameter block (`0x1F000180`, `0x1F000184`), resets the Cmep, posts the address, runs second-path stage 0, clears the first loader's word, acknowledges each message as it is written, posts the shared-buffer address (`0x40100000`) after 0x101, and when the kernel is `Waiting` after 0x102 writes a buffer descriptor and posts request `0x80901` (set the debug log buffer: `0x40110000`, `0x1000` bytes). `RunRequest::arm_script`; `vitaemu run --arm-script`: exit 0 only when second_loader reported success, the kernel sent 0x101 and 0x102, the request was answered with 1 and the kernel is `Waiting` again.

- [ ] Tests first, watched failing: `arm_standin_synthetic` (a made-up kernel that follows the protocol), `arm_standin_absent_stops`, `run_command_arm_script` (success; kernel says 0x802F; request answered 0x8016; second_loader failure), `secure_kernel_boots_and_answers` (env-gated acceptance, chained from the real second_loader run: messages 0x101 then 0x102; `Waiting` with only channel 8 enabled; request answered 1; asleep again; no stop; slot 0x50E locked for writing).
- [ ] Implement. **Predicted real result:** no stop. Each stop is a finding.
- [ ] Documents: `docs/boot/secure-kernel.md` "What runs today", `docs/boot/stage0.md`, `docs/hardware/cmep-io.md`, STANDINS, README (milestone 3 complete).
- [ ] Final review by one fresh reviewer (model pinned to Fable; no firmware, key files, psp2 or network; read-only), then one fix pass, each fix test-first.
