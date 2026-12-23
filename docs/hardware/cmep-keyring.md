# Cmep keyring (SBL keyring)

Source: the henkaku wiki page "Cmep Key Ring Base", supplied by the user on 2026-12-21,
condensed here. Entries the wiki marks uncertain keep a `?`. Check each claim against
the running loaders before treating a mismatch as an emulator bug.

The keyring holds up to 0x800 slots of 0x20 bytes. Bigmac reaches slot contents by a
path that is not on the bus. Slots 0x000 to 0x3FF can only be used through Bigmac
operations; slots 0x400 to 0x7FF can also be read as memory.

## Registers

Control interface, `0xE0030000`:

| Address | Name | Behaviour |
|---|---|---|
| `0xE0030000` | new value, 8 words | Write-only, reads zero. |
| `0xE0030020` | set value trigger | Write a slot number: the new value is stored in that slot. The slot must be enabled and have WriteByCmepAllowed. Reads zero. |
| `0xE0030024` | clear flags | Write `(mask << 16) \| slot`: clears those flag bits (of bits 16 to 31) for the slot. Reads zero. |
| `0xE0030028` | query flags request | Write a slot number. Reads zero. |
| `0xE003002C` | query flags response | Read-only: the flags of the slot last queried. |

Flags can be cleared but never set; a cleared flag stays clear until the next hardware
reset, when every slot returns to its initial flags. Which reset event that is, the
wiki leaves open.

Readout interface, `0xE0060000` to `0xE006FFFF`: slot `n` (0x400 to 0x7FF) is at
`0xE0060000 + (n - 0x400) * 0x20`. Code often computes `0xE0058000 + n * 0x20`, which
is the same address. Reading below `0xE0060000` this way lands in Bigmac's range and
raises an address-hole bus error.

## Slot flags

| Bit | Mask | Clearable | Meaning |
|---|---|---|---|
| 0 | `0x00000001` | no | slot exists |
| 1 | `0x00000002` | no | slot enabled; unusable when clear |
| 2 | `0x00000004` | no | unknown |
| 16 | `0x00010000` | yes | AES encrypt allowed (CTR, CBC, ECB; any key size) |
| 17 | `0x00020000` | yes | AES decrypt allowed |
| 18 | `0x00040000` | yes | SHA HMAC allowed (SHA-1, SHA-256) |
| 19 | `0x00080000` | yes | AES CMAC allowed |
| 20 | `0x00100000` | yes | a master slot may target memory |
| 21 | `0x00200000` | no | is a master slot |
| 22 | `0x00400000` | no | group 0: masters 0x204-0x205, slaves 0x0-0x7 |
| 23 | `0x00800000` | no | group 1: masters 0x206-0x20D, slaves 0x8-0xF |
| 24 | `0x01000000` | no | group 2: masters 0x340-0x343, slaves 0x10-0x1F |
| 25 | `0x02000000` | no | group 3: masters 0x344-0x353, slaves 0x20-0x2F |
| 26 | `0x04000000` | yes | `?` write by Bigmac allowed |
| 27 | `0x08000000` | yes | write by Cmep allowed (through the set value trigger) |
| 28 | `0x10000000` | yes | read by Cmep allowed (through the readout interface) |

Rules for Bigmac operations whose result goes to a slot or to memory:

- A master slot writes only into a slave slot that shares a group with it; never into
  a slot outside its group, and never into memory.
- A slave slot writes into a normal slot or into memory, not into a master slot.
- A normal slot (bits 21 to 25 all clear) can be written by slaves and by operations
  that use no slot key.
- Hardware quirk to reproduce: a slot with decrypt allowed but not encrypt can still
  encrypt blocks through CTR mode.

## Slots

"Per-console" says whether the value differs between consoles. "After boot" is the
flag word once the kernel is up, useful as a check on the lock sequence.

### 0x000-0x1FF: empty at reset, filled by software

