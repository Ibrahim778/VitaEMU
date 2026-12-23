# second_loader (3.65) hardware inventory

Source root `R` = `...\scratchpad\refs\psp2\security`; `sl/` = `R\second_loader\`, `fl/` = `R\first_loader\`. Register structs: `refs\psp2\sys\internal\include\driver\{pervasive,gpio,spi,uart}_regs.h`, `...\secure\sbl_smsched\cmep_regs.h`, `...\driver\src\sdif\sdif_regs.h`.

**Secrets handling.** No key bytes appear below. Two slips to disclose: a narrow `-o` grep printed 6-byte row fragments from `sl/slb2.c:42-121` (the forbidden range) and `sl/handshake.c:17-42`; and reads that located tables showed bytes at `sl/keyring.c:15-37`, `sl/kbl_param.c:38`, `fl/boot.c:122-127`. Further key tables (name only): `sl/handshake.c:16,23,34`; `sl/kbl_param.c:17-40`; `sl/loader.c:68,87,157`; `sl/qaf.c:15,85,89,103`; `sl/resume.c:15`; `sl/self_auth.c:103`; `sl/snvs.c:31,46,52`; `fl/boot.c:249-265`.

## 1. Entry state

| Item | Value | Ref |
|---|---|---|
| Load / link | SRAM 0x40000, linked at alias 0x800000 | sl/second_loader.ld:2,12 |
| Entry | first_loader `ret` with `$lp`=0x40000 → vector 0 `jmp 0x40180` → `reset_entry` → `_start` 0x800290 | fl/boot.s:118-119,150; sl/start.s:11,93,132,201 |
| Vectors | slot 0 `jmp 0x40180`; all others `reti` | sl/start.s:10-17 |
| Stack / gp | `$sp`=0x81e000, `$gp`=`__sdata_start`+0x8000 | sl/start.s:202-205; .ld:47 |
| Registers on entry | r0-r12, tp, gp, sp = 0; sar/hi/lo/tmp/epc/npc/rpb/rpe/rpc = 0; `$cfg` bit 4 clear, bit 3 set; interrupts off | fl/boot.s:43-47,99-117,144-149 |

Memory map: the linker script has no MEMORY block, so this is inferred from use.

| Region | Use | Ref |
|---|---|---|
| 0x40000-0x5ffff ↔ 0x800000-0x81ffff | Cmep SRAM, both aliases used; first_loader zeroes image end..0x5c000 | fl/boot.c:927; sl/loader.c:216-226 |
| 0x81e000 (+0x200 per device) | SLB2 header cache, sharing the stack top address | sl/partition.c:16,101 |
| 0x81e800 +0x1000, canary word at 0x81f800 | SELF header scratch | sl/loader.c:347,355 |
| 0x5ff00 (16 words) | exit trampoline copy | sl/start.s:271-277 |
| 0x800100-0x81ff00 | wiped by Bigmac on exit | sl/start.s:245-250 |
| 0x310000 | I-cache tag RAM, cleared if `$ccfg` reports a cache | sl/start.s:98-129 |
| 0x1f000000-0x1f008000, 0x1f840000-0x1f860000 | secure SRAM allowed as load targets | sl/loader.c:195-206 |
| 0x40000000 + DRAM size | DRAM; 0x40000200-0x4001ffff reserved for the loader | sl/loader.c:210-212 |

What `reset_entry` and `_start` do:
- `di`; write 0x0000b000 (`sleep`) to 0x40000 (sl/start.s:94-97).
- If `$ccfg` bits 22:16 ≠ 0 and bits 26:24 are 2-4: `$cfg` |= 2, clear tag RAM, `$cfg` |= 0x400 (:98-127).
- hi = lo = 0; `__stack_chk_guard` = Bigmac RNG 0xe005003c; `$cfg` &= ~0x10, |= 8 (:206-218).
- Zero .bss with Bigmac ch0 memset (func 0xc), poll 0xe0050024 bit 0 (:219-234); run ctors; call `secondLoaderMain`.

Assumed from first_loader:
- No parameter block is passed. Boot parameters sit in keyring slot 0x501 (word 0 flags, word 7 = keyIndex<<28), written with command 0x08000501 (fl/boot.c:471-494).
- Keyring probe of 0x501 must return status &3 == 3 with bit 2 clear (sl/boot.c:627-630).
- 0xe3101000 (ARM reset) must read 0x0001000f (sl/boot.c:622).
- cmepClock 0xe3103040 = 0x10004 on the cold path (fl/boot.c:620); delay calibration reads it.
- SDIF0 gate on and reset released, sdifVoltage bit 0 set (fl/boot.c:506-515).
- eMMC engine armed: 0xe0030024 = 0x1c0f020e/f, 0xe0070008 = 0x020e020f, 0xe0070000 = 1 (fl/boot.c:457-460).
- Mailbox 0xe0000000 = 1 (fl/boot.c:671).
- Fuse slots still usable as Bigmac keys: 0x204, 0x212, 0x213, 0x214, 0x216, 0x20e/0x20f. Slots 0x601/0x602 readable.
- Slots 8, 9, 10, 0x20, 0x206-0x20d, 0x344 locked, plus the image's key policy (fl/boot.c:732-735,754,809,820,825-879,891).

## 2. Boot sequence

POST codes go to GPIO0: 0xe20a000c = 0x00ff0000, then 0xe20a0008 = code<<16, only on devkit hardware models (sl/uart_debug.c:142-149; sl/boot.c:138-151). Errors print on UART as `cat sub: err[, extra]` in hex (sl/uart_debug.c:183-203). Every fatal step jumps to `finish_boot`.

| # | Code | Step | Fatal error | Ref (sl/boot.c) |
|---|---|---|---|---|
| 1 | - | GPIO init; GPIO0 pin 7 output, set | - | 119-121 |
| 2 | - | Reset flag caches, module table; zero slot 0x516 | - | 122-124 |
| 3 | - | eMMC init, up to 60 tries. Syscon init runs inside the first CMD1 (sl/sdif_emmc.c:174-177) | sdif error, or syscon status | 127-133,742-755 |
| 4 | A | Baryon version must be > 0x000802ff ('B' log); → slot 0x508. hwInfo → slot 0x51b. 0xe3100180 = 0x10 (model ≤ 0x7f) or 0x1030 | 0x800f0037 | 156-170 |
| 5 | C | Wakeup factor (cmd 0x0010); bit 7 = warm boot | cmd error | 172-178 |
| 6 | D | SoC state check (see §3) | 0x800f0010/37/29/28/2f/33 | 180-187,618-638 |
| 7 | E | `ddrcInit(1, warm)` | 0x800f0039 / 0x800f0002 | 189-198 |
| 8 | - | Warm and 0x400000a0 == 0x9e3199b7: Bigmac copy 0x4001fd00 → 0x1f000100 (0x200). Otherwise Bigmac zero of 0x1f000100 | - | 200-213 |
| 9 | R | 0xe0070004 bit 0 must be 0 | 0x800f0029 | 216-221 |
| 10 | T | Sector buffer 0x40000500; read SMI leaf 0x80; word at +0x80 must be ≤ 0x03650000; → slot 0x50f | leaf error / 0x800f0030 | 223-236 |
| 11 | U | Ernie handshake 0x0B interleaved with IdStorage reads: PsCode → slot 0x509 and KBL param, OpenPSID → slot 0x50d and KBL param. 'K' / 'S' on leaf errors | handshake or leaf error | 238-241,476-552 |
| 12 | _ | SoC rail voltage (non-fatal); 0xe3103040 = 0x10006; 0xe3103050 = 1. Cold: async Bigmac zero of 0x40000000, 0x200000 bytes | - | 243-254 |
| 13 | V | NVS 0x480 (8 bytes, non-fatal); NVS 0x4a0 (1 byte) → KBL boot_flags[0]; wait for Bigmac | - | 256-263 |
| 14 | M | SNVS and keyring init (§5); warm resume tried if baryon > 0x01000101 | status | 265-271 |
| 15 | Q | If SNVS management flag bit 0: cmd 0x0888, then 0xe3100194 = 0 | status | 273-279,708-718 |
| 16 | W | Devkit only: dipsw from scratchpad 0xe0 (32 bytes). Dipsw → slot 0x510 | - | 281-293 |
| 17 | X | QAF seeds → slots 0x506/0x507; QAF token check (non-fatal); qaFlags → slot 0x50a | - | 295-309 |
| 18 | F, G | Stub hooks returning 0 ('O' if G fails) | - | 311-323 |
| 19 | I | Cold, or wakeup&0x7f == 0x17: load `kernel_boot_loader.self`. Otherwise Bigmac copy 0x40000000 → 0x1f000000 (0x100) | status | 325-336 |
| 20 | Y | UART init, banner; register the module-load callback | - | 338-345 |
| 21 | N | SNVS sector 1 version check; the module load runs inside this read. 'J' if module status ≠ 0 | 0x800f0026/24/37/3a; 'J' status | 347-358,641-705 |
| 22 | ^ | Cold and KBL min version < SMI version | 0x800f0030 | 360-365 |
| 23 | Z | `populateKblParam` | - | 367-368 |
| 24 | ` | ARM rail voltage (non-fatal, logged as 'L') | - | 370-373 |
| 25 | L | ARM clock sequence (7, 0, 0) | cannot fail, may hang | 375-380 |
| 26 | P | Slot 0x602 → 0xe0020100..11c; slot 0x601 → 0xe0020120..13c | - | 382-390 |
| 27 | - | Lock: 0xe0030024 = slot \| 0x1c1f0000 over 8 ranges (sl/boot.c:31-40); 0xe0020000 = 0x00030003; 0xe0020004 = 0 | - | 402,766-791 |
| 28 | @ | Success: 0xe0000000 \|= 0x604; `syncm` | - | 403-406,794-803 |

