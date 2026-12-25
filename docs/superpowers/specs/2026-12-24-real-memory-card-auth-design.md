# A genuine memory card that authenticates: the MSIF card-auth path

Date: 2026-12-24. Status: proposed. Nothing here is built and nothing has run.

## Goal

Make VitaEMU present a memory card in the slot that the 3.65 firmware **accepts**,
instead of the ordinary Memory Stick it finds and refuses today (`hw-msif`, merged).
The console proves a card two ways, in `MsproalInitializePro` (psp2
`sys/internal/driver/src/msif/library_pro.c:1041,1057`):

1. **A MAC challenge-response** over commands `0x48`/`0x49`/`0x4A`
   (`MsifAuthenticateMedia`, `msif_auth.c:209`). The card and the console agree on a
   per-card key derived from the card's 16-byte media id. This needs **no secret that
   only the card holds** — see below — so VitaEMU can satisfy it in full, with a media
   id of its own choosing, and no real card.
2. **A fixed ECDSA-224 certificate** over command `0x4B` (`msif_check_mid`,
   `msif_auth.c:266`). This is a factory signature of the media id that only Sony's
   private key can produce; it is read from a genuine card and cannot be derived. It is
   the one per-card value VitaEMU cannot generate. See
   [[real-memory-card]] (memory) and the capture work: this design leaves a clean seam
   for the captured `{media id, certificate}` and refuses `0x4B` until one is imported.

So this design delivers the **MAC challenge** end to end (testable now, no card), and
stops the boot at `0x4B` exactly where the firmware does for a card without a valid
certificate — which is honest and correct, not a stand-in.

## Why the MAC needs no card secret (the key fact)

The per-card key, `ind_key`, is **derived from the media id** by the secure module
`os0:sm/rmauth_sm.self`, which runs on the Cmep. VitaEMU already runs the real Cmep
loaders and `secure_kernel`; `rmauth_sm.self` is more of the same real firmware. So for
any media id the emulator chooses, the **same** derivation the console trusts produces
`ind_key`, and the emulated card computes its MAC with that same key. Both sides agree
because both use the console's own derivation — the card contributes only a media id and
a random challenge, never a secret. (On real hardware the card holds a baked secret equal
to `ind_key`; in emulation the derivation stands in for it.)

The ECDSA certificate (step 2) is different: it is a *signature*, not a shared secret, and
there is no private key anywhere in the console to make one. That is why step 2, and only
step 2, waits on a real card.

## The authentication sequence (from the 3.65 source, read as spec)

`MsifAuthenticateMedia` (`msif_auth.c:209`), after the card is in 4-bit mode and its
system information is read:

| Step | Command | Direction | Payload |
|---|---|---|---|
| host challenge | `0x48` WriteShortData | to card | 8-byte random `hostChallenge`, 4-byte key `generation`, reserved |
| card response | `0x49` ReadShortData | from card | `card` = {`mediaId[16]`, params, `capacityExponent`, 8-byte `cardChallenge`}, then 8-byte `mac` |
| proof | `0x4A` WriteShortData | to card | 8-byte proof `mac`, reserved |

- `generation` comes from `call_get_key_master_gen_no` (rmauth_sm command 1); the request
  buffer's `generation` field is filled by the secure module.
- The driver verifies the card: `call_set_ind_key(mediaId)` (rmauth_sm command 2) derives
  the key, then `MsifComputeMediaMac(&mac, message, sizeof(message))` over
  `message = {hostChallenge, card{...}}` and checks `mac == receivedMac` (else `-202`).
- The proof it sends at `0x4A` is `MsifComputeMediaMac` over
  `{hostChallenge, cardChallenge}`.
- It returns the card's `capacityExponent`.

Then `msif_check_mid` (`msif_auth.c:266`):

| Step | Command | Payload |
|---|---|---|
| certificate | `0x4B` ReadLongData | `handle->certificate` = {`version[4]`, `r[28]`, `s[28]`, `serviceData[452]`} |

- `version` must be 1. The public key and curve come from `get_ecdsa_param`, which
  AES-CBC-decrypts a parameter table embedded in `msif_auth` using a key obtained through
  `sceSblSsDecryptWithPortability` (two candidate portability blobs, primary then
  fallback). The digest is `sha224(mediaId, 16)`; verification is `MsifEcdsaVerify224`.
- Failure anywhere returns `-204`. The card is refused.