| Slots | Initial flags | After boot | Per-console | Set by | Use |
|---|---|---|---|---|---|
| 0x0 | `0x04420001` | `0x04420003` | either | secure modules | general crypto slot |
| 0x1 | `0x04420001` | `0x04420001` | | | |
| 0x2-0x7 | `0x04420001` | `0x00400001` | | | |
| 0x8 | `0x049F0001` | `0x00810003` | yes | first_loader | loader-image personalisation key, from 0x206 |
| 0x9 | `0x049F0001` | `0x00800001` | yes | first_loader | the same, from 0x207 |
| 0xA-0xF | `0x049F0001` | `0x00800003` | no | first_loader | six loader-image keys, from 0x208-0x20D |
| 0x10 | `0x05020001` | `0x05020001` | | | decrypt only |
| 0x11-0x1F | `0x05020001` | `0x01000001` | | | |
| 0x20 | `0x061F0001` | `0x02000003` | no | first_loader | loader-image HMAC-SHA256 key, from 0x344 |
| 0x21-0x24 | `0x061F0001` | `0x061F0001` | | | encrypt and decrypt |
| 0x25-0x2F | `0x061F0001` | `0x02000001` | | | |
| 0x30-0x34 | `0x041F0001` | `0x041F0001` | | | |
| 0x35-0x7F | `0x041F0001` | `0x00000001` | | | |
| 0x80-0xFF | 0 | 0 | | | do not exist |
| 0x100 | `0x041F0001` | `0x041F0001` | | | |
| 0x101-0x13F | `0x00000001` | `0x00000001` | | | |
| 0x140-0x17F | `0x041F0001` | `0x00000001` | | | |
| 0x180-0x1FF | 0 | 0 | | | do not exist |

### 0x200-0x2FF: fuse slots, hold key material at reset

| Slots | Initial flags | After boot | Per-console | Use |
|---|---|---|---|---|
| 0x200-0x203 | `0x00020003` | `0x00000003` | yes | AES decrypt only |
| 0x204 | `0x006F0003` | `0x006F0003` | yes | AES-256 master for the idstorage certificate keys; KIRK commands 0x10, 0x12, 0x17, 0x19 |
| 0x205 | `0x006F0003` | `0x006F0003` | yes | |
| 0x206 | `0x00AF0003` | `0x00A00003` | yes | master for the personalisation key (slot 8) |
| 0x207 | `0x00AF0003` | `0x00A00003` | yes | master used instead of 0x206 in first_loader's debug mode (slot 9) |
| 0x208-0x20D | `0x00AF0003` | `0x00A00003` | no | six masters for the loader-image keys; the image's encryption key revision picks one |
| 0x20E-0x20F | `0xXXXX0003` | `0x00100003` | yes | eMMC crypto keys |
| 0x210-0x211 | `0x001F0003` | `0x00000003` | yes | |
| 0x212 | `0x001F0003` | `0x001F0003` | yes | AES-256-CMAC key for KIRK commands 0x12 and 0x19 |
| 0x213 | `0x001F0003` | `0x001F0003` | yes | AES-256-CBC key; second_loader derives the SMI keys from it (minimum firmware version) |
| 0x214 | `0x001F0003` | `0x00000003` | yes | AES-256-CBC key; second_loader derives slots 0x514 and 0x515 from it |
| 0x215 | `0x001F0003` | `0x00000003` | yes | |
| 0x216 | `0x001F0003` | `0x001F0003` | yes | AES-256-CBC key; second_loader derives slots 0x502-0x504 from it (hardcoded values instead when SMI minimum firmware is below 0.996) |
| 0x217 | `0x001F0003` | `0x00000003` | yes | |
| 0x218-0x2FF | 0 | 0 | | do not exist |

### 0x300-0x3FF: ROM slots, the same on every console

| Slots | Initial flags | After boot | Use |
|---|---|---|---|
| 0x300-0x33F | `0x00020003` | `0x00000003` | AES decrypt only |
| 0x340 | `0x012F0003` | `0x012F0003` | decrypts keys into slot 0x10 |
| 0x341-0x343 | `0x012F0003` | `0x01200003` | |
| 0x344 | `0x022F0003` | `0x02200003` | master for slot 0x20 |
| 0x345 | `0x022F0003` | `0x022F0003` | game card authentication, AES-256-CMAC (command 56) |
| 0x346-0x347 | `0x022F0003` | `0x022F0003` | decrypt keys into slots 0x21-0x24 |
| 0x348 | `0x022F0003` | `0x022F0003` | game card authentication, AES-128-CBC (command 56) |
| 0x349-0x353 | `0x022F0003` | `0x02200003` | |
| 0x354-0x3FF | `0x001F0003` | `0x00000003` | |

