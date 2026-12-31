#include "nametags/NameTagManager.h"
#include "integration/ThrowBridge.h"

#include "AppearanceSettings.h"
#include "bot/BotManager.h"
#include "core/Config.h"
#include "core/Logger.h"
#include "integration/HologramLibFacade.h"
#include "nametags/NameTagRules.h"
#include "net/ServerNetGateway.h"
#include "room/RoomManager.h"
#include "spectate/SpectateManager.h"

#include "ll/api/service/Bedrock.h"
#include "mc/network/packet/SetActorDataPacket.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/ShapeType.h"
#include "mc/world/phys/HitResult.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace gamemod_tacz {
namespace {
using namespace name_tags;
using Pair = std::pair<std::int64_t, std::int64_t>; // viewer, target

constexpr float kRange = 64.0f; // Official provider restores tracked player metadata within 64 blocks.
constexpr std::size_t kMaxPairsPerViewer = 128;
constexpr std::size_t kMaxRaysPerTick = 512;
constexpr std::size_t kMaxNewLabelsPerTick = 128;
constexpr float kFrontCosine = 0.70710678f; // 90 degree full cone, independent of ADS/FOV settings.

struct Scope {
    std::string uuid;
    std::string room;
    std::uint64_t runtimeId{};
    std::uint64_t epoch{};
    std::uint64_t membership{};
    std::uint64_t spawned{};
    int dimension{};
    Scene scene{};
    Side side{};
    bool ffa{};
    bool bot{};
    bool operator==(Scope const&) const = default;
    Role role() const { return {scene, side, dimension, room, ffa, bot}; }
};

struct Endpoint {
    Scope scope;
    Player* player{}; // Borrowed only for one server tick.
    std::string name;
    Vec3 eye;
    Vec3 aim;
    bool viewer{};
    uint64_t protectionLeft{};
};

struct Presentation {
    Label label = Label::Hidden;
    std::string text;
    bool always{};
    bool operator==(Presentation const&) const = default;
};

struct PairState {
    Scope viewerScope;
    Scope targetScope;
    std::string viewerName;
    std::uint64_t until{};
    bool metadataOwned{};
    int outline{};
    bool seen{};
    std::optional<Presentation> applied;
};

struct DamageWindow {
    Scope viewer;
    Scope target;
    std::uint64_t until;
};

Side sideOf(TeamId team) {
    if (team == TeamId::Red) return Side::Red;
    if (team == TeamId::Blue) return Side::Blue;
    return Side::None;
}

Scope scopeOf(Player const& player, Room const* room, std::string uuid, bool inSetup) {
    Scope out{
        .uuid = std::move(uuid), .runtimeId = player.getRuntimeID().rawID,
        .dimension = static_cast<int>(player.getDimensionId()), .bot = player.isSimulatedPlayer(),
    };
    if (inSetup || !player.isAlive() || !player.isInWorld()) return out;
    bool const isSpectating = SpectateManager::getInstance().isSpectating(out.uuid);
    if (!room) {
        auto const& cfg = ConfigManager::getInstance().get();
        auto const pos = playerLocation(player);
        if (!isSpectating && !out.bot && cfg.globalLobby.configured && out.dimension == cfg.globalLobby.spawn.dimension
            && (!cfg.lobbyBounds.enabled || cfg.lobbyBounds.contains(pos))) out.scene = Scene::Lobby;
        return out;
    }
    auto const& config = room->config();
    out.room = config.id;
    out.ffa = !isTeamMode(config.mode);
    out.epoch = room->combatEpoch();
    if (isSpectating) {
        if (room->state() == RoomState::InGame && room->isSpectator(out.uuid) && config.gatherPoint
            && out.dimension == config.gatherPoint->dimension) out.scene = Scene::Spectating;
        return out;
    }
    auto const* member = room->findPlayer(out.uuid);
    if (!member || member->isBot != out.bot || !config.gatherPoint || out.dimension != config.gatherPoint->dimension)
        return out;
    out.side = sideOf(member->team);
    out.membership = member->membershipGeneration;
    out.spawned = member->spawnedAtTick;
    switch (room->state()) {
    case RoomState::Waiting:
    case RoomState::Preparing:
    case RoomState::Countdown:
        out.scene = Scene::Staging;
        break;
    case RoomState::Ending:
        out.scene = Scene::Settlement;
        break;
    case RoomState::InGame:
        if (out.epoch && room->canPlayerFight(*member)
            && (!config.bounds.enabled || config.bounds.contains(playerLocation(player)))) out.scene = Scene::Combat;
        break;
    default: break;
    }
    return out;
}

std::string tagName(std::string_view name) {
    std::string result;
    result.reserve(name.size());
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (name.substr(i).starts_with("§")) {
            ++i; // discard the UTF-8 section sign, not adjacent user text
        } else if (auto const c = static_cast<unsigned char>(name[i]); c >= 0x20 && c != 0x7f) {
            result.push_back(name[i]);
        }
    }
    return result;
}

