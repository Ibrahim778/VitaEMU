#include "host/usb/folder_host.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <system_error>

#include "common/file_time.h"

namespace vitaemu {
namespace {

namespace fs = std::filesystem;

constexpr Picoseconds kAnswerDelay = 100'000'000;  // 100 us: a PC is not instant
constexpr std::uint32_t kFirstOhfi = 256;          // below are the protocol's own folders
constexpr std::uint64_t kMaxObject = 0xFFFFFFFE;   // the sizes of an object are 32 bits
constexpr std::uint64_t kMaxThumbnail = 128 * 1024;
constexpr std::uint64_t kStorageShown = 32ull << 30;  // fixed, so that runs repeat
constexpr int kMaxDepth = 8;
constexpr std::size_t kMaxName = 240;  // bytes: room for " (999)" in what Windows and Linux take

// MTP and the console's own codes.
constexpr std::uint16_t kOk = 0x2001, kGeneralError = 0x2002, kNotSupported = 0x2005;
constexpr std::uint16_t kInvalidContext = 0xA001, kInvalidOhfi = 0xA003, kNoData = 0xA004, kTooLarge = 0xA005,
                        kNotExist = 0xA00A, kNoPermission = 0xA012, kNoDownload = 0xA018, kCanceled = 0xA020,
                        kNoAccount = 0xA021, kDifferentObject = 0xA023, kFailedOperation = 0xA01F;
constexpr std::uint16_t kGetDeviceInfo = 0x1001, kOpenSession = 0x1002, kGetObjectInfo = 0x1008, kGetObject = 0x1009,
                        kSendObjectInfo = 0x100C, kSendObject = 0x100D;
constexpr std::uint16_t kVitaInfo = 0x9511, kNumOfObject = 0x9513, kBrowseInfo = 0x9514, kObjectMetadata = 0x9515,
                        kThumbnail = 0x9516, kReportResult = 0x9518, kInitiatorInfo = 0x951C, kGetUrl = 0x951F,
                        kHttpData = 0x9520, kSettingInfo = 0x9524, kObjectStatus = 0x9528, kHostStatus = 0x952A,
                        kPartRequest = 0x952B, kPartData = 0x952C, kStorageSize = 0x9533, kTreatObject = 0x9534,
                        kTotalData = 0x9535, kMetadataItems = 0x9536, kTotalRequest = 0x9537, kGetCapability = 0x953B,
                        kSendCapability = 0x953C;

struct Type {
    const char* ext;
    int category, format, codec;
};
const Type kTypes[] = {
    {".mp3", 1, 3, 12},  {".m4a", 1, 1, 13}, {".wav", 1, 2, 15}, {".jpg", 2, 4, 17},
    {".jpeg", 2, 4, 17}, {".png", 2, 5, 18}, {".tif", 2, 8, 19}, {".tiff", 2, 8, 19},
    {".bmp", 2, 7, 20},  {".gif", 2, 6, 21}, {".mp4", 3, 1, 0},
};
constexpr std::string_view kFolders[] = {"Music", "Photos", "Videos"};  // the console's OHFI 1, 2, 3
constexpr int kPhotos = 2;
const std::uint32_t kFolderType[] = {0x01000005, 0x02000001, 0x04000001};  // an album, or a plain folder

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    }
    return s;
}

std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return {s.begin(), s.end()};
}

fs::path from_utf8(const std::string& s) { return {std::u8string(s.begin(), s.end())}; }

const Type* type_of(const fs::path& path) {
    const std::string ext = lower(utf8(path.extension()));
    for (const Type& t : kTypes) {
        if (ext == t.ext)
            return &t;
    }
    return nullptr;
}

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '&') {
            out += "&amp;";
        } else if (c == '<') {
            out += "&lt;";
        } else if (c == '>') {
            out += "&gt;";
        } else if (c == '"') {
            out += "&quot;";
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            out += c;
        }
    }
    return out;
}

std::string attribute(const char* name, const std::string& value) {
    return std::string(" ") + name + "=\"" + escape(value) + "\"";
}
std::string attribute(const char* name, std::uint64_t value) { return attribute(name, std::to_string(value)); }

// "2012-01-31T10:20:30+00:00", or with `ptp` "20120131T102030Z".
std::string date(std::int64_t seconds, bool ptp = false) {
    using std::chrono::days, std::chrono::floor, std::chrono::hh_mm_ss, std::chrono::sys_days, std::chrono::sys_seconds,
        std::chrono::year_month_day;
    seconds = std::clamp<std::int64_t>(seconds, 0, 253402300799);  // the years 1970 to 9999
    const sys_seconds at{std::chrono::seconds(seconds)};
    const sys_days day = floor<days>(at);
    const year_month_day d{day};
    const hh_mm_ss<std::chrono::seconds> t{at - day};
    const std::string_view dash = ptp ? "" : "-";
    const std::string_view colon = ptp ? "" : ":";
    return std::format("{:04}{}{:02}{}{:02}T{:02}{}{:02}{}{:02}{}", int(d.year()), dash, unsigned(d.month()), dash,
                       unsigned(d.day()), t.hours().count(), colon, t.minutes().count(), colon, t.seconds().count(),
                       ptp ? "Z" : "+00:00");
}

