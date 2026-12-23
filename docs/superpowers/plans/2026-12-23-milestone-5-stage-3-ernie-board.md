# Milestone 5, stage 3: the syscon's board. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the
> main session (the user's decision). No implementer or reviewer agents and no advisor
> calls; the final whole-branch review is done in the session too. Subagents only for
> work that can really run in parallel. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** the real 3.65 syscon firmware runs on its own in our code: with the power button up it stays
off and idles; with the button held it turns the board's power on and opens the link to the SoC.

**Architecture:** `ErnieBoard` owns the flash, the RAM, a `K0rCpu`, a `Bus`, a table of registers and a
`Scheduler` of its own. Each device of the chip is a small class that puts its registers into the table. The
board steps one instruction, moves its clock, and in HALT jumps to the next timed event.

**Tech Stack:** C++20, MSVC; `K0rCpu`, `Bus`, `Scheduler`, `Diagnostics`. No new dependency.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-5-syscon-design.md`: "The chip and its memory", "The
registers", "Power-on", "I2C and the power controller", "NVS", "The scratchpad", "The flash library", "What is
hidden", and stage 3. Register names and meanings: psp2 `NGP/ernie` (read for facts, no code copied).

Helper scripts in the scratchpad `$S`: `bt.sh <test>...`, `br.sh <test>...`, `full.sh`. The trial: `$S/syscon-trial`.

## Global Constraints

- No Sony code or firmware bytes in the repository, documents, logs, tests, commit messages or chat.
  Addresses, counts, block numbers and sizes may be shown.
- No tool or test writes a decrypted syscon image to disk, or prints any of its bytes. A stop report
  gives the address of the instruction and the register, and no contents: **not the opcode either**.
- Never shown, in traces or reports: values of `0xFFF10`-`0xFFF13`, `0xFFF44`-`0xFFF4F` and `0xFFF50` (serial and
  I2C data), RAM and register banks, bytes of flash, data of flash writes.
- No silent tolerance: a register, value or library command that is not modelled stops the run. Every
  assumption has a row in `docs/STANDINS.md`.
- No host time. The chip's time is its clock, 125,000 ps, and nothing else.
- Branch `syscon-stage3`, from `master`. Commit at the end of each task; never push.
- The suite passes with and without `VITAEMU_FW_365` and `VITAEMU_KEYS`.

## What was measured for this plan

The trial was run again with every register access recorded at its true size, and then with two rules
the design's trial did not have: the RTC interrupts every 0.5 s, and a one-count timer stops after one count.
These change what the design says. **The user should look at these six:**

1. **The first start does write to flash, with the button up too.** With the RTC running, at 517 ms the
   firmware fills in the last 64 bytes of its NVS, an area of its own behind the SoC's, which we leave erased.
   It makes 28 records in 84 library writes; the last three come at about 3.8 s. The console's
   `nvs.bin` bytes do not change. **Started again from that journal, it writes nothing.** So "no flash write"
   becomes: only records 122 and 123 are written, and a second start writes nothing.
2. **The link opens earlier:** P9.5 at 1733 ms, P5.6 at 1736 ms, P1.7 at 1760 ms (the design had 1757, 1782 and
   1804). The trial took timer TM03 for a repeating one. The range the tests check, 1.5 to 2.5 s, stays.
3. **Our journal equals the firmware's own.** Started with an erased area and with our generated one for an
   erased NVS, the firmware ends with 16 equal blocks. That becomes a test.
4. **The A/D converter never converts**, and no serial port but the host link sends a byte, in 12 s in either
   scenario. So neither gets made-up behaviour: starting a conversion or sending a byte stops the run. The
   design had "full scale" and "goes nowhere". The watchdog and the multiplier are not touched at all.
5. **DMA, serial transfers and the serial status** are first used by the link: stage 4.
6. **`0xFF`, the chip's reset, ends the run** instead of restarting the chip. No scenario reaches it, and a
   syscon that restarts has cut the SoC's power anyway.

Also: the firmware stops units whose clock gate (PER0) is off, so the gates are only stored. In 6 s it runs
1.6 million instructions with the button up and 2.9 million with it held.

## The registers

`1`: a byte. `2`: a word; either byte can be accessed alone. Reset values not given are 0. "Stored" means:
reads give what was written, nothing else happens.

| Block | Registers |
|---|---|
| Ports | `P0`-`P9`, `P11`-`P15` at `0xFFF00 + n`; modes `PM` at `0xFFF20 + n`, reset `FF`. Port 10 is not there |
| Port options, stored | `PU5` F0035, `PU8` F0038, `PU9` F0039, `PU11` F003B, `ADPC` F0017, `NFEN0` F0060, `PCLOE0`/`CKS0` FFFA5 |
| Clock | `CMC` FFFA0, `CSC` FFFA1 (reset `C0`), `OSTC` FFFA2, `OSTS` FFFA3 (reset 7), `CKC` FFFA4 (reset 9), `OSMC` F00F3, `PER0` F00F0, `PER1` F00F1, `RESF` FFFA8 |
| Pin interrupts | `EGP0` FFF38, `EGN0` FFF39, `EGP1` FFF3A, `EGN1` FFF3B |
| Interrupts, `2` | `IF2` FFFD0, `MK2` FFFD4, `PR02` FFFD8, `PR12` FFFDC, `IF0` FFFE0, `IF1` FFFE2, `MK0` FFFE4, `MK1` FFFE6, `PR00` FFFE8, `PR01` FFFEA, `PR10` FFFEC, `PR11` FFFEE. `MK` and `PR` reset `FFFF` |
| TAU0, `2` | `TCR02` F0184, `TCR03` F0186, `TMR02` F0194, `TMR03` F0196, `TS0` F01B2, `TT0` F01B4, `TPS0` F01B6, `TDR02` FFF64, `TDR03` FFF66 |
| TAU1, `2` | `TCR10` F01C0, `TMR10` F01C8, `TS1` F01DA, `TPS1` F01DE, `TDR10` FFF70 |
| RTC | `SEC` FFF92, `MIN` 93, `HOUR` 94, `WEEK` 95, `DAY` 96, `MONTH` 97, `YEAR` 98, `SUBCUD` 99, `ALARMWM` 9A, `ALARMWH` 9B, `ALARMWW` 9C, `RTCC0` 9D, `RTCC1` 9E |
| A/D | `ADM` FFF30: setting bit 7 stops the run |
| I2C | `IICA` FFF50, `IICS` FFF51, `IICF` FFF52, `IICCTL0` F0230, `IICCTL1` F0231, `IICWL` F0232, `IICWH` F0233, `SVA` F0234 |
| Serial set-up, `2`, stored | unit 0: `SMR00` F0110, `SMR02` F0114, `SCR00` F0118, `SCR02` F011C, `SPS0` F0126, `SO0` F0128, `SOE0` F012A; unit 1: `SOE1` F016A; unit 2 (in no manual; psp2's names, order as in units 0 and 1): `SIR20` F0204, `SIR21` F0206, `SMR20` F0208, `SMR21` F020A, `SCR20` F020C, `SCR21` F020E, `SPS2` F0216, `SO2` F0218, `SOE2` F021A, `SOL2` F0220 |
| Serial start and stop, `2` | `SS0` F0122, `ST0` F0124, `ST1` F0164, `SS2` F0212, `ST2` F0214: read 0 |
| Serial data, `2`, secret | `SDR00` FFF10, `SDR02` FFF44, `SDR20` FFF4C, `SDR21` FFF4E: a word write sets the speed; a byte access stops the run |
| Flash control | `BECTL` FFFBE (stored), `PFCMD` FFFC0, `FLPMC` FFFC4; the library's mailbox `FSLADDR` F0800 (`2`), F0802, F0803, `FSLPTR` F0804 (`2`), F0806 |
| Mask ROM | `0xEFFD0` (`2`, its bytes too), read only: 4 x the number of blocks, `0x400` |

**Rules.**

- **Ports.** An output bit (`PM` 0) reads its latch, an input bit reads the pin. Undriven pins are high. The one
  driven pin is P4.6, the power button: low when pressed. It is also INTP1.
- **Clock.** `OSTC` has its top `OSTS + 1` bits set as soon as `CSC` bit 7 is 0, else it is 0. `CKC` bit 5 follows
  bit 4 and bit 7 follows bit 6. `RESF` reads 0: a power-on.
- **Interrupts.** Bit n over `IF0`, `IF1`, `IF2` is vector `4 + 2n`; its level is `PR1x` bit x 2 + `PR0x` bit. A
  write to `IF`, `MK` or `PR` holds interrupts for one instruction [manual]. INTPn, n 0 to 5, has vector `8 + 2n`
  and is requested on the edges `EGP0` (rising) and `EGN0` (falling) name.
- **Timers.** The count clock is the chip's, shifted by `TPS` bits 7-4 if `TMR` bit 15 is set, else by bits 3-0.
  `TMR & 0x0E` 0 repeats, 8 counts once; any other `TMR` bit stops the run. A start loads `TDR`; after `TDR + 1`
  counts comes the interrupt. A new `TDR` counts from the next load. `TCR` is what is left. A start or stop of a
  channel not in the table stops the run. `TS` and `TT` read 0. Vectors: TM02 `0x30`, TM03 `0x32`, TM10 `0x56`.
- **RTC.** `RTCC0` bit 7 starts it; bits 2-0 must then be 1, every 0.5 s. Vector `0x36`. The counters are written
  and never read by the firmware: reading one stops the run.
- **I2C.** `IICCTL0`: 7 on, 5 go on, 4 interrupt at stop, 1 start, 0 stop. `IICS`: 7 master, 3 sending, 2
  acknowledged. After a start, `IICA` takes an address; 9 bit times later comes vector `0x2A` with `0x88` in `IICS`
  for a write, `0x80` for a read: nobody acknowledged. A bit time is `IICWL + IICWH` clocks. A stop interrupts one bit
  time later
  if bit 4 is set. Start and stop bits read 0. `IICA` without a start, or "go on", stops the run.
- **`FLPMC`** takes a value only as `PFCMD = A5`, then value, its complement, value. Any other write to it
  stops the run. `0x1D` is self-programming, `0x0C` is normal.

## The flash library

A call of `0xEFFF8` runs host code, then returns to the caller. Register bank 3 is selected: the command is in C,
the status comes back in B. It takes no time. Anything not listed stops the run, and so does a call while
`FLPMC` is not `0x1D`.

| Command | Does | Status |
|---|---|---|
| 0, 2 | start | 0 |
| 3 | erases a block | 0 |
| 6 | verifies a block | 0 |
| 8 | blank check of a block | 0, or `0x1B` when a byte is not `FF` |
| `0x17` | writes `F0803` words (4 bytes each, 1 to 64) from RAM at `0xF0000 + FSLPTR` to `FSLADDR + F0802 << 16` | 0 |

The block of 3, 6 and 8 is `F0803 + F0804 << 8`. Blocks outside 240 to 255 stop the run, and so does writing
flash that is not blank: what status that gives is not known.

## Review Focus

1. **An event started by the same instruction that ends in HALT**, or due at the very clock the chip falls
   asleep: it must still wake it. (Task 5)
2. **A timer stopped or started again before it fires** must not fire for the old start. (Task 3)
3. **`nvs.bin` or scratchpad of the wrong size**, or a flash whose journal area is not one we made: a clear
   error before the run, not a syscon that formats the console's settings away. (Tasks 1 and 5)
4. **A stop report in the middle of an I2C or serial access** must show the register and no value. (Task 5)
5. **An interrupt requested while masked** stays requested and comes when it is unmasked; clearing its bit
   in `IF` drops it. (Task 2)

## Files

New library `vitaemu_ernie` in `CMakeLists.txt`, linked to `vitaemu_k0r`. All in `src/hw/syscon/`:

| File | What it is |
|---|---|
| `nvs_journal.{h,cpp}` | `nvs.bin` to journal and back; the kept RAM |
| `k0r_registers.{h,cpp}` | the table of registers, a `Device` for both areas |
| `k0r_interrupt_unit.{h,cpp}` | `IF`, `MK`, `PR`, pin edges |
| `k0r_timers.{h,cpp}` | TAU0, TAU1, RTC |
| `flash_library.{h,cpp}` | the library, `FLPMC` |
| `k0r_i2c.{h,cpp}` | the bus where nobody answers |
| `ernie_board.{h,cpp}` | memory, ports, clock, stored registers, the button, stepping |

Tests: `tests/tests_ernie.cpp`, `register_ernie_tests`. Changed: `src/cpu/rl78/k0r.{h,cpp}` (the ROM call), documents.

---

### Task 1: The journal and the kept RAM

**Files:** Create `nvs_journal.{h,cpp}`, `tests/tests_ernie.cpp`. Modify `CMakeLists.txt`, `tests/test_util.h`,
`tests/tests.cpp`.

**Interfaces:** Produces:

```cpp
inline constexpr std::uint32_t kNvsJournalBase = 0x3C000, kKeptRamBase = 0xFD900;
inline constexpr std::size_t kNvsJournalSize = 0x4000, kNvsStoreSize = 0xF80, kNvsRecordSize = 0x20;
Bytes make_nvs_journal(ByteSpan nvs);      // 0xB60 bytes in, kNvsJournalSize out; FormatError for another size
Bytes read_nvs_journal(ByteSpan journal);  // kNvsStoreSize bytes; FormatError if blocks 0-3 and 8-15 are not marked as below
Bytes make_kept_ram(ByteSpan scratchpad);  // 0x100 bytes in, 0x10E out, for kKeptRamBase
```

Layout: blocks 0-3: at 0 the word `0x55555500` (block 0) or `0x55555555`, at 4 `FFFFFFFF`, 31 records from 8, at
`0x3E8` the byte 2. Blocks 4-7 erased. Blocks 8-15: `AAAAAAAA`, `FFFFFFFF`, then 25 entries of 40 bytes from 8:
record number (2 bytes), `FFFF`, 32 bytes, `0xFF00FFFF` once written. The last written entry of a record wins, in
the order of blocks and entries. Everything else is `FF`. Kept RAM: word `0xA55A`; word `0xFFFF` minus the sum
of the `0xFC` bytes from 4; then 10 zero bytes (reset cause, clock, alarm, 1 of padding); the scratchpad from `0x0E`.

- [x] **Step 1: Write the failing tests.**

`nvs_journal_layout`: for a ramp of `0xB60` bytes: size, the marks and header bytes at their offsets; byte
`0x3E0` of the NVS is at `0x408`; NVS `0xB60` to `0xF7F` is `FF`; blocks 4-7 are all `FF`. Sizes `0xB5F` and `0xB61`:
`FormatError`.

`nvs_journal_reads_back`: `read(make(x))` is x and `0x420` times `FF`. With entries added by hand for record 5 in
block 8 and again in block 9, and for record 122: the later one of record 5 is returned. An entry without its
written mark is ignored. A journal with block 2 erased, or with block 9 marked as data: `FormatError`.

`kept_ram_layout`: magic, the scratchpad at `0x0E`, and the check sum computed in the test over bytes 4 to `0xFF`.
Size `0xFF`: `FormatError`.

- [x] **Step 2:** `bt.sh nvs_journal_layout nvs_journal_reads_back kept_ram_layout`. Expected: compile error, no
  header.
- [x] **Step 3: Implement.**
- [x] **Step 4:** the same command. Expected: PASS.
- [x] **Step 5: Commit** `Syscon: the NVS journal and the kept RAM`

---

### Task 2: The table of registers and the interrupt unit

**Files:** Create `k0r_registers.{h,cpp}`, `k0r_interrupt_unit.{h,cpp}`. Modify `CMakeLists.txt`,
`tests/tests_ernie.cpp`.

**Interfaces:**
- Consumes: `K0rInterruptController`, `K0rInterrupt`.
- Produces:

```cpp
struct K0rRegister {
    const char* name = "";
    unsigned size = 1;        // 2: a word; either of its bytes can be accessed alone
    std::uint16_t reset = 0;
    std::function<std::uint16_t()> read;                                 // default: what is stored
    std::function<void(std::uint16_t value, std::uint16_t old)> write;   // called once, after storing
    bool readable = true, whole = false;  // whole: only the full word, a single byte stops the run
};
class K0rRegisters {
public:
    explicit K0rRegisters(Diagnostics& diagnostics);
    void add(std::uint32_t address, K0rRegister reg);  // std::logic_error: taken, odd word, outside both areas
    std::uint16_t value(std::uint32_t address) const;  // as stored; std::logic_error if there is none
    void set(std::uint32_t address, std::uint16_t value);  // no hook
    void map(Bus& bus);                                // 0xF0000-0xF0FFF and 0xFFF00-0xFFFFF
    // Stops the run: "unsupported register use", "<name>: <why>". `why` never holds a value.
    void unsupported(std::uint32_t address, const std::string& why);
};
class K0rInterruptUnit : public K0rInterruptController {
public:
    K0rInterruptUnit(K0rRegisters& registers, std::function<void()> hold);
    void request(std::uint16_t vector);
    void pin_edge(unsigned intp, bool rising);  // INTP0 to INTP5
};
```

- [x] **Step 1: Write the failing tests.**

`k0r_register_table`: a word register written whole, then its high byte alone: the hook sees each new word once, with
the old one;
`value` agrees. A word access over two byte registers, an address without a register, and a byte of a `whole` one: the
bus
reports a fault. `readable = false`: reading is a fault. Twice the same address: `std::logic_error`.

`k0r_interrupt_registers`: `request(0x56)` sets bit 1 of `0xFFFD1`, for `(0x56 - 4) / 2 = 41`; `pending()` is false
until
`MK2` bit 9 is 0, then true, and `highest()` gives `0x56` with level 3. `PR02` bit 9 cleared: level 2. With `0x2A` at
the same
level: `0x2A`; at a worse level: `0x56`. `accept` clears the bit. A bit cleared by writing `IF2` is gone; one set by
writing is a request. Every write to `IF`, `MK`, `PR` calls `hold` once; reads do not.

`k0r_pin_edges`: INTP1 with `EGN0` bit 1: falling requests `0x0A`, rising nothing; with `EGP0` bit 1 the reverse; with
neither, nothing.

- [x] **Step 2:** `bt.sh` with the three. Expected: compile error.
- [x] **Step 3: Implement.**
- [x] **Step 4:** the same command. Expected: PASS.
- [x] **Step 5: Commit** `Syscon: the table of registers and the interrupt unit`

---

### Task 3: Timers, RTC and I2C

**Files:** Create `k0r_timers.{h,cpp}`, `k0r_i2c.{h,cpp}`. Modify `CMakeLists.txt`, `tests/tests_ernie.cpp`.

**Interfaces:**
- Consumes: `K0rRegisters`, `K0rInterruptUnit::request`, `Scheduler`.
- Produces: `inline constexpr Picoseconds kK0rClock = 125'000;` and classes `K0rTimers`, `K0rRtc`, `K0rI2c`, each
  built from
  `(K0rRegisters&, K0rInterruptUnit&, Scheduler&, Diagnostics&)`, with no other public function.

- [x] **Step 1: Write the failing tests.** A rig with a bus, the table, the unit and a scheduler; no processor.

`k0r_timer_repeats`: `TPS1 = F0`, `TMR10 = 0`, `TDR10 = 7D00`, `TS1 = 1`: no request after 32,000 clocks, one after
32,001, the next
after 64,002. `TCR10` right after the start is `7D00`, 100 clocks later `7C9C`. `TS1` reads 0.

`k0r_timer_counts_once`: `TPS0 = 80`, `TMR03 = 8008`, `TDR03 = 0`: one request at 256 clocks and none in the next
million. `TDR03 = 9`: at 2,560.

`k0r_timer_stop_and_restart`: `TT0` bit 3 before it is due: no request, ever. Started again at half time: one request,
counted from the
second start. A `TDR` written while a repeating timer runs counts from the next period.

`k0r_timer_refusals`: `TS0 = 1` (channel 0), `TMR03 = 0004`, `TMR02 = 8001`: each stops the run, and the report names
the register.

`k0r_rtc`: `RTCC0 = 09`, then `89`: `0x36` after 4,000,000 clocks and again every 4,000,000. `09` again: none. `8A`
stops the run. Reading
`SEC` is a fault.

`k0r_i2c_nobody`: `IICWL = 0B`, `IICWH = 08`, `IICCTL0 = 9C`; `9D`: vector `0x2A` after 19 clocks. `8C`, `8E`, `IICA =
D0`: `0x2A` after 171 clocks, `IICS` is
`88`; for `D1` it is `80`. `8D`: no interrupt. `IICCTL0` then reads `8C`. `IICA` without a start, and bit 5: the run
stops. The sink of
`Channel::Syscon` got `I2C: no device at 0xD0`: an address, no data.

- [x] **Step 2:** `bt.sh` with the six. Expected: compile error.
- [x] **Step 3: Implement.** Each start keeps the scheduler's id and cancels the one before.
- [x] **Step 4:** the same command. Expected: PASS.
- [x] **Step 5: Commit** `Syscon: timers, the clock's interrupt, and I2C without devices`

---

### Task 4: The flash library

**Files:** Create `flash_library.{h,cpp}`. Modify `k0r.{h,cpp}`, `CMakeLists.txt`, `tests/tests_ernie.cpp`,
`tests/tests_k0r.cpp`.

**Interfaces:** Produces:

```cpp
// K0rCpu: reaching `entry` runs `call` and returns to the caller. No clocks, not counted as an instruction.
void set_rom_call(std::uint32_t entry, std::function<void()> call);

class FlashLibrary {
public:
    static constexpr std::uint32_t kEntry = 0xEFFF8;
    // Adds BECTL, PFCMD, FLPMC and the mailbox, and sets the ROM call.
    FlashLibrary(std::span<std::uint8_t> flash, std::span<const std::uint8_t> ram, K0rRegisters& registers, K0rCpu& cpu, Diagnostics& diagnostics);
};
```

- [x] **Step 1: Write the failing tests.**

`k0r_rom_call`: a program calls `0xEFFF8` with `CALL !!addr20`; the function sees PC `0xEFFF8` and changes a register;
the
next instruction runs with it, SP is as before, and the clocks are those of the `CALL` alone. `diag.stop` inside the
function ends the run
with `Fault`. Without `set_rom_call`: `execution outside the flash`, as today.

`flash_library_commands`: called through a program, bank 3. Start: B 0. Blank check of 240: 0, and `1B` with one byte
cleared. Write of
2 words from RAM `0xFE07C` to `0x3E008`: those 8 bytes and no others change, B 0. Erase of 248: all `FF`.

`flash_library_refusals`: each stops the run, flash unchanged: command 9; erase of block 239; a write that begins in
block 239 or runs past
`0x3FFFF`; 0 and 65 words; a source outside the RAM; a write onto a byte that is not `FF`; a call with `FLPMC` `0C`.
The reports hold the command or
block number and nothing of the data.

`flash_mode_sequence`: `A5`, `1D`, `E2`, `1D` sets `FLPMC` to `1D`. Without `A5`, or with a wrong complement: the run
stops.

- [x] **Step 2:** `bt.sh` with the four. Expected: compile error.
- [x] **Step 3: Implement.** A write or an erase is told to `Channel::Syscon` as `flash: 8 bytes written in block 248`
  or `flash: block 248 erased`.
- [x] **Step 4:** the same command, then all `k0r_` tests. Expected: PASS.
- [x] **Step 5: Commit** `Syscon: the mask ROM's flash library`

---

### Task 5: The board

**Files:** Create `ernie_board.{h,cpp}`. Modify `CMakeLists.txt`, `tests/tests_ernie.cpp`.

**Interfaces:**
- Consumes: everything above; `kSysconFlashSize`.
- Produces:

```cpp
struct ErnieConfig {
    Bytes flash;               // 256 KiB, the journal included
    Bytes scratchpad;          // 0x100 bytes
    bool power_button = true;  // held from time 0 until 20 ms after the link opens; false: never pressed
};
class ErnieBoard {
public:
    ErnieBoard(ErnieConfig config, Diagnostics& diagnostics);  // FormatError: a wrong size, or no journal
    ~ErnieBoard();
    // One instruction or interrupt entry; asleep with nothing to do, the way to the next event. False once the run has stopped.
    bool step();
    Picoseconds now() const;
    std::uint64_t instructions() const;
    bool sleeping() const;
    bool drives_high(unsigned port, unsigned bit) const;  // an output whose latch is 1
    bool board_power() const { return drives_high(9, 5); }
    bool link_open() const { return drives_high(5, 6); }
    ByteSpan flash() const;
    ByteSpan ram() const;      // from K0rCpu::kRamBase; holds secrets
};
```

The constructor sets the masks and makes the bus's observer the diagnostics. The erased journal the firmware may
format itself is
accepted: all 16 blocks `FF`. Stops of its own: `syscon reset` for `FF` in a block that holds anything else; `erased
flash
executed` for `FF` in a block that is all `FF`; `syscon asleep` when it sleeps, no event is due and no request can
come.
Changes of P9.5, P5.6 and the button are told to `Channel::Syscon` with their time.

- [x] **Step 1: Write the failing tests.** Programs are made of bytes, as in `tests_k0r.cpp`, in a flash with a
  journal.

`ernie_ports`: undriven inputs read 1; an output reads its latch; `P4` with the button up reads bit 6 as 1, held as 0;
`drives_high` is false for
an input with latch 1. An access to port 10 stops the run.

`ernie_clock_start`: `CSC` bit 7 cleared with `OSTS` 1: `OSTC` is `C0` at the next instruction. `CKC = 18` reads `38`.
`RESF` reads 0.

`ernie_tick_wakes_halt`: a program starts TM10, enables interrupts and halts in a loop; its handler counts in RAM.
After 1 s of board time the count is
249, and fewer than 5,000 instructions have run.

`ernie_event_at_the_edge_of_halt`: a timer whose interrupt falls due at each clock from 3 before to 3 behind the
`HALT`: the handler runs once in every case.

`ernie_button`: a program that sets P5.6 at once and then samples P4.6: low until 20 ms after, high from then on; with
`EGN0` bit 1
set no interrupt comes at release, with `EGP0` bit 1 vector `0x0A` does. `power_button = false`: high from the start.

`ernie_stops`: `FF` in code: `syscon reset`; a jump into an erased block: `erased flash executed`; `HALT` with
everything masked and no timer: `syscon
asleep`; a byte written to `SDR00`; `ADM` bit 7; an unknown register. None of the reports, their recent accesses
included, holds the byte
that was written: the program writes `5A` and the test looks for it.

`ernie_bad_input`: flash of another size, scratchpad of `0xFF` bytes, journal with one block's mark broken:
`FormatError` that says which.

`ernie_kept_ram`: `0xFD900` holds `make_kept_ram`'s bytes and every other RAM byte is 0 before the first step.

- [x] **Step 2:** `bt.sh` with the eight. Expected: compile error.
- [x] **Step 3: Implement.** `step`: `cpu.run(1)`, then the scheduler moves by its clocks. If the chip sleeps and
  nothing is pending
  after that, the scheduler moves to its next event. A register sees the time at which its instruction began.
- [x] **Step 4:** the same command, then the suite without firmware. Expected: PASS.
- [x] **Step 5: Commit** `Syscon: the board`

---

### Task 6: The real firmware, and the documents

**Files:** Modify `tests/tests_ernie.cpp`, `docs/STANDINS.md`, `docs/hardware/ernie.md`, `docs/hardware/k0r.md`, the
design.

**Interfaces:** Consumes `ErnieBoard`; the image as in `k0r_real_start`. The tests' NVS is a ramp, their scratchpad
too.

- [x] **Step 1: Write the tests** (they need `VITAEMU_FW_365` and `VITAEMU_KEYS`; skip without). Written down
  beforehand:

`ernie_real_button_up`, 6 s: P9.5 and P5.6 are never high; the last second has fewer than 500,000 instructions; at the
end it sleeps. In
`read_nvs_journal` the first `0xF40` bytes are as put in, and something behind them has changed. A second board with
the flash the first one
left runs 4.5 s and changes no byte of flash.

`ernie_real_button_held`, 4 s: P9.5 rises, then P5.6, both between 1.5 and 2.5 s; both stay high to the end; P1.7
rises after P5.6. The
scratchpad's bytes at `0xFD90E` are as put in.

`ernie_real_same_twice`: the held run twice, 2.5 s: same time, same instruction count, same SHA-256 of flash and RAM
together. (The digest is
compared, not printed.)

`ernie_real_journal`: 4.5 s with an erased journal area, and with `make_nvs_journal` of `0xB60` times `FF`: all 16
blocks equal.

- [x] **Step 2:** `bt.sh` with the four. Expected: PASS. A stop is looked up by its address, in the trial and in psp2;
  a register missing in the table
  gets a row, a test and a sentence here.
- [x] **Step 3: Against the trial, by hand.** `$S/syscon-trial/rtc4.py up|release 6000 rtc one zero` with a journal of
  ones gives: button up 1,592,859
  instructions; held: P9.5 at 1733.14 ms, P5.6 at 1736.43, P1.7 at 1760.22; interrupts `0x2A` 26 and 29, `0x32` 1 and
  2, `0x36` 11, `0x56`
  1,498; 84 writes in both. The board runs the same scenarios (a throwaway program in `$S`). Expected: within 1 ms and
  the same interrupt counts. The
  known differences are the length of an I2C stop (19 clocks here, 80 there) and `TS`, `SS`, `TT`, `ST` reading 0.
  Anything else is explained or fixed.
- [x] **Step 4: Documents.** `ernie.md`: the chip's parts and registers, the journal, the kept RAM, the power-on with
  its times, the flash library;
  its sentence that the firmware stops at `0xFFFA0` goes. `k0r.md`: the ROM call. The design: the six changes above,
  each marked "changed in stage
  3's plan", also in its table of stages. STANDINS:

  | # | What stands in | For |
  |---|---|---|
  | 84 | The mask ROM's flash library is host code and takes no time; it works on blocks 240-255 only | The library in the chip |
  | 85, added | Oscillators are stable at once. The chip runs at 8 MHz from its first instruction. The RTC starts at zero, its first interrupt 0.5 s after it is started. Clock gates are stored and gate nothing | |
  | 86 | The power button is held from time 0 until 20 ms after the link opens | A person |
  | 87 | Nothing answers on the I2C bus; a bit takes `IICWL + IICWH` clocks | Power controller, charger, battery |
  | 88 | Pins nobody drives read high. A conversion of the A/D converter, or a byte sent on a serial port, stops the run | What is on the board |
  | 89 | The journal and the kept RAM are made from `nvs.bin` and the scratchpad. The last `0x420` bytes of the NVS are erased, and the firmware fills in 64 of them at every start. What it writes is lost at the end | The console's own |

- [x] **Step 5:** Debug and Release build; `full.sh`; the suite without firmware. Expected: all PASS.
- [x] **Step 6: Commit** `Syscon: the real firmware powers its board on`

Then the final review of the branch, in the session, against the Review Focus. The merge is the user's word.

## What this stage does not do

No link, so nothing talks to the syscon: stage 4. Nothing in `vitaemu` changes: a run still uses `SysconModel` until
stage 5, which
also brings "power off" when P9.5 falls and the 5 s limit for a link that never opens.

## What came out

Built 2026-12-23. The numbers above are the trial's, which counted one clock for most instructions. With the
manual's times: button up 1,593,327 instructions in 6 s; held: P9.5 at 1741.38 ms, P5.6 at 1745.45, P1.7 at
1768.57. The events are the same: 26 and 29 I2C transfers to the same addresses, 84 writes of flash.
