#pragma once
#include "integration/ThrowStock.h"
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <nlohmann/json_fwd.hpp>

class Player;
namespace gamemod_tacz {
class Room;
struct RoomPlayer;
namespace throws {
bool available();
bool ready(Player&);
bool known(std::string const& itemId);
bool obscured(Player& viewer, Player& target);
bool visibilityObscured(Player& viewer, Player& target);

enum class FlashStatus { Sampled, NotFound, Unavailable, Invalid };
struct VisualFlash {
    FlashStatus status = FlashStatus::Unavailable;
    float intensity{};
    uint32_t holdRemaining{};
    uint32_t recoverRemaining{};
    uint32_t revision{};
};
[[nodiscard]] VisualFlash visualFlash(Player& viewer);

std::string damageItem(Player& target, Player* source);
class Match {
    struct Member {
        int64_t actor{};
        unsigned flags{};
        uint64_t spent{}, nextSwitch{};
        std::vector<Stock> items;
        int rewards{};
        bool initialized{}, pending{}, placed{}, spectator{}, settling{};
    };
    uint64_t scope{};
    bool disabled{};
    std::unordered_map<std::string, Member> members;
    Member* bind(Player&, std::string const&, bool spectator);
    void disable(char const* reason);
    bool configure(Member&, unsigned team, unsigned flags);
    bool sync(Player&, Member&, uint64_t consumed);
    static void applyReward(Member&);
    void show(Player&, Member&);
public:
    Match() = default;
    Match(Match const&) = delete;
    Match& operator=(Match const&) = delete;
    ~Match();
    void reset();
    void start();
    bool failed() const { return disabled; }
    bool active() const { return scope != 0; }
    void leave(std::string const& uuid);
    void watch(Player&, std::string const&);
    void deploy(Player&, RoomPlayer const&, Room const&, bool fresh);
    void update(Player&, RoomPlayer const&, Room&, uint64_t tick, bool cycle = false);
    void down(Player&, RoomPlayer const&);
    void settleDeath(Player&, RoomPlayer const&, bool spectating);
    void reward(Player&, RoomPlayer const&);
    void hud(nlohmann::json&, RoomPlayer const&) const;
};
}
}
