# Key material: what is needed and where it comes from

No key, seed, IV or modulus value is stored in this repository, its documentation, its
logs or its tests. This page lists what the emulator needs by name, and where the user
gets each item. Values are read at run time from files the user keeps outside the
repository (`--keys`, or `VITAEMU_KEYS`).

Sources:

- **sceutils key files** (`keys_external.py` and the others): SCE container keys and
  the loader body key. Used by milestone 1.
- **The psdevwiki "Keys" page** (https://www.psdevwiki.com/vita/Keys), supplied by the
  user on 2026-12-21. To use it, save the page's wikitext to a file next to the
  sceutils key files; a parser for its section headings is part of milestone 2.
- **psp2** `security/first_loader/boot.c` and `security/second_loader/*.c`: the same
  seeds and IVs as constants in source.
- **A console dump** made by the user: per-console slots, idstorage, syscon NVS.

## What each stage needs

| Item | Used by | Keys page section | Per console |
|---|---|---|---|
| Slots 0x208-0x20D | first_loader: loader key derivation | "Static Keyslot 0x208"... (two sets, type 2 and type 3) | no |
| Slot 0x344 | first_loader: HMAC key derivation | inside "Static Keyslots 0x3XX (ROM)" | no |
| Slots 0x700 on | first_loader: RSA signature check | "SLSK Verification RSA Keys" | no |
| Slot 0x603 | first_loader: allowed RSA key mask | not on the page | no |
| Slot 0x605 | later stages | "Static Keyslot 0x605" | no |
| Seeds for slots 8, 9 and 0x20 | first_loader | "Keyseed 0", "1", "2" | no |
| IVs for slots 8 and 9 layers | first_loader | "Personalization removal IV" | no |
| Per-revision loader key IVs | first_loader | "SLSK KEY IVs" | no |
| Loader body IV | first_loader | "SLSK IV" | no |
| Slots 0x206, 0x207 | first_loader: personalisation | sample values from test consoles | yes |
| Slot 0x213 | second_loader: SMI leaf | sample value from a test console | yes |
| Slots 0x204, 0x212, 0x214, 0x216 | second_loader: certificates, SNVS keys | sample values | yes |
| Slots 0x600-0x602, 0x606, 0x607 | identity | sample values | yes |
| Syscon handshake keysets 0xB and 0xF | second_loader and the syscon model | "Ernie Handshake Keysets" | no |
| Syscon update key and IV | the syscon's firmware (milestone 5) | "Ernie Update AES128CBC Key", one for each family of boards | no |
| SMI seeds and IVs | second_loader (in its own image) | "SMI (Slot 0x213)" | no |

The items marked "no" are the same on every console, so stage 0 can do everything
first_loader does once the key file has them. The seeds, IVs and handshake keysets are
also inside the firmware images and psp2's source; the emulator needs them only where
host code stands in for a device or loader (stage 0, the host syscon model).

## Headings the parser reads

Exact heading text on the Keys page, by item:

| Item | Heading |
|---|---|
| Slot 0x208-0x20D, set A / set B | `Static Keyslot 0x20N (Type 2)` / `(Type 3)` |
| Slots 0x300-0x3FF | `Static Keyslots 0x3XX (ROM)`: 32 bytes per slot, in order; strip `<- ...` notes |
| Slot 0x605 | `Static Keyslot 0x605 (OTP, ALL Types)` |
| RSA keys | `SLSK Verification RSA Keys (Static Keyslots 0x7XX)`: blocks of 0x100 bytes separated by blank lines |
| Seed for slot 8 / 9 / 0x20 | `Keyseed 0 (Proto)` / `Keyseed 1 (Proto)` / `Keyseed 2 (Proto)` |
| Layer IV, slot 8 / slot 9 | `Personalization removal IV for SLSK (Proto) (Perconsole) (Slot 8)` / `... (Slot 9) (JigKick)` |
| Loader key IVs by revision | `SLSK KEY IVs`: one per line, `Index n` after the value |
| IVs for slots 0xB-0xF | `Auxiliary IVs`: five lines, in slot order |
| Loader body IV | `SLSK IV (Confirmed)` |
| Stored-HMAC IV | `SLSK Header HMAC/CBC KEY/IV`, the value after `* iv` |
| SMI modulus | `SMI Modulus` |
| SMI seeds and IVs | `SMI (Slot 0x213)`: six lines, label after the value (`Seed First Derivation SMI`, `IV First Derivation SMI`, `IV First Decryption SMI`, then the three `Second` ones) |
| Handshake keysets | `Keyset 0xB (command 0xA0)` and `Keyset 0xF (command 0xD0)`, sub-headings `SharedKey_x_A`, `SharedKey_x_B`, `SharedKey_F_Master`, `SharedData_x` |
| Syscon update key and IV | `Ernie Update AES128CBC Key 0x10/0x30/0x31/0x40/0x41 (PHAT)` (our board is a 0x41) and `Ernie Update AES128CBC Key 0x60 (PHAT)`: a line `key: ...` and a line `iv : ...`. The headings that say `Ernie Updater` are other keys |

"First" is the outer layer and "Second" the inner one in `idstorage.md`'s terms.

## Established by running Sony's 3.65 TOOL loaders (2026-12-21)

- The loaders verify under the page's **"Type 3"** set of slots 0x208-0x20D.
- The HMAC key is all 32 bytes of slot 0x20, so mode 0x301 fills the whole slot.
- The "Keyseed 2 (Proto)" seed and slot 0x344 are right for 3.65: the header HMAC they
  give matches the RSA signature.
- The loader RSA modulus on the page, and the signature in the image, are stored
  least significant byte first. The page holds 32 moduli; index 0 is the one used.
- The loader key IVs, the stored-HMAC IV and the body IV are right.
- "Keyseed 0 (Proto)" and the slot 8 layer IV are **not** proven: only our own code
  reads the layer they make.
- The SMI seeds and IVs are used as published and are unproven until second_loader
  runs. Each derived key is the seed *decrypted* with slot 0x213 (psp2
  `second_loader/slb2.c`).

## Open points

- The per-console sample values on the Keys page come from different consoles ("test
  subject 5", "6" and so on) and are of use only together with the idstorage and SNVS
  of the same console.
- Slot 0x603 has no published value. First_loader treats zero as "use the built-in
  key", which is the documented fallback; stage 0 treats every key as allowed.
