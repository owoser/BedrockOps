#pragma once

#include "AppearanceSettings.h"
#include "room/RoomTypes.h"

#include <array>
#include <cstddef>

namespace gamemod_tacz::team_uniform {

// Logical piece order; the native adapter maps it explicitly to Bedrock's armor slots.
inline constexpr std::array<std::string_view, 4> kLeatherItems{
    "minecraft:leather_helmet", "minecraft:leather_chestplate", "minecraft:leather_leggings", "minecraft:leather_boots",
};

struct Uniform {
    std::uint32_t rgb;
    std::size_t pieces;

    bool operator==(Uniform const&) const = default;
};

// Countdown is still physically in the waiting room. The actual spawn transaction
// explicitly passes InGame after it has succeeded, even before the room publishes InGame.
[[nodiscard]] inline std::optional<Uniform> desiredUniform(
    TeamAppearanceConfig const& settings, bool roomAllowsUniform, GameModeType mode, RoomState state,
    TeamId team, bool alive, bool bot
) {
    if (!settings.enabled || !roomAllowsUniform || !isTeamMode(mode)
        || (team != TeamId::Red && team != TeamId::Blue) || (bot && !settings.applyToBots)) {
        return std::nullopt;
    }
    switch (state) {
    case RoomState::Waiting:
    case RoomState::Preparing:
    case RoomState::Countdown:
        if (!settings.applyInWaitingRoom) return std::nullopt;
        break;
    case RoomState::InGame:
        if (!alive) return std::nullopt;
        break;
    default:
        return std::nullopt;
    }
    auto const rgb = teamColorRgb(team == TeamId::Red ? settings.redColor : settings.blueColor);
    if (!rgb) return std::nullopt;
    if (settings.armorStyle == "helmet") return Uniform{*rgb, 1};
    if (settings.armorStyle == "full_leather") return Uniform{*rgb, kLeatherItems.size()};
    return std::nullopt;
}

} // namespace gamemod_tacz::team_uniform
