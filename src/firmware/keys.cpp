#include "firmware/keys.h"

#include <algorithm>
#include <map>
#include <optional>
#include <regex>

#include "common/io.h"

namespace vitaemu {

namespace {

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(first, last - first + 1));
}

std::optional<Bytes> parse_hex(std::string_view s) {
    if (s.size() % 2 != 0)
        return std::nullopt;
    Bytes out;
    out.reserve(s.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < s.size(); i += 2) {
        const int hi = nibble(s[i]);
        const int lo = nibble(s[i + 1]);
        if (hi < 0 || lo < 0)
            return std::nullopt;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

// 'abcd' or "abcd" -> bytes
std::optional<Bytes> parse_quoted_hex(const std::string& s) {
    if (s.size() < 2 || (s.front() != '\'' && s.front() != '"') || s.back() != s.front())
        return std::nullopt;
    return parse_hex(std::string_view(s).substr(1, s.size() - 2));
}

std::optional<std::uint64_t> parse_int(const std::string& s) {
    if (s.empty())
        return std::nullopt;
    try {
        std::size_t used = 0;
        const std::uint64_t v = std::stoull(s, &used, 0);
        if (used != s.size())
            return std::nullopt;
        return v;
    } catch (const std::out_of_range&) {
        // Python integers are unbounded and the key files use limits wider than 64 bits
        // to mean "no upper limit". Versions fit in 64 bits, so saturating is exact.
        const bool is_hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
        const std::string_view digits = std::string_view(s).substr(is_hex ? 2 : 0);
        const char* allowed = is_hex ? "0123456789abcdefABCDEF" : "0123456789";
        if (digits.find_first_not_of(allowed) != std::string_view::npos)
            return std::nullopt;
        return ~0ull;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

template <typename E>
std::optional<E> parse_enum(const std::string& s, std::string_view prefix, const std::map<std::string, E>& names) {
    if (!s.starts_with(prefix))
        return std::nullopt;
    const auto it = names.find(s.substr(prefix.size()));
    if (it == names.end())
        return std::nullopt;
    return it->second;
}

const std::map<std::string, KeyType> kKeyTypes = {{"METADATA", KeyType::Metadata}, {"NPDRM", KeyType::Npdrm}};
const std::map<std::string, SceType> kSceTypes = {
    {"SELF", SceType::Self}, {"SRVK", SceType::Srvk}, {"SPKG", SceType::Spkg}};
const std::map<std::string, SelfType> kSelfTypes = {{"NONE", SelfType::None},     {"KERNEL", SelfType::Kernel},
                                                    {"APP", SelfType::App},       {"BOOT", SelfType::Boot},
                                                    {"SECURE", SelfType::Secure}, {"USER", SelfType::User}};

void warn(std::vector<std::string>* warnings, std::string message) {
    if (warnings)
        warnings->push_back(std::move(message));
}

}  // namespace

void KeyStore::load_sceutils_text(std::string_view text, std::vector<std::string>* warnings) {
    // NAME_KEY = binascii.a2b_hex('..') with a matching NAME_IV: loader image keys.
    {
        static const std::regex assign(R"((\w+)_(KEY|IV)\s*=\s*binascii\.a2b_hex\(\s*['"]([0-9A-Fa-f]*)['"]\s*\))");
        std::vector<std::string> order;
        std::map<std::string, KeyIv> pairs;
        const std::string owned(text);
        for (std::sregex_iterator it(owned.begin(), owned.end(), assign), end; it != end; ++it) {
            const std::string name = (*it)[1];
            auto bytes = parse_hex((*it)[3].str());
            if (!bytes)
                continue;
            if (!pairs.contains(name))
                order.push_back(name);
            ((*it)[2] == "KEY" ? pairs[name].key : pairs[name].iv) = std::move(*bytes);
        }
        for (const auto& name : order) {
            const KeyIv& pair = pairs[name];
            // Loader images use AES-128. A pair of another size (sceutils' proto file
            // has one) is some other key, not a malformed loader key, so no warning.
            if (pair.key.size() != 16 || pair.iv.size() != 16)
                continue;
            if (std::ranges::find(loader_keys_, pair) == loader_keys_.end())
                loader_keys_.push_back(pair);
        }
    }

    // KIRK... = binascii.a2b_hex('..'): the PSP crypto engine's, under the names it asks for.
    {
        static const std::regex assign(R"(\b(KIRK\w+)\s*=\s*binascii\.a2b_hex\(\s*['"]([0-9A-Fa-f]*)['"]\s*\))");
        const std::string owned(text);
        for (std::sregex_iterator it(owned.begin(), owned.end(), assign), end; it != end; ++it) {
            if (auto bytes = parse_hex((*it)[2].str()))
                named_.emplace((*it)[1], std::move(*bytes));  // the first file that has a name wins
        }
    }

    // SCE_KEYS.register(KeyType.X, SceType.Y, keyrev, 'key', 'iv'[, minver[, maxver[, SelfType.Z]]])
    static constexpr std::string_view kCall = "SCE_KEYS.register(";
    std::size_t pos = 0;
    int index = 0;
    while ((pos = text.find(kCall, pos)) != std::string_view::npos) {
        index++;
        const std::size_t begin = pos + kCall.size();
        const std::size_t close = text.find(')', begin);
        if (close == std::string_view::npos) {
            warn(warnings, "key entry " + std::to_string(index) + " skipped: no closing parenthesis");
            break;
        }
        pos = close + 1;

        std::vector<std::string> args;
        std::size_t start = begin;
        for (std::size_t i = begin; i <= close; i++) {
            if (i == close || text[i] == ',') {
                args.push_back(trim(text.substr(start, i - start)));
                start = i + 1;
            }
        }
        while (!args.empty() && args.back().empty())
            args.pop_back();

        const std::string label = "key entry " + std::to_string(index);
        if (args.size() < 5 || args.size() > 8) {
            warn(warnings, label + " skipped: expected 5 to 8 arguments, found " + std::to_string(args.size()));
            continue;
        }
        const auto key_type = parse_enum(args[0], "KeyType.", kKeyTypes);
        const auto sce_type = parse_enum(args[1], "SceType.", kSceTypes);
        const auto keyrev = parse_int(args[2]);
        auto key = parse_quoted_hex(args[3]);
        auto iv = parse_quoted_hex(args[4]);
        const auto minver = args.size() > 5 ? parse_int(args[5]) : std::optional<std::uint64_t>(0);
        const auto maxver = args.size() > 6 ? parse_int(args[6]) : std::optional<std::uint64_t>(~0ull);
        const auto self_type =
            args.size() > 7 ? parse_enum(args[7], "SelfType.", kSelfTypes) : std::optional<SelfType>(SelfType::None);
        if (!key_type || !sce_type || !keyrev || !key || !iv || !minver || !maxver || !self_type) {
            warn(warnings, label + " skipped: an argument is not in the expected form");
            continue;
        }
        if ((key->size() != 16 && key->size() != 24 && key->size() != 32) || iv->size() != 16) {
            warn(warnings, label + " skipped: key must be 16, 24 or 32 bytes and IV 16");
            continue;
        }
        entries_.push_back(Entry{*key_type, *sce_type, *self_type, static_cast<int>(*keyrev), *minver, *maxver,
                                 KeyIv{std::move(*key), std::move(*iv)}});
    }
}

KeyStore KeyStore::load_sceutils_dir(const std::filesystem::path& dir, std::vector<std::string>* warnings) {
    KeyStore store;
    int found = 0;
    // The order sceutils merges them in; candidates are tried in this order. A plain
    // keys.py is the single key file of an unmodified sceutils checkout; in the merged
    // layout it only imports the others and contributes nothing.
    for (const char* name : {"keys_internal.py", "keys_external.py", "keys_proto.py", "keys.py", "keys_psp.py"}) {
        const auto path = dir / name;
        if (!std::filesystem::exists(path))
            continue;
        const Bytes raw = read_file(path);
        std::vector<std::string> local;
        store.load_sceutils_text(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()), &local);
        for (auto& w : local)
            warn(warnings, std::string(name) + ": " + w);
        found++;
    }
    if (found == 0) {
        throw std::runtime_error(
            "no sceutils key files (keys.py, keys_internal.py, keys_external.py, keys_proto.py, keys_psp.py) in " +
            dir.string());
    }
    if (store.entries_.empty() && store.loader_keys_.empty() && store.named_.empty())
        throw std::runtime_error("the key files in " + dir.string() + " hold no keys this tool can read");
    return store;
}

const Bytes* KeyStore::named(const std::string& name) const {
    const auto it = named_.find(name);
    return it == named_.end() ? nullptr : &it->second;
}

std::vector<KeyIv> KeyStore::candidates(KeyType key_type, SceType sce_type, std::uint64_t sysver, int keyrev,
                                        SelfType self_type) const {
    std::vector<KeyIv> out;
    for (const Entry& e : entries_) {
        if (e.key_type != key_type || e.sce_type != sce_type || e.self_type != self_type)
            continue;
        if (sysver < e.minver || sysver > e.maxver)
            continue;
        if (keyrev >= 0 && keyrev != e.keyrev)
            continue;
        out.push_back(e.value);
    }
    return out;
}

}  // namespace vitaemu