// A data phase that is an XML document: its length, the text, a NUL.
Bytes document(const std::string& body) {
    const std::string text = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" + body;
    Bytes out(4);
    wr32(out, 0, static_cast<std::uint32_t>(text.size() + 1));
    out.insert(out.end(), text.begin(), text.end());
    out.push_back(0);
    return out;
}

void put32(Bytes& out, std::uint32_t v) {
    out.resize(out.size() + 4);
    wr32(out, out.size() - 4, v);
}
void put64(Bytes& out, std::uint64_t v) {
    out.resize(out.size() + 8);
    wr64(out, out.size() - 8, v);
}

// Empty for text that is no Unicode.
std::u16string utf16(const std::string& s) {
    try {
        return from_utf8(s).u16string();
    } catch (const std::system_error&) {
        return {};
    }
}

// An MTP string: the count of UTF-16 units with the NUL, then the units.
void put_string(Bytes& out, const std::string& s) {
    std::u16string wide = utf16(s);
    wide.resize(std::min<std::size_t>(wide.size(), 254));
    if (wide.empty()) {
        out.push_back(0);
        return;
    }
    wide.push_back(0);
    out.push_back(static_cast<std::uint8_t>(wide.size()));
    for (char16_t c : wide) {
        out.push_back(static_cast<std::uint8_t>(c));
        out.push_back(static_cast<std::uint8_t>(c >> 8));
    }
}

std::string get_string(ByteSpan data, std::size_t off) {
    const unsigned count = rd8(data, off);
    std::u16string wide;
    for (unsigned i = 0; i < count; i++) {
        if (const char16_t c = rd16(data, off + 1 + 2 * i))
            wide += c;
    }
    try {
        return utf8(fs::path(wide));
    } catch (const std::system_error&) {
        return {};
    }
}

// Reads at most `limit` bytes from `offset`; false if the file cannot be read.
bool read_file(const fs::path& path, std::uint64_t offset, std::uint64_t limit, Bytes& out) {
    std::error_code ec;
    if (fs::symlink_status(path, ec).type() != fs::file_type::regular)
        return false;
    const std::uint64_t size = fs::file_size(path, ec);
    if (ec)
        return false;
    offset = std::min(offset, size);
    out.resize(static_cast<std::size_t>(std::min(limit, size - offset)));
    std::ifstream in(path, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return in.good() || out.empty();
}

// An MP4's "moov" box, wherever in the file it is; the media itself is not read.
bool read_movie_box(const fs::path& path, Bytes& out) {
    Bytes head;
    for (std::uint64_t at = 0; read_file(path, at, 16, head) && head.size() == 16;) {
        std::uint64_t size = std::uint64_t(head[0]) << 24 | head[1] << 16 | head[2] << 8 | head[3];
        if (size == 1) {
            size = 0;
            std::for_each(head.begin() + 8, head.end(), [&](std::uint8_t b) { size = size << 8 | b; });
        }
        const bool movie = std::memcmp(head.data() + 4, "moov", 4) == 0;
        if (movie)
            return read_file(path, at, size ? std::min<std::uint64_t>(size, 32 << 20) : 32 << 20, out);
        if (size < 8 || size > ~at)
            return false;
        at += size;
    }
    return false;
}

// ---- the parsers of the headers ----

std::uint32_t be16(ByteSpan d, std::uint64_t off) { return rd8(d, off) << 8 | rd8(d, off + 1); }
std::uint32_t be32(ByteSpan d, std::uint64_t off) { return be16(d, off) << 16 | be16(d, off + 2); }
bool tag(ByteSpan d, std::uint64_t off, const char* name) { return std::memcmp(sub(d, off, 4).data(), name, 4) == 0; }

void jpeg_info(ByteSpan d, MediaInfo& info) {
    if (rd8(d, 0) != 0xFF || rd8(d, 1) != 0xD8)
        return;
    for (std::uint64_t at = 2;;) {
        if (rd8(d, at) != 0xFF)
            return;
        const unsigned marker = rd8(d, at + 1);
        if (marker == 0xFF) {  // a fill byte
            at++;
            continue;
        }
        // SOF0 to SOF15, but for the three markers in that range that are something else
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            info.height = be16(d, at + 5);
            info.width = be16(d, at + 7);
            return;
        }
        if (marker == 0xDA || marker == 0xD9)
            return;
        at += 2 + be16(d, at + 2);
    }
}

