#pragma once

#include <sgpk/SgpkFormat.h>

#include <vector>

class BlockActor;
class CompoundTag;
class SaveContext;

namespace gamemod_tacz::arena_container {

enum class EmbeddedItemsPolicy { Legacy, Structured, Omit };

[[nodiscard]] constexpr EmbeddedItemsPolicy embeddedItemsPolicy(bool include, bool hasItemsSection) noexcept {
    if (!include) return EmbeddedItemsPolicy::Omit;
    return hasItemsSection ? EmbeddedItemsPolicy::Structured : EmbeddedItemsPolicy::Legacy;
}

[[nodiscard]] constexpr bool keepEmbeddedItems(EmbeddedItemsPolicy policy, bool physicalInventory) noexcept {
    return policy == EmbeddedItemsPolicy::Legacy || (policy == EmbeddedItemsPolicy::Structured && !physicalInventory);
}

// Each engine block actor owns only its physical slots, even in a paired chest.
[[nodiscard]] bool hasSlots(BlockActor const& actor);
[[nodiscard]] std::vector<sgpk::ItemData> capture(BlockActor const& actor, CompoundTag const& nbt, SaveContext const& save);
// Remove alternate item-bearing BE fields and deferred loot. Non-inventory metadata remains.
void stripEmbeddedItems(CompoundTag& nbt);
[[nodiscard]] bool hasInventoryFields(CompoundTag const& nbt);
[[nodiscard]] bool hasEmbeddedItems(CompoundTag const& nbt);
void verifyNativeSlots(BlockActor const& actor, CompoundTag const& nbt);
void replaceItems(BlockActor& actor, std::vector<sgpk::ItemData> const& items);
void drain(BlockActor& actor);

} // namespace gamemod_tacz::arena_container
