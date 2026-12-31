#include "economy/EconomyService.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace gamemod_tacz::economy {
namespace {

using Amount = std::int64_t;

nlohmann::json catalogSnapshot(ShopCatalog const& catalog) {
    nlohmann::json json = catalog;
    json["categoryKeys"] = {{"primary", "ui.shop.category.primary"}, {"secondary", "ui.shop.category.secondary"},
                            {"heavy", "ui.shop.category.heavy"}, {"throwable", "ui.shop.category.throwable"},
                            {"melee", "ui.shop.category.melee"}, {"tactical", "ui.shop.category.tactical"},
                            {"attachment", "ui.shop.category.attachment"}, {"preset", "ui.shop.category.kit"},
                            {"supply", "ui.shop.category.supply"}};
    json["currencyKeys"] = {{"kill_points", "economy.currency.kill_points"}, {"arena_coins", "economy.currency.arena_coin"}};
    json["supplyKindKeys"] = {{"double_kill_points", "ui.supply.type.double_kill_points"},
                             {"reserve_ammo_boost", "ui.supply.type.reserve_ammo_boost"},
                             {"supply_voucher", "ui.supply.type.supply_voucher"},
                             {"tactical_pack", "ui.supply.type.tactical_pack"}};
    return json;
}

bool stableSaleBinding(ShopItem const& old, ShopItem const& next) {
    auto hand = [](ShopCategory c) { return c == ShopCategory::Primary || c == ShopCategory::Secondary; };
    return old.itemId == next.itemId && old.permanent == next.permanent && old.consumableKind == next.consumableKind
        && old.grantQuantity == next.grantQuantity && old.durationMatches == next.durationMatches
        && (old.category == next.category || (hand(old.category) && hand(next.category)));
}

void validateCatalogTransition(ShopCatalog const& current, ShopCatalog const& next, bool reload) {
    for (auto const& old : current.items) {
        auto const* item = next.findItem(old.skuId);
        if (!item || !stableSaleBinding(old, *item)) {
            throw std::runtime_error("Cannot remove or rebind an existing SKU: " + old.skuId);
        }
        if (reload && (item->enabled != old.enabled || item->archived != old.archived || (old.archived && *item != old))) {
            throw std::runtime_error("Reload cannot change the lifecycle or edit an archived SKU: " + old.skuId);
        }
        if ((old.archived && item->enabled) || (item->archived && old.enabled)) {
            throw std::runtime_error("Delist before archiving; restore as a draft: " + old.skuId);
        }
        if (old.archived != item->archived) {
            auto expected = old;
            expected.archived = item->archived;
            if (expected != *item) throw std::runtime_error("Archive / restore cannot edit the SKU: " + old.skuId);
        } else if (old.archived && *item != old) {
            throw std::runtime_error("Cannot edit an archived SKU: " + old.skuId);
        }
    }
    for (auto const& item : next.items) {
        if (current.findItem(item.skuId)) continue;
        if (item.enabled || item.archived) throw std::runtime_error("A new SKU must be created as a draft: " + item.skuId);
        auto const duplicate = std::ranges::any_of(next.items, [&](ShopItem const& other) {
            return item.skuId != other.skuId && item.itemId == other.itemId;
        });
        if (duplicate) throw std::runtime_error("A SKU already represents this product: " + item.skuId);
    }
}

} // namespace

EconomyService& EconomyService::getInstance() {
    static EconomyService service;
    return service;
}

bool EconomyService::prepareShopCatalog(
    std::filesystem::path const& shopPath, bool priorInstallationEvidence, std::string* outError
) {
    if (outError) outError->clear();
    try {
        if (shopPath.empty() || shopPath.parent_path().empty()) {
            throw std::runtime_error("必须指定模块数据目录中的商城配置路径");
        }
        catalog_file::prepare(std::filesystem::absolute(shopPath), priorInstallationEvidence);
        return true;
    } catch (std::exception const& e) {
        if (outError) *outError = e.what();
        return false;
    }
}

bool EconomyService::open(
    std::filesystem::path const& dbPath, std::filesystem::path const& shopPath, std::string* outError
) {
    std::lock_guard lock(mMutex);
    if (outError) outError->clear();
    if (mStore.isOpen()) {
        if (outError) *outError = "Economy service is already open; use reloadCatalog or close it first";
        return false;
    }
    try {
        auto path = std::filesystem::absolute(shopPath);
        auto candidate = catalog_file::load(path);
        catalog_file::commitUpgrade(path, candidate);
        if (!mStore.open(dbPath, outError)) return false;
        mShopPath = std::move(path);
        mCatalogFile = std::move(candidate);
        return true;
    } catch (std::exception const& e) {
        if (outError) *outError = e.what();
        return false;
    }
}

void EconomyService::close() {
    std::lock_guard lock(mMutex);
    mStore.close();
    mShopPath.clear();
    mCatalogFile = {};
}

bool EconomyService::checkpointWal() {
    std::lock_guard lock(mMutex);
    return mStore.checkpointWal();
}

