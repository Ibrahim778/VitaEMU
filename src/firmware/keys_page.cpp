#include "firmware/keys_page.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>

#include "common/io.h"
#include "firmware/sce.h"

namespace vitaemu {

namespace {

const char* const kPageAddress = "https://www.psdevwiki.com/vita/edit/Keys";

struct Line {
    Bytes hex;          // the hex bytes the line starts with
    std::string label;  // what follows them
};
struct Block {
    std::string intro;  // the last text line before the block
    std::vector<Line> lines;
    Bytes all() const {
        Bytes out;
        for (const Line& line : lines)
            out.insert(out.end(), line.hex.begin(), line.hex.end());
        return out;
    }
};
using Sections = std::map<std::string, std::vector<Block>>;

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return std::string(s);
}

bool is_hex_token(std::string_view token) {
    if (token.empty() || token.size() % 2 != 0)
        return false;
    return std::ranges::all_of(token, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

int nibble(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    return (std::tolower(static_cast<unsigned char>(c)) - 'a') + 10;
}

// Leading hex tokens become bytes; the first token that is not hex starts the label.
Line parse_line(std::string_view text) {
    Line line;
    std::size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])))
            at++;
        std::size_t end = at;
        while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end])))
            end++;
        const std::string_view token = text.substr(at, end - at);
        if (!is_hex_token(token)) {
            line.label = trim(text.substr(at));
            break;
        }
        for (std::size_t i = 0; i < token.size(); i += 2)
            line.hex.push_back(static_cast<std::uint8_t>((nibble(token[i]) << 4) | nibble(token[i + 1])));
        at = end;
    }
    return line;
}

// A heading is a line that starts and ends with '='.
bool heading_of(const std::string& line, std::string& name) {
    if (line.size() < 3 || line.front() != '=' || line.back() != '=')
        return false;
    std::size_t a = line.find_first_not_of('=');
    std::size_t b = line.find_last_not_of('=');
    if (a == std::string::npos)
        return false;
    name = trim(std::string_view(line).substr(a, b - a + 1));
    return !name.empty();
}

Sections split_sections(std::string_view text) {
    Sections sections;
    std::string current;
    std::string intro;
    bool in_pre = false;
    bool keep = false;
    std::size_t at = 0;
    while (at <= text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line = trim(text.substr(at, end - at));
        at = end + 1;

        // A <pre> or </pre> may share its line with content.
        for (;;) {
            if (!in_pre) {
                const std::size_t open = line.find("<pre>");
                if (open == std::string::npos) {
                    std::string name;
                    if (heading_of(line, name)) {
                        current = name;
                        // Only the first section of a name counts; later ones are ignored.
                        keep = !sections.contains(current);
                        if (keep)
                            sections[current];
                        intro.clear();
                    } else if (!line.empty()) {
                        intro = line;
                    }
                    break;
                }
                in_pre = true;
                if (keep && !current.empty())
                    sections[current].push_back(Block{intro, {}});
                line = trim(std::string_view(line).substr(open + 5));
            } else {
                const std::size_t close = line.find("</pre>");
                const std::string content = trim(std::string_view(line).substr(0, close));
                if (!content.empty() && keep && !current.empty())
                    sections[current].back().lines.push_back(parse_line(content));
                if (close == std::string::npos)
                    break;
                in_pre = false;
                line = trim(std::string_view(line).substr(close + 6));
            }
        }
    }
    return sections;
}

const std::vector<Block>* find(const Sections& sections, const std::string& name) {
    const auto it = sections.find(name);
    return it == sections.end() ? nullptr : &it->second;
}

Bytes first_block(const Sections& sections, const std::string& name) {
    const auto* blocks = find(sections, name);
    return blocks && !blocks->empty() ? blocks->front().all() : Bytes{};
}

Bytes all_blocks(const Sections& sections, const std::string& name) {
    Bytes out;
    if (const auto* blocks = find(sections, name)) {
        for (const Block& block : *blocks) {
            const Bytes part = block.all();
            out.insert(out.end(), part.begin(), part.end());
        }
    }
    return out;
}

