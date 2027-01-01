#include "combat/CombatEngine.h"
#include "combat/ShotAttribution.h"
#include "integration/ThrowBridge.h"
#include "armory/ThrowableDefaults.h"

#include "combat/ArenaProtector.h"
#include "core/Logger.h"
#include "core/Config.h"
#include "integration/TaczAdapter.h"
#include "integration/TaczGateway.h"
#include "room/RoomManager.h"
#include "arena/PlayerStateReconciler.h"
#include "bot/BotManager.h"
#include "nametags/NameTagManager.h"
#include "net/ServerNetGateway.h"
#include "spectate/SpectateManager.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerAttackEvent.h"
#include "ll/api/event/player/PlayerDieEvent.h"
#include "ll/api/event/player/PlayerRespawnEvent.h"
#include "mc/server/ServerPlayer.h"
#include "ll/api/service/Bedrock.h"
#include "mc/network/packet/UpdateAttributesPacketPayload.h"
#include "mc/world/attribute/AttributeData.h"
#include "ll/api/event/player/PlayerInteractBlockEvent.h"
#include "ll/api/event/player/PlayerJumpEvent.h"
#include "ll/api/event/player/PlayerSneakEvent.h"
#include "ll/api/event/player/PlayerSprintEvent.h"
#include "ll/api/event/player/PlayerSwingEvent.h"
#include "ll/api/event/player/PlayerUseItemEvent.h"
#include "ll/api/memory/Hook.h"
#include "mc/deps/shared_types/legacy/actor/ActorDamageCause.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/platform/UUID.h"
#include "mc/server/commands/CommandUtils.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/actor/ActorDamageSource.h"
#include "mc/world/actor/ActorDamageByBlockSource.h"
#include "mc/world/actor/ActorHurtResult.h"
#include "mc/world/actor/HurtParameters.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/attribute/AttributeBuff.h"
#include "mc/world/attribute/AttributeInstance.h"
#include "mc/world/attribute/AttributeInstanceConstRef.h"
#include "mc/world/attribute/BaseAttributeMap.h"
#include "mc/world/attribute/HealthAttributeDelegate.h"
#include "mc/world/attribute/SharedAttributes.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gamemod_tacz {
namespace {

using DamageCause = SharedTypes::Legacy::ActorDamageCause;

Player* asPlayer(Actor* actor) {
    return actor && actor->isPlayer() ? static_cast<Player*>(actor) : nullptr;
}

Actor* findActor(Level& level, ActorUniqueID id) {
    return id == ActorUniqueID::INVALID_ID() ? nullptr : level.fetchEntity(id, false);
}

struct DamageActors {
    bool    isEntity = false;
    bool    isChild  = false;
    Player* attacker = nullptr;
    Actor*  projectile = nullptr;
};

DamageActors resolveDamageActors(Level& level, ActorDamageSource const& source) {
    // Use public virtual dispatch (not the generated $ thunks). Child damage
    // identifies both the responsible actor and the projectile that inflicted damage.
    bool const child  = (source.*&ActorDamageSource::isChildEntitySource)();
    bool const entity = child || (source.*&ActorDamageSource::isEntitySource)();
    if (!entity) return {};

    auto* entityActor   = findActor(level, (source.*&ActorDamageSource::getEntityUniqueID)());
    auto* damagingActor = child ? findActor(level, (source.*&ActorDamageSource::getDamagingEntityUniqueID)()) : nullptr;

    // ActorDamageByChildActorSource may expose the child projectile on getDamagingEntityUniqueID()
    // or getEntityUniqueID() depending on constructor field mapping; normalize both cleanly.
    Actor* projectile = nullptr;
    if (damagingActor && damagingActor->getTypeName() == "tacz:bullet") {
        projectile = damagingActor;
    } else if (entityActor && entityActor->getTypeName() == "tacz:bullet") {
        projectile = entityActor;
    } else if (child) {
        projectile = damagingActor && !asPlayer(damagingActor) ? damagingActor
                   : (entityActor && !asPlayer(entityActor) ? entityActor : damagingActor);
    }

    Player* attacker = asPlayer(entityActor);
    if (!attacker) attacker = asPlayer(damagingActor);
    if (!attacker && projectile) attacker = projectile->getPlayerOwner();
    if (!attacker && entityActor && child) attacker = entityActor->getPlayerOwner();
    if (!attacker && damagingActor && child) attacker = damagingActor->getPlayerOwner();
    return {entity, child, attacker, projectile};
}

struct Participant {
    std::string       uuid;
    Room*             room   = nullptr;
    RoomPlayer const* member = nullptr;

