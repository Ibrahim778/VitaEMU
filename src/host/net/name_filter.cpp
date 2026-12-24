#include "host/net/name_filter.h"

#include <string_view>

namespace vitaemu::net {

namespace {

// PlayStation Network and Sony's console services. A name is refused if it is one of these or ends in one.
constexpr std::string_view kRefused[] = {
    "playstation.net",  "playstation.com", "playstation.org", "sonyentertainmentnetwork.com",
    "scea.com",         "scee.net",  // Sony Computer Entertainment's own, of America and of Europe
};

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

}  // namespace

bool name_refused(const std::string& name) {
    std::string_view whole = name;
    if (whole.ends_with('.'))
        whole.remove_suffix(1);
    for (const std::string_view domain : kRefused) {
        if (whole.size() < domain.size())
            continue;
        const std::size_t at = whole.size() - domain.size();
        if (at && whole[at - 1] != '.')  // whole labels only
            continue;
        std::size_t i = 0;
        while (i < domain.size() && lower(whole[at + i]) == domain[i])
            i++;
        if (i == domain.size())
            return true;
    }
    return false;
}

}  // namespace vitaemu::net
