#pragma once

namespace gamemod_tacz {
inline constexpr char loaderRange[] = ">=26.60.14 <26.61.0";

constexpr bool supportsLoader(unsigned major, unsigned minor, unsigned patch, bool prerelease) {
    return major == 26 && minor == 60 && patch >= 14 && !prerelease;
}

static_assert(!supportsLoader(26, 60, 13, false));
static_assert(supportsLoader(26, 60, 14, false));
static_assert(supportsLoader(26, 60, 15, false));
static_assert(supportsLoader(26, 60, 999, false));
static_assert(!supportsLoader(26, 60, 14, true));
static_assert(!supportsLoader(26, 61, 0, false));
static_assert(!supportsLoader(27, 60, 14, false));
} // namespace gamemod_tacz
