#pragma once

#include <cstdint>

namespace gamemod_tacz::spectate_flight {

inline constexpr std::uint64_t kNoClipWarmupTicks = 3;

struct FlightAbilities {
    bool mayFly = false;
    bool flying = false;
    bool noClip = false;
};

struct FlightSnapshot {
    bool mayFly = false;
    bool flying = false;
    bool noClip = false;
    bool canFly = false;
};

struct SpectatorWrites {
    bool mayFly = false;
    bool noClip = false;
    bool flying = false;
};

[[nodiscard]] constexpr SpectatorWrites planSpectatorWrites(FlightSnapshot const& current, bool allowNoClip) noexcept {
    return {
        .mayFly = !current.mayFly || !current.canFly,
        .noClip = allowNoClip && !current.noClip,
        .flying = !current.flying,
    };
}

struct NoClipWarmup {
    bool pending = true;
    std::uint64_t readyTick = 0;
};

[[nodiscard]] constexpr NoClipWarmup beginNoClipWarmup(bool alreadyNoClip) noexcept {
    return {.pending = !alreadyNoClip, .readyTick = 0};
}

// Anchor the delay on the first server tick that observes the session, so entering during a tick cannot shorten it.
[[nodiscard]] constexpr bool advanceNoClipWarmup(NoClipWarmup& warmup, std::uint64_t serverTick) noexcept {
    if (!warmup.pending) return true;
    if (warmup.readyTick == 0) warmup.readyTick = serverTick + kNoClipWarmupTicks;
    if (serverTick < warmup.readyTick) return false;
    warmup.pending = false;
    return true;
}

} // namespace gamemod_tacz::spectate_flight
