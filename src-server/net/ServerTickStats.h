#pragma once

#include <cmath>
#include <cstdint>

namespace gamemod_tacz::net {

inline constexpr std::int32_t kTickStatsUnavailable = -1;
// ClientNetSession accepts these exact non-negative bounds.
inline constexpr std::int32_t kMaxTps100  = 100000;
inline constexpr std::int32_t kMaxMspt100 = 6000000;
inline constexpr std::uint64_t kTickStatsRefreshTicks = 20; // About one second at 20 TPS.

struct ServerTickStats {
    std::int32_t tps100  = kTickStatsUnavailable;
    std::int32_t mspt100 = kTickStatsUnavailable;
};

[[nodiscard]] constexpr bool tickStatsRefreshDue(std::uint64_t serverTick) noexcept {
    return serverTick % kTickStatsRefreshTicks == 0;
}

[[nodiscard]] inline std::int32_t metricToHundredths(double value, std::int32_t maxHundredths) noexcept {
    if (!std::isfinite(value) || value < 0.0 || maxHundredths < 0) return kTickStatsUnavailable;
    double const scaled = value * 100.0;
    if (!std::isfinite(scaled) || scaled >= static_cast<double>(maxHundredths)) return maxHundredths;
    return static_cast<std::int32_t>(std::lround(scaled));
}

// Measure throughput over completed server ticks, including sleep and stalls.
[[nodiscard]] inline std::int32_t tps100FromRealtimeTickMs(double tickIntervalMs) noexcept {
    if (!std::isfinite(tickIntervalMs) || tickIntervalMs <= 0.0) return kTickStatsUnavailable;
    double const tps = 1000.0 / tickIntervalMs;
    return std::isfinite(tps) ? metricToHundredths(tps, kMaxTps100) : kTickStatsUnavailable;
}

// Game tick time excludes the sleep interval and is the official MSPT source.
[[nodiscard]] inline std::int32_t mspt100FromGameTickMs(double gameTickMs) noexcept {
    if (!std::isfinite(gameTickMs) || gameTickMs <= 0.0) return kTickStatsUnavailable;
    return metricToHundredths(gameTickMs, kMaxMspt100);
}

struct TickWindow {
    std::uint64_t tick = 0;
    std::int64_t timeMs = -1;

    std::int32_t sample(std::uint64_t current, std::int64_t nowMs) noexcept {
        auto const result = timeMs >= 0 && nowMs > timeMs && current > tick
            ? tps100FromRealtimeTickMs(static_cast<double>(nowMs - timeMs) / (current - tick))
            : kTickStatsUnavailable;
        tick = current;
        timeMs = nowMs;
        return result;
    }
};

inline std::int32_t gameSampleMspt100(double seconds, std::uint32_t samples) noexcept {
    return samples ? mspt100FromGameTickMs(seconds * 1000.0) : kTickStatsUnavailable;
}

[[nodiscard]] constexpr ServerTickStats tickStatsForCapability(bool declared, ServerTickStats latest) noexcept {
    return declared ? latest : ServerTickStats{};
}

} // namespace gamemod_tacz::net