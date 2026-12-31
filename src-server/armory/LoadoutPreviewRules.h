#pragma once

#include <string>
#include <string_view>

namespace gamemod_tacz::armory_preview {

[[nodiscard]] inline bool isHeavyPresetGun(bool armoryHeavy, std::string_view packGunType,
                                           std::string_view gunId) noexcept {
    return armoryHeavy || packGunType == "rpg" || packGunType == "rocket_launcher"
        || gunId == "tacz:rpg7" || gunId == "tacz:m320";
}

[[nodiscard]] inline bool selectFirstHeavyPresetGun(std::string& selectedGunId, std::string_view gunId) {
    if (!selectedGunId.empty() || gunId.empty()) return false;
    selectedGunId.assign(gunId);
    return true;
}

} // namespace gamemod_tacz::armory_preview
