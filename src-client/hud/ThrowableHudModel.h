#pragma once

#include <algorithm>
#include <string_view>

namespace gamemod_tacz::client::hud {
struct ThrowableHudCounts {
    int current = 0;
    int reserve = 0;
};

[[nodiscard]] constexpr ThrowableHudCounts throwableHudCounts(std::string_view activeId, int activeCount,
                                                               std::string_view otherId, int otherCount) {
    activeCount = std::max(0, activeCount);
    otherCount = std::max(0, otherCount);
    if (!activeId.empty() && activeId == otherId) return {activeCount + otherCount, 0};
    return {activeCount, otherCount};
}

[[nodiscard]] constexpr bool shouldShowThrowableHud(bool inActiveMatch, bool spectator, bool respawnLocked,
                                                     bool roundDeployment, bool modal, bool scoreboardHeld,
                                                     std::string_view activeId, std::string_view heldItemId,
                                                     ThrowableHudCounts counts) {
    return inActiveMatch && !spectator && !respawnLocked && !roundDeployment && !modal && !scoreboardHeld &&
           !activeId.empty() && activeId == heldItemId && counts.current > 0;
}
} // namespace gamemod_tacz::client::hud
