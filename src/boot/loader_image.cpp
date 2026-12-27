#include "boot/loader_image.h"

#include <algorithm>

#include "crypto/crypto.h"
#include "firmware/sce.h"
#include "firmware/slsk.h"

namespace vitaemu {

namespace {

constexpr std::size_t kAuthSize = 0x1E0;  // six seeds, stored HMAC, signature
constexpr std::size_t kStoredHmacAt = 0xC0, kSignatureAt = 0xE0;
constexpr std::size_t kHeaderStruct = 0x40, kPolicySize = 0x90;

const std::uint8_t kSignaturePrefix[18] = {0x30, 0x30, 0x30, 0x0C, 0x06, 0x08, 0x2A, 0x86, 0x48,
                                           0x86, 0xF7, 0x0D, 0x02, 0x09, 0x05, 0x00, 0x04, 0x20};

Bytes span_bytes(ByteSpan s) { return {s.begin(), s.end()}; }

void check_size(const Bytes& b, std::size_t size, const char* what) {
    if (b.size() != size)
        throw std::invalid_argument(std::string("loader key material: ") + what + " has the wrong size");
}

void check_keys(const LoaderKeys& k) {
    check_size(k.seed_slot8, 32, "slot 8 seed");
    check_size(k.iv_layer_slot8, 16, "slot 8 layer IV");
    check_size(k.seed_slot20, 32, "slot 0x20 seed");
    check_size(k.slot_344, 32, "slot 0x344");
    check_size(k.iv_stored_hmac, 16, "stored HMAC IV");
    check_size(k.iv_body, 16, "body IV");
}

// The image with first_loader's limits applied, and where its authentication block is.
struct Shape {
    SlskHeader header;
    std::size_t auth;  // offset of the authentication block
};

Shape shape_of(ByteSpan image) {
    Shape s{};
    try {
        s.header = parse_slsk(image);
        check_first_loader_limits(s.header);
    } catch (const FormatError& e) {
        throw Stage0Error(Stage0Step::Header, e.what());
    }
    s.auth = s.header.image_size - kAuthSize;
    return s;
}

Bytes layer(ByteSpan image, ByteSpan slot8, bool encrypt, const Bytes& iv) {
    if (slot8.size() != 32)
        throw std::invalid_argument("slot 8 must be 32 bytes");
    const Shape s = shape_of(image);
    const std::size_t size = s.header.decoded_size + kAuthSize;
    Bytes out = span_bytes(image);
    const ByteSpan region = sub(image, s.auth, size);
    const Bytes done =
        encrypt ? aes_cbc_encrypt(slot8.first(16), iv, region) : aes_cbc_decrypt(slot8.first(16), iv, region);
    std::ranges::copy(done, out.begin() + static_cast<std::ptrdiff_t>(s.auth));
    return out;
}

// The layer IV travels with the slot 8 value so personalise() needs no key file:
// derive_slot8 returns 32 key bytes followed by the 16 IV bytes.
struct Slot8 {
    ByteSpan key;
    Bytes iv;
};
Slot8 split_slot8(ByteSpan slot8) {
    if (slot8.size() != 48)
        throw std::invalid_argument("slot 8 value must come from derive_slot8");
    return Slot8{slot8.first(32), span_bytes(slot8.subspan(32))};
}

Bytes reversed(ByteSpan b) { return {b.rbegin(), b.rend()}; }

}  // namespace

const char* step_name(Stage0Step step) {
    switch (step) {
    case Stage0Step::Header: return "header limits";
    case Stage0Step::Layer: return "console layer";
    case Stage0Step::Signature: return "header signature";
    case Stage0Step::LoaderKey: return "loader key";
    case Stage0Step::BodyHmac: return "body HMAC";
    case Stage0Step::Body: return "body digest";
    }
    return "unknown";
}

Stage0Error::Stage0Error(Stage0Step s, const std::string& what)
    : std::runtime_error(std::string("stage 0, step ") + std::to_string(static_cast<int>(s)) + " (" + step_name(s) +
                         "): " + what),
      step(s) {}

ByteSpan loader_signature_prefix() { return kSignaturePrefix; }

LoaderKeys loader_keys_from(const KeysPage& page) {
    LoaderKeys k;
    k.seed_slot8 = page.seed_slot8();
    k.iv_layer_slot8 = page.iv_layer_slot8();
    k.seed_slot20 = page.seed_slot20();
    k.slot_344 = page.rom_slot(0x344);
    for (int set = 0; set < 2; set++) {
        for (unsigned rev = 0; rev < 6; rev++)
            k.slot_208[set][rev] = page.common_slot(set, 0x208 + rev);
    }
    for (unsigned rev = 0; rev < 6; rev++)
        k.iv_loader_key[rev] = page.iv_loader_key(rev);
    for (unsigned i = 0; i < 5; i++)
        k.iv_aux_key[i] = page.iv_aux_key(i);
    k.iv_stored_hmac = page.iv_stored_hmac();
    k.iv_body = page.iv_body();
    for (unsigned i = 0; i < 16 && i < page.rsa_modulus_count(); i++)
        k.rsa_moduli.push_back(page.rsa_modulus(i));
    return k;
}

SmiKeys smi_keys_from(const KeysPage& page) {
    return SmiKeys{page.smi_outer_seed(), page.smi_outer_key_iv(), page.smi_outer_iv(),
                   page.smi_inner_seed(), page.smi_inner_key_iv(), page.smi_inner_iv()};
}

Bytes derive_slot8(ByteSpan slot206, const LoaderKeys& keys) {
    check_keys(keys);
    if (slot206.size() != 32)
        throw std::invalid_argument("slot 0x206 must be 32 bytes");
    Bytes out = aes_ecb_encrypt(slot206, keys.seed_slot8);
    out.insert(out.end(), keys.iv_layer_slot8.begin(), keys.iv_layer_slot8.end());
    return out;
}

Bytes personalise(ByteSpan enc_image, ByteSpan slot8) {
    const Slot8 s = split_slot8(slot8);
    return layer(enc_image, s.key, true, s.iv);
}

Bytes depersonalise(ByteSpan enp_image, ByteSpan slot8) {
    const Slot8 s = split_slot8(slot8);
    return layer(enp_image, s.key, false, s.iv);
}

LoadedLoader load_loader(ByteSpan enp_image, ByteSpan slot206, const LoaderKeys& keys) {
    check_keys(keys);
    const Shape shape = shape_of(enp_image);  // step 2
    const SlskHeader& h = shape.header;
    LoadedLoader out;
    out.key_revision = h.key_index;
    out.signature_revision = h.signing_key_index;

    // Step 3: the console's layer.
    const Bytes slot8 = derive_slot8(slot206, keys);
    Bytes image;
    try {
        image = depersonalise(enp_image, slot8);
    } catch (const FormatError& e) {
        throw Stage0Error(Stage0Step::Layer, e.what());
    }
    out.keyring[8] = KeyringSlot{Bytes(slot8.begin(), slot8.begin() + 32), true};
    const ByteSpan auth = sub(image, shape.auth, kAuthSize);
    const ByteSpan body = sub(image, h.image_size, h.decoded_size);

    // Step 4: HMAC of the header, checked against the RSA signature.
    const Bytes slot20 = aes_ecb_encrypt(keys.slot_344, keys.seed_slot20);
    if (h.signing_key_index >= keys.rsa_moduli.size() || keys.rsa_moduli[h.signing_key_index].size() != 256) {
        throw Stage0Error(Stage0Step::Signature,
                          "the key file has no RSA key for signature revision " + std::to_string(h.signing_key_index));
    }
    const ByteSpan signed_part = sub(image, 0, h.image_size - 0x100);
    const ByteSpan signature = auth.subspan(kSignatureAt, 0x100);
    const Bytes& modulus = keys.rsa_moduli[h.signing_key_index];
    for (int width : {32, 16}) {
        const Bytes digest = hmac_sha256(ByteSpan(slot20).first(width), signed_part);
        Bytes expected(256, 0xFF);
        expected[0] = 0;
        expected[1] = 1;
        expected[0xCD] = 0;
        std::ranges::copy(kSignaturePrefix, expected.begin() + 0xCE);
        std::ranges::copy(digest, expected.begin() + 0xE0);
        // The Cmep's bignum unit takes numbers least significant byte first, and Sony's
        // images and the published keys are stored that way. The big-endian form is
        // accepted too, for key files that hold the modulus the other way round.
        for (bool little : {true, false}) {
            Bytes block;
            try {
                block = rsa_public(RsaPublicKey{little ? reversed(modulus) : modulus, 65537},
                                   little ? reversed(signature) : span_bytes(signature));
            } catch (const std::invalid_argument&) {
                continue;  // not a usable modulus this way round, or a signature above it
            }
            if (block == expected) {
                out.hmac_key_bytes = width;
                out.rsa_byte_order = little ? "little-endian" : "big-endian";
                break;
            }
        }
        if (out.hmac_key_bytes != 0)
            break;
    }
    if (out.hmac_key_bytes == 0) {
        throw Stage0Error(
            Stage0Step::Signature,
            "the header signature does not match (tried HMAC keys of 32 and 16 bytes and both "
            "byte orders of the RSA key and signature); the image is damaged, was personalised for another "
            "console, or the key file's slot 0x344, seed or RSA key is wrong");
    }
    out.keyring[0x20] = KeyringSlot{slot20, true};
    const ByteSpan hmac_key = ByteSpan(slot20).first(out.hmac_key_bytes);

    // Steps 5 and 6: derive the loader key under each published set of slot 0x208+rev
    // and keep the one that makes the stored body HMAC match.
    const Bytes body_hmac = hmac_sha256(hmac_key, body);
    bool any_master = false;
    Bytes slot_a;
    for (int set = 0; set < 2 && out.slot208_set < 0; set++) {
        const Bytes& master = keys.slot_208[set][h.key_index];
        if (master.size() != 32 || keys.iv_loader_key[h.key_index].size() != 16)
            continue;
        any_master = true;
        const Bytes candidate = aes_cbc_decrypt(master, keys.iv_loader_key[h.key_index], auth.first(32));
        const Bytes stored = aes_cbc_decrypt(candidate, keys.iv_stored_hmac, auth.subspan(kStoredHmacAt, 32));
        if (stored == body_hmac) {
            out.slot208_set = set;
            slot_a = candidate;
        }
    }
    if (!any_master) {
        throw Stage0Error(Stage0Step::LoaderKey,
                          "the key file has no slot 0x208+revision or loader key IV for key "
                          "revision " +
                              std::to_string(h.key_index));
    }
    if (out.slot208_set < 0) {
        throw Stage0Error(Stage0Step::BodyHmac,
                          "the body does not match its stored HMAC under either published set of slots "
                          "0x208-0x20D; the body is damaged or those slots are wrong in the key file");
    }
    out.keyring[0xA] = KeyringSlot{slot_a, true};
    for (unsigned i = 0; i < 5; i++) {
        if (keys.iv_aux_key[i].size() != 16)
            continue;  // left out rather than guessed
        out.keyring[0xB + i] = KeyringSlot{aes_cbc_decrypt(keys.slot_208[out.slot208_set][h.key_index],
                                                           keys.iv_aux_key[i], auth.subspan(32 * (i + 1), 32)),
                                           false};
    }

    // Step 7: decrypt. The digest check is ours; first_loader has none.
    out.body = aes_cbc_decrypt(ByteSpan(slot_a).first(16), keys.iv_body, body);
    const Bytes digest = sha256(out.body);
    if (!std::equal(digest.begin(), digest.end(), image.begin() + 0x20)) {
        throw Stage0Error(Stage0Step::Body,
                          "the decrypted body does not match the digest in the header; the body "
                          "IV in the key file is wrong");
    }

    out.protect_commands = {0x1C1E0008, 0x1C1F0009, 0x1C1F0206, 0x1C1F0207, 0x1C1F0344};
    for (std::uint32_t i = 0; i < 128; i++)
        out.protect_commands.push_back(0x10000700 | i);
    for (std::uint32_t i = 0; i < 6; i++)
        out.protect_commands.push_back(0x1C1F0208 + i);
    out.protect_commands.push_back(0x1C1F0020);
    out.protect_after_policy = {0x1C1F000A};
    out.key_policy = span_bytes(sub(image, kHeaderStruct + h.first_part_size, kPolicySize + h.second_part_size));
    return out;
}

std::vector<std::uint32_t> key_policy_commands(ByteSpan key_policy) {
    // psp2 security/first_loader/boot.c, applyKeyPolicy.
    if (key_policy.size() < kPolicySize)
        throw FormatError("key policy block is shorter than 0x90 bytes");
    std::vector<std::uint32_t> out;
    const auto lock = [&](std::uint32_t bank, std::uint32_t i) { out.push_back(0x1C1F0000u | bank << 8 | i); };
    const auto bit = [&](std::size_t bitmap, std::uint32_t i) { return (key_policy[bitmap + i / 8] >> (i % 8)) & 1; };
    const std::uint32_t bank2 = rd32(key_policy, 0);
    const std::uint32_t bank6 = rd32(key_policy, 4);
    for (std::uint32_t i = 0; i < 24; i++) {
        if ((bank2 >> i) & 1)
            lock(2, i);
    }
    for (std::uint32_t i = 0; i < 8; i++) {
        if ((bank6 >> i) & 1)
            lock(6, i);
    }
    // Bitmaps: bank 0 at 0x10, 1 at 0x20, 3 at 0x30, 4 at 0x50, 5 at 0x60, 7 at 0x70.
    for (std::uint32_t i = 0; i < 128; i++) {
        if (bit(0x10, i) && i != 10)
            lock(0, i);
        if (bit(0x20, i))
            lock(1, i);
        if (bit(0x50, i))
            lock(4, i);
        if (bit(0x60, i))
            lock(5, i);
    }
    for (std::uint32_t i = 0; i < 256; i++) {
        if (bit(0x30, i))
            lock(3, i);
        if (bit(0x70, i))
            lock(7, i);
    }
    // Records: the permissions a slot keeps. Flag bit n names permission bit kept[n].
    static constexpr unsigned kept[8] = {28, 27, 26, 20, 19, 18, 17, 16};
    const ByteSpan records = key_policy.subspan(kPolicySize);
    for (std::size_t offset = 0; offset + 2 < records.size(); offset += 3) {
        const std::uint32_t slot = rd16(records, offset);
        if (slot == 0xFFFF)
            break;
        if (slot == 10)
            continue;
        std::uint32_t permissions = 0;
        for (unsigned i = 0; i < 8; i++) {
            if ((records[offset + 2] >> i) & 1)
                permissions |= 1u << kept[i];
        }
        out.push_back((~permissions & 0x1C1F0000u) | slot);
    }
    return out;
}

}  // namespace vitaemu
