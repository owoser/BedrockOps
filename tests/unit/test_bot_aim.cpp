#include "bot/BotAimPolicy.h"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace {

using gamemod_tacz::bot_aim::Angles;
using gamemod_tacz::bot_aim::Tuning;
using gamemod_tacz::bot_aim::Vector;

void check(bool condition, char const* message) {
    if (!condition) throw std::runtime_error(message);
}

bool near(float lhs, float rhs, float epsilon = 0.02f) {
    return std::isfinite(lhs) && std::isfinite(rhs) && std::abs(lhs - rhs) <= epsilon;
}

} // namespace

void testBotAimViewConeAndAngles() {
    Vector const origin{0, 0, 0};
    auto const south = gamemod_tacz::bot_aim::anglesTo(origin, {0, 0, 5});
    auto const east = gamemod_tacz::bot_aim::anglesTo(origin, {5, 0, 0});
    auto const west = gamemod_tacz::bot_aim::anglesTo(origin, {-5, 0, 0});
    auto const up = gamemod_tacz::bot_aim::anglesTo(origin, {0, 5, 0});
    check(near(south.yaw, 0) && near(south.pitch, 0), "+Z maps to zero yaw at level pitch");
    check(near(east.yaw, -90), "+X uses the engine's clockwise-negative yaw convention");
    check(near(west.yaw, 90), "-X uses the opposite yaw");
    check(near(up.pitch, -90), "positive Y maps to negative pitch");

    Angles const sample{-21.5f, 137.0f};
    auto const direction = gamemod_tacz::bot_aim::forward(sample);
    auto const roundTrip = gamemod_tacz::bot_aim::anglesTo(origin, direction);
    check(near(roundTrip.pitch, sample.pitch, 0.05f) && near(roundTrip.yaw, sample.yaw, 0.05f),
          "forward vector and Euler conversion round-trip");

    Tuning const tuning = gamemod_tacz::bot_aim::kNormalTuning;
    Angles const view{0.0f, 0.0f};
    check(gamemod_tacz::bot_aim::inViewCone(view, {39.9f, 54.9f}, tuning),
          "targets inside the 110x80 degree cone are visible");
    check(gamemod_tacz::bot_aim::inViewCone(view, {40.0f, 55.0f}, tuning),
          "the field-of-view boundary is inclusive");
    check(!gamemod_tacz::bot_aim::inViewCone(view, {40.1f, 0.0f}, tuning),
          "above the vertical half-angle is outside the cone");
    check(!gamemod_tacz::bot_aim::inViewCone(view, {0.0f, 55.1f}, tuning),
          "beyond the horizontal half-angle is outside the cone");
    check(!gamemod_tacz::bot_aim::inViewCone(view, {0.0f, -55.1f}, tuning),
          "negative yaw is bounded symmetrically");

    check(gamemod_tacz::bot_aim::inViewCone({0, 170}, {0, -170}, tuning),
          "view cone uses the shortest yaw arc across the wrap boundary");
    check(!gamemod_tacz::bot_aim::inViewCone({0, 170}, {0, 100}, tuning),
          "a wrapped target beyond 55 degrees remains outside the cone");
    check(!gamemod_tacz::bot_aim::inViewCone(
              {std::numeric_limits<float>::quiet_NaN(), 0}, {0, 0}, tuning),
          "invalid view angles cannot detect a target");
}

