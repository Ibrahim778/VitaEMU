# ARM boot loader hardware inventory (SKBL entry to 0xA9), from the psp2 reconstruction

Root `P` = `refs\psp2`. `KBL` = `P\sys\internal\kernel\src\kernel_boot_loader`, `SM` = `P\sys\internal\kernel\src\sysmem`, `K` = `P\sys\internal\kernel\src`, `LOWIO` = `P\sys\internal\driver\src\lowio`, `SEC` = `P\sys\internal\secure`.

Everything is "the source says"; nothing was run. "Read" means I read the code at the cited lines; "inferred" is marked.

Three findings change the milestone's assumptions:
- **The boot banner is not printed on a retail-style parameter block.** 0x82 and 0x83 still appear, but no debug port is enabled (details under sequence A).
- **secure_kernel is started by the secure boot loader, between 0x88 and 0x89**, by polling the mailbox. Nothing touches the Cmep before 0x83 or between 0xA1 and 0xA9.
- **All four cores are required.** Every barrier waits for four arrivals, so boot cannot reach 0x85 with core 0 alone.

## 1. Entry state (read)

- **What sits at address 0.** second_loader relocates any ELF segment with `p_paddr < 0x8000` to `0x1F000000 +` (`P\security\second_loader\loader.c:444-448`). SKBL's first loaded segment is the vector page at 0 (`P\tools\mkkbl.py:7-12`, `KBL\skbl\skbl.ld`). So there are four loads, not the three listed in `second-loader.md`.
- **The alias.** That `0x1F000000` appears at ARM address 0 is only a source comment (`KBL\skbl\compat_sram.S:2-3`); no register for it was found.
- **First instruction.** Eight `ldr pc` vectors; reset goes to `reset` at `0x40020000` (`KBL\skbl\reset.S:36-52`, `74`). The page also holds default DIP switch words at +0x80 (`reset.S:67-69`).
- **Mode.** Secure Supervisor, ARM state, MMU off (the code assumes this, `reset.S:170`).
- **`reset` in order** (`reset.S:75-336`):
  - `cpsid if`, `clrex`, SCTLR = 0.
  - I-cache, branch predictor, TLB invalidates; D-cache invalidate by set/way (4 ways, 256 sets).
  - PL310 control = 0; TTBCR = 0.
  - ACTLR = 0x149; Diagnostic register by MIDR; SCTLR.A clear.
  - Per-core stacks for SVC, UND, ABT, IRQ, SYS and Monitor (`setMonitorStack`, `KBL\skbl\monitor.S`).
  - SCR |= 4; Power Control |= 1; CPACR = 0xF00000; NSACR = 0x10C00.
  - FPEXC.EN, FPSCR = 0, NEON clears of q0-q15; PLEUAR = 1 if NSACR bit 16 reads set.
  - Cores 1-3 execute one `wfene`. Core 0 sets up the SCU, copies the boot save area, then `sev`.
  - CPSR.A clear, `blx boot`.

## 2. Sequence A: SKBL

### Entry to 0x83 (core 0 only, MMU off; `KBL\skbl\boot.c:431-629`)

1. `LedModuleStart`: GPIO clock gate on, GPIO0 direction and enable for bits 16-23 (`SM\led.c:142-150`). Then GPO 0x81 (`boot.c:441`); each GPO write is clear `+0x0C` then set `+0x08` (`led.c:32-39`).
2. Clear .bss; read Pervasive misc `+0x00` and `+0x04` (`boot.c:444-445`).
3. Copy the KBL Param from physical 0x100 and set its magic (`446-448`). Apply DIP switch defaults and reconfiguration, which is memory only (`451-528`).
4. If switch 0xC5, 0xC4 or 0xFD is set: `SerialInit`, then GPO 0x82 (`532-537`).
   - SKBL's build programs UART 1, and UART 0 if switch 0xC4 is set: reset pulse, gate, clock generator, port registers, then a wait for TX idle (`SM\serial.c:263-276`, `301-329`).
   - A port is enabled for output only with switch 0xC5 (UART 1) or 0xC4 (UART 0) (`serial.c:265-274`).
   - `boot_flags[1] == 0xFF` clears 0xC4 (`boot.c:456-458`). With the release-mode example words in `kbl-param.md` (0xFD set, 0xC5 clear), UART 1 is programmed and 0x82 shows, but no character is sent. Inferred from those example words.