bool EconomyService::reloadCatalog(std::string* outError, CatalogReloadValidator validate) {
    std::lock_guard lock(mMutex);
    if (outError) outError->clear();
    try {
        if (!mStore.isOpen()) throw std::runtime_error("Economy service is not open");
        auto candidate = catalog_file::load(mShopPath);
        auto const& current = mCatalogFile.catalog;
        validateCatalogTransition(current, candidate.catalog, true);
        if (!validate && std::ranges::any_of(candidate.catalog.items, [&](ShopItem const& item) { return !current.findItem(item.skuId); })) {
            throw std::runtime_error("New draft SKUs require the unified catalog validator");
        }
        std::string validationError;
        if (validate && !validate(current, candidate.catalog, validationError)) {
            throw std::runtime_error(validationError.empty() ? "Catalog reload rejected" : validationError);
        }
        catalog_file::commitUpgrade(mShopPath, candidate);
        mCatalogFile = std::move(candidate);
        return true;
    } catch (std::exception const& e) {
        if (outError) *outError = e.what();
        return false;
    }
}

ShopCatalog EconomyService::getCatalog() const {
    std::lock_guard lock(mMutex);
    return mCatalogFile.catalog;
}

bool EconomyService::replaceShopCatalog(ShopCatalog candidate, std::string_view expectedHash, std::string* outError) {
    std::lock_guard lock(mMutex);
    if (outError) outError->clear();
    try {
        if (!mStore.isOpen()) throw std::runtime_error("Economy service is not open");
        auto const& current = mCatalogFile.catalog;
        if (expectedHash.empty() || expectedHash != current.catalogHash) throw std::runtime_error("Shop catalog changed");
        catalog_file::validate(candidate);
        validateCatalogTransition(current, candidate, false);
        mCatalogFile = catalog_file::save(mShopPath, mCatalogFile, candidate);
        return true;
    } catch (std::exception const& e) {
        if (outError) *outError = e.what();
        return false;
    }
}

// Legacy per-SKU mutation cannot verify all aliases of an armory product.
// Reject rather than allow an old caller to bypass the unified catalog path.
bool EconomyService::upsertShopItem(ShopItem const&, std::string* outError) {
    if (outError) *outError = "Use the unified catalog mutation API";
    return false;
}

bool EconomyService::setShopItemEnabled(std::string_view, bool, std::string* outError) {
    if (outError) *outError = "Use the unified catalog mutation API";
    return false;
}

bool EconomyService::deleteShopItem(std::string_view, std::string* outError) {
    if (outError) *outError = "Permanent SKU deletion is not allowed";
    return false;
}

PurchaseResult EconomyService::executePurchase(PurchaseRequest const& request, PurchasePolicy const& policy) {
    std::lock_guard lock(mMutex);
    return mStore.executePurchase(mCatalogFile.catalog, request, policy);
}

bool EconomyService::grantCurrency(
    std::string_view uuid, CurrencyType currency, Amount amount, std::string_view txNonce, std::string_view reason
) {
    std::lock_guard lock(mMutex);
    return mStore.grantCurrency(uuid, currency, amount, txNonce, reason);
}

bool EconomyService::grantOwnership(std::string_view uuid, std::string_view itemId, std::string_view source) {
    std::lock_guard lock(mMutex);
    return mStore.grantOwnership(uuid, itemId, source);
}

bool EconomyService::activateSupplyForNextMatch(std::string_view uuid, std::string_view skuId, bool inLobbyOrWaiting) {
    if (!inLobbyOrWaiting) return false;
    std::lock_guard lock(mMutex);
    return mStore.activateSupplyForNextMatch(uuid, skuId);
}

std::vector<PlayerSupplyEntry> EconomyService::consumeActiveSuppliesForMatch(
    std::string_view uuid, std::string_view matchId, bool isEligibleForRewards
) {
    if (!isEligibleForRewards || matchId.empty()) return {};
    std::lock_guard lock(mMutex);
    return mStore.consumeActiveSuppliesForMatch(uuid, matchId);
}

std::optional<MatchRewardReceipt> EconomyService::settleMatchRewards(
    MatchRewardRequest const& request, MatchRewardPolicy const& policy, std::string* outError
) {
    if (outError) outError->clear();
    // Eligibility is an early no-op: no wallet row, ledger row or nonce is created.
    if (!request.isEligibleForRewards) return MatchRewardReceipt{};

    try {
        auto const coins = detail::requestedMatchCoins(request, policy);
        std::lock_guard lock(mMutex);
        auto receipt = mStore.grantMatchRewards(request.uuid, request.matchId, request.kills, coins, policy.dailyCoinCap);
        if (!receipt && outError) *outError = mStore.lastError();
        return receipt;
    } catch (std::exception const& e) {
        if (outError) *outError = e.what();
        return std::nullopt;
    }
}

nlohmann::json EconomyService::exportCatalogSnapshot() const {
    std::lock_guard lock(mMutex);
    return catalogSnapshot(mCatalogFile.catalog);
}

std::optional<nlohmann::json> EconomyService::exportClientSnapshot(std::string_view uuid) const {
    std::lock_guard lock(mMutex);
    auto const state = mStore.getPlayerEconomyState(uuid);
    if (!state) return std::nullopt;
    auto remaining = nlohmann::json::object();
    for (auto const& item : mCatalogFile.catalog.items) {
        if (item.limitPerPlayer == 0) continue;
        auto const it = state->purchasedUnitsBySku.find(item.skuId);
        auto const purchased = it == state->purchasedUnitsBySku.end() ? 0 : it->second;
        remaining[item.skuId] = item.limitPerPlayer - std::min(item.limitPerPlayer, purchased);
    }
    return nlohmann::json{{"catalog", catalogSnapshot(mCatalogFile.catalog)}, {"wallet", state->wallet},
                          {"ownerships", state->ownerships}, {"supplies", state->supplies},
                          {"purchaseLimitsRemaining", std::move(remaining)}};
}

} // namespace gamemod_tacz::economy
