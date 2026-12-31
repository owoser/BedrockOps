#include "armory/TeamUniformEquipment.h"

#include "armory/TaczNbtCodec.h"
#include "mc/deps/shared_types/legacy/actor/ArmorSlot.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/actor/player/PlayerUISlot.h"
#include "mc/world/item/ItemStack.h"

namespace gamemod_tacz::team_uniform {
namespace {
using ArmorSlot = SharedTypes::Legacy::ArmorSlot;
constexpr std::array kArmorSlots{ArmorSlot::Head, ArmorSlot::Torso, ArmorSlot::Legs, ArmorSlot::Feet};
static_assert(kArmorSlots.size() == kLeatherItems.size());
} // namespace

bool reconcileEquipment(Player& player, std::optional<Uniform> const& desired) {
    bool changed = false;
    bool ready = true;
    for (std::size_t i = 0; i < kArmorSlots.size(); ++i) {
        auto const slot = kArmorSlots[i];
        auto const& current = player.getArmor(slot);
        bool const owned = TaczNbtCodec::isTeamUniformItem(current);
        if (!desired || i >= desired->pieces) {
            if (!owned) continue;
            player.setArmor(slot, ItemStack::EMPTY_ITEM());
        } else {
            // Live configuration edits must not destroy real gear or touch other slots.
            if (!current.isNull() && !owned) continue;
            if (TaczNbtCodec::matchesTeamUniformPiece(current, kLeatherItems[i], desired->rgb)) continue;
            auto next = TaczNbtCodec::createTeamUniformPiece(kLeatherItems[i], desired->rgb);
            if (next.isNull()) {
                ready = false;
                if (!owned) continue;
                // Do not leave a stale color on a team switch if construction fails.
                player.setArmor(slot, ItemStack::EMPTY_ITEM());
            } else {
                player.setArmor(slot, next);
            }
        }
        changed = true;
    }
    if (changed) player.refreshInventory();
    return ready;
}

void clearTransientEquipment(Player& player) {
    auto const& empty = ItemStack::EMPTY_ITEM();
    bool changed = false;
    for (auto slot : kArmorSlots) {
        if (!TaczNbtCodec::isTeamUniformItem(player.getArmor(slot))) continue;
        player.setArmor(slot, empty);
        changed = true;
    }
    auto& inventory = player.getInventory();
    auto const inventorySize = inventory.getContainerSize();
    for (int slot = 0; slot < inventorySize; ++slot) {
        if (!TaczNbtCodec::isTeamUniformItem(inventory.getItem(slot))) continue;
        inventory.setItem(slot, empty);
        changed = true;
    }
    if (TaczNbtCodec::isTeamUniformItem(player.getOffhandSlot())) {
        player.setOffhandSlot(empty);
        changed = true;
    }
    auto clearUiSlot = [&](PlayerUISlot slot) {
        if (!TaczNbtCodec::isTeamUniformItem(player.mPlayerUIContainer->getItem(static_cast<int>(slot)))) return;
        player.setPlayerUIItem(slot, empty, false);
        changed = true;
    };
    clearUiSlot(PlayerUISlot::CursorSelected);
    for (int slot = static_cast<int>(PlayerUISlot::Crafting2x2Input1);
         slot <= static_cast<int>(PlayerUISlot::Crafting2x2Input4); ++slot) {
        clearUiSlot(static_cast<PlayerUISlot>(slot));
    }
    if (changed) player.refreshInventory();
}

} // namespace gamemod_tacz::team_uniform
