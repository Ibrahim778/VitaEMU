# Ernie (syscon)

Source: the henkaku wiki pages "Ernie" and "Ernie Secure", supplied by the user on
2026-12-21, condensed. Captured packets on those pages come from real consoles and are
not reproduced; only their shape is. Key and passphrase values are built into
second_loader and Ernie's firmware and are not recorded here.

Ernie is the system controller: power, buttons, non-volatile storage, the resume
pointer across suspend. It talks to the SoC over SPI plus a few GPIO lines.

Hardware: NEC 78K0R/Kx3 (uPD79F0109, 121 pins) on fat consoles, devkits and PS TV;
Renesas RL78/G13 (R5F1ZCRK, 384 KiB code flash at 0, 8 KiB data flash at `0xF1000`,
1 KiB erase blocks) on slim consoles. A 78K0R/Kx3-L variant with 2 KiB blocks is known
only from update packages. The firmware detects its board from the hardware info.

The 78K0R is a processor of 16 bits with 8-bit registers in four banks, 256 KiB of flash and
12 KiB of RAM. [k0r.md](k0r.md) has its rules; `src/cpu/rl78` runs it, checked on the real
firmware. The chip's devices are not modelled yet, so the firmware stops at the first
register it writes, `0xFFFA0`, after three instructions.

## The update package and the flash

An update holds the syscon's firmware for each board as an SPKG of type 8 (sceutils calls
them `pervasive8`). Inside, seen in all four of 3.65 and named by the wiki's "Syscon
Update" page, is a run of packets: type (1 byte), offset of the data (1), size of the data
(2, **high byte first**), then little-endian fields.

| Type | Contents | Length |
|---|---|---|
| `0x01` | `+4` firmware version, `+8` hardware info | `0x10` |
| `0x02` | `+4` 0, `+8` firmware type: 1, which the wiki gives as 78K0R/Kx3 | `0x10` |
| `0x10` | `+4` block number, `+8` data size again (`0x400`), data at `+0x10` | `0x410` |
| `0x20` | `+4` SHA-1 | `0x18`, the end |

They come in this order. Only the blocks' data is encrypted: AES-128-CBC in one chain over
all blocks in the order of the file ([key-material.md](../boot/key-material.md)). The
SHA-1 is of the same bytes decrypted. `src/firmware/syscon_update.h` reads it.

The flash of a 78K0R board is 256 KiB. On `0x00416000`, the board VitaEMU emulates:

| Flash | Contents |
|---|---|
| `0x00000`-`0x00FFF`, `0x0C000`-`0x2EFFF`, `0x3B800`-`0x3BBFF` | from the update. The vectors are at 0, the hardware info and the version at `0xF00` |
| `0x01000`-`0x0BFFF` | the resident updater. No update holds it: left erased |
| `0x2F000`-`0x3B7FF`, `0x3BC00`-`0x3BFFF` | not in the update: left erased |
| `0x3C000`-`0x3FFFF` | non-volatile storage. Not in the update either |

Erased is `0xFF` ([STANDINS](../STANDINS.md), 83).

## Packets

Request: 2-byte command, length byte, payload, checksum. Response: 2-byte status,
length, a flags byte, payload, checksum, and one more byte of unknown meaning. The
checksum is the bitwise NOT of the sum of every byte before it, command and length
included.

A request is often sent again, and responses with flags `0x80` and an empty payload
come back before the real answer: the SoC polls (command 0) until the answer is ready.

## Commands seen during boot, in order

| Command | Name | Request | Response |
|---|---|---|---|
| 0x0001 | get Ernie version | | 4 bytes, e.g. `0x0100060D` |
| 0x0005 | get hardware info | | 4 bytes (see `../boot/kbl-param.md`) |
| 0x0002 | get timestamp | | 12 ASCII digits, the firmware build date |
| 0x0080 | unknown | `12 00` on 3.60 | none |
| 0x0010 | get wakeup factor | | 2 bytes: `14 FF` cold boot, `80 FF` resume |
| 0x00A0 | handshake, keyset 11 | 0x28 bytes | 0x28 bytes; two rounds (steps 0-3) |
| 0x088E | control voltage | `01 22` | none |
| 0x1082 | NVS read | offset (2), length (1) | the bytes. Boot reads 0x480 ×8 and, on a cold boot, 0x4A0 ×1 |
| 0x1100 | get downloader version | | 4 bytes |
| 0x00D0 | handshake, keyset 15 | 0x28 bytes | 0x28 bytes; three rounds (steps 0-5). Cold boot only |
| 0x00D2 | SNVS read/write | 0x10 encrypted bytes | 0x30 encrypted bytes; used twice at boot |
| 0x0090 | read scratchpad | offset (2), length (1) | the bytes. Boot reads 0x0C ×4 |
| 0x0800 | unknown (USB state) | | 2 bytes, e.g. `40 00` |
| 0x0100 | get controls info | | 4 bytes |
| 0x0003 | get sleep factor | | 4 bytes |
| 0x0006 | get hardware info 2 | | empty on a fat console |
| 0x088E | control voltage | `02 29` | none; the last command before the kernel starts |

The kernel's own driver then repeats 1, 2 and 0x80 and goes on with 4 and 0x103.
Other commands: 0x0091 writes the scratchpad; 0x00C0 is sent on second_loader's
failure path; 0x0888 is sent in manufacturing mode to bring up the game-card SD.

## Scratchpad (0x100 bytes, kept across suspend)