// The boxes of an MP4 (ISO 14496-12) between two offsets.
void mp4_boxes(ByteSpan d, std::uint64_t at, std::uint64_t end, int depth, MediaInfo& info) {
    while (at + 8 <= end && depth < 8) {
        std::uint64_t size = be32(d, at);
        std::uint64_t head = 8;
        if (size == 1) {
            size = std::uint64_t(be32(d, at + 8)) << 32 | be32(d, at + 12);
            head = 16;
        } else if (size == 0) {
            size = end - at;
        }
        if (size < head || size > end - at)
            return;
        const std::uint64_t body = at + head;
        if (tag(d, at + 4, "moov") || tag(d, at + 4, "trak") || tag(d, at + 4, "mdia") || tag(d, at + 4, "minf") ||
            tag(d, at + 4, "stbl")) {
            mp4_boxes(d, body, at + size, depth + 1, info);
        } else if (tag(d, at + 4, "mvhd")) {
            const bool wide = rd8(d, body) == 1;  // version 1 has 64-bit times
            const std::uint32_t scale = be32(d, body + (wide ? 20 : 12));
            const std::uint64_t length =
                wide ? std::uint64_t(be32(d, body + 24)) << 32 | be32(d, body + 28) : be32(d, body + 16);
            if (scale && length / scale < 4'000'000)
                info.duration_ms = static_cast<std::uint32_t>(length * 1000 / scale);
        } else if (tag(d, at + 4, "stsd") && be32(d, body + 4) > 0) {
            const std::uint64_t entry = body + 8;
            const bool avc = tag(d, entry + 4, "avc1");
            const bool mpeg4 = tag(d, entry + 4, "mp4v");
            if (avc || mpeg4) {
                info.codec = avc ? 3 : 2;
                info.width = be16(d, entry + 32);
                info.height = be16(d, entry + 34);
            }
        }
        at += size;
    }
}

// The first frame header of layer III (ISO 11172-3, 13818-3), taken as a constant bit rate.
void mp3_info(ByteSpan d, std::uint64_t size, MediaInfo& info) {
    std::uint64_t at = 0;
    if (d.size() >= 10 && std::memcmp(d.data(), "ID3", 3) == 0) {
        at = 10 + (std::uint64_t(rd8(d, 6) & 127) << 21 | (rd8(d, 7) & 127) << 14 | (rd8(d, 8) & 127) << 7 |
                   (rd8(d, 9) & 127));
    }
    for (; at + 4 <= d.size(); at++) {
        const std::uint32_t h = be32(d, at);
        const unsigned version = h >> 19 & 3;
        const unsigned layer = h >> 17 & 3;
        const unsigned rate = h >> 12 & 15;
        if ((h & 0xFFE00000) != 0xFFE00000 || version == 1 || layer != 1 || rate == 0 || rate == 15)
            continue;
        static const std::uint16_t kbit[2][14] = {{32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
                                                  {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
        info.duration_ms = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            (size - std::min(at, size)) * 8 / kbit[version == 3 ? 0 : 1][rate - 1], kMaxObject));
        return;
    }
}

}  // namespace

MediaInfo media_info(const std::string& ext, ByteSpan head, std::uint64_t size) {
    MediaInfo info;
    for (const Type& t : kTypes) {
        if (ext == t.ext)
            info.codec = t.codec;
    }
    try {
        if (ext == ".jpg" || ext == ".jpeg") {
            jpeg_info(head, info);
        } else if (ext == ".png" && tag(head, 12, "IHDR")) {
            info.width = be32(head, 16);
            info.height = be32(head, 20);
        } else if (ext == ".mp4" || ext == ".m4a") {
            mp4_boxes(head, 0, head.size(), 0, info);
        } else if (ext == ".mp3") {
            mp3_info(head, size, info);
        }
    } catch (const FormatError&) {  // a short or wrong file: what was found stays
        return info;
    }
    return info;
}

