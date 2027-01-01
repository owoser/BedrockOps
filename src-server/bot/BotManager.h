#pragma once

#include "bot/BotTypes.h"
#include "bot/BotPolicy.h"
#include "bot/BotAimPolicy.h"
#include "bot/BotFlashPolicy.h"

#include <deque>
#include <nlohmann/json_fwd.hpp>
#include <random>
#include <span>
#include <string_view>
#include <unordered_map>

class Actor;
class Level;
class Player;
class SimulatedPlayer;

namespace gamemod_tacz {

struct BotHumanCombatant {
    Player* player;
    TeamId team;
};

// Server-thread only; room owns admission, equipment allow-list, combat/respawn policy and stats.
// Call onRoomRosterChanged before combat transitions, and despawnAllBots BEFORE shutting down Level.
class BotManager {
public:
    static BotManager& getInstance();
    static void enableAimSync();
    static void disableAimSync();
    void finishAimSync(Level& level) const;

    // Server-thread reservations include the actors still waiting in the queue.
    int available() const;
    [[nodiscard]] Player* onlineBot(Level& level, std::string const& uuid) const;
    bool reserve(std::string const& roomId, std::vector<BotSpawnSpec> specs, std::uint64_t tick);
    bool pending(std::string const& roomId) const;
    void retire(std::string const& roomId);
    void resetRoute(std::string const& uuid, std::uint64_t tick, std::vector<Location> points);
    void objective(std::string const& uuid, std::optional<Location> goal);
    nlohmann::json snapshot(Level& level) const;

    // Returns successfully created and equipped bots. No raw actor pointers are retained.
    [[nodiscard]] std::vector<BotInfo> spawnBotsForRoom(std::string_view roomId, std::span<BotSpawnSpec const> specs);
    [[nodiscard]] bool despawnOneBotForRealPlayer(std::string_view roomId, TeamId preferredTeam = TeamId::None);
    void despawnRoomBots(std::string_view roomId);
    void despawnAllBots();

    // Supply only room members; liveCombatants is empty when humans are waiting/respawning.
    // No humans left means immediate teardown, not merely a paused AI loop.
    void onRoomRosterChanged(
        std::string_view roomId,
        std::size_t humanCount,
        std::span<BotHumanCombatant const> liveCombatants,
        bool combatEnabled
    );
    // Allow room rule logic (e.g. SND elimination / respawn invulnerability) to suspend a bot.
    [[nodiscard]] bool setBotCombatEnabled(std::string_view uuid, bool enabled);
    void tick(Level& level, std::uint64_t serverTick);

    // Server-side GunFireEvent only. Never calls TaCZ or retains the shooter.
    [[nodiscard]] bool shouldBlockRound(Player& shooter);
    // Combat hooks report effective damage without granting target acquisition or reaction bypass.
    // The bot stores only the attacker identity and turns toward it at the normal yaw/pitch rate.
    void notifyBotDamaged(Player const& victim, Actor const* attacker);
    [[nodiscard]] bool isBot(Actor const& actor) const;
    [[nodiscard]] bool isBotUuid(std::string_view uuid) const;
    // Borrowed until the next membership change; callers still check the room roster.
    [[nodiscard]] std::string const* botRoom(std::string const& uuid) const;
    [[nodiscard]] std::vector<BotInfo> getRoomBots(std::string_view roomId) const;
    [[nodiscard]] std::optional<TeamId> getBotTeam(std::string_view uuid) const;
    [[nodiscard]] std::size_t countRoomBots(std::string_view roomId) const;

private:
    BotManager() = default;
    BotManager(BotManager const&) = delete;
    BotManager& operator=(BotManager const&) = delete;

    struct EntityKey {
        std::int64_t id;
        std::uint64_t runtimeId;
        bool operator==(EntityKey const&) const = default;
    };
    struct Member {
        EntityKey key;
        TeamId team;
    };
    struct State {
        BotInfo info;
        EntityKey key;
        std::string roomId;
        BotTuning tuning;
        bot_aim::Tuning aim;
        int dimension;
        float effectiveRange;
        std::vector<Location> patrolPoints;
        bot_flash::Policy flash;
        std::optional<EntityKey> target;
        std::optional<EntityKey> alertSource;
        std::optional<bot_aim::Angles> focusAim;
        std::optional<bot_aim::Angles> triggerAim;
        std::uint64_t alertUntil = 0;
        std::uint64_t lastAimTick = 0;
        std::uint64_t acquiredTick = 0;
        std::uint64_t nextSenseTick = 0;
        std::uint64_t nextMoveTick = 0;
        std::uint64_t nextShotTick = 0;
        std::uint64_t nextReloadTick = 0;
        std::uint64_t reactionTicks = 0;
        std::uint64_t patrolDeadline = 0;
        std::uint64_t spawnedAt = 0;
        std::uint64_t nextUpdate = 0;
        std::optional<Location> objective;
        enum class Travel { Dormant, Departing, Roaming, Objective, Holding } travel = Travel::Dormant;
        int shotsInBurst = 0;
        std::size_t patrolIndex = 0;
        bool enabled = true;
        bool aiming = false;
        bool moving = false;
    };
    struct RoomState {
        std::vector<std::string> bots;
        std::vector<Member> liveHumans;
        bool combatEnabled = false;
    };

    static EntityKey keyOf(Actor const& actor);
    static Player* resolvePlayer(Level& level, EntityKey const& key);
    static SimulatedPlayer* resolveBot(Level& level, EntityKey const& key);
    void removeBot(std::string const& uuid, Level* level, bool disconnect);
    void updateBot(Level& level, SimulatedPlayer& sim, State& bot, RoomState const& room, std::uint64_t tick, int& rays);
    static void stopAim(SimulatedPlayer& sim, State& bot);
    static void clearEngagement(State& bot);
    void idle(SimulatedPlayer& sim, State& bot, bool keepRoute = false);
    void advanceTravel(SimulatedPlayer& sim, State& bot, std::uint64_t tick);
    void serviceLifecycle(Level& level, std::uint64_t tick);
    struct Preparation {
        std::string room;
        std::deque<BotSpawnSpec> specs;
        std::uint64_t notBefore;
    };
    std::deque<Preparation> mPending;
    std::deque<std::string> mRetiring;

    struct Entry {
        State state;
    };

    bot_policy::FairQueue mSchedule;
    std::unordered_map<std::string, Entry> mBots;
    std::unordered_map<std::string, RoomState> mRooms;
    std::optional<EntityKey> mTriggering;
    int mRemainingRays = 0;
    std::mt19937 mRandom{std::random_device{}()};
    std::uint64_t mNameSequence = 0;
    std::uint64_t mPathsStarted = 0, mPathsCompleted = 0, mPathsFailed = 0;
    struct FlashObservation {
        std::int64_t actor;
        std::uint64_t tick;
        std::uint32_t revision, holdRemaining, recoverRemaining;
        float intensity;
        bool wasAiming;
    };
    struct {
        std::uint64_t sampled{}, notFound{}, unavailable{}, invalid{}, strongEntries{}, weakEntries{};
        std::optional<FlashObservation> lastStrong, lastWeak;
    } mFlashMetrics;
    double mSchedulerAverage = 0;
    std::optional<std::uint64_t> mLastTick;
    bool mSpawning = false;
    bool mDespawningAll = false;
};

} // namespace gamemod_tacz