bool finite(Vec3 const& point) {
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

float distanceSquared(Vec3 const& lhs, Vec3 const& rhs) {
    float const x = lhs.x - rhs.x, y = lhs.y - rhs.y, z = lhs.z - rhs.z;
    return x*x + y*y + z*z;
}

bool inFront(Endpoint const& viewer, Endpoint const& target) {
    auto const rot = viewer.player->getRotation();
    constexpr float kDegrees = std::numbers::pi_v<float> / 180.0f;
    float const yaw = rot.y * kDegrees, pitch = rot.x * kDegrees;
    auto const delta = target.aim - viewer.eye;
    float const dot = -std::sin(yaw) * std::cos(pitch) * delta.x - std::sin(pitch) * delta.y
                    + std::cos(yaw) * std::cos(pitch) * delta.z;
    return dot > 0.0f && dot >= kFrontCosine * std::sqrt(distanceSquared(viewer.eye, target.aim));
}

bool clearLine(Endpoint const& viewer, Endpoint const& target, std::size_t& rays) {
    if (!rays) return false;
    --rays;
    auto const& a = viewer.eye;
    auto const& b = target.aim;
    // As for Bot line of fire, an unloaded chunk is not evidence of a clear ray.
    auto const& source = viewer.player->getDimensionBlockSourceConst();
    AABB const sweep{
        {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
        {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)},
    };
    if (!source.hasChunksAt(sweep, true)) return false;
    auto const steps = static_cast<int>(std::ceil(std::abs(b.x-a.x) + std::abs(b.y-a.y) + std::abs(b.z-a.z))) + 2;
    static std::function<bool(BlockSource const&, Block const&, bool)> const checkAll = [](auto&&...) { return true; };
    return source.clip(a, b, false, ShapeType::Collision, steps, false, false, viewer.player, checkAll, false).mType
        == HitResultType::NoHit;
}

Presentation presentation(Label label, std::string_view target) {
    if (label == Label::Hidden) return {};
    std::string text;
    switch (label) {
    case Label::StagingTeammate: case Label::Teammate: text = "§a队友 · "; break;
    case Label::StagingEnemy: case Label::Enemy: text = "§c敌人 · "; break;
    case Label::Red: text = "§c红队 · "; break;
    case Label::Blue: text = "§9蓝队 · "; break;
    default: text = "§f"; break;
    }
    text += tagName(target);
    return {label, std::move(text), true};
}

// Only project a player render marker to this viewer. Keep native metadata intact.
// MoLang reads floats. Beyond 2^24 only even integers remain exact.
// Reserve two exponent ranges so every RGB value survives the round trip.
constexpr int guardMarker(std::uint32_t rgb) {
    return static_cast<int>(rgb < 0x800000 ? 0x800000 + rgb : 2 * rgb);
}
static_assert(guardMarker(0) == 8388608 && guardMarker(0xFFFFFF) == 33554430);

void sendGuard(Player& viewer, Player& target, int marker) {
    SetActorDataPacket packet{target.getRuntimeID(), target.mEntityData.get(), nullptr, uint64_t{0}, true};
    auto& items = packet.mPackedItems.get();
    items.clear();
    items.push_back(DataItem::create(ActorDataIDs::MarkVariant, marker ? marker : target.getMarkVariant()));
    viewer.sendNetworkPacket(packet);
}

void retireGuard(Pair const& key, PairState& state) {
    if (!std::exchange(state.outline, 0)) return;
    auto level = ll::service::getLevel();
    if (!level) return;
    auto resolve = [&](std::int64_t id, Scope const& scope) -> Player* {
        auto actor = level->fetchEntity(ActorUniqueID{id}, false);
        if (!actor || !actor->isPlayer() || actor->getRuntimeID().rawID != scope.runtimeId) return nullptr;
        auto player = static_cast<Player*>(actor);
        return player->getUuid().asString() == scope.uuid ? player : nullptr;
    };
    auto viewer = resolve(key.first, state.viewerScope);
    auto target = resolve(key.second, state.targetScope);
    if (viewer && target) sendGuard(*viewer, *target, 0);
}

bool clearPair(Pair const& key, PairState& state) {
    retireGuard(key, state);
    state.until = 0;
    return !state.metadataOwned || HologramLibFacade::getInstance().clearNameTagForViewer(state.viewerName, key.second);
}

bool apply(Pair const& key, PairState& state, Presentation wanted, std::size_t& newLabels) {
    if (state.applied == wanted) return true;
    if (!newLabels && wanted.label != Label::Hidden) wanted = {};
    if (state.applied == wanted) return true;
    // Mark before calling so a partly registered override is still cleaned on error.
    state.metadataOwned = true;
    if (!HologramLibFacade::getInstance().setNameTagForViewer(state.viewerName, key.second, wanted.text, wanted.always))
        return false;
    if (wanted.label != Label::Hidden) --newLabels;
    state.applied = std::move(wanted);
    return true;
}

} // namespace