// The n-th line that carries bytes, over all blocks of the section.
Bytes nth_line(const Sections& sections, const std::string& name, std::size_t n) {
    if (const auto* blocks = find(sections, name)) {
        for (const Block& block : *blocks) {
            for (const Line& line : block.lines) {
                if (!line.hex.empty() && n-- == 0)
                    return line.hex;
            }
        }
    }
    return {};
}

Bytes labelled_line(const Sections& sections, const std::string& name, const std::string& label) {
    if (const auto* blocks = find(sections, name)) {
        for (const Block& block : *blocks) {
            for (const Line& line : block.lines) {
                if (line.label.find(label) != std::string::npos)
                    return line.hex;
            }
        }
    }
    return {};
}

// The value of a line "name: value" or "name : value".
Bytes named_value(const Sections& sections, const std::string& section, const std::string& name) {
    if (const auto* blocks = find(sections, section)) {
        for (const Block& block : *blocks) {
            for (const Line& line : block.lines) {
                const std::string& text = line.label;
                if (!text.starts_with(name))
                    continue;
                const std::size_t colon = text.find_first_not_of(' ', name.size());
                if (colon != std::string::npos && text[colon] == ':')
                    return parse_line(std::string_view(text).substr(colon + 1)).hex;
            }
        }
    }
    return {};
}

// The families of boards that share a syscon update key, as the page's headings name them.
constexpr const char* kSysconFamilies[] = {"0x10/0x30/0x31/0x40/0x41", "0x60"};

const char* syscon_family(std::uint32_t hardware_info) {
    switch (hardware_info >> 16) {
    case 0x10:
    case 0x30:
    case 0x31:
    case 0x40:
    case 0x41: return kSysconFamilies[0];
    case 0x60: return kSysconFamilies[1];
    default: return nullptr;
    }
}

Bytes block_after(const Sections& sections, const std::string& name, const std::string& intro) {
    if (const auto* blocks = find(sections, name)) {
        for (const Block& block : *blocks) {
            if (block.intro == intro)
                return block.all();
        }
    }
    return {};
}

std::string hex3(std::uint32_t v) {
    static const char digits[] = "0123456789ABCDEF";
    return {digits[(v >> 8) & 0xF], digits[(v >> 4) & 0xF], digits[v & 0xF]};
}

}  // namespace

KeysPage KeysPage::load(const std::filesystem::path& file) {
    Bytes data;
    try {
        data = read_file(file);
    } catch (const std::exception&) {
        throw KeyError("keys page: cannot read " + file.string() + "; save the wikitext of " + kPageAddress + " there");
    }
    return parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
}

