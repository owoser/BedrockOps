#pragma once

#include "bot/navigation/NavCore.h"
#include "core/Types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Level;
class SimulatedPlayer;

namespace gamemod_tacz::botnav {

// One room instance of a shared structure template. Local navigation cells are
// floor(world) - floor(bounds.min); goals and spawns are world-space points.
struct RoomRegistration {
    std::string roomId;
    std::string templateId;
    std::uint64_t templateGeneration = 1;
    std::uint64_t epoch = 0;
    ArenaBounds bounds{};
    std::vector<Location> goals;
    std::vector<Location> spawns;
};

class BotNavigation {
public:
    static BotNavigation& getInstance();

    BotNavigation(BotNavigation const&) = delete;
    BotNavigation& operator=(BotNavigation const&) = delete;
    BotNavigation(BotNavigation&&) = delete;
    BotNavigation& operator=(BotNavigation&&) = delete;

    // Main thread only. Bounds must be enabled; the template graph is sampled
    // lazily over bounded tick slices and shared by (templateId, templateGeneration).
    bool registerRoom(RoomRegistration const& registration);
    bool setRoomEpoch(std::string_view roomId, std::uint64_t epoch);
    void clearRoom(std::string_view roomId);
    // Drops every cached generation of templateId. Affected rooms are invalidated
    // and will not rescan; register them again (or call rebuildTemplate) to recover.
    void clearTemplate(std::string_view templateId);
    // Drops the cache and rescans for the rooms still registered with templateId.
    void rebuildTemplate(std::string_view templateId);
    bool setDynamicBlocker(std::string_view roomId, int worldX, int worldY, int worldZ, bool blocked);
    void clearDynamicBlockers(std::string_view roomId);

    // Main thread only. Repeated calls for the same room/life/goal cell are
    // idempotent and keep the current path or in-flight job.
    bool move(
        SimulatedPlayer& sim,
        std::string_view roomId,
        std::string_view uuid,
        std::uint64_t spawnTick,
        Location goal,
        float speed,
        std::uint64_t tick
    );
    void stop(std::string_view uuid, std::uint64_t tick);
    void forget(std::string_view uuid);

    // Main thread driver. Bounded per call: result application, graph sampling
    // slices, bot directives, native navigation calls and path job admission.
    void tick(Level& level, std::uint64_t tick, int budgetMs);

    // stuckRecovery=false turns stuck/deadlock straight into a failed bot;
    // reducedLoad=true lowers A* exploration, sampling and native call budgets.
    void configure(bool stuckRecovery, bool reducedLoad);
    void shutdown();

    TemplateInfo inspectTemplate(std::string_view templateId) const;
    std::vector<TemplateInfo> listTemplates() const;
    RoomInfo inspectRoom(std::string_view roomId) const;
    std::vector<RoomInfo> listRooms() const;
    NavigationStats stats() const;
    BotSnapshot inspectBot(std::string_view uuid) const;
    bool templateReady(std::string_view templateId) const;
    bool templateReady(std::string_view templateId, std::uint64_t generation) const;
    bool roomReady(std::string_view roomId) const;
    bool roomInvalidated(std::string_view roomId) const;

private:
    BotNavigation();
    ~BotNavigation();

    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace gamemod_tacz::botnav
