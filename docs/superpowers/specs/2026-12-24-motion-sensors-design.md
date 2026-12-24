# The motion sensor chip: gyroscope, accelerometer and compass from the real firmware

Date: 2026-12-24. Status: accepted as the base of the plan `docs/superpowers/plans/2026-12-24-motion-sensors.md`. Where the code and this text differ, the code has found out better.

Marks: **[file]** measured in the user's decrypted 3.65 update by a script (addresses and counts only). **[fw]** psp2's
reconstruction does exactly this. **[2]** both sides of a link say the same. **[man]** ARMv7-M or STM32F10x manual.
**[code]** seen in VitaEMU. **[sum]** follows from several places. **[guess]** ours to confirm.

Short names in psp2: `ST/` is `NGP/barkley/src/STM32/motion/motion/` (the chip's program), `DR/` is
`sys/internal/driver/src/motion/` (the kernel's driver), `US/` is `sys/internal/usermode/src/driver_us/` (libmotion),
`UM/` is `sys/internal/kernel/src/update_mgr/`.

## Intent
A program that asks for motion gets a console that lies still, and that the user can tilt, turn and shake. The chip runs its own
firmware on our own Cortex-M3 interpreter. We model the parts around it: loader, analogue sensors, compass, wires.

Main decisions:
1. Default chip: **board type 7, image 01, version 0x1010**. Image 00 (type 6) stays possible as a setting.
2. **Own Cortex-M3 interpreter**, like the RL78 and the MeP. No Unicorn.
3. The loader is not emulated. Its effect is a short hand-over state, and four bytes at 0x08000200.
4. The chip has its own clock and scheduler. It is caught up before anybody looks at it, as the syscon is.
5. Calibration lives in the chip's flash. A new console gets neutral blocks made by us, computed from our own sensors.

## 1. The chip, its variants, the image
| Fact | |
|---|---|
| STM32F10x, Cortex-M3, 64 KiB flash at 0x08000000, RAM at 0x20000000 | [file] for the addresses, [sum] for the size |
| Uses the second clock register RCC_CFGR2, which the "value line" (F100) has | [file] |
| 24 MHz crystal, divided by 6, times 4: runs at 16 MHz | [fw] `ST/Board.cpp:224-239` |
| RAM size: not visible in the image. We take 20 KiB and stop beyond it | [guess] |

**Flash map** [2]

| Address | Size | |
|---|---|---|
| 0x08000000 | 12 KiB | the loader; **not in the update** |
| 0x08003000 | 50176 bytes | the program |
| 0x0800F400 | 1 KiB | calibration blocks 2 and 3 (one page) |
| 0x0800F800 | 1 KiB | calibration block 1 |
| 0x0800FC00 | 1 KiB | calibration block 0 |

**File header, 16 bytes, not inverted** [file]: packed, so some fields are not aligned. Header size (u8 at 0), hardware info
(u8 at 1), data type (u8 at 2), version (u16 at 3), data size (u32 at 5, 50176), load address (u32 at 9, 0x08003000), checksum (u16 at
13), a zero (15). The checksum is the 16-bit sum of the *decoded* bytes; it matches in both files.

| | Image 00 | Image 01 |
|---|---|---|
| Version | 0x0652 | 0x1010 |
| Hardware info in the file header | 0x1A | 0x1E |
| **Target type in the package header (+0x0C)** | **6** | **7** |
| Initial stack | 0x20000400 | 0x20000400 |
| Reset vector (table index 1) | 0x0800A325 | 0x0800B7CD |
| Used bytes of the program | 0x8C84 | 0xA369 |

0x8005671 and 0x8006291, once taken for reset vectors, are table index 2 (NMI). A third image, 0x1401 (12 MHz, two other compass
chips), is not in the 3.65 update.

**Which image fits which chip** [fw]. The kernel compares the package's target type with the *high byte* of the hardware info
that the chip reports (`UM/motion_type.c`, `UM/update_peripherals.c:64`). The chip takes that byte from the loader. So type 6 takes
image 00 and type 7 image 01. libmotion turns the axes by the same byte and has separate cases for 6 and for above 6 [2].

**Which chip our consoles have** [guess]. The syscon's hardware info 0x82xxxx means a board without this chip (an ICM-20608
sensor on SPI, a magnetometer on I2C bus 1; `DR/motion_manager.c`). Our console is a PDEL-1000 with 0x00416000, so it has the chip.
Its type is not proven. The real value is in IdStorage leaf 0x103, offsets 0x80 and 0x82, of a real kit. We take type 7 because:
- it is the newest program in the update, and it can sleep (section 3), so an unused chip costs nothing;
- it needs no board-type pin: image 00 reads PC10 to choose the bit order of the link, image 01 fixes it (`ST/MotionProcessor.cpp:1441`);
- only one of the two is needed for a console. Image 00 becomes a second test of the same machine.

## 2. The hand-over from the loader
What is known: the driver holds GPIO0 port 27 **high** and pulses reset for the program, **low** for the loader (`DR/`, update entry) [fw].
After reset the driver waits 80 ms before its first frame, so the loader's own time does not matter.

| State when the program starts | Value | Shown by |
|---|---|---|
| Stack, start address | from the table at 0x08003000 | [file] |
| VTOR | 0x08003000 (the program also sets it itself) | [file] VTOR is written |
| Processor | privileged, main stack, PRIMASK 0, no interrupt enabled or pending | [guess] |
| Clocks | internal oscillator, 8 MHz; peripherals at their reset values | [guess]; the program resets RCC itself |
| RAM | zero | [guess]; the program sets up its own data |
| 0x08000200 | u16 loader version, u8 board, u8 type: **ours are 1, 0, 7** | layout [fw] `ST/MotionProcessor.h:176`, values [guess] |
| Rest of the loader's 12 KiB | not there: a read or a jump stops the run | - |

Of the loader only 0x08000200, 0x202 and 0x203 occur as addresses in the program [file], and a literal 0x08000400 whose meaning is not
known. A read of any other place there stops the run.

**Port 27 low at the end of a reset** asks for the loader. Until stage 6 this stops the run with a report.

**Updates come from the ARM over SPI1, not from the syscon over I2C** [fw] `UM/motion_write.c`: commands 0x80 start, 0x81 header,
0x82 a block of 32 bytes, 0x83 write (each 1024 bytes for types 0x00-0x0F), 0x84 end, 0x85-0x87 identity. The loader undoes the inversion
[sum]. Our installer puts the program into flash itself, as it does for the syscon. A console that finds the version it carries
does not update. So the loader protocol is only for updating *inside* the console.

## 3. The processor
**Recommendation: our own interpreter.** It is about 1000 lines for about 45 mnemonics, with an exact cycle budget and exact interrupt
points, cheap small slices, and unknown registers that stop the run as elsewhere (`Bus`, `UnmappedOffset`). Unicorn would be faster, which
is not needed (section 10). It would still need our own NVIC, SysTick and STOP, about 400 lines of glue, and care for exact budgets.

### Instructions really used [file]
Found by walking from all 59 table entries (54 used), through calls, branches and code pointers. Static counts.

| | Functions | Instructions | Bytes |
|---|---|---|---|
| Image 00 | 693 | 10738 | 26298 |
| Image 01 | 813 | 12500 | 30884 |

Image 01 decodes without a gap. Image 00 has two spots (0x0800BBE2, 0x0800BC1A) that look like data after a call that does not return.

| Group | Mnemonics |
|---|---|
| Arithmetic | ADD ADDS ADDW SUB SUBS RSB RSBS SBCS MUL MULS MLA MLS SDIV UDIV |
| Logic and shifts | AND(S) ORR(S) EORS BIC(S) MVN(S) LSLS LSRS ASRS BFI |
| Moves, extends | MOV(S) MOVW SXTB SXTH UXTB UXTH |
| Compare | CMP CMN TST TEQ |
| Load, store | LDR LDRB LDRH LDRSB LDRSH LDRD LDM STR STRB STRH STRD STM STMDB PUSH POP |
| Flow | B (with conditions) BL BLX BX CBZ CBNZ IT (up to four) |
| System | CPSID CPSIE BKPT NOP; image 01 also WFI and WFE, one each |

Most frequent in image 01: LDR 1968, MOVS 1974, BL 1273. **Not used**: TBB, TBH, MRS, MSR, SVC, LDREX, CLREX, long multiplies, DSP,
floating point. Rule: implement the families above completely with every encoding the manual gives them; every other encoding stops
the run. BKPT stops the run: the program uses it as a trap.

### Exceptions and system registers
- Entry and return: 8-word stacking, tail chaining, no late arrival (row 206), `EXC_RETURN` to handler or thread on the main stack only.
- NVIC: ISER, ICER, ICPR, IPR for lines 0-42; four priority bits; how they split into groups is taken from AIRCR.
- SysTick: 0xE000E010, 14, 18. Reload 20000 clocks. The program leaves the clock source at HCLK / 8, so that is its tick of 10 ms [fw].
- SCB: VTOR, AIRCR (priority group, system reset), SCR (deep sleep; image 01), the system handlers' priorities.
- Bit-band alias of the peripherals: used for RCC_CR (PLL on) and the CR1 of the USARTs [file]. Decode it in general for 0x42000000. The RAM
  alias is not used: it stops the run.
- Unaligned LDR/STR are allowed [man]; LDM, LDRD, PUSH must be aligned or the run stops. A fault of the program stops the run.

Interrupt lines used [man for the numbers, fw for the use]: 11 DMA1 channel 1 (ADC), 14 and 15 DMA1 channels 4 and 5 (host link), 16
and 17 DMA1 channels 6 and 7 (compass), 18 ADC, 23 EXTI 5-9 (compass ready), 31 and 32 I2C1, 37 USART1, 40 EXTI 10-15 (host select).

### Sleep and STOP
While it runs, the program never sleeps: its idle task spins and counts, to blink a light [fw] `ST/System.cpp:78`. Image 01 has STOP mode:
the driver asks for measurement type 3, the program stops the compass, the gyroscope and SysTick, and executes WFI with deep sleep.
In STOP every clock is off; only an EXTI edge wakes it, on the internal oscillator at 8 MHz. The edge is the host's chip select (PB12).
The program then sets up its clocks and link again. Image 00 has no STOP and always spins.

## 4. The peripherals
Every block below was found as an address in the image [file]. The registers of RCC, FLASH, IWDG, EXTI and the DMA channels were found as
addresses too; those of the other blocks are what psp2 uses [fw], because the program reaches them from a base. "Behaviour" is what the
program needs. Another register, or another bit, stops the run.

| Block | Registers used | Behaviour |
|---|---|---|
| RCC 0x40021000 | CR, CFGR, CIR, APB2RSTR, APB1RSTR, AHBENR, APB2ENR, APB1ENR, BDCR, CSR, CFGR2 | HSE and PLL ready at once; SWS follows SW; the system clock computed from CFGR and CFGR2; reset bits reset the block. A register of a block whose clock is off stops the run (a good check of our order) |
| FLASH 0x40022000 | ACR, KEYR, SR, CR, AR | unlock by the two keys of the manual, page erase (1 KiB), halfword program, EOP and error bits, lock. Writes to pages outside 0x0800F400-0x0800FFFF stop the run |
| PWR 0x40007000 | CR, CSR | image 01 only: STOP with the low-power regulator, wake flag |
| IWDG 0x40003000 | KR, PR, RLR | 40 kHz, prescaler 32, reload 1249: resets the chip after about 1 s. It is how the host's "reset" command works |
| GPIO A-D 0x40010800 on | CRL, CRH, IDR, ODR, BSRR, BRR | modes, pull-ups and pull-downs matter (below). E, F, G are only set to analogue: storage |
| AFIO 0x40010000 | MAPR (image 01), EXTICR1-4 | which port an EXTI line watches; MAPR 0 or the debug setting |
| EXTI 0x40010400 | IMR, RTSR, FTSR, PR | edges on lines 8, 10 and 12 |
| DMA1 0x40020000 | ISR, IFCR, channels 1-7 | circular with half and full interrupts (1); normal, byte wide (4-7). The counts can be read while running |
| DMA2 0x40020400 | IFCR and clock only | reset by the program's table; storage |
| ADC1 0x40012400 | SR, CR1, CR2, SMPR1-2, SQR1-3, DR | calibration bits clear at once; scan of 10 channels, started by TIM1 channel 3, right aligned, by DMA; temperature sensor on. ADC2: only in the shared interrupt and reset |
| TIM1 0x40012C00 | CR1, CR2, SMCR, DIER, SR, EGR, CCMR2, CCER, PSC, ARR, RCR, CCR3, BDTR | PWM on channel 3, 16 MHz / 1000 = 16 kHz. TIM8: only compared by address |
| SPI2 0x40003800 | CR1, CR2, SR, DR | slave, 8 bits, clock high when idle, second edge, software select, by DMA both ways |
| I2C1 0x40005400 | CR1, CR2, OAR1-2, DR, SR1, SR2, CCR, TRISE | master, 380 kHz, events and errors by interrupt, data by DMA or by RXNE |
| USART1 0x40013800 | SR, DR, BRR, CR1-3, GTPR | transmit only, 115200, by interrupt. Bytes are counted and **never shown or logged**: they are text of the firmware |
| TIM2-4, SPI1, I2C2, USART2-3 | addresses in tables | clock gate and reset only; a register access stops the run |

**Pins** (image 01) [fw] `ST/Board.cpp:136-300`

| Pin | Use | Our level |
|---|---|---|
| PA0, PA6, PA7, PB0, PB1, PC0, PC2, PC4, PC5 | analogue inputs | section 5 |
| PA1 | compass power, open drain, low is on | read by the compass |
| PA4 | input, high switches the text console off | pulled down by the chip; we drive nothing |
| PA9; PC11, PC12 | USART1 transmit; lights | recorded only |
| PB6, PB7; PB8 | I2C1; data ready | the compass |
| PB12; PB13-15 | host chip select, no pull; SPI2 | the ARM's SPI |
| PC6 | open drain. Image 00: "a frame is ready". Image 01: low around STOP, its output is inverted | GPIO0 port 28 [sum] |
| PC7 | image 00: second line to the host. Image 01: input, not used | - |
| PC8 | gyroscope standby, high is off | the gyroscope |
| PC10 | pulled up. Image 00: board type | nothing driven, so high |

## 5. The sensors
### Which channel is what: a correction to psp2
psp2's chip program calls the first three signals (value and reference each) "accel" and the next three "gyro". **The names are the
wrong way round.** The signals with a reference are the gyroscope. Four things show it:
1. The driver takes the first triple of a sample for its gyroscope bias filter, and the second set of that triple for its references (`DR/motion_protocol.c:415-490`, `motion_manager.c:86-90`).
2. libmotion converts the first triple with the gyroscope's calibration and the other with the accelerometer's (`US/motion.c:517-534`).
3. In normal use the first triple comes every 2 ms and the other every 10 ms. A gyroscope needs the fast rate.
4. The factory program calls the mode that measures the references "GYRO_REF_FIX", and accepts it from version 0x1010 on.

The names below are the right ones.

| Order in a scan | ADC channel | Pin | Signal |
|---|---|---|---|
| 1, 2 | 15, 0 | PC5, PA0 | gyroscope 0: value, reference |
| 3, 4 | 7, 8 | PA7, PB0 | gyroscope 1: value, reference |
| 5, 6 | 9, 10 | PB1, PC0 | gyroscope 2: value, reference |
| 7 | 12 | PC2 | accelerometer 0 |
| 8 | 14 | PC4 | accelerometer 1 |
| 9 | 6 | PA6 | accelerometer 2 |
| 10 | 16 | inside | temperature |

A scan takes 10 x 41 ADC clocks, starts 16000 times a second, and DMA hands over half a buffer (16 scans) each millisecond.

### What the program makes of it [fw]
- Gyroscope: value x 32768 / reference, averaged. 32768 is "no turn". 16 bits.
- Accelerometer: the average of the raw 12-bit values. No reference.
- Self test: the average of each *gyroscope reference* over 16 scans must lie in one range, the same for all three axes in both images: middle
  1975, width 380 counts [file]. 1975 of 4096 is 1.35 V at a supply of 2.8 V, a usual reference of analogue gyroscopes. That fits well and
  gives us the supply [likely].

### Our sensors: values we choose
| | Zero | Scale | Range |
|---|---|---|---|
| Gyroscope | 1975 counts, equal to the reference | 1.5 counts per degree/s | 1000 degree/s gives 475 to 3475 |
| Accelerometer | 2048 counts | 600 counts per g | 3 g gives 248 to 3848 |
| Temperature | 2092 counts, about 25 degrees | - | constant |

The scales are ours, not the real parts' (row 208). They cannot be wrong for a program, because the calibration (section 8)
says the same numbers. They cover the limits the SDK names, 1000 degree/s and 3 g.

**Fractions.** 1.5 counts per degree/s is coarse. Each channel carries its rounding error over to the next scan. A frame averages
32 scans, so slow turns are exact to about 0.02 degree/s, and a resting console gives constant numbers. No random noise is needed:
the driver's bias filter accepts constant values.

### Axes for type 7 [fw] `US/motion_calib.c`
Device axes: x to the right, y to the top edge, z out of the screen. `g` is the direction of gravity in these axes minus the console's own
acceleration, in g. `w` is the turn rate, right-handed. `m` is the magnetic field.

| Raw | 0 | 1 | 2 |
|---|---|---|---|
| Accelerometer | g.y | g.x | g.z |
| Gyroscope | -w.y | -w.x | -w.z |
| Compass | -m.y | -m.x | -m.z |

**A console lying on its back** (screen up) has g = (0, 0, -1): accelerometer raw 2048, 2048, 1448. libmotion then reports acceleration (0, 0, -1)
and basic orientation (0, 0, 1), which the SDK calls "screen up" [2] (`US/motion_fusion.c:239-266`). Held upright, g = (0, -1, 0). The filter's
own reference direction for "down" is the same vector. This is test 1 of stage 5.

For type 6 (image 00) the gyroscope's raw 1 is +w.x; the rest is equal.

### The compass: AK8975 on I2C1
Address 0x0C [fw] `ST/I2cRegIf.h:74`. Registers: 0x00 identity, 0x01 information, 0x02 status 1, 0x03-0x08 field x, y, z (13 bits, little endian), 0x09
status 2, 0x0A mode, 0x0C self test, 0x10-0x12 fuse values. An unknown register stops the run.

| Step | What the program does [fw] `ST/AK8975.cpp` | What our part gives |
|---|---|---|
| Start | self test off, mode 0, reads identity and information | the identity of the public data sheet |
| Fuses | fuse mode, reads 3 bytes, mode 0 | 128 each: factor 1 |
| Self test | self test on, mode 8, waits for PB8 to rise, reads the field and status 2 | x 0, y 0, z -650. It expects x and y within 100 of 0, z between -1000 and -300 |
| Measure | mode 1, waits for PB8, reads the field and status 2 | the field, 0.3 microtesla a count; status 2 is 0 |

PB8 rises 7.3 ms after a measurement starts and falls when data is read. With PA1 high the part does not acknowledge, and PB8 is low.
Image 01 tries again after an error; image 00 gives the compass up. Field: 25 microtesla to the north, 40 downwards (row 210).

## 6. The host link
**No interrupt goes to the ARM.** The driver polls: a timer every 8 ms while a program listens, and at least 2 ms between a frame and the
next [fw]. GPIO0 port 28 is only read.

| | |
|---|---|
| ARM side | SPI1 at 0xE0A10000, divider 6 (750 kHz), 59 words a frame, by programmed I/O |
| Chip side | SPI2 with DMA1 channel 4 (in) and 5 (out), 59 bytes each, prepared before the frame |
| Frame | length, entries (id, size, data), 0, sum [2] |
| Answer | always in the **next** frame |

What our two sides do in one transfer:
1. `begin()`: the chip is caught up to now. PB12 falls, EXTI 12 sees it.
2. `exchange(word)`: the byte DMA has put into DR goes out, the received byte goes to DR and DMA takes it at once.
3. `end()`: PB12 rises. The chip now runs its handler: it wants both DMA counts 0 and status "transmit empty" alone, or it calls the frame bad,
   resets SPI2 through RCC and starts again. Then it reads the frame and prepares the next.

So the words may go out in no time (our `SpiMaster` does that). The chip needs its own time only *between* frames, and the driver leaves
2 ms. A real frame takes 0.63 ms, during which the chip would still sample. That is not seen by either side (row 211).

Details that matter:
- The first answer byte is in DR before the frame starts: DMA fills DR as soon as it is on. The transmit DMA is one byte ahead.
- After 59 bytes nothing may remain: channel 5 must not have asked for a 60th byte.
- Bit order: the driver sets the least significant bit first, and image 01 the same (board type 0). Compare both sides' setting; if they differ,
  turn the bits round, as the wire would.
- In STOP the first frame is lost: SPI2 has no clock, the ARM reads 0xFF, and the edge wakes the chip. The driver knows this: if port 28 is
  still high after its stop command it waits 16 ms for the chip to fall asleep, then it sends an empty frame, or resets an older chip [fw].

**GPIO0 port 27** (output): program or loader, read at the end of reset. Which pin of the chip it reaches is not known; only the loader
reads it. **Port 28** (input): PC6 with a pull-up [sum: image 01 pulls PC6 low exactly around STOP, and the driver tests port 28 after its stop command].

## 7. The syscon's side
The syscon's firmware runs for real, and **already does its part in every run** [code]:

| Request from the ARM | Effect in the syscon | In VitaEMU today |
|---|---|---|
| 0x0887, motion power | bit 7 of register 0xA2 of the power controller, over I2C; waits 3 ms | accepted, the register is kept (`src/hw/syscon/power_chips.cpp`) |
| 0x088F, device reset, device 2 | **P6.3**: 0 holds the chip, 1 lets it go | an ordinary port bit |
| Power off, sleep | the driver holds reset, SPI off, port 27 low, power off | same |

Nothing stops today. What is missing is only that somebody listens: SPI1 has nobody attached, so by its code the driver fails its ten tries
for the device information and gives up, and programs see "not ready" [sum; not traced in a run].

**No other link is needed.** Old syscon firmware had a second serial link to the sensor. psp2 has it only before version 0x0100060B, and our
board runs 0x0100060D (`NGP/ernie/include/board.h`) [fw]. The calibration request 0x1390 of the syscon is used only for chip versions
from 0x2000 on; the comparison is in the user's real motion module [file].

**New in `ErnieBoard`:** one callback for both lines. Power on with reset held: chip off, nothing runs. Reset let go: hand-over state. Reset
held again: everything but flash is lost.

## 8. Calibration
**Who owns it.** The factory writes it into the chip's flash: block 0 gyroscope and accelerometer, block 1 the compass, block 2 a later compass
calibration by the user. The driver reads all three through the chip at each start.

**A console without any does not work.** Blocks 0 and 1 are required: if one is missing the driver goes to its error state and every motion call
fails with 0x80360006. A missing block 2 is accepted.

**What a block is** [fw]: a header of 12 bytes (format 2, reserved 2, serial 4, reserved 2, count 2) and records of 20 bytes: kind, sensor (0 accelerometer,
1 gyroscope, 2 compass), channel (0-2 axis, 4 zero, 6 scale), number form (0 is float), then reference, x, y, z.
The chip checks only that the count is sensible. There is **no signature, no MAC, no checksum**.

**The neutral blocks**, computed from the numbers of section 5 and not copied from anywhere:

| Block | Records | Content |
|---|---|---|
| 0 | 6 accelerometer points | +1 and -1 g on each raw axis: 2048 plus or minus 600 there, 2048 elsewhere |
| 0 | 6 gyroscope points | +500 and -500 degree/s on each raw axis: 32768 plus or minus 500 x 1.5 x 32768 / 1975 |
| 0 | 1 gyroscope zero | 32768 three times |
| 1 | 2 zeros, 2 scales (kind 0 and 1) | 0, and 3.0 three times (libmotion divides by 10: 0.3 microtesla a count) |
| 2 | none | erased |

Block 0 has 272 bytes, block 1 has 92.

**Is this forging? No.** The blocks describe our sensors truthfully. They hold no secret, no signature and no identity that anything checks.
The serial number is 0, which says "not from a factory". They are made at console creation by a function of ours, and they are not
presented as a dump. If the user has a dump of a real chip, it can be imported instead, but then its scales must drive our sensors: import
needs the inverse of the table. Left for later.

**Format byte.** The driver uses the gyroscope's own reference calibration (measurement type 6) only if the first format byte of block 0 is
0x20 or less, the firmware is 0x1010-0x12FF and IdStorage leaf 0x114 allows it. We write 0x21: measurement type 1, the plain way (row 213).

**What the user's programs write.** Command 5 lets the host write a block, 48 bytes a time. The chip erases a page and programs it. So flash is part of
the console and is saved (section 10).

## 9. How the user moves the console
A new part of `Controls`, in whole numbers so that a run repeats:
- **pitch** (top edge up is positive; 90 is upright), **roll** (right edge down is positive), **yaw** (turn to the left is positive), in tenths of a degree;
- **shake**: on or off.

The values are where the console *shall* be. It turns there at up to 360 degree/s, a speed it reaches in a tenth of a second. The turn
rate comes from this movement, so gyroscope, accelerometer and compass always agree. With p pitch, r roll, y yaw, and p', r', y' their rates:
- g = (sin r cos p, -sin p, -cos r cos p)
- w = (p' cos r - y' cos p sin r, r' + y' sin p, p' sin r + y' cos p cos r)

Shake adds an acceleration of 2 g along x, 4 times a second. Sine and cosine are our own polynomials from `+` and `*`, so every compiler
gives the same bits.

**Window** (`tools/vitaemu/window.cpp`). Free today: the right mouse button, the wheel, T, G, R, digits.
- Right mouse button and drag: tilt, 0.25 degree a picture point, up to 90 degrees each way. It stays where it is let go.
- Wheel: yaw, 5 degrees a step. R: back to flat, yaw 0. T: upright, and back to flat. G held: shake.

Losing the focus lets go of the shake and keeps the tilt, as it keeps the cable. The window's title shows pitch and roll while they are not 0.

**Input script** (`src/machine/input_script.cpp`), time in ms first as always:
- `tilt <pitch> <roll>` and `turn <yaw>`: degrees, may be negative.
- `shake` and `still`: start and end the shaking.

`number()` there reads only unsigned numbers: a `signed_number()` beside it is needed. Range -180 to 180, pitch -90 to 90; else an error with
the line number.

## 10. Cost, time, saving
**How much runs.** At 16 MHz, one to two clocks an instruction: about 10 million instructions a second *while a program listens*, because the idle
task spins. Interrupts: about 1000 a second from the ADC, 100 from SysTick, under 2000 from the compass and the link. While nobody listens
image 01 is in STOP: one comparison per slice. The driver stops the chip at the end of its own start.

Guess: an interpreter with a decoded copy of the flash does 100-200 million instructions a second, so a chip in use takes 5-10 % of the
machine's thread, and a chip in STOP nothing.

**Skipping the idle loop.** The idle task only counts a number up and toggles a light. Skipping it must leave the same number in RAM, or later
states differ. So: no skip at first. If the measurement of stage 5 shows more than 5 %, add a *measured loop skip*: when a pass of the
loop from the same address changes nothing but one RAM word by one, and no event is due, do n passes at once. It is exact, and a test
compares it with the slow way.

**Scheduling**, as for the syscon (`VitaMachine::run_syscon`, `kIdleSyscon`):
- The chip has its own `Scheduler`. Its time is machine time.
- `run_motion(until)` runs the syscon to `until` first, because the syscon drives reset and power, and then the chip. The callback from
  the syscon catches the chip up to the *syscon's* moment before it changes a line. So the chip is never ahead of its reset.
- It is called: before `begin()`, before `end()` returns, before a read of GPIO0 port 28, before `set_controls`, and by the main loop when the chip is
  more than 1 ms behind, on whole milliseconds.
- The pose goes on in fixed steps of one scan, 62.5 microseconds of machine time, also while the chip sleeps (then in one go at the next scan;
  after a second it is at its target). So neither host time nor the slices can change a result. A test runs the same
  second in slices of 1 ms and of 0.1 ms and compares RAM.
- Its instructions do not count in `max_instructions` (`Diagnostics::set_apart`, which must take a second processor).

**Saving.**
- Console sleep: the whole `MotionBoard` goes over to the new machine, like the syscon (`take_ernie`). The driver has switched the chip
  off before, so only flash and the pose matter.
- Power off and end of a run: the 64 KiB of flash, `motion_flash.bin` in the console folder, written only if a page changed.
- A new installation of the update: the program pages are replaced, calibration stays.

## 11. Stages
Lines are without tests.

| Stage | What | New files | Lines | Needs |
|---|---|---|---|---|
| 0 | Shared headers (below), empty bodies, `Controls::Motion`, 18 processors in `Diagnostics`, `set_apart` for two | headers, `src/core/diagnostics.*`, `src/hw/board/controls.h` | 250 | - |
| 1 | Processor | `src/cpu/cortexm/cortex_m3.{h,cpp}`, `cortex_m3_system.cpp` | 1000 | 0 |
| 2 | Peripherals and pins | `src/hw/motion/stm32_{rcc,gpio,dma,adc,spi,i2c,misc}.{h,cpp}`, `motion_board.cpp` | 1300 | 0 |
| 3 | Pose, analogue sensors, compass, neutral blocks | `src/hw/motion/{motion_pose,motion_sensors,ak8975,motion_calibration}.{h,cpp}` | 500 | 0 |
| 4 | Package, installer, console folder, window, script | `src/firmware/motion_update.{h,cpp}`, `src/firmware/installer.cpp`, `src/console/console.*`, `src/machine/input_script.*`, `tools/vitaemu/window.cpp` | 400 | 0 |
| 5 | Together: `VitaMachine`, `ErnieBoard` callback, GPIO0 27 and 28, sleep, documents | `src/machine/vita_machine.*`, `src/hw/syscon/ernie_board.*`, `src/machine/run_command.*`, `docs/hardware/motion.md`, STANDINS | 350 | 1-4 |
| 6 | Later: the loader's update protocol; image 00; import of a dump | `src/hw/motion/motion_loader.*` | 300 | 5 |

**In parallel:** stages 1, 2, 3 and 4 touch no common file after stage 0. Four people can build them at once. Stage 2 tests its blocks
by writing registers directly, without the processor. Stage 5 is one person's.

### Shared interfaces (stage 0)
```cpp
// src/hw/board/controls.h, inside Controls
struct Motion {
    std::int16_t pitch = 0, roll = 0, yaw = 0;  // tenths of a degree
    bool shake = false;
    bool operator==(const Motion&) const = default;
} motion{};
// src/cpu/cortexm/cortex_m3.h. NVIC, SysTick and SCB (0xE000E000) are inside.
class CortexM3 : public Cpu {
public:
    struct Memory { std::uint32_t base; std::span<std::uint8_t> bytes; };
    // Reads flash and RAM directly, everything else through the bus. Bit-band writes become
    // a read and a write of the word. All must outlive it.
    CortexM3(Memory flash, Memory ram, Bus& peripherals, Diagnostics& diagnostics);
    void start(std::uint32_t vector_table);            // hand-over: stack and entry from there
    RunResult run(std::uint64_t max_cycles) override;  // at least one instruction, unless asleep
    void set_irq(unsigned line, bool level) override;  // a rising level makes it pending
    void reset() override;
    std::uint32_t pc() const override;
    std::uint32_t reg(unsigned n) const; void set_reg(unsigned n, std::uint32_t value);
    void flash_changed(std::uint32_t address, std::uint32_t size);  // decoded copy is stale
    bool sleeping() const;         // WFI or WFE, nothing pending
    bool deep_sleep() const;       // and SCR asks for STOP: SysTick stands still
    void wake_event();             // an EXTI edge, for WFE
    bool reset_requested() const;  // AIRCR
    std::uint64_t cycles_to_systick() const;  // UINT64_MAX if off
    std::uint64_t instructions() const;
};
// src/hw/motion/motion_pose.h
struct Vec3 { double x = 0, y = 0, z = 0; };
class MotionPose {
public:
    void set(const Controls::Motion& target);
    void advance(Picoseconds dt);
    Vec3 gravity() const;  // g, device axes, less the console's own acceleration
    Vec3 rate() const;     // degree/s, right-handed
    Vec3 field() const;    // microtesla
};
// src/hw/motion/motion_sensors.h
struct SensorScale {       // the numbers of section 5, used by sensors and calibration alike
    double gyro_zero = 1975, gyro_per_dps = 1.5, accel_zero = 2048, accel_per_g = 600, ut_per_count = 0.3;
    unsigned temperature = 2092;
};
class MotionSensors {
public:
    explicit MotionSensors(const SensorScale& scale = {}, unsigned board_type = 7);
    void set_gyro_standby(bool standby);
    void begin_scan(const MotionPose& pose);         // once a scan
    std::uint16_t convert(unsigned adc_channel);     // std::out_of_range for one not wired
};
// src/hw/motion/ak8975.h. Not hw/soc/i2c.h's I2cDevice: a part without power does not acknowledge.
class Ak8975 {
public:
    Ak8975(Scheduler& scheduler, std::function<Vec3()> raw_field, std::function<void(bool)> ready);
    void set_power(bool on);
    bool start(std::uint8_t address_and_direction);  // true: acknowledged
    bool write(std::uint8_t byte);
    std::uint8_t read(); void stop();
};
// src/hw/motion/motion_calibration.h
Bytes neutral_inertial_block(const SensorScale& scale);  // block 0
Bytes neutral_compass_block(const SensorScale& scale);   // block 1
// src/firmware/motion_update.h
struct MotionProgram { std::uint16_t version; std::uint32_t address; Bytes code; };
MotionProgram parse_motion_program(ByteSpan decrypted);  // FormatError: header, size or sum
// The decrypted package for this board type (SpkgInfo gets the field target, header + 0x0C). None: the update has none.
std::optional<Bytes> find_motion_package(ByteSpan pup, const KeyStore& keys, unsigned board_type);
// 64 KiB: loader information, program, calibration (kept from `old` if given).
Bytes motion_flash_image(const MotionProgram& program, unsigned board_type, ByteSpan old = {});
// src/hw/motion/motion_board.h
class MotionBoard {
public:
    static constexpr std::size_t kFlashSize = 0x10000;
    MotionBoard(Bytes flash, Diagnostics& diagnostics); ~MotionBoard();  // off, reset held
    bool run_until(Picoseconds time);  // false once the run has stopped
    Picoseconds now() const;
    void set_power(bool on); void set_reset(bool held);
    void set_program_select(bool high);        // GPIO0 port 27
    bool host_line() const;                    // GPIO0 port 28
    void on_host_line(std::function<void(bool)> line);
    SpiDevice& host();                         // caught up by the caller
    void set_motion(const Controls::Motion& motion);
    ByteSpan flash() const; bool flash_written() const;
    std::uint64_t instructions() const;
};
// src/hw/syscon/ernie_board.h
void on_motion(std::function<void(bool power, bool reset_held)> lines);  // at the syscon's time
// src/machine/vita_machine.h
void attach_motion(std::unique_ptr<MotionBoard> board);  // std::logic_error without attach_ernie
std::unique_ptr<MotionBoard> take_motion();
```

With the syscon's *model* (`--syscon model`) there are no pins, so no chip: the bus stays empty as today.

### Tests
| Stage | Without firmware | With firmware (skipped if there is none) |
|---|---|---|
| 1 | hand-assembled cases for each mnemonic, flags, IT, exception entry and return, priorities, SysTick, WFI; an unknown encoding stops | the walk of both images: every instruction decodes, but for the two spots in image 00 |
| 2 | each block by register writes: DMA half and full, a slave frame of 59 bytes with the right end state, flash erase and program, I2C against a fake device, STOP and wake | - |
| 3 | flat, upright, on the side: raw counts; sum of the turn rate equals the angle; same bits after a changed step; block sizes and values | - |
| 4 | a made package; wrong sum is refused; script verbs with negative numbers and errors | both packages of the update: version, address, sum |
| 5 | reset and power order from a fake syscon | below |

Stage 5 with firmware (`tests/tests_motion.cpp`), in this order:
1. `MotionBoard` alone, frames sent by the test: device information gives version 0x1010, type 7, self test passed. Then measurement type 1, flat: gyroscope 32768,
   accelerometer 2048, 2048, 1448.
2. The same after `tilt 90 0`: 1448, 2048, 2048, and the gyroscope's sum matches 90 degrees.
3. STOP: after type 3 the chip is asleep and `host_line()` is high; an empty frame wakes it.
4. Calibration blocks 0 and 1 come back as written; a written block 2 survives a reset.
5. Two slicings of a second: equal RAM.
6. A whole boot to the home screen: the driver's state is "ready", no stop, instruction counts of a run repeated twice are equal. **The boot changes**: reference
   counts in tests that compare them must be taken again.

Check each test once by breaking the code.

## 12. Stand-ins, open questions, risks
### Proposed rows for docs/STANDINS.md
Row 96 (nothing on SPI 1) is changed: only the panel's bus and boards without the chip remain.

(As built they are rows 206 to 217.)

| # | Stand-in | Replaces | Where | Removed by |
|---|---|---|---|---|
| 203 | The motion chip is board type 7 with loader version 1 and board byte 0, and runs image 01 | What a PDEL-1000 has | `src/firmware/motion_update.cpp` | IdStorage leaf 0x103 of a real kit |
| 204 | The chip's loader is not there: the program starts at once from the hand-over state; asking for the loader stops the run | 12 KiB that are not in the update | `src/hw/motion/motion_board.cpp` | A dump of the chip |
| 205 | 20 KiB of RAM, zero after power on | The part's size and contents | same | The part's marking |
| 206 | Each instruction takes the manual's clocks without wait states; an exception takes 12 in and 12 out; no late arrival | The chip's own times | `src/cpu/cortexm/` | A measurement |
| 207 | Oscillators, PLL and ADC calibration are ready at once; a flash page erases in 20 ms and a halfword programs in 50 microseconds | Their own times | `src/hw/motion/stm32_rcc.cpp`, `stm32_misc.cpp` | A measurement |
| 208 | Gyroscope 1.5 counts per degree/s around 1975, accelerometer 600 per g around 2048, 25 degrees, no noise; a sensor in standby gives its zero | The analogue parts | `src/hw/motion/motion_sensors.h` | A calibration block and samples of a console |
| 209 | GPIO0 port 28 is the chip's PC6 with a pull-up; port 27 is seen only at the end of reset | The wiring | `src/machine/vita_machine.cpp` | A schematic, or a capture |
| 210 | Magnetic field 25 microtesla north, 40 down; compass fuses 128; self test -650; a measurement takes 7.3 ms | The place and the part | `src/hw/motion/ak8975.cpp`, `motion_pose.cpp` | - |
| 211 | A frame on SPI 1 takes no time; the chip sees both edges of the select line at the same moment | 0.63 ms at 750 kHz | `src/hw/soc/spi_master.cpp` | A timed SPI master |
| 212 | The chip's serial text is counted and dropped | A test point | `stm32_misc.cpp` | - |
| 213 | Calibration blocks made by us, serial 0, format 0x21 | The factory's | `src/hw/motion/motion_calibration.cpp` | A dump of the user's own chip |
| 214 | The console turns at up to 360 degree/s to where the user points it; shaking is 2 g at 4 Hz | A person's hands | `src/hw/motion/motion_pose.cpp` | A real sensor on the PC |

### What is proven, likely, a guess
| | |
|---|---|
| **Proven** in the user's files | load address, header, sum, vectors, instruction set, register blocks, self-test range; packages for types 6 and 7; the driver's limit 0x2000 |
| **Proven** if psp2 is right | the signals with references are the gyroscope; axes and signs for type 7; the driver needs blocks 0 and 1; updates over SPI1 with port 27 low |
| **Likely** | the loader reports the package's target type; port 28 is PC6; supply 2.8 V and reference 1.35 V |
| **Guess** | a PDEL-1000 has type 7; loader version, RAM size, state at hand-over; the compass scale 3.0 (libmotion's unit taken as microtesla) |

### Open questions
1. psp2 disagrees with itself: the factory program reads calibration from the syscon from chip version 0x1000 on, the kernel from 0x2000 on. A real type 7 may
   keep a copy in both places. The kernel decides here. Nothing to do unless a program of the update tells otherwise.
2. What does the literal 0x08000400 mean? If the program reads there, the run stops and says so.
3. Does the home screen listen all the time? Then the cost of section 10 is always there. A trace of stage 5 answers it.

### Risks
- The end state of a slave frame is checked strictly. The order of TXE, RXNE and BSY at the last byte is the first test of stage 2.
- The STM32's I2C event order is delicate, above all for the last byte. Tests read one, two and n bytes. The program answers an error by
  resetting the block, so a mistake shows as a compass that is never ready and not as a stop: report I2C errors as events.
- A ready driver makes more of the system run: expect new unknown registers after the boot. All recorded instruction counts change; one commit
  only takes them again.
- psp2 may be wrong about a pin or a state. The running program shows it: an unknown pin or register stops, and tests 1 to 4 check results.
