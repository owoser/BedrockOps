#pragma once
#include <algorithm>
#include <climits>

namespace gamemod_tacz::weapon {
constexpr int reserveLimit(int capacity, int multiplier) {
    if (capacity <= 0 || multiplier < 1 || multiplier > 32) return 0;
    return capacity > INT_MAX / multiplier ? INT_MAX : capacity * multiplier;
}

constexpr int bonusRounds(int current, int limit, int capacity) {
    if (capacity <= 0 || current < 0 || current >= limit) return 0;
    return std::min(capacity, limit - current);
}

constexpr int pickupSlot(bool primaryEmpty, bool secondaryEmpty, bool prefersSecondary) {
    if (prefersSecondary) return secondaryEmpty ? 1 : -1;
    return primaryEmpty ? 0 : -1;
}
} // namespace gamemod_tacz::weapon
