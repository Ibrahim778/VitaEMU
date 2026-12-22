# Bigmac

Source: the henkaku wiki page "Secure Block/Bigmac", supplied by the user on
2026-12-21, condensed here. The wiki's DMAC page covers the remaining registers and has
not been read. Entries the wiki marks uncertain keep a `?`.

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
| `0xE005011C` | 4 | bus error attribute: bit 8 illegal read, bit 9 illegal write, higher bits identify the operation. Must be cleared to acknowledge, or no further error is logged |
| `0xE0050200` | 0x20 | external key. Partial writes take effect. Slot operations do not disturb it |

## Command word

| Bits | Mask | Meaning |
|---|---|---|
| 0-2 | `0x00000007` | function: 0 copy, 1 encrypt, 2 decrypt, 3 hash, 4 random numbers |
| 3-5 | `0x00000038` | mode: for ciphers `0x08` CBC, `0x10` CTR, none ECB; for hashes none SHA-1, `0x08` SHA-224, `0x10` SHA-256, plus `0x20` HMAC |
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
