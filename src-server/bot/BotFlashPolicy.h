#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gamemod_tacz::bot_flash {

inline constexpr float kBlindThreshold = 0.5f;

struct Effects {
    bool blind{};
    bool entered{};
    bool resetEngagement{};
    float extraSpread{};
    std::uint64_t extraReactionTicks{};
    std::uint64_t weakReactionUntil{};

    [[nodiscard]] bool readyToShoot(
        std::uint64_t tick, std::uint64_t acquiredTick, std::uint64_t reactionTicks
    ) const {
        return !blind && tick >= weakReactionUntil && tick >= acquiredTick
            && tick - acquiredTick >= reactionTicks + extraReactionTicks;
    }
};

class Policy {
public:
    [[nodiscard]] bool blocksRounds() const { return mRounds != Rounds::Open; }

    // Called by the per-round event. Leave the scheduled visual sample and
    // its reaction timers alone, even if the flash ends before the next update.
    [[nodiscard]] bool shouldBlockRound(float intensity, std::uint64_t remaining) {
        if (!blocksRounds() && intensity >= kBlindThreshold && intensity <= 1.0f && remaining) {
            mRounds = Rounds::InterruptPending;
        }
        return blocksRounds();
    }

    // Only the next BO trigger, after target and reaction checks, may reopen
    // the gate. A synchronous event can still report a new flash before it fires.
    [[nodiscard]] bool beginTrigger() {
        if (mBlind || mRounds == Rounds::InterruptPending) return false;
        mRounds = Rounds::Open;
        return true;
    }

    void restoreAfterRefusal() {
        if (!blocksRounds()) mRounds = Rounds::Reacquiring;
    }

    // A failed read is not an all-clear. Keep an observed blindness bounded
    // by BT's last expiry, without extending the deadline on repeated errors.
    // An explicit NOT_FOUND goes through sample() and ends it immediately.
    [[nodiscard]] Effects onQueryFailure(std::uint64_t tick) {
        if (mBlind && tick < mExpires) return {.blind = true};
        return sample(tick, 0.0f, 0, 0);
    }

    [[nodiscard]] Effects sample(
        std::uint64_t tick, float intensity, std::uint64_t remaining, std::uint32_t revision
    ) {
        bool const interrupted = mRounds == Rounds::InterruptPending;
        if (interrupted) mRounds = Rounds::Reacquiring;
        if (!(intensity > 0.0f && intensity <= 1.0f) || !remaining) {
            mActive = mBlind = false;
            mWeakReactionUntil = 0;
            return {.resetEngagement = interrupted};
        }

        bool const blind = intensity >= kBlindThreshold;
        auto const expires = tick + remaining;
        // BT revisions also cover non-visual channels. Only re-arm a weak
        // reaction when the visual sample itself grows or lasts longer.
        bool const entered = !mActive || blind != mBlind ||
            (!blind && revision != mRevision && (intensity > mIntensity || expires > mExpires));
        mActive = true;
        mBlind = blind;
        mRevision = revision;
        mIntensity = intensity;
        mExpires = expires;
        if (blind) {
            mWeakReactionUntil = 0;
            mRounds = Rounds::Reacquiring;
            return {.blind = true, .entered = entered, .resetEngagement = interrupted || entered};
        }

        constexpr float maxWeakDelayTicks = 8.0f;
        constexpr float extraSpreadPerIntensity = 12.0f;
        auto const delay = std::min(remaining,
            static_cast<std::uint64_t>(std::ceil(intensity * maxWeakDelayTicks / kBlindThreshold)));
        if (entered) mWeakReactionUntil = tick + delay;
        return {
            .entered = entered,
            .resetEngagement = interrupted,
            .extraSpread = intensity * extraSpreadPerIntensity,
            .extraReactionTicks = delay,
            .weakReactionUntil = std::min(mWeakReactionUntil, expires),
        };
    }

private:
    enum class Rounds { Open, InterruptPending, Reacquiring };
    Rounds mRounds = Rounds::Open;
    bool mActive{};
    bool mBlind{};
    std::uint32_t mRevision{};
    float mIntensity{};
    std::uint64_t mExpires{};
    std::uint64_t mWeakReactionUntil{};
};

} // namespace gamemod_tacz::bot_flash