std::string clean_file_name(const std::string& name) {
    std::string out;
    for (char c : name.substr(name.find_last_of("/\\") + 1)) {
        if (static_cast<unsigned char>(c) >= 0x20 && !std::strchr("<>:\"|?*", c))
            out += c;
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
        out.pop_back();  // Windows drops these, and ".." goes with them
    std::string stem = lower(out.substr(0, out.find('.')));
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    const std::string number = stem.size() > 3 ? stem.substr(3) : "";  // 0 to 9, or a small raised 1 to 3
    const bool port = (stem.starts_with("com") || stem.starts_with("lpt")) &&
                      ((number.size() == 1 && number[0] >= '0' && number[0] <= '9') || number == "\xC2\xB9" ||
                       number == "\xC2\xB2" || number == "\xC2\xB3");
    if (port || stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" || stem == "conin$" ||
        stem == "conout$")
        out.insert(0, "_");
    if (out.size() > kMaxName) {  // the ending stays, and no letter is cut in two
        const std::size_t dot = out.find_last_of('.');
        const std::string ending = dot != std::string::npos && out.size() - dot <= 8 ? out.substr(dot) : "";
        std::size_t keep = kMaxName - ending.size();
        while (keep && (static_cast<unsigned char>(out[keep]) & 0xC0) == 0x80)
            keep--;
        out = out.substr(0, keep) + ending;
    }
    return out;
}

// ---- the folder ----

FolderHost::FolderHost(fs::path root, Scheduler& scheduler, UsbLog log, MachineClock clock)
    : root_(std::move(root)), scheduler_(scheduler), log_(std::move(log)), clock_(std::move(clock)) {}

FolderHost::~FolderHost() { detached(); }

std::uint32_t FolderHost::add(const fs::path& path, std::uint32_t parent, int category, bool folder) {
    Item item;
    item.ohfi = kFirstOhfi + static_cast<std::uint32_t>(items_.size());
    item.parent = parent;
    item.category = category;
    item.folder = folder;
    item.path = path;
    item.name = utf8(path.filename());
    std::error_code ec;
    if (!folder)
        item.size = fs::file_size(path, ec);
    // the file's own time, but none after the machine's: a console rejects nothing from the past
    const auto written = fs::last_write_time(path, ec);
    const std::int64_t now = clock_();
    item.time =
        ec ? now
           : std::min<std::int64_t>(
                 now, std::chrono::duration_cast<std::chrono::seconds>(vitaemu::system_time(written).time_since_epoch())
                          .count());
    items_.push_back(std::move(item));
    return items_.back().ohfi;
}

// Below the top list the console's applications copy whatever is ticked as a file, and a folder ends as
// a broken one. So each folder with media is in the top list, however deep it lies, and none is in another.
void FolderHost::scan(const fs::path& dir, int category, int depth) {
    std::error_code ec;
    std::vector<std::pair<std::string, fs::path>> found;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        try {
            found.emplace_back(utf8(it->path().filename()), it->path());
        } catch (const std::system_error&) {  // a name that is no Unicode
            continue;
        }
    }
    std::ranges::sort(found);
    const auto offered = [&](const fs::path& path) {
        const Type* t = type_of(path);
        return fs::symlink_status(path, ec).type() == fs::file_type::regular && t && t->category == category &&
               fs::file_size(path, ec) <= kMaxObject && !ec;
    };
    const auto folder = [&](const fs::path& path) {
        return fs::symlink_status(path, ec).type() == fs::file_type::directory && depth < kMaxDepth;
    };
    const bool files = std::ranges::any_of(found, [&](const auto& f) { return offered(f.second); });
    const bool folders = std::ranges::any_of(found, [&](const auto& f) { return folder(f.second); });
    auto parent = static_cast<std::uint32_t>(category);
    if (files && depth > 0) {
        parent = add(dir, parent, category, true);
        std::string& name = items_.back().name;
        name.clear();
        for (const fs::path& part : dir.lexically_relative(root_ / kFolders[category - 1]))
            name += (name.empty() ? "" : " - ") + utf8(part);
    } else if (files && (folders || category == kPhotos)) {
        parent = loose(category);  // before the others
    }
    for (const auto& [name, path] : found) {
        // links and junctions are left out: nothing outside the folder is offered
        if (folder(path)) {
            scan(path, category, depth + 1);
        } else if (offered(path)) {
            add(path, parent, category, false);
        }
    }
}

// The console's applications look at the first entry of a list. If it is a folder they take the
// list for one of folders, and offer no copying of the files in it; and Photos takes the first
// entry of its top list for a folder whatever it is, and waits for ever if it is a picture. So the
// files that lie beside folders, and the pictures that lie in none, are shown in a folder.
std::uint32_t FolderHost::loose(int category) {
    std::uint32_t& ohfi = loose_[category];
    if (!ohfi)
        ohfi = add(root_ / kFolders[category - 1], static_cast<std::uint32_t>(category), category, true);
    return ohfi;
}

// Where a new file in `parent` is shown.
std::uint32_t FolderHost::home(std::uint32_t parent) {
    const std::vector<const Item*> there = children(parent);
    const bool folders = std::ranges::any_of(there, [](const Item* i) { return i->folder; });
    return folders || parent == kPhotos ? loose(static_cast<int>(parent)) : parent;
}

const FolderHost::Item* FolderHost::find(std::uint32_t ohfi) const {
    return ohfi >= kFirstOhfi && ohfi - kFirstOhfi < items_.size() ? &items_[ohfi - kFirstOhfi] : nullptr;
}

std::vector<const FolderHost::Item*> FolderHost::children(std::uint32_t parent) const {
    std::vector<const Item*> out;
    for (const Item& item : items_) {
        if (item.parent == parent)
            out.push_back(&item);
    }
    return out;
}

std::uint64_t FolderHost::total_size(const Item& item) const {
    if (!item.folder)
        return item.size;
    std::uint64_t size = 0;
    for (const Item* child : children(item.ohfi))
        size += total_size(*child);
    return size;
}

std::string FolderHost::element(const Item& item, std::size_t index) const {
    std::string common = attribute("index", index) + attribute("ohfiParent", item.parent) +
                         attribute("ohfi", item.ohfi) + attribute("size", total_size(item)) +
                         attribute("dateTimeCreated", date(item.time));
    if (item.folder) {
        return "<folder" + common + attribute("type", kFolderType[item.category - 1]) + attribute("name", item.name) +
               attribute("title", item.name) + attribute("numOfItems", children(item.ohfi).size()) + "/>";
    }

    const Type& type = *type_of(item.path);
    Bytes head;
    if (std::strcmp(type.ext, ".mp4") == 0 || std::strcmp(type.ext, ".m4a") == 0) {
        read_movie_box(item.path, head);
    } else {
        read_file(item.path, 0, 256 << 10, head);
    }
    const MediaInfo info = media_info(type.ext, head, item.size);

    common += attribute("title", utf8(item.path.stem())) + attribute("fileName", item.name) +
              attribute("fileFormatType", static_cast<std::uint64_t>(type.format)) + attribute("statusType", 1ull);
    std::string track = "<track" + attribute("index", 1ull) + attribute("codecType", std::uint64_t(info.codec));
    if (type.category == 1) {
        return "<music" + common + attribute("album", "") + attribute("artist", "") + ">" + track +
               attribute("type", 1ull) + attribute("duration", info.duration_ms) + "/></music>";
    }
    track += attribute("width", info.width) + attribute("height", info.height);
    if (type.category == 2) {
        return "<photo" + common + attribute("dateTimeOriginal", date(item.time)) + ">" + track +
               attribute("type", 3ull) + "/></photo>";
    }
    return "<video" + common + attribute("dateTimeUpdated", date(item.time)) + attribute("parentalLevel", 0ull) + ">" +
           track + attribute("type", 2ull) + attribute("duration", info.duration_ms) + "/></video>";
}

