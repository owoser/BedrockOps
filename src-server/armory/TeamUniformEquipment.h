#pragma once

#include "room/TeamUniformPolicy.h"

class Player;

namespace gamemod_tacz::team_uniform {

// Only replace BO pieces or write into empty armor slots. Return false if a desired
// piece could not be prepared so the room can retry. Never touch loadout contents.
[[nodiscard]] bool reconcileEquipment(Player& player, std::optional<Uniform> const& desired);
// Exit/reconnect backstop: remove only explicitly marked BO pieces, including any
// transient inventory location where an interrupted session could have left them.
void clearTransientEquipment(Player& player);

} // namespace gamemod_tacz::team_uniform