### The key derivation (rmauth_sm command 2 — `rmauth_sm.cpp:219`)

`rmauthCmd2SetupKey`, given the 16-byte media id as `userKey`:

- `ind_key[0..15]  = AES-128-CBC(key = seed[0..15],  iv = 0, data = mediaId)`
- `ind_key[16..31] = AES-128-CBC(key = seed[16..31], iv = 0, data = mediaId)`

The data is one 16-byte block with a zero IV, so each half is a single-block AES-128-ECB
encryption of the media id under its half of the seed. `seed` is the first 32 bytes of a
256-byte table in `rmauth_sm.self`'s `.rodata`. The 32-byte `ind_key` is written to a
Bigmac keyring slot (`rmauth_sm.cpp:156`, via a Bigmac memcpy to `0xe04e0380`), and
`MsifComputeMediaMac` uses that slot.

`MsifComputeMediaMac` (`msif_auth.c:128`) is a CMAC built on an 8-byte-block keyed
primitive (`SceSblSsMgrForDriver_37DD5CBF`): it derives two subkeys by the usual `<<1`
with a `0x1b` reduction, chains the message blocks, and finishes the last (whole or
padded) block under the matching subkey.

### Key-material policy

The seed table, the portability blobs and the encrypted ECDSA parameters are firmware
constants inside `rmauth_sm.self` and `msif_auth`. Per `docs/boot/key-material.md`, **none
of these bytes goes in this repository.** VitaEMU obtains `ind_key` by running the real
`rmauth_sm.self` (which carries the seed) and reading the key the module writes to the
keyring slot; the card model uses that key. The MSIF driver and `rmauth_sm` are run, never
modelled — consistent with "below userspace, always LLE".

## What VitaEMU has, and what it lacks

Has: the emulated Cmep running `second_loader`/`secure_kernel` (`docs/hardware/mep.md`);
the MSIF controller and an ordinary-stick model that refuses `0x48`
(`src/hw/soc/msif.cpp`, `src/hw/board/memory_stick.cpp`, merged); Bigmac
(`docs/hardware/bigmac.md`) and DMAC5.

Lacks (the work):

1. **The secure-module *load* is not exercised** — but the channel hardware is already
   in place. The mailbox at `0xE0000000` models both request words (`0xE0000010` →
   Cmep IRQ 8, `0xE0000014` → Cmep IRQ 9), wired in `src/machine/cmep_machine.cpp:66-67`,
   and the boot-time handshake (message `0x101` → the ARM posts the shared buffer →
   `0x102`) already works, since the console reaches the shell. So the design's earlier
   "shared-buffer unknown" is resolved: that path runs. What has never run is the
   **load-secure-module command `0x500201`** and everything downstream of it. On the ARM
   side the driver is `sbl_smsched` (`refs/psp2/sys/internal/secure/sbl_smsched`), which
   `invoke_rm_auth_secure_module` (`rmauth.c:30`) reaches through
   `SceSblSmCommForKernel_039C73B1`, then calls with `sceSblSmCommCallFunc` and stops with
   `sceSblSmCommStopSm`. On the Cmep side, `secure_kernel` authenticates and decrypts the
   SELF for `0x500201` and enters it at `0x0080B000`. The firmware does that logic; the
   work is to **exercise** it and fix whatever hardware gaps surface (the SELF-decrypt
   machinery already exists, since the boot loaders use it). The firmware carries ten
   secure modules in `os0:/sm` (`act_sm` … `rmauth_sm` … `spkg_verifier_sm`), none yet
   run; getting `0x500201` working is **reusable** for all of them.
2. **The `SceSblSsMgr` 8-byte-block primitive** `37DD5CBF` the MAC is built on, and the
   keyring slot the derived key lands in, as the card and driver both reach it.
3. **The card model's `0x48`/`0x49`/`0x4A` behaviour** in `memory_stick.cpp`: accept the
   host challenge, choose a media id and random card challenge, derive `ind_key`, compute
   and return the response MAC, and check the `0x4A` proof.
4. **The `0x4B` seam**: a `--memory-card <file>` holding a captured `{media id,
   certificate}`; when absent, `0x4B` is refused exactly as today.

## Approaches

