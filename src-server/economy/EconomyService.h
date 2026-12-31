#pragma once

#include "economy/EconomyStore.h"
#include "economy/MatchRewards.h"
#include "economy/ShopCatalogFile/CatalogFile.h"

#include <functional>

namespace gamemod_tacz::economy {

using CatalogReloadValidator = std::function<bool(ShopCatalog const&, ShopCatalog const&, std::string&)>;

class EconomyService {
public:
    [[nodiscard]] static EconomyService& getInstance();
    EconomyService(EconomyService const&) = delete;
    EconomyService& operator=(EconomyService const&) = delete;

    // Startup-only: probe durable installation evidence before creating config or opening the first DB.
    [[nodiscard]] static bool prepareShopCatalog(
        std::filesystem::path const& shopPath, bool priorInstallationEvidence, std::string* outError = nullptr
    );
    [[nodiscard]] bool open(
        std::filesystem::path const& dbPath, std::filesystem::path const& shopPath, std::string* outError = nullptr
    );
    void close();
    [[nodiscard]] bool checkpointWal();
    // A reload validator is called under the catalog mutex; it must not reenter this service.
    [[nodiscard]] bool reloadCatalog(std::string* outError = nullptr, CatalogReloadValidator validate = {});
    [[nodiscard]] ShopCatalog getCatalog() const;
    [[nodiscard]] bool replaceShopCatalog(
        ShopCatalog candidate, std::string_view expectedHash, std::string* outError = nullptr
    );
    [[nodiscard]] bool upsertShopItem(ShopItem const& item, std::string* outError = nullptr);
    [[nodiscard]] bool setShopItemEnabled(std::string_view skuId, bool enabled, std::string* outError = nullptr);
    [[nodiscard]] bool deleteShopItem(std::string_view skuId, std::string* outError = nullptr);
    [[nodiscard]] PurchaseResult executePurchase(PurchaseRequest const& request, PurchasePolicy const& policy = {});

    [[nodiscard]] bool grantCurrency(
        std::string_view uuid, CurrencyType currency, std::int64_t amount, std::string_view txNonce, std::string_view reason
    );
    [[nodiscard]] bool grantOwnership(std::string_view uuid, std::string_view itemId, std::string_view source);
    [[nodiscard]] bool activateSupplyForNextMatch(std::string_view uuid, std::string_view skuId, bool inLobbyOrWaiting);
    [[nodiscard]] std::vector<PlayerSupplyEntry> consumeActiveSuppliesForMatch(
        std::string_view uuid, std::string_view matchId, bool isEligibleForRewards
    );

    // A disallowed match returns a zero receipt without touching the database.
    // A replay returns a zero receipt with alreadyProcessed set; nullopt means failure.
    [[nodiscard]] std::optional<MatchRewardReceipt> settleMatchRewards(
        MatchRewardRequest const& request, MatchRewardPolicy const& policy = {}, std::string* outError = nullptr
    );
    [[nodiscard]] nlohmann::json exportCatalogSnapshot() const;
    [[nodiscard]] std::optional<nlohmann::json> exportClientSnapshot(std::string_view uuid) const;

private:
    EconomyService() = default;

    mutable std::mutex mMutex;
    EconomyStore mStore;
    std::filesystem::path mShopPath;
    catalog_file::Document mCatalogFile;
};

} // namespace gamemod_tacz::economy
