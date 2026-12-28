#include "boot/image_constants.h"

#include <format>
#include <string>

#include "common/numbers.h"
#include "crypto/crypto.h"

namespace vitaemu {
namespace {

Bytes take(ByteSpan body, const KnownImage& image, std::string_view name, std::uint32_t size) {
    for (const ImageConstantEntry& e : image.entries) {
        if (e.name != name)
            continue;
        if (e.size != size || std::uint64_t{e.offset} + e.size > body.size()) {
            throw FormatError(
                std::format("constants table for {}: entry {} does not fit the image", image.label, name));
        }
        return {body.begin() + e.offset, body.begin() + e.offset + e.size};
    }
    throw FormatError(std::format("constants table for {}: no entry {}", image.label, name));
}

}  // namespace

const std::vector<KnownImage>& known_second_loaders() {
    // Offsets found by comparing psp2's source tables with the user's decrypted image
    // (a development script outside the repository); see docs/boot/key-material.md.
    static const std::vector<KnownImage> table = {
        // Retail 3.74 (build 571880). The 3.74 loader moved the IdStorage seed
        // and SNVS material relative to the 3.65 layout; the primary and
        // fallback SNVS seed tables share the same first 0x60 bytes here.
        {"4ed1fe994f501171012704343ae64a1118aa52bf171e911116b752cd3a9e06b9",
         "3.74 retail",
         {{"slot204_seed", 0xC24C, 16}, {"snvs_seeds", 0xC9C0, 0x60}, {"snvs_iv", 0xCA40, 16}}},
        {"d76d163e05dfdbf48024b6bd52a474949da3a06a166864cc40d49cb98dcf275b",
         "3.65 TOOL",
         // The 0x60-byte seed table also appears, byte for byte, at 0xC990; either copy serves.
         {{"slot204_seed", 0xC194, 16}, {"snvs_seeds", 0xC900, 0x60}, {"snvs_iv", 0xC980, 16}}},
        // At the same places. The loader takes the data of a console made from them, and refuses it when
        // either seed was read 4 bytes further on.
        {"d88a8abcd3b5c150ecb32a02035770e93b299422fab0803a92823c9f87dd32eb",
         "3.60",
         {{"slot204_seed", 0xC194, 16}, {"snvs_seeds", 0xC900, 0x60}, {"snvs_iv", 0xC980, 16}}},
        // The consumer firmware for the same kits (build 570052). It differs in its version text and some
        // data; these are the same, at the same places.
        {"0fc24e0b9ce0dfd6d0436e9eeff32c09aa85fc7b3e792bd96ed8d42145c95bb6",
         "3.65 CEX for TOOL",
         {{"slot204_seed", 0xC194, 16}, {"snvs_seeds", 0xC900, 0x60}, {"snvs_iv", 0xC980, 16}}},
    };
    return table;
}

ConsoleSeeds console_seeds_from(ByteSpan body) { return console_seeds_from(body, known_second_loaders()); }

ConsoleSeeds console_seeds_from(ByteSpan body, const std::vector<KnownImage>& table) {
    const std::string hash = hex_text(sha256(body));
    for (const KnownImage& image : table) {
        if (hash != image.sha256_hex)
            continue;
        ConsoleSeeds seeds;
        seeds.slot204_seed = take(body, image, "slot204_seed", 16);
        seeds.snvs_seeds = take(body, image, "snvs_seeds", 0x60);
        seeds.snvs_iv = take(body, image, "snvs_iv", 16);
        return seeds;
    }
    throw FormatError("second_loader " + hash +
                      " is not a known build: the emulator does not know where this image keeps the "
                      "constants a console's data is derived from");
}

}  // namespace vitaemu
