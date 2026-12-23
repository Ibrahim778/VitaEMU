# Milestone 5, stage 2: the 78K0R interpreter. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the
> main session (the user's decision). No implementer or reviewer agents and no advisor
> calls; the final whole-branch review is done in the session too. Subagents only for
> work that can really run in parallel. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** an interpreter for the syscon's processor, with every instruction of the manual tested, that
agrees with two other interpreters, one of them on 1.9 million instructions of the real firmware.

**Architecture:** a table with one row per opcode (text, length, clocks, body) drives a `Cpu`. The
processor reads flash and RAM directly and everything else through a `Bus`, so a register nobody
modelled stops the run. Interrupts come from a controller behind a small interface; the real one is
stage 3's.

**Tech Stack:** C++20, MSVC; `Cpu`, `Bus`, `Diagnostics`. No new dependency.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-5-syscon-design.md`, "The interpreter and its
time" and stage 2. Manual: Renesas R01US0029EJ0600 (78K0R instructions), text in the scratchpad as
`$S/syscon-refs/pdf/k0r.txt`: clocks and flags in table 5-5, opcodes in tables 5-7 to 5-10.

Helper scripts in the scratchpad `$S`: `bt.sh <test>...`, `full.sh`. Throwaway checks: `$S/k0r-check`.

## Global Constraints

- No Sony code or firmware bytes in the repository, documents, logs, tests, commit messages or chat.
  Addresses, counts, block numbers and sizes may be shown.
- No tool or test writes a decrypted syscon image to disk, or prints any of its bytes. A stop report
  gives the address of the instruction and no contents: **not the opcode either**.
- No silent tolerance: what the manual forbids or leaves out stops the run.
- rl78prox and GDB's simulator are read or run for comparison. No code from them or from the trial.
- Branch `syscon-stage2`, from `master`. Commit at the end of each task; never push.
- The suite passes with and without `VITAEMU_FW_365` and `VITAEMU_KEYS`.

## What was measured for this plan

- **The design's end for this stage proves almost nothing.** The image touches its first hardware
  register, `0xFFFA0`, after 3 instructions. That check stays (task 6) and gets a strong one beside it:
  running in step with the trial from reset to the handshakes.
- In that scenario the firmware executes 1,902,595 instructions and 391 different opcodes (219, 57, 69
  and 46 in the four maps). It makes no odd word access, runs nothing outside the flash, never uses
  STOP or BRK, and prefixes nothing with `ES:` that the manual does not.
- **The trial has a bug.** It skips 3 bytes for `61 90`, `61 B0` and their like (`ADDC A, [HL + B]`);
  the manual and binutils say 2. So every instruction is also tested by being skipped.
- GDB's simulator core builds with the gcc on this PC from the files already in the scratchpad.
  Nothing has to be downloaded. 35 results of tasks 2 and 3 were run through it: it differs on 10 flag values, and
  the manual agrees with this plan on all 10 (see task 6, step 3). It replaces the design's "programs from GCC":
  random instructions reach more flags than compiled programs, and the real firmware is the program.

## Rules the code and the tests use

**Opcodes.** First map: all but `11` (prefix), `31`, `61`, `71` (other maps), `21` and `FF`: 250. After `61`:
227. After `71`: 243. After `31`: 191; a shift by 0 is not an instruction. `61 88` is not one either
(the manual has no `XCH A, X` there; it is `08`).

**ES: (`11`)** adds 1 byte and 1 clock and is allowed on 211 opcodes: those with `!addr16`, `[DE]`,
`[HL]` and `word[..]` data operands (79, 36, 72, 24 in the four maps). Before any other it stops the run.

**Clocks.** Table 5-5, column "Note 1"; column "Note 2" when the data was read from flash or its mirror.
A conditional branch taken adds 2, or 1 if its bit came from flash. Writing PSW by its address adds 2
(`MOV PSW, #byte` 3, `SET1 PSW.bit` and `EI` 4), except in `BTCLR`. A skipped instruction takes 1 clock,
2 with a prefix. Entering an interrupt takes 9 [trial; the device manual is not at hand].

**Addresses.**

| Range | What answers |
|---|---|
| `0x00000`-`0x3FFFF` | flash; code runs only here |
| `0xF1000`-`0xFCEFF` | mirror of flash `0x01000`-`0x0CEFF`, or `0x11000`-`0x1CEFF` when PMC bit 0 is set; read only |
| `0xFCF00`-`0xFFEFF` | RAM; bank n of the registers is at `0xFFEF8 - 8n`, in the order X A C B E D L H |
| `0xFFFF8`/`9`, `FA`, `FC`, `FD`, `FE` | SP, PSW, CS, ES, PMC: in the processor. CS and ES have 4 bits, PMC one; the rest read 0 |
| all else | the `Bus`, one access of the instruction's size; unanswered stops the run |

Without `ES:` an address is `0xF0000` plus 16 bits, and a sum above `0xFFFF` stops the run. With it the
sum is made in 20 bits and carries out of the low 16; above `0xFFFFF` it stops the run.

**Flags.** AC is undefined in the manual after `ADDW`, `SUBW`, `CMPW`: cleared here. `ADDW SP` and
`SUBW SP` change no flag. `INC` and `DEC` leave CY. `MOVS`: Z when X is 0, CY when A or X is 0.
`CMPS`: Z and AC as a compare, CY when they differ or A or the memory byte is 0.

**Interrupts.** Taken between instructions when IE is 1 and the request's level is not above ISP. Pushes
PC and PSW as `BRK` does, clears IE, sets ISP to level - 1 (0 for level 0) [trial, rl78prox]. None is
taken right after: a write to PSW by address, `EI`, `DI`, `POP PSW`, `RETI`, `RETB`, any `SK..`, nor
between a prefix and its instruction [manual]. A request that is not masked ends HALT, whatever IE is.

**Reset.** PC from address 0, PSW `0x06`, ES `0x0F`, CS 0, PMC 0; SP 0 (undefined in the manual).

## Review Focus

1. **A register reached through its own address**, or a bank changed inside an instruction (`POP PSW`,
   `RETI`): the new bank must be used at once, and `MOV saddr, A` onto `0xFFEF9` must not be undone by a
   cached copy. (Task 2)
2. **`ES:` data across a 64 KiB boundary** carries on; without `ES:` it stops. (Task 2)
3. **Read-modify-write on a device register** is one read and one write; a word is one access of two
   bytes, never two of one. (Task 3)
4. **The same program in slices of any size** ends the same, with the same clocks and the interrupt at
   the same instruction. (Task 5)
5. **A stop report** on firmware must show no opcode, operand or register value. (Tasks 2 and 6)

## Files

| File | Change |
|---|---|
| `src/cpu/rl78/k0r.{h,cpp}` | new: `K0rCpu`, the interrupt interface, memory rules |
| `src/cpu/rl78/k0r_table.{h,cpp}`, `k0r_insn.inc` | new: the rows and their bodies |
| `tests/k0r_case.h`, `tests/tests_k0r.cpp` | new; registered as `register_k0r_tests` in `tests/test_util.h` and `tests/tests.cpp` |
| `CMakeLists.txt` | the sources and tests |
| `docs/hardware/k0r.md` | new: the rules above, with sources, and the results of task 6 |
| `docs/STANDINS.md`, `docs/hardware/ernie.md` | row 85; one paragraph and a link |

---

### Task 1: The instruction table

**Files:** Create `k0r_table.{h,cpp}`, `k0r_insn.inc`, `tests/tests_k0r.cpp`. Modify `CMakeLists.txt`,
`tests/test_util.h`, `tests/tests.cpp`.

**Interfaces:** Produces:

```cpp
class K0rCpu;
enum class K0rMap { First, After61, After71, After31 };
struct K0rInsn {
    const char* text;           // as the manual writes it: "MOV A, [DE + byte]", "SHL A, 3", "SEL RB2"
    std::uint8_t length;        // bytes, without the ES: prefix
    std::uint8_t clocks;        // a branch: when not taken
    std::uint8_t flash_clocks;  // when its data was read from flash; 0 if that cannot be
    bool es;                    // may follow the ES: prefix
    void (*exec)(K0rCpu&);      // nullptr until tasks 2 to 5 write it
};
const K0rInsn* k0r_decode(K0rMap map, std::uint8_t opcode);  // nullptr: no such instruction
```

- [ ] **Step 1: Write the failing tests.**

`k0r_table_counts`: rows per map 250, 227, 243, 191; rows with `es` 79, 36, 72, 24. `nullptr` for `11`,
`31`, `61`, `71`, `FF`; after `61` for `19 39 83 88 98 BA F1`; after `71` for `90 A8 F8`; after `31` for
`06 07 0A 0F 87 F8`. Every row: length 1 to 4, `flash_clocks` 0 or above `clocks`, text not used twice.

`k0r_table_rows`, checking text, length, clocks, flash clocks and es:

| Map | Op | Text | L | C | F | ES |
|---|---|---|---|---|---|---|
| first | `00` | `NOP` | 1 | 1 | 0 | no |
| first | `40` | `CMP !addr16, #byte` | 4 | 1 | 4 | yes |
| first | `6D` | `OR A, [HL]` | 1 | 1 | 4 | yes |
| first | `1A` | `ADDC saddr, #byte` | 3 | 2 | 0 | no |
| first | `4A` | `CMP saddr, #byte` | 3 | 1 | 0 | no |
| first | `79` | `MOVW AX, word[BC]` | 3 | 1 | 4 | yes |
| first | `B2` | `DECW !addr16` | 3 | 2 | 0 | yes |
| first | `CB` | `MOVW sfrp, #word` | 4 | 1 | 0 | no |
| first | `D7` | `RET` | 1 | 6 | 0 | no |
| first | `DF` | `BNZ $addr20` | 2 | 2 | 0 | no |
| first | `EC` | `BR !!addr20` | 4 | 3 | 0 | no |
| `61` | `90` | `ADDC A, [HL + B]` | 2 | 1 | 4 | yes |
| `61` | `AA` | `XCH A, !addr16` | 4 | 2 | 0 | yes |
| `61` | `94` | `CALLT [0082H]` | 2 | 5 | 0 | no |
| `61` | `C3` | `BH $addr20` | 3 | 2 | 0 | no |
| `61` | `DE` | `CMPS X, [HL + byte]` | 3 | 1 | 4 | yes |
| `71` | `38` | `CLR1 !addr16.3` | 4 | 2 | 0 | yes |
| `71` | `B4` | `MOV1 CY, [HL].3` | 2 | 1 | 4 | yes |
| `71` | `C0` | `NOT1 CY` | 2 | 1 | 0 | no |
| `31` | `52` | `BT saddr.5, $addr20` | 4 | 3 | 0 | no |
| `31` | `D5` | `BF [HL].5, $addr20` | 3 | 3 | 6 | yes |
| `31` | `FE` | `SHRW AX, 15` | 2 | 1 | 0 | no |

`CALLT`'s vector is `0x80 | (op & 3) << 4 | (op >> 3 & 0xE)`: column 4 of table 5-8 is `0080H` to `008EH`,
column 5 `0090H` to `009EH`, and so on.

- [ ] **Step 2:** `bt.sh k0r_table_counts k0r_table_rows`. Expected: compile error, no `k0r_table.h`.
- [ ] **Step 3: Write the rows** from tables 5-5 and 5-7 to 5-10. Families that repeat over registers, bits
  or shift counts are one macro each; texts are built once at start.
- [ ] **Step 4:** the same command. Expected: both PASS.
- [ ] **Step 5: Check the whole table against the manual, by hand.** `$S/k0r-check/table.py` parses table
  5-5 out of `k0r.txt` (operands, bytes, both clock columns), expands `r`, `rp`, `bit`, `cnt` and `RBn`, and
  compares with a dump of the rows. Expected: no difference; lines the script cannot read are listed and
  checked by eye. Lengths and map holes also against `opc.py` (binutils). Expected differences there: the
  `31` row 0 shifts, `61 88`, `FF`.
- [ ] **Step 6: Commit** `78K0R: the instruction table`

---

### Task 2: The processor, and moving data

**Files:** Create `k0r.{h,cpp}`, `tests/k0r_case.h`. Modify `k0r_insn.inc`, `tests/tests_k0r.cpp`.

**Interfaces:**
- Consumes: `K0rInsn`, `k0r_decode`.
- Produces:

```cpp
struct K0rInterrupt { std::uint16_t vector; unsigned level; };  // level 0 is the most urgent
class K0rInterruptController {
public:
    virtual ~K0rInterruptController() = default;
    virtual bool pending() const = 0;                         // some request is not masked
    virtual std::optional<K0rInterrupt> highest() const = 0;  // of those: lowest level, then lowest vector
    virtual void accept(std::uint16_t vector) = 0;            // the processor takes it: clear the request
};

class K0rCpu : public Cpu {
public:
    static constexpr std::uint32_t kFlashSize = 0x40000, kRamBase = 0xFCF00, kRamSize = 0x3000;
    // Throws std::logic_error for another size of flash or RAM.
    K0rCpu(ByteSpan flash, std::span<std::uint8_t> ram, Bus& registers, Diagnostics& diagnostics);

    RunResult run(std::uint64_t max_cycles) override;  // at least one instruction, unless asleep
    void set_irq(unsigned, bool) override;             // std::logic_error: see set_interrupts
    void reset() override;
    std::uint32_t pc() const override;
    void set_pc(std::uint32_t pc);
    void set_interrupts(K0rInterruptController* controller);
    void hold_interrupts();  // for a controller whose registers were written: none before the next instruction

    std::uint8_t reg(unsigned n) const;   // of the selected bank: 0 X, 1 A, 2 C, 3 B, 4 E, 5 D, 6 L, 7 H
    void set_reg(unsigned n, std::uint8_t value);
    std::uint8_t psw() const;  void set_psw(std::uint8_t value);
    std::uint16_t sp() const;  void set_sp(std::uint16_t value);  // bit 0 is always 0
    std::uint8_t es() const, cs() const, pmc() const;  void set_es(std::uint8_t), set_cs(std::uint8_t);
    std::uint64_t instructions() const, cycles() const;
    bool sleeping() const;
    bool reset_requested() const;  // it met 0xFF, which resets the chip; reset() clears it
};
```

`tests/k0r_case.h`:

```cpp
struct K0rState {  // all of what an instruction may change
    std::array<std::uint8_t, 8> r; std::uint8_t psw, es, cs; std::uint16_t sp; std::uint32_t pc;
    std::map<std::uint32_t, std::uint8_t> mem;  // RAM, flash, or registers of the fixture's device
};
struct K0rCase {
    std::string text; Bytes code; std::function<void(K0rState&)> before, after; unsigned clocks;
};
std::vector<K0rCase> transfer_cases(), arithmetic_cases(), bit_cases(), flow_cases();
void run_case(const K0rCase& c);
```

`run_case` puts the code at `0x02000`, applies `before` to a base state (each register a value of its own,
PSW `0x06`, SP `0xFE00`), runs one instruction, applies `after` to the same state, and compares
**everything**: registers, flags, SP, PC, clocks, all RAM. PC goes to the end of the code unless `after`
sets it. The table's text must equal the case's. Then it runs the case twice more:
- with `11` in front, when the row allows it, and ES `0x0F`: the same end, 1 byte and 1 clock more;
- behind `SKC` with CY 1: only PC changes, past it, in 2 clocks (3 with the prefix). From task 4 on.

- [ ] **Step 1: Write the failing tests.**

`k0r_reset`: with vector `0x2345`, after `reset()`: the reset rule above, bank 0, 0 cycles.

`k0r_transfers` runs `transfer_cases()`: every row of `MOV`, `XCH`, `ONEB`, `CLRB`, `MOVS`, `MOVW`,
`XCHW`, `ONEW`, `CLRW`, `PUSH`, `POP`, `ADDW SP`, `SUBW SP`, `SEL`, `NOP`. Bytes in memory are `0x5A` or
`0xA5` and differ from every register. Written out by hand, because a formula would hide the mistake:

| Code | Before | After | Clocks |
|---|---|---|---|
| `CE FA 81` | | PSW `0x81` | 3 |
| `9E FA` | A `0x40` | PSW `0x40` | 3 |
| `CB F8 01 FE` | | SP `0xFE00` | 1 |
| `9E FD` | A `0xF3` | ES `0x03` | 1 |
| `61 B8 20` | (`0xFFE20`) = `0x4C` | ES `0x0C` | 1 |
| `61 CE 02` | X 0, A 5 | (HL + 2) = 0, Z 1, CY 1 | 1 |
| `61 CE 02` | X `0x55`, A 0 | (HL + 2) = `0x55`, Z 0, CY 1 | 1 |
| `61 DD` | PSW `0xC7` | (SP - 1) = `0xC7`, (SP - 2) = 0, SP - 2 | 1 |
| `61 CD` | (SP + 1) = `0x28` | PSW `0x28`, SP + 2; the registers are bank 3's | 3 |
| `61 EF` | | bank 2 | 1 |

`k0r_addresses`:
- `MOV A, !1234H` (`8F 34 12`) reads flash `0x01234` in 4 clocks, and `0x11234` when PMC is 1.
- `11 8B` with ES 1, HL `0x8000` reads flash `0x18000` in 5 clocks.
- `11 8C 01` with ES 0, HL `0xFFFF` reads flash `0x10000`. `8C 01` with HL `0xFFFF` stops.
- `11 8C 01` with ES `0x0F`, HL `0xFFFF` stops.
- `9D F9` in bank 0 (saddr `0xFFEF9`, the A register itself) leaves A; `CD F9 77` makes A `0x77`.
- `MOV A, sfr` on a device register makes one read of size 1; `MOVW AX, sfrp` one read of size 2.

`k0r_stops`: each ends with `Fault`, the PC of the instruction, and this kind:

| What | Kind |
|---|---|
| `61 19`; `31 07`; `11 61 C8` (prefix on `SKC`) | `unknown instruction` |
| `8E 00` with nothing at `0xFFF00` | `unmapped access` |
| `AF 01 FE` (word at an odd address) | `unaligned access` |
| `9F 00 20` (mirror); `11 9B` with ES 0 | `write to flash` |
| `C1` with SP `0xCF00` | `stack outside RAM` |
| `61 FD` (`STOP`) | `unsupported instruction` |
| PC `0x40000` | `execution outside the flash` |

For all of them: neither `kind` nor `detail` contains the opcode's digits, and `detail` for the first three
says only which map, or that `ES:` was in front.

- [ ] **Step 2:** `bt.sh k0r_reset k0r_transfers k0r_addresses k0r_stops`. Expected: compile error.
- [ ] **Step 3: Implement.** Registers live in RAM only, no copy: `reg(n)` is `ram[0x2FF8 - 8 * bank + n]`.
  Operand bytes are read from flash at PC as the body asks for them. The clocks of a row are chosen after
  the body has run, from whether it read data from flash.
- [ ] **Step 4:** the same command. Expected: four PASS.
- [ ] **Step 5: Commit** `78K0R: the processor, memory and data transfers`

---

### Task 3: Arithmetic, logic and shifts

**Files:** Modify `k0r_insn.inc`, `tests/tests_k0r.cpp`.

**Interfaces:** Consumes `K0rCase`, `run_case`. Produces `arithmetic_cases()`.

- [ ] **Step 1: Write the failing tests.** `k0r_arithmetic` runs `arithmetic_cases()`: every row of `ADD` to
`CMP`, `CMP0`, `CMPS`, `ADDW`, `SUBW`, `CMPW`, `MULU`, `INC`, `DEC`, `INCW`, `DECW`, shifts and rotates. The
flags of each operation are pinned by these values, written out; the other operand forms then run two of
them each.

| Operation | Operands, CY before | Result | Z AC CY |
|---|---|---|---|
| ADD | `0F` + `01` | `10` | 0 1 0 |
| ADD | `FF` + `01` | `00` | 1 1 1 |
| ADD | `80` + `80` | `00` | 1 0 1 |
| ADDC | `FF` + `00`, 1 | `00` | 1 1 1 |
| ADDC | `0F` + `F0`, 0 | `FF` | 0 0 0 |
| SUB | `10` - `01` | `0F` | 0 1 0 |
| SUB | `00` - `01` | `FF` | 0 1 1 |
| SUBC | `00` - `FF`, 1 | `00` | 1 1 1 |
| SUBC | `05` - `05`, 1 | `FF` | 0 1 1 |
| CMP | `42` - `42` | none stored | 1 0 0 |
| AND, OR, XOR | `F0`, `0F`; `F0`, `F0` | by the operation | Z only |
| CMP0 | `00`; `80` | none stored | 1 0 0; 0 0 0 |
| CMPS | X `42`, memory `42`, A 1 | none stored | 1 0 0 |
| CMPS | X `42`, memory `42`, A 0 | none stored | 1 0 1 |
| CMPS | X `00`, memory `00`, A 1 | none stored | 1 0 1 |
| ADDW | `FFFF` + `0001` | `0000` | 1 0 1 |
| SUBW | `0100` - `0001` | `00FF` | 0 0 0 |
| CMPW | `0000` - `0001` | none stored | 0 0 1 |
| INC | `FF`, 0; `0F`, 1 | `00`; `10` | 1 1 0; 0 1 1 |
| DEC | `00`, 0; `10`, 1 | `FF`; `0F` | 0 1 0; 0 1 1 |
| INCW, DECW | `FFFF`; `0000` | `0000`; `FFFF` | none |
| MULU X | A `FF`, X `FF` | AX `FE01` | none |
| SHR A, 3 | `F5` | `1E` | CY 1 |
| SAR A, 4 | `8C` | `F8` | CY 1 |
| SHL A, 7 | `03` | `80` | CY 1 |
| SHRW AX, 15 | `C000` | `0001` | CY 1 |
| SARW AX, 4 | `A28C` | `FA28` | CY 1 |
| SHLW BC, 15 | `0003` | `8000` | CY 1 |
| ROR, ROL | `01`; `80` | `80`; `01` | CY 1 |
| RORC, ROLC | `01`, 1; `80`, 0 | `80`; `00` | CY 1 |
| ROLWC AX, BC | `8000`, 1 | `0001` | CY 1 |

`k0r_register_devices`: `INC !addr16`, `ADD saddr, #byte` and `INCW !addr16` on a device's register make
exactly one read and one write, of size 1, 1 and 2; `CMP` makes only the read.

- [ ] **Step 2:** `bt.sh k0r_arithmetic k0r_register_devices`. Expected: FAIL, the first case has no body.
- [ ] **Step 3: Implement** the bodies.
- [ ] **Step 4:** the same command. Expected: both PASS.
- [ ] **Step 5: Commit** `78K0R: arithmetic, logic and shifts`

---

### Task 4: Bits, branches, calls and skips

**Files:** Modify `k0r.cpp`, `k0r_insn.inc`, `tests/k0r_case.h`, `tests/tests_k0r.cpp`.

**Interfaces:** Produces `bit_cases()`, `flow_cases()`; the skip run in `run_case`.

- [ ] **Step 1: Write the failing tests.**

`k0r_bits` runs `bit_cases()`: `MOV1` both ways, `AND1`, `OR1`, `XOR1` (all four of CY and bit), `SET1`,
`CLR1`, `NOT1`, for saddr, sfr, A, `[HL]` and `!addr16`, all eight bits. `71 7A FA` (`EI`) sets only IE, 4
clocks; `71 7B FA` (`DI`) clears it, 4 clocks; `71 09 FA` with CY 1 leaves PSW as it was, 4 clocks.

`k0r_flow` runs `flow_cases()`:

| Code | At `0x02000` with | Goes to | Clocks |
|---|---|---|---|
| `DC FE`, `DD FE`, `DE FE`, `DF FE` | condition true; false | `0x02000`; `0x02002` | 4; 2 |
| `61 C3 10`, `61 D3 10` | Z, CY = 00, 01, 10 | taken: `0x02013` | 4; 2 |
| `EF 80` | | `0x01F82` | 3 |
| `EE 00 80` | | `0xFA003`: `0x02003 - 0x8000` wraps in 20 bits | 3 |
| `ED 34 12`, `EC 56 34 02` | | `0x01234`, `0x23456` | 3 |
| `61 CB` | CS 2, AX `0x3456` | `0x23456` | 3 |
| `FD 34 12` | SP `0xFE00` | `0x01234`; (SP) = `03 20 00 00`, SP - 4 | 3 |
| `FC`, `FE`, `61 CA` to `61 FA` | | as their branches; the return address as above | 3 |
| `61 84`, `61 F7` | word at `0x00080`, at `0x000BE` | that word | 5 |
| `D7` | (SP) = `56 34 02 FF` | `0x23456`; PSW kept, SP + 4 | 6 |
| `31 52 20 10`, `31 54 20 10`, `31 50 20 10` | saddr `0xFFE20` bit 5 | `BT`, `BF`, `BTCLR`; it clears the bit only when taken | 5; 3 |
| `31 D3 10` | HL in the mirror | taken; not | 7; 6 |
| `31 F0 FA 10` (`BTCLR PSW.7`) | IE 1 | taken, IE cleared | 5 |

The jump of `EE 00 80` itself succeeds; the next instruction would stop with `execution outside the flash`.

`k0r_skips`: `61 C8 D8 E8 F8 E3 F3`, each with its condition true and false: 1 clock, then 1 more for the
skipped instruction. **Every** case of every list is now also skipped (`run_case`).

`k0r_every_opcode_has_a_case`: the opcodes of all four lists against the table; the texts of rows without a
case are printed. Expected left over, tested in task 5: `BRK`, `RETI`, `RETB`, `HALT`, `STOP`.

- [ ] **Step 2:** `bt.sh k0r_bits k0r_flow k0r_skips k0r_every_opcode_has_a_case`. Expected: FAIL.
- [ ] **Step 3: Implement.** A skip decodes the next instruction, prefix included, for its length only; if there
  is no such instruction the run stops as if it were executed.
- [ ] **Step 4:** the same command and task 2's and 3's tests. Expected: all PASS.
- [ ] **Step 5: Commit** `78K0R: bits, branches, calls and skips`

---

### Task 5: Interrupts, HALT and the budget

**Files:** Modify `k0r.cpp`, `k0r_insn.inc`, `tests/tests_k0r.cpp`.

**Interfaces:** Consumes `K0rInterruptController`; the tests' controller holds a list of requests, each with a
vector, a level and a mask, and records what was accepted.

- [ ] **Step 1: Write the failing tests.**

`k0r_interrupt_entry`: vector `0x0008` at level 2, IE 1, ISP 3, PC `0x12345`, PSW `0xD6`: after entry the stack
holds `45 23 01 D6`, SP - 4, PC the vector's word, PSW `0x52` (IE 0, ISP 1), 9 clocks, accepted once. `RETI`
brings back PC, PSW and the bank, 6 clocks.

`k0r_interrupt_levels`: for level 0 to 3 and ISP 0 to 3, taken exactly when level <= ISP; the new ISP is 0, 0,
1, 2. With IE 0 never. Of two requests the lower level wins; at the same level the lower vector.

`k0r_interrupt_holds`: with a request waiting, one more instruction runs first after each of `EI`,
`MOV PSW, #byte`, `MOV PSW, A`, `MOV1 PSW.7, CY`, `SET1 PSW.7`, `CLR1 PSW.0`,
`BTCLR PSW.0`, `POP PSW`, `RETI`, `RETB`, each `SK..` in both outcomes, and `hold_interrupts()`; and none is
taken between `11` and its instruction. After `NOP` it is taken at once.

`k0r_halt`: `61 ED` takes 3 clocks and returns `Sleep`; run again with nothing pending it returns `Sleep` with 0
clocks; with a request and IE 1 it enters the handler with the return address behind `HALT`; with IE 0 it goes on
behind `HALT`; with the request masked it sleeps on.

`k0r_brk_and_ff`: `61 CC` pushes PC + 2 and PSW, goes to the word at `0x0007E`, clears IE, keeps ISP, 5 clocks;
`RETB` returns. `FF` returns `Requested`, 0 clocks, PC on it, `reset_requested()`; `reset()` clears it. That it
was an `FF` in flash no update holds is for stage 3's board to say.

`k0r_same_in_slices`: a loop of 200 rounds that calls, skips, multiplies and pushes, with a request made at the
500th instruction whose handler counts: run with budgets 1, 7, 64 and 1,000,000. All end with the same
registers, RAM, instruction and cycle counts, and the same address on the handler's stack.

- [ ] **Step 2:** `bt.sh` with the six. Expected: FAIL.
- [ ] **Step 3: Implement.** `k0r_every_opcode_has_a_case` counts these five as tested here and expects no other
  row left over.
- [ ] **Step 4:** the six and the whole suite without firmware. Expected: all PASS.
- [ ] **Step 5: Commit** `78K0R: interrupts, HALT and slices`

---

### Task 6: The real image, two second opinions, and the documents

**Files:** Modify `tests/tests_k0r.cpp`, `docs/STANDINS.md`, `docs/hardware/ernie.md`. Create
`docs/hardware/k0r.md`.

**Interfaces:** Consumes `syscon_flash_image`, `decrypt_syscon_update`, `PupImages::syscon_updates`.

- [ ] **Step 1: Write the test** `k0r_real_start` (needs `VITAEMU_FW_365` and `VITAEMU_KEYS`; skips without). The
  3.65 image, no device on the bus. Written down beforehand: 3 instructions, then `unmapped access` for a write
  of `0xFFFA0` at PC `0x1061F`, SP `0xFE1C`. The report's text is checked to hold the two addresses and no other
  number.
- [ ] **Step 2:** `bt.sh k0r_real_start`. Expected: PASS.
- [ ] **Step 3: Random instructions against GDB's simulator, by hand** (`$S/k0r-check`). Both cores get the same
  random registers, PSW and RAM, and one random instruction of the table (flow, `HALT`, `STOP`, `SEL` and `FF`
  included where the simulator has them), one million times, about a minute. Compared: registers, PSW, PC, RAM.
  GDB's flags are not all right: it uses the AC rule of `ADD` for every byte operation, and lacks the rule about
  A for `CMPS` and `MOVS`. So for AC of all but `ADD`, and CY of those two, the harness works the flag out itself
  from the operands, by the manual's sentence. AC after word operations is not
  compared, and `ADDW SP` and `SUBW SP` must leave PSW alone (GDB changes it). Any other difference is
  looked up in the manual; it is a bug here or a finding for `k0r.md`.
- [ ] **Step 4: In step with the trial on the real firmware, by hand.** A small library around `K0rCpu` is loaded by
  the trial's Python. Its registers come from the trial's chip model, its interrupts at the trial's
  instruction. After every instruction all registers, PSW, SP and PC are compared, from reset over the
  power-on to the end of both handshakes and the sealed reads. The image stays in memory; a difference is
  reported as an address and the name of the register. First correct the trial's length of `61 x0`. Expected: no
  difference in 1.9 million instructions.
- [ ] **Step 5:** Every bug these two find gets a failing case in `tests_k0r.cpp` first, then the fix.
- [ ] **Step 6: Documents.** `k0r.md`: the rules of this plan with their sources, what stops the run, and what
  steps 3 and 4 gave, with counts. `ernie.md`: the chip's processor in one paragraph, linked. STANDINS row 85
  (84 comes with stage 3's flash library):

  | 85 | The syscon's instruction times are the manual's. Left out: wait states of the flash, and the one-clock wait after a register is written and then used as an address (manual 7.2.5). Entering an interrupt takes 9 clocks. AC is cleared where the manual leaves it undefined | The chip's own times | `src/cpu/rl78/`; `docs/hardware/k0r.md`. A loader's time-out in stage 5 would show it | The device's manual, or a measurement |

- [ ] **Step 7:** Debug and Release build; `full.sh`; the suite without firmware. Expected: all PASS.
- [ ] **Step 8: Commit** `78K0R: checked against the real firmware and GDB's simulator`

Then the final review of the branch, in the session, against the Review Focus. The merge is the user's word.
