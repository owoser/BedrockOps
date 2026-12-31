#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace gamemod_tacz::combat {

struct ShotProvenance {
    std::string_view ownerUuid;
    std::string_view roomId;
    std::uint64_t epoch = 0;
    std::uint64_t membership = 0;
    std::uint64_t spawnedAtTick = 0;
    std::uint64_t firedAtTick = 0;
};

[[nodiscard]] inline bool matchesShotProvenance(
    ShotProvenance const& shot, std::string_view ownerUuid, std::string_view roomId,
    std::uint64_t epoch, std::uint64_t membership, std::uint64_t spawnedAtTick,
    std::uint64_t currentTick, std::uint64_t maxAgeTicks
) noexcept {
    return !shot.ownerUuid.empty() && shot.ownerUuid == ownerUuid && !shot.roomId.empty() && shot.roomId == roomId
        && shot.epoch == epoch && shot.membership == membership && shot.spawnedAtTick == spawnedAtTick
        && currentTick >= shot.firedAtTick && currentTick - shot.firedAtTick <= maxAgeTicks;
}

// The serial identifies one immutable launch stamp. Revalidate that stamp's
// room, epoch, owner, membership and spawn on every target, even on a match.
struct ExplosionIdentity {
    std::uint64_t tick;
    std::uint64_t serial;
    std::int64_t bullet;
    std::uint64_t bulletRuntime;
    std::int64_t shooter;
    std::uint64_t shooterRuntime;
    int dimension;
    std::uint8_t team;

    bool operator==(ExplosionIdentity const&) const = default;

    [[nodiscard]] bool matchesSource(bool childExplosion, std::int64_t entityId, std::int64_t childId,
                                     int bulletDimension, int shooterDimension) const noexcept {
        return childExplosion && dimension == bulletDimension && dimension == shooterDimension
            && shooter != bullet && ((entityId == shooter && childId == bullet)
                || (entityId == bullet && childId == shooter));
    }
};

// TaCZ visits splash targets synchronously, then invokes ExplodeComponent.
// Open only after this very splash caused the shooter's logical death.
class ExplosionContinuation {
    std::optional<ExplosionIdentity> active;

public:
    void afterSelfKill(ExplosionIdentity const& id) noexcept { active = id; }

    [[nodiscard]] bool permits(ExplosionIdentity const& id, bool alive, bool nativeDeath) const noexcept {
        return !alive && !nativeDeath && active && *active == id;
    }

    void clear() noexcept { active.reset(); }
};

enum class TargetPolicy { Deny, Immune, Allow };

// Only valid combatants reach this point. Immunity applies to one target,
// never to the projectile or to other targets in the same blast.
[[nodiscard]] constexpr TargetPolicy combatTargetPolicy(
    bool spawnProtected, bool teamMode, bool sameTeam, bool self, bool friendlyFire
) noexcept {
    return spawnProtected || (teamMode && sameTeam && !self && !friendlyFire)
        ? TargetPolicy::Immune : TargetPolicy::Allow;
}

enum class DirectHitDecision { Cancel, SuppressDamage, Continue, RecordHit };

// Victim unique ID is the map key. Both native damage parts must still
// match the same projectile, attacker and victim life within that tick.
struct ContactIdentity {
    std::uint64_t tick;
    std::int64_t attacker;
    std::int64_t bullet;
    std::uint64_t bulletRuntime;
    std::uint64_t victimRuntime;
    std::uint64_t membership;
    std::uint64_t spawned;

    bool operator==(ContactIdentity const&) const = default;

    // Only Post may lack a bullet. Never use this relaxed check to award damage.
    [[nodiscard]] bool matchesPost(std::uint64_t now, std::int64_t shooter, std::uint64_t victim,
                                   bool hasBullet, std::int64_t id, std::uint64_t runtime) const noexcept {
        return tick == now && attacker == shooter && victimRuntime == victim
            && (!hasBullet || (bullet == id && bulletRuntime == runtime));
    }
};

// Only after validating the launch stamp. Pre cancellation also skips TaCZ's
// after-damage callback. Explosion capability belongs to the live projectile.
[[nodiscard]] inline DirectHitDecision classifyVerifiedDirectHit(
    TargetPolicy policy, float base, float multiplier
) noexcept {
    if (policy == TargetPolicy::Deny || !std::isfinite(base) || base < 0
        || !std::isfinite(multiplier) || multiplier < 0)
        return DirectHitDecision::Cancel;
    float const damage = base * multiplier;
    if (!std::isfinite(damage)) return DirectHitDecision::Cancel;
    if (policy == TargetPolicy::Immune) return DirectHitDecision::SuppressDamage;
    return damage > 0 ? DirectHitDecision::RecordHit : DirectHitDecision::Continue;
}

[[nodiscard]] inline std::string_view killGunId(std::string_view directHitGunId,
                                                 std::string_view verifiedShotGunId) noexcept {
    return directHitGunId.empty() ? verifiedShotGunId : directHitGunId;
}

[[nodiscard]] inline std::string ownedKillGunId(std::string_view directHitGunId,
                                                std::string_view verifiedShotGunId) {
    return std::string(killGunId(directHitGunId, verifiedShotGunId));
}

} // namespace gamemod_tacz::combat