struct NameTagManager::Impl {
    std::optional<NameTagConfig> config;
    std::map<Pair, PairState> pairs;
    std::map<Pair, DamageWindow> damage;
    bool warned = false;
};

NameTagManager& NameTagManager::getInstance() {
    static NameTagManager instance;
    return instance;
}
NameTagManager::NameTagManager() : mImpl(std::make_unique<Impl>()) {}
NameTagManager::~NameTagManager() = default;

void NameTagManager::tick(Level& level, std::uint64_t tick, NameTagConfig const& config,
                          std::function<bool(std::string const&)> const& isInSetup) {
    auto const guard = guardMarker(teamColorRgb(config.spawnProtectionColor).value_or(0x67FFFF));
    if (mImpl->config != config) {
        mImpl->damage.clear();
        for (auto& [key, state] : mImpl->pairs) state.until = 0;
        mImpl->config = config;
    }
    if (!config.enabled) {
        reset();
        return;
    }
    auto& facade = HologramLibFacade::getInstance();
    if (!facade.viewOverride()) {
        for (auto& [key, state] : mImpl->pairs) retireGuard(key, state);
        if (!mImpl->warned) logger().warn("R11 名牌需要 HologramLib 公开视图覆盖；名牌未启用");
        mImpl->warned = true;
        return;
    }

    auto const& rooms = RoomManager::getInstance();
    std::map<std::int64_t, Endpoint> actors;
    std::set<std::string> occupiedRooms;
    auto add = [&](Player& player, Room const* room, std::string uuid) {
        auto const id = player.getOrCreateUniqueID();
        if (!player.isInWorld() || id == ActorUniqueID::INVALID_ID() || player.getRealName().empty()) return;
        auto const dim = static_cast<int>(player.getDimensionId());
        auto const feet = player.getFeetBlockPos();
        bool const bot = player.isSimulatedPlayer();
        bool const editing = (!bot && isInSetup && isInSetup(uuid))
            || (!room && rooms.isTemplateEditBlock({dim, feet.x, feet.y, feet.z}));
        auto scope = scopeOf(player, room, std::move(uuid), editing);
        bool const viewer = !bot && net::ServerNetGateway::getInstance().isHandshakeAccepted(scope.uuid);
        auto const eye = player.getEyePos();
        auto const aim = eye - Vec3{0.0f, 0.14f, 0.0f};
        if (!finite(eye) || !finite(aim)) return;
        if (viewer && room) occupiedRooms.emplace(room->config().id);
        uint64_t left = 0;
        if (config.spawnProtectionVisuals && room && scope.scene == Scene::Combat) {
            if (auto member = room->findPlayer(scope.uuid); member && member->spawnProtected(tick))
                left = member->spawnProtectUntilTick - tick;
        }
        actors.try_emplace(id.rawID, Endpoint{std::move(scope), &player, player.getRealName(), eye, aim, viewer, left});
    };
    level.forEachPlayer(std::function<bool(Player&)>{[&](Player& player) {
        auto uuid = player.getUuid().asString();
        auto const* room = rooms.findPlayerRoom(uuid);
        if (room || !player.isSimulatedPlayer()) add(player, room, std::move(uuid));
        return true;
    }});
    // Some servers enumerate only network players. Resolve registered SimulatedPlayers
    // from their current ActorUniqueID and check UUID before using them as targets.
    for (auto const& roomId : occupiedRooms) {
        auto const* room = rooms.findRoom(roomId);
        if (!room) continue;
        for (auto const& bot : BotManager::getInstance().getRoomBots(roomId)) {
            if (actors.contains(bot.entityId) || !room->findPlayer(bot.uuid)) continue;
            auto* actor = level.fetchEntity(ActorUniqueID{bot.entityId}, false);
            if (!actor || !actor->isPlayer()) continue;
            auto& player = static_cast<Player&>(*actor);
            if (player.isSimulatedPlayer() && player.getUuid().asString() == bot.uuid) add(player, room, bot.uuid);
        }
    }

    for (auto& [key, state] : mImpl->pairs) state.seen = false;
    // Keep whole-room suppression even at URDE distances. Nearby outsiders (e.g.
    // an editing area next to a lobby) still need their own hidden overrides.
    using Member = std::pair<std::int64_t, Endpoint const*>;
    using Cell = std::tuple<int, int, int>;
    auto cell = [](float coordinate) { return static_cast<int>(std::floor(coordinate / kRange)); };
    std::map<std::string_view, std::vector<Member>> byRoom;
    std::map<Cell, std::vector<Member>> byCell;
    std::vector<Member> viewers;
    for (auto const& [id, actor] : actors) {
        if (actor.viewer) viewers.emplace_back(id, &actor);
        if (!actor.scope.room.empty()) byRoom[actor.scope.room].emplace_back(id, &actor);
        byCell[{actor.scope.dimension, cell(actor.aim.x), cell(actor.aim.z)}].emplace_back(id, &actor);
    }
    if (!viewers.empty()) std::rotate(viewers.begin(), viewers.begin() + tick % viewers.size(), viewers.end());
    std::size_t rays = kMaxRaysPerTick, newLabels = kMaxNewLabelsPerTick;
    bool failure = false;
    for (auto const& [viewerId, viewer] : viewers) {
        std::vector<std::pair<float, std::int64_t>> nearby;
        auto const& scope = viewer->scope;
        if (auto it = byRoom.find(scope.room); it != byRoom.end()) {
            for (auto const& [id, target] : it->second) {
                if (id != viewerId && target->scope.dimension == scope.dimension) nearby.emplace_back(-1.0f, id);
            }
        }
        int const cx = cell(viewer->eye.x), cz = cell(viewer->eye.z);
        for (int x = cx - 1; x <= cx + 1; ++x) for (int z = cz - 1; z <= cz + 1; ++z) {
            auto const it = byCell.find({scope.dimension, x, z});
            if (it == byCell.end()) continue;
            for (auto const& [id, target] : it->second) {
                if (id == viewerId || (!scope.room.empty() && target->scope.room == scope.room)) continue;
                auto const distance = distanceSquared(viewer->eye, target->aim);
                if (distance <= kRange * kRange) nearby.emplace_back(distance, id);
            }
        }
        std::sort(nearby.begin(), nearby.end());
        if (nearby.size() > kMaxPairsPerViewer) nearby.resize(kMaxPairsPerViewer);
        for (auto const& item : nearby) {
            auto const targetId = item.second;
            auto const& target = actors.at(targetId);
            Pair const key{viewerId, targetId};
            auto& state = mImpl->pairs[key];
            state.seen = true;
            if (state.viewerScope != viewer->scope || state.targetScope != target.scope || state.viewerName != viewer->name) {
                retireGuard(key, state);
                if (!state.viewerName.empty()) {
                    bool const sameActors = state.viewerName == viewer->name && state.viewerScope.uuid == viewer->scope.uuid
                        && state.targetScope.uuid == target.scope.uuid && state.viewerScope.runtimeId == viewer->scope.runtimeId
                        && state.targetScope.runtimeId == target.scope.runtimeId;
                    if (!sameActors) {
                        if (!clearPair(key, state)) { failure = true; continue; }
                        state.metadataOwned = false;
                        state.applied.reset();
                    } else if (state.viewerScope.dimension != viewer->scope.dimension
                               || state.targetScope.dimension != target.scope.dimension) {
                        // The client can rebuild actors after a dimension change
                        // even if the server keeps both runtime IDs.
                        state.applied.reset();
                    }
                }
                state.viewerScope = viewer->scope;
                state.targetScope = target.scope;
                state.viewerName = viewer->name;
                // For room/round/team changes on the same actors, replace metadata
                // in place, without sending an intermediate native player name.
                state.until = 0;
            }
            auto label = classify(viewer->scope.role(), target.scope.role(), config.showBotNameTags);
            bool shield = false;
            if (label == Label::Enemy) {
                if (auto const hit = mImpl->damage.find(key); hit != mImpl->damage.end() && hit->second.until > tick
                    && hit->second.viewer == state.viewerScope && hit->second.target == state.targetScope)
                    state.until = std::max(state.until, hit->second.until);
                bool const near = distanceSquared(viewer->eye, target.aim) <= kRange * kRange;
                bool const front = near && config.revealOnSight && inFront(*viewer, target);
                bool const clear = near && (front || state.until > tick) && clearLine(*viewer, target, rays);
                state.until = updateWindow(state.until, tick, revealUntil(tick, config.enemyVisibleSeconds),
                                           config.revealOnSight, front, clear);
                if (!revealEnemy(state.until, tick, clear)) label = Label::Hidden;
                else shield = target.protectionLeft && clear;
            } else if (label == Label::Teammate) {
                bool const visible = config.teammateAlwaysVisible
                    && (!config.teammateThroughWalls || target.protectionLeft)
                    && distanceSquared(viewer->eye, target.aim) <= kRange * kRange && clearLine(*viewer, target, rays);
                if (!config.teammateAlwaysVisible || (!config.teammateThroughWalls && !visible)) label = Label::Hidden;
                else shield = visible && target.protectionLeft;
            } else if (viewer->scope.scene == Scene::Lobby && !config.lobbyAlwaysVisible) {
                label = Label::Hidden;
            }
            // SpectateManager owns any whole-body spectator visibility record.
            // Try only metadata for others: the facade refuses if that key is body-hidden.
            if (target.scope.scene == Scene::Spectating || SpectateManager::getInstance().isSpectating(target.scope.uuid)) {
                if (viewer->scope.scene == Scene::Combat && viewer->scope.room == target.scope.room) {
                    // Body hiding may have retired our provider key. Later
                    retireGuard(key, state);
                    // re-apply even if the desired text hasn't changed.
                    state.applied.reset();
                    continue;
                }
            }
            // AlwaysShow is not a client depth-test. Combat still requires a new
            // server ray each tick; the original label is suppressed on its first failure.
            if ((shield || label != Label::Hidden) && viewer->scope.scene == Scene::Combat &&
                throws::obscured(*viewer->player, *target.player)) {
                shield = false;
                label = Label::Hidden;
                state.until = 0;
            }
            auto wanted = presentation(label, target.name);
            if (shield) {
                wanted.text.insert(0, target.protectionLeft <= 10 ? "§3[盾] " : "§b[盾] ");
            }
            auto const marker = shield ? guard : 0;
            if (state.outline != marker) {
                sendGuard(*viewer->player, *target.player, marker);
                state.outline = marker;
            }
            if (!apply(key, state, std::move(wanted), newLabels)) failure = true;
        }
    }
    for (auto it = mImpl->pairs.begin(); it != mImpl->pairs.end();) {
        if (!it->second.seen && clearPair(it->first, it->second)) it = mImpl->pairs.erase(it);
        else ++it;
    }
    mImpl->damage.clear();
    if (failure && !mImpl->warned) logger().warn("R11 名牌投影或清理被 HologramLib 拒绝；不会主动显示未确认的敌方名牌");
    mImpl->warned = failure;
}