**Failure.** 0xe0000000 |= 0x608; banner and `2 b1: b004fa16` on UART; delay of (RNG & 0xffff) µs; syscon cmd 0x00C0 (power off) unless devkit LEDs are on (sl/boot.c:407-416). Exit then wipes SRAM and loops on `sleep` with ARM never released (sl/start.s:27-39,263-269).

**Success exit.** The source never resets into secure_kernel. It sets up a Bigmac zero of 0x800100-0x81ff00, copies the trampoline to 0x5ff00, and clears registers (sl/start.s:244-301). The trampoline writes 0xe005001c = 1 and polls 0xe0050024 bit 0; writes 0 to 0xe3101000 and polls until 0; writes 0x700 to 0xe0000000; then loops on `sleep` (sl/start.s:52-81). The debugger release at 0xe3101004 needs `g_isColdBoot` == 1, which a stub fixes at 0 (sl/loader.c:723-726).

## 3. MMIO inventory

Everything is polled; `di` is never undone. Width is 32-bit unless stated.

**Write V, then spin until read-back == V (no timeout):**

| Address | Header name | Values | Ref |
|---|---|---|---|
| 0xe3102100 / 0xe3101100 | gate.gpio / reset.gpio | 1 / 0 | sl/gpio.c:41-47 |
| 0xe3102120+4p / 0xe3101120+4p | gate.uart / reset.uart | 1 (spins while 0) / 0 | sl/uart_debug.c:50-56 |
| 0xe3102160, 0xe3101160, 0xe3100044, 0xe3103090 | gate/reset.lpddr2[0], lpddr2Isolation[0], dramMainClock | 0, 1, 0, 1, then gate 1, reset 0 | sl/ddrc.c:187-214 |
| 0xe3100124, 0xe3101190, 0xe31020a0, 0xe31010a0 | sdifVoltage, reset.bigmac, gate.sdif0, reset.sdif0 | \|=1; 1; 1; 0; then 0xe3101190 = 0 | sl/sdif_emmc.c:1176-1199 |
| 0xe3100194 | misc.gameCard | 0 | sl/sdif_emmc.c:1248-1250 |
| 0xe3103040, 0xe3103050 | cmepClock, busClock | 0x10006, 1 | sl/pervasive_clk.c:130-145 |
| 0xe3102000, 0xe3101000, 0xe3102180, 0xe3101184, 0xe3103000, 0xe3100030, 0xe3100050, 0xe3110c00 | ARM clock sequence, in order: gate.arm = 0; reset.arm = 0x1000f; 0xe3102180 bit 7 clear; 0xe3101184 = 0; 0xe3102180 bit 7 set; 0xe3103000 = 1; 0xe3100030 = 0; 0xe3100050 = 1; (0xe31000c0 handshake); gate.arm = 0xc00000, then 0; 0xe3103000 = 7; 0xe3110c00 = 0; gate.arm = 0x10000 (spin while 0) | | sl/pervasive_clk.c:43-127 |
| 0xe6000020-0xe60083b4 | DDRC register tables | exact read-back | sl/ddrc.c:48-156,217-225 |
| 0xe6008180 | DDRC | 1 | sl/ddrc.c:332-334 |

