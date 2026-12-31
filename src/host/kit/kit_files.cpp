#include "host/kit/kit_files.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <string_view>
#include <system_error>
#include <utility>

#include "common/file_time.h"
#include "hw/devkit/deci4p.h"

namespace vitaemu {

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kProtocol = 0x11100, kSecondNumber = 0x11000;
constexpr std::size_t kCode = 16, kFront = 24, kStateSize = 0x30;
constexpr std::size_t kLongestName = 0x400, kPiece = 0x10000, kLongestRead = 0x400000, kMostOpen = 64;
constexpr std::uint32_t kNotSupported = 0xFFFFFFFF;

enum Code : std::uint32_t {
    kOpen = 4,
    kClose = 6,
    kRead = 8,
    kWrite = 10,
    kStateOfFile = 12,
    kStateOfName = 14,
    kMakeFolder = 16,
    kRemoveFolder = 18,
    kOpenFolder = 20,
    kCloseFolder = 22,
    kReadFolder = 24,
    kCutFile = 26,
    kCutName = 28,
    kRename = 30,
    kRemove = 32,
    kCreate = 38,
    kSetFile = 40,
    kSetName = 42,
    kTranslate = 44,
};
// What the service calls an error: Linux's number and this.
constexpr std::uint32_t kError = 0x11000;
constexpr std::uint32_t kNoSuchFile = kError + 2, kInputOutput = kError + 5, kBadNumber = kError + 9,
                        kNotAllowed = kError + 13, kExists = kError + 17, kNotAFolder = kError + 20,
                        kIsAFolder = kError + 21, kInvalid = kError + 22, kTooManyOpen = kError + 24,
                        kNoSpace = kError + 28, kReadOnly = kError + 30, kNameTooLong = kError + 36,
                        kNotEmpty = kError + 39, kUnsupported = kError + 0xC0;
// The kernel's flags of an open, and which times to set.
constexpr std::uint32_t kForWriting = 2, kAppend = 0x100, kCreateIt = 0x200, kEmptyIt = 0x400, kOnlyNew = 0x800;
constexpr std::uint32_t kSetChanged = 0x20;
constexpr std::uint8_t kNoAnswer = 2;  // of a write: more is to come
constexpr std::uint32_t kIsFile = 0x8000, kIsFolder = 0x4000, kMayRead = 0x100, kMayWrite = 0x80;

std::uint32_t code_of(const std::error_code& ec) {
    if (!ec)
        return 0;
    static const std::pair<std::errc, std::uint32_t> kKnown[] = {
        {std::errc::no_such_file_or_directory, kNoSuchFile}, {std::errc::permission_denied, kNotAllowed},
        {std::errc::operation_not_permitted, kNotAllowed},   {std::errc::file_exists, kExists},
        {std::errc::not_a_directory, kNotAFolder},           {std::errc::is_a_directory, kIsAFolder},
        {std::errc::no_space_on_device, kNoSpace},           {std::errc::filename_too_long, kNameTooLong},
        {std::errc::directory_not_empty, kNotEmpty},         {std::errc::invalid_argument, kInvalid}};
    for (const auto& [known, code] : kKnown) {
        if (ec == known)
            return code;
    }
    return kInputOutput;
}

// Microseconds since the first day of year 1.
constexpr std::int64_t kTo1970 = 62'135'596'800'000'000;
std::uint64_t to_kit(fs::file_time_type time) {
    const auto since = vitaemu::system_time(time).time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(since).count() + kTo1970);
}
fs::file_time_type from_kit(std::uint64_t time) {
    const std::chrono::microseconds since(static_cast<std::int64_t>(time) - kTo1970);
    return std::chrono::time_point_cast<fs::file_time_type::duration>(
        vitaemu::file_time(std::chrono::sys_time<std::chrono::microseconds>(since)));
}

std::string utf8(const fs::path& path) {
    const std::u8string s = path.u8string();
    return {s.begin(), s.end()};
}