    [[nodiscard]] bool canFight() const { return room && member && room->canPlayerFight(*member); }
};

Participant findParticipant(RoomManager& rooms, Player const* player) {
    if (!player) return {};
    auto  uuid   = player->getUuid().asString();
    auto* room   = rooms.findPlayerRoom(uuid);
    auto* member = room ? room->findPlayer(uuid) : nullptr;
    return {std::move(uuid), room, member};
}

// TaCZ creates the projectile via the public spawn API and carries that actor in child damage.
// Bind launch-time weapon and room/round identity directly to each spawned projectile.
struct ShotStamp {
    std::uint64_t serial;
    std::uint64_t runtimeId;
    std::int64_t shooterId;
    std::uint64_t shooterRuntime;
    int dimension;
    std::uint64_t tick;
    std::uint64_t epoch;
    std::uint64_t membership;
    std::uint64_t spawnedAtTick;
    std::string ownerUuid;
    std::string roomId;
    std::string gunId;
    std::string weaponName;
    TaczAdapter::AmmoReward ammoReward;
};

constexpr std::size_t kMaxTrackedShots = 32768;
constexpr std::uint64_t kShotRetentionTicks = 20 * 600;
std::unordered_map<std::int64_t, ShotStamp> shots;
std::deque<std::pair<std::int64_t, std::uint64_t>> shotOrder;
std::uint64_t nextShotSerial = 0;

bool rememberShot(Actor const& bullet, Player const& player) {
    auto& manager = RoomManager::getInstance();
    auto const shooter = findParticipant(manager, &player);
    if (!shooter.canFight() || !shooter.room->combatEpoch()) return false;
    auto const tick = manager.currentTick();
    auto weapon = TaczAdapter::resolveWeaponIdentity(player);
    while (!shotOrder.empty()) {
        auto const [oldId, oldSerial] = shotOrder.front();
        auto const entry = shots.find(oldId);
        bool const obsolete = entry == shots.end() || entry->second.serial != oldSerial;
        if (!obsolete && shotOrder.size() < kMaxTrackedShots && tick >= entry->second.tick
            && tick - entry->second.tick <= kShotRetentionTicks) break;
        if (!obsolete) shots.erase(entry);
        shotOrder.pop_front();
    }
    auto const serial = ++nextShotSerial;
    auto const id = bullet.getOrCreateUniqueID().rawID;
    shots.insert_or_assign(id, ShotStamp{
        serial, bullet.getRuntimeID().rawID, player.getOrCreateUniqueID().rawID, player.getRuntimeID().rawID,
        static_cast<int>(bullet.getDimensionId()), tick, shooter.room->combatEpoch(),
        shooter.member->membershipGeneration, shooter.member->spawnedAtTick, shooter.uuid,
        shooter.room->config().id, std::move(weapon.gunId), std::move(weapon.displayName),
        (shooter.room->config().rules.bonusMagOnKill || ConfigManager::getInstance().get().tacz.heavyKillRefill) ? TaczAdapter::resolveMagazineReward(player) : TaczAdapter::AmmoReward{},
    });
    shotOrder.emplace_back(id, serial);
    shooter.room->markPlayerActive(shooter.uuid, tick);
    shooter.room->clearSpawnProtection(shooter.uuid);
    return true;
}

ShotStamp const* findShot(Actor const& bullet) {
    auto const it = shots.find(bullet.getOrCreateUniqueID().rawID);
    return it != shots.end() && it->second.runtimeId == bullet.getRuntimeID().rawID ? &it->second : nullptr;
}

bool matchesLaunch(ShotStamp const& stamp, Participant const& shooter, std::uint64_t tick) {
    if (!shooter.room || !shooter.member || !shooter.room->combatEpoch()) return false;
    return combat::matchesShotProvenance(
        {stamp.ownerUuid, stamp.roomId, stamp.epoch, stamp.membership, stamp.spawnedAtTick, stamp.tick},
        shooter.uuid, shooter.room->config().id, shooter.room->combatEpoch(), shooter.member->membershipGeneration,
        shooter.member->spawnedAtTick, tick, kShotRetentionTicks);
}

bool hitHasRoomProvenance(ShotStamp const* stamp, Participant const& shooter,
                          Participant const& target, std::uint64_t tick, DamageCredit credit = DamageCredit::Live) {
    return stamp && target.canFight() && shooter.room == target.room
        && (credit == DamageCredit::SameExplosion || shooter.canFight()) && matchesLaunch(*stamp, shooter, tick);
}

thread_local combat::ExplosionContinuation splash;

// Only TaCZ child explosions with BOTH native identities can cross the
// shooter's own logical death. An owner inferred from a missing source cannot.
std::optional<combat::ExplosionIdentity> explosionIdentity(
    ActorDamageSource const& source, DamageActors const& actors, ShotStamp const* shot,
    Participant const& shooter, std::uint64_t tick
) {
    if (!shot || !actors.attacker || !actors.projectile || !matchesLaunch(*shot, shooter, tick)
        || actors.attacker->getOrCreateUniqueID().rawID != shot->shooterId
        || actors.attacker->getRuntimeID().rawID != shot->shooterRuntime) return std::nullopt;
    auto const bullet = actors.projectile->getOrCreateUniqueID();
    combat::ExplosionIdentity const id{tick, shot->serial, bullet.rawID, shot->runtimeId, shot->shooterId,
        shot->shooterRuntime, shot->dimension, static_cast<std::uint8_t>(shooter.member->team)};
    if (!id.matchesSource(actors.isChild && source.mCause == DamageCause::EntityExplosion,
                          source.getEntityUniqueID().rawID, source.getDamagingEntityUniqueID().rawID,
                          static_cast<int>(actors.projectile->getDimensionId()), static_cast<int>(actors.attacker->getDimensionId())))
        return std::nullopt;
    return id;
}

DamageCredit damageCredit(ActorDamageSource const& source, DamageActors const& actors, bool thrown) {
    if (thrown) return DamageCredit::VerifiedThrow;
    if (source.mCause != DamageCause::EntityExplosion || !actors.attacker || !actors.projectile
        || actors.projectile->getTypeName() != "tacz:bullet") return DamageCredit::Live;
    auto& rooms = RoomManager::getInstance();
    auto const shooter = findParticipant(rooms, actors.attacker);
    if (!shooter.member || shooter.member->alive) return DamageCredit::Live;
    auto const id = explosionIdentity(source, actors, findShot(*actors.projectile), shooter, rooms.currentTick());
    return id && splash.permits(*id, shooter.member->alive, shooter.member->nativeRespawn.pending)
        ? DamageCredit::SameExplosion : DamageCredit::Live;
}

bool denyProtectedActor(Actor const* actor, Participant const& participant) {
    if (!actor) return false;
    auto const& protector = ArenaProtector::getInstance();
    if (actor->isPlayer()) {
        auto const& player = static_cast<Player const&>(*actor);
        if (protector.playerState(player).inSetup || RoomManager::getInstance().isPlayerInProtectedLobby(player)) {
            return true;
        }
    }
    auto const& pos = actor->getPosition();
    int const dim = static_cast<int>(actor->getDimensionId());
    if (!protector.isProtectedArea(dim, pos.x, pos.y, pos.z)) return false;
    // Arenas are themselves protected against outsiders, not against valid combat
    // participants inside their own bounds. Waiting/round phases are checked separately.
    return !participant.canFight() || (participant.room->config().bounds.enabled
        && !participant.room->config().bounds.contains(Location{dim, pos.x, pos.y, pos.z}));
}

using combat::TargetPolicy;

TargetPolicy targetPolicy(Actor const& target, Actor const* source, Participant const& defender,
                          Participant const& aggressor, bool entitySource, std::uint64_t tick, DamageCredit credit = DamageCredit::Live) {
    bool const delayed = credit != DamageCredit::Live;
    if ((target.isPlayer() && SpectateManager::getInstance().isSpectating(defender.uuid))
        || denyProtectedActor(&target, defender) || (!delayed && denyProtectedActor(source, aggressor))
        || (source && source->getDimensionId() != target.getDimensionId())) return TargetPolicy::Deny;
    if (!defender.room && !aggressor.room) return TargetPolicy::Allow;
    if ((entitySource && defender.room != aggressor.room) || !defender.canFight()
        || (aggressor.room && !delayed && !aggressor.canFight())) return TargetPolicy::Deny;
    auto const& config = defender.room->config();
    return combat::combatTargetPolicy(defender.member->spawnProtected(tick), isTeamMode(config.mode),
        aggressor.member && aggressor.member->team == defender.member->team, source == &target, config.rules.friendlyFire);
}

LL_STATIC_HOOK(
    TaczProjectileSpawnHook,
    ll::memory::HookPriority::Normal,
    &CommandUtils::spawnEntityAt,
    Actor*,
    BlockSource& region,
    Vec3 const& pos,
    ActorDefinitionIdentifier const& type,
    ActorUniqueID& id,
    Actor* summoner
) {
    auto* actor = origin(region, pos, type, id, summoner);
    if (actor && actor->getTypeName() == "tacz:bullet") {
        if (auto* player = asPlayer(summoner)) (void)rememberShot(*actor, *player);
    }
    return actor;
}

struct GunHit {
    std::string   gunId;
    std::string   gunDisplayId;
    bool          isHeadShot;
};

struct GunContact {
    combat::ContactIdentity identity;
    std::optional<GunHit> hit;
    bool preventIgnition = false;
};

combat::ContactIdentity contactIdentity(Player const& victim, RoomPlayer const& member,
                                        Actor const& attacker, Actor const& bullet, std::uint64_t tick) {
    return {tick, attacker.getOrCreateUniqueID().rawID, bullet.getOrCreateUniqueID().rawID,
            bullet.getRuntimeID().rawID, victim.getRuntimeID().rawID, member.membershipGeneration, member.spawnedAtTick};
}

using AmmoBlockKey = std::tuple<BlockSource const*, int, int, int>;

struct AmmoBlockHits {
    std::uint64_t tick;
    // The SDK publishes observations first, then dispatches the block hits in a batch.
    // Keep each observed shot rather than replacing a prior pellet at the same position.
    struct Attribution {
        ActorUniqueID shooter;
        std::string   roomId;
    };
    std::vector<Attribution> hits;
};

// Gateway actor pointers are borrowed only for the callback. Keep stable identities
// instead, and match both native damage stages to the identical projectile and tick.
thread_local std::unordered_map<std::int64_t, GunContact> gunContacts;
thread_local std::map<AmmoBlockKey, AmmoBlockHits> ammoBlockHits;
thread_local std::optional<std::uint64_t> observedTick;
thread_local std::unordered_map<std::int64_t, std::uint64_t> explosionMotion;

void prepareObservations(std::uint64_t tick) {
    if (observedTick == tick) return;
    gunContacts.clear();
    ammoBlockHits.clear();
    observedTick = tick;
}

void onGunHurtPre(TaczGateway::GunHurtPreContext& ctx) {
    if (ctx.cancel || !ctx.victim) return;
    auto& rooms = RoomManager::getInstance();
    auto const tick = rooms.currentTick();
    auto* victim = asPlayer(ctx.victim);
    auto* attacker = asPlayer(ctx.attacker);
    auto const defender = findParticipant(rooms, victim);
    auto const aggressor = findParticipant(rooms, attacker);
    auto const* shot = ctx.bullet ? findShot(*ctx.bullet) : nullptr;
    bool const managed = shot || defender.room || aggressor.room;
    // Replace any earlier observation even when this contact is rejected or has zero damage.
    prepareObservations(tick);
    if (victim) gunContacts.erase(victim->getOrCreateUniqueID().rawID);
    auto const policy = targetPolicy(*ctx.victim, ctx.attacker, defender, aggressor, true, tick);
    if (policy == TargetPolicy::Deny
        || (managed && (!ctx.bullet || ctx.bullet->getTypeName() != "tacz:bullet"
            || ctx.bullet->getDimensionId() != ctx.victim->getDimensionId()
            || !hitHasRoomProvenance(shot, aggressor, defender, tick)))) {
        ctx.cancel = true;
        return;
    }
    if (!managed) return;

    using enum combat::DirectHitDecision;
    auto const decision = combat::classifyVerifiedDirectHit(policy, ctx.baseAmount, ctx.isHeadShot ? ctx.headshotMultiplier : 1.f);
    ctx.cancel = decision == Cancel;
    ctx.suppressDirectDamage = decision == SuppressDamage;
    // TaCZ can ignite even with zero direct damage. Preserve any pre-existing fire.
    bool const preventIgnition = ctx.suppressDirectDamage && !victim->isOnFire();
    if (decision != RecordHit && !preventIgnition) return;
    GunContact contact{contactIdentity(*victim, *defender.member, *attacker, *ctx.bullet, tick), {}, preventIgnition};
    if (decision == RecordHit) contact.hit = GunHit{ctx.gunId, ctx.gunDisplayId, ctx.isHeadShot};
    gunContacts.insert_or_assign(victim->getOrCreateUniqueID().rawID, std::move(contact));
}

void onGunHurtPost(Actor& target, Actor* attacker, Actor* bullet) {
    auto* victim = asPlayer(&target);
    if (!victim || !attacker || gunContacts.empty()) return;
    auto const it = gunContacts.find(victim->getOrCreateUniqueID().rawID);
    if (it == gunContacts.end()) return;
    auto const identity = it->second.identity;
    auto& rooms = RoomManager::getInstance();
    // TaCZ removes explosive bullets before Post, after the splash damage loop.
    if (!identity.matchesPost(rooms.currentTick(), attacker->getOrCreateUniqueID().rawID, victim->getRuntimeID().rawID,
                              bullet != nullptr, bullet ? bullet->getOrCreateUniqueID().rawID : 0,
                              bullet ? bullet->getRuntimeID().rawID : 0)) return;
    bool const preventIgnition = it->second.preventIgnition;
    gunContacts.erase(it);
    if (!preventIgnition || !victim->isOnFire()) return;
    auto const defender = findParticipant(rooms, victim);
    if (defender.canFight() && defender.member->membershipGeneration == identity.membership
        && defender.member->spawnedAtTick == identity.spawned) victim->stopFire();
}

void onGunShoot(TaczGateway::GunShootContext& ctx) {
    if (ctx.cancel || !ctx.shooter) return;
    auto& rooms = RoomManager::getInstance();
    auto* player = asPlayer(ctx.shooter);
    auto const shooter = findParticipant(rooms, player);
    if (player && ArenaProtector::getInstance().playerState(*player).isInspecting) {
        ctx.cancel = true;
        return;
    }
    // AttachmentLock also protects live issued guns from refit: it only serves as
    // the preview no-fire guard outside a valid combat session.
    if (denyProtectedActor(ctx.shooter, shooter) || (shooter.room && !shooter.canFight())
        || (ctx.gunStack && !shooter.canFight() && TaczGateway::hasAttachmentLock(*ctx.gunStack))) {
        ctx.cancel = true;
        return;
    }
}

void onAmmoHitBlock(TaczGateway::AmmoHitBlockContext const& ctx) {
    if (!ctx.region || !ctx.bullet || ctx.bullet->getTypeName() != "tacz:bullet") return;
    auto& rooms = RoomManager::getInstance();
    auto const tick = rooms.currentTick();
    prepareObservations(tick);
    auto const* stamp = findShot(*ctx.bullet);
    // Owner ID survives a disconnect and is observational; don't create a new ID on the actor.
    auto const shooter = ctx.bullet->getOwnerId();
    auto const participant = findParticipant(rooms, asPlayer(findActor(ctx.region->getLevel(), shooter)));
    auto& pending = ammoBlockHits.try_emplace({ctx.region, ctx.x, ctx.y, ctx.z}, AmmoBlockHits{tick, {}}).first->second;
    pending.hits.push_back({shooter, stamp ? stamp->roomId : (participant.room ? participant.room->config().id : std::string{})});
}

GunHit const* findGunHit(Player const& victim, RoomPlayer const& member, DamageActors const& actors, std::uint64_t tick) {
    if (!actors.projectile || !actors.attacker) return nullptr;
    auto const it = gunContacts.find(victim.getOrCreateUniqueID().rawID);
    if (it == gunContacts.end() || !it->second.hit) return nullptr;
    return it->second.identity == contactIdentity(victim, member, *actors.attacker, *actors.projectile, tick)
        ? &*it->second.hit : nullptr;
}

std::string weaponName(GunHit const* hit, ShotStamp const* shot, Player const& attacker, bool explosion = false) {
    if (shot && !shot->weaponName.empty()) return shot->weaponName;
    if (hit) {
        if (auto name = TaczGateway::resolveGunDisplayName(hit->gunId); !name.empty()) return name;
        if (!hit->gunId.empty()) return hit->gunId;
        if (!hit->gunDisplayId.empty()) return hit->gunDisplayId;
    }
    if (shot) {
        if (auto name = TaczGateway::resolveGunDisplayName(shot->gunId); !name.empty()) return name;
        return shot->gunId;
    }
    return explosion ? std::string{} : TaczAdapter::resolveWeaponDisplayName(attacker);
}

void markActivity(Player const& player) {
    auto&      rooms = RoomManager::getInstance();
    auto const uuid  = player.getUuid().asString();
    if (auto* room = rooms.findPlayerRoom(uuid)) {
        room->markPlayerActive(uuid, rooms.currentTick());
    }
}

float currentHealth(Player const& player) {
    auto const ref = player.getAttribute(SharedAttributes::HEALTH());
    if (AttributeInstance const* health = ref.mPtr) {
        return static_cast<float>(health->mCurrentValue);
    }
    return static_cast<float>(player.getHealth());
}

enum class HurtDecision { Allow, Reject, SuppressExplosionMotion };

// The health buff carries a clone of the native source, not the same C++ object.
// Entity and child identities must both match when present (including TaCZ projectiles).
bool sameDamageSource(ActorDamageSource const& lhs, ActorDamageSource const& rhs) {
    if (&lhs == &rhs) return true;
    if (lhs.mCause != rhs.mCause || lhs.isEntitySource() != rhs.isEntitySource()
        || lhs.isChildEntitySource() != rhs.isChildEntitySource() || lhs.isBlockSource() != rhs.isBlockSource())
        return false;
    if ((lhs.isEntitySource() || lhs.isChildEntitySource()) && lhs.getEntityUniqueID() != rhs.getEntityUniqueID())
        return false;
    if (lhs.isChildEntitySource() && lhs.getDamagingEntityUniqueID() != rhs.getDamagingEntityUniqueID()) return false;
    if (lhs.isBlockSource()) {
        auto const* a = dynamic_cast<ActorDamageByBlockSource const*>(&lhs);
        auto const* b = dynamic_cast<ActorDamageByBlockSource const*>(&rhs);
        if (!a || !b || a->mBlock != b->mBlock) return false;
        auto const& x = a->mBlockPos;
        auto const& y = b->mBlockPos;
        return x->x == y->x && x->y == y->y && x->z == y->z;
    }
    return true;
}

struct CombatLife {
    ActorUniqueID id;
    std::uint64_t runtime;
    Room* room;
    std::uint64_t epoch;
    std::uint64_t membership;
    std::uint64_t spawned;

