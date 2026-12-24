# IdStorage

Source: the henkaku wiki page "IdStorage", supplied by the user on 2026-12-21,
condensed to what a generated console identity needs.

IdStorage is the first raw partition of the eMMC (partition code 1), 512 KiB, holding
per-console data.

## Layout

- **Mapping table:** the first 32 sectors, an array of 16-bit leaf IDs. Entry `i`
  holds the ID of the leaf stored in sector `i`. The first 32 entries, which stand
  for the table itself, hold `0xFFF5`; unallocated entries hold `0xFFFF`. IDs from
  `0xFFF0` up are reserved.
- **Leaves:** one 512-byte sector each. To read leaf ID `n`, find the index `i` with
  `table[i] == n` and read sector `i`. Unused bytes of a leaf are `0xFF`.

With 1024 sectors and a 32-sector table, at most 992 leaves fit.

## Leaves

| Leaf | Unique | Contents |
|---|---|---|
| 0x000-0x007 | no | PSP certificates (PSP leaves 0x100-0x107) |
| 0x008-0x01F | no | zero |
| 0x020-0x03F | | a copy of 0x000-0x01F |
| 0x040-0x047 | yes | PSP2 certificates (ConsoleId is in these) |
| 0x048-0x04F | yes | perhaps UMD certificates |
| 0x050-0x07D | no | zero |
| 0x07E | yes | at 0x60: RSA-2048 signature over SHA-256 of leaves 0x000-0x07D; 0x160 on zero |
| 0x07F | no | zero |
| 0x080 | yes | SMI (below) |
| 0x100 | yes | two 0x100-byte manufacturing strings |
| 0x102 | yes | factory product information: process results, device counts, test network settings, software versions |
| 0x103 | yes | hardware information: Ernie hardware info and versions, eMMC, battery, touch, WLAN and Bluetooth addresses, lot strings |
| 0x104 | yes | diagnostic results; present only when diagnostics ran |
| 0x110 | | WLAN region, 3 bytes, derived from the product code |
| 0x111 | yes | WLAN MAC address, 6 bytes |
| 0x112 | yes | MTP serial, 32 UTF-16 characters |
| 0x113 | yes | 3G modem information; empty without 3G |
| 0x114 | per model | four device locations (type, x, y, z as 32-bit): 0 front camera, 1 back camera, 0x10 accelerometer, 0x11 gyro; a flag word at 0x100 |
| 0x115 | per SKU | product type, 16 characters, e.g. `PDEL100000010000` for a PDEL-1000 |
| 0x116 | | colour variation: flags, colour index, 16 bits unknown |
| 0x117 | | temperature threshold, 4 zero bytes |
| 0x118 | | audio parameter, 1 byte (AVLS policy by region) |
| 0x119 | yes | Ethernet MAC address (PS TV) |
| 0x11A | | web browser parameter: 1 fat, 2 slim, 0x11 PS TV, else 0 |
| 0x11B | | shutter parameter: 1 slim, else 0 |
| 0x11C | | LED parameter: 1 slim, else 0 |

Leaves 0x000-0x07F are written together in the factory.

## SMI leaf (0x080)

| Offset | Size | Field |
|---|---|---|
| 0x000 | 4 | magic `SMI\0` |
| 0x004 | 4 | version, 1 |
| 0x008 | 4 | minimum firmware in plaintext; second_loader ignores it |
| 0x00C | 0x74 | must be zero; second_loader checks |
| 0x080 | 4 | minimum firmware version allowed on the unit |
| 0x084 | 0x7C | padding |
| 0x100 | 0x100 | signature area |

0x080-0x0FF is the payload area, encrypted twice; 0x100-0x1FF is encrypted once.
All of it uses AES-256-CBC with keys derived from Cmep slot 0x213:

1. Outer key = the outer seed **encrypted** (AES-256-CBC) with slot 0x213 and the outer derivation IV.
   (psp2 names the call "decrypt", but it starts Bigmac with direction 1, encrypt:
   `second_loader/bigmac.c`, called from `slb2.c:329`. Running the real loader confirmed it.)
2. Decrypt payload and signature areas with the outer key and the outer IV.
3. Optionally verify: SHA-256 over the plaintext area and the still inner-encrypted
   payload area, against the signature (SCE's RSA key).
4. Inner key = the inner seed encrypted the same way, with the inner derivation IV.
5. Decrypt the payload area with the inner key and the inner IV.

The seeds, IVs and public key are built into second_loader.

## What a generated identity has to provide

second_loader reads, in order: the SMI leaf (minimum firmware, which must not exceed
the loader's own version), then ConsoleId and OpenPSID from the certificate leaves.
The SMI leaf can be generated for an emulated console because its encryption depends
only on slot 0x213, which the emulated console owns, and on constants in second_loader.
Its signature cannot be generated, and second_loader does verify it: psp2
`second_loader/slb2.c` checks the magic, version and zero padding, removes the outer
layer, checks the RSA signature over SHA-256 of the first 0x100 bytes, and only then
removes the inner layer. A failure ends the boot. So the SMI leaf has to come from a
real console together with that console's slot 0x213, or the check needs a recorded
stand-in. The signature over leaves 0x000-0x07D is, by the psdevwiki Keys page, not
checked at boot. The certificate leaves' protection (slot 0x204 and the KIRK-style
commands) is not described on this page.

## Leaves second_loader authenticates: 0x44, 0x46, 0x47

Source: psp2 `security/second_loader/slb2.c` (leaf readers and section check) and
`kbl_param.c` (PsCode fields). A failure in either read stops the boot.

| Read | Bytes taken | First 16 bytes are |
|---|---|---|
| PsCode | 0x100 bytes at offset 0xA0 of leaf 0x44 | the raw PsCode |
| OpenPSID | 0x100 bytes starting at offset 0x128 of leaf 0x46 and running on into leaf 0x47 (the two leaves are read back to back) | the OpenPSID |

Section check, the same for both:

1. Slot 0 = Bigmac function `0x10000001` (encrypt, result to a slot) of a 16-byte
   constant from the loader's image, key slot 0x204.
2. AES-256-CMAC (function `0x33B`, key slot 0x212) over section bytes 0x00 to 0xD7.
3. Section bytes 0xD8 to 0xE7, decrypted with AES-128-ECB under slot 0 (function
   `0x102`), must equal that CMAC. Bytes 0xE8 to 0xFF are not read.

Raw PsCode fields used: company code at bytes 2-3, product code at 4-5, product sub
code at 6-7, the high byte first, factory code as the low 16 bits of the big-endian
32-bit word at 8-11. second_loader copies the 16-bit fields as they are; the kernel and the
secure modules swap them. A PDEL-1000 has company code 1, product code 0x0101, sub code 0x0010.
