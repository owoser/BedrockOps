#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>

struct sqlite3;

namespace gamemod_tacz::economy {

struct MatchRewardPolicy {
    std::int64_t matchFinishRewardCoin = 30;
    std::int64_t matchWinBonusCoin = 50;
    std::int64_t killRewardCoin = 10;
    std::int64_t headshotBonusCoin = 5;
    std::int64_t dailyCoinCap = 2'000; // Per player, UTC calendar day.
};

struct MatchRewardRequest {
    std::string uuid;
    std::string matchId;
    bool isEligibleForRewards = false;
    bool won = false;
    int kills = 0;      // Eligible human kills only.
    int headshots = 0;
};

namespace detail {
// These share EconomyStore's wallet/ledger primitives. The caller owns the
// transaction on this connection and handles failure by rolling it back.
void ensureEconomySchema(sqlite3* db);
[[nodiscard]] std::optional<std::int64_t> captureKillPointsBoost(sqlite3* db, std::string_view uuid);
[[nodiscard]] nlohmann::json applyPlayerCenterReward(
    sqlite3* db, MatchRewardRequest const& request, MatchRewardPolicy const& policy,
    std::optional<std::int64_t> boostActivationId, std::string_view ineligibleReason, std::int64_t timestamp
);
[[nodiscard]] std::int64_t requestedMatchCoins(MatchRewardRequest const& request, MatchRewardPolicy const& policy);
} // namespace detail

} // namespace gamemod_tacz::economy