**Registers needing real behaviour:**

| Address | W | R/W | Expectation | Ref |
|---|---|---|---|---|
| 0xe31000c0 (busIdleStatus) | 32 | R/W | Spin until == 1; write 1; spin until ≠ 1 | sl/pervasive_clk.c:93-97 |
| 0xe3100000 (revision) | 32 | R | &0xffffff ≥ 0x42. If bit 31 set, bits 29:28 give DDR channels (0→2, 1→1, 2→4, 3→fail); otherwise 4. Values 0x30/0x32 skip 0xe0070014 | sl/boot.c:624; sl/ddrc.c:311-322; sl/sdif_emmc.c:1226 |
| 0xe3100180 | 32 | W | 0x10 or 0x1030; unnamed | sl/boot.c:167-170 |
| 0xe3104000-14, 0xe31040a4-ac (VID) | 32 | R | Step 7 ARM reads 0xe3104008; step 6 bus reads 0xe31040a4. Zero → EINVAL, logged only | sl/pervasive_clk.c:148-189 |
| 0xe3105000+4p (UART clkgen) | 32 | W | 0x1001a | sl/uart_debug.c:64 |
| 0xe0000000 (cry2Arm[0]) | 32 | R/W | Read, OR in 0x604/0x608, write; trampoline writes 0x700 | sl/boot.c:794-803; sl/start.s:255,76 |
| 0xe0010004 (crySboot) | 32 | R | (&5) == 5 and bit 3 clear | sl/boot.c:182,633 |
| 0xe0020000 / +4 | 32 | W/R | Write 0x00030003, then +4 = 0. At 'D', +4 & 0x8000001f must be 0 | sl/boot.c:181,631,780-784 |
| 0xe0020020 | 32 | R/W1C | Bignum done flag: must be 0 to start; wait spins until ≠ 0, then writes it back | sl/rsa_srvk.c:291,355-365 |
| 0xe0020100-0xe002013c | 32 | W | 16 key words | sl/boot.c:383-389 |
| 0xe0030000-1c, 0xe0030020 | 32 | W | Slot data port (latched), then slot number commits | sl/keyring.c:133-144 |
| 0xe0030024 | 32 | W | Lock/permission command: slot \| 0x1c1f0000; 0x1fef020f, 0x1fef020e | sl/boot.c:775; sl/sdif_emmc.c:1204-1205 |
| 0xe0030028 / 0xe003002c | 32 | W / R | Probe: write slot (0x501 or 0), read status. 0x501: (&3) == 3 and bit 2 clear. Slot 0: bit 1 set | sl/boot.c:627-630; sl/slb2.c:239-241,270-272 |
| 0xe0058000 + slot*0x20 | 32/8 | R | Slot read-out: 0x50f, 0x508, 0x502-0x504, 0x511, 0x512, 0x516 (word 0 must not be 1), 0x514, 0x515, 0x509, 0x50b, 0x601, 0x602 | sl/boot.c:82-94; sl/snvs.c:133-140,469-471 |
| 0xe0040108 / 0xe0040400 / 0xe0040508 | 32 | W / W / R | Bignum base, modulus, result: 64 words, reversed and byte-swapped | sl/rsa_srvk.c:280-282,298-300,325-331 |
| 0xe0040800 | 32 | W | (words<<18) \| (expWords<<9) \| 0x90000000 | sl/rsa_srvk.c:303-305 |
| 0xe0040804 | 32 | R | Bit 31 busy; bit 26 need-exponent (spins until set after the ctrl write); bit 25 error; bits 23:16 result words, must equal 64 | sl/rsa_srvk.c:294-323,335 |
| 0xe0040808 | 32 | W | Exponent word, byte-swapped | sl/rsa_srvk.c:341 |
| 0xe0050000+0x80*ch | 32 | W | +0 src, +4 dst, +8 len, +0xc func, +0x10 keyslot, +0x14 IV pointer, +0x1c trigger = 1, +0x34 fill value | sl/second_loader.h:199-217 |
| 0xe0050024 (+0x80) | 32 | R | Spin while bit 0 set; must then read exactly 0, otherwise EIO | sl/bigmac.c:38-49; sl/slb2.c:235-242 |
| 0xe005003c | 32 | R | RNG, new word per read | sl/handshake.c:239-252 |
| 0xe0050200.. | 32 | W | External key, 4-16 words (HMAC writes 16) | sl/bigmac.c:255-260; sl/self_auth.c:1387-1392 |
| 0xe0062020 | 32 | R | &7 == 0 | sl/boot.c:183,635 |
| 0xe0062160..7c | 32 | R | Read only if SNVS version ≠ 0x03650000; word 1 bit 0 overrides | sl/boot.c:681-690 |
| 0xe0070000 / 4 / 8 / 0x14 | 32 | W/R/W/W | Write 0 then 1; +4 bit 0 must read 0; +8 = 0x020e020f; +0x14 = 6 | sl/sdif_emmc.c:1202-1229; sl/boot.c:216 |
| 0x30000118 / 0x30000208 | 32 | R / W | Warm eMMC init only; unreachable, since init is always called with 0 | sl/sdif_emmc.c:1219-1223; sl/boot.c:748 |
| 0xe20a0000, 0xe0100000 (GPIO0/1) | 32 | R/W | +0 direction; +8 set; +0xc clear; +0x14/18 interrupt mode; +0x1c..2c mask; +0x34 read back after set/clear; +0x38..48 latched status, W1C. GPIO0 pin 4 status must latch when Ernie answers | sl/gpio.c:33-239 |
| 0xe0a00000 (SPI0) | 32 | R/W | +0 RX FIFO (16-bit words); +4 TX FIFO; +8 = 0; +0x10 enable 1/0; +0x20 = 0; +0x24 status (0x600 written, bit 9 W1C); +0x28 RX count must fall to 0 when drained; +0x2c TX count must be 0 after the transfer | sl/syscon.c:79-121,369-405 |
| 0xe2030000 + p*0x10000 (UART) | 32 | R/W | +0x64 = 0x101, spin until 0; +0x10 = 1; +0x20 = 3; +0x40 = 0; +0x50 = 0x77f; +0x30 = 0; +0x60 = 0; +4 = 1. TX: +0x28 bit 8 polled 3300 times (character dropped otherwise), then +0x70 | sl/uart_debug.c:58-80 |
| 0xe6008000+8i | 8 | W | Channel state command | sl/ddrc.c:228-236 |
| 0xe6008020 | 32 | R | Nibble i must equal the expected state. Cold: 2→2, then 1→1. Warm: 5→4 first | sl/ddrc.c:238-241,328-330,360 |
| 0xe6008100+8ch | 32 | W | Mode register write: val<<8 \| addr | sl/ddrc.c:245-248 |
| 0xe6008120+8ch | 32 | W/R | Write MR address; read value in bits 15:8. Needs MR5&7 = 1 with MR8 density 4 (4 channels) or 5 (2 or 4 channels), or MR5&7 = 3 with density 6 (1 channel); MR8&3 = 0 | sl/ddrc.c:264-300 |