5. Banner prints, always compiled in (`538-550`). Each character waits for status 0x100, writes `+0x70`, then waits for 0x200 (`serial.c:59-63`, `74-78`, `110-124`).
6. Chip revision switch (`575-598`); ASLR seed and session ID prints; `SetHardwareDependent`. GPO 0x83 (`629`).

### 0x83 to the jump into NSKBL

7. Core 0, 0x83 to 0x84 (`boot.c:630-679`):
   - `PervasiveInit` (`LOWIO\pervasive.c:93-143`): reads hardware info and the two DSI PLL config words, writes the GPU clock.
   - Timer gate and reset release; LPDDR2 main `ioConfig[0..1]`.
   - `CompatRamPowerOn`, `SonyRegbusPowerOn` (`LOWIO\pervasive_clock.c:516-539`; bus-idle polls at `pervasive.c:737-765`).
   - SonyRegbus access mode; boot-device gate and reset.
   - Development-kit branches: debug bus, debug device, ARM debugger, second LPDDR2 with status polls (`369-428`), GRAB development mode.
   - Pervasive, TAS and Pervasive2 access modes; long timer 5 started.
   - KBL Param copied to `0x40200100` (`679`).
8. All cores (`683-956`), with barriers between steps:
   - CSSELR, TEECR = 1, TEEHBR = 8, JOSCR = 1, VBAR, TPIDR registers (`699-706`). GPO 0x85 (`715`).
   - Core 0 builds L1 and L2 tables in secure DRAM `0x40100000+`, maps the interconnect windows (`MapRegisters`, `150-177`) and runs `SsxInit` (`183-203`, called at `851`).
   - Each core: TTBR0 and TTBR1 (base | 0x4A), TTBCR = 2, DACR, CONTEXTIDR = 0xF0.
   - Core 0 copies the vector page twice to `0x40000000` with the monitor vectors and the magic at +0xA0.
   - Core 0: PL310 disable, setup, invalidate-all, enable (`912-924`).
   - Each core: D-cache invalidate, `CpuSctlrInit` (MMU, caches, Z, RR, AFE on; `SM\cpu_spinlock.S:120-137`), `CpuActlrInit` (`:144-156`), VBAR, MVBAR (`931-932`).
   - GPO 0x86, 0x87, then `sceKblMain`.
9. `sceKblMain` (`KBL\skbl\kbl_main.c:238-298`): sysroot, `SysmemStart`, per-core boot stacks. Then on the boot stack (`130-236`): GPO 0x88, module manager, exception manager.
10. Interrupt manager, SKBL build (`K\intrmgr\tzs\intrmgr.c:484-541`): GIC distributor and CPU interface configured, FIQ and IRQ unmasked. `initDmacSecure` (`K\intrmgr\tzs\dmacmgr_tzs.c:45-60`): DMAC 0-5 reset, gate, release; DMAC5 keyring Non-secure access words.
11. `KblArchive` (`KBL\skbl\archive_tzs.c`):
    - Unpacks the TrustZone SceSysmem into Compat SRAM `0x1C000000` and loads it.
    - Then SceExcpmgr, SceKernelIntrMgr, SceKernelBusError, SceSblSmsched, SceDriverTzs.
    - **SceSblSmsched's start runs the Cmep handshake** (section 7).
    - SceDriverTzs maps Pervasive, GRAB and EMC, writes GRAB Non-secure port config, and registers monitor calls (`SEC\driver_tzs\pervasive_tzs.c:64-72`, `grab.c:284+`, `emc_tzs.c:156-190`).
12. Core line-up in the scratchpad (`kbl_main.c:152-177`):
    - Core 0 maps `0x1F000000` at VA `0x10000000` (data) and `0x10100000` (code), clears 0x8000 bytes and copies 0xE0 bytes of Thumb code.
    - All cores run it. It uses `ldrex`/`strex`, `wfe`/`sev`; core 0 writes LPDDR0 firewall region 3 (`KBL\skbl\compat_sram.S`).
    - The scratchpad is then cleared again and unmapped. This overwrites the reset vector page and the KBL Param at `0x1F000100`.