void testBotAimTurnRateAndShortestArc() {
    using gamemod_tacz::bot_aim::nativePitchDecay;
    check(nativePitchDecay(-14.84f, -4.84f) && nativePitchDecay(20.f, 10.f),
          "the native step toward horizontal is recognized above and below the bot");
    check(nativePitchDecay(4.f, 0.f) && nativePitchDecay(-9.f, 0.f),
          "small angles settle to level");
    check(!nativePitchDecay(15.f, -5.f) && !nativePitchDecay(11.f, 8.f) &&
          !nativePitchDecay(0.f, 0.f) && !nativePitchDecay(20.f, std::numeric_limits<float>::quiet_NaN()),
          "unrelated orientation changes and invalid observations do not restore pitch");
    auto const normal = gamemod_tacz::bot_aim::kNormalTuning;
    auto const easy = gamemod_tacz::bot_aim::kEasyTuning;
    auto const hard = gamemod_tacz::bot_aim::kHardTuning;
    check(gamemod_tacz::bot_aim::turnSpeed(easy) == 180.0f, "easy turn rate lower bound is 180 deg/s");
    check(gamemod_tacz::bot_aim::turnSpeed(normal) == 270.0f, "normal turn rate is 270 deg/s");
    check(gamemod_tacz::bot_aim::turnSpeed(hard) == 360.0f, "hard turn rate upper bound is 360 deg/s");
    check(gamemod_tacz::bot_aim::turnSpeed(Tuning{110, 80, 900, 6}) == 360.0f,
          "configured turn speed can never exceed 360 deg/s");
    check(gamemod_tacz::bot_aim::turnSpeed(Tuning{110, 80, 10, 6}) == 180.0f,
          "configured turn speed can never fall below 180 deg/s");

    auto const oneTick = gamemod_tacz::bot_aim::turnToward({0, 0}, {0, 90}, normal, 1.0f);
    check(near(oneTick.yaw, 13.5f, 0.05f) && near(oneTick.pitch, 0.0f, 0.05f),
          "one 50 ms tick advances by turnSpeed/20 only");

    auto const arc = gamemod_tacz::bot_aim::turnToward({0, 170}, {0, -170}, normal, 1.0f);
    check(arc.yaw < -170.0f || arc.yaw > 170.0f, "shortest arc crosses the wrap boundary");
    check(near(gamemod_tacz::bot_aim::angleBetweenDeg({0, 170}, arc), 13.5f, 0.05f),
          "wrapped turn advances by the yaw rate budget");

    auto const diagonal = gamemod_tacz::bot_aim::turnToward({20, 20}, {0, 0}, normal, 1.0f);
    float const movedYaw = 20.0f - diagonal.yaw;
    float const movedPitch = 20.0f - diagonal.pitch;
    check(std::hypot(movedYaw, movedPitch) <= 13.5f + 0.05f,
          "combined yaw and pitch motion stays within the per-tick speed budget");
    check(movedPitch > 0.0f && movedYaw > 0.0f, "combined turn moves both axes toward the target");

    auto const noOvershoot = gamemod_tacz::bot_aim::turnToward({0, 0}, {0, 10}, normal, 20.0f);
    check(near(noOvershoot.yaw, 10.0f, 0.01f), "a large elapsed interval clamps at the destination");

    auto const settled = gamemod_tacz::bot_aim::turnToward({10, -20}, {10, -20}, normal, 1.0f);
    check(near(settled.pitch, 10.0f, 0.001f) && near(settled.yaw, -20.0f, 0.001f),
          "turn requests already on target do not drift");

    auto const invalid = gamemod_tacz::bot_aim::turnToward(
        {12.0f, 34.0f}, {std::numeric_limits<float>::quiet_NaN(), 0.0f}, normal, 1.0f);
    check(near(invalid.pitch, 12.0f) && near(invalid.yaw, 34.0f),
          "an invalid destination leaves the current view unchanged");
}

void testBotAimFireToleranceAndScatter() {
    auto const easy = gamemod_tacz::bot_aim::kEasyTuning;
    auto const normal = gamemod_tacz::bot_aim::kNormalTuning;
    auto const hard = gamemod_tacz::bot_aim::kHardTuning;
    check(gamemod_tacz::bot_aim::fireTolerance(easy) == 8.0f, "easy firing tolerance is 8 degrees");
    check(gamemod_tacz::bot_aim::fireTolerance(normal) == 6.0f, "normal firing tolerance is 6 degrees");
    check(gamemod_tacz::bot_aim::fireTolerance(hard) == 4.0f, "hard firing tolerance is 4 degrees");
    check(gamemod_tacz::bot_aim::fireTolerance(Tuning{110, 80, 270, 20}) == 8.0f,
          "configured firing tolerance is capped at 8 degrees");
    check(gamemod_tacz::bot_aim::fireTolerance(Tuning{110, 80, 270, 1}) == 4.0f,
          "configured firing tolerance is floored at 4 degrees");

    check(gamemod_tacz::bot_aim::canFireAt({0, 0}, {0, 4}, hard),
          "hard bot may fire on the 4 degree boundary");
    check(!gamemod_tacz::bot_aim::canFireAt({0, 0}, {0, 4.1f}, hard),
          "hard bot refuses beyond its actual aim tolerance");
    check(gamemod_tacz::bot_aim::canFireAt({0, 0}, {4, 4}, normal),
          "combined pitch and yaw are measured as a 3D aim error");
    check(!gamemod_tacz::bot_aim::canFireAt({0, 0}, {5, 5}, normal),
          "combined error above the tolerance blocks firing");
    check(gamemod_tacz::bot_aim::canFireAt({0, 0}, {0, 8}, easy),
          "easy bot accepts its configured 8 degree tolerance");
    check(!gamemod_tacz::bot_aim::canFireAt(
              {0, 0}, {std::numeric_limits<float>::quiet_NaN(), 0}, normal),
          "invalid target angles cannot pass the fire gate");

    using gamemod_tacz::bot_aim::roundAligned;
    check(roundAligned({0, 179}, {1, -179}, {1, -178}, normal),
          "a small adjustment across the yaw seam can continue a burst");
    check(!roundAligned({0, 0}, {0, 0}, {0, 180}, normal),
          "a target that crossed behind cannot receive a tail round");
    check(!roundAligned({0, 0}, {0, 25}, {0, 25}, normal),
          "tracking a new direction cannot redirect an earlier burst");
    check(!roundAligned({0, -5}, {0, 5}, {0, 0}, normal),
          "the actual crosshair must still agree with the trigger direction");
    check(!roundAligned({89, 0}, {89, 0}, {89, 180}, normal),
          "a narrow 3D angle near a pole does not override the view cone");

    auto const shot = gamemod_tacz::bot_aim::addScatter({10.0f, 179.0f}, -2.0f, 5.0f);
    check(near(shot.pitch, 8.0f) && near(shot.yaw, -176.0f),
          "shot scatter is applied around the actual crosshair and wraps yaw");
    auto const clamped = gamemod_tacz::bot_aim::addScatter({89.0f, 0.0f}, 5.0f, 0.0f);
    check(near(clamped.pitch, 90.0f), "shot scatter keeps pitch inside the engine range");
}