| Offset | Size | Contents |
|---|---|---|
| 0x00 | 8 | unknown |
| 0x08 | 4 | power-on time |
| 0x0C | 4 | physical address of the resume context (retail) |
| 0x10 | 5 | current tick, microseconds since year 1 divided by 2^19 |
| 0x18 | 5 | secure tick (retail) |
| 0x1D | 5 | network tick |
| 0x22 | 5 | tool secure tick (devkit) |
| 0x27 | 5 | aux tick |
| 0x2C | 5 | debug network tick |
| 0xE0 | 0x20 | CP DIP switches, on a devkit with a CP |

## NVS

Storage in Ernie's data flash, read in 0x20-byte sectors. 0xB60 bytes are reachable
from the SoC on 3.60.

| Offset | Size | Contents |
|---|---|---|
| 0x000 | 0x400 | SNVS (below) |
| 0x400 | 0x80 | QAF token |
| 0x480 | 1 | QAF token flag: 1 not set, 0 set |
| 0x481 | 1 | extra UART flag |
| 0x483 | 1 | safe mode flags; `0xFF` normal |
| 0x484 | 1 | factory diagnostic result |
| 0x486 | 1 | memory card emulation flag |
| 0x487 | 1 | unknown, read by second_loader |
| 0x4A0 | 1 | update mode; `0xFF` none |
| 0x4A4 | 4 | system language |
| 0x4C4 | 1 | unknown, 0 by default |
| 0x4E0 | 0x20 | KibanID, a 22-character serial |
| 0x500 | 1 | wlan/bt flag |
| 0x520 | 0x80 | activation area; first 0x20: magic `act\n`, issue number, end date, start date, 16-byte CMAC |
| 0x5A0 | 0x100 | QAF token RSA signature (1.80 and later) |
| 0x760 | 0x400 | reserved for test and tool consoles |

Unlisted ranges are unused and read `0xFF`.

## Secure packets

Commands 0xA0 and 0xD0 carry a 0x28-byte packet: byte 0 `0x30`, byte 1 the step,
byte 2 zero, byte 3 the keyset, a 4-byte word, then 0x20 bytes of data, encrypted with
AES-128-ECB under a per-step key from step 2 on.

Handshake (keyset 15 for 0xD0, 11 for 0xA0):

| Step | Direction | Content |
|---|---|---|
| 0 | to Ernie | header `30 00 00 KS`, zeros |
| 1 | from Ernie | header `30 01 00 KS`, an 8-byte Ernie challenge |
| 2 | to Ernie | header `30 02 00 KS 01 00 00 00`; encrypted with the step 2 key: 8 random bytes (the Cmep challenge), the Ernie challenge, a 16-byte passphrase |
| 3 | from Ernie | header `30 03 00 KS`; under the step 3 key: the Ernie challenge, the Cmep challenge, 16 zero bytes |
| (0xD0 only) | | session key = AES-128-ECB of that 16-byte challenge pair under a master key; stored in Cmep slot 0x511 |
| 4 | to Ernie | header `30 04 00 KS`; a second passphrase under the session key |
| 5 | from Ernie | header `30 05 00 KS`; the same passphrase under the session key |

After 0xD0, slot 0x512 is set to a random 32-bit counter. Command 0xA0 stops after
step 3 and registers nothing; it brackets the decryption of ConsoleId and OpenPSID.

Command 0xD2 packets are AES-128-ECB under the session key: a 4-byte command, the
4-byte counter (plus one per packet), 6 zero bytes, optional data, and a 2-byte
checksum, which is the negated sum of the bytes before it. The two boot requests have
command bytes `00 00 20 00` (management data) and `20 00 20 00` (version sector); the
reply repeats the header and counter and carries 0x20 bytes of sector data.

Keysets: 0 enter SD boot mode; 1 unlock T2; 4, 6 and 12 jig; 11 hello (second_loader);
14 SNVS and jig, unlock T8; 15 boot and syscon-update handshake.

## SNVS

Sectors of 0x20 bytes, AES-XTS encrypted with Cmep slots 0x502 (tweak), 0x503 (key)
and 0x504 (CMAC key). second_loader derives those by AES-256-CBC encryption of a seed
under slot 0x216. Consoles whose minimum firmware is below 0.996 use fixed keys.

| Sector | Count | Contents |
|---|---|---|
| 0 | 1 | management data: magic, version, status (bit 0 manufacturing mode, bit 1 SD mode), flags (bit 0 clear: SNVS initialised; bit 1 clear: QAF initialised), 16-byte CMAC |
| 1 | 1 | versions: SLB2 bank 0, SLB2 bank 1, os0 bank 0, os0 bank 1 |
| 2 | 1 | processor versions: system software, syscon, unknown, CP |
| 3 | 2 | flags |
| 5 | 1 | SHA-256 of the active SLB2 |
| 6 | 1 | SHA-256 of the inactive SLB2 |
| 7 | 3 | unknown |
| 0xA | 1 | battery hardware and firmware info |
| 0xB | 0xA | unknown, filled with `0xDEADBEEF` |
| 0x15 | 1 | QA flag version: 0x10 bytes and a 16-byte AES-256-CMAC; `0xFF` and unencrypted when not flagged |
| 0x16 | 0xA | unknown, `0xFF` |

At boot second_loader reads sector 0 into slot 0x50B (8 bytes), then sector 1: the
two versions selected from the master block must equal the loader's own version
unless they are `0xDEADBEEF` or bit 1 of byte 4 of the management data is set. They
are then written to slots 0x50E and 0x518.

## Config storage

A second store, written by sending scripts and visible only through its effect on the
hardware info (IDU and show modes). A script is a run of blocks, each a length byte, a
flag byte and data, ending with a SHA-1 over the blocks before it.

## Version examples

Devkit on 3.60-3.68 reports syscon version 1.0.3.6; on 1.69, 0.9.2.4. second_loader
needs at least `0x80300`.