std::string FolderHost::metadata(const std::vector<const Item*>& items, std::size_t first_index) const {
    std::string xml = "<objectMetadata>";
    for (const Item* item : items)
        xml += element(*item, first_index++);
    return xml + "</objectMetadata>";
}

// ---- the conversation ----

void FolderHost::attached(MtpLink& link) {
    detached();
    link_ = &link;
    items_.clear();
    loose_.clear();
    std::error_code ec;
    for (int category = 1; category <= 3; category++) {
        const fs::path dir = root_ / kFolders[category - 1];
        if (fs::is_directory(dir, ec))
            scan(dir, category, 0);
    }
    log_("USB folder: " + std::to_string(items_.size()) + " files and folders offered");
    working_ = true;
    connect();
}

void FolderHost::detached() {
    if (pending_)
        scheduler_.cancel(pending_);
    pending_ = 0;
    link_ = nullptr;
    events_.clear();
    transaction_ = 0;
    working_ = connected_ = cancelled_ = false;
}

void FolderHost::later(std::function<void()> fn) {
    pending_ = scheduler_.schedule(kAnswerDelay, [this, fn = std::move(fn)] {
        pending_ = 0;
        fn();
    });
}

void FolderHost::start(MtpMessage command, bool has_data, Bytes data, Next next) {
    later([this, command = std::move(command), has_data, data = std::move(data), next = std::move(next)]() mutable {
        // outside a session, and for the command that opens it, the number is 0
        command.transaction = command.code == kGetDeviceInfo || command.code == kOpenSession ? 0 : ++transaction_;
        link_->transact(
            command, has_data ? &data : nullptr,
            [this, code = command.code, next = std::move(next)](const MtpLink::Result& result) {
                if (!link_)
                    return;  // the console ended the session meanwhile
                if (cancelled_ && code != kReportResult) {
                    cancelled_ = false;
                    report(kCanceled);
                    return;
                }
                const std::uint16_t answer = result.response.code;
                // an optional step of the greeting may be refused
                const bool optional = code == kGetCapability || code == kSendCapability;
                if (answer != kOk && !optional) {
                    const std::string text = std::format("USB folder: request {:04X} answered {:04X}", code, answer);
                    // Until the user has chosen the PC in Content Manager, the console may be there to
                    // charge only: it speaks plain MTP. It comes back to the bus for the rest.
                    log_(code == kVitaInfo && answer == kNotSupported
                             ? "USB folder: the console only charges for now; choose the PC in Content Manager"
                             : text);
                    if (!connected_ || code == kReportResult) {
                        finish();
                        return;
                    }
                    report(kGeneralError);
                    return;
                }
                try {
                    next(result);
                } catch (const FormatError& e) {  // the console sent less than it should
                    refuse(kGeneralError, e.what());
                }
            });
    });
}

void FolderHost::send(std::uint16_t code, std::vector<std::uint32_t> parameters, Next next) {
    start({code, 0, std::move(parameters)}, false, {}, std::move(next));
}

void FolderHost::send_data(std::uint16_t code, std::vector<std::uint32_t> parameters, Bytes data, Next next) {
    start({code, 0, std::move(parameters)}, true, std::move(data), std::move(next));
}

// What a PC says first: who it is, what it can do, that it is ready.
void FolderHost::connect() {
    send(kGetDeviceInfo, {}, [this](const MtpLink::Result&) {
        send(kOpenSession, {1}, [this](const MtpLink::Result&) {
            send(kVitaInfo, {}, [this](const MtpLink::Result&) {
                const Bytes who = document(
                    "<initiatorInfo platformType=\"PC\" platformSubtype=\"Unknown\" osVersion=\"0.0\" version=\"1.0\""
                    " protocolVersion=\"01900010\" name=\"VitaEMU\" applicationType=\"4\"/>");
                send_data(kInitiatorInfo, {}, who, [this](const MtpLink::Result&) {
                    send(kGetCapability, {}, [this](const MtpLink::Result&) {
                        send_data(kSendCapability, {}, document("<capabilityInfo version=\"1.0\"/>"),
                                  [this](const MtpLink::Result&) {
                                      send(kHostStatus, {0}, [this](const MtpLink::Result&) {
                                          connected_ = true;
                                          log_("USB folder: connected to the console");
                                          finish();
                                      });
                                  });
                    });
                });
            });
        });
    });
}

