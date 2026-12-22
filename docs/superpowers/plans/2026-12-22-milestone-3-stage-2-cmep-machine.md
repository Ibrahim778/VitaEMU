# Milestone 3, stage 2: the Cmep machine runs second_loader up to the eMMC

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Sony's 3.65 `second_loader`, unmodified, starts on the emulated security processor and runs until it first touches the SD host controller, which stage 3 builds.

**Architecture:** `src/hw` gains the devices the loader uses before the eMMC: keyring, Bigmac, the status block, a mailbox word, pervasive, GPIO, UART and the eMMC engine's registers. `src/machine` assembles them with the MeP core into a `CmepMachine` and adds the machine form of stage 0, which leaves memory, registers and the keyring as first_loader does. A `vitaemu run` tool prints what happened.

**Tech Stack:** C++20, MSVC, CMake, CTest, mbedTLS 3.6.2. `sh .superpowers/build.sh [ctest args]`; run `cmake -S . -B build` after editing `CMakeLists.txt`.

**Spec:** `docs/superpowers/specs/2026-12-21-milestone-3-cmep-design.md` (sections Devices, Keyring across resets, Stage 0 machine form, Tool; stage 2 row of the table). Register facts: `docs/hardware/cmep-keyring.md`, `docs/hardware/bigmac.md`, `docs/hardware/mep.md`, and the research file `.superpowers/research/m3-second-loader-hardware.md` (not in the repository).

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, tests, logs, error messages, commit messages or chat. Published test vectors (FIPS, NIST, RFC) are fine.
- Reference checkouts under the scratchpad `refs\` are untrusted: read only, never build or run them. In psp2, find constant tables by grep first and read function bodies by line range; never print table bytes.
- Never print the contents of the user's key files or a console's `keyring.bin` / `smi_key.der`.
- Tests on Sony's files read `VITAEMU_KEYS` and `VITAEMU_FW_365` and exit 77 (skip) when unset. Every device also has tests that need no firmware.
- No guest patching except the SMI modulus swap (STANDINS 6). An unmapped access, an unknown instruction or an unknown device function stops the run and says where.
- **Bring-up rule.** When the real loader stops somewhere unexpected, the cause is either a core bug (write the failing `mep_` test first) or a register nobody modelled (give it the narrowest behaviour the code needs and a row in `docs/STANDINS.md`). Never return a default to get further.
- Values at the keyring data port and read-out window, Bigmac's key registers and its random-number register are masked in diagnostics when the machine is built.
- Every departure from hardware goes in `docs/STANDINS.md`.
- New tests go in `tests/tests_hw.cpp` (`register_hw_tests`) and `tests/tests_machine.cpp` (`register_machine_tests`).
- Commit only when the user asks.

## Decisions made while planning

- **The eMMC engine's registers move into this stage.** The loader writes `0xE0070008`, `0xE0070000` and `0xE0070014` before its first SD host access, so the spec's acceptance (the only stop is inside SDIF 0) needs them. They are storage; whether the engine transforms data is still stage 3's question.
- **A minimal mailbox** (the Cmep-to-ARM word as storage) is built now because stage 0 writes it. The ARM-to-Cmep words and interrupt 8 stay in stage 4.
- **No console format change.** Every slot stage 0 fills comes from the console (0x200-0x207, 0x20E-0x217, 0x600-0x602, 0x606, 0x607), the Keys page (0x208-0x20D, 0x300-0x3FF, 0x605, 0x700 on) or is a recorded stand-in (0x603 = allow every signing key; 0x604 zero).
- **Flag bit 1 means "holds a value".** The tables show it clear on empty slots and set after software stores into them, and the loader requires it on slot 0 right after deriving into it. A store sets it; storing does not require it.
- **Bigmac writes the chaining value back to the IV buffer** after a CBC operation. The loader copies most constant IVs to a scratch buffer before a call, which suggests the hardware overwrites it; a few call sites (`handshake.c`, `snvs.c`) pass a constant directly, so this is unproven until stage 3 runs them.
- **Carried from stage 1:** hang detection does not see "read a device, timer delay, repeat" loops; `$psw` resets to 0; a timer whose compare is at or below its count never fires. Watch for each during bring-up.

## Review Focus

1. A slot without "read by Cmep" read through the read-out window: zeros, never the value; and no trace line ever shows a value from the data port, the window or Bigmac's key registers. (Tasks 1, 2, 4)
2. A Bigmac operation whose key slot lacks the flag for it, or a master slot aimed at memory or at a slot outside its group: refused with a non-zero status, destination untouched. (Task 2)
3. A Bigmac function word with a bit or mode nobody modelled: the run stops and names the word; nothing is computed. (Task 2)
4. The SMI modulus swap with zero or two matches in the image: the boot is refused and the message holds no bytes of either modulus. (Task 4)
5. A console that does not own the image (another console's slot 0x206): the machine refuses at stage 0 with the same error as milestone 2, before any guest code runs. (Task 4)

---

### Task 1: Keyring

**Files:**
- Create: `src/hw/cmep/keyring.h`, `src/hw/cmep/keyring.cpp`
- Test: `tests/tests_hw.cpp`; modify `tests/test_util.h`, `tests/tests.cpp`, `CMakeLists.txt` (new library `vitaemu_hw`, linking `vitaemu_core vitaemu_crypto`)
- Modify: `docs/hardware/cmep-keyring.md` (a "Model" section)

**Interfaces:**
- Consumes: `Device`, `UnmappedOffset`.
- Produces:
  ```cpp
  namespace keyflag {  // docs/hardware/cmep-keyring.md
  inline constexpr std::uint32_t exists = 1, has_value = 2, unknown2 = 4,
      encrypt = 1u << 16, decrypt = 1u << 17, hmac = 1u << 18, cmac = 1u << 19, master_to_memory = 1u << 20,
      master = 1u << 21, groups = 0xFu << 22, bigmac_write = 1u << 26, cmep_write = 1u << 27, cmep_read = 1u << 28,
      clearable = 0x1C1F0000;
  }
  class Keyring {
  public:
      static constexpr std::uint32_t kSlots = 0x800;
      static std::uint32_t initial_flags(std::uint32_t slot);  // the tables, by slot range; 0 = does not exist
      void power_on();                 // contents zero, flags initial, "reset since power-on" forgotten
      void cmep_reset();               // flags initial, contents kept; slot 0x501 gains flag bit 2
      void load(std::uint32_t slot, ByteSpan value);   // fuses and ROM: host fill, ignores flags, sets has_value
      std::uint32_t flags(std::uint32_t slot) const;
      ByteSpan value(std::uint32_t slot) const;        // 32 bytes; the path Bigmac and tests use
      void command(std::uint32_t word);                // (mask << 16) | slot: clears clearable flag bits
      bool store(std::uint32_t slot, ByteSpan value, std::uint32_t needed_flag);  // zero-padded to 32; sets has_value
      std::shared_ptr<Device> control();   // 0xE0030000, size 0x30
      std::shared_ptr<Device> readout();   // 0xE0060000, size 0x8000: slots 0x400-0x7FF
  };
  ```
  Control registers: `+0x00..0x1C` data port (latched, reads 0), `+0x20` commit to the slot written (needs `exists` and `cmep_write`; otherwise ignored), `+0x24` `command`, `+0x28` query select, `+0x2C` flags of the slot last selected. Read-out: a slot with `exists` and `cmep_read` reads its bytes (8, 16 or 32-bit), one with `exists` only reads zero, a slot that does not exist is `UnmappedOffset`. Slots 0x20E and 0x20F start at `0x001F0003` (the table gives no low half; recorded).

- [ ] **Step 1: Write the failing tests** in `tests/tests_hw.cpp`:
  - `keyring_initial_flags`: one slot from every row of the tables (0, 8, 0x10, 0x20, 0x30, 0x80, 0x100, 0x101, 0x140, 0x180, 0x200, 0x204, 0x206, 0x20E, 0x212, 0x218, 0x300, 0x340, 0x344, 0x354, 0x400, 0x480, 0x500, 0x57F, 0x580, 0x600, 0x605, 0x608, 0x700, 0x77F, 0x780) has the documented value.
  - `keyring_commit`: data port then `+0x20 = 0x516` stores the eight words little-endian and sets `has_value`; the data port reads 0; a commit to a slot without `cmep_write` (0x204) and to a missing slot (0x80) changes nothing; a commit after writing only word 0 keeps the other seven latched words (the loader does this for slot 0x512).
  - `keyring_command`: `0x1C1F0000 | 0x502` clears read and write; a second command cannot set them; bits 21-25 survive `0x1FFF`; query returns the flags of the slot selected, not the last one commanded.
  - `keyring_readout`: slot 0x516 at `(0x516 - 0x400) * 0x20`, as words and bytes; a slot whose read flag was cleared reads zero; slot 0x480 throws `UnmappedOffset`.
  - `keyring_resets`: after `load`, `store` and commands, `cmep_reset` restores every flag to `initial_flags` (plus `has_value` where a value is held) and keeps contents; slot 0x501 reports bit 2 only after a `cmep_reset`; `power_on` clears both.
- [ ] **Step 2: Run** `sh .superpowers/build.sh -R keyring_`. Expected: link failure, `Keyring` undefined.
- [ ] **Step 3: Implement** `Keyring`.
- [ ] **Step 4: Run** `-R keyring_`. Expected: 5 pass.
- [ ] **Step 5:** Add the "Model" section to `cmep-keyring.md`: flag bit 1, bit 2 on 0x501, the reset rules, the 0x20E/0x20F choice.

### Task 2: Bigmac

**Files:**
- Create: `src/hw/cmep/bigmac.h`, `src/hw/cmep/bigmac.cpp`
- Modify: `src/crypto/crypto.h`, `src/crypto/crypto.cpp` (incremental SHA-256), `src/console/console_data.cpp` (use the shared derivation), `docs/hardware/bigmac.md`
- Test: `tests/tests_hw.cpp`

**Interfaces:**
- Consumes: `Keyring`, `Bus::read_block/write_block`, `Diagnostics::stop/event`, `Random`.
- Produces:
  ```cpp
  class Sha256Stream { public: Sha256Stream(); void update(ByteSpan); Bytes finish(); };  // crypto.h
  // The slot-to-slot derivation of function 0x10000001 (STANDINS 16), shared with console_data.
  Bytes bigmac_derive_slot(ByteSpan master_value, ByteSpan seed);
  class Bigmac : public Device {   // 0xE0050000, size 0x300
  public:
      Bigmac(Bus& bus, Keyring& keyring, Diagnostics& diag, Random& random);
  };
  ```
  Per channel (`+0x80 * ch`): `+0x00` source, `+0x04` destination or slot, `+0x08` length, `+0x0C` function, `+0x10` key slot, `+0x14` IV pointer, `+0x18` next descriptor (must stay 0), `+0x1C` trigger, `+0x20` error status (0), `+0x24` status, `+0x28` bus configuration (storage), `+0x2C` (0), `+0x34` fill value, `+0x3C` random word. `+0x104` busy (0), `+0x108` (0), `+0x118`, `+0x11C` (0). External key: `+0x200` channel 0, `+0x280` channel 1, 0x40 bytes each, write-only.
  An operation completes inside the trigger write: status reads 0 after success and 2 after a refusal (the code only tests for zero; recorded).
  Function word, by field: bits 2:0 0 copy, 1 encrypt, 2 decrypt, 3 hash, 4 with mode 0 random fill, 4 with mode 0x08 memset; bits 5:3 for ciphers none ECB, `0x08` CBC; for hashes `0x10` SHA-256, `0x30` HMAC-SHA256, `0x38` AES-CMAC; bit 7 external key; bits 9:8 key size (1 = 128, 2 = 192, 3 = 256; 0 only in `0x10000001`); bits 11:10 hash chunking (`0x400` first, `0xC00` middle, `0x800` last, none whole); bit 28 destination is a slot. Ignored and recorded: bits 12, 13, 24-27 (24-25 stop the run with a cipher). Anything else (DES, CTR, SHA-1, SHA-224, bits 14-23 and 29-31) stops the run: kind `"unknown bigmac function"`, detail the function word.
  Keys from a slot need the slot's flag for the operation (`encrypt`, `decrypt`, `hmac`, `cmac`) and `has_value`. Destination rules: a master key writes only to a slot of its group with `bigmac_write`, never to memory unless `master_to_memory`; any other key writes to memory or to a non-master slot with `bigmac_write`. Slot results: cipher output up to 32 bytes, CMAC 16, SHA-256 32, zero-padded. CBC writes the next IV back to the IV buffer. A source or destination that is not RAM stops the run (`"bigmac bus error"`).

- [ ] **Step 1: Write the failing tests** (a rig with 64 KiB of RAM at `0x40000000`, a `Keyring` after `power_on`, and helpers that poke registers through the bus):
  - `bigmac_memset_copy`: function `0x0C` fills with the low byte of the fill value; `0x2080` copies; `0x208C` fills; status 0 afterwards; channel 1 works independently.
  - `bigmac_aes_vectors`: FIPS-197 C.1 and C.3 (ECB 128, 256) both directions through `0x2181/0x2182/0x2381/0x2382` with the external key; SP 800-38A F.2.1 and F.2.5 (CBC 128, 256) through `0x2189/0x218A/0x2389/0x238A`, checking the IV buffer afterwards holds the last ciphertext block.
  - `bigmac_cmac_vectors`: RFC 4493 examples 2 and 3 through `0x21BB`; SP 800-38B AES-256 example through `0x23BB` with the external key and through `0x33B` with the key loaded in slot 0x212.
  - `bigmac_sha_hmac_vectors`: FIPS 180-2 "abc" and the 56-byte message through `0x2093`; RFC 4231 cases 1 and 2 through `0x20B3` (64-byte external key, zero-padded); case 2's message split 64 + rest through `0x24B3` then `0x28B3` gives the same digest; three parts with `0x2CB3` in the middle too.
  - `bigmac_slot_rules`: with test values loaded in 0x204, 0x206, 0x216: `0x10000001` from 0x204 into slot 0 stores `bigmac_derive_slot` and sets `has_value`; `0x102` with key slot 0 then decrypts what a host AES-128 encrypt under that value produced; 0x204 into slot 8 (wrong group) is refused, status 2, slot 8 unchanged; 0x206 to memory is refused; a slot whose `decrypt` flag was cleared refuses `0x30A`; `0x2309` with key slot 0x216 to memory equals host AES-256-CBC encrypt.
  - `bigmac_unknown_stops`: `0x2141` (DES), `0x2191` (CTR), `0x2003` (SHA-1), `0x0100_2181` with bit 24, and `0x8000_2181` each stop the run with kind `"unknown bigmac function"` and leave the destination untouched; a destination outside RAM stops with `"bigmac bus error"`.
  - `bigmac_rng_masked`: two reads of `+0x3C` differ; the same seed gives the same sequence; with the machine's masks applied no trace line shows the value or an external key word.
  - `console_keys_derive` (existing) still passes with `derive_console_keys` calling `bigmac_derive_slot`.
- [ ] **Step 2: Run** `-R "bigmac_|console_keys"`. Expected: link failure.
- [ ] **Step 3: Implement** `Sha256Stream`, `bigmac_derive_slot`, `Bigmac`.
- [ ] **Step 4: Run.** Expected: all pass.
- [ ] **Step 5:** Extend `docs/hardware/bigmac.md`: the channel register table, the field decoding as implemented, IV write-back, what stops the run, the chunked-hash model (the device keeps the running hash; how real hardware carries it is not known).

### Task 3: The small devices

**Files:**
- Create: `src/hw/cmep/status_block.{h,cpp}`, `src/hw/cmep/mailbox.{h,cpp}`, `src/hw/soc/pervasive.{h,cpp}`, `src/hw/soc/gpio.{h,cpp}`, `src/hw/soc/uart.{h,cpp}`, `src/hw/soc/emmc_engine.{h,cpp}`, `docs/hardware/pervasive.md`, `docs/hardware/cmep-io.md`
- Test: `tests/tests_hw.cpp`

**Interfaces:**
- Produces (each a `Device`; `Diagnostics&` for events):
  ```cpp
  class Mailbox;       // 0xE0000000, 0x20: +0 Cmep-to-ARM word, storage; others UnmappedOffset until stage 4
  class StatusBlock;   // 0xE0010000 (0x10) and 0xE0020000 (0x200) as two devices from one object:
                       //   0xE0010004 boot status (set by stage 0), 0xE0020000 and +4 storage, +0x20 bignum done (0, W1C),
                       //   +0x100..0x13C sixteen key words: write-only, read 0, masked
  class Pervasive;     // 0xE3100000, size 0x11000
  class Gpio;          // 0xE20A0000 (port 0) and 0xE0100000 (port 1), size 0x100 each
  class Uart;          // 0xE2030000 + 0x10000 * port, size 0x100; std::string text() const
  class EmmcEngine;    // 0xE0070000, 0x20: +0, +8, +0x14 storage; +4 reads 0
  ```
  **Pervasive.** Only listed offsets exist; anything else is `UnmappedOffset`. Storage with exact read-back: misc `0x30`, `0x44`, `0x50`, `0x124`, `0x180`, `0x194`; resets `0x1000` (ARM), `0x10A0`, `0x1100`, `0x1120-0x113C`, `0x1160`, `0x1184`, `0x1190`; gates `0x2000`, `0x20A0`, `0x2100`, `0x2120-0x213C`, `0x2160`, `0x2180`; clocks `0x3000`, `0x3040`, `0x3050`, `0x3090`; `0x5000-0x501C` UART clock generators; `0x10C00`. Live: `0x0000` revision (read-only, from the profile, default `0x80000042`... see Step 3); `0xC0` bus idle handshake (reads 1; after a write of 1 reads 0 until the next gate change); `0x4000-0x4014` and `0x40A4-0x40AC` voltage read-backs (read-only profile values). A write to `0x1000` raises the event `arm reset <value>`; a write to `0x3040` calls a clock callback (56 MHz for nibble 4, 111 MHz for 6).
  **GPIO.** `+0x00` direction, `+0x04` read level, `+0x08` set, `+0x0C` clear, `+0x14/+0x18` interrupt mode, `+0x1C..+0x2C` interrupt masks, `+0x34` level read-back, `+0x38..+0x48` latched status, write-one-to-clear. `set_input(pin, level)` for other devices; an `on_output(pin, level)` callback. Port 0 writes to `+0x08`/`+0x0C` with the progress-code mask raise the event `progress <code>`.
  **UART.** `+0x04`, `+0x10`, `+0x20`, `+0x30`, `+0x40`, `+0x50`, `+0x60` storage; `+0x64` reads 0 after any write (reset done); `+0x28` reads `0x100` (transmitter ready); `+0x70` transmit: the byte is appended to `text()`, and a completed line is raised as the event `uart <line>`.

- [ ] **Step 1: Write the failing tests:** `pervasive_readback` (every storage offset reads back two different values; an unlisted offset, e.g. `0x0200`, throws); `pervasive_live` (revision read-only; bus idle handshake sequence; ARM reset write raises the event; clock write reaches the callback with 56 and 111 MHz); `gpio_pins` (set, clear, read-back, direction; `set_input` latches status under interrupt mode 3 and write-one clears it; output callback sees pin 3 go high and low); `uart_text` (the loader's init sequence succeeds, `+0x64` reads 0, three characters and a newline give the event `uart abc`); `status_block_words` (boot status read; `+0x20` write-one-to-clear; key words read 0); `mailbox_word`, `emmc_engine_storage`.
- [ ] **Step 2: Run** `-R "pervasive_|gpio_|uart_|status_block|mailbox_|emmc_engine"`. Expected: link failure.
- [ ] **Step 3: Implement.** Read `sl/gpio.c` 112-239 and `sl/uart_debug.c` 40-203 for the exact register use first (no key tables in either). The revision value: the loader needs `& 0xFFFFFF >= 0x42`; bit 31 selects the DDR channel count from bits 29:28. Use `0x00000042` (bit 31 clear: four channels) unless the reading shows otherwise, and record it as a profile value.
- [ ] **Step 4: Run.** Expected: all pass.
- [ ] **Step 5:** Write `docs/hardware/pervasive.md` and `docs/hardware/cmep-io.md` (mailbox, status block, GPIO, UART, eMMC engine): each register, what is storage, what is live, what is unknown.

### Task 4: The machine and stage 0

**Files:**
- Create: `src/machine/cmep_machine.{h,cpp}`, `src/machine/stage0.{h,cpp}`
- Modify: `src/boot/loader_image.{h,cpp}` (interpret the key policy), `CMakeLists.txt` (library `vitaemu_machine`)
- Test: `tests/tests_machine.cpp`

**Interfaces:**
- Consumes: everything above, `run_stage0`, `LoadedLoader`, `Console`, `KeysPage`, `MepCpu`.
- Produces:
  ```cpp
  // loader_image.h: the commands first_loader's applyKeyPolicy writes, in its order.
  std::vector<std::uint32_t> key_policy_commands(ByteSpan key_policy);
  // Policy block: u32 bank2, u32 bank6, 8 reserved bytes, then bitmaps bank0[16], bank1[16], bank3[32],
  // bank4[16], bank5[16], bank7[32] (0x90 bytes), then 3-byte records {u16 slot, u8 flags} ended by
  // slot 0xFFFF. Bitmap bit i of bank b: command 0x1C1F0000 | b << 8 | i (bank 0 skips slot 10).
  // Record: flag bits 0..7 name permissions 28, 27, 26, 20, 19, 18, 17, 16; the command is
  // (~permissions & 0x1C1F0000) | slot; slot 10 is skipped.

  struct MachineEvent { std::string kind, text; std::uint64_t instruction; };
  class CmepMachine {
  public:
      explicit CmepMachine(std::uint64_t seed = 0);
      Bus bus; Diagnostics diag; MepCpu cpu; Keyring keyring;          // public for tests and tools
      Uart& uart(unsigned port); Gpio& gpio(unsigned port); Pervasive& pervasive(); Mailbox& mailbox();
      const std::vector<MachineEvent>& events() const;
      enum class End { Budget, Idle, Stopped };
      End run(std::uint64_t max_instructions);   // Idle: asleep with no interrupt possible
  };
  // Leaves the machine as first_loader leaves it for `loader`. Throws FormatError when the SMI
  // modulus is not found exactly once (second_loader only).
  struct Stage0Inputs { const Console& console; const KeysPage& page; const LoadedLoader& loader; bool swap_smi_modulus; };
  void machine_stage0(CmepMachine& machine, const Stage0Inputs& in);
  // Replaces SCE's SMI modulus in `image` with the console's, in whichever byte order it is found.
  // Exactly one match in total, or FormatError (no bytes of either in the message).
  void swap_smi_modulus(Bytes& image, ByteSpan sce_modulus, ByteSpan console_modulus);
  ```
  Memory: one 128 KiB SRAM at `0x00040000` and `0x00800000`; RAM at `0x00310000` (64 KiB, cache tags); secure SRAM at `0x1F000000` (32 KiB) and `0x1F840000` (128 KiB); DRAM 512 MiB at `0x40000000`. Devices at the addresses in Task 3 plus the keyring and Bigmac. Diagnostics masks: `0xE0030000+0x20`, `0xE0060000+0x8000`, `0xE0050200+0x100`, `0xE005003C`, `0xE00500BC`, `0xE0020100+0x40`.
  Stage 0 does, in order: `keyring.power_on()`; load the console's slots, the Keys page's slots 0x208-0x20D (the set `loader.slot208_set`), 0x300 on, 0x605 and the RSA moduli at 0x700 + 8i; slot 0x603 word 0 = `0x0000FFFF` and 0x604 zero (stand-ins); `loader.keyring` values into slots 8, 0x20, 0xA-0xF; commands `0x1C0F020E`, `0x1C0F020F`, then `loader.protect_commands`, `key_policy_commands(loader.key_policy)`, `loader.protect_after_policy`; slot 0x501 = words {1, 0, 0, 0, 0, 0, 0, key_revision << 28} through the data port and commit, then command `0x08000501`; body (after the optional swap) at `0x40000`, zeros up to `0x5C000`; mailbox word 1; status block boot status 5; pervasive `0x3040 = 0x10004`, `0x3050 = 1`, `0x20A0 = 1`, `0x10A0 = 0`, `0x124` bit 0, ARM reset `0x1000 = 0x0001000F`; eMMC engine `+8 = 0x020E020F`, `+0 = 1`; CPU reset, every register 0, `$cfg = 0x08`, `$lp = 0x40000`, pc `0x40000`.

- [ ] **Step 1: Write the failing tests:**
  - `key_policy_commands_order`: a hand-built policy (bank2 bits 0 and 23, bank6 bit 7, bank0 bits 10 and 11, bank3 bit 255, bank7 bit 0, then records {0x510, 0xFF}, {0x000A, 0x00}, {0x0212, 0x81}, end marker, trailing junk) gives exactly `0x1C1F0200, 0x1C1F0217, 0x1C1F0607, 0x1C1F000B, 0x1C1F03FF, 0x1C1F0700, 0x00000510, 0x0C1E0212`; a block shorter than 0x90 bytes throws `FormatError`.
  - `swap_smi_modulus_cases`: one match in each byte order is replaced in that order; no match, two matches, and one in each order all throw `FormatError` whose text contains none of the first eight bytes of either modulus in hex.
  - `machine_memory_map`: SRAM visible at both addresses; an access at `0x00100000` (boot ROM) and one at `0xE0B00000` stop the run naming the address; a tiny guest that loops on `sleep` with nothing enabled ends `Idle`.
  - `machine_guest_sequence`: a hand-assembled guest replays the loader's opening moves (Bigmac random word, Bigmac memset of 0x100 bytes polled to completion, GPIO gate and reset read-backs, GPIO 0 pin 7 output and set, eight data-port words and a commit to 0x516, a UART character) and ends in a marker loop; afterwards GPIO 0 pin 7 is high, slot 0x516 holds the words, the memory is filled, `uart().text()` has the character, no stop.
  - `machine_stage0_synthetic`: with the synthetic firmware and `fake_*` keys (no environment): after `machine_stage0`, memory at `0x40000` equals the body and `0x800000` shows the same bytes; bytes after the body up to `0x5C000` are zero; slot 0x501 flags are `0x10000003`; slots 8 and 0x20 hold `loader.keyring`'s values and have lost the flags of their protect commands; pc is `0x40000`, `$cfg` is `0x08`; pervasive `0x1000` reads `0x0001000F`. A second console's `run_stage0` on the same image throws `Stage0Error` (step Layer), and nothing was written to a machine.
  - `machine_trace_masked`: with the MMIO channel on, a guest that commits a slot and reads it back through the window produces lines for those addresses with `<masked>` and none with the value.
- [ ] **Step 2: Run** `-R "machine_|key_policy|swap_smi"`. Expected: link failure.
- [ ] **Step 3: Implement.** `CmepMachine::run` runs the CPU in slices, records diagnostics events as `MachineEvent`s with the instruction count, and returns `Idle` when the CPU sleeps and the interrupt controller has no enabled, raisable source.
- [ ] **Step 4: Run.** Expected: all pass. Then the whole suite with and without the environment.

### Task 5: The real loader, and the tool

**Files:**
- Create: `tools/vitaemu/main.cpp`
- Modify: `CMakeLists.txt`, `tests/tests_machine.cpp`, `README.md`, `docs/STANDINS.md`, `docs/boot/second-loader.md`, `docs/hardware/*.md` as bring-up shows

**Interfaces:**
- Consumes: Task 4, `unpack_pup_to_memory`, `adopt_firmware`, `write_firmware`, `run_stage0`.
- Produces: `vitaemu run --console <dir> --keys <dir> (--image <file> | --pup <PUP> --overlay <file>) [--trace <channels>] [--max-instructions <n>]`. Prints events as they happen (`uart`, `progress`, `arm reset`), then the reason the run ended and the stop report. Exit 0 when the run ends the way this stage expects (below), 1 otherwise. `--arm-script` is stage 4.

- [ ] **Step 1: Write the test** `second_loader_reaches_sdif` (needs `VITAEMU_KEYS`, `VITAEMU_FW_365`): a seeded console, `adopt_firmware`, `write_firmware` to a memory block device, `run_stage0`, `machine_stage0` with the swap, `run(200'000'000)`. Assert: the run ended `Stopped`; the stop kind is `"unmapped access"` and its address is inside `0xE0B00000-0xE0B000FF`; it is the only stop; GPIO 0 pin 7 is an output and high; slot 0x516 has `has_value` and is all zero; `$cfg` has bit 4 clear and bit 3 set; pervasive `0x124` bit 0, `0x20A0 == 1`, `0x10A0 == 0`, `0x1190 == 0`; the eMMC engine holds `+8 == 0x020E020F`, `+0 == 1`; slots 0x20E and 0x20F have lost the flags `0x1FEF` clears; the event list contains no `uart` error line. Record the instruction count in the ledger.
- [ ] **Step 2: Run it.** Expected at first: a stop somewhere else. Apply the bring-up rule to each stop until the assertions hold; ledger every one as `Bring-up: <pc> <what> — <core bug + test | register + stand-in>`.
- [ ] **Step 3: Write `tools/vitaemu/main.cpp`** and a test `vitaemu_run_cli` that runs the built tool on the synthetic firmware's image (no environment needed: the synthetic body is two instructions that the test supplies, a UART write and `sleep`) and checks the printed UART text, the "idle" ending and exit status; with the real firmware (environment) it prints the SDIF stop and exits 0 for this stage.
- [ ] **Step 4: Run** the whole suite with and without the environment. Expected: all pass or skip.
- [ ] **Step 5: Documents.** `README.md` status and the `run` command; `docs/STANDINS.md` rows for every stand-in above (0x603/0x604, 0x20E/0x20F flags, flag bits 1 and 2, Bigmac status value and chunked-hash state, revision and voltage words, eMMC engine as storage, mailbox word, instant device completion) and update row 9; `docs/boot/second-loader.md` gains "What runs today" with the observed order of device accesses up to the SD host.
