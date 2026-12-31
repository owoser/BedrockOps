#pragma once

#include "armory/ArmoryManager.h"

namespace gamemod_tacz::products {

using economy::ShopCatalog;
using economy::ShopCategory;
using economy::ShopItem;

// Commerce identity is intentionally broader than an equipment-template ID.
// Two views of the same game item must not create independent publication gates.
[[nodiscard]] inline std::string armoryKey(ArmoryItem const& row) {
    if (!row.taczEntityId.empty()) {
        return std::string(row.category == ArmoryCategory::Attachment ? "attachment:"
                : row.category == ArmoryCategory::Throwable ? "throwable:" : "weapon:")
             + detail::toAsciiLower(row.taczEntityId);
    }
    if (!row.iconItemId.empty() && row.iconItemId != "minecraft:iron_horse_armor") {
        return "item:" + detail::toAsciiLower(row.iconItemId);
    }
    return "armory:" + detail::toAsciiLower(row.id);
}

[[nodiscard]] inline std::string presetKey(std::string_view id) { return "preset:" + detail::toAsciiLower(id); }

[[nodiscard]] inline std::string productKey(ShopItem const& product, std::vector<ArmoryItem> const& rows) {
    if (!product.permanent || product.category == ShopCategory::Supply) {
        return "supply:" + detail::toAsciiLower(product.itemId);
    }
    if (product.category == ShopCategory::Preset) return presetKey(product.itemId);
    auto const id = detail::toAsciiLower(product.itemId);
    auto const row = std::ranges::find_if(rows, [&](auto const& r) { return detail::toAsciiLower(r.id) == id; });
    if (row != rows.end()) return armoryKey(*row);
    auto const entity = resolveShopTaczEntityId(id, rows);
    if (!entity.empty()) return std::string(product.category == ShopCategory::Attachment ? "attachment:"
        : product.category == ShopCategory::Throwable ? "throwable:" : "weapon:")
        + detail::toAsciiLower(entity);
    // Legacy vanilla item IDs may be namespaced or stored without the prefix.
    auto const vanillaId = id.find(':') == std::string::npos ? "minecraft:" + id : id;
    if (std::ranges::any_of(rows, [&](auto const& r) {
        return r.taczEntityId.empty() && detail::toAsciiLower(r.iconItemId) == vanillaId;
    })) return "item:" + vanillaId;
    return "armory:" + id;
}

struct GroupState {
    std::size_t count = 0;
    bool listed = false;
    bool archived = false;
    [[nodiscard]] bool canArchive() const { return count != 0 && !listed && !archived; }
};

[[nodiscard]] inline GroupState groupState(ShopCatalog const& catalog, std::string_view key,
                                           std::vector<ArmoryItem> const& rows) {
    GroupState state;
    for (auto const& product : catalog.items) if (productKey(product, rows) == key) {
        ++state.count;
        state.listed |= product.enabled;
        state.archived |= product.archived;
    }
    return state;
}

// Existing SKU records without a price/access requirement are usable only while
// listed; historically unmanaged kits remain usable independently of commerce.
[[nodiscard]] inline bool presetAccessible(ShopCatalog const& catalog, std::string_view id, bool owned) {
    bool hasProduct = false;
    for (auto const& product : catalog.items) {
        if (!product.permanent || product.category != ShopCategory::Preset || product.itemId != id) continue;
        hasProduct = true;
        if (owned || (!product.archived && product.enabled && armory_access::isFreeProduct(product))) return true;
    }
    return !hasProduct;
}

} // namespace gamemod_tacz::products