### 0x400-0x5FF: read-write storage, empty at reset

0x400-0x47F: initial `0x18000001`, after boot `0x00000001`. 0x480-0x4FF and
0x580-0x5FF do not exist. All of 0x500-0x57F start at `0x18000001`.

| Slot | After boot | Per-console | Set by | Contents |
|---|---|---|---|---|
| 0x500 | `0x18000001` | | | |
| 0x501 | `0x10000007` | no | first_loader | offset 0: boot ROM status, which selects first_loader's load source after a reset (eMMC or ARM comms); offset 0x1C: loader-image key revision, mask `0xF0000000` |
| 0x502 | `0x18000003` | yes | second_loader | AES-XTS tweak for Ernie SNVS sectors |
| 0x503 | `0x18000003` | yes | second_loader | AES-XTS key for Ernie SNVS sectors |
| 0x504 | `0x18000003` | yes | second_loader | AES-128-CMAC key for Ernie SNVS sectors |
| 0x505 | `0x00000001` | | | |
| 0x506 | `0x18000003` | no | second_loader | QAF token AES-256 key (CBC and CMAC), hardcoded in second_loader |
| 0x507 | `0x18000003` | no | second_loader | QAF token IV, hardcoded in second_loader |
| 0x508 | `0x18000003` | yes | second_loader | Ernie version, 4 bytes, from Ernie command 1. Below `0x00090903` the old Ernie protocols are used |
| 0x509 | `0x18000003` | yes | second_loader | ConsoleId, from idstorage on the eMMC |
| 0x50A | `0x18000007` | yes | second_loader | QA flags, 0x10 bytes, from Ernie NVS (command 0x1082) |
| 0x50B | `0x18000003` | yes | second_loader | management data, 8 bytes, from Ernie SNVS block 0 (command 0xD2) |
| 0x50C | `0x18000003` | no | second_loader | boot type indicator 1 |
| 0x50D | `0x18000003` | yes | second_loader | OpenPSID, from idstorage |
| 0x50E | `0x10000003` on 3.60 | yes | second_loader | current system software version, from Ernie SNVS sector 1 first block (command 0xD0); secure_kernel checks module versions against it |
| 0x50F | `0x18000003` | yes | second_loader | minimum firmware version, 4 bytes, from the idstorage SMI leaf |
| 0x510 | `0x18000003` | yes | second_loader | DIP switches, 0x20 bytes, from the CP and the Ernie scratchpad (command 0x90, offset 0xE0) |
| 0x511 | `0x18000003` | per boot | second_loader | Ernie session key, AES-128-ECB, from a handshake through command 0xD0. Zeroed for old Ernie versions. Part of SKSO |
| 0x512 | `0x18000007` | per boot | second_loader | Ernie ticket counter: random at boot, plus one per secure Ernie command. Part of SKSO |
| 0x513 | `0x18000003` | yes | second_loader | DRAM size, as measured from the memory part ([ddrc.md](ddrc.md)): `0x40000000` on the emulated console, whatever its DIP switches |
| 0x514 | `0x18000003` | via 0x214 | second_loader | SKSO AES-256-CMAC key |
| 0x515 | `0x18000003` | via 0x214 | second_loader | SKSO AES-128-CBC key |
| 0x516 | `0x18000007` | no | second_loader | status word: 0 at the start of second_loader, 1 after secure_kernel exports the SKSO to physical `0x4001FF00` (command 0xF01) |
| 0x517 | `0x18000003` | yes | second_loader, act_sm | kit activation status, 4 bytes. Part of SKSO |
| 0x518 | `0x18000003` | yes | second_loader | fallback system software version, from Ernie SNVS sector 1 second block |
| 0x519 | `0x18000003` | no | second_loader, utoken_sm | utoken flags. Part of SKSO |
| 0x51A | `0x18000003` | per boot | second_loader | coredump session key, 0x20 random bytes (2.12 and later) |
| 0x51B | `0x18000003` | yes | second_loader | hardware info, 4 bytes, from Ernie command 5 |
| 0x51C-0x521 | `0x00000001` | | | used by update_service_sm for NVS, 4 bytes each |
| 0x522-0x57F | `0x00000001` | | | |

### 0x600-0x7FF: read-only data at reset

All existing slots start at `0x10000003`.