13. Core 0 unpacks NSKBL (ARZL at `0x50000004`) to `0x51000000` and flushes L1 and L2 (`223-230`). GPO 0x89. Each core runs `jumpToNonSecure(0x51000000)`: Monitor mode, SCR.NS = 1, `rfe` to Non-secure SVC with IRQs masked (`monitor.S:107-115`).

## 3. Sequence B: NSKBL, 0xA1 to 0xA9

1. `KBL\nskbl\reset.S:46-160`: the same reset without SCU, ACTLR, NSACR, VFP or PL310 writes. Cores 1-3 `wfene`; core 0 `sev`.
2. Core 0 (`KBL\skbl\boot.c:1004-1096`, built with `BOOT_NSKBL`):
   - GPIO gate and GPIO0; GPO 0xA1.
   - SMC with r12 = 0x103, unmap the boot loader (`nskbl\reset.S:214-218`; handler `K\intrmgr\tzs\intrmgr.c:57-70`).
   - Clear .bss; read Pervasive misc `+0x00`, `+0x04`; copy the KBL Param from `0x40200100`.
   - NSKBL's `SerialInit` only sets enable flags and programs no UART register (`SM\serial.c:277-283`, `291-292`). GPO 0xA2 under the same switch condition.
   - Prints; GPO 0xA3; `PervasiveInit`; GPO 0xA4.
3. All cores (`1132-1364`): the same CP14 and CP15 writes, GPO 0xA5, tables at `0x40200000+`, CONTEXTIDR = 0xF7, `CpuSctlrInit` only (no ACTLR, no PL310, no MVBAR), VBAR, GPO 0xA6, 0xA7.
4. `sceKblMain` (`KBL\nskbl\kbl_main.c`, function at file lines 237-291): sysroot, PMCR writes (`SM\dipsw.c:23-29`), `SysmemStart`, boot stacks. GPO 0xA8 (`:153`).
5. Module manager, exception manager, then `sceKernelIntrMgrStart` (`K\intrmgr\intrmgr.c:992-1052`):
   - Non-secure GIC view: CPU interface control 0 then 1; distributor control 0 then 1; type read; clear-enable all.
   - Core 0 allocates the shared block and issues SMC 0x101 with its physical address and size (`K\intrmgr\intrmgr_asm.S:182-186`).
   - `cpsie i` (`intrmgr_asm.S:188-191`).
6. `sceSblAuthMgrStart` allocates memory only (`K\authmgr\authmgr.c:515-545`). The smsched proxy start creates a heap and registers SGI 4 with no SMC (`P\sys\internal\driver\src\smsc_proxy\smsc_proxy.c:355-395`).
7. GPO 0xA9 (`kbl_main.c:164`), then `KblArchive`.

## 4. MMIO tables

### Before 0x83

| Base | Name | Offsets | Needs back |
|---|---|---|---|
| `0x1A002000` | PL310 | `+0x100` = 0 (every core) | nothing |
| `0x1A000000` | SCU | `+0x00`, `+0x0C` = ~0, `+0x50` \|= 0xF, `+0x54` \|= 0xFFF, `+0x30` \|= 1, `+0x00` \|= 0x61 (`reset.S:259-279`) | storage |
| `0xE3102000` | Pervasive gate | `+0x100` GPIO: read, OR 1, read back | storage |
| `0xE20A0000` | GPIO0 | `+0x00` \|= 0xFF0000, `+0x10` = 0xFF0000, `+0x0C`, `+0x08` | `+0x00` read; `+0x10` is not in `cmep-io.md` |
| `0xE3100000` | Pervasive misc | `+0x00`, `+0x04` read | low 17 bits of `+0x00` in {0x40, 0x42, 0x110-0x115} (others only print or assert in debug); `+0x04` bit 1 = L2 defective |
| `0x00000100`, `0x00000080` | scratchpad | KBL Param and default switches read | second_loader's contents |
| `0xE3101000` / `0xE3102000` | reset / gate | `+0x120 + 4n` UART n: reset set, gate set, reset clear (conditional) | storage, read back |
| `0xE3105000` | UART clock generator | `+4n` = 0x1001A (conditional) | nothing |
| `0xE2030000 + n*0x10000` | UART n | `+0x04`, `+0x20`, `+0x10`, `+0x30`, `+0x60`, `+0x40`, `+0x50`, `+0x64`, `+0x70` | `+0x28` must show **0x200** (idle) and 0x100 (ready); `cmep-io.md`'s model returns only 0x100 |