    CombatLife(Player const& player, Participant const& participant)
    : id(player.getOrCreateUniqueID()), runtime(player.getRuntimeID().rawID), room(participant.room),
      epoch(room->combatEpoch()), membership(participant.member->membershipGeneration), spawned(participant.member->spawnedAtTick) {}

    bool matches(Player const& player, Participant const& participant, DamageCredit credit = DamageCredit::Live) const {
        return player.getOrCreateUniqueID() == id && player.getRuntimeID().rawID == runtime && participant.member
            && (credit == DamageCredit::VerifiedThrow || (credit == DamageCredit::SameExplosion
                ? !participant.member->alive && !participant.member->nativeRespawn.pending : participant.canFight()))
            && participant.room == room && participant.room->combatEpoch() == epoch
            && participant.member->membershipGeneration == membership && participant.member->spawnedAtTick == spawned;
    }
};

struct ApprovedHurt {
    Player& victim;
    ActorDamageSource const& source;
    CombatLife const& life;
    std::uint64_t tick;
    // Set only after the already-committed HP candidate has been restored.
    float before;
    bool restoring = false;
    std::optional<float> lethalHealth;
};

struct NativeHurtScope {
    static thread_local ApprovedHurt* approved;
    ApprovedHurt* previous = approved;
    explicit NativeHurtScope(ApprovedHurt* current = nullptr) { approved = current; }
    ~NativeHurtScope() { approved = previous; }
};
thread_local ApprovedHurt* NativeHurtScope::approved = nullptr;

HurtDecision interceptHurt(Actor& actor, ActorDamageSource const& source, DamageActors const& actors, float damage,
                           DamageCredit credit = DamageCredit::Live) {
    auto& rooms = RoomManager::getInstance();
    auto const tick = rooms.currentTick();
    auto* victim = asPlayer(&actor);
    auto const defender = findParticipant(rooms, victim);
    auto const aggressor = findParticipant(rooms, actors.attacker);
    auto const* projectile = actors.projectile;
    bool const isGun = projectile && projectile->getTypeName() == "tacz:bullet";
    auto const* shot = isGun ? findShot(*projectile) : nullptr;
    // TaCZ falls back to a source without a child/owner when the shooter no
    // longer exists. Entity explosions still must not cross into room combat.
    bool const entityDamage = actors.isEntity || source.mCause == DamageCause::EntityExplosion;
    if (credit == DamageCredit::VerifiedThrow && (!victim || !defender.room || defender.room != aggressor.room || !aggressor.member))
        credit = DamageCredit::Live;
    if (targetPolicy(actor, actors.attacker, defender, aggressor, entityDamage, tick, credit) != TargetPolicy::Allow
        || (isGun && (shot || defender.room || aggressor.room)
            && (projectile->getDimensionId() != actor.getDimensionId() || !hitHasRoomProvenance(shot, aggressor, defender, tick, credit)))
        || (credit != DamageCredit::VerifiedThrow && !isGun && actors.isChild && defender.room
            && defender.room->config().mode == GameModeType::SearchAndDestroy)) {
        return HurtDecision::SuppressExplosionMotion;
    }
    if (!defender.room) return HurtDecision::Allow;
    if (!std::isfinite(damage) || damage <= 0.0f) return HurtDecision::Reject;

    bool const attackedOther = actors.attacker && actors.attacker != victim;
    if (attackedOther && credit == DamageCredit::Live) {
        aggressor.room->markPlayerActive(aggressor.uuid, tick);
        // An explosion or projectile left by a previous life must not unshield a fresh spawn.
        // TaCZ gunfire already removes protection when the projectile is created.
        if (!actors.isChild && !isGun && source.mCause != DamageCause::EntityExplosion)
            aggressor.room->clearSpawnProtection(aggressor.uuid);
    }

    auto const health = currentHealth(*victim);
    return std::isfinite(health) && health > 0.0f ? HurtDecision::Allow : HurtDecision::Reject;
}

LL_TYPE_INSTANCE_HOOK(
    ArenaExplosionMotionHook,
    ll::memory::HookPriority::Normal,
    Actor,
    &Actor::$lerpMotion,
    void,
    Vec3 const& delta
) {
    if (!explosionMotion.empty() && isPlayer()) {
        auto const it = explosionMotion.find(getOrCreateUniqueID().rawID);
        if (it != explosionMotion.end()) {
            bool const suppress = it->second == RoomManager::getInstance().currentTick();
            explosionMotion.erase(it);
            if (suppress) return;
        }
    }
    origin(delta);
}

// Only touch payload copies constructed on the simulation thread. Keep true
// zero and native death intact, even while a room is waiting for respawn.
thread_local bool simulationThread = false;
LL_TYPE_INSTANCE_HOOK(
    ArenaHealthPayloadHook, ll::memory::HookPriority::Normal, UpdateAttributesPacketPayload,
    &UpdateAttributesPacketPayload::$ctor, void*, ActorRuntimeID const& id, BaseAttributeMap const& map,
    std::vector<AttributeInstanceHandle> const& dirty, PlayerInputTick tick
) {
    auto* result = origin(id, map, dirty, tick);
    if (!simulationThread || !result) return result;
    for (auto& data : mAttributeData.get()) {
        float const hp = data.mCurrentValue;
        if (!(hp > 0.f && hp < 1.f) || data.mName.get().getString() != "minecraft:health") continue;
        auto level = ll::service::getLevel();
        auto* player = level ? asPlayer(level->getRuntimeEntity(id, false)) : nullptr;
        if (!player || player->getAttributes().get() != &map) break;
        auto const participant = findParticipant(RoomManager::getInstance(), player);
        if (participant.canFight() && !participant.member->isBot && !participant.member->nativeRespawn.pending
            && currentHealth(*player) == hp && data.mMaxValue >= 1.f)
            data.mCurrentValue = displayedCombatHealth(hp);
        break;
    }
    return result;
}

ActorHurtResult blockedHit() { return {ActorHurtResult::Type::NotHurt, std::nullopt, false}; }

LL_TYPE_INSTANCE_HOOK(
    ArenaHealthChangeHook, ll::memory::HookPriority::High, HealthAttributeDelegate, &HealthAttributeDelegate::$change,
    std::optional<float>, float oldValue, float newValue, AttributeBuff const& buff
) {
    auto* approved = NativeHurtScope::approved;
    auto const type = buff.mType;
    auto const* source = buff.mSource.get();
    if (!approved || approved->restoring || mMob != &approved->victim || !source
        || (type != AttributeBuffType::Harm && type != AttributeBuffType::Unknown)
        || !(buff.mAmount < 0.0f) || !std::isfinite(oldValue) || oldValue <= 0.0f
        || !std::isfinite(newValue) || newValue > 0.0f
        || !sameDamageSource(approved->source, *source)) return origin(oldValue, newValue, buff);

    auto& victim = approved->victim;
    auto& rooms = RoomManager::getInstance();
    if (rooms.currentTick() != approved->tick || !approved->life.matches(victim, findParticipant(rooms, &victim))
        || currentHealth(victim) != newValue) return origin(oldValue, newValue, buff);

    // BDS commits the candidate before entering this delegate; its origin
    // initiates vanilla death synchronously. Restore exact positive HP first,
    // then return it instead of invoking the native lethal side effects.
    auto* attributes = const_cast<BaseAttributeMap*>(victim.getAttributes().get());
    approved->restoring = true;
    NativeHurtScope const mask;
    bool const restored = attributes && attributes->setCurrentValue(SharedAttributes::HEALTH(), oldValue)
        && currentHealth(victim) == oldValue;
    approved->restoring = false;
    if (!restored) {
        logger().error("Room damage endpoint could not restore health before native death");
        return origin(oldValue, newValue, buff);
    }
    if (!approved->lethalHealth) approved->lethalHealth = oldValue;
    return oldValue;
}

// Some native paths skip the health delegate. Only take over a synchronous,
// authorized lethal hit on the exact same combat life, before vanilla die runs.
LL_TYPE_INSTANCE_HOOK(
    ArenaLethalHook, ll::memory::HookPriority::Highest, ServerPlayer, &ServerPlayer::$die,
    void, ActorDamageSource const& source
) {
    auto* hit = NativeHurtScope::approved;
    if (hit && !hit->restoring && &hit->victim == this && sameDamageSource(hit->source, source)
        && std::isfinite(hit->before) && hit->before > 0 && currentHealth(*this) <= 0) {
        auto& rooms = RoomManager::getInstance();
        if (rooms.currentTick() == hit->tick && hit->life.matches(*this, findParticipant(rooms, this))) {
            NativeHurtScope const mask;
            auto* attributes = const_cast<BaseAttributeMap*>(getAttributes().get());
            if (attributes && attributes->setCurrentValue(SharedAttributes::HEALTH(), hit->before)
                && currentHealth(*this) == hit->before) {
                hit->lethalHealth = hit->before;
                return;
            }
        }
    }
    origin(source);
}

// The player implementation catches native damage even when a server call site
// does not traverse the exported Actor::hurt wrapper. The wrapper is retained
// for room players' TaCZ projectile hits on non-player entities.
LL_TYPE_INSTANCE_HOOK(
    ArenaPlayerHurtHook,
    ll::memory::HookPriority::Normal,
    Player,
    &Player::$_hurt,
    ActorHurtResult,
    ActorDamageSource const& source,
    float damage,
    HurtParameters const& params
) {
    NativeHurtScope const mask;
    auto const actors = resolveDamageActors(getLevel(), source);
    // Each TaCZ splash hurt precedes its own optional lerpMotion. An earlier
    // explosion without knockback cannot suppress a later allowed impulse.
    bool const explosion = source.mCause == DamageCause::EntityExplosion;
    if (explosion && !explosionMotion.empty()) explosionMotion.erase(getOrCreateUniqueID().rawID);
    // BT only exposes the item during this matching synchronous hurt callback.
    auto const thrown = throws::damageItem(*this, actors.attacker);
    auto const credit = damageCredit(source, actors, !thrown.empty());
    auto const result = interceptHurt(*this, source, actors, damage, credit);
    if (result == HurtDecision::Allow) {
        auto& rooms = RoomManager::getInstance();
        auto const defender = findParticipant(rooms, this);
        if (!defender.canFight()) return origin(source, damage, params);

        auto const tick = rooms.currentTick();
        auto const before = currentHealth(*this);
        CombatLife const victimLife(*this, defender);
        auto const aggressor = findParticipant(rooms, actors.attacker);
        std::optional<CombatLife> attackerLife;
        if (actors.attacker && actors.attacker != this && aggressor.room == defender.room && aggressor.member
            && (aggressor.canFight() || credit != DamageCredit::Live))
            attackerLife.emplace(*actors.attacker, aggressor);
        // Do not retain pointers into the observation maps across native hurt.
        std::optional<GunHit> hit;
        std::optional<ShotStamp> shot;
        if (thrown.empty() && !explosion) {
            if (auto const* recorded = findGunHit(*this, *defender.member, actors, tick)) hit = *recorded;
        }
        if (actors.projectile && actors.projectile->getTypeName() == "tacz:bullet") {
            if (auto const* recorded = findShot(*actors.projectile)) shot = *recorded;
        }

        auto const selfBlast = explosion && actors.attacker == this && shot && credit == DamageCredit::Live
            ? explosionIdentity(source, actors, &*shot, defender, tick) : std::nullopt;
        ApprovedHurt approved{*this, source, victimLife, tick, before};
        auto const native = [&] {
            NativeHurtScope const nativeScope(&approved);
            return origin(source, damage, params);
        }();
        auto const current = findParticipant(rooms, this);
        if (rooms.currentTick() != tick || !victimLife.matches(*this, current)) return native;
        auto* killer = attackerLife ? asPlayer(findActor(getLevel(), attackerLife->id)) : nullptr;
        auto const attacker = findParticipant(rooms, killer);
        if (killer && !attackerLife->matches(*killer, attacker, credit)) killer = nullptr;
        if (killer && credit == DamageCredit::SameExplosion
            && (!shot || static_cast<int>(killer->getDimensionId()) != shot->dimension
                || killer->getDimensionId() != getDimensionId() || !matchesLaunch(*shot, attacker, tick)))
            killer = nullptr;

        if (approved.lethalHealth) {
            auto const health = *approved.lethalHealth;
            auto const* exactShot = shot && killer && hitHasRoomProvenance(&*shot, attacker, current, tick, credit) ? &*shot : nullptr;
            auto name = !thrown.empty() ? thrown : killer ? weaponName(hit ? &*hit : nullptr, exactShot, *killer, explosion) : std::string{};
            if (!thrown.empty()) for (auto const& item : throwable_defaults::items)
                if (item.itemId == thrown) name = item.displayName;
            auto const reward = killer && exactShot ? exactShot->ammoReward : TaczAdapter::AmmoReward{};
            bool const headshot = killer && !explosion && hit && hit->isHeadShot;
            auto const weaponId = combat::ownedKillGunId(hit ? std::string_view(hit->gunId) : std::string_view{},
                exactShot ? std::string_view(exactShot->gunId) : std::string_view{});
            current.room->recordDamage(current.uuid, killer ? attacker.uuid : std::string{}, health, tick, nullptr, false, credit);
            gunContacts.erase(victimLife.id.rawID);
            current.room->handlePlayerLethalHit(getLevel(), *this, killer, headshot, name, tick, &reward,
                                               !thrown.empty() ? std::string_view(thrown) : killer ? weaponId : std::string_view{}, health, credit);
            // Arm after Room confirms this life ended, never during a nested
            // death callback or when the mode just closed its combat epoch.
            if (selfBlast && rooms.currentTick() == tick && static_cast<int>(getDimensionId()) == selfBlast->dimension
                && victimLife.matches(*this, findParticipant(rooms, this), DamageCredit::SameExplosion))
                splash.afterSelfKill(*selfBlast);
            if (explosion) explosionMotion.insert_or_assign(victimLife.id.rawID, tick);
            return blockedHit();
        }

        auto const after = currentHealth(*this);
        if (after > 0.f && after <= 1.f && before > 1.f && !current.member->isBot) {
            logger().debug("Low health tick={} member={} hp={} -> {}", tick, current.member->membershipGeneration, before, after);
            auto const hp = getAttribute(SharedAttributes::HEALTH());
            if (auto* map = const_cast<BaseAttributeMap*>(getAttributes().get()); map && hp.mPtr)
                map->setDirty(*hp.mPtr);
        }
        auto const observed = before - after;
        if (native.mType != ActorHurtResult::Type::DamageProcessed || !std::isfinite(observed) || observed <= 0.0f)
            return native;
        if (killer && killer != this && current.member->isBot)
            BotManager::getInstance().notifyBotDamaged(*this, killer);
        current.room->recordDamage(current.uuid, killer ? attacker.uuid : std::string{}, observed, tick,
                                   killer, hit && hit->isHeadShot, credit);
        if (killer && credit != DamageCredit::SameExplosion)
            NameTagManager::getInstance().onEffectiveDamage(*killer, *this, tick);
        return native;
    }
    if (result == HurtDecision::SuppressExplosionMotion && explosion) {
        explosionMotion.insert_or_assign(getOrCreateUniqueID().rawID, RoomManager::getInstance().currentTick());
    }
    return blockedHit();
}

LL_TYPE_INSTANCE_HOOK(
    ArenaActorHurtHook,
    ll::memory::HookPriority::Normal,
    Actor,
    &Actor::hurt,
    ActorHurtResult,
    ActorDamageSource const& source,
    float damage,
    HurtParameters const& params
) {
    NativeHurtScope const mask;
    if (!isPlayer()) {
        auto const actors = resolveDamageActors(getLevel(), source);
        if (interceptHurt(*this, source, actors, damage) != HurtDecision::Allow) return blockedHit();
    }
    return origin(source, damage, params);
}

void onNativeDeath(ll::event::PlayerDieEvent& event) {
    auto& player = event.self();
    auto& rooms = RoomManager::getInstance();
    auto const defender = findParticipant(rooms, &player);
    if (!defender.room || !ArenaProtector::getInstance().shouldBlockDrop(player)) return;

    // A bypass of the lethal hurt hook can still reach Player::die. Attribute
    // only an exact matching approved gun hit, and never count the same life twice.
    auto const tick = rooms.currentTick();
    auto* member = defender.room->findPlayer(defender.uuid);
    if (member && !member->isBot && defender.room->state() == RoomState::InGame) {
        if (member->nativeRespawn.pending) return;
        member->nativeRespawn.begin(tick);
        logger().warn("房间 {} 成员 {} 进入原生死亡流程 tick={}", defender.room->config().id, member->membershipGeneration, tick);
    }
    auto const actors = resolveDamageActors(player.getLevel(), event.source());
    auto const thrown = throws::damageItem(player, actors.attacker);
    if (defender.canFight() && !thrown.empty() && actors.attacker &&
        findParticipant(rooms, actors.attacker).room == defender.room) {
        auto name = thrown;
        for (auto const& item : throwable_defaults::items)
            if (item.itemId == thrown) name = item.displayName;
        defender.room->handlePlayerLethalHit(player.getLevel(), player, actors.attacker, false, name, tick,
                                             nullptr, thrown, 0.f, DamageCredit::VerifiedThrow);
    } else if (defender.canFight() && actors.attacker && actors.projectile
        && actors.projectile->getTypeName() == "tacz:bullet" && actors.projectile->getDimensionId() == player.getDimensionId()) {
        bool const explosion = event.source().mCause == DamageCause::EntityExplosion;
        auto const* hit = explosion ? nullptr : findGunHit(player, *defender.member, actors, tick);
        auto const* shot = findShot(*actors.projectile);
        auto const aggressor = findParticipant(rooms, actors.attacker);
        auto const credit = damageCredit(event.source(), actors, false);
        if ((explosion || hit) && hitHasRoomProvenance(shot, aggressor, defender, tick, credit)
            && targetPolicy(player, actors.attacker, defender, aggressor, true, tick, credit) == TargetPolicy::Allow) {
            auto name = weaponName(hit, shot, *actors.attacker, explosion);
            auto const reward = shot->ammoReward;
            auto const gunId = combat::ownedKillGunId(hit ? std::string_view(hit->gunId) : std::string_view{}, shot->gunId);
            bool const headshot = hit && hit->isHeadShot;
            gunContacts.erase(player.getOrCreateUniqueID().rawID);
            defender.room->handlePlayerLethalHit(player.getLevel(), player, actors.attacker, headshot, name,
                                                 tick, &reward, gunId, 0.f, credit);
        }
    }

    // The exact hit above consumes alive. Unknown sources get no killer credit.
    gunContacts.erase(player.getOrCreateUniqueID().rawID);
    if (member && member->nativeRespawn.pending && defender.canFight()) {
        defender.room->handlePlayerLethalHit(player.getLevel(), player, nullptr, false, {}, tick);
    }
    // The event is non-cancellable. Never leave room gear to be dropped by the
    // remaining vanilla death path.
    PlayerStateReconciler::clearPlayerInventoryAndEffects(player);
}

} // namespace

