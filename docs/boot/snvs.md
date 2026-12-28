# Syscon secure storage (SNVS) as second_loader reads it

Source: psp2 `security/second_loader/snvs.c`, `keyring.c` and `boot.c`, read as
specification. No constants are reproduced here. See `docs/hardware/ernie.md` for the
syscon's side and `Research/m3-second-loader-hardware.md` for the transport.

## Sectors

SNVS is addressed in 32-byte sectors; sector `n` is at byte `n * 0x20` of the syscon's
NVS. Sector 0 is the management sector; sectors 1 to 31 hold data. second_loader reads
sectors 0, 1 and 21; the updater keeps 1 to 8 and 10, and the shell reads 1 to 4.

Every sector is stored encrypted with XTS-AES-128: one 32-byte unit per sector, tweak =
the sector number shifted left by one, as a 128-bit little-endian value. Data key: the
first 16 bytes of slot 0x502. Tweak key: the first 16 bytes of slot 0x503.

## Keys

Slots 0x502, 0x503 and 0x504 are produced in one Bigmac operation: AES-256-CBC encrypt
(function `0x2309`) of a 0x60-byte seed table with slot 0x216 as the key and a fixed IV.
Both the table and the IV are constants in second_loader's image. The three 32-byte
results go to the three slots in order. A second, plain table is used instead when the
SMI leaf's minimum firmware is below 0.996; that case is outside this project.

## Sector 0, management

After decryption:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 8 | not read by second_loader (the wiki names a magic and a version here) |
| 0x08 | 4 | flags. Byte 0 bit 0 and bit 1 are tested; the 8 bytes from here go to slot 0x50B |
| 0x0C | 4 | status |
| 0x10 | 16 | AES-CMAC-128, key = first 16 bytes of slot 0x504, over 64 bytes: bytes 0x00-0x0F of this sector followed by 48 zero bytes |

A CMAC mismatch is error `0x800F0027` and stops the boot after one retry.

## Sector 1, versions of the banks

Eight little-endian 32-bit words, no MAC: 0 and 1 for the boot banks, 2 and 3 for the os0
banks. second_loader compares the master block's active boot partition (`0x38`) with the word
at `0x40`, which is bank 1's, and takes word 1 when they are the same and word 0 when not as
the version of what is running. For os0 it takes word 2 or 3 by the active os0 partition.
`0xDEADBEEF` means "unset" and is treated as the loader's own version. Any other version of
the running bank that is not the loader's own stops the boot with `0x800F0037`.

The master block's words, as the updater writes and reads them: `0x38` the active boot
partition, `0x3C` bank 0's (the first), `0x40` bank 1's, `0x44` the active os0.

## Sectors 2 to 20, package versions

Little-endian words, `0xDEADBEEF` for "not set", like sector 1. The shell shows an error at its
start if it finds no version there.

| Sector | Word | Package |
|---|---|---|
| 1 | 0, 1; 2, 3 | the boot loaders, a word for each bank; os0, the same |
| 2 | 0, 1, 2, 3 | vs0, the syscon, the motion sensor, the communication processor |
| 3 | 0, 1; 2; 3 | the touch panels; sa0; pd0 |
| 4 | 2 | what later packages change on pd0; installing pd0 itself sets it to 0 |

Sector 10 has what the updater last heard from the parts it knows by a number of their own, in half words: at `0x02` and
`0x04` which panel the front and the rear touch controller have, at `0x0E` and `0x10` their versions; at `0x06` and `0x0A` the
battery's. It writes them as it looks for a package for them.

At each start the firmware sets the version of the boot bank that is not running, in sector 1, to `0xFFFFFFFF`.

Sectors 5 to 8 hold no versions but a SHA-256 each: 5 and 6 of boot bank 0 and 1, over the
bank's bytes from its start to the last sector of the last file its directory lists, with the
loaders already personalised. 7 and 8 are there for os0; the 3.65 updater leaves them alone.

`vitaemu-fw install` writes those of the packages it installs, from their headers
(`docs/STANDINS.md`, 7).

## The boot banks after an update

The update brings each loader twice, `second_loader.enc` and `second_loader.enp`, and
`secure_kernel` the same. The updater adds the console's own layer to the `.enc` file where it
lies, calls the update's `.enp` file `.enp_`, and the personalised one `.enp`. It writes the
bank that is not running, records its digest, makes the master block point there, and records
the version. `vitaemu-fw install` leaves the same, with both banks alike.

## Transport

Read through syscon command `0xD2` under the session key from handshake `0x0F` when the
syscon is new enough, otherwise raw through command `0x1082`. Both return the stored
(encrypted) sector bytes.
