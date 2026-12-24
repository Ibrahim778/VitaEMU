# Big-number unit, `0xE0040000`

Source: psp2 `security/second_loader/rsa_srvk.c` (the driver's register use), read as
specification. The unit does one thing: modular exponentiation, for RSA signature
checks. Only what that driver touches is modelled; anything else stops the run.

| Offset | Behaviour |
|---|---|
| `+0x108` ... | the base, one 32-bit word per register, least significant word first |
| `+0x400` ... | the modulus, the same way |
| `+0x508` ... | the result, the same way, readable once the operation is done |
| `+0x800` | control. `0x90000000 | modulus words << 18 | exponent words << 9` starts an operation. Any other bit pattern stops the run |
| `+0x804` | status: bit 31 busy, bit 26 "give me an exponent word", bit 25 error, bits 23:16 the result's length in words |
| `+0x808` | the exponent, one word per write, most significant word first, accepted only while bit 26 is set |

Up to `0x42` words per operand. When the last exponent word arrives bit 26
clears and the unit is busy for as long as was measured on a console (`Research/wiki/secure-block-bignum.wiki`;
`docs/STANDINS.md`, 360): 1.65 ms for RSA-2048 with a one-word exponent. Then the result is there and the "bignum done" flag of the status block
(`0xE0020020`, `docs/hardware/cmep-io.md`) is raised; the driver waits for that flag
and clears it by writing it back. A modulus of zero words, more than `0x42` words, no
exponent words, or a modulus the arithmetic cannot use (zero or even) sets the error
bit instead of producing a result.

second_loader 3.65 uses the unit twice on a cold boot, both times RSA-2048 with a
one-word exponent: the SMI leaf's signature (`docs/boot/idstorage.md`) and the kernel
boot loader's SELF header.

Operands and results are key-bearing. The register trace shows every access below
`+0x800`, and every exponent word written to `+0x808`, as `<masked>`, and the only record of an operation is its size
("bignum modular exponentiation", with a byte count) on the event channel.

Not modelled, and recorded in `docs/STANDINS.md`: the unit's functions other than this one, and what it does with operands this
driver never gives it.