**SDIF0 (0xe0b00000):**

| Offset | W | Use | Ref (sl/sdif_emmc.c) |
|---|---|---|---|
| 0x2f | 8 | Write 1 (also 2 or 4 on errors); spin until the bit clears | 453-461,513-517 |
| 0x34/0x36/0x38/0x3a | 16 | 0x01fb, 0x037f, 0x01fb, 0x037f | 520-523 |
| 0x2e | 8 | 0x0e | 524 |
| 0x24 | 32 | Bit 17 state stable (spin, no timeout); bit 16 card present, must be 1; bit 0 / bit 1 inhibits must clear before a command; bit 11 read-buffer ready (PIO) | 527,583-586,616-617,706-708,872 |
| 0x29 | 8 | \|= 0x0b | 587 |
| 0x2c | 16 | 0, then divider \| 1; bit 1 must set (spin in supply; 10 × 1 ms in set-clock); then \|= 4 | 588-592,641-658 |
| 0x28 | 8 | Bit 2 high speed; bit 5 8-bit bus; bits 4:3 = 10 for ADMA2 | 648-650,662-675,1318 |
| 0x04/0x06/0x08/0x0c/0x0e | 16/16/32/16/16 | Block size, count, argument, transfer mode, command | 737-766,1322-1340 |
| 0x10-0x1c | 32 | Response; R2 is rebuilt shifted left 8 | 812-829 |
| 0x20 | 32/16/8 | PIO data | 878-886 |
| 0x30/0x32 | 16 | Status, W1C. Bit 0 command complete, bit 1 transfer complete, bit 5 read ready. The loop spins with a 1 ms delay and has no timeout | 773-948 |
| 0x58 | 32 | ADMA table address | 1333 |

