#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class Level;
class Player;

namespace gamemod_tacz {

struct NameTagConfig;

// Server thread only. Call tick after Room/Bot/Spectate/Setup have settled for the
// tick; forget before releasing disconnected actors; reset before facade shutdown.
class NameTagManager {
public:
    static NameTagManager& getInstance();

    void tick(Level& level, std::uint64_t tick, NameTagConfig const& config,
              std::function<bool(std::string const&)> const& isInSetup);
    void onEffectiveDamage(Player const& attacker, Player const& victim, std::uint64_t tick);
    void forget(Player const& player);
    void reset();

private:
    NameTagManager();
    ~NameTagManager();
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace gamemod_tacz