// Each PC says something else of a name that is none: Windows does not convert it, a Mac finds no such file, and
// Linux takes it.
bool is_utf8(std::string_view s) {
    while (!s.empty()) {
        const auto first = static_cast<unsigned char>(s.front());
        const auto more = static_cast<std::size_t>(std::countl_one(first));  // bytes in all, but 0 for a single one
        if (more == 1 || more > 4 || more > s.size())
            return false;
        std::uint32_t code = first & (0x7F >> more);
        for (std::size_t n = 1; n < more; n++) {
            const auto next = static_cast<unsigned char>(s[n]);
            if ((next & 0xC0) != 0x80)
                return false;
            code = code << 6 | (next & 0x3F);
        }
        constexpr std::uint32_t kLeast[] = {0, 0, 0x80, 0x800, 0x1'0000};
        if (code < kLeast[more] || code > 0x10'FFFF || (code >= 0xD800 && code < 0xE000))
            return false;
        s.remove_prefix(std::max<std::size_t>(more, 1));
    }
    return true;
}

// Names that Windows does not take as they are written, or takes for a device.
bool plain(const std::string& part) {
    if (part.back() == '.' || part.back() == ' ')
        return false;
    for (const char c : part) {
        if (static_cast<unsigned char>(c) < 0x20 || std::string("\\:*?\"<>|").find(c) != std::string::npos)
            return false;
    }
    std::string stem = part.substr(0, part.find('.'));
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    std::ranges::transform(stem, stem.begin(),
                           [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$")
        return false;
    return !(stem.size() > 3 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
             (stem.size() == 4 || stem.size() == 5));
}

// A name in a request: its length with the zero at its end, then the characters, up to a
// multiple of four. `at` goes on to what follows.
bool take_name(ByteSpan p, std::size_t& at, std::string& name) {
    if (p.size() < at + 4)
        return false;
    const std::size_t size = rd32(p, at);
    if (!size || size > kLongestName + 1 || p.size() - at - 4 < size || p[at + 3 + size] != 0)
        return false;
    name.assign(p.begin() + static_cast<std::ptrdiff_t>(at + 4),
                p.begin() + static_cast<std::ptrdiff_t>(at + 3 + size));
    at += 4 + ((size + 3) & ~std::size_t{3});
    return name.find('\0') == std::string::npos;
}

void append32(Bytes& out, std::uint32_t v) {
    out.resize(out.size() + 4);
    wr32(out, out.size() - 4, v);
}

Bytes answer_to(ByteSpan request, ByteSpan body, std::uint32_t code) {
    Bytes out = deci4p::packet(kFront + body.size(), deci4p::destination(request), deci4p::source(request),
                               deci4p::protocol(request));
    wr32(out, kCode, code);
    std::copy(request.begin() + kCode + 4, request.begin() + kFront, out.begin() + kCode + 4);  // its number
    std::ranges::copy(body, out.begin() + kFront);
    return out;
}

}  // namespace

KitFiles::KitFiles(const fs::path& folder, bool may_write) : folder_(fs::canonical(folder)), may_write_(may_write) {
    if (!fs::is_directory(folder_))
        throw fs::filesystem_error("not a folder", folder, std::make_error_code(std::errc::not_a_directory));
}

bool KitFiles::is_request(ByteSpan packet) {
    const std::uint32_t protocol = packet.size() >= deci4p::kHeader ? deci4p::protocol(packet) : 0;
    return protocol == kProtocol || protocol == kSecondNumber;
}

std::uint32_t KitFiles::find(const std::string& name, fs::path& path) const {
    path = folder_;
    try {
        for (std::size_t at = 0; at < name.size();) {
            const std::size_t end = std::min(name.find('/', at), name.size());
            const std::string part = name.substr(at, end - at);
            at = end + 1;
            if (part.empty() || part == ".")
                continue;
            if (!plain(part))  // two dots are not, either
                return kNotAllowed;
            if (!is_utf8(part))
                return kInvalid;
            path /= fs::path(std::u8string(part.begin(), part.end()));
        }
        // Where that is once all links are followed.
        const fs::path real = fs::weakly_canonical(path);
        if (std::ranges::mismatch(folder_, real).in1 != folder_.end())
            return kNotAllowed;
    } catch (const fs::filesystem_error& e) {
        return code_of(e.code());
    } catch (const std::exception&) {
        return kInvalid;
    }
    return 0;
}

int KitFiles::free_number() const {
    if (files_.size() + folders_.size() >= kMostOpen)
        return -1;
    int number = 1;
    while (files_.contains(number) || folders_.contains(number))
        number++;
    return number;
}

std::uint32_t KitFiles::state(const fs::path& path, Bytes& out) const {
    std::error_code ec;
    const fs::file_status status = fs::status(path, ec);
    if (status.type() == fs::file_type::not_found)
        return kNoSuchFile;
    if (ec)
        return code_of(ec);
    const bool folder = fs::is_directory(status);
    if (!folder && !fs::is_regular_file(status))
        return kNotAllowed;
    const std::uint64_t size = folder ? 0 : fs::file_size(path, ec);
    if (ec)
        return code_of(ec);
    const fs::file_time_type changed = fs::last_write_time(path, ec);
    if (ec)
        return code_of(ec);
    const std::uint64_t time = to_kit(changed);
    append32(out, (folder ? kIsFolder : kIsFile) | kMayRead | (may_write_ ? kMayWrite : 0));
    append32(out, 0);  // device, and the file's number: none
    append32(out, 0);
    append32(out, 0);
    for (const std::uint64_t v : {size, time, time, time}) {
        append32(out, static_cast<std::uint32_t>(v));
        append32(out, static_cast<std::uint32_t>(v >> 32));
    }
    return 0;
}

std::uint32_t KitFiles::set_state(const fs::path& path, std::uint32_t which, ByteSpan state) const {
    if (!may_write_)
        return kReadOnly;
    std::error_code ec;
    if (!fs::exists(path, ec))
        return kNoSuchFile;
    if (which & kSetChanged)  // the other two are the PC's own
        fs::last_write_time(path, from_kit(rd64(state, 32)), ec);
    return code_of(ec);
}

std::uint32_t KitFiles::open(const fs::path& path, std::uint32_t flags, int& number) {
    const bool writes = flags & (kForWriting | kAppend | kCreateIt | kEmptyIt);
    if (writes && !may_write_)
        return kReadOnly;
    std::error_code ec;
    const fs::file_status status = fs::status(path, ec);
    const bool there = status.type() != fs::file_type::not_found;
    if (there && fs::is_directory(status))
        return kIsAFolder;
    if (there && !fs::is_regular_file(status))
        return kNotAllowed;
    if (!there && !(flags & kCreateIt))
        return kNoSuchFile;
    if (there && (flags & kCreateIt) && (flags & kOnlyNew))
        return kExists;
    number = free_number();
    if (number < 0)
        return kTooManyOpen;
    File file;
    file.path = path;
    file.writes = writes;
    file.appends = (flags & kAppend) != 0;
    std::ios::openmode mode = std::ios::binary | std::ios::in;
    if (writes)
        mode |= std::ios::out;
    if (!there || (flags & kEmptyIt))
        mode |= std::ios::trunc;
    file.stream.open(path, mode);
    if (!file.stream)
        return fs::exists(path.parent_path(), ec) ? kNotAllowed : kNoSuchFile;
    files_.emplace(number, std::move(file));
    return 0;
}

std::uint32_t KitFiles::open_folder(const fs::path& path, int& number) {
    std::error_code ec;
    const fs::file_status status = fs::status(path, ec);
    if (status.type() == fs::file_type::not_found)
        return kNoSuchFile;
    if (!fs::is_directory(status))
        return kNotAFolder;
    number = free_number();
    if (number < 0)
        return kTooManyOpen;
    Folder folder;
    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
        // Only what a program could open by its name.
        const std::string name = utf8(it->path().lexically_relative(folder_).generic_u8string());
        fs::path same;
        Bytes unused;
        if (name.size() < kLongestName && find(name, same) == 0 && state(same, unused) == 0)
            folder.entries.push_back(it->path());
    }
    if (ec)
        return code_of(ec);
    std::ranges::sort(folder.entries);
    folders_.emplace(number, std::move(folder));
    return 0;
}

// In pieces of 64 KB, each with its place among them.
std::vector<Bytes> KitFiles::read(ByteSpan request) {
    const auto piece = [&](std::uint32_t result, std::uint32_t of, std::uint32_t n, ByteSpan data) {
        Bytes body;
        append32(body, result);
        append32(body, 0);
        append32(body, of | n << 16);
        append32(body, static_cast<std::uint32_t>(data.size()));
        body.insert(body.end(), data.begin(), data.end());
        return answer_to(request, body, kRead);
    };
    if (request.size() < 44 || rd32(request, 40) > kLongestRead || rd64(request, 32) > INT64_MAX)
        return {piece(kInvalid, 1, 1, {})};
    const auto it = files_.find(static_cast<int>(rd32(request, 24)));
    if (it == files_.end())
        return {piece(kBadNumber, 1, 1, {})};
    std::fstream& stream = it->second.stream;
    Bytes data(rd32(request, 40));
    stream.clear();
    stream.seekg(static_cast<std::streamoff>(rd64(request, 32)));
    stream.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (stream.bad())
        return {piece(kInputOutput, 1, 1, {})};
    data.resize(static_cast<std::size_t>(std::max<std::streamsize>(stream.gcount(), 0)));
    const std::uint32_t pieces =
        static_cast<std::uint32_t>(std::max<std::size_t>((data.size() + kPiece - 1) / kPiece, 1));
    std::vector<Bytes> out;
    out.reserve(pieces);
    for (std::uint32_t n = 0; n < pieces; n++) {
        out.push_back(
            piece(0, pieces, n + 1, ByteSpan(data).subspan(n * kPiece, std::min(kPiece, data.size() - n * kPiece))));
    }
    return out;
}

std::uint32_t KitFiles::write(ByteSpan request, bool& silent) {
    if (request.size() < 44 || rd32(request, 40) != request.size() - 44 || rd64(request, 32) > INT64_MAX)
        return kInvalid;
    silent = request[28] & kNoAnswer;
    const auto it = files_.find(static_cast<int>(rd32(request, 24)));
    if (it == files_.end())
        return kBadNumber;
    File& file = it->second;
    std::uint32_t result = std::exchange(file.failed, 0);
    if (!result && !file.writes)
        result = kNotAllowed;
    if (!result) {
        file.stream.clear();
        if (file.appends) {
            file.stream.seekp(0, std::ios::end);
        } else {
            file.stream.seekp(static_cast<std::streamoff>(rd64(request, 32)));
        }
        file.stream.write(reinterpret_cast<const char*>(request.data()) + 44,
                          static_cast<std::streamsize>(request.size() - 44));
        if (!silent)
            file.stream.flush();
        if (!file.stream)
            result = kInputOutput;
    }
    if (silent)
        file.failed = result;
    return result;
}

std::vector<Bytes> KitFiles::answer(ByteSpan request) {
    if (!is_request(request) || request.size() < kFront)
        return {};
    const std::uint32_t code = rd32(request, kCode);
    if (code == kRead)
        return read(request);

    // The rest have one answer: the result, and what goes with it.
    Bytes body;
    std::uint32_t result = 0;
    std::uint32_t answered = code;
    std::size_t at = kFront;
    std::string name;
    fs::path path;
    std::error_code ec;
    const auto have = [&](std::size_t size) {
        if (request.size() < size)
            result = kInvalid;
        return request.size() >= size;
    };
    // A name stands `front` bytes into the request.
    const auto named = [&](std::size_t front) {
        at = front;
        result = take_name(request, at, name) ? find(name, path) : kInvalid;
        return result == 0;
    };
    const auto numbered = [&]() -> File* {
        if (!have(kFront + 4))
            return nullptr;
        const auto it = files_.find(static_cast<int>(rd32(request, kFront)));
        result = it == files_.end() ? kBadNumber : 0;
        return result ? nullptr : &it->second;
    };
    const auto changes = [&] {
        if (!may_write_)
            result = kReadOnly;
        return may_write_;
    };
    const auto put_state = [&](const fs::path& of) { result = state(of, body); };

    switch (code) {
    case kOpen:
    case kCreate: {
        if (!named(32))
            break;
        int number = 0;
        result = open(path, code == kOpen ? rd32(request, 24) : kForWriting | kCreateIt, number);
        if (result)
            break;
        if (code == kCreate) {
            files_.erase(number);
            number = 0;
        }  // it opens the file afterwards
        append32(body, static_cast<std::uint32_t>(number));
        put_state(path);
        break;
    }
    case kClose:
        if (File* file = numbered()) {
            file->stream.clear();
            file->stream.close();
            if (file->failed) {
                result = file->failed;
            } else {
                result = file->stream ? 0 : kInputOutput;
            }
            files_.erase(static_cast<int>(rd32(request, kFront)));
        }
        break;
    case kWrite: {
        bool silent = false;
        result = write(request, silent);
        if (silent)
            return {};
        break;
    }
    case kStateOfFile:
        if (File* file = numbered()) {
            file->stream.flush();
            put_state(file->path);
        }
        break;
    case kStateOfName:
        if (named(24))
            put_state(path);
        break;
    case kMakeFolder:
        if (!named(28) || !changes())
            break;
        if (fs::exists(path, ec)) {
            result = kExists;
        } else {
            fs::create_directory(path, ec);
            result = code_of(ec);
        }
        append32(body, 0);
        if (!result)
            put_state(path);
        break;
    case kRemoveFolder:
    case kRemove: {
        if (!named(24) || !changes())
            break;
        const fs::file_status status = fs::status(path, ec);
        if (status.type() == fs::file_type::not_found) {
            result = kNoSuchFile;
        } else if (fs::is_directory(status) != (code == kRemoveFolder)) {
            result = code == kRemove ? kIsAFolder : kNotAFolder;
        } else if (path == folder_) {
            result = kNotAllowed;
        } else if (code == kRemoveFolder && !fs::is_empty(path, ec) && !ec) {
            result = kNotEmpty;
        } else {
            fs::remove(path, ec);
            result = code_of(ec);
        }
        break;
    }
    case kOpenFolder: {
        int number = 0;
        if (!named(24))
            break;
        result = open_folder(path, number);
        if (result == 0)
            append32(body, static_cast<std::uint32_t>(number));
        break;
    }
    case kCloseFolder:
        if (have(kFront + 4) && !folders_.erase(static_cast<int>(rd32(request, kFront))))
            result = kBadNumber;
        break;
    case kReadFolder: {
        if (!have(36))
            break;
        const auto it = folders_.find(static_cast<int>(rd32(request, kFront)));
        if (it == folders_.end()) {
            result = kBadNumber;
            break;
        }
        // One at a time, as it asks for them. One that has gone meanwhile is passed over.
        Bytes entry;
        while (entry.empty() && it->second.next < it->second.entries.size()) {
            const fs::path& next = it->second.entries[it->second.next++];
            if (state(next, entry) != 0) {
                entry.clear();
                continue;
            }
            const std::string shown = utf8(next.filename());
            append32(entry, static_cast<std::uint32_t>(shown.size() + 1));
            entry.insert(entry.end(), shown.begin(), shown.end());
            entry.resize((entry.size() + 4) & ~std::size_t{3});
        }
        body.resize(4 * 13);
        append32(body, entry.empty() ? 0 : 1);
        append32(body, static_cast<std::uint32_t>(entry.size()));
        body.insert(body.end(), entry.begin(), entry.end());
        break;
    }
    case kCutFile:
        if (!have(40) || !changes())
            break;
        if (File* file = numbered()) {
            if (!file->writes) {
                result = kNotAllowed;
                break;
            }
            file->stream.flush();
            fs::resize_file(file->path, rd64(request, 32), ec);
            result = code_of(ec);
        }
        break;
    case kCutName:
        if (named(32) && changes()) {
            fs::resize_file(path, rd64(request, 24), ec);
            result = code_of(ec);
        }
        break;
    case kRename: {
        if (!named(24) || !changes())
            break;
        const fs::path from = std::exchange(path, {});  // the next name goes there
        if (!named(at))
            break;
        if (from == folder_ || path == folder_) {
            result = kNotAllowed;
        } else if (!fs::exists(from, ec)) {
            result = kNoSuchFile;
        } else if (fs::exists(path, ec)) {
            result = kExists;
        } else {
            fs::rename(from, path, ec);
            result = code_of(ec);
        }
        append32(body, 0);
        if (!result)
            put_state(path);
        break;
    }
    case kSetFile:
        if (have(32 + kStateSize)) {
            if (File* file = numbered())
                result = set_state(file->path, rd32(request, 28), request.subspan(32, kStateSize));
        }
        break;
    case kSetName:
        if (named(32 + kStateSize))
            result = set_state(path, rd32(request, 24), request.subspan(32, kStateSize));
        break;
    case kTranslate:  // then the kit takes the name as it is
        result = kUnsupported;
        break;
    default:
        result = kUnsupported;
        answered = kNotSupported;
        break;
    }
    if (result)
        body.clear();
    Bytes all;
    append32(all, result);
    all.insert(all.end(), body.begin(), body.end());
    return {answer_to(request, all, answered)};
}

}  // namespace vitaemu
