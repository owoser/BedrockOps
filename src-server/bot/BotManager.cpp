#include "bot/BotManager.h"
#include "integration/ThrowBridge.h"
#include "bot/BotTelemetry.h"
#include "bot/navigation/BotNavigation.h"
#include "bot/notice/BotNotices.h"
#include "core/Config.h"
#include "core/Logger.h"
#include <nlohmann/json.hpp>

#include "armory/TeamUniformEquipment.h"
#include "armory/TaczNbtCodec.h"
#include "integration/TaczGateway.h"
#include "ll/api/service/Bedrock.h"
#include "ll/api/memory/Hook.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/server/SimulatedPlayer.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/ShapeType.h"
#include "mc/world/phys/HitResult.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <gsl/util>
#include <numbers>
#include <utility>

namespace gamemod_tacz {
namespace {

bool aimHookInstalled = false;
LL_TYPE_INSTANCE_HOOK(
    BotAimAfterSimulation, ll::memory::HookPriority::Normal, Level, &Level::$tick, void
) {
    origin();
    BotManager::getInstance().finishAimSync(*this);
}

constexpr std::size_t kMaxBotsPerRoom = 32;
constexpr std::size_t kMaxBots = BotSettings::kMaxGlobalLimit;
constexpr std::size_t kMaxHumanTargetsPerRoom = 64;
constexpr int kMaxUpdatesPerTick = 32;
constexpr int kMaxRaysPerTick = 16;
constexpr std::size_t kRankedTargets = 4;
constexpr std::uint64_t kSenseInterval = 5;
constexpr std::uint64_t kMoveInterval = 5;
constexpr std::uint64_t kReloadRetry = 12;
constexpr std::uint64_t kAlertDurationMs = 3000;
constexpr std::uint64_t kMaxAimStepTicks = 10;
constexpr float kAimMoveEpsilonDeg = 0.01f;

std::uint64_t msToTicks(int ms) { return (static_cast<std::uint64_t>(ms) + 49) / 50; }
Vec3 positionOf(Location const& loc) { return {loc.x, loc.y, loc.z}; }

bot_aim::Tuning aimTuningFor(BotDifficulty difficulty) {
    switch (difficulty) {
    case BotDifficulty::Easy: return bot_aim::kEasyTuning;
    case BotDifficulty::Hard: return bot_aim::kHardTuning;
    default: return bot_aim::kNormalTuning;
    }
}

bot_aim::Vector aimVector(Vec3 const& value) { return {value.x, value.y, value.z}; }

bot_aim::Angles actorAim(Player const& actor) {
    auto const& rotation = actor.getRotation();
    return {rotation.x, rotation.y};
}

bot_aim::Angles anglesTo(Vec3 const& origin, Vec3 const& point) {
    return bot_aim::anglesTo(aimVector(origin), aimVector(point));
}

bool finite(Location const& loc) {
    return std::isfinite(loc.x) && std::isfinite(loc.y) && std::isfinite(loc.z)
        && std::isfinite(loc.yaw) && std::isfinite(loc.pitch);
}

bool playable(TeamId team) { return team == TeamId::Red || team == TeamId::Blue || team == TeamId::None; }

bool opposing(TeamId bot, TeamId other) {
    return bot == TeamId::None ? other == TeamId::None
                              : (other == TeamId::Red || other == TeamId::Blue) && bot != other;
}

bool valid(BotTuning const& t) {
    return t.reactionMinMs >= 0 && t.reactionMaxMs >= t.reactionMinMs && t.reactionMaxMs <= 5000
        && t.spreadDeg >= 0.0f && t.spreadDeg <= 45.0f && t.shotIntervalMs >= 50 && t.shotIntervalMs <= 5000
        && t.burstShots >= 1 && t.burstShots <= 32 && t.burstPauseMs >= 0 && t.burstPauseMs <= 5000
        && t.reloadThreshold >= 0 && t.sightDistance > 0.0f && t.sightDistance <= 96.0f
        && t.patrolSpeed > 0.0f && t.patrolSpeed <= 2.0f
        && t.aimHeightFraction >= 0.1f && t.aimHeightFraction <= 0.9f;
}

Vec3 aimPoint(Player const& player, float fraction) {
    auto const& box = player.getAABB();
    return {(box.min.x + box.max.x) * 0.5f, std::lerp(box.min.y, box.max.y, fraction), (box.min.z + box.max.z) * 0.5f};
}

bool clearShot(SimulatedPlayer& sim, Vec3 const& eye, Vec3 const& point, int& rays) {
    if (rays <= 0) return false;
    --rays;
    // Fail closed on unloaded chunks instead of interpreting an incomplete ray as a clear shot.
    auto const& source = sim.getDimensionBlockSourceConst();
    AABB const sweep{
        {std::min(eye.x, point.x), std::min(eye.y, point.y), std::min(eye.z, point.z)},
        {std::max(eye.x, point.x), std::max(eye.y, point.y), std::max(eye.z, point.z)},
    };
    if (!source.hasChunksAt(sweep, true)) return false;
    auto const steps = static_cast<int>(std::ceil(std::abs(point.x - eye.x) + std::abs(point.y - eye.y)
        + std::abs(point.z - eye.z))) + 2;
    static std::function<bool(BlockSource const&, Block const&, bool)> const checkAll = [](auto&&...) { return true; };
    return source.clip(eye, point, false, ShapeType::Collision, steps, false, false, &sim, checkAll, false).mType
        == HitResultType::NoHit;
}

} // namespace

void BotManager::enableAimSync() {
    if (aimHookInstalled) return;
    static_cast<void>(&BotAimAfterSimulation::_AutoHookCount);
    aimHookInstalled = BotAimAfterSimulation::hook() >= 0;
    if (!aimHookInstalled) logger().warn("无法保持 AI 瞄准方向，未对准目标时将停止开火");
}

void BotManager::disableAimSync() {
    if (!aimHookInstalled) return;
    if (BotAimAfterSimulation::unhook()) aimHookInstalled = false;
    else logger().warn("AI 瞄准方向同步卸载失败");
}

void BotManager::finishAimSync(Level& level) const {
    for (auto const& [_, entry] : mBots) {
        auto const& bot = entry.state;
        if (!bot.focusAim || !bot.enabled || (!bot.target && !bot.alertSource)) continue;
        auto* sim = resolveBot(level, bot.key);
        if (!sim || !sim->isAlive() || !sim->isInWorld() || !sim->hasDimension() || sim->isSpectator()
            || static_cast<int>(sim->getDimensionId()) != bot.dimension) continue;
        // BDS 1.26.60 relaxes pitch after normalTick, before Level::tick returns.
        // Hold the last rate-limited step between scheduled updates. No retargeting here.
        auto const held = *bot.focusAim;
        // Native navigation also turns the body toward its waypoint. While
        // tracking, let movement continue without replacing the combat view.
        if (bot.moving && std::abs(bot_aim::wrapDegrees(actorAim(*sim).yaw - held.yaw)) > kAimMoveEpsilonDeg)
            sim->simulateSetBodyRotation(held.yaw);
        auto& pitch = sim->mBuiltInComponents->mActorRotationComponent->mRot->x;
        if (bot_aim::nativePitchDecay(held.pitch, pitch)) pitch = held.pitch;
    }
}

BotManager& BotManager::getInstance() {
    static BotManager instance;
    return instance;
}

BotManager::EntityKey BotManager::keyOf(Actor const& actor) {
    return {actor.getOrCreateUniqueID().rawID, actor.getRuntimeID().rawID};
}

Player* BotManager::resolvePlayer(Level& level, EntityKey const& key) {
    auto* actor = level.fetchEntity(ActorUniqueID{key.id}, false);
    if (!actor || !actor->isPlayer() || actor->getRuntimeID().rawID != key.runtimeId) return nullptr;
    return static_cast<Player*>(actor);
}

SimulatedPlayer* BotManager::resolveBot(Level& level, EntityKey const& key) {
    if (auto* player = resolvePlayer(level, key); player && player->isSimulatedPlayer()) {
        return SimulatedPlayer::tryGetFromEntity(player->getEntityContext(), false);
    }
    return nullptr;
}

Player* BotManager::onlineBot(Level& level, std::string const& uuid) const {
    auto const it = mBots.find(uuid);
    if (it == mBots.end()) return nullptr;
    auto* player = resolvePlayer(level, it->second.state.key);
    return player && player->isSimulatedPlayer() ? player : nullptr;
}

int BotManager::available() const {
    auto occupied = mBots.size();
    for (auto const& batch : mPending) occupied += batch.specs.size();
    auto const& cfg = ConfigManager::getInstance().get();
    // Explicit lab-only admission override. The scheduler itself and telemetry
    // retain exactly the normal adaptive policy during a capacity measurement.
    bool const trial = cfg.debug.enableTestHooks && cfg.botSettings.maxGlobal > 128;
    return bot_policy::available(cfg.botSettings, static_cast<int>(occupied), trial ? bot_policy::Load::Normal : bot_metrics::load());
}

bool BotManager::pending(std::string const& id) const {
    return std::ranges::any_of(mPending, [&](auto const& task) { return task.room == id; });
}

bool BotManager::reserve(std::string const& id, std::vector<BotSpawnSpec> specs, std::uint64_t tick) {
    if (id.empty() || specs.empty() || mDespawningAll || mSpawning || countRoomBots(id) || pending(id)
        || specs.size() > static_cast<size_t>(available())) return false;
    mPending.push_back({id, std::deque<BotSpawnSpec>(std::make_move_iterator(specs.begin()), std::make_move_iterator(specs.end())), tick});
    return true;
}

void BotManager::retire(std::string const& id) {
    auto const room = mRooms.find(id);
    if (room == mRooms.end() || room->second.bots.empty()) return;
    room->second.combatEnabled = false;
    auto const level = ll::service::getLevel();
    for (auto const& uuid : room->second.bots) {
        auto& bot = mBots.at(uuid).state;
        bot.enabled = false;
        bot.flash = {};
        clearEngagement(bot);
        if (level) if (auto* sim = resolveBot(*level, bot.key)) idle(*sim, bot);
    }
    botnav::BotNavigation::getInstance().clearRoom(id);
    mRetiring.push_back(id);
    logger().info("房间 {} 正在回收 {} 个 AI", id, room->second.bots.size());
}

void BotManager::serviceLifecycle(Level& level, std::uint64_t tick) {
    using Clock = std::chrono::steady_clock;
    // One creation and at most two retirements globally per tick. A room
    // returning its arena drains the balance synchronously before slot reuse.
    for (int i = 0; i < 2 && !mRetiring.empty(); ++i) {
        auto id = std::move(mRetiring.front());
        mRetiring.pop_front();
        auto it = mRooms.find(id);
        if (it == mRooms.end() || it->second.bots.empty()) continue;
        auto const uuid = it->second.bots.back();
        removeBot(uuid, &level, true);
        if (countRoomBots(id)) mRetiring.push_back(std::move(id));
        else mRooms.erase(id);
    }
    for (auto left = mPending.size(); left; --left) {
        auto batch = std::move(mPending.front());
        mPending.pop_front();
        if (tick < batch.notBefore) {
            mPending.push_back(std::move(batch));
            continue;
        }
        auto const id = batch.room;
        auto spec = std::move(batch.specs.front());
        batch.specs.pop_front();
        if (!batch.specs.empty()) mPending.push_back(std::move(batch));
        auto const start = Clock::now();
        auto created = spawnBotsForRoom(id, std::span<BotSpawnSpec const>{&spec, 1});
        if (created.empty()) {
            logger().warn("房间 {} AI 创建失败，取消本批剩余申请", id);
            std::erase_if(mPending, [&](auto const& task) { return task.room == id; });
        } else {
            bot_metrics::lifecycle(true, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            if (!pending(id)) logger().info("房间 {} 已创建 {} 个 AI", id, countRoomBots(id));
        }
        break;
    }
}

std::vector<BotInfo> BotManager::spawnBotsForRoom(std::string_view roomId, std::span<BotSpawnSpec const> specs) {
    std::vector<BotInfo> spawned;
    auto const level = ll::service::getLevel();
    if (mDespawningAll || mSpawning || roomId.empty() || !level || !TaczGateway::isTaczLoaded()) return spawned;
    // Copy before creating actors: synchronous join/leave events can modify membership.
    std::string const roomKey(roomId);
    auto const limit = std::min({specs.size(), kMaxBotsPerRoom - countRoomBots(roomKey), kMaxBots - mBots.size()});
    spawned.reserve(limit);
    mSpawning = true;
    auto const resetSpawning = gsl::finally([&] { mSpawning = false; });
    for (auto const& spec : specs.first(limit)) {
        auto tuning = spec.tuning.value_or(defaultBotTuning(spec.difficulty));
        if (!playable(spec.team) || !finite(spec.spawn) || !valid(tuning) || spec.gunId.empty()
            || spec.magazineRounds < 0 || spec.spareRounds < 0 || !std::isfinite(spec.effectiveRange)
            || spec.effectiveRange <= 0.0f) continue;
        auto gun = TaczGateway::buildGunStack(spec.gunId, 0, true);
        if (gun.isNull() || !TaczGateway::isGunItem(gun)) continue;
        int const capacity = TaczGateway::queryEffectiveMaxAmmo(gun);
        if (capacity <= 0) continue;
        int const rounds = spec.magazineRounds == 0 ? capacity : std::min(spec.magazineRounds, capacity);
        TaczGateway::setCurrentAmmoCount(gun, rounds);
        TaczGateway::setAttachmentLock(gun, true);
        tuning.reloadThreshold = std::min(tuning.reloadThreshold, capacity - 1);

        TaczGateway::setReserve(gun, spec.spareRounds);
        TaczNbtCodec::markMatchWeapon(gun, false);

        auto name = "BedrockOpsBot" + std::to_string(++mNameSequence);
        if (level->getPlayer(name)) continue;
        botnotice::BotCreateGuard announcement(name);
        if (!announcement.reserved()) continue;
        auto sim = SimulatedPlayer::create(
            name, positionOf(spec.spawn), DimensionType{spec.spawn.dimension}, Vec2{spec.spawn.pitch, spec.spawn.yaw}
        );
        if (!sim) continue;
        bool owned = false;
        auto const disconnectOnFailure = gsl::finally([&] { if (!owned) sim->simulateDisconnect(); });
        auto const key = keyOf(*sim);
        auto const uuid = sim->getUuid().asString();
        if (sim->getUuid() == mce::UUID{} || mBots.contains(uuid)) continue;

        sim->setPlayerGameType(GameType::Adventure);
        if (!sim->simulateSetItem(gun, true, 0)) continue;
        TaczGateway::botInitialData(*sim);
        TaczGateway::botDraw(*sim);

        BotInfo info{uuid, sim->getRealName(), spec.team, spec.difficulty, key.id};
        State state{
            .info = info,
            .key = key,
            .roomId = roomKey,
            .tuning = tuning,
            .aim = aimTuningFor(spec.difficulty),
            .dimension = spec.spawn.dimension,
            .effectiveRange = std::min(spec.effectiveRange, tuning.sightDistance),
        };
        mSchedule.add(roomKey, uuid);
        auto const rollbackSchedule = gsl::finally([&] { if (!owned) mSchedule.remove(roomKey, uuid); });
        mBots.emplace(uuid, Entry{std::move(state)});
        auto const rollbackIndex = gsl::finally([&] { if (!owned) mBots.erase(uuid); });
        auto& roster = mRooms[roomKey].bots;
        roster.push_back(uuid);
        if (!announcement.commit(uuid)) {
            roster.pop_back();
            logger().warn("AI {} 的公告归属登记失败，已撤回", name);
            continue;
        }
        owned = true;
        spawned.push_back(std::move(info));
    }
    return spawned;
}

void BotManager::removeBot(std::string const& uuid, Level* level, bool disconnect) {
    auto const it = mBots.find(uuid);
    if (it == mBots.end()) return;
    auto const key = it->second.state.key;
    botnotice::BotDisconnectGuard announcement(uuid);
    botnav::BotNavigation::getInstance().forget(uuid);
    auto const start = std::chrono::steady_clock::now();
    if (auto room = mRooms.find(it->second.state.roomId); room != mRooms.end()) {
        std::erase(room->second.bots, uuid);
    }
    mSchedule.remove(it->second.state.roomId, uuid);
    mBots.erase(it);
    // Retire bookkeeping before the synchronous player disconnect event fires.
    if (level && disconnect) {
        if (auto* sim = resolveBot(*level, key)) {
            team_uniform::clearTransientEquipment(*sim);
            sim->simulateDisconnect();
        }
    }
    bot_metrics::lifecycle(false, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

bool BotManager::despawnOneBotForRealPlayer(std::string_view roomId, TeamId preferredTeam) {
    auto const room = mRooms.find(std::string(roomId));
    if (room == mRooms.end() || room->second.bots.empty()) return false;
    auto const& bots = room->second.bots;
    auto selected = std::ranges::find_if(bots, [&](std::string const& uuid) {
        return mBots.at(uuid).state.info.team == preferredTeam;
    });
    if (selected == bots.end()) {
        // Fallback: take a bot from the larger side (humans + bots).
        int red = 0;
        int blue = 0;
        auto tally = [&](TeamId team) { red += team == TeamId::Red; blue += team == TeamId::Blue; };
        for (auto const& member : room->second.liveHumans) tally(member.team);
        for (auto const& uuid : bots) tally(mBots.at(uuid).state.info.team);
        auto const larger = red >= blue ? TeamId::Red : TeamId::Blue;
        selected = std::ranges::find_if(bots, [&](std::string const& uuid) { return mBots.at(uuid).state.info.team == larger; });
        if (selected == bots.end()) selected = bots.begin();
    }
    std::string const uuid = *selected;
    auto const level = ll::service::getLevel();
    removeBot(uuid, level ? &*level : nullptr, true);
    return true;
}

void BotManager::despawnRoomBots(std::string_view roomId) {
    std::erase_if(mPending, [&](auto const& task) { return task.room == roomId; });
    std::erase_if(mRetiring, [&](auto const& id) { return id == roomId; });
    botnav::BotNavigation::getInstance().clearRoom(roomId);
    auto const room = mRooms.find(std::string(roomId));
    if (room == mRooms.end()) return;
    auto bots = std::move(room->second.bots);
    mRooms.erase(room);
    auto const level = ll::service::getLevel();
    for (auto const& uuid : bots) removeBot(uuid, level ? &*level : nullptr, true);
}

void BotManager::despawnAllBots() {
    if (mDespawningAll) return;
    mDespawningAll = true;
    auto const done = gsl::finally([&] { mDespawningAll = false; });
    auto const level = ll::service::getLevel();
    while (!mSchedule.empty()) {
        std::string uuid = mSchedule.next();
        removeBot(uuid, level ? &*level : nullptr, true);
    }
    for (auto const& [id, _] : mRooms) botnav::BotNavigation::getInstance().clearRoom(id);
    mPending.clear();
    mRetiring.clear();
    mRooms.clear();
    mLastTick.reset();
    mPathsStarted = mPathsCompleted = mPathsFailed = 0;
    mFlashMetrics = {};
    mSchedulerAverage = 0;
}

void BotManager::onRoomRosterChanged(
    std::string_view roomId, std::size_t humanCount, std::span<BotHumanCombatant const> liveCombatants, bool combatEnabled
) {
    if (roomId.empty() || mDespawningAll) return;
    if (humanCount == 0) {
        despawnRoomBots(roomId);
        return;
    }
    auto const level = ll::service::getLevel();
    if (!level) return;
    auto& room = mRooms[std::string(roomId)];
    bool const activated = !room.combatEnabled && combatEnabled;
    room.combatEnabled = combatEnabled;
    room.liveHumans.clear();
    for (auto const& member : liveCombatants) {
        if (room.liveHumans.size() == kMaxHumanTargetsPerRoom) break;
        if (!member.player || &member.player->getLevel() != &*level || member.player->isSimulatedPlayer()
            || !playable(member.team)) continue;
        auto const key = keyOf(*member.player);
        if (std::ranges::none_of(room.liveHumans, [&](Member const& other) { return other.key == key; })) {
            room.liveHumans.push_back({key, member.team});
        }
    }
    // Invalidate cached assignments immediately on team or live status changes.
    for (auto const& uuid : room.bots) {
        auto& state = mBots.at(uuid).state;
        if (activated) state.nextSenseTick = state.nextUpdate = state.lastAimTick = 0;
        if (!combatEnabled) {
            state.flash = {};
            clearEngagement(state);
            if (auto* sim = resolveBot(*level, state.key)) idle(*sim, state);
        } else if (state.target) {
            bool const stillEnemyHuman = std::ranges::any_of(room.liveHumans, [&](Member const& member) {
                return member.key == *state.target && opposing(state.info.team, member.team);
            });
            bool const stillEnemyBot = std::ranges::any_of(room.bots, [&](std::string const& peerUuid) {
                auto const& peer = mBots.at(peerUuid).state;
                return peer.key == *state.target && peer.enabled && opposing(state.info.team, peer.info.team);
            });
            if (!stillEnemyHuman && !stillEnemyBot) {
                if (auto* sim = resolveBot(*level, state.key)) idle(*sim, state, true);
                else state.target.reset();
            }
        }
    }
}

bool BotManager::setBotCombatEnabled(std::string_view uuid, bool enabled) {
    auto const it = mBots.find(std::string(uuid));
    if (it == mBots.end()) return false;
    auto& bot = it->second.state;
    bot.enabled = enabled;
    bot.nextUpdate = bot.nextSenseTick = bot.lastAimTick = 0;
    if (!enabled) {
        bot.flash = {};
        clearEngagement(bot);
        botnav::BotNavigation::getInstance().forget(uuid);
        if (auto const level = ll::service::getLevel()) {
            if (auto* sim = resolveBot(*level, bot.key)) idle(*sim, bot);
            for (auto const& peerUuid : mRooms.at(bot.roomId).bots) {
                auto& peer = mBots.at(peerUuid).state;
                if (peer.target != bot.key) continue;
                peer.nextSenseTick = 0;
                if (auto* sim = resolveBot(*level, peer.key)) idle(*sim, peer, true);
                else peer.target.reset();
            }
        }
    }
    return true;
}

void BotManager::clearEngagement(State& bot) {
    bot.target.reset();
    bot.triggerAim.reset();
    bot.alertSource.reset();
    bot.focusAim.reset();
    bot.alertUntil = 0;
    bot.acquiredTick = bot.reactionTicks = bot.nextShotTick = 0;
    bot.shotsInBurst = 0;
}

void BotManager::stopAim(SimulatedPlayer& sim, State& bot) {
    bot.triggerAim.reset();
    if (std::exchange(bot.aiming, false)) TaczGateway::botAim(sim, false);
}

void BotManager::idle(SimulatedPlayer& sim, State& bot, bool keepRoute) {
    bot.target.reset();
    bot.alertSource.reset();
    bot.focusAim.reset();
    bot.alertUntil = 0;
    bot.shotsInBurst = 0;
    // A different actor's departure does not invalidate this bot's map goal.
    // Retire stale occupancy immediately under sustained pressure.
    if (keepRoute && ConfigManager::getInstance().get().botSettings.adaptiveLoad
        && bot_metrics::workPressure() != bot_policy::Load::Normal) keepRoute = false;
    if (!keepRoute) bot.travel = State::Travel::Dormant;
    if (!keepRoute && std::exchange(bot.moving, false)) {
        botnav::BotNavigation::getInstance().forget(bot.info.uuid);
        sim.simulateStopMoving();
    }
    stopAim(sim, bot);
}

void BotManager::updateBot(Level& level, SimulatedPlayer& sim, State& bot, RoomState const& room, std::uint64_t tick, int& rays) {
    if (!room.combatEnabled || !bot.enabled || !sim.isAlive() || !sim.isInWorld() || !sim.hasDimension()
        || sim.isSpectator() || static_cast<int>(sim.getDimensionId()) != bot.dimension) {
        bot.flash = {};
        clearEngagement(bot);
        idle(sim, bot);
        return;
    }

    bot.focusAim.reset();
    auto const elapsedTicks = bot.lastAimTick && tick > bot.lastAimTick
        ? std::min<std::uint64_t>(tick - bot.lastAimTick, kMaxAimStepTicks)
        : 1;
    bot.lastAimTick = tick;

    // Sample the observer once per scheduled update, even with no target or ray
    // budget. The smoke/scope decision below is still specific to each target.
    auto const flash = throws::visualFlash(sim);
    switch (flash.status) {
    case throws::FlashStatus::Sampled: ++mFlashMetrics.sampled; break;
    case throws::FlashStatus::NotFound: ++mFlashMetrics.notFound; break;
    case throws::FlashStatus::Unavailable: ++mFlashMetrics.unavailable; break;
    case throws::FlashStatus::Invalid: ++mFlashMetrics.invalid; break;
    }
    auto const remaining = static_cast<std::uint64_t>(flash.holdRemaining) + flash.recoverRemaining;
    auto const effects = flash.status == throws::FlashStatus::Unavailable || flash.status == throws::FlashStatus::Invalid
        ? bot.flash.onQueryFailure(tick)
        : bot.flash.sample(tick, flash.intensity, remaining, flash.revision);
    if (effects.entered) {
        FlashObservation observation{
            bot.key.id, tick, flash.revision, flash.holdRemaining, flash.recoverRemaining, flash.intensity, bot.aiming
        };
        if (effects.blind) {
            ++mFlashMetrics.strongEntries;
            mFlashMetrics.lastStrong = observation;
        } else {
            ++mFlashMetrics.weakEntries;
            mFlashMetrics.lastWeak = observation;
        }
    }
    if (effects.resetEngagement) {
        clearEngagement(bot);
        bot.nextSenseTick = 0;
        stopAim(sim, bot);
    }
    if (effects.blind) {
        bot.alertSource.reset();
        bot.alertUntil = 0;
        if (tick >= bot.nextMoveTick) advanceTravel(sim, bot, tick);
        return;
    }

    auto const eye = sim.getEyePos();
    auto const view = actorAim(sim);
    float const sightSq = bot.tuning.sightDistance * bot.tuning.sightDistance;
    auto eligible = [&](EntityKey const& key) -> Player* {
        if (key == bot.key) return nullptr;
        auto* player = resolvePlayer(level, key);
        if (!player || !player->isAlive() || !player->isInWorld() || !player->hasDimension() || player->isSpectator()
            || player->getDimensionId() != sim.getDimensionId()) return nullptr;
        auto const delta = aimPoint(*player, bot.tuning.aimHeightFraction) - eye;
        return delta.x * delta.x + delta.y * delta.y + delta.z * delta.z <= sightSq ? player : nullptr;
    };
    if (tick >= bot.nextSenseTick && rays > 0) {
        bot.nextSenseTick = tick + kSenseInterval;
        struct Candidate { float distance; Player* player; EntityKey key; };
        std::array<Candidate, kRankedTargets> ranked{};
        std::size_t used = 0;
        auto consider = [&](EntityKey const& key, TeamId team) {
            if (!opposing(bot.info.team, team)) return;
            auto* player = eligible(key);
            if (!player) return;
            auto const point = aimPoint(*player, bot.tuning.aimHeightFraction);
            auto const targetAngles = anglesTo(eye, point);
            if (!bot_aim::inViewCone(view, targetAngles, bot.aim)) return;
            float const distance = sim.distanceToSqr(*player);
            std::size_t at = 0;
            while (at < used && ranked[at].distance <= distance) ++at;
            if (at == ranked.size()) return;
            used = std::min(used + 1, ranked.size());
            for (std::size_t i = used - 1; i > at; --i) ranked[i] = ranked[i - 1];
            ranked[at] = {distance, player, key};
        };
        for (auto const& member : room.liveHumans) consider(member.key, member.team);
        for (auto const& uuid : room.bots) {
            auto const& peer = mBots.at(uuid).state;
            if (peer.enabled) consider(peer.key, peer.info.team);
        }

        std::optional<EntityKey> visible;
        for (std::size_t i = 0; i < used && rays > 0; ++i) {
            auto const& [distance, player, key] = ranked[i];
            if (!throws::visibilityObscured(sim, *player)
                && clearShot(sim, eye, aimPoint(*player, bot.tuning.aimHeightFraction), rays)) {
                visible = key;
                break;
            }
        }
        if (!visible && rays == 0 && bot.target) {
            // Budget exhaustion is not evidence that the active target disappeared.
            // Shooting still requires a fresh ray, and the scan is eligible next tick.
            visible = bot.target;
            bot.nextSenseTick = tick + 1;
        }
        if (bot.target != visible) {
            bot.triggerAim.reset();
            bot.target = visible;
            bot.acquiredTick = tick;
            bot.reactionTicks = msToTicks(std::uniform_int_distribution<int>{bot.tuning.reactionMinMs, bot.tuning.reactionMaxMs}(mRandom));
            bot.shotsInBurst = 0;
            bot.nextMoveTick = tick;
            if (visible) {
                bot.alertSource.reset();
                bot.alertUntil = 0;
            }
        }
    }

    auto* target = bot.target ? eligible(*bot.target) : nullptr;
    // A target can cross behind us between perception scans. Drop the lock
    // immediately so reacquisition must pass the view and reaction gates again.
    if (target && !bot_aim::inViewCone(view, anglesTo(eye, aimPoint(*target, bot.tuning.aimHeightFraction)), bot.aim))
        target = nullptr;
    if (!target) bot.target.reset();
    float const rangeSq = bot.effectiveRange * bot.effectiveRange;
    bool const inRange = target && sim.distanceToSqr(*target) <= rangeSq;
    // Route decisions are independent from the view direction. Seeing a player
    // at the edge of the spawn area must not cancel a route out of the base.
    if (tick >= bot.nextMoveTick) advanceTravel(sim, bot, tick);

    // A hit reports where to look, never whom to shoot. The normal FOV scan above
    // must still see the attacker and complete the existing reaction delay.
    auto clearAlert = [&] {
        bot.alertSource.reset();
        bot.alertUntil = 0;
    };
    auto* alert = [&]() -> Player* {
        if (!bot.alertSource) return nullptr;
        if (tick >= bot.alertUntil) {
            clearAlert();
            return nullptr;
        }
        auto* player = resolvePlayer(level, *bot.alertSource);
        if (!player || !player->isAlive() || !player->isInWorld() || !player->hasDimension() || player->isSpectator()
            || player->getDimensionId() != sim.getDimensionId()) {
            clearAlert();
            return nullptr;
        }
        auto const key = *bot.alertSource;
        bool hostile = std::ranges::any_of(room.liveHumans, [&](Member const& member) {
            return member.key == key && opposing(bot.info.team, member.team);
        });
        if (!hostile) {
            hostile = std::ranges::any_of(room.bots, [&](std::string const& uuid) {
                auto const& peer = mBots.at(uuid).state;
                return peer.enabled && peer.key == key && opposing(bot.info.team, peer.info.team);
            });
        }
        if (!hostile) {
            clearAlert();
            return nullptr;
        }
        return player;
    }();

    auto actual = actorAim(sim);
    std::optional<Vec3> focusPoint;
    bool alertOnly = false;
    if (target && inRange) focusPoint = aimPoint(*target, bot.tuning.aimHeightFraction);
    else if (alert) {
        focusPoint = aimPoint(*alert, bot.tuning.aimHeightFraction);
        alertOnly = true;
    }
    bot_aim::Angles desired{};
    if (focusPoint) {
        desired = anglesTo(eye, *focusPoint);
        if (bot_aim::finite(view) && bot_aim::finite(actual) && bot_aim::finite(desired)) {
            auto const next = bot_aim::turnToward(view, desired, bot.aim, static_cast<float>(elapsedTicks));
            bot.focusAim = next;
            if (std::abs(bot_aim::wrapDegrees(actual.yaw - next.yaw)) > kAimMoveEpsilonDeg
                || std::abs(actual.pitch - next.pitch) > kAimMoveEpsilonDeg) {
                // The BDS LookAt intent may take effect on a later tick. Send a
                // rate-limited direction, never the target's final coordinates.
                auto const f = bot_aim::forward(next);
                sim.simulateLookAt(Vec3{eye.x + 16.f * f.x, eye.y + 16.f * f.y, eye.z + 16.f * f.z});
                sim.simulateSetBodyRotation(next.yaw);
                // On BDS 1.26.60 body rotation alone leaves getRotation().x at
                // zero, even when the look intent points up or down. Publish
                // only this tick's bounded step, still checking the pre-turn
                // view below before permitting a shot.
                sim.mBuiltInComponents->mActorRotationComponent->mRot->x = next.pitch;
            }
        }
    }

    auto const& held = sim.getSelectedItem();
    if (!TaczGateway::isGunItem(held) || TaczGateway::botIsReloading(sim)) {
        stopAim(sim, bot);
        return;
    }
    int const ammo = TaczGateway::getCurrentAmmoCount(held);
    if (ammo <= bot.tuning.reloadThreshold && tick >= bot.nextReloadTick) {
        stopAim(sim, bot);
        bot.nextReloadTick = tick + kReloadRetry;
        TaczGateway::botReload(sim);
        if (TaczGateway::botIsReloading(sim)) return;
    }

    if (!target || !inRange) {
        stopAim(sim, bot);
        if (alertOnly && bot_aim::canFireAt(actual, desired, bot.aim)) {
            clearAlert();
            bot.nextSenseTick = 0;
        }
        return;
    }
    // A zero magazine may still have a chambered shot, or be an inventory-fed gun.
    // Let the gateway decide whether the shot can fire rather than starving those guns.
    if (!effects.readyToShoot(tick, bot.acquiredTick, bot.reactionTicks)) {
        stopAim(sim, bot);
        return;
    }
    // A turn queued this update cannot authorize a shot toward a newly
    // acquired angle. Require alignment before the turn and again at trigger.
    if (!bot_aim::canFireAt(view, desired, bot.aim) || !bot_aim::canFireAt(actorAim(sim), desired, bot.aim)) {
        stopAim(sim, bot);
        return;
    }
    if (tick < bot.nextShotTick || TaczGateway::botShootCooldownMs(sim) > 0 || rays == 0) return;

    auto const point = aimPoint(*target, bot.tuning.aimHeightFraction);
    desired = anglesTo(eye, point);
    if (throws::visibilityObscured(sim, *target) || !clearShot(sim, eye, point, rays)) {
        bot.target.reset();
        bot.nextSenseTick = tick + 1;
        stopAim(sim, bot);
        return;
    }
    actual = actorAim(sim);
    if (!bot_aim::inViewCone(actual, desired, bot.aim) || !bot_aim::canFireAt(actual, desired, bot.aim)) {
        stopAim(sim, bot);
        return;
    }
    auto const spread = bot.tuning.spreadDeg + effects.extraSpread;
    std::uniform_real_distribution<float> scatter{-spread, spread};
    auto const shot = bot_aim::addScatter(actual, scatter(mRandom), scatter(mRandom));
    if (!bot_aim::finite(shot)) {
        stopAim(sim, bot);
        return;
    }
    if (!std::exchange(bot.aiming, true)) TaczGateway::botAim(sim, true);
    // Publish next cadence before shooting: TaCZ can synchronously call combat handlers.
    bot.nextShotTick = tick + msToTicks(bot.tuning.shotIntervalMs);
    if (++bot.shotsInBurst >= bot.tuning.burstShots) {
        bot.shotsInBurst = 0;
        bot.nextShotTick = std::max(bot.nextShotTick, tick + msToTicks(bot.tuning.burstPauseMs));
    }
    auto const key = bot.key;
    auto const life = bot.spawnedAt;
    bool const reopening = bot.flash.blocksRounds();
    if (!bot.flash.beginTrigger()) {
        stopAim(sim, bot);
        return;
    }
    bot.triggerAim = actual;
    bool const fired = [&] {
        auto const previous = std::exchange(mTriggering, key);
        auto const restore = gsl::finally([&] { mTriggering = previous; });
        return TaczGateway::botShoot(sim, shot.pitch, shot.yaw);
    }();
    if (!fired) {
        // A synchronous handler may have removed the shooter, changed its life
        // or latched a new flash. A refused trigger cannot release old rounds.
        auto* current = resolveBot(level, key);
        if (!current) return;
        auto const it = mBots.find(current->getUuid().asString());
        if (it == mBots.end()) return;
        auto& state = it->second.state;
        if (state.key != key || state.spawnedAt != life || !state.enabled || state.flash.blocksRounds()) return;
        state.triggerAim.reset();
        auto const activeRoom = mRooms.find(state.roomId);
        if (activeRoom == mRooms.end() || !activeRoom->second.combatEnabled) return;
        if (reopening) state.flash.restoreAfterRefusal();
        // The gateway collapses NEED_BOLT and other refusals to false.
        // The provider checks whether the held gun can actually bolt.
        TaczGateway::botBolt(*current);
    }
}

void BotManager::resetRoute(std::string const& uuid, std::uint64_t tick, std::vector<Location> points) {
    auto it = mBots.find(uuid);
    if (it == mBots.end()) return;
    auto& bot = it->second.state;
    bot.flash = {};
    clearEngagement(bot);
    bot.nextSenseTick = 0;
    if (auto level = ll::service::getLevel()) {
        if (auto* sim = resolveBot(*level, bot.key)) stopAim(*sim, bot);
    }
    botnav::BotNavigation::getInstance().forget(uuid);
    bot.spawnedAt = tick;
    bot.nextMoveTick = tick + static_cast<std::uint64_t>(bot.info.entityId) % 3 + 1;
    bot.patrolPoints = std::move(points);
    bot.patrolIndex = 0;
    bot.patrolDeadline = 0;
    bot.objective.reset();
    bot.moving = false;
    bot.travel = State::Travel::Departing;
}

void BotManager::objective(std::string const& uuid, std::optional<Location> goal) {
    auto it = mBots.find(uuid);
    if (it == mBots.end() || it->second.state.objective == goal) return;
    auto& bot = it->second.state;
    bot.objective = goal;
    if (bot.moving) {
        botnav::BotNavigation::getInstance().stop(uuid, mLastTick.value_or(0));
        bot.moving = false;
    }
    bot.patrolDeadline = bot.nextMoveTick = 0;
    bot.travel = goal ? State::Travel::Objective : State::Travel::Roaming;
}

void BotManager::advanceTravel(SimulatedPlayer& sim, State& bot, std::uint64_t tick) {
    using Travel = State::Travel;
    auto& nav = botnav::BotNavigation::getInstance();
    auto const& cfg = ConfigManager::getInstance().get().botSettings;
    bot.nextMoveTick = tick + kMoveInterval;
    auto halt = [&] {
        if (std::exchange(bot.moving, false)) {
            nav.forget(bot.info.uuid);
            sim.simulateStopMoving();
        }
    };
    if (!cfg.navigation || (!bot.objective && bot.patrolPoints.empty())) {
        halt();
        bot.travel = Travel::Dormant;
        return;
    }
    auto const pos = sim.getFeetPos();
    Location const feet{bot.dimension, pos.x, pos.y, pos.z};
    if (bot.travel == Travel::Holding && tick < bot.patrolDeadline) return;
    bool const objective = bot.objective && bot.travel != Travel::Roaming;
    if (!objective && bot.patrolPoints.empty()) { bot.travel = Travel::Objective; return; }
    auto const& goal = objective ? *bot.objective : bot.patrolPoints[bot.patrolIndex];
    float const remaining = feet.distanceTo(goal);
    if (!bot.patrolDeadline || bot.travel == Travel::Holding) {
        bot.patrolDeadline = tick + static_cast<uint64_t>(std::clamp(80.f + remaining * 12.f, 120.f, 1800.f));
    }
    auto const route = nav.inspectBot(bot.info.uuid);
    // Count a complete leg only on position evidence. A projected node may
    // differ from the hint by up to two blocks, so track that separately.
    bool const reached = remaining < 1.0f || (bot.moving && route.exists && route.phase == botnav::BotPhase::Arrived);
    if (bot.moving && reached) ++mPathsCompleted;
    if (reached && objective) {
        halt();
        bot.travel = Travel::Holding;
        bot.patrolDeadline = tick + 10;
        return;
    }
    if (reached || tick >= bot.patrolDeadline || (bot.moving && route.exists && route.phase == botnav::BotPhase::Failed)) {
        if (bot.moving && !reached) ++mPathsFailed;
        halt();
        if (!bot.patrolPoints.empty()) bot.patrolIndex = (bot.patrolIndex + 1) % bot.patrolPoints.size();
        bot.travel = !objective && bot.objective ? Travel::Objective : Travel::Roaming;
        bot.patrolDeadline = 0;
        return;
    }
    if (bot.moving && route.exists && route.phase != botnav::BotPhase::Idle) return;
    if (nav.move(sim, bot.roomId, bot.info.uuid, bot.spawnedAt, goal, bot.tuning.patrolSpeed, tick)) {
        if (!std::exchange(bot.moving, true)) ++mPathsStarted;
    } else {
        if (bot.moving) ++mPathsFailed;
        halt();
        bot.nextMoveTick = tick + 20;
        bot.patrolDeadline = bot.nextMoveTick;
    }
}

void BotManager::tick(Level& level, std::uint64_t serverTick) {
    if (mLastTick == serverTick) return;
    mLastTick = serverTick;
    auto const start = std::chrono::steady_clock::now();
    auto const& cfg = ConfigManager::getInstance().get().botSettings;
    auto load = cfg.adaptiveLoad ? bot_metrics::workPressure() : bot_policy::Load::Normal;
    if (cfg.adaptiveLoad && load == bot_policy::Load::Normal && mSchedulerAverage > cfg.budgetMs * .80) {
        load = bot_policy::Load::Busy;
    }
    auto& nav = botnav::BotNavigation::getInstance();
    nav.configure(cfg.stuckRecovery, load != bot_policy::Load::Normal);
    nav.tick(level, serverTick, cfg.budgetMs);
    // Independent room and actor cursors; sleeping actors spend no update quota.
    auto const limit = load == bot_policy::Load::Normal ? kMaxUpdatesPerTick : load == bot_policy::Load::Busy ? 20 : 12;
    int updates = 0;
    mRemainingRays = kMaxRaysPerTick;
    for (auto scan = mBots.size(); scan && updates < limit && !mSchedule.empty(); --scan) {
        if (updates && std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(cfg.budgetMs)) break;
        auto const uuid = mSchedule.next();
        auto& state = mBots.at(uuid).state;
        auto const& room = mRooms.at(state.roomId);
        if (serverTick < state.nextUpdate || !room.combatEnabled || !state.enabled) continue;
        auto* sim = resolveBot(level, state.key);
        if (!sim) {
            removeBot(uuid, &level, false);
            continue;
        }
        float nearest = std::numeric_limits<float>::infinity();
        for (auto const& member : room.liveHumans) {
            if (auto* player = resolvePlayer(level, member.key)) nearest = std::min(nearest, sim->distanceToSqr(*player));
        }
        state.nextUpdate = serverTick + bot_policy::interval(nearest, load);
        ++updates;
        updateBot(level, *sim, state, room, serverTick, mRemainingRays);
    }
    serviceLifecycle(level, serverTick);
    double const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    mSchedulerAverage += (ms - mSchedulerAverage) / 40;
    bot_metrics::scheduler(ms);
}

nlohmann::json BotManager::snapshot(Level& level) const {
    auto out = bot_metrics::snapshot(level);
    out["activeBots"] = mBots.size();
    out["roomsWithBots"] = std::ranges::count_if(mRooms, [](auto const& pair) { return !pair.second.bots.empty(); });
    std::size_t pendingCount = 0;
    for (auto const& batch : mPending) pendingCount += batch.specs.size();
    out["reservedBots"] = pendingCount;
    auto const stats = botnav::BotNavigation::getInstance().stats();
    out["pendingPaths"] = stats.waiting;
    out["activeJobs"] = stats.activeJobs;
    out["queuedJobs"] = stats.queuedJobs;
    out["failedBots"] = stats.failed;
    out["nativeWaypointFallbacks"] = stats.nativeWaypointFallbacks;
    out["nativeFallbackCalls"] = stats.nativeFallbackCalls;
    out["nativeResolutionFailures"] = stats.nativeResolutionFailures;
    auto const notices = botnotice::status();
    out["announcementFilter"] = notices.packetHooksInstalled;
    out["serverListFilter"] = notices.announcementHooksInstalled;
    out["consoleFilter"] = notices.consoleFilterActive;
    out["pathWaitMs"] = stats.pathWaitCount ? static_cast<double>(stats.pathWaitTotalMs) / stats.pathWaitCount : 0.0;
    out["pathWaitPeakMs"] = stats.pathWaitMaxMs;
    out["jobsSubmitted"] = stats.jobsSubmitted;
    out["jobsApplied"] = stats.jobsApplied;
    out["jobsUnreachable"] = stats.jobsUnreachable;
    out["nativeNavCalls"] = stats.nativeNavCalls;
    out["nativeNavFailures"] = stats.nativeNavFailures;
    out["pathsStarted"] = mPathsStarted;
    out["pathsCompleted"] = mPathsCompleted;
    out["pathsFailed"] = mPathsFailed;
    out["arrivals"] = stats.arrivals;
    out["stuckEvents"] = stats.stuckEvents;
    out["templatesReady"] = stats.templatesReady;
    auto observation = [](std::optional<FlashObservation> const& sample) -> nlohmann::json {
        if (!sample) return nullptr;
        return {
            {"actorId", std::to_string(sample->actor)}, {"tick", sample->tick}, {"revision", sample->revision},
            {"intensity", sample->intensity}, {"holdTicks", sample->holdRemaining},
            {"recoverTicks", sample->recoverRemaining}, {"wasAiming", sample->wasAiming},
        };
    };
    out["flash"] = {
        {"sampled", mFlashMetrics.sampled}, {"notFound", mFlashMetrics.notFound},
        {"unavailable", mFlashMetrics.unavailable}, {"invalid", mFlashMetrics.invalid},
        {"strongEntries", mFlashMetrics.strongEntries}, {"weakEntries", mFlashMetrics.weakEntries},
        {"lastStrong", observation(mFlashMetrics.lastStrong)}, {"lastWeak", observation(mFlashMetrics.lastWeak)},
    };
    return out;
}

void BotManager::notifyBotDamaged(Player const& victim, Actor const* attacker) {
    if (!attacker || attacker == &victim) return;
    auto const it = mBots.find(victim.getUuid().asString());
    if (it == mBots.end()) return;
    auto& bot = it->second.state;
    if (!bot.enabled || bot.key != keyOf(victim)) return;
    // Damage only supplies a turn cue. Acquisition still needs the normal view cone,
    // visibility checks and configured reaction delay.
    bot.alertSource = keyOf(*attacker);
    bot.alertUntil = mLastTick.value_or(0) + msToTicks(static_cast<int>(kAlertDurationMs));
}

bool BotManager::shouldBlockRound(Player& shooter) {
    if (!shooter.isSimulatedPlayer()) return false;
    auto const it = mBots.find(shooter.getUuid().asString());
    if (it == mBots.end()) return false;
    auto& bot = it->second.state;
    if (bot.key != keyOf(shooter)) return false;
    // A scheduled round can outlive this bot's active combat life.
    if (!bot.enabled) return true;
    auto const room = mRooms.find(bot.roomId);
    if (room == mRooms.end() || !room->second.combatEnabled || !shooter.isAlive() || !shooter.isInWorld()
        || !shooter.hasDimension() || shooter.isSpectator() || static_cast<int>(shooter.getDimensionId()) != bot.dimension)
        return true;

    // Once interrupted, even a post-recovery tail round belongs to the old
    // trigger. Only the scheduler needs further BT samples while locked.
    if (bot.flash.blocksRounds()) return true;
    auto const flash = throws::visualFlash(shooter);
    if (flash.status == throws::FlashStatus::Sampled) {
        auto const remaining = static_cast<std::uint64_t>(flash.holdRemaining) + flash.recoverRemaining;
        if (bot.flash.shouldBlockRound(flash.intensity, remaining)) return true;
    }

    // The event is per round, including delayed rounds. Losing alignment
    // cancels the rest of the burst until a fresh BO trigger is accepted.
    auto const permitted = [&] {
        if (!bot.triggerAim || !bot.target) return false;
        auto* target = resolvePlayer(shooter.getLevel(), *bot.target);
        if (!target || !target->isInWorld() || !target->isAlive() || !target->hasDimension() || target->isSpectator()
            || target->getDimensionId() != shooter.getDimensionId()
            || shooter.distanceToSqr(*target) > bot.effectiveRange * bot.effectiveRange) return false;
        auto const eye = shooter.getEyePos();
        auto const point = aimPoint(*target, bot.tuning.aimHeightFraction);
        if (!bot_aim::roundAligned(*bot.triggerAim, actorAim(shooter), anglesTo(eye, point), bot.aim)) return false;
        // Synchronous fire just passed the visibility ray in updateBot.
        // Later rounds share the same hard ray budget as the scheduler.
        if (mTriggering == bot.key) return true;
        auto* sim = SimulatedPlayer::tryGetFromEntity(shooter.getEntityContext(), false);
        return sim && !throws::visibilityObscured(shooter, *target) && clearShot(*sim, eye, point, mRemainingRays);
    }();
    if (!permitted) bot.triggerAim.reset();
    return !permitted;
}

bool BotManager::isBot(Actor const& actor) const {
    if (!actor.isPlayer() || !actor.isSimulatedPlayer()) return false;
    auto const& player = static_cast<Player const&>(actor);
    auto const it = mBots.find(player.getUuid().asString());
    return it != mBots.end() && it->second.state.key == keyOf(actor);
}

bool BotManager::isBotUuid(std::string_view uuid) const { return mBots.contains(std::string(uuid)); }

std::string const* BotManager::botRoom(std::string const& uuid) const {
    auto const it = mBots.find(uuid);
    return it == mBots.end() ? nullptr : &it->second.state.roomId;
}

std::vector<BotInfo> BotManager::getRoomBots(std::string_view roomId) const {
    std::vector<BotInfo> result;
    auto const room = mRooms.find(std::string(roomId));
    if (room == mRooms.end()) return result;
    result.reserve(room->second.bots.size());
    for (auto const& uuid : room->second.bots) result.push_back(mBots.at(uuid).state.info);
    return result;
}

std::optional<TeamId> BotManager::getBotTeam(std::string_view uuid) const {
    auto const it = mBots.find(std::string(uuid));
    return it != mBots.end() ? std::optional{it->second.state.info.team} : std::nullopt;
}

std::size_t BotManager::countRoomBots(std::string_view roomId) const {
    auto const it = mRooms.find(std::string(roomId));
    return it == mRooms.end() ? 0 : it->second.bots.size();
}

} // namespace gamemod_tacz