| Slots | After boot | Per-console | Contents |
|---|---|---|---|
| 0x600 | `0x10000003` | yes | VisibleId |
| 0x601 | `0x10000003` | yes | first half of the PSP individual key mesh certificate; second_loader copies it to `0xE0020120` |
| 0x602 | `0x10000003` | yes | second half; copied to `0xE0020100` |
| 0x603 | `0x10000003` | no | boot ROM flags: bits 0-15 allowed loader-image RSA keys (`0xFFFF`), bit 16 alternative eMMC clock, bit 17 perhaps an eMMC speed option |
| 0x604 | `0x10000003` | no | |
| 0x605 | `0x00000003` | no | |
| 0x606-0x607 | `0x00000003` | yes | |
| 0x608-0x6FF | 0 | | do not exist |
| 0x700-0x77F | `0x00000003` | no | sixteen RSA public keys for loader images, picked by the image's signature key revision |
| 0x780-0x7FF | 0 | | |

## Lock sequence

Values are the mask written to the clear-flags register (high half).

| Stage | Slots | Mask | When |
|---|---|---|---|
| first_loader | 0xA | `0x1C1F` | after decrypting the body |
| first_loader | 0x20 | `0x1C1F` | after the metadata keys |
| first_loader | 0x207 | `0x1C1F` | after removing personalisation |
| first_loader | 0x208-0x20D | `0x1C1F` | after the metadata keys |
| first_loader | 0x20F | `0x1C0F` | after setting the first eMMC key |
| first_loader | 0x501 | `0x0800` | after updating slot 0x501 |
| first_loader | 0x700-0x7FF | `0x1000` | after the RSA check |
| first_loader | any | `0x1C1F` | slots named by the image's static key revoke block |
| second_loader | 0x20E | `0x1FEF` | after setting the second eMMC key |
| secure_kernel | 0x8 | `0x1FFE` | on TZS communication |
| secure_kernel | 0x20E-0x20F | `0x1FEF` | on TZS communication |
| secure_kernel | 0x50E | `0x0800` | on TZS communication |
| secure_kernel | 0x2-0x7, 0x9-0xF, 0x11-0x21, 0x25-0x2F, 0x35-0x7F, 0x101-0x17F, 0x200-0x203, 0x206-0x20D, 0x210-0x211, 0x214-0x215, 0x217, 0x300-0x33F, 0x341-0x344, 0x349-0x3FF, 0x400-0x47F, 0x51C-0x57F, 0x605-0x607, 0x700-0x7FF | `0x1FFF` | on TZS communication |

This list is incomplete. psp2's first_loader also clears slot 8 with `0x1C1E`, and
slots 9, 0x206 and 0x344 with `0x1C1F`, which is what the SLSK page says and what the
"after boot" flags of 0x206 (`0x00A00003`) show.

## Model

How `src/hw/cmep/keyring.cpp` behaves. Where this goes beyond what is documented
above, it is this project's choice and is listed in `docs/STANDINS.md`.

- A slot whose initial flags are zero does not exist: a command for it is ignored, a
  commit to it does nothing, and reading it through the window at `0xE0060000` is an
  unmapped access, which stops the run.
- The data port keeps its eight words. A commit (`+0x20`) stores them, little-endian,
  into a slot that has "write by Cmep"; otherwise nothing happens. The port, the
  command register and the commit register read as zero.
- A command (`+0x24`) clears flag bits and can never set one. Only bits 16-20 and
  26-28 can be cleared (`0x1C1F0000`); the group and master bits stay.
- The window shows a slot's bytes when it has "read by Cmep" and zeros when it does
  not. It is read-only.
- Flag bit 1 is treated as "holds a value": set by every store, whoever makes it.
  Bigmac refuses a key slot without it. The tables above show it set on fuse and ROM
  slots from reset; here such a slot gains it when stage 0 loads its value, so a value
  missing from the key file leaves an empty slot, not a key of zeros.
- Power-on empties every slot and gives it its initial flags. A Cmep reset gives every
  slot its initial flags again and keeps the contents, so software locks them again
  on each boot. Slot 0x501 reports flag bit 2 once such a reset has happened.
- Slots 0x20E and 0x20F start at `0x001F0003`.
- Values at the data port and in the window never appear in a trace or stop report.