void FolderHost::event(const MtpMessage& message) {
    if (!link_)
        return;
    // MTP's own events, news of the console's objects: nobody waits for an answer.
    if (message.code >> 12 == 4 || (message.code >= 0xC801 && message.code <= 0xC803))
        return;
    const std::uint32_t context = message.parameters.empty() ? 0 : message.parameters[0];
    if (message.code == 0xC108) {  // cancel a task: waiting, or under way
        std::erase_if(events_,
                      [&](const MtpMessage& e) { return !e.parameters.empty() && e.parameters[0] == context; });
        if (working_ && connected_ && context == context_)
            cancelled_ = true;
        return;
    }
    if (message.code == 0xC126) {  // the console ends the session
        log_("USB folder: the console ended the session");
        detached();
        return;
    }
    events_.push_back(message);
    if (!working_)
        next_event();
}

void FolderHost::next_event() {
    if (events_.empty()) {
        working_ = false;
        return;
    }
    working_ = true;
    const MtpMessage message = events_.front();
    events_.pop_front();
    handle(message);
}

void FolderHost::finish() {
    cancelled_ = false;
    next_event();
}

void FolderHost::report(std::uint16_t result, const std::vector<std::uint32_t>& extra) {
    std::vector<std::uint32_t> parameters{context_, result};
    parameters.insert(parameters.end(), extra.begin(), extra.end());
    send(kReportResult, parameters, [this](const MtpLink::Result&) { finish(); });
}

void FolderHost::refuse(std::uint16_t result, const std::string& why) {
    log_("USB folder: " + why);
    report(result);
}

void FolderHost::handle(const MtpMessage& event) {
    const auto parameter = [&](std::size_t i) { return i < event.parameters.size() ? event.parameters[i] : 0u; };
    context_ = parameter(0);
    const std::string number = std::format("{:04X}", event.code);
    switch (event.code) {
    case 0xC104: {
        send_count(parameter(1));
        return;
    }
    case 0xC105: {
        send_list();
        return;
    }
    case 0xC107: {
        send_object(parameter(1), parameter(2));
        return;
    }
    case 0xC10B: {
        send_url();
        return;
    }
    case 0xC10F: {
        search();
        return;
    }
    case 0xC110: {
        send_thumbnail(parameter(1));
        return;
    }
    case 0xC112:  // the console's settings name its account: taken, and dropped unread
    {
        send(kSettingInfo, {context_}, [this](const MtpLink::Result&) { report(kOk); });
        return;
    }
    case 0xC115: {
        send_part();
        return;
    }
    case 0xC119: {
        send_storage();
        return;
    }
    case 0xC120: {
        report(kDifferentObject);
        return;  // nothing is overwritten, so nothing is "the same"
    }
    case 0xC122: {
        receive_object();
        return;
    }
    case 0xC123: {
        send_total();
        return;
    }
    case 0xC124: {
        send(kMetadataItems, {context_}, [this](const MtpLink::Result& r) { send_one(rd32(r.data, 0)); });
        return;
    }
    case 0xC10D:
    case 0xC125: {
        refuse(kNoAccount, std::string("no account data is given (event ") + number + ")");
        return;
    }
    case 0xC113: {
        refuse(kNoDownload, "no downloads are offered (event C113)");
        return;
    }
    case 0xC111:
    case 0xC118: {
        refuse(kNoPermission, std::string("the folder is not changed (event ") + number + ")");
        return;
    }
    default: {
        refuse(kGeneralError, std::string("event ") + number + " is not supported");
        return;
    }
    }
}

// ---- the answers ----

void FolderHost::send_count(std::uint32_t parent) {
    const Item* item = find(parent);
    if ((parent < 1 || parent > 3) && !(item && item->folder)) {
        refuse(kInvalidOhfi, "no folder " + std::to_string(parent) + " (games and saves are not offered)");
        return;
    }
    const auto count = static_cast<std::uint32_t>(children(parent).size());
    send(kNumOfObject, {context_, count}, [this](const MtpLink::Result&) { report(kOk); });
}

void FolderHost::send_list() {
    send(kBrowseInfo, {context_}, [this](const MtpLink::Result& r) {
        const std::uint32_t parent = rd32(r.data, 0);
        const std::uint32_t index = rd32(r.data, 8);
        const std::uint32_t count = rd32(r.data, 12);
        const Item* folder = find(parent);
        if ((parent < 1 || parent > 3) && !(folder && folder->folder)) {
            refuse(kInvalidOhfi, "no folder " + std::to_string(parent) + " to list");
            return;
        }
        std::vector<const Item*> list = children(parent);
        const std::size_t first = std::min<std::size_t>(index, list.size());
        list.erase(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(first));
        list.resize(std::min<std::size_t>(list.size(), count));
        send_data(kObjectMetadata, {context_}, document(metadata(list, first)),
                  [this](const MtpLink::Result&) { report(kOk); });
    });
}

