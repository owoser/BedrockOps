#pragma once

#include "armory/ProductRules.h"

#include <optional>
#include <unordered_map>

namespace gamemod_tacz::products {

struct Target {
    std::string type;
    std::string id;
    std::string skuId;
    bool operator==(Target const&) const = default;
};

struct Row {
    Target target;
    std::string key;
    std::string name;
    std::string category;
    std::string entity;
    std::string attachmentSlot;
    std::string iconItemId;
    std::size_t productIndex = static_cast<std::size_t>(-1);
    bool backingEnabled = false;
};

struct CatalogView {
    ShopCatalog catalog;
    std::vector<ArmoryItem> armory;
    std::vector<PresetKit> kits;
    std::vector<Row> rows;
    std::unordered_map<std::string, GroupState> groups;
    std::vector<std::string> keys;
    std::string fingerprint;

    [[nodiscard]] ShopItem const* sku(Row const& row) const;
    [[nodiscard]] Row const* find(Target const& target) const;
    [[nodiscard]] Row const* findSku(std::string_view skuId) const;
    [[nodiscard]] bool canList(Row const& row) const;
    [[nodiscard]] bool canSell(Row const& row) const;
    [[nodiscard]] economy::PurchasePolicy purchasePolicy(std::string_view skuId) const;
    [[nodiscard]] std::string_view status(Row const& row) const;
};

[[nodiscard]] CatalogView view();
[[nodiscard]] nlohmann::json playerCatalogSnapshot();
[[nodiscard]] std::optional<nlohmann::json> playerInventorySnapshot(std::string_view uuid);
// Called on the main server thread when an external import/edit publishes state.
void invalidate();
[[nodiscard]] bool mutate(CatalogView const& current, std::string_view op, Target const& target,
                           nlohmann::json const& payload, std::string& message);
[[nodiscard]] bool changeSourceArchive(std::string_view type, std::string_view id, bool archive, std::string& message);
// Refresh reads all game item templates first, then validates shop lifecycle and alias identities.
[[nodiscard]] bool reload(std::string& message);

} // namespace gamemod_tacz::products
