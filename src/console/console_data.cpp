#include "console/console_data.h"

#include <algorithm>
#include <cstring>

#include "console/console.h"
#include "crypto/crypto.h"

namespace vitaemu {
namespace {

constexpr std::size_t kMacOffset = 0xD8;

Bytes xts_tweak(std::uint32_t index) {
    Bytes tweak(16, 0);
    const std::uint64_t value = std::uint64_t{index} << 1;
    for (int i = 0; i < 8; i++)
        tweak[i] = static_cast<std::uint8_t>(value >> (8 * i));
    return tweak;
}

Bytes management_mac(ByteSpan first16, const DerivedConsoleKeys& keys) {
    Bytes input(64, 0);
    std::copy(first16.begin(), first16.begin() + 16, input.begin());
    return aes_cmac(ByteSpan(keys.snvs_cmac).first(16), input);
}

Bytes leaf_bytes(const Console& console, std::uint16_t id) {
    const auto leaf = console.idstorage().leaf(id);
    return leaf ? *leaf : Bytes(kLeafSize, 0);
}

Bytes openpsid_section(const Console& console) {
    Bytes joined = leaf_bytes(console, kOpenPsIdLeaf);
    const Bytes next = leaf_bytes(console, kOpenPsIdLeaf + 1);
    joined.insert(joined.end(), next.begin(), next.end());
    return Bytes(joined.begin() + kOpenPsIdOffset, joined.begin() + kOpenPsIdOffset + kLeafSectionSize);
}

Bytes pscode_section(const Console& console) {
    const Bytes leaf = leaf_bytes(console, kPsCodeLeaf);
    return Bytes(leaf.begin() + kPsCodeOffset, leaf.begin() + kPsCodeOffset + kLeafSectionSize);
}

}  // namespace

DerivedConsoleKeys derive_console_keys(const Console& console, const ConsoleSeeds& seeds) {
    if (seeds.slot204_seed.size() != 16 || seeds.snvs_seeds.size() != 0x60 || seeds.snvs_iv.size() != 16)
        throw std::invalid_argument("console seeds have the wrong sizes");
    DerivedConsoleKeys keys;
    // Stand-in: Bigmac function 0x10000001 carries a key-size field of 0 whose meaning
    // is not documented. AES-128 with the first half of slot 0x204 is assumed, here
    // and in the Bigmac model, so a generated console agrees with itself.
    keys.leaf_mac_key = bigmac_derive_slot(console.slot(0x204), seeds.slot204_seed);
    const Bytes all = aes_cbc_encrypt(console.slot(0x216), seeds.snvs_iv, seeds.snvs_seeds);
    keys.snvs_data.assign(all.begin(), all.begin() + 32);
    keys.snvs_tweak.assign(all.begin() + 32, all.begin() + 64);
    keys.snvs_cmac.assign(all.begin() + 64, all.begin() + 96);
    return keys;
}

Bytes build_leaf_section(ByteSpan first16, const Console& console, const DerivedConsoleKeys& keys) {
    if (first16.size() != 16)
        throw std::invalid_argument("a leaf section starts with 16 bytes of identity");
    Bytes section(kLeafSectionSize, 0);
    std::copy(first16.begin(), first16.end(), section.begin());
    const Bytes mac =
        aes_ecb_encrypt(keys.leaf_mac_key, aes_cmac(console.slot(0x212), ByteSpan(section).first(kMacOffset)));
    std::copy(mac.begin(), mac.end(), section.begin() + kMacOffset);
    return section;
}

bool verify_leaf_section(ByteSpan section, const Console& console, const DerivedConsoleKeys& keys) {
    if (section.size() != kLeafSectionSize)
        return false;
    const Bytes computed = aes_cmac(console.slot(0x212), section.first(kMacOffset));
    const Bytes stored = aes_ecb_decrypt(keys.leaf_mac_key, section.subspan(kMacOffset, 16));
    return computed == stored;
}

Bytes seal_snvs_sector(std::uint32_t index, ByteSpan plain32, const DerivedConsoleKeys& keys) {
    if (plain32.size() != kSnvsSectorSize)
        throw std::invalid_argument("an SNVS sector is 32 bytes");
    return aes_xts128_encrypt(ByteSpan(keys.snvs_data).first(16), ByteSpan(keys.snvs_tweak).first(16), xts_tweak(index),
                              plain32);
}

Bytes open_snvs_sector(std::uint32_t index, ByteSpan stored32, const DerivedConsoleKeys& keys) {
    if (stored32.size() != kSnvsSectorSize)
        throw std::invalid_argument("an SNVS sector is 32 bytes");
    return aes_xts128_decrypt(ByteSpan(keys.snvs_data).first(16), ByteSpan(keys.snvs_tweak).first(16), xts_tweak(index),
                              stored32);
}

Bytes seal_snvs_management(std::uint32_t flags, std::uint32_t status, const DerivedConsoleKeys& keys) {
    // Bytes 0-7 are not read by second_loader (a magic and a version on a real console,
    // values unknown) and stay zero.
    Bytes plain(kSnvsSectorSize, 0);
    wr32(plain, 8, flags);
    wr32(plain, 12, status);
    const Bytes mac = management_mac(ByteSpan(plain).first(16), keys);
    std::copy(mac.begin(), mac.end(), plain.begin() + 16);
    return seal_snvs_sector(0, plain, keys);
}

bool snvs_management_ok(ByteSpan stored32, const DerivedConsoleKeys& keys) {
    if (stored32.size() != kSnvsSectorSize)
        return false;
    const Bytes plain = open_snvs_sector(0, stored32, keys);
    return management_mac(ByteSpan(plain).first(16), keys) == Bytes(plain.begin() + 16, plain.end());
}

void seal_console_data(Console& console, const ConsoleSeeds& seeds, std::uint32_t firmware_version,
                       const std::map<std::uint32_t, std::uint32_t>& packages, ByteSpan boot_digest) {
    const DerivedConsoleKeys keys = derive_console_keys(console, seeds);
    if (!boot_digest.empty() && boot_digest.size() != kSnvsSectorSize)
        throw std::invalid_argument("the boot banks' digest is a SHA-256");

    const Bytes pscode = build_leaf_section(console.ps_code(), console, keys);
    Bytes leaf44(kLeafSize, 0);
    std::copy(pscode.begin(), pscode.end(), leaf44.begin() + kPsCodeOffset);
    console.idstorage().set_leaf(kPsCodeLeaf, leaf44);

    // The OpenPSID section starts in one leaf and ends in the next.
    const Bytes openpsid = build_leaf_section(console.open_psid(), console, keys);
    Bytes joined(2 * kLeafSize, 0);
    std::copy(openpsid.begin(), openpsid.end(), joined.begin() + kOpenPsIdOffset);
    console.idstorage().set_leaf(kOpenPsIdLeaf, ByteSpan(joined).first(kLeafSize));
    console.idstorage().set_leaf(kOpenPsIdLeaf + 1, ByteSpan(joined).subspan(kLeafSize));

    Bytes& nvs = console.nvs();
    const Bytes management = seal_snvs_management(0, 0, keys);
    std::copy(management.begin(), management.end(), nvs.begin());
    // Sector 1: the version of each boot bank and each os0 bank, which an installation fills
    // all four. The sectors after it are what an updater starts with, all "unset", and then the
    // versions of the other packages, and the digest of each boot bank.
    constexpr std::uint32_t kUnset = 0xDEADBEEF, kLastSector = 20, kBankDigests = 5;
    constexpr struct {
        std::uint32_t package, sector, offset;
    } kPlaces[] = {{0x0A, 2, 0},  {0x08, 2, 4}, {0x0C, 2, 8},
                   {0x0B, 2, 12}, {0x17, 3, 8}, {0x18, 3, 12}};  // vs0, syscon, motion, CP, sa0, pd0
    constexpr std::uint32_t kPd0 = 0x18;
    for (std::uint32_t sector = 1; sector <= kLastSector; sector++) {
        Bytes plain(kSnvsSectorSize, 0);
        for (std::size_t i = 0; i < 8; i++)
            wr32(plain, i * 4, sector == 1 && i < 4 ? firmware_version : kUnset);
        for (const auto& place : kPlaces)
            if (place.sector == sector && packages.contains(place.package))
                wr32(plain, place.offset, packages.at(place.package));
        if (sector == 4 && packages.contains(kPd0))
            wr32(plain, 8, 0);  // the version of what later packages change on pd0
        if ((sector == kBankDigests || sector == kBankDigests + 1) && !boot_digest.empty())
            plain.assign(boot_digest.begin(), boot_digest.end());
        const Bytes sealed = seal_snvs_sector(sector, plain, keys);
        std::copy(sealed.begin(), sealed.end(), nvs.begin() + sector * kSnvsSectorSize);
    }
    if (!console.qa_record().empty()) {
        const Bytes sealed = seal_snvs_sector(kQaRecordSector, console.qa_record(), keys);
        std::copy(sealed.begin(), sealed.end(), nvs.begin() + kQaRecordSector * kSnvsSectorSize);
    }
}

ConsoleDataReport verify_console_data(const Console& console, const ConsoleSeeds& seeds) {
    const DerivedConsoleKeys keys = derive_console_keys(console, seeds);
    ConsoleDataReport report;
    report.pscode_ok = verify_leaf_section(pscode_section(console), console, keys);
    report.openpsid_ok = verify_leaf_section(openpsid_section(console), console, keys);
    const ByteSpan nvs(console.nvs());
    report.snvs_management_ok = snvs_management_ok(nvs.first(kSnvsSectorSize), keys);
    report.os_version = rd32(open_snvs_sector(1, nvs.subspan(kSnvsSectorSize, kSnvsSectorSize), keys), 0);
    return report;
}

}  // namespace vitaemu
