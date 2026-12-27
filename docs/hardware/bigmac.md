# Bigmac

Sources: the henkaku wiki's page "Secure Block/Bigmac", supplied by the user on 2026-12-21,
and its page "DMAC", which says that Bigmac has the channel registers of the ARM's DMA
controllers. Condensed here. Entries the wiki marks uncertain keep a `?`.

Bigmac is the Secure Block's DMA controller and symmetric crypto engine. It is mapped
at `0xE0050000` to `0xE0057FFF`; `0xE0058000` to `0xE005FFFF` raises an address-hole
bus error.

## Registers known so far

| Address | Size | Register |
|---|---|---|
| `0xE005000C` | 4 | command |
| `0xE005003C` | 4 | read by second_loader as a random number source (from its failure path) |
| `0xE0050104` | 4 | busy status, read-write: bit 0 channel 0, bit 1 channel 1 |
| `0xE0050108` | 4 | disabled status, read-only: bit 0 channel 0, bit 1 channel 1 |
| `0xE0050118` | 4 | bus error address, read-only |
| `0xE005011C` | 4 | bus error attribute: "eg" bit 8 illegal read, bit 9 illegal write, higher bits identify the operation. Must be cleared to acknowledge, or no further error is logged. The kernel reads the same word of the other DMA controllers the other way round, 1 for a write and 2 for a read, with who asked in bits 16-21 ([interconnect.md](interconnect.md#bus-errors)) |
| `0xE0050200` | 0x20 | external key. Partial writes take effect. Slot operations do not disturb it |

## Command word

| Bits | Mask | Meaning |
|---|---|---|
| 0-2 | `0x00000007` | function: 0 copy, 1 encrypt, 2 decrypt, 3 hash, 4 random numbers |
| 3-5 | `0x00000038` | mode: for ciphers `0x08` CBC, `0x20` CTR (the wiki has `0x10`; the loader uses `0x20`), none ECB; for hashes none SHA-1, `0x08` SHA-224, `0x10` SHA-256, plus `0x20` HMAC |
| 6 | `0x00000040` | DES. Not supported by Bigmac; said to hang. Ignored when a hash is selected |
| 7 | `0x00000080` | use the external key register instead of a keyring slot |
| 8-9 | `0x00000300` | key size: `0x000` 64, `0x100` 128, `0x200` 192, `0x300` 256 bits |
| 10-11 | `0x00000C00` | hash: `0x400` update, `0x800` finalise |
| 12 | `0x00001000` | unknown; used by the kernel's memcpy and memset |
| 13 | `0x00002000` | unknown, common |
| 24-25 | `0x03000000` | used by memcpy and memset; with an AES function it hangs |
| 28 | `0x10000000` | the destination is a keyring slot |

Encrypt examples in the wild also set `0x0C002000`, with no visible effect.

Whole low values: `0x0C` memset, `0x3B` AES-CMAC (always writes 16 bytes), `0x33`
HMAC-SHA256, `0x23` HMAC-SHA1, `0x2B` HMAC-SHA224, `0x13` SHA-256, `0x0B` SHA-224,
`0x03` SHA-1, `0x04` random numbers. With key size: `0x101` AES-128-ECB encrypt,
`0x10A` AES-128-CBC decrypt, `0x301` AES-256-ECB encrypt, `0x30A` AES-256-CBC decrypt,
`0x33B` AES-256-CMAC, and so on.

## Writing a result into a slot

- AES-ECB: the size is rounded up to a multiple of 4 and capped at 16. Only that many
  bytes are read from the source into the cipher state; the rest of the state keeps
  the result of the previous AES operation. The slot receives 16 bytes, the other 16
  zero.
- AES-CBC and AES-CTR: the size is rounded up to a multiple of 4. CTR with a slot
  destination still reads the source.
- AES-CMAC: 16 bytes, bytes 16 to 31 forced to zero.
- SHA-1: 20 bytes, rest zero. SHA-224: 28 bytes, rest zero. SHA-256: 32 bytes. The HMAC
  forms probably the same.
- Random numbers can be written to a slot.

## Other behaviour to reproduce

- With a slot as the source, only slots with flag `0x10000000` (read by Cmep allowed)
  give data; any other slot reads as zeros.
- Any SHA over zero bytes outputs all zeros.
- A slot with decrypt allowed but not encrypt can still encrypt through CTR mode.

## The first loader's operations, decoded

| Mode | Operation | Used for |
|---|---|---|
| `0x301` | AES-256-ECB encrypt of a 32-byte seed (psp2's arrays are 32 bytes; the slot gets 32 bytes and AES-128 uses use the first 16) | slots 8, 9 and 0x20, from masters 0x206, 0x207 and 0x344 |
| `0x10A` | AES-128-CBC decrypt | removing the personalisation layer (slot 8 or 9); decrypting the body (slot 0xA) |
| `0x30A` | AES-256-CBC decrypt | slots 0xA to 0xF from the metadata seeds with master `0x208 + revision`; the stored body HMAC with slot 0xA |
| `0x33` | HMAC-SHA256 with slot 0x20 | header and encrypted body |
| `0x0C` | memset | clearing the rest of the load area |

psp2's first_loader passes these low values and one wrapper builds the full command;
how it sets bit 28 for slot destinations has to be read there. One point to check:
the stored HMAC is decrypted with slot 0xA in a 256-bit mode while the body uses the
same slot in a 128-bit mode, so slot 0xA holds 32 bytes and the body key is its first
half.

## Model

How `src/hw/cmep/bigmac.cpp` behaves; choices beyond the documented behaviour are in
`docs/STANDINS.md`.

Two channels, at `+0x00` and `+0x80`:

| Offset | Register |
|---|---|
| `+0x00` | source address |
| `+0x04` | destination address, or slot number when bit 28 of the function is set |
| `+0x08` | length |
| `+0x0C` | function |
| `+0x10` | key slot |
| `+0x14` | address of the IV |
| `+0x18` | block size: kept, no effect |
| `+0x1C` | trigger: writing bit 0 runs the operation |
| `+0x20` | writing the address of a tag runs that one and those behind it; reads 0 |
| `+0x24` | status: 0 after success, 2 after a refusal, with bit 16, 17 or 19 after an error on the bus (read, write, tag); never seen busy |
| `+0x28` | interrupt status: 1 after an operation with bit 12, 2 after an error on the bus. A 1 written clears |
| `+0x2C` | coherency: stored |
| `+0x34` | fill value (low byte) |
| `+0x3C` | a random word on every read |
| `+0x40`, `+0x44`, `+0x48` | source, destination and length of what had an error on the bus |
| `+0x4C` | the tag that was run last |

`+0x200` and `+0x280` hold each channel's external key (0x40 bytes, write-only).
`+0x104` and `+0x108` read 0; `+0x118` and `+0x11C` have the first bus error since `+0x11C` was cleared. `secure_kernel` writes 0, 1 and 3 to
`+0x104` around its use of the channels: a value of two bits is taken and does nothing,
any other stops the run (`docs/STANDINS.md`, 75). Any other offset stops the run.

The function word is decoded by field:

| Bits | Meaning |
|---|---|
| 2:0 | 0 copy, 1 AES encrypt, 2 AES decrypt, 3 hash or MAC, 4 fill |
| 5:3 | AES: 0 ECB, `0x08` CBC, `0x20` CTR. Hash: 0 SHA-1, `0x08` SHA-224, `0x10` SHA-256, with `0x20` their HMACs, `0x38` AES-CMAC. Fill: `0x08` with the fill value, 0 with random bytes |
| 7 | the key is the channel's external key, not a slot |
| 9:8 | key size: 1 = 128, 2 = 192, 3 = 256 bits. 0 only in `0x10000001`, the slot derivation, which uses AES-128 |
| 11:10 | a hash in pieces: `0x400` first, `0xC00` middle, `0x800` last, 0 whole |
| 28 | the result goes into a keyring slot |

Bits 13, 26 and 27 have no effect, and 24 and 25 none with a copy or a fill (with AES or a
hash they stop the run). The bit for DES has none with a hash. AES-CTR has its counter in
the IV buffer, least significant byte first, and leaves it advanced by the blocks begun.
DES ciphers, the wiki's CTR (mode `0x10`), a copy or a fill into a slot, a slot as a source,
a length of more than 24 bits and any other bit stop the run with "unknown bigmac function"
and the function word.

A tag is eight words: source, destination or slot, length, function, key slot, IV, block size
and the address of the next one, `0xFFFFFFFF` for none. What is refused or has an error ends the list.

Rules:

- A key slot must exist, hold a value and have the flag for the operation (encrypt,
  decrypt, HMAC, CMAC). An HMAC key from a slot is its 32 bytes; from the external key
  register, 64 bytes.
- A master slot's output goes only into a slot of its group that Bigmac may write
  and that is not itself a master, never to memory unless the master has bit 20.
- A slot that belongs to a group takes values only from that group's master. Any other
  key, or an operation with no key, may write memory or a slot that is in no group
  and that Bigmac may write.
- Between two pieces of a hash, memory at the address in `+0x14` has its eight words and its length in
  bytes, 64 bits, least significant byte first: 40 bytes, the room that the loaders leave for it.
  Of an AES-CMAC it is the last block of the chain. Each piece brings its key, and where the result may go is
  decided by the last one's.
- A hash over zero bytes gives zeros, as listed above.
- A slot result is at most 32 bytes and is zero-padded. Sizes for it are rounded up to whole words. With ECB
  what is missing of a last block is what the last AES operation left there. The wiki's limit of 16 bytes
  is not there: the first loader fills slots with 32. A chained block that is not whole stops the run.
- AES lengths to memory are whole blocks. After CBC to memory the IV buffer holds the last
  ciphertext block, so a second call continues the chain; after CBC into a slot the
  buffer is left alone, since that block is what the slot now holds. (The loaders copy most constant IVs
  into a scratch buffer before a call, which is why this is believed; a few calls in
  the Ernie handshake and SNVS code pass a constant IV directly, and stage 3, which
  runs them, will show whether that holds.)
- A source, destination or IV range that is not all there stops the run ("bigmac bus
  error"), before anything is written. With `--bus-errors` the operation ends with an error instead if
  nothing at all is at the first missing address: status, the words `+0x40` to `+0x48`, `+0x118` and `+0x11C`
  (master 22, the wiki's number for the Cmep's group). Whether the ARM side hears of it is not known: here it does not.
- A refusal sets the status and is shown to the user (`vitaemu run` prints
  `bigmac refused: ...`) without any key or data value.
