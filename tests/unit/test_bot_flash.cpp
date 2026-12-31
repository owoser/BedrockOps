#include "bot/BotFlashPolicy.h"

#include <limits>
#include <stdexcept>

namespace {

using gamemod_tacz::bot_flash::Policy;

void check(bool condition, char const* message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

void testBotFlashStrongHoldAndRecovery() {
    Policy policy;
    check(!policy.shouldBlockRound(0.49f, 10), "a weak round sample leaves the current trigger alone");
    check(policy.shouldBlockRound(0.5f, 1), "the first strong round is blocked before the scheduler runs");
    check(!policy.beginTrigger(), "a pending interruption cannot be cleared by a stale firing decision");
    auto strong = policy.sample(100, 1.0f, 76, 11);
    check(strong.resetEngagement && !policy.beginTrigger(), "the scheduler clears engagement and keeps blind fire locked");
    check(strong.blind && strong.entered, "a full visual flash interrupts an already reacting bot");
    check(!strong.readyToShoot(100, 50, 5), "an old target and satisfied reaction cannot bypass strong flash");
    strong = policy.sample(136, 1.0f, 40, 11);
    check(strong.blind && !strong.entered && !strong.resetEngagement, "hold and fade do not repeat the interruption");
    strong = policy.sample(156, 0.5f, 20, 12);
    check(strong.blind && !strong.entered, "the inclusive threshold and a revised strong sample keep the stop");

    auto weak = policy.sample(157, 0.46f, 19, 12);
    check(!weak.blind && weak.entered && weak.extraSpread > 0, "fade below the threshold reopens search with a penalty");
    check(!weak.readyToShoot(157, 157, 4), "a newly acquired target requires a fresh reaction");
    check(policy.shouldBlockRound(0.46f, 19), "the old burst remains blocked during weak recovery");
    auto clear = policy.sample(176, 0.0f, 0, 0);
    check(clear.readyToShoot(176, 157, 4) && clear.extraSpread == 0, "expiry restores normal reaction and accuracy");
    check(policy.shouldBlockRound(0.0f, 0), "expiry and completed reaction alone cannot release the old burst");
    check(policy.beginTrigger() && !policy.shouldBlockRound(0.0f, 0), "the new trigger permits its synchronous round");
    policy.restoreAfterRefusal();
    check(policy.blocksRounds(), "a refused trigger restores the old round lock");
    check(policy.beginTrigger() && policy.shouldBlockRound(0.8f, 12), "a synchronous strong sample relatches immediately");
    check(policy.sample(177, 0.0f, 0, 0).resetEngagement, "a new interruption survives the trigger return");
}

void testBotFlashWeakDelayDoesNotAccumulate() {
    Policy policy;
    auto weak = policy.sample(200, 0.25f, 19, 20);
    check(weak.entered && weak.extraReactionTicks == 4 && weak.extraSpread == 3.0f,
          "the reported intensity controls both weak penalties");
    check(weak.weakReactionUntil == 204 && !weak.readyToShoot(203, 150, 6), "an existing target pauses once");

    check(!policy.shouldBlockRound(0.25f, 18), "a weak round check does not latch or extend the reaction");
    auto same = policy.sample(201, 0.25f, 18, 20);
    check(!same.entered && same.weakReactionUntil == 204, "repeated holding samples do not push the deadline");
    auto otherChannel = policy.sample(202, 0.25f, 17, 21);
    check(!otherChannel.entered && otherChannel.weakReactionUntil == 204,
          "a revision with no visual change cannot re-arm reaction");
    auto fading = policy.sample(204, 0.2f, 15, 21);
    check(fading.readyToShoot(204, 150, 6) && fading.extraSpread < weak.extraSpread,
          "an already acquired target can shoot with gradually improving accuracy");

    auto nextFlash = policy.sample(205, 0.3f, 22, 22);
    check(nextFlash.entered && nextFlash.weakReactionUntil == 210,
          "a fresh visual pulse replaces the weak deadline without stacking it");
    auto stronger = policy.sample(206, 0.65f, 49, 23);
    check(stronger.entered && stronger.blind && !stronger.readyToShoot(206, 150, 6),
          "a stronger pulse immediately supersedes weak reaction");
}

void testBotFlashQueryFailure() {
    Policy policy;
    check(!policy.onQueryFailure(5).blind, "an unavailable bridge cannot invent a flash");
    check(policy.sample(10, 0.9f, 8, 7).blind, "a strong sample supplies the expiry");
    auto gap = policy.onQueryFailure(11);
    check(gap.blind && !gap.entered && !gap.resetEngagement && !policy.beginTrigger(),
          "a failed read cannot release the trigger or restart blindness");
    check(!policy.sample(12, 0.3f, 6, 7).blind, "a valid weak sample immediately replaces the fallback");
    check(policy.sample(14, 0.8f, 9, 8).blind, "a new flash replaces the deadline");
    check(policy.onQueryFailure(18).blind && policy.onQueryFailure(22).blind, "intermittent reads keep the lock");
    check(!policy.onQueryFailure(23).blind && policy.blocksRounds(), "stale blindness expires but the old burst stays blocked");
    check(policy.beginTrigger(), "the next fresh engagement can fire");
    check(policy.sample(30, 1.f, 60, 9).blind && !policy.sample(31, 0.f, 0, 0).blind,
          "explicit removal overrides the old expiry");
    check(policy.sample(40, 0.8f, 40, 10).blind, "flash before respawn");
    policy = {};
    check(!policy.onQueryFailure(41).blind && !policy.blocksRounds(), "respawn discards even a long deadline");
}

void testBotFlashDurationAndReset() {
    Policy policy;
    auto brief = policy.sample(300, 0.4f, 1, 1);
    check(brief.extraReactionTicks == 1 && brief.weakReactionUntil == 301, "weak delay is bounded by the BT phase");
    auto hearingOnly = policy.sample(301, 0.0f, 0, 2);
    check(hearingOnly.readyToShoot(301, 290, 6) && hearingOnly.extraSpread == 0,
          "an expired visual channel has no effect even if BT still has another channel");
    auto invalid = policy.sample(302, std::numeric_limits<float>::quiet_NaN(), 10, 2);
    check(!invalid.blind && invalid.extraSpread == 0, "invalid samples cannot create visual impairment");
    check(!policy.sample(303, 1.0f, 0, 3).blind, "a positive sample with no remaining visual phase has no effect");

    check(!policy.shouldBlockRound(1.0f, 0) && !policy.shouldBlockRound(std::numeric_limits<float>::quiet_NaN(), 10),
          "invalid round samples cannot lock firing");
    check(policy.shouldBlockRound(0.7f, 2), "a short flash can be seen only by a queued round");
    auto skipped = policy.sample(304, 0.0f, 0, 4);
    check(!skipped.blind && skipped.resetEngagement && policy.blocksRounds(),
          "a missed strong interval still clears the old target and blocks the tail");
    check(!policy.sample(305, 0.0f, 0, 0).resetEngagement, "the interruption is consumed once");
    check(!skipped.readyToShoot(305, 304, 3) && policy.shouldBlockRound(0.0f, 0),
          "reaction to a new target must finish before the next trigger");
    check(skipped.readyToShoot(307, 304, 3) && policy.beginTrigger(), "the fresh trigger may resume after reaction");
    check(policy.shouldBlockRound(0.8f, 4), "a second short flash interrupts the next burst");
    auto faded = policy.sample(308, 0.2f, 2, 5);
    check(faded.resetEngagement && !faded.blind && faded.extraSpread > 0 && policy.blocksRounds(),
          "a skipped strong phase also forces reacquisition during weak fade");
    auto strong = policy.sample(309, 0.8f, 50, 4);
    check(strong.blind && strong.entered, "a valid sample starts a strong episode");
    policy = {};
    check(!policy.blocksRounds(), "respawn discards the previous life round lock");
    auto newLife = policy.sample(310, 0.0f, 0, 0);
    check(!newLife.blind && newLife.weakReactionUntil == 0, "respawn reset discards the old phase and deadline");
    check(policy.sample(311, 0.8f, 50, 4).entered, "the new life can react even if a revision number is reused");
    policy = {};
    check(policy.shouldBlockRound(0.9f, 2), "a round can latch immediately before suspension");
    policy = {};
    check(!policy.sample(312, 0.0f, 0, 0).resetEngagement && !policy.blocksRounds(),
          "suspension discards an unconsumed interruption");
}