struct CombatEngine::Impl {
    std::vector<ll::event::ListenerPtr> listeners;
    bool playerHurtHookInstalled = false;
    bool actorHurtHookInstalled  = false;
    bool projectileHookInstalled = false;
    bool explosionMotionHookInstalled = false;
    bool lethalHookInstalled = false;
    bool payloadHookInstalled = false;
    bool healthChangeHookInstalled = false;
    bool gatewayCleanupPending = false;
    bool enabled = false;
};

CombatEngine& CombatEngine::getInstance() {
    static CombatEngine instance;
    return instance;
}

CombatEngine::CombatEngine() : mImpl(std::make_unique<Impl>()) {}

CombatEngine::~CombatEngine() { disable(); }

void CombatEngine::enable() {
    if (mImpl->enabled) return;

    auto& bus = ll::event::EventBus::getInstance();
    mImpl->listeners.reserve(9);
    try {
        auto install = []<class Hook>(bool& installed, char const* name) {
            if (installed) return;
            int const result = Hook::hook();
            if (result != 0) throw std::runtime_error(std::string("Unable to hook ") + name + " (" + std::to_string(result) + ")");
            installed = true;
        };
        install.operator()<ArenaPlayerHurtHook>(mImpl->playerHurtHookInstalled, "Player::_hurt");
        install.operator()<ArenaActorHurtHook>(mImpl->actorHurtHookInstalled, "Actor::hurt");
        install.operator()<TaczProjectileSpawnHook>(mImpl->projectileHookInstalled, "CommandUtils::spawnEntityAt");
        install.operator()<ArenaExplosionMotionHook>(mImpl->explosionMotionHookInstalled, "Actor::$lerpMotion");
        install.operator()<ArenaHealthPayloadHook>(mImpl->payloadHookInstalled, "UpdateAttributesPacketPayload::$ctor");
        install.operator()<ArenaHealthChangeHook>(mImpl->healthChangeHookInstalled, "HealthAttributeDelegate::$change");
        install.operator()<ArenaLethalHook>(mImpl->lethalHookInstalled, "ServerPlayer::$die");
        auto activity = [](auto& event) { markActivity(event.self()); };
        auto listen   = [&]<class Event>(auto&& callback) {
            auto listener = bus.emplaceListener<Event>(std::forward<decltype(callback)>(callback));
            if (!listener) throw std::runtime_error("Unable to register a combat event listener");
            mImpl->listeners.push_back(std::move(listener));
        };
        listen.operator()<ll::event::PlayerDieEvent>(onNativeDeath);
        listen.operator()<ll::event::PlayerRespawnEvent>([](ll::event::PlayerRespawnEvent& event) {
            auto& rooms = RoomManager::getInstance();
            auto const participant = findParticipant(rooms, &event.self());
            if (!participant.room || participant.room->state() != RoomState::InGame) return;
            if (auto* member = participant.room->findPlayer(participant.uuid)) {
                member->nativeRespawn.observed(rooms.currentTick());
            }
        });
        listen.operator()<ll::event::PlayerAttackEvent>(activity);
        listen.operator()<ll::event::PlayerInteractBlockEvent>(activity);
        listen.operator()<ll::event::PlayerJumpEvent>(activity);
        listen.operator()<ll::event::PlayerSneakingEvent>(activity);
        listen.operator()<ll::event::PlayerSprintingEvent>(activity);
        listen.operator()<ll::event::PlayerSwingEvent>(activity);
        listen.operator()<ll::event::PlayerUseItemEvent>(activity);
        mImpl->gatewayCleanupPending = true; // Also retry teardown after a partial registration failure.
        if (!TaczGateway::registerEventHandlers({
                .onGunHurtPre = onGunHurtPre,
                .onGunHurtPost = onGunHurtPost,
                .onGunShoot = onGunShoot,
                .shouldBlockRound = [](Actor& actor) {
                    auto* player = asPlayer(&actor);
                    return player && player->isSimulatedPlayer() && BotManager::getInstance().shouldBlockRound(*player);
                },
                .shouldBlockReload = [](Actor const& actor) {
                    return actor.isPlayer() && ArenaProtector::getInstance().playerState(static_cast<Player const&>(actor)).isInspecting;
                },
                .onAmmoHitBlock = onAmmoHitBlock,
            })) throw std::runtime_error("Unable to register TaCZ combat event handlers");
        mImpl->enabled = true;
    } catch (...) {
        disable();
        throw;
    }
}

