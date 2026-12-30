#pragma once

#include <algorithm>
#include <cmath>
#include <string_view>

#include "ui/UiRenderer.h"

namespace gamemod_tacz::client::hud {
struct ThrowableHudLayout {
    ui::Rect icon, name, current, separator, reserve, hint;
};

// All measurements are screen pixels. Only the vanilla bar follows the game's GUI scale.
[[nodiscard]] inline ThrowableHudLayout throwableHudLayout(float width, float height, float guiScale,
                                                           float labelHeight, float countHeight, float nameWidth,
                                                           float currentWidth, float separatorWidth,
                                                           float reserveWidth, float hintWidth) {
    width = std::round(width);
    height = std::round(height);
    float const margin = std::clamp(std::round(height * .025f), 14.f, 48.f);
    float const right = width - margin;
    // Nine slots, selection border and room for the centered item tooltip.
    float const barRight = std::ceil(width * .5f + 102.f * guiScale);
    float const beside = right - barRight - 12.f;
    float const icon = std::clamp(std::round(height * .056f), 44.f, 72.f);
    float const leading = icon + 10.f;
    bool const hasReserve = reserveWidth > 0.f;
    constexpr float separatorGap = 2.f;
    float const numbers = currentWidth + (hasReserve ? separatorWidth + 2.f * separatorGap + reserveWidth : 0.f);
    float const inlineWidth = numbers + (hasReserve ? 14.f + hintWidth : 0.f);
    bool const wrap = hasReserve && leading + inlineWidth > beside;
    float const content = std::max(nameWidth, wrap ? std::max(numbers, hintWidth) : inlineWidth);
    float const column = std::min(content, width - 2.f * margin - leading);
    float const body = labelHeight + 3.f + countHeight + (wrap ? 3.f + labelHeight : 0.f);
    // When even a separate hint row cannot fit, clear the bar, hearts and item tooltip vertically.
    float const bottom = height - margin - (leading + column > beside ? std::ceil(72.f * guiScale) : 0.f);
    if (column < numbers || bottom < std::max(body, icon)) return {};
    float const x = right - column;
    float const top = bottom - std::max(body, icon);
    float const y = top + std::floor(std::max(0.f, icon - body) * .5f);
    float const row = y + labelHeight + 3.f;
    ThrowableHudLayout out{};
    out.icon = {x - leading, top + std::floor(std::max(0.f, body - icon) * .5f), icon, icon};
    out.name = {x, y, column, labelHeight};
    out.current = {x, row, currentWidth, countHeight};
    if (hasReserve) {
        out.separator = {x + currentWidth + separatorGap, row, separatorWidth, countHeight};
        out.reserve = {out.separator.x + separatorWidth + separatorGap, row, reserveWidth, countHeight};
        out.hint = wrap ? ui::Rect{x, row + countHeight + 3.f, column, labelHeight}
                        : ui::Rect{x + numbers + 14.f, row, hintWidth, countHeight};
    }
    return out;
}

struct ThrowableHudCounts {
    int current = 0;
    int reserve = 0;
    bool differentType = false;
};

[[nodiscard]] constexpr ThrowableHudCounts throwableHudCounts(std::string_view activeId, int activeCount,
                                                               std::string_view otherId, int otherCount) {
    activeCount = std::max(0, activeCount);
    otherCount = std::max(0, otherCount);
    if (!activeId.empty() && activeId == otherId) return {activeCount + otherCount, 0, false};
    bool const differentType = !activeId.empty() && !otherId.empty() && otherCount > 0;
    return {activeCount, differentType ? otherCount : 0, differentType};
}

[[nodiscard]] constexpr bool shouldShowThrowableHud(bool inActiveMatch, bool spectator, bool respawnLocked,
                                                     bool roundDeployment, bool modal, bool scoreboardHeld,
                                                     std::string_view activeId, std::string_view heldItemId,
                                                     ThrowableHudCounts counts) {
    return inActiveMatch && !spectator && !respawnLocked && !roundDeployment && !modal && !scoreboardHeld &&
           !activeId.empty() && activeId == heldItemId && counts.current > 0;
}
} // namespace gamemod_tacz::client::hud
