#include "admin/ProductAdmin.h"

#include "armory/ThrowableDefaults.h"
#include "economy/EconomyService.h"

#include <unordered_set>
#include <utility>

namespace gamemod_tacz::products {
namespace {
using json = nlohmann::json;


economy::EconomyService& economyService() { return economy::EconomyService::getInstance(); }
ArmoryManager& armoryManager() { return ArmoryManager::getInstance(); }
std::uint64_t generation = 0;

bool reject(std::string& message, std::string_view reason) {
    message = reason;
    return false;
}

std::string makeFingerprint(CatalogView const& view) {
    // Used to invalidate short-lived OP tickets, not as permission or a signature.
    return std::to_string(generation) + ':' + view.catalog.catalogHash;
}

ArmoryItem const* selectBacking(ShopItem const& product, std::string_view key, std::vector<ArmoryItem> const& rows) {
    ArmoryItem const* selected = nullptr;
    for (auto const& row : rows) {
        if (armoryKey(row) != key) continue;
        if (row.id == product.itemId) return &row;
        if (!selected || (!selected->enabled && row.enabled) || (selected->enabled == row.enabled && row.id < selected->id)) {
            selected = &row;
        }
    }
    return selected;
}

std::string unusedSku(CatalogView const& view, std::string const& preferred, std::string_view type) {
    if (!view.findSku(preferred)) return preferred;
    std::string const prefix = "bo_" + std::string(type) + ":" + preferred;
    for (unsigned i = 0;; ++i) {
        auto const id = i == 0 ? prefix : prefix + '_' + std::to_string(i);
        if (!view.findSku(id)) return id;
    }
}

std::string visibleProductName(ShopItem const& product, std::vector<ArmoryItem> const& armory) {
    if (product.category != ShopCategory::Throwable) return product.displayName;
    auto name = throwable_defaults::displayNameFor(product.itemId, product.displayName);
    if (name == product.displayName) {
        auto const entityId = resolveShopTaczEntityId(product.itemId, armory);
        name = throwable_defaults::displayNameFor(entityId, product.displayName);
    }
    return std::string(name);
}

bool savePrice(json const& payload, ShopItem& product, std::string& message) {
    if (!payload.contains("currency") || !payload.contains("price")) return reject(message, "必须指定真实币种与售价");
    if (!payload.at("currency").is_string()) return reject(message, "币种无效，请选择击杀点或竞技币");
    auto const currency = payload.at("currency").get<std::string>();
    if (currency == "kill_points") product.currency = economy::CurrencyType::KillPoints;
    else if (currency == "arena_coins") product.currency = economy::CurrencyType::ArenaCoins;
    else return reject(message, "币种无效，请选择击杀点或竞技币");
    try {
        economy::detail::readInteger(payload.at("price"), product.price);
    } catch (std::exception const&) {
        return reject(message, "售价无效，必须填写整数");
    }
    if (product.price < 0 || product.price > 9'999'999) return reject(message, "售价必须是 0 到 9999999 的整数");
    if (auto const it = payload.find("originalPrice"); it != payload.end()) {
        economy::detail::readInteger(*it, product.originalPrice);
    } else if (product.originalPrice > 0 && product.originalPrice < product.price) {
        // An outdated comparison price must not prevent an ordinary price increase.
        product.originalPrice = 0;
    }
    if (auto const it = payload.find("limitPerPlayer"); it != payload.end()) {
        economy::detail::readInteger(*it, product.limitPerPlayer);
    }
    if (auto const it = payload.find("prerequisiteItemId"); it != payload.end()) it->get_to(product.prerequisiteItemId);
    if (auto const it = payload.find("description"); it != payload.end()) it->get_to(product.description);
    if (auto const it = payload.find("displayName"); it != payload.end()) it->get_to(product.displayName);
    if (product.displayName.empty() || product.displayName.size() > 256 || product.description.size() > 2048) {
        return reject(message, "商品名称或描述不合法");
    }
    return true;
}

} // namespace

ShopItem const* CatalogView::sku(Row const& row) const {
    return row.productIndex < catalog.items.size() ? &catalog.items[row.productIndex] : nullptr;
}

Row const* CatalogView::find(Target const& target) const {
    auto const it = std::ranges::find(rows, target, &Row::target);
    return it == rows.end() ? nullptr : &*it;
}

Row const* CatalogView::findSku(std::string_view skuId) const {
    if (skuId.empty()) return nullptr;
    auto const it = std::ranges::find_if(rows, [&](auto const& row) { return row.target.skuId == skuId; });
    return it == rows.end() ? nullptr : &*it;
}

bool CatalogView::canList(Row const& row) const {
    auto const* item = sku(row);
    auto const& state = groups.at(row.key);
    // Retain distinct legacy SKU rows/history but only one offer per resolved product may be published anew.
    return item && !item->enabled && !state.listed && !state.archived && row.backingEnabled;
}

bool CatalogView::canSell(Row const& row) const {
    auto const* item = sku(row);
    return item && !groups.at(row.key).archived && (!item->permanent || row.backingEnabled);
}

economy::PurchasePolicy CatalogView::purchasePolicy(std::string_view skuId) const {
    economy::PurchasePolicy policy;
    auto const* row = findSku(skuId);
    if (!row) return policy; // The store returns ItemNotFound after checking nonce replay.
    policy.canSell = canSell(*row);
    auto const* item = sku(*row);
    if (!policy.canSell || !item || !item->permanent) return policy;
    policy.taczEntityId = row->entity;
    policy.iconItemId = row->iconItemId;
    std::unordered_set<std::string> identities;
    auto addIdentity = [&](std::string const& id) {
        if (id != item->itemId && economy::detail::validKey(id) && identities.insert(id).second) {
            policy.entitlementAliases.push_back(id);
        }
    };
    for (std::size_t i = 0; i < catalog.items.size(); ++i) {
        if (keys[i] == row->key) addIdentity(catalog.items[i].itemId);
    }
    if (row->target.type == "armory") for (auto const& source : armory) {
        if (armoryKey(source) != row->key) continue;
        addIdentity(source.id);
        addIdentity(source.taczEntityId);
    }
    return policy;
}

nlohmann::json playerCatalogSnapshot() {
    auto const stock = view();
    auto snapshot = economyService().exportCatalogSnapshot();
    for (auto& item : snapshot.at("items")) {
        auto const id = item.at("itemId").get_ref<std::string const&>();
        item["taczEntityId"] = resolveShopTaczEntityId(id, stock.armory);
        auto const* row = stock.findSku(item.at("skuId").get_ref<std::string const&>());
        if (row && item.at("category").get<ShopCategory>() == ShopCategory::Throwable) item["displayName"] = row->name;
        if (row && !stock.canSell(*row)) {
            // Keep presentation and availability changes in the derived snapshot, without rewriting catalog storage or player ownership.
            item["enabled"] = false;
        }
    }
    return snapshot;
}

std::optional<nlohmann::json> playerInventorySnapshot(std::string_view uuid) {
    auto state = economyService().exportClientSnapshot(uuid);
    if (!state) return std::nullopt;
    // Keep the inventory wire schema separate from the economy store's aggregate
    // view; send the filtered storefront only through ShopCatalog.
    return json{{"wallet", std::move(state->at("wallet"))},
        {"ownership", std::move(state->at("ownerships"))},
        {"supplies", std::move(state->at("supplies"))},
        {"purchaseLimitsRemaining", std::move(state->at("purchaseLimitsRemaining"))}};
}

std::string_view CatalogView::status(Row const& row) const {
    auto const* item = sku(row);
    // A mixed legacy group blocks storefront sales, but the stray enabled row
    // must still be shown as requiring delist so the OP can repair the group.
    if (item && item->enabled) return "listed";
    if (groups.at(row.key).archived) return "archived";
    return item ? "delisted" : "unlisted";
}

void invalidate() { ++generation; }

CatalogView view() {
    CatalogView result;
    result.catalog = economyService().getCatalog();
    result.armory = armoryManager().getAllItems();
    result.kits = armoryManager().getAllKits();
    result.keys.reserve(result.catalog.items.size());
    for (std::size_t i = 0; i < result.catalog.items.size(); ++i) {
        auto const& sku = result.catalog.items[i];
        auto key = productKey(sku, result.armory);
        auto& state = result.groups[key];
        ++state.count;
        state.listed |= sku.enabled;
        state.archived |= sku.archived;
        result.keys.push_back(key);
        Row row{{"armory", sku.itemId, sku.skuId}, std::move(key), visibleProductName(sku, result.armory),
            std::string(economy::toString(sku.category)), {}, {}, {}, i, false};
        if (!sku.permanent || sku.category == ShopCategory::Supply) {
            row.target.type = "supply";
            row.target.id = sku.skuId;
            row.backingEnabled = !sku.permanent && sku.category == ShopCategory::Supply;
        } else if (sku.category == ShopCategory::Preset) {
            row.target.type = "preset";
            auto const kit = std::ranges::find(result.kits, sku.itemId, &PresetKit::id);
            if (kit != result.kits.end()) {
                row.iconItemId = kit->iconItemId;
                row.backingEnabled = kit->enabled && !kit->items.empty();
            }
        } else if (auto const* armory = selectBacking(sku, row.key, result.armory)) {
            row.target.id = armory->id;
            row.category = std::string(armory_access::shopCategoryName(armory->category));
            row.iconItemId = armory->iconItemId;
            row.entity = armory->taczEntityId;
            if (armory->attachmentSlot) row.attachmentSlot = toSlotName(*armory->attachmentSlot);
            row.backingEnabled = armory->enabled && !armory->rawItemNbtB64.empty()
                && armory_access::shopCategoryMatches(armory->category, sku.category);
        }
        result.rows.push_back(std::move(row));
    }
    for (auto const& item : result.armory) {
        auto key = armoryKey(item);
        if (result.groups.try_emplace(key).first->second.count != 0) continue;
        result.rows.push_back({{"armory", item.id, {}}, std::move(key), ArmoryManager::displayLabel(item),
            std::string(armory_access::shopCategoryName(item.category)), item.taczEntityId,
            item.attachmentSlot ? std::string(toSlotName(*item.attachmentSlot)) : std::string{}, item.iconItemId,
            static_cast<std::size_t>(-1), item.enabled && !item.rawItemNbtB64.empty()});
    }
    for (auto const& kit : result.kits) {
        auto key = presetKey(kit.id);
        if (result.groups.try_emplace(key).first->second.count != 0) continue;
        result.rows.push_back({{"preset", kit.id, {}}, std::move(key), kit.displayName, "preset", {}, {}, kit.iconItemId,
            static_cast<std::size_t>(-1), kit.enabled && !kit.items.empty()});
    }
    result.fingerprint = makeFingerprint(result);
    return result;
}

bool mutate(CatalogView const& current, std::string_view op, Target const& target, json const& payload, std::string& message) {
    try {
        auto const* row = current.find(target);
        auto candidate = current.catalog;
        if (op == "product_create_supply") {
            // No arbitrary effect definitions: these are the supported game effects.
            ShopItem item;
            item.skuId = target.skuId;
            item.itemId = target.id;
            item.category = ShopCategory::Supply;
            item.permanent = false;
            item.enabled = false;
            item.consumableKind = payload.at("consumableKind").get<std::string>();
            if (target.type != "supply") return reject(message, "商品编号无效");
            if (!economy::detail::validKey(item.skuId) || !economy::detail::validKey(item.itemId)) {
                return reject(message, "商品编号无效，编号不能为空且长度不能超过 256 字节");
            }
            if ((item.consumableKind != "double_kill_points"
                && item.consumableKind != "reserve_ammo_boost" && item.consumableKind != "supply_voucher"
                && item.consumableKind != "tactical_pack")) return reject(message, "不支持的补给效果");
            economy::detail::readInteger(payload.at("grantQuantity"), item.grantQuantity);
            economy::detail::readInteger(payload.at("durationMatches"), item.durationMatches);
            if (item.grantQuantity <= 0 || item.grantQuantity > 999 || item.durationMatches <= 0 || item.durationMatches > 999) {
                return reject(message, "补给发放量与持续对局数须在 1 到 999 之间");
            }
            if (current.findSku(item.skuId) || std::ranges::any_of(candidate.items, [&](auto const& old) {
                return detail::toAsciiLower(old.itemId) == detail::toAsciiLower(item.itemId);
            }) || current.groups.contains(productKey(item, current.armory))) return reject(message, "商品编号或关联物品编号已存在");
            if (!savePrice(payload, item, message)) return false;
            candidate.items.push_back(std::move(item));
        } else {
            if (!row) return reject(message, "商品关联或编号已变化，请刷新后操作");
            auto const& state = current.groups.at(row->key);
            auto* item = row->productIndex < candidate.items.size() ? &candidate.items[row->productIndex] : nullptr;
            if (op == "product_save") {
                if (state.archived) return reject(message, "已归档商品须先恢复");
                if (item) {
                    if (!savePrice(payload, *item, message)) return false;
                } else {
                    if (state.count != 0 || !row->backingEnabled) return reject(message, "物品未启用或已关联商品，请刷新后操作");
                    ShopItem draft;
                    draft.skuId = unusedSku(current, target.id, target.type);
                    draft.itemId = target.id;
                    draft.displayName = row->name;
                    if (row->category.empty()) return reject(message, "商品分类无效，无法创建商城商品");
                    try {
                        json(row->category).get_to(draft.category);
                    } catch (std::exception const&) {
                        return reject(message, "商品分类无效，无法创建商城商品");
                    }
                    if (economy::toString(draft.category).empty()) return reject(message, "商品分类无效，无法创建商城商品");
                    if (!economy::detail::validKey(draft.skuId) || !economy::detail::validKey(draft.itemId)) {
                        return reject(message, "商品编号无效，编号不能为空且长度不能超过 256 字节");
                    }
                    draft.enabled = false;
                    if (!savePrice(payload, draft, message)) return false;
                    candidate.items.push_back(std::move(draft));
                }
            } else if (op == "product_list") {
                if (!current.canList(*row)) return reject(message, "仅可上架已定价且未归档的有效商品；同物品不可重复上架");
                item->enabled = true;
            } else if (op == "product_delist") {
                if (!item || !item->enabled) return reject(message, "该商品当前不在售");
                item->enabled = false;
            } else if (op == "product_archive" || op == "product_restore") {
                bool const archive = op == "product_archive";
                if (!item || (archive ? !state.canArchive() : !state.archived || state.listed)) {
                    return reject(message, archive ? "请先保存商品并下架全部关联商品" : "该商品尚未归档或仍有在售关联商品");
                }
                for (std::size_t i = 0; i < candidate.items.size(); ++i) if (current.keys[i] == row->key) {
                    candidate.items[i].enabled = false;
                    candidate.items[i].archived = archive;
                }
            } else return reject(message, "未知商品操作");
        }
        if (!economyService().replaceShopCatalog(std::move(candidate), current.catalog.catalogHash, &message)) return false;
        invalidate();
        message = op == "product_list" ? "商品已上架" : op == "product_delist" ? "商品已下架"
            : op == "product_archive" ? "已归档，既有权益和引用保留"
            : op == "product_restore" ? "已恢复为下架商品" : "已保存商品";
        return true;
    } catch (std::exception const&) {
        return reject(message, "商品参数无效，请检查分类、商品名称、描述和关联编号");
    }
}

bool changeSourceArchive(std::string_view type, std::string_view id, bool archive, std::string& message) {
    auto const current = view();
    std::string key;
    if (type == "armory") {
        auto const item = std::ranges::find(current.armory, id, &ArmoryItem::id);
        if (item == current.armory.end()) return reject(message, "军械库物品不存在");
        key = armoryKey(*item);
    } else if (type == "preset") {
        if (std::ranges::find(current.kits, id, &PresetKit::id) == current.kits.end()) return reject(message, "套装不存在");
        key = presetKey(id);
    } else return reject(message, "未知物品类别");
    auto const row = std::ranges::find_if(current.rows, [&](auto const& r) { return r.key == key && current.sku(r); });
    if (row == current.rows.end()) return reject(message, "请先在军械库保存为下架商品");
    return mutate(current, archive ? "product_archive" : "product_restore", row->target, {}, message);
}

bool reload(std::string& message) {
    if (!armoryManager().reload(message)) return false;
    auto const rows = armoryManager().getAllItems();
    // No reload can invent a replacement SKU for a current/archived commerce group.
    return economyService().reloadCatalog(&message, [&rows](auto const& previous, auto const& candidate, std::string& error) {
        std::unordered_set<std::string> keys;
        for (auto const& item : previous.items) keys.insert(productKey(item, rows));
        for (auto const& item : candidate.items) if (!previous.findItem(item.skuId) && !keys.insert(productKey(item, rows)).second) {
            return reject(error, "重载目录包含重复商品或物品别名：" + item.skuId);
        }
        return true;
    });
}

} // namespace gamemod_tacz::products
