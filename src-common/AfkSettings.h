#pragma once

#include <array>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>

namespace gamemod_tacz {

// Shared global AFK administration settings. Defaults are also used when an
// existing config predates the afkSettings group.
struct AfkSettings {
    bool enabled = true;
    bool kick = true;
    int timeoutSec = 90;
    bool warn = true;
    int warningSec = 15;

    static constexpr int kMinTimeoutSec = 15;
    static constexpr int kMaxTimeoutSec = 600;
    static constexpr int kMinWarningSec = 1;
    static constexpr int kMaxWarningSec = 600;

    [[nodiscard]] bool operator==(AfkSettings const&) const = default;
    [[nodiscard]] bool valid() const noexcept {
        return timeoutSec >= kMinTimeoutSec && timeoutSec <= kMaxTimeoutSec
            && warningSec >= kMinWarningSec && warningSec <= kMaxWarningSec
            && (!warn || warningSec < timeoutSec);
    }

    // Wire edits must be complete, correctly typed, in range and contain only the
    // five settings we understand. Disk upgrades may omit keys (missing keys keep
    // defaults) and ignore extensions, but a present key must still be valid.
    static std::optional<AfkSettings> read(nlohmann::json const& root, bool fromDisk = false) {
        if (!root.is_object()) return std::nullopt;
        constexpr std::array<std::string_view, 5> keys{"enabled", "kick", "timeoutSec", "warn", "warningSec"};
        if (!fromDisk) {
            if (root.size() != keys.size()) return std::nullopt;
            for (auto const key : keys)
                if (root.find(key) == root.end()) return std::nullopt;
        }
        AfkSettings result;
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
        if (!readBool("enabled", result.enabled) || !readBool("kick", result.kick)
            || !readInt("timeoutSec", result.timeoutSec, kMinTimeoutSec, kMaxTimeoutSec)
            || !readBool("warn", result.warn)
            || !readInt("warningSec", result.warningSec, kMinWarningSec, kMaxWarningSec)) {
            return std::nullopt;
        }
        return result.valid() ? std::optional<AfkSettings>{result} : std::nullopt;
    }
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AfkSettings, enabled, kick, timeoutSec, warn, warningSec)

} // namespace gamemod_tacz
