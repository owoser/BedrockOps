#pragma once

#include <algorithm>
#include <string_view>

namespace gamemod_tacz::client::hud {
struct CombatFeedLayout {
    float iconSide = 0.f;
    float markSide = 0.f;
    float gap = 0.f;
    float textSpace = 0.f;
    float killerWidth = 0.f;
    float victimWidth = 0.f;
    float requiredWidth = 0.f;
};

[[nodiscard]] constexpr float combatFeedIconScale(std::string_view gunId, std::string_view weaponType) {
    if (gunId.find("m320") != std::string_view::npos) return .85f;
    if (weaponType == "rpg" || gunId.find("rpg7") != std::string_view::npos) return 1.10f;
    if (gunId.starts_with("bedrock_throw:")) return .65f;
    if (weaponType == "smg") return .90f;
    if (weaponType == "mg" || weaponType == "lmg" || weaponType == "sniper") return 1.05f;
    if (weaponType == "pistol") return .70f;
    return 1.f;
}

[[nodiscard]] inline CombatFeedLayout combatFeedLayout(float rowWidth, float baseIconSide, float iconScale,
                                                        bool hasMark, float killerTextWidth,
                                                        float victimTextWidth) {
    CombatFeedLayout out;
    out.iconSide = baseIconSide * iconScale;
    out.markSide = hasMark ? 13.f : 0.f;
    out.gap = std::min(4.f, std::max(1.f, rowWidth * .02f));
    out.textSpace = std::max(0.f, rowWidth - out.iconSide - out.markSide - out.gap * (hasMark ? 3.f : 2.f));

    // Keep the two measured names in proportion when the row is tight. A short
    // victim name therefore leaves most of the available text area to a long killer name.
    float const killerDemand = std::max(0.f, killerTextWidth + 2.f);
    float const victimDemand = std::max(0.f, victimTextWidth + 2.f);
    float const totalDemand = killerDemand + victimDemand;
    float const textScale = totalDemand > out.textSpace && totalDemand > 0.f ? out.textSpace / totalDemand : 1.f;
    out.killerWidth = killerDemand * textScale;
    out.victimWidth = victimDemand * textScale;
    out.requiredWidth = out.iconSide + out.markSide + out.gap * (hasMark ? 3.f : 2.f) +
                        out.killerWidth + out.victimWidth;
    return out;
}
} // namespace gamemod_tacz::client::hud
