#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace gamemod_tacz {

struct NameTagConfig {
    bool enabled = true;
    bool lobbyAlwaysVisible = true;
    bool teammateAlwaysVisible = true;
    bool teammateThroughWalls = true;
    bool revealOnSight = true;
    bool revealOnDamageDealt = true;
    bool revealOnDamageReceived = true;
    bool showBotNameTags = true;
    bool spawnProtectionVisuals = true;
    double enemyVisibleSeconds = 2.0;
    std::string spawnProtectionColor = "#67FFFF";
    // Enemy occlusion is an invariant, not a server or client preference.
    bool operator==(NameTagConfig const&) const = default;
};

struct TeamAppearanceConfig {
    bool enabled = true;
    bool applyInWaitingRoom = true;
    bool applyToBots = true;
    std::string armorStyle = "full_leather";
    std::string redColor = "#CC2222";
    std::string blueColor = "#2266EE";
    bool operator==(TeamAppearanceConfig const&) const = default;
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(NameTagConfig, enabled, lobbyAlwaysVisible, teammateAlwaysVisible,
    teammateThroughWalls, revealOnSight, revealOnDamageDealt, revealOnDamageReceived, showBotNameTags, spawnProtectionVisuals, enemyVisibleSeconds, spawnProtectionColor)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TeamAppearanceConfig, enabled, applyInWaitingRoom, applyToBots, armorStyle, redColor, blueColor)

inline std::optional<std::uint32_t> teamColorRgb(std::string_view text) {
    if (text.size() != 7 || text.front() != '#') return std::nullopt;
    std::uint32_t rgb = 0;
    auto const end = text.data() + text.size();
    auto const result = std::from_chars(text.data() + 1, end, rgb, 16);
    if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
    return rgb;
}

struct AppearanceSettings {
    NameTagConfig nameTags;
    TeamAppearanceConfig teamAppearance;

    [[nodiscard]] bool valid() const {
        auto const seconds = nameTags.enemyVisibleSeconds;
        auto const& team = teamAppearance;
        auto const red = teamColorRgb(team.redColor), blue = teamColorRgb(team.blueColor);
        return std::isfinite(seconds) && seconds >= 0.5 && seconds <= 10.0 && red && blue && *red != *blue
            && teamColorRgb(nameTags.spawnProtectionColor)
            && (team.armorStyle == "full_leather" || team.armorStyle == "helmet");
    }

    // Disk upgrades may fill missing keys and ignore extensions. Wire edits must be complete,
    // correctly typed and contain only the two settings groups we actually understand.
    static std::optional<AppearanceSettings> read(nlohmann::json const& root, bool fromDisk = false) {
        if (!root.is_object()) return std::nullopt;
        auto readGroup = [&](char const* key, auto& group) {
            auto const it = root.find(key);
            if (it == root.end()) return fromDisk;
            if (!it->is_object()) return false;
            nlohmann::json values = group;
            if (!fromDisk && it->size() != values.size()) return false;
            for (auto& [field, v] : values.items()) {
                auto const item = it->find(field);
                if (item == it->end()) {
                    if (!fromDisk) return false;
                    continue;
                }
                if (v.is_number() ? !item->is_number() : v.type() != item->type()) return false;
                v = *item;
            }
            values.get_to(group);
            return true;
        };
        AppearanceSettings result;
        if (!readGroup("nameTags", result.nameTags) || !readGroup("teamAppearance", result.teamAppearance)
            || !result.valid()) return std::nullopt;
        return result;
    }
};

} // namespace gamemod_tacz
