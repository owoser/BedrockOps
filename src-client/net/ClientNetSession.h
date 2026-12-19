#pragma once

#include "net/ProtocolSchemas.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace gamemod_tacz::client {

using ClientClock = std::chrono::steady_clock;
using Json = nlohmann::json;

struct HudSnapshot {
    net::HudPhase phase = net::HudPhase::None;
    net::HudMode mode = net::HudMode::TeamDeathmatch;
    std::string roomCode;
    int redScore = 0, blueScore = 0, targetScore = 0, timeRemainingSec = 0;
    bool spectator = false;
    Json objective = Json::object();
    ClientClock::time_point received{};
};

struct KillFeedLine {
    std::string killer, victim, gunId, weaponName;
    std::uint8_t killerTeam = 0, victimTeam = 0;
    bool killerBot = false, victimBot = false, headshot = false, wallbang = false;
    ClientClock::time_point received;
};

struct ScoreboardSnapshot {
    std::string roomName, roomCode;
    net::HudMode mode = net::HudMode::TeamDeathmatch;
    bool ranked = false;
    std::vector<net::ScoreboardRowDto> rows;
};

struct CombatEvent {
    std::uint64_t serial{}, target{}, life{};
    float damage{}, distance{};
    int score{}, stopped{}, chain{}, ammo{};
    bool kill{}, assist{}, headshot{}, first{}, revenge{};
    ClientClock::time_point received{};
    bool longshot() const { return kill && distance >= 40.f; }
};

struct HitMarker {
    bool headshot = false, kill = false;
    ClientClock::time_point received{};
};

struct PlayerCenterAnswer {
    std::string requestId;
    ClientClock::time_point deadline{};
    std::int64_t reportMatchId = 0;
    std::shared_ptr<Json const> payload; // null while pending; success and failures are terminal
};

struct PlayerCenterSettlement {
    std::shared_ptr<Json const> payload;
    ClientClock::time_point received{};
    ClientClock::time_point returnedToLobby{};
    ClientClock::time_point endingUntil{};
};

struct ClientSnapshot {
    bool joined = false, accepted = false, hudActive = false;
    std::uint32_t serverCapabilities = 0;
    std::string shopCatalogHash;
    int pingMs = -1, jitterMs = 0, tps100 = -1, mspt100 = -1;
    std::uint64_t screenRevision = 0, gunsmithRevision = 0, hostRevision = 0;
    std::uint64_t roomFeedbackSeq = 0, purchaseResultSeq = 0;
    ClientClock::time_point roomFeedbackReceived{}, purchaseResultReceived{};
    net::ScreenKind screen = net::ScreenKind::CloseAll;
    Json context = Json::object();
    Json rooms, waiting, host, lobby, roomFeedback, admin;
    Json gunsmith, shop, inventory, purchaseResult;
    HudSnapshot hud;
    std::deque<KillFeedLine> feed;
    ClientClock::time_point feedShiftAt{};
    ScoreboardSnapshot scoreboard;
    HitMarker hit;
    std::deque<CombatEvent> combat;
    std::uint64_t connectionEpoch = 0;
    std::map<std::string, PlayerCenterAnswer, std::less<>> playerCenter;
    PlayerCenterSettlement settlement;
};

class ClientNetSession {
  public:
    ClientNetSession();
    ~ClientNetSession();

    bool enable(std::string modVersion, bool taczPresent);
    void disable();
    void join();
    void exit();
    bool active() const;
    void syncCoverPolicy() const;
    void tick();
    [[nodiscard]] std::shared_ptr<ClientSnapshot const> snapshot() const;

    bool sendRoomAction(net::RoomActionType action, Json payload = Json::object());
    bool sendGunsmithAction(net::GunsmithActionType action, Json payload = Json::object());
    bool sendEconomyAction(net::EconomyActionType action, Json payload = Json::object());
    bool sendConfirmLeave(Json const& promptId);
    // Call only for a currently visible map; the game tick coalesces queued IDs.
    [[nodiscard]] std::optional<Json> mapPresentation(net::MapPresentationScope scope, std::string_view id,
                                                      std::optional<std::uint64_t> revision = std::nullopt);
    void invalidateMapPresentation();
    bool requestLocalCover(std::string_view sha256);
    // Each kind permits only its newest outstanding request. The returned opaque ID binds the snapshot answer.
    [[nodiscard]] std::optional<std::string> requestPlayerCenter(std::string_view kind, Json filters = Json::object());

  private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace gamemod_tacz::client