KeysPage KeysPage::parse(std::string_view wikitext) {
    const Sections sections = split_sections(wikitext);
    if (sections.empty()) {
        throw KeyError(std::string("keys page: no wiki headings found; the file must be the page's wikitext (the "
                                   "text in the edit box of ") +
                       kPageAddress + "), not the rendered page");
    }

    KeysPage page;
    const auto add = [&](const std::string& name, const std::string& section, std::size_t expected, Bytes value) {
        page.items_[name] = Item{std::move(value), section, expected};
    };

    for (int set = 0; set < 2; set++) {
        for (std::uint32_t slot = 0x208; slot <= 0x20D; slot++) {
            const std::string section = "Static Keyslot 0x" + hex3(slot) + (set == 0 ? " (Type 2)" : " (Type 3)");
            add("slot 0x" + hex3(slot) + " set " + std::to_string(set), section, 32, first_block(sections, section));
        }
    }

    {
        const std::string section = "Static Keyslots 0x3XX (ROM)";
        const Bytes rom = first_block(sections, section);
        page.rom_slots_ = rom.size() % 32 == 0 ? rom.size() / 32 : 0;
        for (std::size_t i = 0; i < 256; i++) {
            add("slot 0x" + hex3(static_cast<std::uint32_t>(0x300 + i)), section, 32,
                i < page.rom_slots_ ? Bytes(rom.begin() + static_cast<std::ptrdiff_t>(i * 32),
                                            rom.begin() + static_cast<std::ptrdiff_t>((i + 1) * 32))
                                    : Bytes{});
        }
    }
    add("slot 0x605", "Static Keyslot 0x605 (OTP, ALL Types)", 32,
        first_block(sections, "Static Keyslot 0x605 (OTP, ALL Types)"));

    {
        const std::string section = "SLSK Verification RSA Keys (Static Keyslots 0x7XX)";
        const Bytes rsa = all_blocks(sections, section);
        page.rsa_keys_ = rsa.size() % 256 == 0 ? rsa.size() / 256 : 0;
        for (std::size_t i = 0; i < 16; i++) {
            add("loader RSA key " + std::to_string(i), section, 256,
                i < page.rsa_keys_ ? Bytes(rsa.begin() + static_cast<std::ptrdiff_t>(i * 256),
                                           rsa.begin() + static_cast<std::ptrdiff_t>((i + 1) * 256))
                                   : Bytes{});
        }
    }

    add("seed for slot 8", "Keyseed 0 (Proto)", 32, first_block(sections, "Keyseed 0 (Proto)"));
    add("seed for slot 9", "Keyseed 1 (Proto)", 32, first_block(sections, "Keyseed 1 (Proto)"));
    add("seed for slot 0x20", "Keyseed 2 (Proto)", 32, first_block(sections, "Keyseed 2 (Proto)"));
    {
        const std::string s8 = "Personalization removal IV for SLSK (Proto) (Perconsole) (Slot 8)";
        const std::string s9 = "Personalization removal IV for SLSK (Proto) (Perconsole) (Slot 9) (JigKick)";
        add("layer IV for slot 8", s8, 16, first_block(sections, s8));
        add("layer IV for slot 9", s9, 16, first_block(sections, s9));
    }
    for (unsigned i = 0; i < 6; i++)
        add("loader key IV " + std::to_string(i), "SLSK KEY IVs", 16, nth_line(sections, "SLSK KEY IVs", i));
    for (unsigned i = 0; i < 5; i++)
        add("auxiliary IV " + std::to_string(i), "Auxiliary IVs", 16, nth_line(sections, "Auxiliary IVs", i));
    add("loader body IV", "SLSK IV (Confirmed)", 16, first_block(sections, "SLSK IV (Confirmed)"));
    add("stored HMAC IV", "SLSK Header HMAC/CBC KEY/IV", 16,
        block_after(sections, "SLSK Header HMAC/CBC KEY/IV", "* iv"));

    add("SMI modulus", "SMI Modulus", 256, first_block(sections, "SMI Modulus"));
    {
        const std::string s = "SMI (Slot 0x213)";
        add("SMI outer seed", s, 32, labelled_line(sections, s, "Seed First Derivation"));
        add("SMI outer key IV", s, 16, labelled_line(sections, s, "IV First Derivation"));
        add("SMI outer IV", s, 16, labelled_line(sections, s, "IV First Decryption"));
        add("SMI inner seed", s, 32, labelled_line(sections, s, "Seed Second Derivation"));
        add("SMI inner key IV", s, 16, labelled_line(sections, s, "IV Second Derivation"));
        add("SMI inner IV", s, 16, labelled_line(sections, s, "IV Second Decryption"));
    }

    const auto keyset = [&](char id) {
        const std::string tag(1, id);
        SysconKeyset set;
        set.key_a = first_block(sections, "SharedKey_" + tag + "_A");
        set.key_b = first_block(sections, "SharedKey_" + tag + "_B");
        set.master = first_block(sections, "SharedKey_" + tag + "_Master");
        set.data = first_block(sections, "SharedData_" + tag);
        return set;
    };
    page.keyset_b_ = keyset('B');
    page.keyset_f_ = keyset('F');

    for (const std::string family : kSysconFamilies) {
        const std::string section = "Ernie Update AES128CBC Key " + family + " (PHAT)";
        add("syscon update key (" + family + ")", section, 16, named_value(sections, section, "key"));
        add("syscon update IV (" + family + ")", section, 16, named_value(sections, section, "iv"));
    }
    return page;
}

