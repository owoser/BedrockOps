#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace gamemod_tacz::bot_aim {

struct Angles {
    float pitch = 0.0f;
    float yaw = 0.0f;
};

struct Vector {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Tuning {
    float horizontalFovDeg = 110.0f;
    float verticalFovDeg = 80.0f;
    float turnSpeedDegPerSec = 270.0f;
    float fireToleranceDeg = 6.0f;
};

inline constexpr Tuning kEasyTuning{110.0f, 80.0f, 180.0f, 8.0f};
inline constexpr Tuning kNormalTuning{110.0f, 80.0f, 270.0f, 6.0f};
inline constexpr Tuning kHardTuning{110.0f, 80.0f, 360.0f, 4.0f};

inline constexpr float kMinTurnSpeedDegPerSec = 180.0f;
inline constexpr float kMaxTurnSpeedDegPerSec = 360.0f;
inline constexpr float kMinFireToleranceDeg = 4.0f;
inline constexpr float kMaxFireToleranceDeg = 8.0f;

constexpr float kTicksPerSecond = 20.0f;

inline bool finite(Angles value) noexcept {
    return std::isfinite(value.pitch) && std::isfinite(value.yaw);
}

inline bool finite(Vector value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

inline float wrapDegrees(float degrees) noexcept {
    if (!std::isfinite(degrees)) return std::numeric_limits<float>::quiet_NaN();
    auto wrapped = std::fmod(degrees + 180.0f, 360.0f);
    if (wrapped < 0.0f) wrapped += 360.0f;
    return wrapped - 180.0f;
}

inline float clampPitch(float pitch) noexcept {
    return std::clamp(pitch, -90.0f, 90.0f);
}

// The native mob update relaxes pitch by ten degrees per tick. Correct
// only that step, leaving teleports and unrelated rotation edits alone.
inline bool nativePitchDecay(float held, float observed) noexcept {
    if (!std::isfinite(held) || !std::isfinite(observed) || held == 0.f) return false;
    float const relaxed = held - std::clamp(held, -10.f, 10.f);
    return std::abs(observed - relaxed) <= 0.01f;
}

inline Angles normalized(Angles value) noexcept {
    if (!finite(value)) return value;
    value.pitch = clampPitch(value.pitch);
    value.yaw = wrapDegrees(value.yaw);
    return value;
}

inline Angles anglesTo(Vector origin, Vector point) noexcept {
    if (!finite(origin) || !finite(point)) {
        return {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
    }
    if (origin.x == point.x && origin.y == point.y && origin.z == point.z) return {};
    float const dx = point.x - origin.x;
    float const dy = point.y - origin.y;
    float const dz = point.z - origin.z;
    float const horizontal = std::hypot(dx, dz);
    constexpr float radToDeg = 180.0f / 3.14159265358979323846f;
    return {
        clampPitch(-std::atan2(dy, horizontal) * radToDeg),
        wrapDegrees(std::atan2(-dx, dz) * radToDeg),
    };
}

inline Vector forward(Angles value) noexcept {
    if (!finite(value)) return {};
    value = normalized(value);
    constexpr float degToRad = 3.14159265358979323846f / 180.0f;
    float const pitch = value.pitch * degToRad;
    float const yaw = value.yaw * degToRad;
    float const horizontal = std::cos(pitch);
    return {-std::sin(yaw) * horizontal, -std::sin(pitch), std::cos(yaw) * horizontal};
}

inline float angleBetweenDeg(Angles first, Angles second) noexcept {
    if (!finite(first) || !finite(second)) return std::numeric_limits<float>::quiet_NaN();
    auto const a = forward(first);
    auto const b = forward(second);
    float const dot = std::clamp(a.x * b.x + a.y * b.y + a.z * b.z, -1.0f, 1.0f);
    return std::acos(dot) * (180.0f / 3.14159265358979323846f);
}

inline float turnSpeed(Tuning const& tuning) noexcept {
    if (!std::isfinite(tuning.turnSpeedDegPerSec)) return kMinTurnSpeedDegPerSec;
    return std::clamp(tuning.turnSpeedDegPerSec, kMinTurnSpeedDegPerSec, kMaxTurnSpeedDegPerSec);
}

inline float fireTolerance(Tuning const& tuning) noexcept {
    if (!std::isfinite(tuning.fireToleranceDeg)) return kMinFireToleranceDeg;
    return std::clamp(tuning.fireToleranceDeg, kMinFireToleranceDeg, kMaxFireToleranceDeg);
}

inline bool inViewCone(Angles view, Angles target, Tuning const& tuning) noexcept {
    if (!finite(view) || !finite(target)) return false;
    if (!std::isfinite(tuning.horizontalFovDeg) || !std::isfinite(tuning.verticalFovDeg)
        || tuning.horizontalFovDeg <= 0.0f || tuning.verticalFovDeg <= 0.0f) return false;
    float const horizontalError = std::abs(wrapDegrees(target.yaw - view.yaw));
    float const verticalError = std::abs(target.pitch - view.pitch);
    return horizontalError <= tuning.horizontalFovDeg * 0.5f
        && verticalError <= tuning.verticalFovDeg * 0.5f;
}

// Callers pass elapsed ticks since the last scheduled observation. The result advances by at
// most turnSpeed * elapsed time and always follows the short yaw arc.
inline Angles turnToward(Angles current, Angles desired, Tuning const& tuning, float elapsedTicks) noexcept {
    if (!finite(current) || !finite(desired) || !std::isfinite(elapsedTicks) || elapsedTicks <= 0.0f) {
        return normalized(current);
    }
    current = normalized(current);
    desired = normalized(desired);
    float const maxStep = turnSpeed(tuning) * elapsedTicks / kTicksPerSecond;
    float const yawError = wrapDegrees(desired.yaw - current.yaw);
    float const pitchError = desired.pitch - current.pitch;
    float const combined = std::hypot(yawError, pitchError);
    if (combined <= maxStep || combined <= 1.0e-5f) return desired;
    float const scale = maxStep / combined;
    return normalized({current.pitch + pitchError * scale, current.yaw + yawError * scale});
}

inline bool canFireAt(Angles actual, Angles desired, Tuning const& tuning) noexcept {
    float const error = angleBetweenDeg(actual, desired);
    // acos(dot) can exceed an exact boundary by a few thousandths of a degree.
    constexpr float toleranceSlackDeg = 0.01f;
    return std::isfinite(error) && error <= fireTolerance(tuning) + toleranceSlackDeg;
}

// TaCZ can fire multiple rounds for one trigger. A later round must not
// inherit permission after the shooter or the target has turned away.
inline bool roundAligned(Angles trigger, Angles actual, Angles target, Tuning const& tuning) noexcept {
    return inViewCone(actual, target, tuning) && canFireAt(actual, target, tuning)
        && canFireAt(trigger, target, tuning) && canFireAt(actual, trigger, tuning);
}

inline Angles addScatter(Angles actual, float pitchScatter, float yawScatter) noexcept {
    if (!finite(actual) || !std::isfinite(pitchScatter) || !std::isfinite(yawScatter)) return actual;
    return normalized({actual.pitch + pitchScatter, actual.yaw + yawScatter});
}

} // namespace gamemod_tacz::bot_aim