void FolderHost::send_one(std::uint32_t ohfi) {
    const Item* item = find(ohfi);
    if (!item) {
        refuse(kInvalidOhfi, "no object " + std::to_string(ohfi));
        return;
    }
    send_data(kObjectMetadata, {context_}, document(metadata({item}, 0)),
              [this](const MtpLink::Result&) { report(kOk); });
}

// The size of everything the user chose.
void FolderHost::send_total() {
    send(kTotalRequest, {context_}, [this](const MtpLink::Result& r) {
        const std::uint32_t count = rd32(r.data, 0);
        sub(r.data, 4, std::uint64_t(count) * 4);
        std::uint64_t total = 0;
        for (std::uint32_t i = 0; i < count; i++) {
            const Item* item = find(rd32(r.data, 4 + 4 * i));
            if (!item) {
                refuse(kInvalidOhfi, "the size of an unknown object was asked for");
                return;
            }
            total += total_size(*item);
        }
        Bytes data;
        put64(data, total);
        data.insert(data.end(), r.data.begin(), r.data.begin() + 4 + 4 * static_cast<std::ptrdiff_t>(count));
        send_data(kTotalData, {context_}, data, [this](const MtpLink::Result&) { report(kOk); });
    });
}

// "Do you have a file of this name?" If not, only the OK is sent.
void FolderHost::search() {
    send(kObjectStatus, {context_}, [this](const MtpLink::Result& r) {
        const std::uint32_t category = rd32(r.data, 0);
        const std::uint32_t length = rd32(r.data, 4);
        const ByteSpan text = sub(r.data, 8, length);
        std::string name(text.begin(), text.end());
        name.resize(std::strlen(name.c_str()));
        for (const Item& item : items_) {
            if (item.name == name && (category < 1 || category > 3 || item.category == static_cast<int>(category))) {
                send_one(item.ohfi);
                return;
            }
        }
        report(kOk);
    });
}

void FolderHost::send_storage() {
    std::error_code ec;
    const fs::space_info space = fs::space(root_, ec);
    const std::uint64_t free = ec ? 0 : std::min<std::uint64_t>(space.available, kStorageShown);
    Bytes data;
    put64(data, 2 * kStorageShown);  // capacity
    put64(data, free);
    put32(data, 100000);  // objects that still fit, objects at most, objects held
    put32(data, 100000);
    put32(data, static_cast<std::uint32_t>(items_.size()));
    send_data(kStorageSize, {context_}, data, [this](const MtpLink::Result&) { report(kOk); });
}

// PC to console: announce the object in the folder the console named, then send it.
void FolderHost::send_object(std::uint32_t ohfi, std::uint32_t target) {
    const Item* item = find(ohfi);
    if (!item) {
        refuse(kInvalidOhfi, "no object " + std::to_string(ohfi));
        return;
    }
    if (item->folder) {
        refuse(kFailedOperation, "a folder is not sent as one object");
        return;
    }
    auto bytes = std::make_shared<Bytes>();
    if (!read_file(item->path, 0, kMaxObject + 1, *bytes)) {
        refuse(kNotExist, "cannot read " + item->name);
        return;
    }
    if (bytes->size() > kMaxObject) {
        refuse(kTooLarge, item->name + " is too large");
        return;
    }

    // the storage is part of the folder's handle
    const std::uint32_t storage = ((target >> 27 & 3) + 1) | ((target >> 29 & 3) + 1) << 16;
    Bytes info(52);
    wr32(info, 0, storage);
    wr16(info, 4, 0x3000);  // format: undefined
    wr32(info, 8, static_cast<std::uint32_t>(bytes->size()));
    wr32(info, 38, target);
    put_string(info, item->name);
    put_string(info, date(item->time, true));
    put_string(info, date(item->time, true));
    put_string(info, "");

    send_data(kSendObjectInfo, {storage, target}, info, [this, bytes, name = item->name](const MtpLink::Result& r) {
        if (r.response.parameters.size() < 3) {
            refuse(kGeneralError, "no handle for " + name);
            return;
        }
        const std::uint32_t handle = r.response.parameters[2];
        send_data(kSendObject, {}, std::move(*bytes), [this, name, handle](const MtpLink::Result&) {
            log_("USB folder: sent " + name);
            report(kOk, {handle});
        });
    });
}

// Only a small JPEG is its own thumbnail; otherwise the answer is that there is none.
void FolderHost::send_thumbnail(std::uint32_t ohfi) {
    const Item* item = find(ohfi);
    if (!item) {
        refuse(kInvalidOhfi, "no object " + std::to_string(ohfi));
        return;
    }
    const Type* type = item->folder ? nullptr : type_of(item->path);
    Bytes image;
    if (!type || type->codec != 17 || item->size > kMaxThumbnail || !read_file(item->path, 0, kMaxThumbnail, image)) {
        report(kNoData);
        return;
    }
    const MediaInfo info = media_info(type->ext, image, image.size());
    Bytes data =
        document("<objectMetadata><thumbnail" + attribute("index", 0ull) + attribute("ohfiParent", item->parent) +
                 attribute("ohfi", item->ohfi) + attribute("size", image.size()) +
                 attribute("dateTimeCreated", date(item->time)) + attribute("codecType", 17ull) +
                 attribute("width", info.width) + attribute("height", info.height) + attribute("type", 0ull) +
                 attribute("orientationType", 1ull) + attribute("aspectRatio", "1,000000") +
                 attribute("fromType", 2ull) + "/></objectMetadata>");
    put64(data, image.size());
    data.insert(data.end(), image.begin(), image.end());
    send_data(kThumbnail, {context_}, data, [this](const MtpLink::Result&) { report(kOk); });
}