void CombatEngine::disable() {
    mImpl->enabled = false;
    if (mImpl->gatewayCleanupPending) {
        mImpl->gatewayCleanupPending = !TaczGateway::unregisterEventHandlers();
        if (mImpl->gatewayCleanupPending) logger().error("TaCZ combat listener cleanup incomplete; delivery is disabled");
    }
    if (!mImpl->listeners.empty()) {
        auto& bus = ll::event::EventBus::getInstance();
        for (auto const& listener : mImpl->listeners) {
            if (listener) bus.removeListener(listener);
        }
        mImpl->listeners.clear();
    }
    auto uninstall = []<class Hook>(bool& installed, char const* name) {
        if (!installed) return;
        if (Hook::unhook()) installed = false;
        else logger().error("Unable to remove combat hook {}", name);
    };
    uninstall.operator()<ArenaLethalHook>(mImpl->lethalHookInstalled, "ServerPlayer::$die");
    uninstall.operator()<ArenaHealthPayloadHook>(mImpl->payloadHookInstalled, "UpdateAttributesPacketPayload::$ctor");
    simulationThread = false;
    uninstall.operator()<ArenaHealthChangeHook>(mImpl->healthChangeHookInstalled, "HealthAttributeDelegate::$change");
    uninstall.operator()<ArenaExplosionMotionHook>(mImpl->explosionMotionHookInstalled, "Actor::$lerpMotion");
    uninstall.operator()<TaczProjectileSpawnHook>(mImpl->projectileHookInstalled, "CommandUtils::spawnEntityAt");
    uninstall.operator()<ArenaActorHurtHook>(mImpl->actorHurtHookInstalled, "Actor::hurt");
    uninstall.operator()<ArenaPlayerHurtHook>(mImpl->playerHurtHookInstalled, "Player::$_hurt");
    shots.clear();
    shotOrder.clear();
    gunContacts.clear();
    ammoBlockHits.clear();
    observedTick.reset();
    explosionMotion.clear();
    splash.clear();
}

void CombatEngine::onServerTickEnd(std::uint64_t tick) {
    simulationThread = true;
    splash.clear();
    std::erase_if(explosionMotion, [tick](auto const& entry) { return entry.second <= tick; });
    if (observedTick && *observedTick <= tick) {
        gunContacts.clear();
        ammoBlockHits.clear();
        observedTick.reset();
    }
}

bool CombatEngine::consumeAmmoBlockHit(BlockSource const& region, BlockPos const& pos) {
    if (ammoBlockHits.empty()) return false;
    auto const it = ammoBlockHits.find({&region, pos.x, pos.y, pos.z});
    if (it == ammoBlockHits.end() || it->second.tick != RoomManager::getInstance().currentTick()) return false;
    it->second.hits.pop_back();
    if (it->second.hits.empty()) ammoBlockHits.erase(it);
    return true;
}

void CombatEngine::clearExplosionMotionSuppression(std::uint64_t tick) {
    // ArenaProtector calls this at the end of the TaCZ explosion component.
    splash.clear();
    std::erase_if(explosionMotion, [tick](auto const& entry) { return entry.second == tick; });
}

} // namespace gamemod_tacz
