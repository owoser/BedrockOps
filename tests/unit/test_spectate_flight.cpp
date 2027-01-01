#include "spectate/SpectateFlightPolicy.h"

#include <stdexcept>

namespace {

void expect(bool condition, char const* message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

void testSpectateFlightPolicy() {
    using namespace gamemod_tacz::spectate_flight;

    auto const steady = planSpectatorWrites({.mayFly = true, .flying = true, .noClip = true, .canFly = true}, true);
    expect(!steady.mayFly && !steady.noClip && !steady.flying,
           "a stable spectator flight state must not emit per-tick ability updates");

    auto const dropped = planSpectatorWrites({.mayFly = true, .flying = false, .noClip = true, .canFly = true}, true);
    expect(!dropped.mayFly && !dropped.noClip && dropped.flying,
           "a cleared Flying ability must be restored without touching unrelated abilities");

    auto const desynced = planSpectatorWrites({.mayFly = true, .flying = true, .noClip = false, .canFly = false}, true);
    expect(desynced.mayFly && desynced.noClip && !desynced.flying,
           "a missing Canfly flag must refresh MayFly and permit the pending NoClip grant");

    auto const early = planSpectatorWrites({.mayFly = true, .flying = true, .noClip = false, .canFly = true}, false);
    expect(!early.noClip, "NoClip must remain disabled during the warmup");

    auto warmup = beginNoClipWarmup(false);
    expect(!advanceNoClipWarmup(warmup, 100), "NoClip warmup starts on the first observed tick");
    expect(!advanceNoClipWarmup(warmup, 102), "NoClip must wait for the full warmup");
    expect(advanceNoClipWarmup(warmup, 103), "NoClip becomes eligible on the third observed tick");
    expect(advanceNoClipWarmup(warmup, 104), "a completed warmup remains complete");

    auto zero = beginNoClipWarmup(false);
    expect(!advanceNoClipWarmup(zero, 0) && !advanceNoClipWarmup(zero, 2) && advanceNoClipWarmup(zero, 3),
           "tick zero anchors the same warmup without an off-by-one");

    auto inherited = beginNoClipWarmup(true);
    expect(advanceNoClipWarmup(inherited, 100), "an existing NoClip grant does not need another warmup");
}
