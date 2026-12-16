#pragma once
#include "ui/UiRenderer.h"
#include <array>
class LocalPlayer;

namespace gamemod_tacz::client::ui {
// The tick copies only the composited face. No borrowed image pointers survive the call.
struct LocalFace {
    std::array<Color, 256> pixels{};
    int side = 0;
    void sample(LocalPlayer const*, bool outer);
    bool draw(UiRenderer&, Rect) const;
};
} // namespace gamemod_tacz::client::ui
