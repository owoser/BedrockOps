#include "arena/ContainerCodec.h"

#include "mc/deps/nbt/CompoundTag.h"
#include "mc/deps/nbt/ListTag.h"
#include "mc/world/Container.h"
#include "mc/world/DataDrivenBlockContainer.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/component/ContainerBlockActorComponent.h"
#include "mc/world/level/block/actor/component/IVanillaMainBlockActorComponent.h"

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <string_view>

namespace gamemod_tacz::arena_container {
namespace {
constexpr std::uint16_t kUnknownDamage = 0xffff;

// ChestBlockActor's virtual slots can address its peer. Use the installed SDK's
// declared FillingContainer storage, one physical actor at a time. Never guess
// half ordering from facing, edit origin, or which half happens to load first.
auto* chestSlots(BlockActor const& actor) {
    return actor.getType() == BlockActorType::Chest ? &static_cast<ChestBlockActor const&>(actor).mItems.get() : nullptr;
}
auto* chestSlots(BlockActor& actor) {
    return actor.getType() == BlockActorType::Chest ? &static_cast<ChestBlockActor&>(actor).mItems.get() : nullptr;
}

template <class Actor>
auto* container(Actor& actor) {
    auto* main = actor._getMainComponent();
    auto* slots = main ? main->getContainer() : nullptr;
    if (!slots && actor.mContainer.get()) slots = actor.mContainer->mContainer.get();
    return slots;
}

std::size_t slotCount(BlockActor const& actor) {
    auto const* chest = chestSlots(actor);
    auto const* slots = chest ? nullptr : container(actor);
    auto const count = chest ? chest->size() : (slots ? static_cast<std::size_t>((std::max)(0, slots->getContainerSize())) : 0);
    if (count > 256 || (chest && count != 27)) throw std::runtime_error("unsupported physical container capacity");
    return count;
}

ItemStack const& getItem(BlockActor const& actor, std::size_t slot) {
    if (auto const* chest = chestSlots(actor)) return chest->at(slot);
    return container(actor)->getItem(static_cast<int>(slot));
}

void setItem(BlockActor& actor, std::size_t slot, ItemStack const& item) {
    if (auto* chest = chestSlots(actor)) {
        chest->at(slot) = item;
    } else {
        container(actor)->setItem(static_cast<int>(slot), item);
    }
}

bool isItemCompound(CompoundTag const& tag) {
    return tag.contains("Name", Tag::Type::String) && tag.contains("Count", Tag::Type::Byte);
}

bool isLootKey(std::string_view key) {
    return key == "LootTable" || key == "LootTableSeed" || key == "loot_table" || key == "loot_table_seed";
}

bool isInventoryKey(std::string_view key) { return key == "Items" || key == "items" || key == "Inventory"; }

bool hasItemValue(Tag const& tag) {
    if (tag.getId() == Tag::Type::Compound) {
        auto const& compound = static_cast<CompoundTag const&>(tag);
        if (isItemCompound(compound)) return static_cast<unsigned char>(compound.at("Count")) != 0;
        for (auto const& [key, value] : compound) if (hasItemValue(value.get())) return true;
    } else if (tag.getId() == Tag::Type::List) {
        for (auto const& entry : static_cast<ListTag const&>(tag)) if (entry && hasItemValue(*entry)) return true;
    }
    return false;
}

// Remove native item compounds wherever embedded, including named one-stack BE
// fields such as Item, RecordItem and book and data-driven nested inventories.
// Erasing from a list must not shift unrelated indices; positional item lists are
// erased as a whole, others keep a blank compound in the original record slot.
void strip(Tag& tag) {
    if (tag.getId() == Tag::Type::Compound) {
        auto& compound = static_cast<CompoundTag&>(tag);
        std::vector<std::string> erase;
        for (auto& [key, value] : compound) {
            auto& child = value.get();
            if (isLootKey(key) || isInventoryKey(key)
                || (child.getId() == Tag::Type::Compound && isItemCompound(static_cast<CompoundTag const&>(child)))) {
                erase.emplace_back(key);
            } else strip(child);
        }
        for (auto const& key : erase) compound.erase(key);
    } else if (tag.getId() == Tag::Type::List) {
        for (auto& entry : static_cast<ListTag&>(tag)) {
            if (!entry) continue;
            if (entry->getId() == Tag::Type::Compound && isItemCompound(static_cast<CompoundTag const&>(*entry))) {
                static_cast<CompoundTag&>(*entry) = CompoundTag{};
            } else strip(*entry);
        }
    }
}

std::uint16_t damageFrom(CompoundTag const& tag) {
    if (!tag.contains("Damage")) return kUnknownDamage;
    if (!tag.contains("Damage", Tag::Type::Short)) throw std::runtime_error("invalid native item Damage tag");
    return static_cast<std::uint16_t>(static_cast<short>(tag.at("Damage")));
}

ItemStack decode(sgpk::ItemData const& item) {
    CompoundTag stack;
    if (!item.data.empty()) {
        auto nbt = CompoundTag::fromBinaryNbt({reinterpret_cast<char const*>(item.data.data()), item.data.size()}, true);
        if (!nbt) throw std::runtime_error("invalid little-endian structured item NBT");
        if (nbt->contains("Name") || nbt->contains("Count") || nbt->contains("Slot")) {
            stack = std::move(*nbt);
            if (!isItemCompound(stack) || static_cast<std::string_view>(stack.at("Name")) != item.id
                || static_cast<unsigned char>(stack.at("Count")) != item.count
                || (stack.contains("Slot") && (!stack.contains("Slot", Tag::Type::Byte)
                    || static_cast<unsigned char>(stack.at("Slot")) != item.slot))
                || (item.damage != kUnknownDamage && damageFrom(stack) != item.damage)) {
                throw std::runtime_error("structured item fields disagree with native item NBT");
            }
            stack.erase("Slot");
        } else {
            // Bedrock native auxiliary-only payload: keep the entire original
            // compound as the item's `tag`; do not project a whitelist of keys.
            stack.putCompound("tag", std::move(*nbt));
        }
    }
    if (!stack.contains("Name")) {
        stack.putString("Name", item.id);
        stack.putByte("Count", static_cast<unsigned char>(item.count));
        stack.putShort("Damage", item.damage == kUnknownDamage ? 0 : std::bit_cast<short>(item.damage));
    }
    auto value = ItemStack::fromTag(stack);
    if (value.isNull() || value.getTypeName() != item.id || value.mCount != item.count
        || item.count > value.getMaxStackSize()) {
        throw std::runtime_error("structured item could not be restored with its exact identity and count: " + item.id);
    }
    return value;
}
} // namespace

bool hasSlots(BlockActor const& actor) { return slotCount(actor) != 0; }

std::vector<sgpk::ItemData> capture(BlockActor const& actor, CompoundTag const& nbt, SaveContext const& save) {
    auto const count = slotCount(actor);
    std::array<CompoundTag const*, 256> rawBySlot{};
    if (nbt.contains("Items")) {
        if (!nbt.contains("Items", Tag::Type::List)) throw std::runtime_error("container has a non-list native Items field");
        for (auto const& raw : nbt.at("Items").get<ListTag>()) {
            if (!raw || raw->getId() != Tag::Type::Compound) throw std::runtime_error("container has a non-compound native Item entry");
            auto const& tag = static_cast<CompoundTag const&>(*raw);
            if (!isItemCompound(tag)) throw std::runtime_error("container has an invalid native Item entry");
            if (static_cast<unsigned char>(tag.at("Count")) == 0) continue;
            if (!tag.contains("Slot", Tag::Type::Byte)) throw std::runtime_error("container item has no exact native slot");
            auto const slot = static_cast<unsigned char>(tag.at("Slot"));
            if (slot >= count || rawBySlot[slot]) throw std::runtime_error("container has an out-of-range or duplicate native slot");
            rawBySlot[slot] = &tag;
        }
    }
    std::vector<sgpk::ItemData> result;
    for (std::size_t index = 0; index < count; ++index) {
        auto const& stack = getItem(actor, index);
        if (stack.isNull() || !stack.mCount) {
            if (rawBySlot[index]) throw std::runtime_error("native save contains an item outside its physical slot");
            continue;
        }
        if (stack.mCount > stack.getMaxStackSize()) throw std::runtime_error("native item exceeds the live stack limit");
        auto const owned = rawBySlot[index] ? nullptr : stack.save(save);
        auto const* tag = rawBySlot[index] ? rawBySlot[index] : owned.get();
        if (!tag || !isItemCompound(*tag) || static_cast<std::string_view>(tag->at("Name")) != stack.getTypeName()
            || static_cast<unsigned char>(tag->at("Count")) != stack.mCount) {
            throw std::runtime_error("cannot capture the exact native item stack");
        }
        auto const nbtBytes = tag->toBinaryNbt(true);
        result.push_back({static_cast<std::uint32_t>(index), stack.getTypeName(), stack.mCount, damageFrom(*tag),
                          {nbtBytes.begin(), nbtBytes.end()}});
    }
    return result;
}

void stripEmbeddedItems(CompoundTag& nbt) { strip(nbt); }

bool hasInventoryFields(CompoundTag const& nbt) {
    return std::ranges::any_of(nbt, [](auto const& entry) {
        return isInventoryKey(entry.first) || isLootKey(entry.first);
    });
}

bool hasEmbeddedItems(CompoundTag const& nbt) { return hasItemValue(nbt); }

void verifyNativeSlots(BlockActor const& actor, CompoundTag const& nbt) {
    if (!nbt.contains("Items") || !hasSlots(actor)) return;
    if (!nbt.contains("Items", Tag::Type::List)) throw std::runtime_error("legacy container has invalid Items list");
    std::array<bool, 256> seen{};
    auto const count = slotCount(actor);
    for (auto const& raw : nbt.at("Items").get<ListTag>()) {
        if (!raw || raw->getId() != Tag::Type::Compound) throw std::runtime_error("invalid legacy item compound");
        auto const& tag = static_cast<CompoundTag const&>(*raw);
        if (!isItemCompound(tag)) throw std::runtime_error("invalid legacy item identity");
        auto const amount = static_cast<unsigned char>(tag.at("Count"));
        if (amount == 0) continue;
        if (!tag.contains("Slot", Tag::Type::Byte)) throw std::runtime_error("legacy item has no physical slot");
        auto const slot = static_cast<unsigned char>(tag.at("Slot"));
        if (slot >= count || seen[slot]) throw std::runtime_error("legacy item has an invalid or duplicate physical slot");
        seen[slot] = true;
        auto const& item = getItem(actor, slot);
        if (item.isNull() || item.mCount != amount || item.getTypeName() != static_cast<std::string_view>(tag.at("Name"))) {
            throw std::runtime_error("engine dropped or moved a legacy item during BE restoration");
        }
    }
}

void drain(BlockActor& actor) {
    auto const count = slotCount(actor);
    for (std::size_t slot = 0; slot < count; ++slot) {
        auto const& item = getItem(actor, slot);
        if (item.isNull() || !item.mCount) continue;
        if (chestSlots(actor)) setItem(actor, slot, ItemStack::EMPTY_ITEM());
        else container(actor)->removeItem(static_cast<int>(slot), item.mCount);
        auto const& after = getItem(actor, slot);
        if (!after.isNull() && after.mCount) throw std::runtime_error("arena container did not drain its physical slot");
    }
}

void replaceItems(BlockActor& actor, std::vector<sgpk::ItemData> const& items) {
    auto const count = slotCount(actor);
    if (!count) throw std::runtime_error("structured Items target is not a usable container");
    std::vector<std::pair<std::size_t, ItemStack>> decoded;
    std::array<bool, 256> seen{};
    decoded.reserve(items.size());
    auto const* slots = chestSlots(actor) ? nullptr : container(actor);
    for (auto const& item : items) {
        if (item.slot >= count || seen[item.slot] || item.count == 0 || item.count > 255
            || (slots && item.count > slots->getMaxStackSize())) {
            throw std::runtime_error("structured Items contains an invalid, duplicate or unrepresentable physical slot/count");
        }
        seen[item.slot] = true;
        decoded.emplace_back(item.slot, decode(item));
    }
    drain(actor);
    for (auto const& [slot, item] : decoded) {
        setItem(actor, slot, item);
        auto const& live = getItem(actor, slot);
        if (live.mCount != item.mCount || !live.sameItemAndAuxAndBlockData(item) || !(live == item)) {
            throw std::runtime_error("arena container modified the restored item or its exact slot");
        }
    }
}

} // namespace gamemod_tacz::arena_container
