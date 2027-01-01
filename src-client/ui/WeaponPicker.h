#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace gamemod_tacz::client::ui::weapon_picker {

// Keep the type numbers shared with the administration catalogue. A weapon's
// type controls its filter. The server's armory category controls its slot.
inline constexpr std::array<std::string_view, 8> labels{
    "全部分类", "步枪", "冲锋枪", "狙击枪", "机枪", "霰弹枪", "手枪", "其他"};
inline constexpr std::array<std::string_view, 7> types{
    "rifle", "smg", "sniper", "mg", "shotgun", "pistol", "rpg"};

constexpr int typeIndex(std::string_view type) {
    if (type == "dmr") type = "sniper";
    if (type == "lmg") type = "mg";
    auto const it = std::ranges::find(types, type);
    return it == types.end() ? 9 : 1 + static_cast<int>(it - types.begin());
}

constexpr bool fitsSlot(std::string_view slot, bool secondary, int type) {
    if (!slot.empty()) return slot == (secondary ? "secondary" : "primary");
    // Snapshots without a slot use traditional TaCZ types.
    return secondary ? type == 6 : type >= 1 && type <= 5;
}

constexpr std::size_t filterIndex(int type) {
    return type >= 1 && type <= 6 ? static_cast<std::size_t>(type) : labels.size() - 1;
}

struct Filter {
    std::string query;
    std::size_t category = 0;
    bool unlockedOnly = false;

    [[nodiscard]] bool accepts(int type, bool unlocked) const {
        return (!unlockedOnly || unlocked) && (!category || category == filterIndex(type));
    }
};

struct Choice {
    std::size_t index;
    bool unlocked;
    bool equipped;
};

// Retain catalogue order within a group. A revoked item still referenced by
// a saved plan must never be promoted ahead of usable weapons.
inline void sortChoices(std::vector<Choice>& choices) {
    std::stable_sort(choices.begin(), choices.end(), [](Choice a, Choice b) {
        auto rank = [](Choice c) { return !c.unlocked ? 2 : c.equipped ? 0 : 1; };
        return rank(a) < rank(b);
    });
}
} // namespace gamemod_tacz::client::ui::weapon_picker