### 0x83 to 0xA9 (S = secure 0x83-0x89, N = Non-secure 0xA1-0xA9)

| Base | Name | Phase | Offsets | Needs back |
|---|---|---|---|---|
| `0xE3100000` | Pervasive misc | S, N | `+0x300..0x308` read (both); S: `+0x3C` = 0, `+0x40` = 0, `+0x5C` and `+0x60` = 1, `+0xC0`, `+0x2F0`, `+0x2F8`, `+0xB0` = 0x1F3DA, `+0xB4` = 0xFF, `+0x228` (revision 0x3x only) | `+0x5C`/`+0x60` bit 0 self-clears; `+0xC0` bit 3 (then bit 4) sets, clears on write-one |
| `0xE3101000` / `0xE3102000` | reset / gate | S | timer `+0x170`, compatRam `+0x28`, sonyRegbus `+0x24`, bootDevice `+0x158`, dmac0-5 `+0x50..0x64`; read `+0x154` (debug bus); devkit: `+0x154`, `+0x174`, `+0x48`, `+0x04`, `+0x164`, `+0x68` | storage with read-back; `+0x154` reset word nonzero on retail skips the debug-bus firewall |
| `0xE3103000` | base clocks | S, N | `+0x10` = 0x30003; read PLL config in the blocks at `+0x100`, `+0x180`; S: `+0xC4` = 0, `+0xC0` = 0; devkit `dramSubClock` | none |
| `0xE3110000` | Pervasive2 | S | `+0xFC0` = 0x7FFFF | none |
| `0xE6000000` | LPDDR2 main | S | `ioConfig[0..1]` | none (devkit: `0xE5880000` polls status 0x11 and 0x44) |
| `0xE8000000` | SonyRegbus | S | `accessMode[4]` = 10 | none |
| `0xE8301000` | GRAB Non-secure | S | port config words (SceDriverTzs); `+0x210` on devkit | none |
| `0xE20B6000` | long timer 5 | S | control, count = 0, compare = ~0, control = 0x2F34500D | free-running count; later the kernel's time base (`SM\sysroot.c:2931`) |
| `0xE20BE000` | word timer 7 | S | pointer kept, IRQ 0x87 enabled; no register written | none before 0xA9 (inferred) |
| `0xEC070078 + n*0x100000`, n = 0..4 | interconnect `networkControl` | S | = 0 | none |
| `0xEC060400` | LPDDR0 firewall | S | region 2 `+0x80`, `+0x88` (read back); region 3 `+0xA0`, `+0xA8` as 64-bit `ldrd`/`strd` | storage |
| `0x1A002000` | PL310 | S | `+0x000` read, `+0x730`, `+0x100`, `+0xF60`, `+0x104`, `+0xF80`, `+0x108`, `+0x10C`, `+0x77C` = 0xFFFF, later clean-and-invalidate by way | `+0x000` low 6 bits pick the values (>= 6, >= 7); `+0x730` and `+0x77C` bit 0 must read 0 (`SM\l2cc_maintenance.S:44-71`, `107-117`, `158-166`) |
| `0x1A000100` | GIC CPU interface | S, N | S: `+0x00` = 0 then 9, `+0x04` = 0xF8, `+0x08` = 2, `+0x1C` = 3; `+0x0C`/`+0x10` on a FIQ; `+0x04` around monitor calls. N: `+0x00` = 0 then 1 | banked Secure and Non-secure views |
| `0x1A001000` | GIC distributor | S, N | `+0x000`, `+0x004` read, `+0x180..` = ~0; S: `+0x080..` groups, `+0x400..` SGI priorities, `+0x800..` targets, `+0x100..` set-enable for 0x87 and 200 | `(type & 31) + 1` <= 8; security extensions |
| `0xE04E0000` | DMAC5 keyring | S | `+0x400` = 0x200000FF, `+0x404` = 0xFFFFFFFF | none |
| `0x1C000000` | Compat SRAM, 2 MiB | S | RAM; ARZL decode target, wiped | readable RAM |
| `0x1F000000` | scratchpad | S | cleared; code executed from it | RAM, executable |
| `0xE0000000` | Cmep mailbox | S | `+0x00`, `+0x10` | see section 7 |
| `0xE0010000` | Cmep controller | S | `+0x00` = 1 then 0, polled until 0; `+0x04` polled for bit 31 | as stated |
| `0xE8200000` | EMC (CDRAM controller) | S | mapped only | none |
| `0xE20A0000`, `0xE3102100` | GPIO0, GPIO gate | N | as before | storage |
| `0xE2030000+` | UART | N | `+0x28`, `+0x70` only if a port is enabled | 0x100 and 0x200 |