| | Approach | Trade-off |
|---|---|---|
| 1 (chosen) | Run the real `rmauth_sm.self` on the Cmep through the secure-module channel; the card model derives `ind_key` the same way (from the seed in the loaded firmware image, never hard-coded) and computes the MAC. | The faithful, LLE-correct path. Needs the whole secure-module channel first — large, but reusable. No key material enters the repo. |
| 2 (rejected) | Model `call_set_ind_key` in C++ (compute `ind_key` from a hard-coded seed) and skip `rmauth_sm.self`. | Fast, but it is HLE of a secure module and puts firmware key material in the repo — both against project rules. |

## Stages

Each stage ends green and independently reviewable.

- **A. Exercise the secure-module load.** The channel hardware (mailbox, IRQ 8/9) and the
  SELF-decrypt machinery already exist; no boot path loads a module, so the first task is a
  **trigger**: a test that drives the ARM `sbl_smsched` / `SceSblSmComm` path to load
  `rmauth_sm.self`, call command 1, read back a `generation`, and stop it — then fix each
  hardware gap the `0x500201` path surfaces (shared-buffer read into Cmep RAM, the module
  entering `0x0080B000`, the Bigmac keyring write at `0xe04e0380`). Acceptance: that
  round-trip test passes with real SELF authentication. Reusable for all ten `os0:/sm`
  modules.
- **B. `ind_key` derivation runs.** `call_set_ind_key(mediaId)` runs `rmauth_sm` command 2;
  the 32-byte key lands in the keyring slot. Acceptance: for a chosen media id the slot
  holds `AES-ECB(seed0, id) ‖ AES-ECB(seed1, id)`, checked against an independent
  computation in the test using the seed read from the firmware image (not committed).
- **C. The MAC challenge.** `SceSblSsMgr` `37DD5CBF` + `MsifComputeMediaMac` on both sides;
  the card model answers `0x48`/`0x49`/`0x4A`. Acceptance: the real driver runs
  `MsifAuthenticateMedia` against the emulated card with a **synthetic media id** and
  returns the `capacityExponent` (no `-201/-202`). No real card needed.
- **D. The certificate seam.** `--memory-card <file>` carries `{media id, certificate}`;
  present → `0x4B` returns it and `msif_check_mid` verifies; absent → refused as today.
  Acceptance: with no file, `MsproalInitializePro` stops at `msif_check_mid` (`-204`) after
  passing the MAC; the slot is still off, as on the console. End-to-end acceptance of a
  real card waits on the capture (a genuine `{id, certificate}`), out of scope here.

## Testability

Stages A–C need no real card: the media id is VitaEMU's to choose, and every secret is
derived. Stage D's refusal path is testable now; its acceptance path waits on the capture.
Tests read any firmware constant (the seed) from the loaded image at test time and never
commit it, matching the existing firmware-gated tests (`VITAEMU_FW_365`).

## Open questions

1. ~~The shared-buffer hand-off after message `0x101`~~ — resolved: it already runs during
   boot (`cmep_machine.cpp:66-67` wire IRQ 8/9; the console reaches the shell). The open
   part is only the `0x500201` load path, which no boot path triggers.
2. `SceSblSsMgr` `37DD5CBF` (ss_mgr export, in the DMAC5 family) encrypts an **8-byte**
   block, and `MsifComputeMediaMac` builds a CMAC on it with the `0x1b` reduction — both
   mark a **64-bit-block cipher**, so the `192` is a 3DES (triple-DES) key length. It runs
   through the DMAC5 keyslot engine, which VitaEMU already models for boot crypto, so the
   card side computes its MAC through that model rather than a fresh cipher. To settle
   before Stage C: which 24 bytes of the 32-byte `ind_key` form the 3DES key, the EDE key
   order, and the slot the driver and card both use — confirm against the `37DD5CBF`
   implementation, and let the real driver's own MAC be the oracle in an integration test.
3. The trigger for the Stage A test: drive `sbl_smsched` directly from a test, since nothing
   in the boot-to-shell path loads a secure module. Which kernel entry a test can reach it
   through is the first thing to settle.

## Implementation progress (2026-12-24)

On branch `hw-card-auth`, built with TDD, each increment tested against independent
reference vectors (Python `cryptography`: AES-ECB and CMAC-over-triple-DES) so the tests
are not circular with our own crypto:

- **Increment 1 (`75a23be`): the crypto.** `src/hw/board/card_auth.{h,cpp}`:
  `card_media_key(seed, mediaId)` (AES-128-ECB of the media id under each seed half, first 24
  bytes) and `card_media_mac(key24, message)` (CMAC/OMAC1 over triple-DES, 8-byte block, Rb =
  `0x1b` -- exactly `MsifComputeMediaMac`). No key material in the repo; the seed is passed in.
- **Increment 2 (`80668e6`): the MAC-challenge state machine.** `CardAuth` answers 0x48 (store
  host challenge), 0x49 (return identity + MAC over `card||hostChallenge`), 0x4A (accept the
  host's proof). The whole 64-byte 0x49 answer is checked against an independent vector.

Remaining:

- **Increment 3 (`8271027`, `62c16a5`): wired into the memory stick.** `set_card_authentication`
  makes a stick a genuine card (media id + shared seed); commands 0x48-0x4A enter a data phase
  and the `write_short_data` (0xC) / `read_short_data` (0x3) TPCs carry the challenge to and the
  answer from `CardAuth`, with 0x4B still refused. A packet-level test drives the whole exchange.
  An ordinary stick is unchanged. (Still to do in this increment: the `--memory-card` CLI seam,
  which needs the runtime seed below.)

Remaining, in order:

- **Increment 4 -- exercise the secure-module channel (Stage A), the gating dependency.** The
  driver's *first* auth step, `call_get_key_master_gen_no`, already goes through rmauth_sm in the
  secure module -- so a boot-with-card test reaches the unexercised `0x500201` load before it ever
  reaches 0x48. Bring that channel up first (the hardware -- mailbox, IRQ 8/9 -- is already there;
  the work is the load path and whatever gaps it surfaces).
- **Increment 5 -- the runtime seed + `--memory-card`.** Read the 32-byte shared seed from the
  decrypted `rmauth_sm.self` at load time (never built in), hand it to the card, and add
  `--memory-card`. Then the boot-with-card integration confirms the triple-DES key mapping against
  the real driver's own MAC.
- **Increment 6 -- the 0x4B certificate seam (Stage D).** Refuse until a captured `{id, cert}` is
  imported from a private local file.

~~Old increment 3 note (superseded):~~ The driver's
  short-data command is: `MsproalWriteMediaRegisters(23, transferSize)` (register 23 = size code:
  0=32B, 1=64B) -> `MsproalExecuteCommand(0x48)` (the command TPC -> `MemoryStick::run`) ->
  `Msproal{Write,Read}ShortData` carrying the payload through the **`write_short_data` (0xC)** /
  **`read_short_data` (0x3)** TPCs, which `MemoryStick` does not model yet (it refuses 0x48-0x4B
  in `run`). Add: an auth-capable `MemoryStick` (holds a `CardAuth` + seed/identity), handling
  of those two TPCs routed to `CardAuth`, and `--memory-card` to construct one. The seed is read
  at runtime from the decrypted `rmauth_sm.self`, never built in.
- **Increment 4 -- firmware integration (Stage A exercise + key-mapping confirmation).** Run the
  boot-with-card test (`kernel_refuses_memory_stick`'s path, with an auth card): the real driver
  reaches `call_set_ind_key`, which exercises the secure-module channel, then computes its MAC.
  Use that MAC as the oracle to confirm which 24 bytes of `ind_key` key the triple-DES and the
  EDE order. Then the 0x4B certificate seam (Stage D): refuse until a captured `{id, cert}` is
  imported.

## Findings while wiring the integration (2026-12-24)

Four discoveries that reshape the remaining plan:

1. **The secure-module channel already works -- Stage A is effectively done.** The passing
   `kernel_refuses_memory_stick` test boots the real 3.65 firmware with an ordinary stick and
   observes the refusal sequence `{power on, command 24, command 48, power off}`. The firmware
   reaches **command 0x48**. In `MsifAuthenticateMedia`, `call_get_key_master_gen_no` runs *before*
   the 0x48 write, and it goes through `invoke_rm_auth_secure_module` ->
   `SceSblSmCommForKernel_039C73B1` (loads rmauth_sm via the 0x500201 channel) ->
   `sceSblSmCommCallFunc(gMsifSmId, 1, ...)` -> `sceSblSmCommStopSm`. For the driver to reach the
   0x48 write, that whole channel round-trip must have returned >= 0. So the emulator already loads,
   runs (command 1), and stops rmauth_sm in the Cmep secure kernel today. Earlier "secure modules
   never run" notes are superseded. `call_set_ind_key` (command 2) uses the same channel, so it
   works too, and writes the real ind_key to the Bigmac keyslot that the emulator already models.

2. **The MAC key derivation is confirmed.** `rmauthCmd2SetupKey` (rmauth_sm.cpp:219) does
   `rmauthAes128CbcEncryptZeroIv(mgr, userKey, derivedKey, seed[0:16], 16)` then the same with
   `seed[16:32] -> derivedKey[16:32]`, i.e. AES-128-CBC with a zero IV over a single 16-byte block,
   which equals AES-128-ECB. `userKey` is the mediaId. So
   `ind_key[0:16] = AES-ECB(seed[0:16], mediaId)`, `ind_key[16:32] = AES-ECB(seed[16:32], mediaId)`
   -- exactly what `card_media_key` computes. The one still-unconfirmed hypothesis is the 3DES MAC
   key mapping (which 24 of the 32 ind_key bytes, and the EDE order); only the boot-with-card MAC
   oracle settles it.

3. **The seed's location is pinned.** `s_rmauthSeedTable` is at vaddr **0x80bba8** (module base
   0x80b000; comment at rmauth_sm.cpp:45), a 256-byte table whose first 32 bytes are the media-key
   seed. The decrypted module is a single LOAD segment (vaddr 0x80b000, filesz 0xcc0), so the seed
   is at **segment-relative offset 0xba8** -- i.e. `sce_decrypt(rmauth_sm.self)[0].data[0xba8:0xba8+32]`.
   In the sceutils `fs_dec/os0/sm/rmauth_sm.elf` the same bytes are at **file offset 0x1ba8**
   (LOAD p_offset 0x1000 + 0xba8), which gives a key-material-free cross-check: the seed VitaEMU
   extracts must equal `fs_dec` ELF[0x1ba8:+32]. (Seed BYTES are firmware key material: never
   committed, logged, or printed -- only the offset, a structural fact, is recorded.)

4. **Host-side SELF decryption exists.** `sce_decrypt(ByteSpan, const KeyStore&)` (firmware/sce.cpp)
   decrypts a SELF to its segments; `KeyStore::load_sceutils_dir` loads the keys. So the seed can be
   read at load time from the firmware the user already supplies to the emulator -- never built in.

**Revised remaining plan** (Stage A struck; the channel works):
- Increment 5 -- seed extraction: `rmauth_media_seed(module)` reads offset 0xba8; a firmware-gated
  test cross-checks it against `fs_dec` ELF[0x1ba8]. Then `--memory-card`: decrypt os0:/sm/rmauth_sm.self,
  extract the seed, attach a `CardAuth` card with it (+ the imported identity/cert).
- Increment 6 -- boot-with-card integration: boot the real firmware with the auth card and confirm
  it reaches and passes 0x49 (the MAC) and 0x4B (the cert). This is the MAC-mapping oracle: if the
  console's recomputed MAC rejects the card (-202), adjust the 3DES key mapping in `card_media_mac`
  until the real driver accepts it. Slow loop (~minutes/boot).

## Boot-with-card result: infrastructure proven, MAC value to match (2026-12-24)

Attached an authenticating card to the real 3.65 firmware (`attach_memory_card` on the machine;
seed from `rmauth_media_seed_from_self`, a synthetic media id, no certificate) and booted. The card
diagnostic sequence was **`power on | command 24 | command 48 | command 49`**, then the firmware
stopped. So the whole integration works end-to-end: the firmware runs `call_get_key_master_gen_no`
(secure-module channel), writes 0x48 (host challenge), and reads 0x49 (the card's response + MAC).
It then runs `call_set_ind_key` + `MsifComputeMediaMac`, the recomputed MAC did **not** equal the
card's (`mac != receivedMac` -> -202), and it aborted before 0x4a. (`tests/tests_skbl.cpp`
`kernel_memory_card_mac_handshake` now asserts the proven part: reaches 0x48 and 0x49, no panic.)

**Why the MAC differs is the one open problem.** Confirmed not-the-cause: the Bigmac AES-ECB/CBC
that derives `ind_key` uses plain `aes_ecb_encrypt`/`aes_cbc_encrypt` with no byte-swap
(bigmac.cpp:280,302), matching `card_media_key`; and the DMAC 3DES uses the same `des_encrypt` the
card uses (dmac.cpp:171). The subtlety: **`call_set_ind_key` (rmauth_sm cmd 2) and the
`SceSblSsMgrForDriver_37DD5CBF` MAC over keyslot 28 are exercised for the first time ever** -- the
ordinary-stick boot stops at the 0x48 refusal, so cmd 2 and the 3DES-CMAC path never ran before.
Either the card's MAC detail is off, or VitaEMU's first-time modeling of the cmd-2 keyslot-28 write
or of `37DD5CBF` (3DES over slot 28) is incomplete.

**Next step -- oracle, don't guess.** Instrument VitaEMU's keyslot-28 / `37DD5CBF` path to dump, on
one boot, the console's actual 3DES key (what cmd 2 wrote to slot 28), the 40-byte message, and the
MAC it computes. Compare against `card_media_mac` run on the same key+message. That reveals whether
the console side is self-consistent and exactly where the card diverges (key bytes/order, message,
chaining, or output order). Then fix `card_media_mac` (and/or `card_media_key`) to match and
re-boot to confirm it reaches 0x4a. Only after that does the 0x4b certificate (needing the captured
real card) gate full acceptance.

## RESOLVED: the card passes the MAC on real firmware (2026-12-24)

(Corrected below: passing the MAC is not being accepted.)

The earlier "MAC value to match" section is superseded. The MAC was never wrong -- the panic after
0x49 was a VitaEMU hardware gap, and once fixed the MAC matched on the first try.

Root cause: `set_ind_key` (rmauth_sm cmd 2) derives `ind_key` and then DMA-copies it (Bigmac
function 0x2080, a plain copy) straight into the DMAC5 keyring at 0xE04E0380 -- keyslot 28, a
memory-mapped *device* (`DmaKeyring`), not RAM. VitaEMU's Bigmac copy wrote RAM only
(`bus_.write_block`), so it refused the device destination and stopped ("bigmac bus error ... not
all memory", pc 0x0080b85e). This path had never run before: the ordinary-stick boot stops at the
0x48 refusal, so cmd 2 was exercised for the first time by card auth.

Fix (committed): `Bigmac::store` now falls back to word writes through the bus when `write_block`
fails, so a device destination (the keyring) receives the copy; and a new `Bus::maps(addr, size)`
pre-check validates the whole destination is within one mapping (RAM or one device) before any
write, preserving the "no partial work before a stop" invariant (a regression in
`bigmac_review_fixes` caught the need). Unit test `bigmac_copy_to_dma_keyring` pins it.

Result -- boot with the authenticating card now runs
`power on | command 24 | command 48 | command 49 | command 4a | command 20 | command 20 | command 20`.
Reaching **0x4a** means the console ran `call_set_ind_key` (populating keyslot 28 via the fixed
path), recomputed the MAC with `MsifComputeMediaMac`, and it **equalled the card's MAC** -- so it
wrote back its proof and accepted the card, then began reading data (0x20). So `card_media_key`
(AES-ECB halves) and `card_media_mac` (CMAC over 3DES-192 with `ind_key[0:24]`) were correct as
written; the 3DES mapping hypothesis is confirmed by the real driver. Test:
`kernel_memory_card_authenticates`.

## Correction: the certificate, and which kind of stick asks for it (2026-12-24)

The section above, and the message of commit 8d551dc, say the card was accepted. It was not shown.
The card still called itself an ordinary PRO stick, and `MsproalInitializePro` asks for the
certificate only from the extended kind (mediaType 0x100) with a capacity that is not 0. An ordinary
one that passes the MAC goes on to its FAT volume, with no certificate. That is a way round the check
this design says must hold, so it is closed: a card is now always the extended kind, and its capacity
must fit its file.

With that the real 3.65 kernel does what stage D predicts: 24, 48, 49, 4a, 20, 20, **4b**, power off.

Built since: `Fat16Volume::read_file`; `rmauth_seed_from_emmc`, which reads the seed from the os0 of
the console that is run; `CardAuth::from_file`; and `--memory-card <file>` beside `--memory-stick`.

Left:
- A genuine `{media id, parameters, capacity, certificate}`. Reading it off the kit needs a method that
  is safe for a shared kit. A sweep of its memory is not: one made it panic.
- Writes: done after this was written (`0x21`). The driver's own programs run on the model, but no console
  has written to the card yet, as that takes an accepted one. Formatting (`0x10`) and the power class
  (`0x16`) are not modelled and stop the run.