void NameTagManager::onEffectiveDamage(Player const& attacker, Player const& victim, std::uint64_t tick) {
    // Simulated players never receive per-viewer labels. Do not allocate
    // metadata windows for a pair with no possible recipient.
    if (attacker.isSimulatedPlayer() && victim.isSimulatedPlayer()) return;
    auto const& config = mImpl->config;
    if (!config || !config->enabled || (!config->revealOnDamageDealt && !config->revealOnDamageReceived)) return;
    auto const aId = attacker.getOrCreateUniqueID(), vId = victim.getOrCreateUniqueID();
    if (aId == vId || aId == ActorUniqueID::INVALID_ID() || vId == ActorUniqueID::INVALID_ID()) return;
    auto const& rooms = RoomManager::getInstance();
    auto aUuid = attacker.getUuid().asString(), vUuid = victim.getUuid().asString();
    auto const* room = rooms.findPlayerRoom(aUuid);
    if (!room || room != rooms.findPlayerRoom(vUuid)) return;
    auto a = scopeOf(attacker, room, std::move(aUuid), false);
    auto v = scopeOf(victim, room, std::move(vUuid), false);
    auto const until = revealUntil(tick, config->enemyVisibleSeconds);
    if (config->revealOnDamageDealt && classify(a.role(), v.role(), config->showBotNameTags) == Label::Enemy)
        mImpl->damage.insert_or_assign(Pair{aId.rawID, vId.rawID}, DamageWindow{a, v, until});
    if (config->revealOnDamageReceived && classify(v.role(), a.role(), config->showBotNameTags) == Label::Enemy)
        mImpl->damage.insert_or_assign(Pair{vId.rawID, aId.rawID}, DamageWindow{std::move(v), std::move(a), until});
}

void NameTagManager::forget(Player const& player) {
    auto const id = player.getOrCreateUniqueID().rawID;
    auto const involved = [id](auto const& key) { return key.first == id || key.second == id; };
    std::erase_if(mImpl->damage, [&](auto const& entry) { return involved(entry.first); });
    for (auto it = mImpl->pairs.begin(); it != mImpl->pairs.end();) {
        if (involved(it->first) && clearPair(it->first, it->second)) it = mImpl->pairs.erase(it);
        else ++it;
    }
}

void NameTagManager::reset() {
    mImpl->config.reset();
    mImpl->damage.clear();
    for (auto it = mImpl->pairs.begin(); it != mImpl->pairs.end();) {
        if (clearPair(it->first, it->second)) it = mImpl->pairs.erase(it);
        else ++it;
    }
    mImpl->warned = false;
}

} // namespace gamemod_tacz
