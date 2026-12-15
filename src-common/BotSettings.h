#pragma once

#include <array>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>

namespace gamemod_tacz {

// Shared AI administration settings. Defaults are also the values used when a
// disk config predates the botSettings group.
struct BotSettings {
    bool enabled = true;
    bool allowHostBots = true;
    bool hideAnnouncements = true;
    bool compactConsole = true;
    bool navigation = true;
    bool stuckRecovery = true;
    bool adaptiveLoad = true;
    int maxPerRoom = 15;
    int maxGlobal = 128;
    int budgetMs = 2;

    static constexpr int kMinPerRoom = 1;
    static constexpr int kMaxPerRoomLimit = 32;
    static constexpr int kMinGlobal = 1;
    static constexpr int kMaxGlobalLimit = 240;
    static constexpr int kMinBudgetMs = 1;
    static constexpr int kMaxBudgetMs = 5;

    [[nodiscard]] bool operator==(BotSettings const&) const = default;
    [[nodiscard]] bool valid() const noexcept {
        return maxPerRoom >= kMinPerRoom && maxPerRoom <= kMaxPerRoomLimit && maxGlobal >= kMinGlobal
            && maxGlobal <= kMaxGlobalLimit && budgetMs >= kMinBudgetMs && budgetMs <= kMaxBudgetMs;
    }

    // Wire edits must be complete, correctly typed, in range and contain only the ten
    // settings we understand. Disk upgrades may omit keys (missing keys keep defaults)
    // and ignore extensions, but a present key must still be valid; out-of-range values
    // are rejected rather than clamped.
    static std::optional<BotSettings> read(nlohmann::json const& root, bool fromDisk = false) {
        if (!root.is_object()) return std::nullopt;
        constexpr std::array<std::string_view, 10> keys{"enabled",          "allowHostBots", "hideAnnouncements",
                                                        "compactConsole",   "navigation",    "stuckRecovery",
                                                        "adaptiveLoad",     "maxPerRoom",    "maxGlobal",
                                                        "budgetMs"};
        if (!fromDisk) {
            if (root.size() != keys.size()) return std::nullopt;
            for (auto const key : keys)
                if (root.find(key) == root.end()) return std::nullopt;
        }
        BotSettings result;
        auto const readBool = [&](std::string_view key, bool& target) {
            auto const it = root.find(key);
            if (it == root.end()) return fromDisk;
            if (!it->is_boolean()) return false;
            target = it->get<bool>();
            return true;
        };
        auto const readInt = [&](std::string_view key, int& target, int min, int max) {
            auto const it = root.find(key);
            if (it == root.end()) return fromDisk;
            if (it->is_number_unsigned()) {
                auto const value = it->get<std::uint64_t>();
                if (value < static_cast<std::uint64_t>(min) || value > static_cast<std::uint64_t>(max)) return false;
                target = static_cast<int>(value);
                return true;
            }
            if (!it->is_number_integer()) return false;
            auto const value = it->get<std::int64_t>();
            if (value < min || value > max) return false;
            target = static_cast<int>(value);
            return true;
        };
        if (!readBool("enabled", result.enabled) || !readBool("allowHostBots", result.allowHostBots)
            || !readBool("hideAnnouncements", result.hideAnnouncements)
            || !readBool("compactConsole", result.compactConsole) || !readBool("navigation", result.navigation)
            || !readBool("stuckRecovery", result.stuckRecovery) || !readBool("adaptiveLoad", result.adaptiveLoad)
            || !readInt("maxPerRoom", result.maxPerRoom, kMinPerRoom, kMaxPerRoomLimit)
            || !readInt("maxGlobal", result.maxGlobal, kMinGlobal, kMaxGlobalLimit)
            || !readInt("budgetMs", result.budgetMs, kMinBudgetMs, kMaxBudgetMs)) {
            return std::nullopt;
        }
        return result.valid() ? std::optional<BotSettings>{result} : std::nullopt;
    }
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(BotSettings, enabled, allowHostBots, hideAnnouncements, compactConsole, navigation,
    stuckRecovery, adaptiveLoad, maxPerRoom, maxGlobal, budgetMs)

} // namespace gamemod_tacz
