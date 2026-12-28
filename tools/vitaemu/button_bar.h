// The row of buttons below the window's picture, where they are and what they are. No window is needed for it.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "hw/board/controls.h"

namespace button_bar {

enum class What { Console, Side, Picture };  // a button of the console, which side the mouse touches, a screenshot
struct Item {
    What what;
    std::uint32_t button;  // of the console
    const char* text;
    int width;
    const char* hint;
};
inline constexpr const char* kFront = "Touch: front";
inline constexpr const char* kBack = "Touch: back";
inline constexpr const char* kScreenshot = "Screenshot";
inline constexpr std::array<Item, 6> kItems = {{
    {What::Console, vitaemu::button::power, "POWER", 78, "Power button (P)"},
    {What::Console, vitaemu::button::ps, "PS", 78, "PS button (H)"},
    {What::Console, vitaemu::button::select, "SELECT", 78, "SELECT (Backspace)"},
    {What::Console, vitaemu::button::start, "START", 78, "START (Enter)"},
    {What::Side, 0, kFront, 116, "Which side the mouse touches (B); with Shift the other one"},
    {What::Picture, 0, kScreenshot, 116, "Keeps the picture in Pictures/VitaEMU (F)"},
}};
inline constexpr int kHeight = 44, kButton = 26, kBetween = 8,
                     kApart = 24;                            // the last one before the two that are no console's
inline constexpr int kLeastWidth = 640, kLeastHeight = 363;  // of the picture
inline constexpr int kLeastPress = 100;                      // milliseconds: long enough for the console to see it

struct Box {
    int left, top, right, bottom;
    bool has(int x, int y) const { return x >= left && x < right && y >= top && y < bottom; }
};
// Where one of them is in a row that is so wide and begins so far down; `dpi`: 96 for the sizes above.
inline Box place(unsigned item, int width, int top, int dpi) {
    const auto scaled = [&](int v) { return v * dpi / 96; };
    const auto gap = [](unsigned before) {
        if (before == 0)
            return 0;
        return kItems[before].what == What::Side ? kApart : kBetween;
    };
    int all = 0;
    int left = 0;
    for (unsigned n = 0; n < kItems.size(); n++) {
        all += gap(n);
        if (n == item)
            left = all;
        all += kItems[n].width;
    }
    const int x = (width - scaled(all)) / 2 + scaled(left);
    const int y = top + scaled((kHeight - kButton) / 2);
    return {x, y, x + scaled(kItems[item].width), y + scaled(kButton)};
}
inline std::optional<unsigned> at(int x, int y, int width, int top, int dpi) {
    for (unsigned n = 0; n < kItems.size(); n++) {
        if (place(n, width, top, dpi).has(x, y))
            return n;
    }
    return std::nullopt;
}

}  // namespace button_bar
