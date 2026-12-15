#pragma once

#include "ui/UiRenderer.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace gamemod_tacz::client::ui {
struct DropdownOption {
    std::string label;
    bool checked = false;
    bool enabled = true;
};

// A popup is one layer, independent of its owner view's scrolling and text focus.
// Its options/callback and hit rectangle must be refreshed by the owner each frame.
struct DropdownState {
    std::string id;
    Rect panel{};
    std::vector<DropdownOption> options;
    std::function<void(std::size_t)> select;
    int offset = 0, active = -1, capacity = 0;
    bool submitted = false, multi = false, initialized = false;
    bool keyboard = false;
    Point lastMouse{};
};
struct DropdownAnchor {
    std::string id;
    std::function<void()> open;
};
} // namespace gamemod_tacz::client::ui