## 5. CPU features (read)

- **Instruction sets:** ARM entry and exception stubs; Thumb-2 for C and most assembly (`blx`, `.thumb` in `cpu_spinlock.S`, `l2cc_maintenance.S`, `compat_sram.S`). NEON (`vdup`, `vorr`), `vmsr fpexc/fpscr`, `rfe`, `cps`, `ldrex`/`strex`, `ldrd`/`strd` on MMIO, `wfe`/`sev`, `smc`.
- **MMU:** off until about 0x85-0x86 in each loader, then on with short descriptors. TTBCR.N = 2 with TTBR0 and TTBR1; sections, small and large pages; AFE = 1, TRE = 0; DACR; CONTEXTIDR. VA-to-PA uses ATS1Cxx and PAR (`SM\mmu.c:145-150`).
- **Caches:** set/way operations (DCISW, DCCSW, DCCISW), ICIALLU(IS), BPIALL(IS), TLBIALL(IS), by-address operations. PL310 fully programmed by SKBL only.
- **TrustZone:**
  - SCR bit 2 (FIQ to Monitor) set at reset. `reset.S:215` labels it "FW"; that comment is wrong.
  - SCR.NS toggled in the monitor (`K\intrmgr\tzs\intrmgr_entry.S:85-88`, `186-188`, `232-234`).
  - MVBAR written once (`boot.c:932`).
  - NSACR = 0x10C00 is cp10, cp11 and bit 16 (PLE). The comment says NS_SMP, which is not set.
  - Monitor calls before 0xA9: 0x103 and 0x101 only.
  - One permanent world switch per core at 0x89.
  - Banked SCTLR, TTBRs, VBAR, DACR, CONTEXTIDR.
- **Implementation-defined registers:**
  - ACTLR = 0x149 (FW, write-full-line-of-zeros, SMP, alloc-in-one-way). `reset.S:131` labels the bits differently.
  - Diagnostic register `c15, c0, 1`, read-modify-write chosen by MIDR variant and revision.
  - Power Control `c15, c0, 0` |= 1.
  - PLEUAR `c11, c1, 0`.
  - CP14 TEECR, TEEHBR, JOSCR (`cp15.h:156-164`).
  - PMCR (C, then E).
  - No CBAR read: `0x1A000000` is a constant.
- **Timers:** no ARM private, global or watchdog timer. Only SoC long timer 5 is started.

## 6. Multi-core

- All four cores leave reset together: inferred. second_loader holds them with `0x1000F` at `0xE3101000` and no per-core release was found.
- Cores 1-3 run the whole path in both loaders: reset code, `boot()`, `sceKblMain`, their own GIC CPU interface, and the world switch.
- **Barrier** (`SM\corelock.c:14-55`):
  - Lock: core 0 sets `turn = 0` and proceeds. The others `wfe` until `turn` equals their number, then take the spinlock.
  - Unlock: set `turn` to the next core, decrement `coresLeft`, unlock, `sev`.
  - The first finisher waits for `coresLeft <= 0`, then resets `{lock = 1, coresLeft = 4, turn = 4}` and `sev`. The others wait for `coresLeft == 4`.