**Non-MMIO:**
- MeP control-bus timer 0x400-0x405 (`stcb`/`ldcb`): 0x404 bit 0 must set after start (sl/timer.c:45-60).
- `$ccfg`, `$cfg`, `syncm`, `sleep`.
- No mailbox traffic with ARM beyond 0xe0000000; `handshake.c` is the Ernie handshake.

## 4. eMMC

Sequence (sl/sdif_emmc.c:316-439). Only CMD8 is PIO; all block reads are ADMA2.

| # | Command | Arg | Cmd reg | Response / effect | Ref |
|---|---|---|---|---|---|
| 1 | Host reset, clock 0x8001, power | - | - | - | 508-596 |
| 2 | CMD0 | 0 | 0x0000 | None; clock → 400 kHz (0x4001), 1-bit | 975-992 |
| 3 | CMD1 | 0x40000080 | 0x0102 | Repeat ≤ 100 × 1 ms until OCR bit 31 | 157-191 |
| 4 | CMD2 | 0 | 0x0209 | CID | 995-1011 |
| 5 | CMD3 | 0x00010000 | 0x031a | Status & 0xfdffe008 must be 0 | 200-216,1065-1078 |
| 6 | CMD9 | 0x00010000 | 0x0909 | CSD; SPEC_VERS > 3 needed for 8-bit | 368-387,427 |
| 7 | CMD7 | 0x00010000 | 0x071a | - | 1033-1046 |
| 8 | CMD8 | 0 | 0x083a | 512 bytes PIO; block size 0x7200, count 0, mode 0x10. Bytes 212-215 = sector count; byte 196 bit 0/1 = 26/52 MHz | 242-258,397-406 |
| 9 | CMD16 | 0x200 | 0x101a | - | 408 |
| 10 | CMD6 | 0x03b90100 | 0x061b | Ends on transfer complete; clock → 48 MHz (0x0001), high-speed bit | 416-423 |
| 11 | CMD6 | 0x03b70200 | 0x061b | 8-bit bus | 428-431 |

