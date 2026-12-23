Read-only survey; nothing modified, built or run. Path aliases:
- `SK/` = `refs\psp2\security\secure_kernel\`
- `FL/`, `SL/` = sibling `first_loader\`, `second_loader\`
- `MP/` = `refs\mepulator\`

**Secrets disclosure.** My first hex-run grep missed `u`-suffixed bytes, so I read the IV array at `SK/handler.c:23-26` in full by mistake. A later `-o` grep also printed fragments of `SK/suspend.c:40-46`, `SK/rsa_srvk.c:52-82` (ASN.1 OIDs by appearance) and `MP/tests/mepulator_tests.cpp:705-826` (published AES/SHA test vectors by appearance). No bytes from any of them are reproduced here. `FL/boot.s:137` is a 4-byte `.byte` line I also saw.

## Headline findings

1. **secure_kernel does not release the ARM cores, and second_loader does not jump to it.** second_loader releases ARM reset and sleeps (`SL/start.s:42-81`, `SL/boot.c:404`). It only records secure_kernel's DRAM address for ARM (`SL/kbl_param.c:165-166`). secure_kernel arrives through first_loader's mailbox path on a later Cmep reset.
2. **Reaching idle needs no Bigmac operation, bignum, UART or timer.** It needs the mailbox, keyring control and data, three fixed read-backs, the RNG register, and control-bus registers 0 and 2-7.
3. **mepulator's devices do not fit the 3.65 secure_kernel** (by reading, not run): Bigmac register layout, bignum handshake, mailbox acknowledge and the `0xE0010004` value all mismatch. Its `insn.in` table is the part worth porting.

## PART A — secure_kernel

### Where the source contradicts `docs\boot\secure-kernel.md`

| Doc says | Source says |
|---|---|
| `0xE005003C` is a trace-enable flag | it seeds `__stack_chk_guard` (`SK/start.s:138-143`) |
| TrustZone range to `0x402FFFFF` | `0x40000000`-`0x401FFFFF` (`SK/mem_region.c:194-199`) |
| slot 0x501 word has no bits outside 0xB | `(word & ~0xB) == 4` (`SK/dmac_rng.c:265`) |
| 0xC01/0xD01 test low 4 bits of slot 0x50C | bit 2 only (`SK/handler.c:400,410`) |
| 0xE01 revisions 0x20/0x30/0x31 | 0x20/0x30/0x32, on `0xE3100000 & 0xFFFFFF` (`SK/handler.c:419-421`) |
| SWI 2/3 are suspend flags | nested critical-section enter/leave; pending stop or suspend runs on leave (`SK/handler.c:553-575`) |
| message list | also 0x104 with state 7 on module cleanup (`SK/handler.c:146-147`) |
| 0x1001 derives a key | copies slot 0x51A's 8 words to `0xE04E0360` (`SK/handler.c:465-475`) |

### A1. Entry state

| Item | Value | Evidence |
|---|---|---|
| Format | `elf32-mep-little`, built `-mel` | `SK/secure_kernel.ld:6`, `SK/Makefile:24,30` |
| Vectors | `0x800000`-`0x8000AF` | `SK/secure_kernel.ld:13`, `SK/start.s:12-52` |
| Text, entry | `.text` at `0x8000B0`; `_start` at `0x800100` | `SK/secure_kernel.ld:16`, `SK/start.s:118` |
| Image size | padded to `0x807E00`; `.bss` follows | `SK/Makefile:84`, `SK/secure_kernel.ld:44-52` |
| Kernel stack top | `0x808FF0` | `SK/start.s:131-132` |
| Context frames | `0x807F80`, `0x808000`, `0x808080`, `0x808100`, 0x60 bytes each | `SK/intr_asm.s:58-59,96-97,114-115`, `SK/context_asm.s:18-19` |
| Module region | `0x80A000` + `0x16000`; entry and IRQ stack top `0x80B000` | `SK/mem_region.c:186-191`, `SK/handler.c:303-305`, `SK/context_asm.s:86-87` |
| Uncached alias | `0x400B0`, `0x400CE` called | `SK/start.s:230-232,246-248` |
| Icache tag RAM | `0x310000` | `SK/start.s:228` |

What `_start` does (`SK/start.s:118-155`):
- `di`, clear `.bss`, set `$sp` and `$gp`, zero `$hi`/`$lo`.
- Read `0xE005003C` into the stack canary.
- `$cfg = ($cfg & ~0x10) | 8`.
- Overwrite vector 0 with a jump to the reset-panic handler.
- Flush the icache: read `$ccfg` bits 22:16 and 26:24, set `$cfg` bit 1 then bit 10 from the uncached alias, zero the tag lines (`SK/start.s:61-73,209-235`).
- Run constructors, then `sceSblSkMain`.

What the previous stage leaves:
- **Load path.** first_loader takes the mailbox path when slot 0x501's probe status has bits 0-1 set (`FL/boot.c:463-468`). It waits for bit 0 of `0xE0000010`, then copies the image from that address (`FL/boot.c:639-654`).
- **Boot-state word.** It ORs 4 into slot 0x501 word 0 (`FL/boot.c:476-479`); this is what `SK/dmac_rng.c:265` tests.
- **Mailbox.** It writes 1 to `0xE0000000` (`FL/boot.c:671`); secure_kernel waits for that to read 0 (`SK/main.c:26`).
- **Registers.** `$3`-`$12`, `$tp`, `$gp`, `$sp`, `$sar`, `$hi`, `$lo`, `$tmp`, `$epc`, `$npc` are zero; `$lp = 0x40000`; the trampoline ends in `ret` (`FL/boot.s:99-131,138-150`).
- **So entry is at the `0x40000` alias**, and vector 0 (`jmp _start`, `SK/start.s:14`) reaches `0x800100`. This last step is my inference.
- **`$cfg`.** first_loader already cleared bit 4 and set bit 3 (`FL/boot.s:43-47`).

### A2. Init sequence to idle

1. Write `0x0002000F` to `0xE0020000` (`SK/main.c:18`, `SK/mem_region.c:32`).
2. In state 1 (`SK/main.c:20-53`):
   - Write `0xFFFFFFFF` to `0xE0000010`; spin until `0xE0000000 == 0`.
   - Write `0xFFFFFFFF` to `0xE0000040`; read `0xE0000000`; `syncm`.
   - Run `setupKeyringAccessPermissions` (`SK/mem_region.c:36-126`): protection writes, zero slot 0x516 (and 0x517/0x519 if slot 0x50C bit 8 is clear), status read-backs, lock slot 0x50E.
   - Send 0x101, whatever the status.
   - Spin until `0xE0000010` bit 0 is set. State becomes 2. Buffer is `value & ~3` and must lie in TrustZone or non-secure DRAM.
   - Write `0xFFFFFFFF` to `0xE0000010`. On failure send 0x802F, wipe the keyring, return.
3. `checkHardwareBootStateAndSocVersion` (`SK/dmac_rng.c:261-271`); failure sends 0x802F.
4. `skIntcInit` (`SK/intr_asm.s:17-35`): control-bus writes reg 3 = 0, reg 4 = `0x07777777`, reg 5 = `0x777F`, reg 6 = 0, reg 7 = 0, reg 0 = `0x600`, reg 2 = `0x100`; then `$psw |= 0x100`.
5. `$psw |= 0x10` (`SK/intr_asm.s:42-47`). State 3. Send 0x102. Save context. `ei` (`SK/main.c:61-66`).
6. **Idle:** `sleep` in a loop until state 9 (`SK/main.c:68-69`).

"Send" means: write the code to `0xE0000000`, read it back, `syncm`, spin until the low 16 bits read 0 (`SK/handler.c:55-63`, `SK/intr_asm.s:159-170`).

At idle only INT8 is enabled. It vectors to `0x800050` (`SK/start.s:45`), and the handler reads `0xE0000010` (`SK/handler.c:390`).

First requests from ARM:
- Command word: bit 0 valid, bits 15:8 id, bits 23:16 argument size. Arguments sit in the shared buffer, which must be in TrustZone DRAM (`SK/handler.c:177-186`).
- Acknowledge: `0xFFFFFFFF` to `0xE0000010` (`SK/handler.c:481`). Reply: 1 or `0x80xx` in the low 16 bits of `0xE0000000`.
- State 3 allows ids 1, 2, 3, 9, 10 (mask `0x78E`, `SK/mem_region.c:398-406`): 0x101, 0x500201, 0x100301, 0x80901, 0x80A01.
- 0xB01-0x1001 run in any state (`SK/handler.c:393-493`).
- mepulator's ARM stub sends 0x80A01, 0x80901, 0x500201 in that order (`MP/src/arm.cpp:195-202`). That order is mepulator's, not verified for 3.65.

### A3. MMIO inventory (32-bit unless noted)

| Address | R/W | Use and expected behaviour | Evidence |
|---|---|---|---|
| **Mailbox** | | | |
| `0xE0000000` | RW | Cmep to ARM. Low 16: reply code, polled to 0. High 16: `0x10000` module exit, `0x40000` debug print (both polled to 0), `0x20000`/`0x100000`/`0x200000`/`0x400000` panic. | `SK/handler.c:57-62,379-384`, `SK/uart_debug.c:12,60-66,90`, `SK/main.c:81` |
| `0xE0000010` | RW | ARM to Cmep command; raises INT8; cleared by writing `0xFFFFFFFF`. | `SK/main.c:25,37,47`, `SK/handler.c:390,481` |
| `0xE0000004/08/0C` | RW | saved on suspend, restored on resume | `SK/suspend.c:267-270,380-382` |
| `0xE0000014/18/1C` | RW | saved on suspend; `0xFFFFFFFF` written on cleanup | `SK/suspend.c:271-273`, `SK/handler.c:142-144` |
| `0xE0000040` | W | `0xFFFFFFFF` at boot | `SK/main.c:29` |
| `0xE0000044/48/4C` | W | `0xFFFFFFFF` before module entry, cleanup, resume | `SK/handler.c:139-141,293-295`, `SK/suspend.c:375-377` |
| **Reset and status** | | | |
| `0xE0010004` | R | must read `0x80000005` | `SK/dmac_rng.c:264` |
| `0xE0020000` | W | `0x0002000F` | `SK/mem_region.c:32` |
| `0xE0020004` | R | `& ~0x10` must be 0 | `SK/dmac_rng.c:263` |
| `0xE0020020` | RW | bignum done: 0 before an operation, non-zero after, value written back | `SK/rsa_srvk.c:581,647-657` |
| `0xE0070000` | W | 0 then 1 | `SK/handler.c:80-81` |
| `0xE0070008` | W | `0x020E020F` | `SK/handler.c:79` |
| `0xE0070014` | W | 6 | `SK/handler.c:422` |
| `0xE3100000` | R | SoC revision | `SK/handler.c:48` |
| `0xE3101190` | RW | write 1, write 0, poll to 0 | `SK/handler.c:68-71` |
| **Keyring control** | | | |
| `0xE0030000`-`1C` | W | 8 data words | `SK/uart_debug.c:478-485` |
| `0xE0030020` | W | slot index; commits the write | `SK/uart_debug.c:486`, `SK/handler.c:459` |
| `0xE0030024` | W | protection: mask in the high 16 bits, slot in the low 16 | `SK/mem_region.c:26` |
| `0xE0030028` | W | select slot for status | `SK/mem_region.c:110` |
| `0xE003002C` | R | 0x501 must read `0x10000007`; 0x502-0x504, 0x506-0x510, 0x513-0x515 must read `0x18000003`; 0x50E needs bit 1 set, bit 2 clear | `SK/mem_region.c:106-123`, `SK/dmac_rng.c:278-281` |
| **Keyring data** `0xE0058000 + slot*0x20` | R | 32-bit and 8-bit reads | `SK/handler.c:32` |
| slot 0x501 `0xE0062020` | R | boot state | `SK/dmac_rng.c:265` |
| slot 0x50C `0xE0062180` | R | bits 2, 3, 5, 8 tested | `SK/handler.c:400`, `SK/srvk.c:230,236`, `SK/mem_region.c:100` |
| slot 0x50E `0xE00621C0`-`DC` | R | word 0 must equal `0x03650000` | `SK/uart_debug.c:104-112`, `SK/fw/3.650.011-CEX.mk:2` |
| slot 0x513 `0xE0062260`-`63` | R8 | DRAM size | `SK/mem_region.c:210-213` |
| slot 0x51B `0xE0062360`-`63` | R8 | | `SK/aimgr.c:212-215` |
| slots 0x511, 0x512, 0x514, 0x515, 0x517, 0x519, 0x51A | R | SKSO and coredump key | `SK/handler.c:438-447,471` |
| **Bignum** | | | |
| `0xE0040108` / `0xE0040400` | W | base / modulus | `SK/rsa_srvk.c:571-572,588-593` |
| `0xE0040800` | W | `0x90000000 \| mod_words<<18 \| exp_words<<9` | `SK/rsa_srvk.c:597-599` |
| `0xE0040804` | R | bit 31 error, bit 26 ready for an exponent word (polled), bit 25 ends the feed loop, bits 23:16 result word count | `SK/rsa_srvk.c:584-641` |
| `0xE0040808` | W | exponent word, one per write | `SK/rsa_srvk.c:637` |
| `0xE0040508` | R | result | `SK/rsa_srvk.c:573,619-627` |
| **Bigmac**, channel base `0xE0050000 + ch*0x80` | | | `SK/secure_kernel.h:175-203` |
| +0x00/04/08/0C/10/14 | W | source, destination, length, function, key slot, IV pointer | `SK/dmac_rng.c:185-191` |
| +0x1C | W | 1 starts, 0 aborts | `SK/dmac_rng.c:193`, `SK/handler.c:96` |
| +0x24 | R | bit 0 busy, polled to 0 | `SK/dmac_rng.c:212-214` |
| +0x28 | W | 3 after an abort | `SK/handler.c:107-108` |
| +0x34 | W | fill value | `SK/dmac_rng.c:230` |
| +0x3C | R | random; three consecutive non-zero reads required | `SK/dmac_rng.c:82-86` |
| `0xE0050104` | W | 3 before, 0 after DRAM operations | `SK/dmac_rng.c:192,216`, `SK/self_loader.c:296,303` |
| `0xE0050200 + ch*0x80` | W | inline key | `SK/rsa_srvk.c:189` |
| `0xE04E0360`-`7C` | W | 8 words | `SK/handler.c:468-473` |

No UART, timer or GPIO register is touched. `uart_debug.c` writes its log to ARM memory (`SK/uart_debug.c:15-40`).

### A4. MeP CPU features used

| Feature | Detail | Evidence |
|---|---|---|
| Endianness | little | `SK/Makefile:24` |
| Options | `-mno-opts`, `-mm` (four units `-mtiny=4`), libgcc linked. C code should avoid the optional mul/div/bit/DSP groups; inferred from flags, not from a disassembly. | `SK/Makefile:23-24,36,78-81` |
| `$psw` | bit 0 `ei`/`di`, bit 1 cleared before `reti`, bit 4 SWI enable, bit 8 hardware interrupt enable | `SK/start.s:194-197`, `SK/intr_asm.s:32-34,44-46` |
| `$exc` | bit 4 cleared in the SWI handler | `SK/intr_asm.s:120-123` |
| `$cfg` / `$ccfg` | bits 1, 3, 4, 10 / read only | `SK/start.s:62-66,81-84,145-149,213-219` |
| Other control registers | `$epc`, `$lp`, `$sar`, `$rpb`, `$rpe`, `$rpc`, `$hi`, `$lo`, `$tmp`, `$npc` | `SK/context_asm.s:46-62,143-160`, `SK/start.s:171-176` |
| Control bus | `stcb`/`ldcb` on registers 0, 2-7. Register 0: bits 7:3 give the active channel, bits 15:12 are copied to 11:8 for nesting, `0x600` is restored, `0xF` is written on shutdown. | `SK/intr_asm.s:19-31,70-82,134-151`, `SK/intr.c:24,51` |
| Vector layout, 4 bytes each | +0 reset, +4 NMI, +8 RI, +0xC ZDIV, +0x10 BRK, +0x14 SWI, +0x18 DEBUG, +0x1C DSP, +0x20 COP, +0x30+4n INTn | `SK/start.s:14-52` |
| Handled | RI and ZDIV panic; SWI; INT1-6 and INT9-11 go to module handlers; INT8 to the kernel; the rest `reti` | `SK/exception.c:31-46`, `SK/start.s:35-52` |
| Beyond base | `repeat`, `erepeat`, `syncm`, `sleep`, `ei`/`di`, `reti` | `SK/start.s:69,96,107`, `SK/intr_asm.s:165-166` |
| Not present in these sources | `swi` (modules issue it), `halt`, `cache`, coprocessor, bit-manipulation, mul/div | grep of `SK/*.s` and inline asm |

### A5. Unknowns

- **Repeat tail semantics.** Two loops place a branch in the slot after the repeat-end instruction: `ret` at `SK/start.s:69-73` and `beqz` at `SK/intr_asm.s:166-169`. Hardware behaviour for a taken branch there decides whether the tag loop runs more than once.
- **Handoff details.** The first_loader trampoline wipes `0xFF8` words from `0x40000` and returns to `0x40000` (`FL/boot.s:128-150`). I did not resolve where the decrypted image sits relative to that wipe.
- **ARM side.** Who resets the Cmep and posts the image address is not in these trees.
- **Build variant.** The Makefile defaults to `FW=4.000.000-DEBUG` (`SK/Makefile:14`); address comments may not be 3.65's.
- **Inferred from access patterns:** write-ones-to-clear on the mailbox, and the roles of `0xE0000040`-`4C`, `0xE0020000/04`, `0xE0070000/08/14`, `0xE3101190`.
- **`0xE0050104`.** `docs\hardware\bigmac.md:17` calls it busy status; the psp2 header calls it `memMode`.
- **Control-bus names.** psp2 comments and mepulator disagree (`SK/intr_asm.s:13-14`, `MP/src/cpu.h:128-138`); only the numbers are reliable.
- **`dmac5CopyCh0`** has an odd argument order (`SK/dmac_rng.c:223`).
- **Sony bug kept:** the third mailbox word is saved over the second (`SK/suspend.c:268-270`).

## PART B — mepulator

### B1. Structure

| File | Lines | Role |
|---|---|---|
| `MP/src/cpu.cpp`, `cpu.h` | 1659, 351 | state, control bus, interrupt controller, timers, debug unit, `Step()` |
| `MP/src/insn.in` | 980 | 140 patterns: bit string, field definitions, C++ body |
| `MP/src/generate_insn.py` | 140 | emits `insn_gen.cpp` at build time, sorted by mask specificity |
| `MP/src/insn.cpp` | 136 | helpers, includes the generated file, decode |
| `MP/src/memory.cpp`, `memory.h` | 446, 103 | bank list for RAM, aliases, devices; watchpoints |
| `MP/src/f00d_machine.cpp` | 172 | builds the map and devices; `RunSteps` |
| `MP/src/main.cpp` | 160 | CLI: load image and keyring file, run or serve GDB |
| `MP/src/arm.cpp` | 202 | test thread acting as the ARM side of the mailbox |
| `MP/src/debugger.cpp`, `ida_dbg_plugin.cpp` | 873, 1468 | GDB stub; IDA plugin |

- **Decode and execute:** linear scan of the table per instruction (`MP/src/insn.cpp:124-132`), then a function pointer (`MP/src/cpu.cpp:1269-1294`). Each step also checks breakpoints, the debug unit, pending interrupts and timers.
- **Memory:** owned by the CPU (`MP/src/cpu.h:301`); bank lookup is a linear scan (`MP/src/memory.cpp:254-257`). Devices expose `Read32`/`Write32` with 8/16-bit shims (`MP/src/device.cpp:4-33`) and hold raw `Cpu*`/`Memory*` pointers.
- **Global state:** `g_cpu` (`MP/src/cpu.cpp:56`, `MP/src/log.cpp:6`).
- **Threading:** the ARM stub thread writes memory and raises IRQs without locks; only the mailbox registers have a mutex (`MP/src/main.cpp:140-144`, `MP/src/devices/armcomm.cpp:51-53`).
- **Dependencies:** vendored mbedTLS (aes, aesni, bignum, platform, sha1, sha256) and Python 3 at build time (`MP/CMakeLists.txt:8,42-47`).
- **Host shortcuts:**
  - SWI services 1-8 emulated in host code, on by default as a fallback (`MP/src/cpu.cpp:763-845`, `MP/src/cpu.h:329-330`).
  - `PrepareAppletContext` presets PSW and the interrupt controller (`MP/src/cpu.cpp:124-157`).
  - Reset picks `$cfg` and vector base from the entry PC (`MP/src/cpu.cpp:72-83`).
  - A vector is taken only if its word is non-zero (`MP/src/cpu.cpp:934,745`).
  - `sleep` returns a stop by default (`MP/src/cpu.h:325`, `MP/src/cpu.cpp:1011-1017`).
- The README is stale in places; it gives the IRQ vector as +0x80, the code uses +0x30 (`MP/src/cpu.cpp:929-932`).

### B2. Core completeness

| Group | State |
|---|---|
| Base, bit ops, mul/div/madd, saturation, clip, min/max, `ldz`, cas, `repeat`/`erepeat`, `ldc`/`stc`/`ldcb`/`stcb`, `swi`, `halt`, `sleep`, `break`, `dret` | implemented (`MP/src/insn.in`) |
| `cache`, `pref`, `syncm`, `synccp` | no-ops (`MP/src/insn.in:906-959`) |
| Coprocessor instructions | absent |
| Control registers | all 32; write masks in `MP/src/cpu.cpp:232-293` |
| RI exception | not raised; an unknown opcode stops the run (`MP/src/cpu.cpp:1269-1273`) |
| ZDIV exception | not raised; the result is zeroed (`MP/src/insn.in:717-743`) |
| Hardware interrupt | priority against the mask level, `$epc`, PSW shift, vector `base + 0x30 + 4n` (`MP/src/cpu.cpp:905-957`) |
| NMI | `$npc`, PSW bit 9, vector +4 (`MP/src/cpu.cpp:711-740`) |
| Cycles | none; one instruction is one tick (`MP/src/cpu.cpp:1295-1296`) |

Defects found by reading:
- **Active IRQ number lost.** Dispatch clears the status bit (`MP/src/cpu.cpp:939-941`), and control-bus register 0 is recomputed from status and enable (`MP/src/cpu.cpp:390-398,596-598`). `SK/intr_asm.s:134-138` would then read channel 0. This breaks INT1-6 and INT9-11 dispatch; INT8 does not read it.
- **Interrupted `repeat` does not resume.** Exception entry and `reti` cancel the host-side repeat flag (`MP/src/cpu.cpp:949,1101`), and restoring `$rpb`/`$rpc` does not re-arm it (`MP/src/cpu.cpp:250-262`). secure_kernel saves and restores those registers (`SK/context_asm.s:51-56,149-154`).
- **Taken branch in the repeat tail exits the loop** (`MP/src/insn.cpp:35-42`, `MP/src/cpu.cpp:1304-1306`); see A5.
- **`fsft`** (`MP/src/insn.in:637-641`) shifts right with the second operand as the high word. From memory of the MeP definition I expected the reverse; verify before porting.

### B3. Devices

| Device | Range | State against 3.65 secure_kernel |
|---|---|---|
| Mailbox (`armcomm`) | `0xE0000000` | Plain storage, IRQ 8 on a non-zero write to +0x10. It drops `0xFFFFFFFF` writes to +0x10 (`MP/src/devices/armcomm.cpp:33-36`), which is secure_kernel's acknowledge. No write-ones-to-clear. |
| `e001device` | `0xE0010000` | Seeds `0x80000005` at +0x00 (`MP/src/devices/e001device.cpp:13`); secure_kernel reads +0x04, so the boot-state check fails. |
| `UnknownDevice` | `0xE0020000`, `0xE0070000`, `0xE00C0000` | Storage only. +0x20 always reads 0 (`MP/src/devices/unknowndevice.cpp:20-22`), so the bignum-done wait never ends. |
| Keyring control | `0xE0030000` | Slot writes work. Protection is keyed on the +0x28 register, not the slot in the +0x24 value (`MP/src/devices/eeprom.cpp:138-142`). Status read-backs pass only through hard-coded defaults (`MP/src/devices/eeprom.cpp:103-109`). Nothing is enforced. |
| Keyring data | `0xE0058000`, 0x800 slots | Flat array, optional file load, direct writes allowed (`MP/src/devices/eeprom.cpp:45-65`). |
| Bignum (`Math`) | `0xE0040000` | Real modexp through mbedTLS. It computes on the control write, before the exponent words arrive, then overwrites the flags (`MP/src/devices/mathdev.cpp:55-59,140`). The poll at `SK/rsa_srvk.c:600-602` would hang. |
| Bigmac | `0xE0050000`, mirror `0xE04E0000` | Real AES-ECB/CBC/CTR, SHA-1/256 and HMAC through mbedTLS; no CMAC. Channels are decoded at +0x100/+0x180 (`MP/src/devices/bigmac.cpp:223,246`). A start write at `0xE005001C` lands in a scratch array and never runs (`MP/src/devices/bigmac.cpp:261-263`), while +0x24 reads 0, so operations silently do nothing. RNG is `mt19937` with a fixed seed (`MP/src/devices/bigmac.h:53`). |
| Interrupt controller mirror | `0xE3000000` | Mirrors control-bus registers (`MP/src/f00d_machine.cpp:10-30`). |
| eMMC, syscon/SPI, pervasive, GPIO, UART | — | Not modelled. `0xE3100000` and `0xE3101190` are unmapped. `0xE04E0360` hits the Bigmac mirror. |

### B4. Tests

- `MP/tests/mepulator_tests.cpp` (1557 lines): 15 functions covering instructions, control bus, interrupts/SWI/repeat, devices, GDB packets, `$cfg` remap, timers, debug unit, SWI emulation (`:244-1437`). Programs are hand-encoded.
- By grep it opens no firmware or key files.
- `MP/tests/ida_headless_test.py` and `ida_unemulated_devices_test.py` need IDA and a database (`MP/README.md:121-124`).
- Outside the tests, `MP/src/arm.cpp:92,149` and `MP/src/main.cpp:65-67` expect firmware files.

### B5. Assessment

**Recommendation: port `insn.in` into a fresh core; do not adapt `cpu.cpp`.** The 140 encodings and their bodies are the reusable, MIT-licensed part. The bodies touch only `GR`, `CRN`, `Load`/`Store`, `BRA` and seven `cpu->` calls. Everything around them needs replacing:

| Requirement | What mepulator has | Work |
|---|---|---|
| (a) Shared bus | `Memory` embedded in `Cpu`, devices hold `Cpu*`, global `g_cpu` | re-point the `Load`/`Store` macros at the bus; drop `Memory` and the devices |
| (b) Cycle reporting | instruction count only | add a per-instruction cost and return cycles consumed |
| (c) Run-a-slice | one-instruction `Step` returning a struct, with debugger checks every step | new loop with a budget, early exit on `sleep` and on IRQ line changes |
| (d) No host shortcuts | SWI emulation, non-zero-vector tests, PC-based reset, default stops, no RI/ZDIV | rewrite exception entry; raise RI and ZDIV at +8 and +0xC as secure_kernel expects |
| Correctness | the three defects in B2 | new interrupt-controller read-back and register-driven repeat |
| Speed | linear decode and bank scans; unlocked cross-thread IRQs | table by top opcode bits or a predecoded block cache; lines raised from the scheduler thread only |

Adapting would mean removing more of `cpu.cpp` than is kept: about 1,000 of its 1,659 lines are debug unit, formatting, SWI emulation and remap logic.

**MSVC portability:** the project already targets Visual Studio 2022 (`MP/README.md:98-106`, `MP/CMakeLists.txt:71-77`). A grep of `MP/src` (IDA plugin excluded) found no `__attribute__`, `__builtin` or `typeof`. POSIX headers appear only in `debugger.cpp` behind `_WIN32` (`MP/src/debugger.cpp:3-22`). `0b` literals in `insn.in:449,509,523` are standard C++14. The Python generation step can be replaced by checking in the generated table.
