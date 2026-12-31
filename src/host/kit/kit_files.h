// The PC's side of host0:, a folder of this PC that a development kit's programs see as
// their own: the DECI4P file service (DRFP), one request and its answer after another.
// docs/kit.md.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

class KitFiles {  // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
public:
    // std::filesystem::filesystem_error if there is no such folder.
    KitFiles(const std::filesystem::path& folder, bool may_write);

    static bool is_request(ByteSpan packet);
    // The answers to a request, in their order. Many writes have none: what goes wrong with
    // them is told with the next that has one.
    std::vector<Bytes> answer(ByteSpan request);

    // The file or folder that a program's name means. An error of the service: a name that
    // leads out of the folder, by dots, a drive or a link, or that Windows takes for
    // something else.
    std::uint32_t find(const std::string& name, std::filesystem::path& path) const;

private:
    struct File {  // NOLINT(bugprone-exception-escape): MSVC's streams and paths may throw when moved
        std::fstream stream;
        std::filesystem::path path;
        bool writes = false, appends = false;
        std::uint32_t failed = 0;  // a write without an answer
    };
    struct Folder {
        std::vector<std::filesystem::path> entries;
        std::size_t next = 0;
    };
    std::vector<Bytes> read(ByteSpan request);
    std::uint32_t write(ByteSpan request, bool& silent);
    std::uint32_t open(const std::filesystem::path& path, std::uint32_t flags, int& number);
    std::uint32_t open_folder(const std::filesystem::path& path, int& number);
    std::uint32_t state(const std::filesystem::path& path, Bytes& out) const;
    std::uint32_t set_state(const std::filesystem::path& path, std::uint32_t which, ByteSpan state) const;
    int free_number() const;

    std::filesystem::path folder_;
    const bool may_write_;
    std::map<int, File> files_;
    std::map<int, Folder> folders_;
};

}  // namespace vitaemu
