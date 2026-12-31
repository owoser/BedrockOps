#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>

namespace gamemod_tacz::name_tags {

enum class Scene { Excluded, Lobby, Staging, Combat, Settlement, Spectating };
enum class Side { None, Red, Blue };
enum class Label { Hidden, White, Red, Blue, StagingTeammate, StagingEnemy, Teammate, Enemy };

struct Role {
    Scene scene = Scene::Excluded;
    Side side = Side::None;
    int dimension = 0;
    std::string_view room;
    bool ffa = false;
    bool bot = false;
};

[[nodiscard]] constexpr bool playable(Role const& role) {
    return role.ffa ? role.side == Side::None : role.side != Side::None;
}

[[nodiscard]] constexpr Label teamLabel(Side side) {
    switch (side) {
    case Side::Red: return Label::Red;
    case Side::Blue: return Label::Blue;
    default: return Label::White;
    }
}

// Classification is directed. Callers exclude self before classification.
[[nodiscard]] constexpr Label classify(Role const& viewer, Role const& target, bool showBots) {
    if (viewer.bot || (target.bot && !showBots) || viewer.dimension != target.dimension || viewer.room != target.room)
        return Label::Hidden;
    if (viewer.scene == Scene::Lobby && target.scene == Scene::Lobby && viewer.room.empty()) return Label::White;
    if (viewer.room.empty()) return Label::Hidden;
    if (viewer.scene == Scene::Staging && target.scene == Scene::Staging) {
        if (!viewer.ffa && !target.ffa && viewer.side != Side::None && target.side != Side::None)
            return viewer.side == target.side ? Label::StagingTeammate : Label::StagingEnemy;
        return teamLabel(target.side);
    }
    if (viewer.scene == Scene::Settlement && target.scene == Scene::Settlement) return teamLabel(target.side);
    if (target.scene != Scene::Combat || !playable(target) || viewer.ffa != target.ffa) return Label::Hidden;
    if (viewer.scene == Scene::Spectating) return teamLabel(target.side);
    if (viewer.scene != Scene::Combat || !playable(viewer)) return Label::Hidden;
    return !viewer.ffa && viewer.side == target.side ? Label::Teammate : Label::Enemy;
}

[[nodiscard]] inline std::uint64_t revealUntil(std::uint64_t tick, double seconds) {
    auto const duration = static_cast<std::uint64_t>(std::ceil(20.0 * (std::isfinite(seconds)
        ? std::clamp(seconds, 0.5, 10.0) : 2.0)));
    return tick + std::min(duration, std::numeric_limits<std::uint64_t>::max() - tick);
}

[[nodiscard]] constexpr std::uint64_t updateWindow(std::uint64_t previous, std::uint64_t tick, std::uint64_t proposed,
                                                  bool sightTrigger, bool inFront, bool clearLine) {
    return (sightTrigger && inFront && clearLine) ? std::max(previous, proposed) : (previous > tick ? previous : 0);
}

[[nodiscard]] constexpr bool revealEnemy(std::uint64_t until, std::uint64_t tick, bool clearLine) {
    // Occlusion masks output, not the reveal window. No fresh ray means no label.
    return clearLine && tick < until;
}

} // namespace gamemod_tacz::name_tags
