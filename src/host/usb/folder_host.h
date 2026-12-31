// Our own PC side of Content Manager: offers one folder (Videos, Music, Photos) to the
// console. The console asks with events, this answers with MTP transactions.
// The protocol is written down in docs/usb/content-manager.md.
#pragma once

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "core/scheduler.h"
#include "host/usb/mtp_link.h"
#include "host/usb/usb_driver.h"

namespace vitaemu {

// The machine's date and time, in seconds since 1970-01-01 UTC.
using MachineClock = std::function<std::int64_t()>;

// What a file's own header says. Zero means "not found"; the console reads the file itself
// after a copy, so this only fills the lists.
struct MediaInfo {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t duration_ms = 0;
    int codec = 0;  // the protocol's codec number
};
// `head` is the start of a file of `size` bytes (all of it for MP4); `ext` is lower case,
// with its dot. Never throws for anything a file holds.
MediaInfo media_info(std::string_view ext, ByteSpan head, std::uint64_t size);

// A name the console sent, made safe to create in a folder: no path, no drive, no name
// Windows keeps for itself, at most 240 bytes. Empty if nothing usable is left.
std::string clean_file_name(const std::string& name);

class FolderHost final : public MtpProgram {
public:
    FolderHost(std::filesystem::path root, Scheduler& scheduler, UsbLog log, MachineClock clock);
    ~FolderHost() override;
    FolderHost(const FolderHost&) = delete;
    FolderHost& operator=(const FolderHost&) = delete;
    FolderHost(FolderHost&&) = delete;
    FolderHost& operator=(FolderHost&&) = delete;

    void attached(MtpLink& link) override;
    void detached() override;
    void event(const MtpMessage& message) override;

private:
    struct Item {
        std::uint32_t ohfi = 0;
        std::uint32_t parent = 0;  // 1 to 3; for a file also a folder item
        int category = 0;          // 1 Music, 2 Photos, 3 Videos
        bool folder = false;
        std::filesystem::path path;
        std::string name;  // UTF-8
        std::uint64_t size = 0;
        std::int64_t time = 0;
    };
    using Next = std::function<void(const MtpLink::Result&)>;

    void scan(const std::filesystem::path& dir, int category, int depth);
    std::uint32_t add(const std::filesystem::path& path, std::uint32_t parent, int category, bool folder);
    std::uint32_t loose(int category);
    std::uint32_t home(std::uint32_t parent);
    const Item* find(std::uint32_t ohfi) const;
    std::vector<const Item*> children(std::uint32_t parent) const;
    std::uint64_t total_size(const Item& item) const;
    std::string metadata(const std::vector<const Item*>& items, std::size_t first_index) const;
    std::string element(const Item& item, std::size_t index) const;

    // One transaction, started a little later. `next` gets an OK answer; any other answer
    // ends the console's task with an error.
    void send(std::uint16_t code, std::vector<std::uint32_t> parameters, Next next);
    void send_data(std::uint16_t code, std::vector<std::uint32_t> parameters, Bytes data, Next next);
    void start(MtpMessage command, bool has_data, Bytes data, Next next);
    void later(std::function<void()> fn);
    void connect();
    void next_event();
    void handle(const MtpMessage& event);
    void report(std::uint16_t result, const std::vector<std::uint32_t>& extra = {});
    void refuse(std::uint16_t result, const std::string& why);
    void finish();

    void send_count(std::uint32_t parent);
    void send_list();
    void send_one(std::uint32_t ohfi);
    void send_total();
    void search();
    void send_storage();
    void send_object(std::uint32_t ohfi, std::uint32_t target);
    void send_thumbnail(std::uint32_t ohfi);
    void send_part();
    void send_url();
    void receive_object();
    void save_object(std::uint32_t destination, std::uint32_t handle, std::uint32_t size, const std::string& name);

    std::filesystem::path root_;
    Scheduler& scheduler_;
    UsbLog log_;
    MachineClock clock_;
    MtpLink* link_ = nullptr;
    std::vector<Item> items_;             // item n has OHFI 256 + n
    std::map<int, std::uint32_t> loose_;  // by category: the folder that shows the files in none
    std::deque<MtpMessage> events_;
    std::uint64_t pending_ = 0;  // the scheduled step, 0 for none
    std::uint32_t transaction_ = 0;
    std::uint32_t context_ = 0;  // the console's task being answered
    bool working_ = false;       // connecting, or answering an event
    bool connected_ = false;
    bool cancelled_ = false;
};

}  // namespace vitaemu