Block reads (sl/sdif_emmc.c:279-313), sector-addressed:
- One sector: CMD17, cmd reg 0x113a, mode 0x13.
- Several: CMD23 (count, 0x171a), then CMD18 (0x123a, mode 0x33).
- Then CMD13 (0x0d1a); CMD12 on a multi-block error.
- ADMA2 table at 0x40000400 (0x100 bytes): 8-byte entries, attribute 0x21, last |= 2, ≤ 0x10000 bytes each (sl/boot.c:750; sl/sdif_emmc.c:1262-1306).
- DMA targets: 0x40000200 (bounce), 0x40000500 and 0x40001500 (IdStorage), the .bss bounce buffer in SRAM, 0x1f840000, 0x1f850000, module and SELF segment addresses.

Layout read: sector 0 (MBR), the SLB2 header at `current_bl_lba`, and IdStorage at byte 0x40000 (0x20 directory sectors; the first 0x20 u16 entries must be 0xfff5) (sl/partition.c:48-111; sl/slb2.c:14,516-542).

## 5. Syscon (Ernie)

**Transport** (sl/syscon.c:79-121,245-334,337-704):
- TX: `[cmd lo, cmd hi, len, payload (len-1 bytes), ~sum of all preceding bytes]`, padded with 0xff, pushed as 16-bit words low byte first.
- RX: `[status, x, len, result, data.., ~sum]`. Requires len > 1 and len+3 ≤ buffer size.
- result & 0x3f ≠ 0 → error 0x80250200|result. Result bit 6 → the packet is resent after 20 ms.
- Status bit 5 = result ready; status bit 6 is the banner's "R" flag and the SNVS mode bit.
- Lines: GPIO0 pin 3 output (low while the FIFO loads, high to start, low after); GPIO0 pin 4 input, interrupt mode 3, latched status polled then acknowledged.
- Delay before a command is 4 ms (4 µs for commands with tx[0] < 0x80).
- Two-phase commands: send; poll cmd 0x0000 every 10 ms until status bit 5 (no timeout); send the same packet again and take that reply (sl/syscon.c:1013-1044).

**Commands in order:**

| Cmd | Len | Payload | Reply required | Phases | Ref |
|---|---|---|---|---|---|
| 0x0001 | 1 | - | u32 baryon version (reply len 3-6); retried forever | 1 | sl/syscon.c:193,718-740 |
| 0x0005 | 1 | - | u32 hardware info | 1 | :195 |
| 0x0002 | 1 | - | 12 bytes build string | 1 | :818-836 |
| 0x0080 | 3 | 0x12 (baryon ≥ 0x01000004) or 2 | ok | 2 | :201-209 |
| 0x0010 | 1 | - | u32 wakeup factor | 1 | :871 |
| 0x00A0 | 41 | 40-byte handshake packet | 40 bytes, see below | send, poll bit 5, resend | :931-969 |
| 0x088E | 3 | rail (1 SoC, 2 ARM), VID code | ok | 2 | :1060-1092 |
| 0x1082 | 4 | offset LE16, size | `size` bytes; offsets 0x480/8, 0x4a0/1, QAF 0x400-0x47f and 0x5a0-0x69f in 0x20 pieces, legacy SNVS sector*0x20 | 2 | :779-809; sl/qaf.c:203-219,284-294 |
| 0x1100 | 1 | - | 4 bytes big-endian SNVS version | 1 | :755-776 |
| 0x00D0 | 41 | handshake packet | 40 bytes | 2 | :1119-1147 |
| 0x00D2 | 17 | 16 encrypted bytes | 48 bytes | 2 | :1150-1178 |
| 0x0888 | 2 | 1 | ok, only if SNVS flag bit 0 | 2 | :1054 |
| 0x0090 | 4 | offset LE16, size | Scratchpad: 0xe0/32 (devkit), 0x0c/4 | 2 | :877-906 |
| 0x0800, 0x0100, 0x0003 | 1 | - | u32 each, into KBL param | 1 | sl/kbl_param.c:226-236 |
| 0x0006 | 1 | - | 16 bytes; failure tolerated | 1 | :851-868 |
| 0x00B2 | 2 | 1 | UART power; needs baryon ≥ 0x90004 and NVS byte 0x481 ≠ 0xff | 2 | sl/uart_debug.c:158-180 |
| 0x00C0 | 5 | 0, ff ff ff | Power off, failure path only | 2 | :915-928 |

**Handshake packet:** `[0x30, step, status, slot, rev u32, 32 bytes]`; reply status must be 0 and slot must match (sl/handshake.c:85-194). Each slot has a 64-byte key table K (`sl/handshake.c:23` for 0x0B, `:34` for 0x0F). All crypto is AES-128-CBC, zero IV, Bigmac func 0x2189 / 0x218a with an external key.

