#include "integration/TaczAdapter.h"
#include "mc/world/actor/player/Inventory.h"

#include "armory/ArmoryManager.h"
#include "armory/TaczNbtCodec.h"
#include "armory/TaczPackCatalog.h"
#include "core/Config.h"
#include "integration/TaczGateway.h"

#include "mc/world/Container.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/actor/BlockActorType.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/component/IVanillaMainBlockActorComponent.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/dimension/DimensionType.h"

#include <algorithm>
#include <utility>

namespace gamemod_tacz::TaczAdapter {

namespace {

void appendContainerItems(Container const& container, std::vector<ItemStack>& outItems) {
    int const size = container.getContainerSize();
    if (size <= 0) {
        return;
    }
    outItems.reserve(outItems.size() + static_cast<size_t>(size));
    for (int i = 0; i < size; ++i) {
        outItems.push_back(container.getItem(i).clone());
    }
}

} // namespace

bool isTaczLoaded() { return TaczGateway::isTaczLoaded(); }

WeaponIdentity resolveWeaponIdentity(Player const& attacker) {
    ItemStack const& held = attacker.getSelectedItem();
    if (held.isNull()) return {{}, "空手"};
    auto gunId = TaczGateway::getGunId(held);
    if (gunId.empty()) {
        if (auto meta = TaczNbtCodec::extractGunMeta(held)) gunId = std::move(meta->gunId);
    }
    std::string displayName;
    if (!gunId.empty()) {
        auto const& armory = ArmoryManager::getInstance();
        if (auto item = armory.findItemByTaczEntityId(ArmoryCategory::Primary, gunId);
            item && !item->displayName.empty()) {
            displayName = item->displayName;
        } else if (auto item = armory.findItemByTaczEntityId(ArmoryCategory::Secondary, gunId);
                   item && !item->displayName.empty()) {
            displayName = item->displayName;
        } else if (auto item = armory.findItemByTaczEntityId(ArmoryCategory::Heavy, gunId);
                   item && !item->displayName.empty()) {
            displayName = item->displayName;
        }
        if (displayName.empty()) displayName = held.getCustomName();
        if (displayName.empty()) displayName = TaczGateway::resolveGunDisplayName(gunId);
        if (displayName.empty()) displayName = gunId;
    } else {
        displayName = held.getCustomName();
        if (displayName.empty()) displayName = held.getDescriptionName();
        if (displayName.empty()) displayName = held.getTypeName();
        if (displayName.empty()) displayName = "未知武器";
    }
    return {std::move(gunId), std::move(displayName)};
}

std::string resolveWeaponDisplayName(Player const& attacker) { return resolveWeaponIdentity(attacker).displayName; }

AmmoReward resolveMagazineReward(Player const& shooter) {
    ItemStack const& held = shooter.getSelectedItem();
    auto id = TaczNbtCodec::readCustomTag(held, "BOWeapon");
    if (!id || id->empty()) return {};
    return {std::move(*id), TaczGateway::queryEffectiveMaxAmmo(held)};
}

int giveBonusMagOnKill(Player& killer, AmmoReward const& reward, bool heavyOnly) {
    if (reward.weaponInstance.empty() || reward.rounds <= 0) return 0;
    auto& inv = killer.getInventory();
    for (int slot = heavyOnly ? 3 : 0; slot < (heavyOnly ? 4 : 2); ++slot) {
        auto const& held = inv.getItem(slot);
        if (TaczNbtCodec::readCustomTag(held, "BOWeapon") != reward.weaponInstance) continue;
        ItemStack updated(held);
        int const added = TaczGateway::rewardReserve(updated, reward.rounds);
        if (added > 0) {
            inv.setItem(slot, updated);
            killer.refreshInventory();
        }
        return added;
    }
    return 0;
}

std::vector<ItemStack> readChestContents(Level& level, BlockLocation const& loc, std::string& outError) {
    outError.clear();
    std::vector<ItemStack> items;

    auto dim = level.getDimension(DimensionType{loc.dimension}).lock();
    if (!dim) {
        outError = "维度未加载或无效: " + std::to_string(loc.dimension);
        return items;
    }

    BlockSource& bs = dim->getBlockSourceFromMainChunkSource();
    BlockActor*  ba = bs.getBlockEntity(BlockPos{loc.x, loc.y, loc.z});
    if (!ba) {
        outError = "目标坐标处没有容器方块实体";
        return items;
    }

    auto*      main      = ba->_getMainComponent();
    Container* container = main ? main->getContainer() : nullptr;
    if (!container) {
        outError = "目标方块实体没有可读取的容器组件";
        return items;
    }

    int const primarySize = container->getContainerSize();
    if (primarySize <= 0) {
        outError = "目标容器容量为空";
        return items;
    }

    appendContainerItems(*container, items);

    // Handle Bedrock double chest pairing (27-slot single half paired with a second ChestBlockActor).
    if (ba->getType() == BlockActorType::Chest && primarySize == 27) {
        auto*            chest  = static_cast<ChestBlockActor*>(ba);
        ChestBlockActor* paired = chest->mLargeChestPaired;
        if (paired != nullptr && paired != chest) {
            auto*      pairedMain      = paired->_getMainComponent();
            Container* pairedContainer = pairedMain ? pairedMain->getContainer() : nullptr;
            if (pairedContainer != nullptr && pairedContainer != container) {
                appendContainerItems(*pairedContainer, items);
            }
        }
    }

    return items;
}

} // namespace gamemod_tacz::TaczAdapter
