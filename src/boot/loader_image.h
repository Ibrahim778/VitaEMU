// What the Cmep's first loader does to a loader image (second_loader, secure_kernel),
// done by host code. Every step follows psp2 security/first_loader/boot.c:
// checkSecondLoaderHeader, prepareSecondLoaderKeys, verifySecondLoaderSignature,
// verifySecondLoaderPayload, processSecondLoader.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "console/idstorage.h"
#include "firmware/keys_page.h"

namespace vitaemu {

// The key material first_loader uses. In real use it comes from the user's key file.
struct LoaderKeys {
    Bytes seed_slot8, iv_layer_slot8;              // per-console layer
    Bytes seed_slot20, slot_344;                   // HMAC key
    std::array<std::array<Bytes, 6>, 2> slot_208;  // [published set][key revision]
    std::array<Bytes, 6> iv_loader_key;            // slot 0xA, by key revision
    std::array<Bytes, 5> iv_aux_key;               // slots 0xB-0xF
    Bytes iv_stored_hmac, iv_body;
    std::vector<Bytes> rsa_moduli;  // index = signature key revision
};
LoaderKeys loader_keys_from(const KeysPage& page);
SmiKeys smi_keys_from(const KeysPage& page);

// Slot 8: the key of a console's own layer, from its slot 0x206.
Bytes derive_slot8(ByteSpan slot206, const LoaderKeys& keys);
// Adds or removes the per-console layer: .enc <-> .enp.
Bytes personalise(ByteSpan enc_image, ByteSpan slot8);
Bytes depersonalise(ByteSpan enp_image, ByteSpan slot8);

// The check that failed. The numbers match the steps in the milestone 2 design.
enum class Stage0Step { Header = 2, Layer = 3, Signature = 4, LoaderKey = 5, BodyHmac = 6, Body = 7 };
const char* step_name(Stage0Step step);

class Stage0Error : public std::runtime_error {
public:
    Stage0Error(Stage0Step step, const std::string& what);
    Stage0Step step;
};

struct KeyringSlot {
    Bytes value;
    bool verified = false;  // a check on the image depends on this value being right
};

struct LoadedLoader {  // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
    Bytes body;        // the loader's code
    std::uint16_t key_revision = 0, signature_revision = 0;
    int slot208_set = -1;        // which published set of slots 0x208-0x20D matched
    int hmac_key_bytes = 0;      // how much of slot 0x20 keys the HMAC: 32 or 16
    std::string rsa_byte_order;  // of the modulus and signature: "little-endian" (Sony's) or "big-endian"
    // Slots 8, 0x20 and 0xA-0xF as first_loader leaves them.
    std::map<std::uint32_t, KeyringSlot> keyring;
    // The words first_loader writes to the keyring's control register, in order:
    // protection mask in the high half, slot in the low half.
    std::vector<std::uint32_t> protect_commands;
    // The image's key policy block and its records, which first_loader applies after
    // the commands above. Not interpreted here.
    Bytes key_policy;
    // What first_loader writes after applying the policy: the lock on slot 0xA, once
    // the body has been decrypted with it.
    std::vector<std::uint32_t> protect_after_policy;
};

// Runs first_loader's checks on an .enp image for the console whose slot 0x206 is
// given, and returns the loader. Throws Stage0Error naming the check that failed.
LoadedLoader load_loader(ByteSpan enp_image, ByteSpan slot206, const LoaderKeys& keys);

// The words first_loader writes to the keyring's control register for an image's key
// policy (LoadedLoader::key_policy), in its order. The block is two 32-bit bitmaps
// (slots 0x200-0x217, 0x600-0x607), 8 unused bytes, then byte bitmaps for slots
// 0x000-0x07F, 0x100-0x17F, 0x300-0x3FF, 0x400-0x47F, 0x500-0x57F and 0x700-0x7FF:
// a set bit locks the slot completely. After the 0x90-byte block come 3-byte records,
// a slot and the permissions it keeps, ended by slot 0xFFFF. Slot 0xA is never
// touched: it is locked after the body has been decrypted. Throws FormatError for a
// block shorter than 0x90 bytes.
std::vector<std::uint32_t> key_policy_commands(ByteSpan key_policy);

// The 18 bytes before the digest in a loader signature: a DigestInfo naming HMAC-SHA256.
ByteSpan loader_signature_prefix();

}  // namespace vitaemu