- **Why it is interleaving-sensitive (inferred):** core 0 enters the next barrier immediately and decrements again, so a core that has not yet observed the 4 never leaves. The woken cores must run before core 0 gets far.
- There are about ten barriers per loader, plus sysroot corelocks, plus the scratchpad line-up with exclusives.
- The single `wfene` at reset is not a loop.

## 7. Cmep (read: `SEC\sbl_smsched\sms_sk_proxy.c:94-176`, `342-346`; `smsched.c:1485-1640`)

Nothing before 0x83 and nothing between 0xA1 and 0xA9. All of it is between 0x88 and 0x89, in SceSblSmsched's start, polled with FIQs unmasked:

1. Poll `0xE0000000` for bit 0x100; state bits 0x600 mean "waiting for the kernel" (second_loader's 0x700).
2. `0xE0010000` = 1, then 0; poll until it reads 0; poll `+0x04` for bit 31.
3. `0xE0000010` = `secure_kernel.enp` address | 1 (from KBL Param +0x80). Poll `+0x00` for exactly 1 (2 = rejected); write it back.
4. Wait for 0x101, acknowledge. Write the command-area physical address (`& ~3`) to `+0x10`, then write 1 and poll `+0x10` until 0. Wait for 0x102, acknowledge.
5. If `prog_rvk` has a size: command `0x80A01`, wait for the reply.
6. Command `0x80901` (debug area, 0x80 bytes), reply.
7. GIC interrupt 200 (Cry2Arm0) enabled, monitor calls 0x12D-0x13C registered, then command `0x1001`, with no reply awaited.

Shared memory: a 0x100-byte command area, a 0x80-byte debug area and 64 request areas, all uncached heap in secure DRAM. Also the `.enp` and revocation list second_loader left.

No secure module is loaded before 0xA9. `kprx_auth_sm` goes on the first `sceSblAuthMgrOpen` (`authmgr.c:548-566`), during the kernel load.

## 8. Storage

Not before 0xA9. The first use is `KblArchive` → `sceSdStandaloneInit` (`KBL\nskbl\archive_ns.c:224`), on SDIF0 at `0xE0B00000`. It mounts os0: and reads `psp2bootconfig.skprx` and `os0:sm/*.self`.

## 9. Interrupts

- **Secure:** GIC configured, FIQ and IRQ unmasked, sources 0x87 and 200 enabled. No `sceKernelUsleep` call lies on the boot path; its call sites are monitor-call handlers. Interrupt 200 fires only if the Cmep posts to `+0x00` after step 7.
- **Non-secure:** GIC enabled, IRQs unmasked, every source cleared.
- "Nothing is actually taken before 0xA9" is inferred, not proven. The device waits are all polls.

## 10. Syscon

None from the ARM side in this span. No syscon, SPI or I2C access exists in either loader's own files. SceDriverTzs only registers a power-mode monitor call.

## Unknown or unreliable

- **Mailbox `+0x10` write semantics.** Step 4 writes an address and then 1. That works only if ARM writes OR into the word, or the Cmep takes the address between the two writes. The project's model replaces the word. This decides whether secure_kernel sees the address.
- **MIDR and PL310 cache ID values** are not in the source; they select the errata and prefetch paths.
- **The address-0 alias of `0x1F000000`** and the per-core reset release mechanism.
- **Hardware touched by the loaded TrustZone SceSysmem, SceExcpmgr and SceKernelBusError starts** was not traced. Neither was `SysmemStart` or `SetupCore0` beyond a grep for register bases.
- **How the monitor vector page moves** from SKBL's static table (`monitor.S`) to the exception manager's patched slots: MVBAR is written once and the hand-over was not traced.
- **Whether registering SGI 4 in NSKBL enables it.**
- **LPDDR2, timer-control, SonyRegbus and GRAB field offsets** were taken by name, not computed.
- **Stale comments.** `reset.S:12` and `boot.c:11-12` say parts are "not written yet" though the files exist. The SCR, NSACR and ACTLR comments in `reset.S` are wrong, as noted in section 5.
- **Switch 225 (L2 cache off)** does not gate the PL310 enable in this source.
- **Line numbers.** Cited ranges for `archive_tzs.c`, `compat_sram.S`, `monitor.S` and the body of `nskbl\kbl_main.c`'s `sceKblMain` are approximate or by file only.