| Step | Direction | Content |
|---|---|---|
| 0 | → | Zeros |
| 1 | ← | Payload[0..8] = syscon challenge |
| 2 | → | rev = 1; Enc(K[0..16], hostRandom8 ‖ challenge8 ‖ K[0x30..0x40]) |
| 3 | ← | Dec(K[0x10..0x20]) must begin challenge8 ‖ hostRandom8 |
| 4 | → | 0x0F only: Enc(sessionKey, magic16 ‖ zero16) |
| 5 | ← | 0x0F only: Dec(sessionKey)[0..16] == magic16 (sl/handshake.c:255-305) |

- Session key (0x0F only) = Enc(K[0x20..0x30], challenge8 ‖ hostRandom8) → slot 0x511.
- Slot 0x512 word 0 = RNG sequence seed (sl/snvs.c:199-280).
- 0x0F runs unless: (baryon < 0x00090903 or status bit 6) and (SNVS version & 0xffffff < 0x3600 or status bit 6 clear). In that case slot 0x511 is zeroed and SNVS comes raw through cmd 0x1082 (sl/snvs.c:265-275).

**SNVS read (0xD2)** (sl/snvs.c:458-545):
- Plaintext request: `[offset = sector*0x20 LE16, 0x20, 0, seq LE32, 6 zeros, ~sum16 of bytes 0..13]`, encrypted with the first 16 bytes of slot 0x511.
- Reply after decryption: `[0..1]` offset, `[4..7]` seq (must match), `[14..45]` sector, `[46..47]` = ~sum16 of bytes 0..45. Seq then increments by 1.
- Sectors: 0 (management), 1 (OS versions), 21 (QAF).
- Sector crypto: XTS-AES-128, data key slot 0x502, tweak key 0x503, tweak = sector<<1. Sector 0 also carries an AES-CMAC-128 (slot 0x504) over its first 16 bytes plus 48 zeros, stored at bytes 16..31 (sl/snvs.c:390-416,630-694).
- Slots 0x502-0x504 = Bigmac func 0x2309 (dir 1, CBC, 256-bit, keyslot 0x216) over the table at `sl/snvs.c:31`. The plaintext fallback table (`:52`) is used if slot 0x50f < 0x00996000 (sl/snvs.c:143-180).
- Slots 0x514/0x515 = the same operation with keyslot 0x214 (sl/keyring.c:186-244).

**Replies that depend on SoC–syscon shared secrets:** handshake steps 3 and 5 and every 0xD2 reply. They need only the K tables, which sit in the decrypted second_loader image, so an emulated Ernie can answer from the same image. The SNVS sector contents and NVS/scratchpad blobs are data keyed to fuse slot 0x216: they must come from a dump of the console whose fuses are emulated, or be rebuilt with matching keys.

## 6. Other units

| File | Needs | Leaves |
|---|---|---|
| kbl_param.c | DRAM size from DDRC; Bigmac RNG; AES-128-CBC with in-image keys (`sl/kbl_param.c:17-40`); syscon commands above | KBL param at 0x1f000100 (0x200); encrypted 32 bytes at 0x1f000200; copy at 0x4001fd00 (cold); slots 0x513, 0x50c, 0x51a (sl/kbl_param.c:107-223) |
| resume.c | Warm only: 0xa0 bytes at 0x4001ff00. Func 0x218a with the first 16 bytes of slot 0x515; CMAC func 0x23bb with slot 0x514 over 0x90 bytes; magic 0xacb4acb1, version 1 | Slots 0x511, 0x512, 0x517, 0x519. Failure falls back to the cold path (sl/resume.c:25-86; sl/keyring.c:77-100) |
| qaf.c | Only if NVS byte 0x480 bit 0 is clear: NVS token and signature, RSA-2048, AES-256-CBC (0x238a), CMAC, slots 0x509/0x50b, SNVS sector 21 | qaFlags. Returns 0x800f0002 when disabled; never fatal (sl/qaf.c:184-262) |
| loader.c | SLB2 file `kernel_boot_loader.self` from device 1 (eMMC). Header via bounce 0x1f840000 → 0x81e800. Segments DMA straight to `p_paddr` (+0x1f000000 if < 0x8000). Capability and range checks (sl/loader.c:187-240,319-494) | KBL in place; min version from app info +0x12 |
| loader.c (async) | Raw copies: `secure_kernel.enp` → 0x1f850000 (≤ 0x10000, fatal); `context_auth_sm.self`, `kprx_auth_sm.self`, `prog_rvk.srvk` → 0x40000500 upward, 512-aligned, limit 0x4001fd00 (errors ignored) | Addresses and sizes in KBL param (sl/loader.c:497-528; sl/kbl_param.c:165-172) |
| self_auth.c | Bigmac SHA-256 (func 0x2093), HMAC-SHA256 (0x20b3 plus 0x400/0xc00/0x800 chunk bits, 64-byte external key), AES with external key, Bigmac memcpy, Bignum RSA | No fuse slots used (sl/self_auth.c:1176-1182,1350-1395; sl/rsa_srvk.c:219-237) |
| slb2.c (IdStorage) | Leaves 0x44, 0x46/0x47: func 0x10000001 keyslot 0x204 → slot 0; CMAC func 0x33b keyslot 0x212 over 0xd8 bytes; func 0x102 keyslot 0 on the stored MAC | PsCode, OpenPSID (sl/slb2.c:148-309) |

