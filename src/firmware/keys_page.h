// Key material from the psdevwiki "Keys" page, saved by the user as wikitext. Read at
// run time; nothing from it is compiled in, logged, or put in an error message.
// docs/boot/key-material.md lists the headings this reads.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

// Syscon handshake keys. A field the page does not give is empty.
struct SysconKeyset {
    Bytes key_a, key_b, master, data;
};

class KeysPage {  // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
public:
    // Throws KeyError when the file is missing or is not the page's wikitext.
    static KeysPage load(const std::filesystem::path& file);
    static KeysPage parse(std::string_view wikitext);

    // Every accessor throws KeyError naming the item and its page section when the
    // page does not hold it at the expected length.

    // Slots 0x208-0x20D. Set 0 is the page's "Type 2", set 1 its "Type 3".
    const Bytes& common_slot(int set, std::uint32_t slot) const;
    const Bytes& rom_slot(std::uint32_t slot) const;  // 0x300-0x3FF, 32 bytes
    std::size_t rom_slot_count() const;
    const Bytes& slot_605() const;
    const Bytes& rsa_modulus(unsigned index) const;  // the key in slots 0x700 + 8 * index
    std::size_t rsa_modulus_count() const;
    const Bytes& seed_slot8() const;
    const Bytes& seed_slot9() const;
    const Bytes& seed_slot20() const;
    const Bytes& iv_layer_slot8() const;
    const Bytes& iv_layer_slot9() const;
    const Bytes& iv_loader_key(unsigned revision) const;  // 0-5: slot 0xA
    const Bytes& iv_aux_key(unsigned index) const;        // 0-4: slots 0xB-0xF
    const Bytes& iv_body() const;
    const Bytes& iv_stored_hmac() const;
    const Bytes& smi_modulus() const;
    const Bytes& smi_outer_seed() const;
    const Bytes& smi_outer_key_iv() const;
    const Bytes& smi_outer_iv() const;
    const Bytes& smi_inner_seed() const;
    const Bytes& smi_inner_key_iv() const;
    const Bytes& smi_inner_iv() const;
    const SysconKeyset& keyset(unsigned id) const;  // 0xB or 0xF
    // The key and IV a syscon update for this board is encrypted with. `hardware_info` as in
    // the package, e.g. 0x00416000. Throws KeyError when the page lacks it, or when this
    // project knows no heading for the board.
    KeyIv syscon_update_key(std::uint32_t hardware_info) const;
    // Whether this project knows a heading for the board, whatever the page holds.
    static bool knows_syscon_board(std::uint32_t hardware_info);

private:
    struct Item {
        Bytes value;
        std::string section;  // where it was looked for
        std::size_t expected = 0;
    };
    const Bytes& get(const std::string& name) const;
    std::map<std::string, Item> items_;
    std::size_t rom_slots_ = 0, rsa_keys_ = 0;
    SysconKeyset keyset_b_, keyset_f_;
};

}  // namespace vitaemu
