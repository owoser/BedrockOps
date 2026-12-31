#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gamemod_tacz::throwable_defaults {

struct Item {
    std::string_view armoryId;
    std::string_view itemId;
    std::string_view displayName;
    std::string_view englishName;
};

inline constexpr std::array<Item, 4> items{{
    {"throwable:m67_frag", "bedrock_throw:m67_frag", "M67 破片手雷", "M67 Frag"},
    {"throwable:m18_smoke", "bedrock_throw:m18_smoke", "M18 烟雾弹", "M18 Smoke"},
    {"throwable:m84_flash", "bedrock_throw:m84_flash", "M84 闪光弹", "M84 Flash"},
    {"throwable:molotov", "bedrock_throw:molotov", "燃烧瓶", "Molotov"},
}};

[[nodiscard]] constexpr Item const* findArmoryId(std::string_view id) noexcept {
    for (auto const& item : items) if (item.armoryId == id) return &item;
    return nullptr;
}

[[nodiscard]] constexpr Item const* findIdentity(std::string_view identity) noexcept {
    for (auto const& item : items) {
        if (item.armoryId == identity || item.itemId == identity) return &item;
    }
    return nullptr;
}

[[nodiscard]] constexpr std::string_view displayNameFor(std::string_view identity, std::string_view currentName) noexcept {
    auto const* item = findIdentity(identity);
    if (!item) return currentName;
    if (currentName.empty() || currentName == item->displayName || currentName == item->englishName
        || currentName == item->armoryId || currentName == item->itemId
        || (currentName.starts_with("item.") && currentName.substr(5) == item->itemId)) return item->displayName;
    return currentName;
}

template <typename Resolve>
[[nodiscard]] std::vector<std::string> resolveSelected(std::vector<std::string> const& selected, Resolve&& resolve) {
    std::vector<std::string> result;
    auto const count = selected.size() < 2 ? selected.size() : 2;
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (auto itemId = resolve(selected[i]); itemId && !itemId->empty()) result.push_back(std::move(*itemId));
    }
    return result;
}

} // namespace gamemod_tacz::throwable_defaults