// The console reads a piece of one of our files.
void FolderHost::send_part() {
    send(kPartRequest, {context_}, [this](const MtpLink::Result& r) {
        const Item* item = find(rd32(r.data, 0));
        const std::uint64_t offset = rd64(r.data, 4);
        const std::uint64_t size = rd64(r.data, 12);
        Bytes piece;
        if (!item || item->folder || !read_file(item->path, offset, std::min<std::uint64_t>(size, 64 << 20), piece)) {
            refuse(kInvalidContext, "a piece of an unknown object was asked for");
            return;
        }
        Bytes data;
        put64(data, piece.size());
        data.insert(data.end(), piece.begin(), piece.end());
        send_data(kPartData, {context_}, data, [this](const MtpLink::Result&) { report(kOk); });
    });
}

// The console asks a PC for files from the net. Only the list of updates gets an answer: one
// of our own that names no newer system.
void FolderHost::send_url() {
    send(kGetUrl, {context_}, [this](const MtpLink::Result& r) {
        const ByteSpan text = sub(r.data, 12, rd32(r.data, 8));
        std::string url(text.begin(), text.end());
        url.resize(std::strlen(url.c_str()));
        const std::string file = "/psp2-updatelist.xml";
        if (!url.ends_with(file)) {
            refuse(kNoDownload, "nothing is downloaded for the console");
            return;
        }
        const std::string folder = url.substr(0, url.size() - file.size());
        const std::string region = folder.substr(folder.find_last_of('/') + 1);
        const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?><update_data_list><region)" +
                                attribute("id", region) +
                                R"(><version system_version="00.000.000" label="0.00"/></region></update_data_list>)";
        Bytes data;
        put64(data, xml.size());
        data.insert(data.end(), xml.begin(), xml.end());
        send_data(kHttpData, {context_}, data, [this](const MtpLink::Result&) { report(kOk); });
    });
}

// Console to PC: the console names the object and our folder, and serves it like any device.
void FolderHost::receive_object() {
    send(kTreatObject, {context_}, [this](const MtpLink::Result& r) {
        const std::uint32_t destination = rd32(r.data, 0);
        const std::uint32_t handle = rd32(r.data, 8);
        send(kGetObjectInfo, {handle}, [this, destination, handle](const MtpLink::Result& info) {
            if (rd16(info.data, 4) == 0x3001) {
                refuse(kFailedOperation, "copying a folder from the console is not supported");
                return;
            }
            const std::uint32_t size = rd32(info.data, 8);
            if (size > kMaxObject) {
                refuse(kTooLarge, "the console's object is too large");
                return;
            }
            save_object(destination, handle, size, clean_file_name(get_string(info.data, 52)));
        });
    });
}

void FolderHost::save_object(std::uint32_t destination, std::uint32_t handle, std::uint32_t size,
                             const std::string& name) {
    const Type* type = name.empty() ? nullptr : type_of(from_utf8(name));
    if (!type)  // no saves, games or licences
    {
        refuse(kNoPermission, "only music, photos and videos are taken from the console");
        return;
    }
    send(kGetObject, {handle},
         [this, destination, size, name = name, category = type->category](const MtpLink::Result& r) {
             if (r.data.size() != size) {
                 refuse(kGeneralError, name + " did not come whole");
                 return;
             }
             const Item* folder = find(destination);
             if (folder && !(folder->folder && folder->category == category))
                 folder = nullptr;
             const fs::path dir = folder ? folder->path : root_ / kFolders[category - 1];
             const std::uint32_t parent = folder ? folder->ohfi : static_cast<std::uint32_t>(category);
             std::error_code ec;
             fs::create_directories(dir, ec);
             const fs::path wanted = from_utf8(name);
             fs::path path = dir / wanted;
             for (int n = 2; fs::symlink_status(path, ec).type() != fs::file_type::not_found; n++) {
                 if (n > 999) {
                     refuse(kFailedOperation, "too many files named " + name);
                     return;
                 }
                 path =
                     dir / from_utf8(utf8(wanted.stem()) + " (" + std::to_string(n) + ")" + utf8(wanted.extension()));
             }
             std::ofstream out(path, std::ios::binary);
             out.write(reinterpret_cast<const char*>(r.data.data()), static_cast<std::streamsize>(r.data.size()));
             out.close();
             if (!out) {
                 fs::remove(path, ec);  // a piece of it: the disk is full
                 refuse(kFailedOperation, "cannot write " + name);
                 return;
             }
             log_("USB folder: received " + utf8(path.filename()));
             report(kOk, {add(path, home(parent), category, false)});
         });
}

}  // namespace vitaemu