Other Bigmac funcs: memset 0x208c (0xc in start.s), memcpy 0x2080, AES-128-ECB 0x2181/0x2182, CMAC-128 0x21bb.

## 7. Timing

No code reads a clock; every delay is the control-bus timer, ticks = µs × (MHz from 0xe3103040 nibble: 4 → 56, 6 → 111) (sl/timer.c:14-69).

| Site | Delay / limit | If time or the bit never advances |
|---|---|---|
| Timer 0x404 bit 0 | every delay | Hangs at the first delay |
| Syscon pre-command 4 ms, retry 20 ms, bit-5 poll 10 ms | no timeout | Hangs if GPIO0 pin 4 never latches or bit 5 never sets (sl/syscon.c:330,349-351,996-1003) |
| SDIF command loop | 1 ms per pass, no timeout | Hangs without status bits (sl/sdif_emmc.c:773-948) |
| CMD1 | 100 × 1 ms | 0x80320002; init retried 60 times |
| Card detect / clock stable | 1000 × 1 ms / 10 × 1 ms | 0x80320002 (sl/sdif_emmc.c:610-624,644-658) |
| DDRC state | 1 µs per poll, no timeout | Hang (sl/ddrc.c:239-240) |
| UART TX | 3300 spins | Character dropped |
| Bigmac, Bignum, pervasive read-backs | none | Hang |
| Failure path | (RNG & 0xffff) µs | - |

An instantly expiring timer breaks nothing in this code.

## 8. Unknowns and reconstruction doubts

- **Handoff wipe.** `fl/boot.s:128-131` as written zeroes 0xff8 words from 0x40000, the image just decrypted, then returns into it. 0x5c000 + 0x3fe0 = 0x5ffe0, so the start is probably 0x5c000. Flagged, not resolved.
- **Function names contradict their arguments** ("names ours"):
  - `bigmacAes256CbcEncrypt/Decrypt` use 128-bit keys (sl/bigmac.c:87-98).
  - `bigmacAes128CbcDecryptKeyslot` is dir 1 with a 256-bit key (:101-105).
  - `bigmacSetChannelIndex` toggles the external-key bit (:52-56).
  - More aliases at sl/second_loader.h:711-713.
  - `mbrTotalSectors` is the SMI firmware version.
  - `sceSysconGetBaryonTimestamp` returns the last RX status byte.
  - KBL fields are filled from differently named commands (sl/kbl_param.c:229-231).
- **Register names conflict with `pervasive_regs.h`:**
  - 0xe3103040 is written by "SetBusClock" but is `cmepClock` and calibrates delays.
  - 0xe3103050 is `busClock`, written by "EnableSysClock".
  - 0xe3101190 is `reset.bigmac`, pulsed during SDIF reset.
  - 0xe3100194 is `gameCard`.
  - Keyring +0x20/+0x24/+0x28/+0x2c are named differently in the two loaders.
- **Unnamed or reserved:** 0xe3100180, 0xe3100030, 0xe3100050, 0xe3101184, 0xe3110c00, 0xe0070000-14, 0xe0062160, 0x30000118/208. Also Bigmac func bit 0x2000, and key size 0 in func 0x10000001.
- **eMMC engine (0xe0070000, slots 0x20e/0x20f):** the source does not show whether it transforms data on the SDIF path.
- **Mailbox:** `setArmResetHold` ORs the read value; the header says writes clear the bits written.
- **Slot 0x512** is committed after writing only word 0; words 1-7 are stale data-port latches (sl/snvs.c:277-278,552-553).
- **Constant stubs** (sl/loader.c:663-726): hooks F and G, boot-flag bits, `isKernelBootLoaderDebugMode`, `clearCmepSboot`, ARM step 7, Cmep step 6, `g_isColdBoot` 0. The 4.00 DEBUG build may differ.
- **Module-load callback** is never cleared before line 354, so it reruns in every two-phase command in that window (sl/syscon.c:979-984).
- **Unexplained in the source:** the vendor-3 DDR config is valid only with 1 channel (sl/ddrc.c:295-296); `partitionStorageLseek` stores `offset`, not the computed position (sl/partition.c:240).
- **Not read:** `sl/slb2.c:317-413` (already known), SELF metadata parsing in `self_auth.c` beyond its hardware calls, and the first_loader SD path.