const Bytes& KeysPage::get(const std::string& name) const {
    const Item& item = items_.at(name);
    if (item.value.size() != item.expected) {
        throw KeyError("keys page: " + name + " not found (section \"" + item.section + "\", " +
                       std::to_string(item.expected) + " bytes expected, " + std::to_string(item.value.size()) +
                       " read)");
    }
    return item.value;
}

const Bytes& KeysPage::common_slot(int set, std::uint32_t slot) const {
    if (set < 0 || set > 1 || slot < 0x208 || slot > 0x20D)
        throw std::out_of_range("common slot out of range");
    return get("slot 0x" + hex3(slot) + " set " + std::to_string(set));
}
const Bytes& KeysPage::rom_slot(std::uint32_t slot) const {
    if (slot < 0x300 || slot > 0x3FF)
        throw std::out_of_range("ROM slot out of range");
    return get("slot 0x" + hex3(slot));
}
std::size_t KeysPage::rom_slot_count() const { return rom_slots_; }
const Bytes& KeysPage::slot_605() const { return get("slot 0x605"); }
const Bytes& KeysPage::rsa_modulus(unsigned index) const {
    if (index > 15)
        throw std::out_of_range("loader RSA key out of range");
    return get("loader RSA key " + std::to_string(index));
}
std::size_t KeysPage::rsa_modulus_count() const { return rsa_keys_; }
const Bytes& KeysPage::seed_slot8() const { return get("seed for slot 8"); }
const Bytes& KeysPage::seed_slot9() const { return get("seed for slot 9"); }
const Bytes& KeysPage::seed_slot20() const { return get("seed for slot 0x20"); }
const Bytes& KeysPage::iv_layer_slot8() const { return get("layer IV for slot 8"); }
const Bytes& KeysPage::iv_layer_slot9() const { return get("layer IV for slot 9"); }
const Bytes& KeysPage::iv_loader_key(unsigned revision) const {
    if (revision > 5)
        throw std::out_of_range("loader key revision out of range");
    return get("loader key IV " + std::to_string(revision));
}
const Bytes& KeysPage::iv_aux_key(unsigned index) const {
    if (index > 4)
        throw std::out_of_range("auxiliary IV out of range");
    return get("auxiliary IV " + std::to_string(index));
}
const Bytes& KeysPage::iv_body() const { return get("loader body IV"); }
const Bytes& KeysPage::iv_stored_hmac() const { return get("stored HMAC IV"); }
const Bytes& KeysPage::smi_modulus() const { return get("SMI modulus"); }
const Bytes& KeysPage::smi_outer_seed() const { return get("SMI outer seed"); }
const Bytes& KeysPage::smi_outer_key_iv() const { return get("SMI outer key IV"); }
const Bytes& KeysPage::smi_outer_iv() const { return get("SMI outer IV"); }
const Bytes& KeysPage::smi_inner_seed() const { return get("SMI inner seed"); }
const Bytes& KeysPage::smi_inner_key_iv() const { return get("SMI inner key IV"); }
const Bytes& KeysPage::smi_inner_iv() const { return get("SMI inner IV"); }
const SysconKeyset& KeysPage::keyset(unsigned id) const {
    if (id == 0xB)
        return keyset_b_;
    if (id == 0xF)
        return keyset_f_;
    throw std::out_of_range("syscon keyset out of range");
}

bool KeysPage::knows_syscon_board(std::uint32_t hardware_info) { return syscon_family(hardware_info) != nullptr; }

KeyIv KeysPage::syscon_update_key(std::uint32_t hardware_info) const {
    const char* family = syscon_family(hardware_info);
    if (!family) {
        char board[16];
        std::snprintf(board, sizeof board, "0x%08x", hardware_info);
        throw KeyError(std::string("keys page: no heading is known for the syscon update key of board ") + board);
    }
    const std::string of = std::string(" (") + family + ")";
    return {get("syscon update key" + of), get("syscon update IV" + of)};
}

}  // namespace vitaemu
