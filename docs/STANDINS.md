# Stand-ins

Every place where VitaEMU does something a real console does not, or supplies
something only a real console has. Each entry says what it replaces, where it is
applied, and what would remove it. Nothing is stood in for silently: if it is not on
this page, it is a bug.

| # | Stand-in | Replaces | Where | Removed by |
|---|---|---|---|---|
| 1 | Stage 0: host code does first_loader's checks and decryption | The Cmep boot ROM, which is not in any update | `src/boot/loader_image.cpp`, `src/boot/install.cpp` (`run_stage0`) | A dump of the boot ROM, run on the MeP core |
| 2 | Keyring contents come from files | Fuses and ROM inside the SoC | Common slots from the user's `keys_page.txt`; per-console slots from the console directory's `keyring.bin` | Nothing: a real console's values can be put in the same files |
| 3 | Per-console keyring slots are random | Values burned in at the factory | `Console::create` | Importing a real console's slots |
| 4 | idstorage is generated | Factory-written per-console data | `write_default_leaves`. Leaves 0x000-0x007, 0x020-0x027, 0x040-0x04F and 0x07E (certificates and their signature) are zero; 0x116 and 0x118 are zero. Listed in each console's `console.json` | Importing a real console's idstorage, or generating the certificates once their protection is implemented |
| 5 | The SMI leaf is signed with the console's own RSA key (`smi_key.der`) | SCE's signature, which needs SCE's private key | `build_smi_leaf`. second_loader verifies this signature against a modulus built into it and stops the boot on a mismatch (psp2 `second_loader/slb2.c`) | See 6 |
| 6 | **Planned for milestone 3, not yet in the code:** when stage 0 places `second_loader` in Cmep memory, SCE's SMI modulus in the image is replaced by the console's. The loader's own verification code then runs unchanged | - | Stage 0, refused unless the modulus is found exactly once | Importing a real console (slot 0x213 and its SMI leaf). This is the only place guest bytes are altered |
| 7 | Syscon storage (NVS, SNVS) is generated, with logical content only | Ernie's data flash | `Console::create`: all 0xFF, flags at 0x480 and 0x4C4, version words in SNVS sector 1. The management sector's magic, version and CMAC are zero | A syscon dump; the on-wire encryption belongs to the syscon model in milestone 3 |
| 8 | Slot 0x603 (allowed loader signature keys) is treated as "all allowed" | A fuse value that is not published | `load_loader` indexes the RSA key by the header's signature revision with no mask | The real value |
| 9 | eMMC contents are stored unencrypted | Possibly an encrypted-at-rest eMMC; not established | `write_firmware` | Milestone 3's reading of the eMMC crypto path |
| 10 | Loader images are personalised with a seed and IV the Keys page labels "Proto" | The values in the retail boot ROM, if they differ | `derive_slot8`, `personalise`. Only self-consistency is proven: nothing but our own stage 0 reads this layer | A boot ROM dump |
| 11 | The image's key policy block is not applied | first_loader locking further keyring slots | `load_loader` returns it raw in `key_policy`, with the fixed locks before it in `protect_commands` and the lock on slot 0xA after it in `protect_after_policy` | Milestone 3's keyring device |
| 15 | Stage 0 accepts the loader signature in either byte order and with a 32- or 16-byte HMAC key, and reports which it found | The boot ROM accepts one form (little-endian, 32 bytes, as Sony's images are) | `load_loader` | Dropping the other forms once no key file needs them |
| 12 | `vs0_tarpatch` and `vs0_chmod` packages are not applied to vs0 | The updater's post-processing of the vs0 partition | `unpack_pup_to_memory` lists them as skipped | Implementing them, if the booted system turns out to need them |
| 13 | Blank partitions (vd0, tm0, ur0, ux0, ud0, pd0) are unformatted, with guessed sizes and types | Partitions the factory or first boot formats | `layout_requests` | Formatting them, or letting the firmware do it |
| 14 | The second boot bank and second os0 hold copies of the active ones; the master block word at 0x3C is set to the inactive boot bank without a known reader | Whatever an updater leaves there | `write_firmware` | Reading the updater |

## Proven against Sony's files

Not stand-ins, but the evidence that the common key material and the loader checks
are right. On the 3.65 TOOL update, with the user's key file:

- The header HMAC (32-byte key from slot 0x344) matches the RSA signature under the
  first loader key, with the padding first_loader requires.
- The body HMAC matches under the key file's "Type 3" set of slots 0x208-0x20D.
- The decrypted `second_loader` and `secure_kernel` equal sceutils' output byte for byte.
