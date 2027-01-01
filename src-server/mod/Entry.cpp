#include "mod/Entry.h"
#include "LoaderCompatibility.h"
#include "ll/api/Versions.h"

#include "admin/AdminFormMenu.h"
#include "admin/ProductAdmin.h"
#include "arena/GracefulShutdown.h"
#include "arena/MapCoverStore.h"
#include "covers/CoverValidation.h"
#include "arena/PlayerStateReconciler.h"
#include "armory/ArmoryManager.h"
#include "armory/LoadoutPreviewRules.h"
#include "armory/TaczNbtCodec.h"
#include "armory/TaczPackCatalog.h"
#include "armory/ThrowableDefaults.h"
#include "armory/WeaponProgression.h"
#include "armory/WhitelistAuditor.h"
#include "bot/BotManager.h"
#include "bot/BotTelemetry.h"
#include "bot/navigation/BotNavigation.h"
#include "bot/notice/BotNotices.h"
#include "combat/ArenaProtector.h"
#include "combat/CombatEngine.h"
#include "command/GameCommand.h"
#include "core/Config.h"
#include "core/I18n.h"
#include "core/Logger.h"
#include "economy/EconomyService.h"
#include "integration/HologramLibFacade.h"
#include "integration/TaczGateway.h"
#include "integration/ThrowBridge.h"
#include "items/FunctionalItems.h"
#include "nametags/NameTagManager.h"
#include "net/ServerNetGateway.h"
#include "net/ProtocolVersion.h"
#include "room/RoomManager.h"
#include "setup/SetupSession.h"
#include "spectate/SpectateManager.h"
#include "storage/SqliteDb.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerDestroyBlockEvent.h"
#include "ll/api/event/player/PlayerDisconnectEvent.h"
#include "ll/api/event/player/PlayerInteractBlockEvent.h"
#include "ll/api/event/player/PlayerJoinEvent.h"
#include "ll/api/event/player/PlayerSwingEvent.h"
#include "ll/api/event/player/PlayerUseItemEvent.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/Bedrock.h"
#include "mc/platform/UUID.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/ItemLockMode.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/deps/nbt/Tag.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/GameType.h"
#include "mc/world/phys/HitResult.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gamemod_tacz {
namespace {
using namespace net;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using economy::EconomyService;
using economy::PurchaseResult;
RoomManager& rooms() { return RoomManager::getInstance(); }
ServerNetGateway& gateway() { return ServerNetGateway::getInstance(); }
ArmoryManager& armory() { return ArmoryManager::getInstance(); }
SetupSessionManager& setup() { return SetupSessionManager::getInstance(); }
EconomyService& economyService() { return EconomyService::getInstance(); }
GracefulShutdown* activeShutdown = nullptr;
GracefulShutdown::Callbacks stopCallbacks;

Level* currentLevel() {
    auto level = ll::service::getLevel();
    return level ? &*level : nullptr;
}
std::string playerText(Player const& player, std::string_view key) { return i18n::tr(key, i18n::playerLocale(player)); }
bool isWaiting(RoomState state) { return state == RoomState::Waiting || state == RoomState::Preparing; }
std::string playerUuid(Player const& player) { return player.getUuid().asString(); }
json gunsmithDto(GunsmithAttachmentDto const& v, std::string_view armoryId = {}) {
    json data{{"attachmentId", v.attachmentId}, {"slotType", v.slotType}, {"displayName", v.displayName},
              {"unlocked", v.unlocked}, {"price", v.price}, {"currency", v.currency}, {"isOem", v.isOem}};
    if (!armoryId.empty()) data["armoryId"] = armoryId;
    return data;
}
json gunsmithDto(GunsmithWeaponDto const& v, std::string_view armoryId, std::string_view currency) {
    return {{"gunId", v.gunId}, {"displayName", v.displayName}, {"category", v.category}, {"caliber", v.caliber},
            {"unlocked", v.unlocked}, {"modifiable", v.modifiable}, {"price", v.price}, {"currency", currency},
            {"armoryId", armoryId}, {"compatibleAttachmentIds", v.compatibleAttachmentIds}, {"oemAttachmentIds", v.oemAttachmentIds}};
}
json gunsmithDto(GunsmithLoadoutSlotDto const& v) {
    return {{"slotIndex", v.slotIndex}, {"name", v.name}, {"primaryGunId", v.primaryGunId}, {"secondaryGunId", v.secondaryGunId},
            {"meleeId", v.meleeId}, {"tacticalId", v.tacticalId}, {"tacticalId2", v.tacticalId2}, {"heavyGunId", v.heavyGunId},
            {"primaryAttachments", v.primaryAttachments},
            {"secondaryAttachments", v.secondaryAttachments}, {"isActive", v.isActive}};
}

void sendFeedback(Player const& player, bool ok, std::string message = {},
                  RoomPasswordFailure failure = RoomPasswordFailure::None, std::string_view roomCode = {},
                  std::string_view roomId = {}) {
    if (message.empty() && !ok) message = playerText(player, "cmd.error.failed");
    json feedback{{"ok", ok}, {"message", std::move(message)}};
    if (failure != RoomPasswordFailure::None) {
        feedback["code"] = failure == RoomPasswordFailure::Required ? "password_required" : "password_incorrect";
        if (!roomCode.empty()) feedback["roomCode"] = roomCode;
        if (!roomId.empty()) feedback["roomId"] = roomId;
    }
    (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback, feedback);
}
json shopCatalogSnapshot() {
    return products::playerCatalogSnapshot();
}
void sendInventory(Player const& player) {
    if (auto const data = products::playerInventorySnapshot(playerUuid(player))) {
        (void)gateway().sendEconomySync(player, EconomySyncKind::WalletAndInventory, *data);
    }
}
std::unordered_set<std::string> ownership(std::string const& uuid) {
    std::unordered_set<std::string> result;
    if (auto state = economyService().exportClientSnapshot(uuid)) {
        for (auto const& item : state->at("ownerships")) result.insert(item.at("itemId").get<std::string>());
    }
    return result;
}
auto shopEntityResolver(std::vector<ArmoryItem> const& rows) {
    return [&rows](std::string_view id) { return resolveShopTaczEntityId(id, rows); };
}
std::string_view weaponTypeOf(TaczPackCatalog::Catalog const* pack, std::string_view entityId) {
    auto const* gun = pack && !entityId.empty() ? pack->gun(entityId) : nullptr;
    return gun ? std::string_view{gun->gunType} : std::string_view{};
}
void markInspectTag(CompoundTag& tag) {
    tag.putByte(std::string(TaczNbtCodec::kInspectTempKey), 1);
    tag.putByte(std::string(TaczNbtCodec::kItemLockKey), static_cast<uchar>(ItemLockMode::LockInInventory));
}
void markInspectStack(ItemStack& stack, bool markInstalled = false) {
    auto tags = stack.mUserData ? stack.mUserData->clone() : std::make_unique<CompoundTag>();
    markInspectTag(*tags);
    if (markInstalled) for (std::size_t i = 0; i < kAttachmentSlotCount; ++i) {
        auto const key = toNbtKey(static_cast<AttachmentSlot>(i));
        if (!tags->contains(key, Tag::Compound)) continue;
        auto& entry = (*tags)[key].get<CompoundTag>();
        if (entry.contains("tag", Tag::Compound)) markInspectTag(entry["tag"].get<CompoundTag>());
    }
    stack.setUserData(std::move(tags));
}
void emptyInspectMagazine(ItemStack& stack) {
    TaczGateway::setCurrentAmmoCount(stack, 0);
    auto tags = stack.mUserData->clone();
    tags->putByte("HasBulletInBarrel", 0);
    stack.setUserData(std::move(tags));
}
ArmoryItem const* armoryRow(std::vector<ArmoryItem> const& rows, std::string_view id, ArmoryCategory category) {
    auto const it = std::ranges::find_if(rows, [&](auto const& row) {
        return row.enabled && row.category == category && (row.id == id || (!row.taczEntityId.empty() && row.taczEntityId == id));
    });
    return it == rows.end() ? nullptr : &*it;
}
bool lobbyUtilityAccess(Player const& player) {
    return rooms().isPlayerInProtectedLobby(player)
        || (isOpPlayer(player) && !ConfigManager::getInstance().get().globalLobby.configured);
}
bool canUseDeployment(Room const* room, RoomPlayer const* member) {
    // SND also permits switching the next round's loadout, but never manual respawn.
    return room && (room->canRespawnControl(member) || (room->state() == RoomState::InGame
        && room->config().mode == GameModeType::SearchAndDestroy && member && !member->isBot && !member->alive));
}

bool supportsWorkshop(Player const& player, bool allowRespawnWait = true) {
    auto const uuid = playerUuid(player);
    if (setup().isInSetup(uuid) || SpectateManager::getInstance().isSpectating(uuid)) return false;
    if (auto* room = rooms().findPlayerRoom(uuid)) {
        auto const* member = room->findPlayer(uuid);
        return member && !member->isBot && (isWaiting(room->state()) || (allowRespawnWait && room->canRespawnControl(member)))
            && room->config().bounds.contains(playerLocation(player));
    }
    return lobbyUtilityAccess(player);
}
} // namespace

struct Entry::Impl {
    std::filesystem::path dataDir;
    SqliteDb db;
    std::unique_ptr<GracefulShutdown> shutdown;
    std::vector<ll::event::ListenerPtr> listeners;
    LeaveConfirmTracker leave;
    struct Inspect {
        std::string roomId;
        int loadoutSlot = 0;
        bool primary = true;
        std::string baseArmoryId;
        std::string gunId;
        std::array<std::string, kAttachmentSlotCount> lastSavedAttachments;
        bool allowModify = false;
        std::unordered_set<std::string> allowedAttachmentIds;
        std::vector<int> tempAttachmentSlots;
        ItemStack original;
        int originalSlot = 0;
    };
    struct PendingSetupUse {
        FunctionalItemKind kind;
        int dimension;
        uint64_t tick;
    };
    struct PendingTemplateSync {
        std::string id;
        uint64_t queuedTick;
    };
    std::unordered_map<std::string, Inspect> inspection;
    std::unordered_map<std::string, bool> knownOp;
    std::unordered_map<std::string, GameType> knownGameType;
    std::unordered_map<std::string, uint64_t> lastAction;
    struct AdminRevision { std::string token; std::string fingerprint; Clock::time_point expires; };
    std::unordered_map<std::string, AdminRevision> adminRevisions;
    std::unordered_map<std::string, PendingSetupUse> pendingSetupUses;
    std::vector<PendingTemplateSync> pendingTemplateSync;
    struct PendingCoverImport {
        std::string uuid;
        std::string templateId;
        std::uint64_t expectedRevision;
        std::string description;
        std::string requestId;
        bool fromForm;
        Clock::time_point expires;
        std::future<std::optional<std::string>> completion;
    };
    std::optional<PendingCoverImport> pendingCoverImport; // One bounded worker; revocation clears uuid, not the future.
    TeamAppearanceConfig appliedUniforms;
    BotSettings appliedBots;
    Clock::time_point nextNavMutation{};
    double previousMspt = 0;
    bool loaded = false;
    bool enabled = false;

    void installListeners();
    void clearPlayers(Level* level);
    void join(Player& player);
    void refreshOperatorStatus(Level& level, bool refreshOp);
    void open(Player& player, ScreenKind screen, std::string_view initialView = {});
    void lobby(Player& player);
    void sendAdminSnapshot(Player& player, json const& reply = json::object());
    void queryPlayerCenter(Player& player, json const& request);
    void refreshRoomAdmins(Level& level);
    [[nodiscard]] bool unlocked(ArmoryItem const& row, std::string const& uuid, economy::ShopCatalog const& shop,
                                std::unordered_set<std::string> const& owned, std::vector<ArmoryItem> const& rows) const;
    bool adminCommand(Player& player, json const& payload, bool fromForm = false);
    bool changeMapPresentation(Player& player, json const& payload, std::string const& requestId, bool fromForm);
    void finishMapPresentation(Player& player, std::string const& requestId, bool fromForm, bool ok, std::string const& message);
    void flushCoverImport(Level& level);
    std::optional<json> mapPresentation(Player& player, std::string_view scope, std::string const& id) const;
    void refreshAdmin(Player& player, bool catalogChanged, bool roomsChanged, bool sendActorSnapshot = true);
    void setupChanged(Player& player, json const& before);
    void flushSetupUses(Level& level);
    void refreshSavedTemplates(Level& level, uint64_t tick);
    void gunsmithSync(Player& player);
    void syncRoomLoadoutPreview(Player& player);
    void roomAction(Player& player, RoomActionType action, json const& payload);
    void gunsmithAction(Player& player, GunsmithActionType action, json const& payload);
    void economyAction(Player& player, EconomyActionType action, json const& payload);
    bool handleUtility(Player& player, ItemStack const& item, BlockPos const* pos = nullptr);
    bool promptLeave(Player& player);
    void syncInspectLoadout(Player& player, bool notifyOnChange);
    void restoreInspect(Player& player, bool sameState = true);
    bool allowAction(Player const& player) const;
};

bool Entry::Impl::allowAction(Player const& player) const {
    return enabled && shutdown && !shutdown->isShuttingDown() && !player.isSimulatedPlayer()
        && gateway().isHandshakeAccepted(playerUuid(player));
}

bool Entry::Impl::unlocked(ArmoryItem const& row, std::string const& uuid, economy::ShopCatalog const& shop,
                           std::unordered_set<std::string> const& owned, std::vector<ArmoryItem> const& rows) const {
    return armory_access::unlocked(row, shop, owned, shopEntityResolver(rows), [&](std::string_view id) {
        return db.hasWeaponUnlock(uuid, id);
    });
}

void Entry::Impl::syncInspectLoadout(Player& player, bool notifyOnChange) {
    auto const uuid = playerUuid(player);
    auto it = inspection.find(uuid);
    if (it == inspection.end() || !it->second.allowModify) return;
    auto& state = it->second;
    auto const& held = player.getInventory().getItem(0);
    if (!TaczNbtCodec::isInspectTemporary(held) || !TaczGateway::isGunItem(held)) return;
    auto const meta = TaczNbtCodec::extractGunMeta(held);
    if (!meta || meta->gunId != state.gunId || meta->attachmentIds == state.lastSavedAttachments) return;
    auto out = armory().getPlayerLoadout(uuid, state.loadoutSlot);
    if (!out) return;
    auto& weapon = state.primary ? out->primary : out->secondary;
    if (!weapon || weapon->baseArmoryId != state.baseArmoryId || weapon->gunId != state.gunId
        || weapon->attachments != state.lastSavedAttachments) return;
    auto const rows = armory().getAllItems();
    auto const* row = armoryRow(rows, state.baseArmoryId, state.primary ? ArmoryCategory::Primary : ArmoryCategory::Secondary);
    auto const shop = economyService().getCatalog();
    auto const own = ownership(uuid);
    if (!row || !row->allowModify || row->taczEntityId != state.gunId || !unlocked(*row, uuid, shop, own, rows)) return;
    auto const& cfg = ConfigManager::getInstance().get().tacz;
    auto const trusted = armory().trustedGunTemplateForLoadout(*out, state.primary);
    for (std::size_t i = 0; i < kAttachmentSlotCount; ++i) {
        auto const& id = meta->attachmentIds[i];
        if (id.empty()) continue;
        auto const slot = static_cast<AttachmentSlot>(i);
        if (WhitelistAuditor::isTrustedVirtualOemAttachment(*row, trusted, cfg, slot, id)) continue;
        auto const* part = armoryRow(rows, id, ArmoryCategory::Attachment);
        if (!state.allowedAttachmentIds.contains(id) || !part || part->attachmentSlot != slot
            || !unlocked(*part, uuid, shop, own, rows)) return;
    }
    auto audit = WhitelistAuditor::rebuildGunStack(*row, meta->attachmentIds, rows, cfg, trusted);
    if (!audit.ok) return;
    weapon->attachments = audit.meta.attachmentIds;
    weapon->fireMode = audit.meta.fireMode;
    weapon->bakedItemNbtB64 = std::move(audit.bakedItemNbtB64);
    if (!db.upsertLoadout(*out)) return;
    state.lastSavedAttachments = weapon->attachments;
    if (allowAction(player)) gunsmithSync(player);
    if (notifyOnChange) player.sendMessage("§a[基岩行动] " + playerText(player, "gunsmith.inspect.saved"));
}

void Entry::Impl::restoreInspect(Player& player, bool sameState) {
    auto const uuid = playerUuid(player);
    if (!inspection.contains(uuid)) return;
    try { syncInspectLoadout(player, false); }
    catch (std::exception const& error) { logger().warn("Gun inspection final save failed: {}", error.what()); }
    auto& inv = player.getInventory();
    auto const& state = inspection.at(uuid);
    TaczGateway::cancelReload(player);
    bool const previewInSlot = TaczNbtCodec::isInspectTemporary(inv.getItem(0));
    for (int slot = 0; slot < std::min(36, inv.getContainerSize()); ++slot) {
        if (TaczNbtCodec::isInspectTemporary(inv.getItem(slot))) inv.setItem(slot, ItemStack::EMPTY_ITEM());
    }
    if (sameState && previewInSlot && !state.original.isNull()) inv.setItem(0, state.original);
    if (sameState && player.getSelectedItemSlot() == 0) (void)player.setSelectedSlot(state.originalSlot);
    player.refreshInventory();
    inspection.erase(uuid);
}

void Entry::Impl::lobby(Player& player) { rooms().syncLobbySummary(player); }

void Entry::Impl::open(Player& player, ScreenKind screen, std::string_view initialView) {
    if (!allowAction(player)) return;
    auto const uuid = playerUuid(player);
    auto const* room = rooms().findPlayerRoom(uuid);
    auto const* member = room ? room->findPlayer(uuid) : nullptr;
    if (isInActiveMatch(room)) {
        switch (screen) {
        case ScreenKind::PlayerHub:
        case ScreenKind::RoomLobby:
        case ScreenKind::ArmoryShop:
        case ScreenKind::SupplyCenter:
        case ScreenKind::AdminPanel: return;
        default: break;
        }
    }
    if (screen == ScreenKind::AdminPanel && (room || !isOpPlayer(player))) return;
    if (screen == ScreenKind::WaitingHub && (!member || (!isWaiting(room->state()) && !canUseDeployment(room, member)))) return;
    if (screen == ScreenKind::HostConsole && (!member || !room->isHost(uuid))) return;
    if (screen == ScreenKind::Gunsmith && !supportsWorkshop(player)) return;

    restoreInspect(player);
    json context = json::object();
    if (screen == ScreenKind::AdminPanel) {
        adminRevisions.erase(uuid);
        AdminFormMenu::onPlayerDisconnect(player);
        sendAdminSnapshot(player);
    } else if (screen == ScreenKind::WaitingHub) {
        context = room->waitingSnapshot(uuid);
        (void)gateway().sendRoomState(player, RoomSyncKind::WaitingSnapshot, context);
        if (!initialView.empty() && isWaiting(room->state())) context["initialView"] = initialView;
        syncRoomLoadoutPreview(player);
    } else if (screen == ScreenKind::HostConsole) {
        context = room->hostConfig();
        (void)gateway().sendRoomState(player, RoomSyncKind::HostConfigSnapshot, context);
    } else if (screen == ScreenKind::PlayerHub) lobby(player);
    else if (screen == ScreenKind::RoomLobby) {
        (void)gateway().sendRoomState(player, RoomSyncKind::RoomList, rooms().roomListSnapshot());
    } else if (screen == ScreenKind::Gunsmith) {
        gunsmithSync(player);
    } else if (screen == ScreenKind::ArmoryShop || screen == ScreenKind::SupplyCenter) {
        (void)gateway().sendEconomySync(player, EconomySyncKind::ShopCatalog, shopCatalogSnapshot());
        sendInventory(player);
    }
    (void)gateway().sendOpenScreen(player, screen, context);
}

void Entry::Impl::join(Player& player) {
    if (player.isSimulatedPlayer()) return;
    if (shutdown->isRejectingNewConnections()) {
        gateway().disconnectWithReason(player, playerText(player, "cmd.gamestop.reject_login"));
        return;
    }
    auto const uuid = playerUuid(player);
    bool const op = isOpPlayer(player);
    knownOp.insert_or_assign(uuid, op);
    auto& inv = player.getInventory();
    bool cleaned = false;
    for (int slot = 0; slot < std::min(36, inv.getContainerSize()); ++slot) if (TaczNbtCodec::isInspectTemporary(inv.getItem(slot))) {
        inv.setItem(slot, ItemStack::EMPTY_ITEM());
        cleaned = true;
    }
    if (cleaned) player.refreshInventory();
    gateway().onPlayerJoin(player, rooms().currentTick());
    auto const& config = ConfigManager::getInstance().get();
    bool const skipReset = op && (setup().isInSetup(uuid)
        || player.getPlayerGameType() == GameType::Creative || player.isCreative());
    PlayerStateReconciler::reconcileOnJoin(player, config.globalLobby.spawn, skipReset,
        [op](Player& p) { equipLobbyHotbar(p, op); });
    GameType const nowType = player.getPlayerGameType();
    knownGameType.insert_or_assign(uuid, nowType);
    if (op && nowType == GameType::Creative && !rooms().findPlayerRoom(uuid)
        && !SpectateManager::getInstance().isSpectating(uuid)) {
        PlayerStateReconciler::restoreCreativeCapabilities(player);
    }
}

void Entry::Impl::refreshOperatorStatus(Level& level, bool refreshOp) {
    if (shutdown->isShuttingDown()) return;
    level.forEachPlayer(std::function<bool(Player&)>{[this, refreshOp](Player& player) {
        if (player.isSimulatedPlayer()) return true;
        auto const uuid = playerUuid(player);
        GameType const nowType = player.getPlayerGameType();
        auto const [mode, insertedType] = knownGameType.try_emplace(uuid, nowType);
        bool const enteredCreative = !insertedType && mode->second != GameType::Creative && nowType == GameType::Creative;
        mode->second = nowType;
        if (!enteredCreative && !refreshOp) return true;

        bool const nowOp = isOpPlayer(player);
        if (enteredCreative && nowOp && !rooms().findPlayerRoom(uuid)
            && !SpectateManager::getInstance().isSpectating(uuid)) {
            PlayerStateReconciler::restoreCreativeCapabilities(player);
        }
        if (!refreshOp) return true;
        auto const [it, inserted] = knownOp.try_emplace(uuid, nowOp);
        if (inserted || it->second == nowOp) return true;
        it->second = nowOp;
        adminRevisions.erase(uuid);
        if (!nowOp && pendingCoverImport && pendingCoverImport->uuid == uuid) pendingCoverImport->uuid.clear();
        gateway().invalidateMapPresentation(player);
        AdminFormMenu::onPlayerDisconnect(player); // Revoke previously issued forms on permission changes.
        if (rooms().findPlayerRoom(uuid) || setup().isInSetup(uuid)) return true;
        if (allowAction(player)) lobby(player);
        if (nowType != GameType::Creative && !player.isCreative()) {
            // End any temporary gun preview before replacing lobby slots.
            restoreInspect(player);
            equipLobbyHotbar(player, nowOp);
        }
        return true;
    }});
}

LeaveConfirmPhase leavePhase(Room const* room, std::string const& uuid) {
    if (!room || !room->hasOccupant(uuid)) return LeaveConfirmPhase::Unavailable;
    if (room->isSpectator(uuid) || SpectateManager::getInstance().isSpectating(uuid)) return LeaveConfirmPhase::Spectating;
    return room->state() == RoomState::InGame || room->state() == RoomState::Ending ? LeaveConfirmPhase::InGame : LeaveConfirmPhase::Waiting;
}
std::string_view scene(LeaveConfirmPhase phase) {
    if (phase == LeaveConfirmPhase::Spectating) return "spectating";
    return phase == LeaveConfirmPhase::InGame ? "in_game" : "waiting";
}

void Entry::Impl::sendAdminSnapshot(Player& player, json const& reply) {
    auto const uuid = playerUuid(player);
    if (!allowAction(player) || !isOpPlayer(player) || rooms().findPlayerRoom(uuid)) return;
    auto const& cfg = ConfigManager::getInstance().get();
    auto const& lobbyCfg = cfg.globalLobby;
    auto const& spawn = lobbyCfg.spawn;
    auto const& defaults = cfg.defaults;
    auto templates = json::array(), items = json::array(), products = json::array();
    auto kits = json::array(), activeRooms = json::array();
    auto const slots = rooms().slots().snapshot();
    for (auto const& item : rooms().templates().listTemplates()) {
        bool const inUse = rooms().templateInUse(item.id);
        templates.push_back({{"id", item.id}, {"displayName", item.displayName}, {"sizeX", item.sizeX},
            {"sizeY", item.sizeY}, {"sizeZ", item.sizeZ}, {"maxPlayers", RoomManager::effectiveRules(item).maxPlayers}, {"roomRules", item.roomRules}, {"modes", item.supportedModes},
            {"allowExplosionDestroy", item.allowExplosionDestroy}, {"allowGlassBreak", item.allowGlassBreak},
            {"includeContainerItems", item.includeContainerItems}, {"maintenance", item.maintenance}, {"inUse", inUse},
            {"presentationRevision", item.presentation.revision}});
    }
    auto const stock = gamemod_tacz::products::view();
    auto const now = Clock::now();
    auto& revision = adminRevisions[uuid];
    if (revision.fingerprint != stock.fingerprint || now >= revision.expires) {
        revision = {mce::UUID::random().asString(), stock.fingerprint, now + std::chrono::minutes(5)};
    }
    std::string packError;
    auto const pack = stock.armory.empty() ? nullptr : TaczPackCatalog::runtime(packError);
    for (auto const& row : stock.rows) {
        auto const* sku = stock.sku(row);
        auto const& group = stock.groups.at(row.key);
        products.push_back({{"targetType", row.target.type}, {"id", row.target.id}, {"skuId", row.target.skuId},
            {"itemId", sku ? sku->itemId : row.target.id},
            {"displayName", row.name}, {"category", row.category}, {"taczEntityId", row.entity}, {"attachmentSlot", row.attachmentSlot},
            {"weaponType", weaponTypeOf(pack.get(), row.entity)}, {"status", stock.status(row)}, {"archived", group.archived},
            {"permanent", !sku || sku->permanent}, {"currency", sku ? economy::toString(sku->currency) : std::string_view{}},
            {"price", sku ? json(sku->price) : json(nullptr)}, {"canArchive", group.canArchive()}, {"canList", stock.canList(row)},
            {"canSetCategory", row.target.type == "armory" && row.backingEnabled && !group.archived
                && (row.category == "primary" || row.category == "secondary")}, {"backingEnabled", row.backingEnabled}});
    }
    // Keep the minimum legacy fields needed for armory/kit lookup. All offer data lives only in products.
    for (auto const& item : stock.armory) {
        auto const it = stock.groups.find(gamemod_tacz::products::armoryKey(item));
        items.push_back({{"id", item.id}, {"category", toString(item.category)}, {"taczEntityId", item.taczEntityId},
            {"enabled", item.enabled}, {"archived", it != stock.groups.end() && it->second.archived}});
    }
    for (auto const& kit : stock.kits) {
        auto const it = stock.groups.find(gamemod_tacz::products::presetKey(kit.id));
        kits.push_back({{"id", kit.id}, {"displayName", kit.displayName}, {"isDefault", kit.isDefault},
            {"enabled", kit.enabled}, {"itemCount", kit.items.size()}, {"archived", it != stock.groups.end() && it->second.archived}});
    }
    // The public room list deliberately omits private rooms. Use slot ownership
    // and resolve live Room objects, not old cached/recovery ledger records.
    for (auto const& slot : slots) {
        auto const* room = slot.roomId.empty() ? nullptr : rooms().findRoom(slot.roomId);
        if (!room) continue;
        auto const& roomCfg = room->config();
        auto const& hostCfg = room->hostConfig();
        auto const counts = room->population();
        activeRooms.push_back({{"roomId", roomCfg.id}, {"roomCode", hostCfg.roomCode}, {"roomName", roomCfg.displayName},
            {"templateId", room->templateId()}, {"mode", toModeCode(roomCfg.mode)}, {"modeName", toModeDisplayName(roomCfg.mode)},
            {"state", toString(room->state())},
            {"botCount", counts.bots}, {"plannedBots", counts.plannedBots},
            {"playerCount", counts.humans}, {"spectatorCount", counts.spectators},
            {"maxPlayers", roomCfg.maxPlayers}, {"isPrivate", hostCfg.isPrivate}});
    }
    json snapshot{
        {"isOp", true}, {"revision", revision.token}, {"allowLocalCoverImport", true},
        {"allowHttpMapCovers", cfg.allowHttpMapCovers},
        {"botSettingsRevision", ConfigManager::getInstance().botSettingsRevision()},
        {"botSettings", cfg.botSettings}, {"botStats", BotManager::getInstance().snapshot(player.getLevel())},
        {"afkSettingsRevision", ConfigManager::getInstance().afkSettingsRevision()},
        {"afkSettings", cfg.afkSettings},
        {"appearanceRevision", ConfigManager::getInstance().appearanceRevision()},
        {"nameTags", cfg.nameTags}, {"teamAppearance", cfg.teamAppearance},
        {"lobby", {{"configured", lobbyCfg.configured}, {"protectLobby", lobbyCfg.protectLobby},
            {"protectRadius", cfg.lobbyProtectRadius}, {"x", spawn.x}, {"y", spawn.y}, {"z", spawn.z},
            {"dim", spawn.dimension}, {"hasBounds", cfg.lobbyBounds.enabled}}},
        {"setup", setup().activeSessionSnapshot(playerUuid(player))},
        {"templates", std::move(templates)}, {"armory", std::move(items)}, {"products", std::move(products)},
        {"kits", std::move(kits)}, {"rooms", std::move(activeRooms)},
        {"config", {{"language", cfg.language}, {"maxPlayers", defaults.maxPlayers}, {"minPlayers", defaults.minPlayers},
            {"countdownSec", defaults.countdownSec}, {"targetScore", defaults.targetScore},
            {"matchDurationSec", defaults.matchDurationSec}, {"respawnDelaySec", defaults.respawnDelaySec},
            {"spawnProtectionSec", defaults.spawnProtectionSec}, {"friendlyFire", defaults.friendlyFire},
            {"allowJoinInProgress", defaults.allowJoinInProgress}, {"enforceTeamBalance", defaults.enforceTeamBalance},
            {"blockExplosiveTerrainDamage", cfg.tacz.blockExplosiveTerrainDamage}, {"blockBulletGlassBreak", cfg.tacz.blockBulletGlassBreak},
            {"tacz", {{"primaryReserveMagazines", cfg.tacz.primaryReserveMagazines},
                      {"secondaryReserveMagazines", cfg.tacz.secondaryReserveMagazines},
                      {"allowThrowables", cfg.tacz.allowThrowables}, {"allowHeavyWeapons", cfg.tacz.allowHeavyWeapons},
                      {"throwableCount", cfg.tacz.throwableCount}, {"heavyReserveMagazines", cfg.tacz.heavyReserveMagazines},
                      {"throwableRefillOnRespawn", cfg.tacz.throwableRefillOnRespawn}, {"heavyRefillOnRespawn", cfg.tacz.heavyRefillOnRespawn},
                      {"throwableKillRefill", cfg.tacz.throwableKillRefill}, {"heavyKillRefill", cfg.tacz.heavyKillRefill},
                      {"reserveRevision", ConfigManager::getInstance().reserveRevision()}}}}},
    };
    snapshot.update(reply);
    // The paper-form console can still manage oversized catalogs without sending a
    // partial snapshot as if it were complete. The transport also enforces this cap.
    if (snapshot.dump().size() > kMaxJsonPayloadBytes) {
        snapshot.erase("armory"); // redundant migration view, not needed by new clients
        if (snapshot.dump().size() > kMaxJsonPayloadBytes) {
            snapshot.erase("products");
            snapshot["productsError"] = "商品目录过大，请使用 /bo admin form";
            snapshot.erase("revision");
        }
    }
    if (snapshot.dump().size() > kMaxJsonPayloadBytes) {
        snapshot.erase("templates");
        snapshot["templatesError"] = "地图模板目录过大，请使用 /bo admin form";
    }
    (void)gateway().sendRoomState(player, RoomSyncKind::AdminSnapshot, snapshot);
}

void Entry::Impl::refreshRoomAdmins(Level& level) {
    level.forEachPlayer(std::function<bool(Player&)>{[this](Player& viewer) {
        if (!rooms().findPlayerRoom(playerUuid(viewer))) sendAdminSnapshot(viewer);
        return true;
    }});
}

void Entry::Impl::refreshAdmin(Player& player, bool catalogChanged, bool roomsChanged, bool sendActorSnapshot) {
    if (sendActorSnapshot) sendAdminSnapshot(player);
    if (!catalogChanged && !roomsChanged) return;
    auto const catalog = catalogChanged ? shopCatalogSnapshot() : json{};
    auto const roomList = roomsChanged ? rooms().roomListSnapshot() : json{};
    player.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& viewer) {
        if (!allowAction(viewer)) return true;
        if (catalogChanged) {
            if (&viewer != &player) sendAdminSnapshot(viewer);
            (void)gateway().sendEconomySync(viewer, EconomySyncKind::ShopCatalog, catalog);
            sendInventory(viewer);
            if (supportsWorkshop(viewer)) gunsmithSync(viewer);
        }
        if (roomsChanged) {
            auto const viewerId = playerUuid(viewer);
            auto const* room = rooms().findPlayerRoom(viewerId);
            if (!room || room->state() == RoomState::Unconfigured) {
                (void)gateway().sendRoomState(viewer, RoomSyncKind::RoomList, roomList);
                lobby(viewer); // A LobbySummary clears waiting/host UI state; never push it to live occupants.
            }
        }
        return true;
    }});
}

void Entry::Impl::setupChanged(Player& player, json const& before) {
    auto const after = setup().activeSessionSnapshot(playerUuid(player));
    if (before == after) return;
    if (before.value("active", false) != after.value("active", false)) gateway().invalidateMapPresentation(player);
    if (before.value("active", false) && !before.value("lobby", false) && !after.value("active", false)) {
        auto const id = before.value("id", std::string{});
        if (!id.empty()) pendingTemplateSync.push_back({id, rooms().currentTick()});
    }
    sendAdminSnapshot(player);
}

void Entry::Impl::flushSetupUses(Level& level) {
    auto queued = std::exchange(pendingSetupUses, {});
    for (auto const& [uuid, use] : queued) {
        auto* player = level.getPlayer(mce::UUID::fromString(uuid));
        if (!player || !allowAction(*player) || !isOpPlayer(*player) || !setup().isInSetup(uuid)
            || playerLocation(*player).dimension != use.dimension || identifyFunctionalItem(player->getSelectedItem()) != use.kind) continue;
        auto const before = setup().activeSessionSnapshot(uuid);
        setup().handleItemUse(*player, use.tick);
        setupChanged(*player, before);
    }
}

void Entry::Impl::refreshSavedTemplates(Level& level, uint64_t tick) {
    bool published = false;
    std::erase_if(pendingTemplateSync, [&](PendingTemplateSync const& watch) {
        if (rooms().templates().getTemplate(watch.id)) { published = true; return true; }
        return tick - watch.queuedTick >= 1200; // Abandon failed saves; status is reported by SetupSessionManager.
    });
    if (!published) return;
    auto const list = rooms().roomListSnapshot();
    level.forEachPlayer(std::function<bool(Player&)>{[&](Player& viewer) {
        if (!allowAction(viewer)) return true;
        auto const* room = rooms().findPlayerRoom(playerUuid(viewer));
        if (!room || room->state() == RoomState::Unconfigured) {
            (void)gateway().sendRoomState(viewer, RoomSyncKind::RoomList, list);
            lobby(viewer);
        }
        if (!room && isOpPlayer(viewer)) sendAdminSnapshot(viewer);
        return true;
    }});
}

bool Entry::Impl::promptLeave(Player& player) {
    auto const uuid = playerUuid(player);
    auto* room = rooms().findPlayerRoom(uuid);
    if (!room) return false;
    auto const phase = leavePhase(room, uuid);
    auto const result = handleLeaveBeaconUse(leave, player, room->config().id, phase, rooms().currentTick(),
        [phase](Player& p, LeaveConfirmPrompt const& prompt) {
            (void)gateway().sendOpenScreen(p, ScreenKind::LeaveConfirm, {{"promptId", prompt.promptId}, {"scene", scene(phase)}});
        });
    if (result == LeaveConfirmAction::Confirmed) {
        std::string error;
        restoreInspect(player);
        if (!rooms().quitRoom(player, error)) sendFeedback(player, false, error);
        else lobby(player);
    }
    return result != LeaveConfirmAction::Ignored;
}

void Entry::Impl::roomAction(Player& player, RoomActionType action, json const& p) {
    if (!allowAction(player)) return;
    auto const uuid = playerUuid(player);
    auto* room = rooms().findPlayerRoom(uuid);
    auto const* member = room ? room->findPlayer(uuid) : nullptr;
    auto const tick = rooms().currentTick();
    bool const active = isInActiveMatch(room);
    if (active) {
        switch (action) {
        case RoomActionType::CreateRoom:
        case RoomActionType::JoinById:
        case RoomActionType::JoinByCode:
        case RoomActionType::SelectTeam:
        case RoomActionType::ForceStart:
            sendFeedback(player, false, playerText(player, "cmd.error.lobby_or_waiting_only"));
            return;
        default: break;
        }
    }
    std::string err;
    bool ok = false;
    RoomPasswordFailure passwordFailure = RoomPasswordFailure::None;
    std::string roomCode, roomId;
    switch (action) {
    case RoomActionType::RequestList:
        if (!active) (void)gateway().sendRoomState(player, RoomSyncKind::RoomList, rooms().roomListSnapshot());
        if (member && (!active || room->isHost(uuid) || canUseDeployment(room, member))) {
            (void)gateway().sendRoomState(player, RoomSyncKind::WaitingSnapshot, room->waitingSnapshot(uuid));
            if (room->isHost(uuid)) (void)gateway().sendRoomState(player, RoomSyncKind::HostConfigSnapshot, room->hostConfig());
        } else if (!active) lobby(player);
        return;
    case RoomActionType::CreateRoom: {
        auto const mode = parseGameMode(p.at("mode").get<std::string>());
        if (!mode) err = playerText(player, "cmd.error.invalid_mode");
        else {
            restoreInspect(player);
            ok = rooms().createDynamicRoom(player, p.at("templateId").get<std::string>(), *mode,
                       p.value("isPrivate", false), p.value("password", std::string{}), err);
        }
        if (!ok) {
            if (err.empty()) err = playerText(player, "cmd.error.failed");
            (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback,
                {{"ok", false}, {"code", "build_failed"}, {"message", err}});
            return;
        }
        break;
    }
    case RoomActionType::JoinById: {
        restoreInspect(player);
        roomId = p.at("roomId").get<std::string>();
        auto const password = p.value("password", std::string{});
        ok = p.value("spectate", false) ? rooms().spectateRoom(player, roomId, err, password, &passwordFailure)
            : rooms().joinRoom(player, roomId, err, password, &passwordFailure);
        break;
    }
    case RoomActionType::JoinByCode:
        restoreInspect(player);
        roomCode = p.at("roomCode").get<std::string>();
        ok = p.value("spectate", false)
            ? rooms().spectateRoom(player, roomCode, err, p.value("password", std::string{}), &passwordFailure)
            : rooms().joinByCode(player, roomCode, err, p.value("password", std::string{}), &passwordFailure);
        break;
    case RoomActionType::LeaveRoom:
        if (!promptLeave(player)) sendFeedback(player, false, playerText(player, "room.not_in_room"));
        return;
    case RoomActionType::ConfirmLeave: {
        auto const phase = leavePhase(room, uuid);
        auto const prompt = p.at("promptId");
        if (!prompt.is_number_unsigned()) break;
        if (room && leave.onClientResponse(uuid, room->config().id, phase, tick, prompt.get<uint64_t>(), p.value("accepted", true))) {
            restoreInspect(player);
            ok = rooms().quitRoom(player, err);
            if (ok) lobby(player);
        }
        break;
    }
    case RoomActionType::SelectTeam: {
        auto const team = parseTeamId(p.at("team").get<std::string>());
        restoreInspect(player);
        ok = room && team && room->selectTeam(player, *team, tick, err);
        break;
    }
    case RoomActionType::SelectLoadout: {
        if (!member || (active && !canUseDeployment(room, member))) {
            err = playerText(player, "cmd.error.lobby_or_waiting_only");
            break;
        }
        std::string ref;
        if (auto const slotField = p.find("slotIndex"); slotField != p.end()) {
            auto const slot = arena_detail::readInt(*slotField);
            if (slot >= 1 && slot <= ConfigManager::getInstance().get().loadout.maxCustomSlotsPerPlayer) {
                ref = "custom:" + std::to_string(slot);
            }
        } else if (auto const preset = p.find("presetId"); preset != p.end() && preset->is_string()) {
            auto const& id = preset->get_ref<std::string const&>();
            if (!id.empty()) ref = "kit:" + id;
        }
        if (!ref.empty()) {
            restoreInspect(player);
            ok = room->selectLoadout(player, ref, active, err);
        }
        break;
    }
    case RoomActionType::ToggleReady:
        restoreInspect(player);
        ok = room && room->toggleReady(player, tick, err);
        break;
    case RoomActionType::UpdateHostConfig:
        {
            auto config = p.get<HostConfigDto>();
            if (room) {
                auto const old = room->hostConfig();
                if (!p.contains("spawnProtectionSec")) config.spawnProtectionSec = old.spawnProtectionSec;
                if (!p.contains("allowThrowables")) config.allowThrowables = old.allowThrowables;
                if (!p.contains("allowHeavyWeapons")) config.allowHeavyWeapons = old.allowHeavyWeapons;
            }
            ok = rooms().updateHostConfig(player, std::move(config), err);
        }
        if (ok && room) {
            sendFeedback(player, true, playerText(player, "room.host.config_saved"));
            (void)gateway().sendRoomState(player, RoomSyncKind::HostConfigSnapshot, room->hostConfig());
            (void)gateway().sendRoomState(player, RoomSyncKind::WaitingSnapshot, room->waitingSnapshot(uuid));
            if (!active) (void)gateway().sendRoomState(player, RoomSyncKind::RoomList, rooms().roomListSnapshot());
            return;
        }
        break;
    case RoomActionType::KickPlayer:
        ok = rooms().kickPlayer(player, p.at("uuid").get<std::string>(), err);
        break;
    case RoomActionType::ForceStart:
        ok = rooms().forceStart(player, err);
        break;
    case RoomActionType::CancelMatch: {
        bool const building = room && room->state() == RoomState::Unconfigured;
        ok = rooms().cancelMatch(player, err);
        if (ok && building) {
            (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback,
                {{"ok", true}, {"code", "build_cancelled"}, {"message", playerText(player, "room.build.cancelled")}});
            return;
        }
        break;
    }
    case RoomActionType::SpectateCycle:
        if (room && SpectateManager::getInstance().isSpectating(uuid)) {
            auto candidates = room->liveCombatants(player.getLevel());
            if (member && isTeamMode(room->config().mode)) std::erase_if(candidates, [&](auto* candidate) {
                auto const* teammate = room->findPlayer(playerUuid(*candidate));
                return !teammate || teammate->team != member->team;
            });
            (void)SpectateManager::getInstance().cycleFollowTarget(player, candidates);
            return; // The regular HUD update carries the actual mode, including target loss.
        } else if (!active && (p.contains("roomId") || p.contains("roomCode"))) {
            restoreInspect(player);
            roomId = p.value("roomId", std::string{});
            roomCode = p.value("roomCode", std::string{});
            ok = rooms().spectateRoom(player, roomCode.empty() ? roomId : roomCode, err, p.value("password", std::string{}), &passwordFailure);
        }
        break;
    case RoomActionType::SwitchThrowable:
        if (room && member && room->canPlayerFight(*member)) room->switchThrowable(player, tick);
        return;
    case RoomActionType::RequestHealthSync:
        if (room && p.contains("matchId") && p.at("matchId").is_number_integer()
            && p.contains("dead") && p.at("dead").is_boolean())
            room->requestHealthSync(player, tick, p.at("matchId").get<int64_t>(), p.at("dead").get<bool>(),
                p.contains("restore") && p.at("restore").is_boolean() && p.at("restore").get<bool>());
        return;
    case RoomActionType::RespawnNow:
        if (room) ok = room->requestManualRespawn(player, tick, err);
        else err = playerText(player, "room.not_in_room");
        sendFeedback(player, ok, std::move(err));
        return;
    case RoomActionType::AdminCommand:
        (void)adminCommand(player, p);
        return;
    case RoomActionType::QueryPlayerCenter:
        queryPlayerCenter(player, p);
        return;
    case RoomActionType::QueryMapPresentation:
    case RoomActionType::RequestLocalCover:
        return; // Dedicated gateway paths enforce their own bounds, rate limits and authorization.
    }
    sendFeedback(player, ok, std::move(err), passwordFailure, roomCode, roomId);
    if (ok) {
        if (auto* live = rooms().findPlayerRoom(uuid); live && live->hasPlayer(uuid)) {
            (void)gateway().sendRoomState(player, RoomSyncKind::WaitingSnapshot, live->waitingSnapshot(uuid));
        } else {
            (void)gateway().sendRoomState(player, RoomSyncKind::RoomList, rooms().roomListSnapshot());
        }
    }
}

void Entry::Impl::queryPlayerCenter(Player& player, json const& request) {
    // Gateway also checks the wire envelope and throttles this dedicated action.
    if (!allowAction(player) || !request.is_object()) return;
    auto const kindIt = request.find("kind");
    auto const requestId = request.find("requestId");
    if (kindIt == request.end() || !kindIt->is_string() || requestId == request.end()) return;
    auto const& kind = kindIt->get_ref<std::string const&>();
    if (kind.size() > 32 || (!requestId->is_number_integer()
        && (!requestId->is_string() || requestId->get_ref<std::string const&>().size() > 128))) return;
    auto fail = [&](std::string_view error) {
        (void)gateway().sendPlayerCenter(player, {{"kind", kind}, {"requestId", *requestId}, {"ok", false}, {"error", error}});
    };
    auto const uuid = playerUuid(player);
    if (rooms().findPlayerRoom(uuid) || setup().isInSetup(uuid) || SpectateManager::getInstance().isSpectating(uuid)) {
        fail("lobby_only");
        return;
    }
    if (kind != "overview" && kind != "career" && kind != "history" && kind != "report" && kind != "ledger" && kind != "leaderboard") {
        fail("invalid_request");
        return;
    }
    auto allowedKey = [&](std::string_view key) {
        if (key == "kind" || key == "requestId") return true;
        if (kind == "career") return key == "mode";
        if (kind == "history") return key == "page" || key == "mode" || key == "result" || key == "map" || key == "from" || key == "to";
        if (kind == "report") return key == "matchId";
        if (kind == "ledger") return key == "page" || key == "currency" || key == "direction" || key == "matchId";
        if (kind == "leaderboard") return key == "metric" || key == "mode";
        return false;
    };
    for (auto const& [key, value] : request.items()) {
        if (!allowedKey(key) || !(value.is_primitive()) ||
            (value.is_string() && value.get_ref<std::string const&>().size() > 128)) {
            fail("invalid_request");
            return;
        }
    }
    try {
        if (kind == "ledger" || kind == "overview") {
            auto const catalog = economyService().getCatalog();
            (void)gateway().sendPlayerCenter(player, db.queryPlayerCenter(uuid, request, &catalog));
        } else (void)gateway().sendPlayerCenter(player, db.queryPlayerCenter(uuid, request));
    }
    catch (std::exception const&) { fail("query_failed"); }
}

namespace {

bool setupAction(Player& player, std::string const& action, json const& payload, std::string& error) {
    if (action == "containerItems" || action == "save") {
        auto const value = payload.find(action == "save" ? "includeContainerItems" : "value");
        if (value == payload.end() && action == "save") return setup().save(player, error);
        if (value == payload.end() || !value->is_boolean()) {
            error = playerText(player, "setup.items.invalid");
            return false;
        }
        bool const include = value->get<bool>();
        if (action == "save") return setup().save(player, error, include);
        if (!setup().setIncludeContainerItems(player, include, error)) return false;
        error = playerText(player, include ? "setup.items.keep" : "setup.items.omit");
        return true;
    }
    auto location = playerLocation(player);
    if (action == "undo") return setup().undo(player, error);
    if (action == "cancel") return setup().cancel(player, error);
    if (action == "corner_a" || action == "corner_b") {
        auto const hit = player.traceRay(12.0f, false, true);
        auto const pos = hit.mType == HitResultType::Tile ? hit.mBlock : BlockPos{
            static_cast<int>(std::floor(location.x)), static_cast<int>(std::floor(location.y)),
            static_cast<int>(std::floor(location.z))};
        return setup().setCornerManual(player, action == "corner_a" ? 1 : 2, pos, error);
    }
    if (action == "gather") return setup().setPointManual(player, PointRole::Gather, location, error);
    if (action == "red") return setup().setPointManual(player, PointRole::RedSpawn, location, error);
    if (action == "blue") return setup().setPointManual(player, PointRole::BlueSpawn, location, error);
    if (action == "capture_a") return setup().setPointManual(player, PointRole::CaptureA, location, error);
    if (action == "capture_b") return setup().setPointManual(player, PointRole::CaptureB, location, error);
    if (action == "capture_c") return setup().setPointManual(player, PointRole::CaptureC, location, error);
    if (action == "bomb_a") return setup().setPointManual(player, PointRole::BombSiteA, location, error);
    if (action == "bomb_b") return setup().setPointManual(player, PointRole::BombSiteB, location, error);
    if (action == "neutral") return setup().setPointManual(player, PointRole::NeutralSpawn, location, error);
    if (action == "objective") {
        auto const snapshot = setup().activeSessionSnapshot(playerUuid(player));
        auto const modes = snapshot.value("modes", std::vector<std::string>{});
        if (std::ranges::find(modes, "dom") != modes.end()) return setup().setPointManual(player, PointRole::CaptureA, location, error);
        if (std::ranges::find(modes, "snd") != modes.end()) return setup().setPointManual(player, PointRole::BombSiteA, location, error);
        if (std::ranges::find(modes, "ffa") != modes.end()) return setup().setPointManual(player, PointRole::NeutralSpawn, location, error);
    }
    error = "无效或当前模式不支持的选点操作";
    return false;
}

bool reloadAdminData(std::string& error) {
    auto& config = ConfigManager::getInstance();
    std::string detail;
    auto addFailure = [&](std::string_view source) { error += std::string(source) + ": " + detail + "\n"; };
    if (config.reload(&detail)) i18n::setDefaultLocale(config.get().language);
    else addFailure("config.json");
    detail.clear();
    if (!products::reload(detail)) addFailure("armory.json / kits.json / shop.json");
    return error.empty();
}

} // namespace

std::optional<json> Entry::Impl::mapPresentation(Player& player, std::string_view scope, std::string const& id) const {
    if (!allowAction(player)) return std::nullopt;
    auto const uuid = playerUuid(player);
    if (setup().isInSetup(uuid)) return std::nullopt;
    std::optional<MapPresentation> presentation;
    if (scope == "room") presentation = rooms().visibleRoomPresentation(uuid, id);
    else {
        if (rooms().findPlayerRoom(uuid) || SpectateManager::getInstance().isSpectating(uuid)) return std::nullopt;
        if (scope == "template") presentation = rooms().templates().getPresentation(id, true);
        else if (scope == "admin" && isOpPlayer(player)) presentation = rooms().templates().getPresentation(id);
    }
    if (!presentation) return std::nullopt;
    bool blocked = false;
    if (presentation->cover.source == MapCoverSource::Remote) {
        if (auto const remote = bedrockops::covers::validateRemoteUrl(presentation->cover.url,
                ConfigManager::getInstance().get().allowHttpMapCovers)) presentation->cover.url = remote->url;
        else {
            blocked = true;
            presentation->cover = MapCoverRef{MapCoverSource::None, {}, presentation->cover.revision, {}};
        }
    }
    json result = *presentation;
    if (blocked && scope == "admin") result["coverDisabled"] = true;
    return result;
}

void Entry::Impl::finishMapPresentation(Player& player, std::string const& requestId, bool fromForm, bool ok,
                                       std::string const& message) {
    if (ok) {
        rooms().refreshMapPresentations(&player.getLevel());
        refreshAdmin(player, false, true, false);
    }
    auto const correlation = requestId.empty() ? json::object() : json{{"ok", ok}, {"message", message}, {"requestId", requestId}};
    sendAdminSnapshot(player, correlation);
    if (requestId.empty()) sendFeedback(player, ok, message);
    else (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback,
        {{"ok", ok}, {"message", message}, {"requestId", requestId}, {"code", "admin:" + requestId}});
    if (fromForm) player.sendMessage(message);
}

bool Entry::Impl::changeMapPresentation(Player& player, json const& payload, std::string const& requestId, bool fromForm) {
    auto const uuid = playerUuid(player);
    auto fail = [&](std::string const& message) { finishMapPresentation(player, requestId, fromForm, false, message); return false; };
    if (setup().isInSetup(uuid) || SpectateManager::getInstance().isSpectating(uuid) || (!fromForm && requestId.empty())) {
        return fail(playerText(player, "map.presentation.unavailable"));
    }
    try {
        auto const& id = payload.at("id").get_ref<std::string const&>();
        auto const expected = readMapRevision(payload.at("expectedRevision"));
        auto description = payload.at("description").get<std::string>();
        auto const& action = payload.at("coverAction").get_ref<std::string const&>();
        if (!arena_detail::isTemplateId(id) || !validMapDescription(description)) {
            return fail(playerText(player, "map.presentation.invalid"));
        }
        auto const current = rooms().templates().getPresentation(id);
        if (!current || current->revision != expected) return fail(playerText(player, "map.presentation.conflict"));
        if (action == "local") {
            auto filename = payload.at("filename").get<std::string>();
            if (!map_covers::validImportFilename(filename)) return fail(playerText(player, "map.presentation.invalid_file"));
            if (pendingCoverImport) return fail(playerText(player, "map.presentation.busy"));
            pendingCoverImport.emplace(PendingCoverImport{uuid, id, expected, std::move(description), requestId, fromForm,
                Clock::now() + std::chrono::seconds(30), std::async(std::launch::async,
                    [path = dataDir, file = std::move(filename)] { return map_covers::importFile(path, file); })});
            if (fromForm) player.sendMessage(playerText(player, "map.presentation.importing"));
            return true; // Only publish a success acknowledgement after async validation and main-thread CAS.
        }
        std::optional<MapCoverRef> cover;
        auto const allowHttp = ConfigManager::getInstance().get().allowHttpMapCovers;
        if (action == "remove") cover.emplace();
        else if (action == "remote") {
            auto url = payload.at("url").get<std::string>();
            auto sha = fromForm ? std::string{} : payload.value("sha256", std::string{});
            auto canonical = bedrockops::covers::validateRemoteUrl(url, allowHttp);
            if (!canonical || (!sha.empty() && !bedrockops::covers::isSha256(sha))) {
                return fail(playerText(player, "map.presentation.invalid_url"));
            }
            cover = MapCoverRef{MapCoverSource::Remote, std::move(canonical->url), 0, detail::toAsciiLower(sha)};
        } else if (action != "keep") return fail(playerText(player, "map.presentation.invalid"));
        std::string error;
        if (!rooms().templates().setPresentation(id, expected, std::move(description), std::move(cover), allowHttp, error)) {
            return fail(error);
        }
        finishMapPresentation(player, requestId, fromForm, true, playerText(player, "map.presentation.saved"));
        return true;
    } catch (std::exception const&) { return fail(playerText(player, "map.presentation.invalid")); }
}

void Entry::Impl::flushCoverImport(Level& level) {
    if (!pendingCoverImport) return;
    auto& job = *pendingCoverImport;
    auto* player = job.uuid.empty() ? nullptr : level.getPlayer(mce::UUID::fromString(job.uuid));
    if (player && allowAction(*player) && isOpPlayer(*player) && Clock::now() >= job.expires) {
        finishMapPresentation(*player, job.requestId, job.fromForm, false, playerText(*player, "map.presentation.busy"));
    }
    if (!player || !allowAction(*player) || !isOpPlayer(*player) || rooms().findPlayerRoom(job.uuid)
        || setup().isInSetup(job.uuid) || SpectateManager::getInstance().isSpectating(job.uuid) || Clock::now() >= job.expires) {
        // A disconnect/deop/room transition revokes the original intent even if the worker later returns.
        job.uuid.clear();
        player = nullptr;
    }
    if (job.completion.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto completed = std::move(job);
    pendingCoverImport.reset();
    auto digest = completed.completion.get();
    if (!player) return;
    std::string error;
    if (!digest) error = playerText(*player, "map.presentation.invalid_file");
    bool const ok = digest && rooms().templates().setPresentation(completed.templateId, completed.expectedRevision,
        std::move(completed.description), MapCoverRef{MapCoverSource::Local, {}, 0, *digest}, false, error);
    if (ok) error = playerText(*player, "map.presentation.saved");
    finishMapPresentation(*player, completed.requestId, completed.fromForm, ok, error);
}

namespace {
json navigationReport(std::string const& action, std::string const& id) {
    auto& nav = botnav::BotNavigation::getInstance();
    auto const stats = nav.stats();
    json result{{"action", action}, {"templateId", id}, {"entries", json::array()},
        {"totalEntries", stats.templateCache}, {"queuedBuilds", stats.queuedJobs}};
    auto append = [&](botnav::TemplateInfo const& entry) {
        using enum botnav::TemplateState;
        auto const* state = entry.state == Ready ? "ready" : entry.state == Absent ? "missing"
            : entry.state == Failed ? "error" : "building";
        result["entries"].push_back({{"templateId", entry.templateId}, {"state", state},
            {"structureVersion", std::to_string(entry.generation)}, {"nodes", entry.nodes}, {"edges", entry.edges},
            {"layers", entry.layers}, {"regions", entry.regions}, {"lastError", entry.error}});
        if (id.empty()) return;
        json connectivity{{"templateId", id}, {"state", entry.state == Ready ? "ready" : entry.state == Failed ? "error"
            : entry.state == Absent ? "unsupported" : "pending"}, {"spawns", entry.spawns}, {"regions", entry.regions},
            {"spawnGoalPairs", entry.spawnGoalPairs}, {"reachablePairs", entry.reachablePairs}};
        if (entry.state == Ready && entry.spawnGoalPairs) {
            connectivity["objectiveReachable"] = entry.reachablePairs == entry.spawnGoalPairs;
            if (entry.reachablePairs == entry.spawnGoalPairs) connectivity["reachableSpawns"] = entry.spawns;
            connectivity["notes"] = json::array({"出生点至目标连通：" + std::to_string(entry.reachablePairs) + "/" + std::to_string(entry.spawnGoalPairs)});
        }
        result["connectivity"] = std::move(connectivity);
    };
    if (!id.empty()) append(nav.inspectTemplate(id));
    else for (auto const& item : nav.listTemplates()) {
        if (result["entries"].size() >= 16) { result["truncated"] = true; break; }
        append(item);
    }
    return result;
}
} // namespace

bool Entry::Impl::adminCommand(Player& player, json const& p, bool fromForm) {
    if (!allowAction(player) || !p.is_object()) return false;
    std::string requestId;
    if (auto const it = p.find("requestId"); it != p.end() && it->is_string()) {
        auto const& id = it->get_ref<std::string const&>();
        if (!id.empty() && id.size() <= 64 && std::ranges::all_of(id, [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_';
        })) requestId = id;
    }
    auto reply = [&](bool ok, std::string const& message) {
        if (requestId.empty()) sendFeedback(player, ok, message);
        else (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback,
            {{"ok", ok}, {"message", message}, {"requestId", requestId}, {"code", "admin:" + requestId}});
        if (fromForm && !message.empty()) player.sendMessage(message);
    };
    auto const uuid = playerUuid(player);
    if (!isOpPlayer(player)) {
        adminRevisions.erase(uuid);
        reply(false, playerText(player, "cmd.error.op_required"));
        return false;
    }
    if (rooms().findPlayerRoom(uuid)) {
        adminRevisions.erase(uuid);
        reply(false, playerText(player, "cmd.error.lobby_or_waiting_only"));
        return false;
    }
    auto const op = p.value("op", std::string{});
    if (op == "set_template_presentation") return changeMapPresentation(player, p, requestId, fromForm);
    std::string message;
    bool ok = false;
    bool catalogChanged = false;
    bool roomsChanged = false;
    bool publishData = false;
    if (op == "request_snapshot") {
        sendAdminSnapshot(player);
        return true;
    }
    auto const updateFeedback = [&](bool ok, std::string const& message) {
        json correlated = json::object();
        if (!requestId.empty()) correlated = {{"requestId", requestId}, {"ok", ok}, {"message", message}};
        sendAdminSnapshot(player, correlated);
        reply(ok, message);
    };
    if (op == "set_reserve" || op == "set_tacz_config") {
        auto const ticket = adminRevisions.find(uuid);
        auto const rev = p.find("revision");
        auto const multiplier = [&](char const* key) {
            auto it = p.find(key);
            return it != p.end() && it->is_number_unsigned() && *it <= 32 ? it->get<int>() : 0;
        };
        if (fromForm || requestId.empty() || setup().isInSetup(uuid) || inspection.contains(uuid)
            || SpectateManager::getInstance().isSpectating(uuid) || ticket == adminRevisions.end()
            || Clock::now() >= ticket->second.expires || rev == p.end() || !rev->is_number_unsigned()) {
            updateFeedback(false, "请返回大厅刷新管理员界面");
            return false;
        }
        bool const full = op == "set_tacz_config";
        ok = ConfigManager::getInstance().setReserve(rev->get<std::uint64_t>(),
            multiplier(full ? "primaryReserveMagazines" : "primary"),
            multiplier(full ? "secondaryReserveMagazines" : "secondary"), message, full ? p : json(nullptr));
        updateFeedback(ok, ok ? "战备设置已保存，新房间应用新规则" : message);
        if (ok) player.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& viewer) {
            if (allowAction(viewer) && supportsWorkshop(viewer)) gunsmithSync(viewer);
            return true;
        }});
        return ok;
    }
    if (op == "set_bot_settings" || op == "bot_navigation") {
        auto const ticket = adminRevisions.find(uuid);
        auto const rev = p.find("botSettingsRevision");
        auto& config = ConfigManager::getInstance();
        if (fromForm || requestId.empty() || setup().isInSetup(uuid) || inspection.contains(uuid)
            || SpectateManager::getInstance().isSpectating(uuid) || ticket == adminRevisions.end()
            || Clock::now() >= ticket->second.expires || rev == p.end() || !rev->is_number_unsigned()
            || rev->get<std::uint64_t>() != config.botSettingsRevision()) {
            updateFeedback(false, "当前场景或 AI 设置版本已变化，请返回大厅刷新管理员界面");
            return false;
        }
        if (op == "bot_navigation") {
            if (!p.contains("action") || !p.at("action").is_string() || !p.contains("templateId") || !p.at("templateId").is_string()) {
                updateFeedback(false, "请指定导航操作和地图");
                return false;
            }
            auto const action = p.at("action").get<std::string>();
            auto id = p.at("templateId").get<std::string>();
            bool const mutate = action == "rebuild" || action == "clear";
            if ((!mutate && action != "inspect") || (mutate && id.empty()) || id.size() > 128) {
                updateFeedback(false, "导航操作或地图无效");
                return false;
            }
            if (!id.empty()) {
                auto const meta = rooms().templates().getTemplate(id);
                if (!meta) { updateFeedback(false, "地图不存在，请刷新"); return false; }
                id = meta->id;
            }
            if (mutate) {
                auto const now = Clock::now();
                if (now < nextNavMutation || setup().isEditingTemplate(id)) {
                    updateFeedback(false, "地图正在编辑或操作过于频繁，请稍后重试");
                    return false;
                }
                auto& nav = botnav::BotNavigation::getInstance();
                if (action == "clear" && rooms().templateInUse(id)) {
                    updateFeedback(false, "使用中的地图不允许清空导航，请在对局结束后操作");
                    return false;
                }
                nextNavMutation = now + std::chrono::seconds(2);
                if (action == "rebuild") nav.rebuildTemplate(id);
                else nav.clearTemplate(id);
            }
            message = !mutate ? "已刷新导航诊断" : action == "clear" ? "已清除导航缓存" : "已请求重建，需有已加载的 AI 场地";
            sendAdminSnapshot(player, {{"requestId", requestId}, {"ok", true}, {"message", message},
                {"botNavigation", navigationReport(action, id)}});
            reply(true, message);
            return true;
        }
        auto settings = p.contains("botSettings") ? BotSettings::read(p.at("botSettings")) : std::nullopt;
        if (!settings) { updateFeedback(false, "AI 设置不完整或超出允许范围"); return false; }
        ok = config.setBotSettings(rev->get<std::uint64_t>(), *settings, message);
        if (ok) {
            player.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& other) {
                if (&other != &player && !other.isSimulatedPlayer() && isOpPlayer(other)) sendAdminSnapshot(other);
                return true;
            }});
        }
        updateFeedback(ok, ok ? "AI 设置已保存，人数限制不清退进行中的对局" : message);
        return ok;
    }
    if (op == "set_afk_settings") {
        auto const ticket = adminRevisions.find(uuid);
        auto const rev = p.find("afkSettingsRevision");
        auto& config = ConfigManager::getInstance();
        if (fromForm || requestId.empty() || setup().isInSetup(uuid) || inspection.contains(uuid)
            || SpectateManager::getInstance().isSpectating(uuid) || ticket == adminRevisions.end()
            || Clock::now() >= ticket->second.expires || rev == p.end() || !rev->is_number_unsigned()
            || rev->get<std::uint64_t>() != config.afkSettingsRevision()) {
            updateFeedback(false, "当前场景或挂机设置版本已变化，请返回大厅刷新管理员界面");
            return false;
        }
        auto settings = p.contains("afkSettings") ? AfkSettings::read(p.at("afkSettings")) : std::nullopt;
        if (!settings) {
            updateFeedback(false, "挂机设置不完整或超出允许范围");
            return false;
        }
        ok = config.setAfkSettings(rev->get<std::uint64_t>(), *settings, message);
        if (ok) {
            player.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& other) {
                if (&other != &player && !other.isSimulatedPlayer() && isOpPlayer(other)) sendAdminSnapshot(other);
                return true;
            }});
        }
        updateFeedback(ok, ok ? "挂机设置已保存，后续检测按新设置执行" : message);
        return ok;
    }
    if (op == "set_appearance") {
        auto const rev = p.find("appearanceRevision");
        auto const ticket = adminRevisions.find(uuid);
        if (fromForm || requestId.empty() || setup().isInSetup(uuid) || inspection.contains(uuid)
            || SpectateManager::getInstance().isSpectating(uuid) || ticket == adminRevisions.end()
            || Clock::now() >= ticket->second.expires || rev == p.end() || !rev->is_number_unsigned()) {
            updateFeedback(false, "请结束选点、检视或观战，并刷新管理员界面");
            return false;
        }
        auto settings = AppearanceSettings::read(p);
        if (!settings) {
            updateFeedback(false, "名牌或队服参数无效，请检查时长、样式和两队颜色");
            return false;
        }
        ok = ConfigManager::getInstance().setAppearance(rev->get<std::uint64_t>(), std::move(*settings), message);
        if (ok) {
            player.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& viewer) {
                if (&viewer != &player && isOpPlayer(viewer)) sendAdminSnapshot(viewer);
                return true;
            }});
        }
        updateFeedback(ok, ok ? "已保存名牌与队服设置" : message);
        return ok;
    }
    auto fresh = [&](products::CatalogView const& current) {
        if (fromForm) return p.value("revision", std::string{}) == current.fingerprint;
        auto const state = adminRevisions.find(uuid);
        return state != adminRevisions.end() && Clock::now() < state->second.expires
            && p.value("revision", std::string{}) == state->second.token && current.fingerprint == state->second.fingerprint;
    };
    if (op == "open_form") {
        auto const form = p.at("form").get<std::string>();
        bool const productForm = form == "edit_shop" || form == "edit_product_details" || form == "create_supply";
        if (productForm && (!fresh(products::view()) || setup().isInSetup(uuid))) {
            updateFeedback(false, "商品操作已过期，请刷新后重新打开表单");
            return false;
        }
        // Transition from native to a form invalidates the previous native ticket.
        if (!AdminFormMenu::openForm(player, form, p)) {
            reply(false, "表单不存在、预填参数无效或请先退出当前房间");
            return false;
        }
        adminRevisions.erase(uuid);
        if (!requestId.empty()) reply(true, "已打开管理表单");
        return true;
    }
    if (op.starts_with("product_") || op == "armory_set_category") {
        auto const current = products::view();
        if (!fresh(current) || setup().isInSetup(uuid)) {
            updateFeedback(false, "商品操作已过期或正在选点，请刷新后操作");
            return false;
        }
        // A ticket can mutate at most once, even if the mutation ended up a no-op.
        adminRevisions.erase(uuid);
        try {
            if (op == "armory_set_category") {
                auto const category = p.at("category").get<std::string>();
                auto const* row = current.find({p.at("targetType").get<std::string>(), p.at("id").get<std::string>(),
                    p.at("skuId").get<std::string>()});
                if (row && row->target.type == "armory" && row->backingEnabled && !current.groups.at(row->key).archived
                    && (category == "primary" || category == "secondary")) {
                    ok = armory().setItemCategory(row->target.id,
                        category == "primary" ? ArmoryCategory::Primary : ArmoryCategory::Secondary, message);
                } else message = "只能切换具备有效军械模板的主副武器，且不能处于归档状态";
            } else {
                ok = products::mutate(current, op, {p.at("targetType").get<std::string>(), p.at("id").get<std::string>(),
                    p.at("skuId").get<std::string>()}, p, message);
            }
        } catch (std::exception const&) { message = "商品操作参数无效"; }
        if (ok) refreshAdmin(player, true, false, false);
        if (message.empty()) message = ok ? "管理员操作成功" : "商品操作失败，请刷新后重试";
        updateFeedback(ok, message);
        return ok;
    }
    if (op == "armory_to_shop" || op == "shop_toggle" || op == "shop_delete" || op == "armory_remove" || op == "kit_delete"
        || op == "shop_update_price") {
        updateFeedback(false, "旧版商品操作已停用，请刷新统一军械库后重试");
        return false;
    }

    if (op == "set_lobby" || op == "edit_lobby") {
        if (rooms().findPlayerRoom(uuid) || setup().isInSetup(uuid)) message = "请先退出当前房间或结束选点会话";
        else if (op == "set_lobby") ok = ConfigManager::getInstance().setGlobalLobby(playerLocation(player), &message);
        else {
            restoreInspect(player);
            ok = setup().startLobby(player, message);
        }
    } else if (op == "reload_all") {
        ok = reloadAdminData(message);
        std::string coverError;
        if (!rooms().templates().reloadPresentation(coverError)) {
            ok = false;
            message += "地图展示: " + coverError;
        }
        rooms().refreshMapPresentations(&player.getLevel());
        // These independent stores can partially reload; reconcile viewers even then.
        catalogChanged = roomsChanged = publishData = true;
    } else if (op == "setup_action") {
        auto const action = p.at("action").get<std::string>();
        auto const before = setup().activeSessionSnapshot(uuid);
        ok = setupAction(player, action, p, message);
        if (ok && action == "save") {
            if (!before.value("lobby", false)) pendingTemplateSync.push_back({before.at("id").get<std::string>(), rooms().currentTick()});
            else roomsChanged = true;
            message = before.value("lobby", false) ? "已保存大厅选点" : "已提交模板保存，请等待后台写入结果";
        }
    } else if (op == "template_room_rules") {
        ok = rooms().setRoomRules(p.at("id").get<std::string>(), p.at("expected").get<TemplateRoomRules>(),
                                  p.at("rules").get<TemplateRoomRules>(), message);
        roomsChanged = ok;
        if (ok) message = "模板规则已保存，仅对新房间生效";
    } else if (op == "template_rule") {
        auto const id = p.at("id").get<std::string>();
        auto const stored = rooms().templates().getTemplate(id);
        ok = rooms().setTemplateRule(stored ? stored->id : id, p.at("key").get<std::string>(), p.at("value").get<bool>(), message);
    } else if (op == "template_edit") {
        restoreInspect(player);
        ok = setup().startEditTemplate(player, p.at("id").get<std::string>(), message);
    } else if (op == "template_maintenance") {
        ok = rooms().templates().setMaintenance(p.at("id").get<std::string>(), p.at("maintenance").get<bool>(), message);
        roomsChanged = true;
    } else if (op == "template_delete") {
        auto const id = p.at("id").get<std::string>();
        ok = rooms().deleteTemplate(id, message);
        roomsChanged = true;
    } else if (op == "room_force") {
        auto* room = rooms().findRoom(p.at("roomId").get<std::string>());
        auto const action = p.at("action").get<std::string>();
        if (!room) message = "指定房间不存在";
        else if (action == "start") ok = room->forceStart(player.getLevel(), rooms().currentTick(), message);
        else if (action == "stop") {
            ok = room->forceStop(player.getLevel(), rooms().currentTick(), "管理员强制结束对局");
            if (!ok) message = "该房间没有可结束的对局";
        } else message = "未知房间干预操作";
        roomsChanged = true;
    } else if (op == "grant_test_currency") {
        std::int64_t points = 0, coins = 0;
        if (p.contains("killPoints")) economy::detail::readInteger(p.at("killPoints"), points);
        if (p.contains("arenaCoins")) economy::detail::readInteger(p.at("arenaCoins"), coins);
        auto const targetId = p.value("targetUuid", uuid);
        Player* target = nullptr;
        player.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& candidate) {
            if (!candidate.isSimulatedPlayer() && playerUuid(candidate) == targetId) target = &candidate;
            return target == nullptr;
        }});
        if (!target) message = "找不到在线目标玩家";
        else if (points < 0 || points > 1'000'000'000 || coins < 0 || coins > 1'000'000'000 || (points == 0 && coins == 0)) {
            message = "每种试验货币须在 0 到 1000000000 之间，且至少一种大于 0";
        } else {
            auto const nonce = mce::UUID::random().asString();
            auto const reason = "admin_test_grant:" + uuid;
            bool const killOk = points == 0 || economyService().grantCurrency(targetId, economy::CurrencyType::KillPoints, points, nonce + ":kp", reason);
            bool const coinOk = coins == 0 || economyService().grantCurrency(targetId, economy::CurrencyType::ArenaCoins, coins, nonce + ":ac", reason);
            ok = killOk && coinOk;
            sendInventory(*target);
            if (supportsWorkshop(*target)) gunsmithSync(*target);
            message = "发放结果 — 击杀点: " + std::to_string(killOk ? points : 0)
                + "，竞技币: " + std::to_string(coinOk ? coins : 0);
            if (!ok) message += "（未完成全部款项，请勿直接重试已到账的币种）";
        }
    } else if (fromForm && op == "form_saved") {
        // Form-only creation/editing calls use the same refresh and feedback path.
        ok = p.value("ok", true);
        message = p.value("message", std::string{});
        catalogChanged = p.value("catalogChanged", false);
        roomsChanged = p.value("roomsChanged", false);
        publishData = true;
    } else message = "未知管理员操作";

    if (ok || publishData) refreshAdmin(player, catalogChanged, roomsChanged);
    if (ok && message.empty()) message = "管理员操作成功";
    if (message.empty() && !ok) message = "操作失败";
    reply(ok, message);
    return ok;
}

void Entry::Impl::syncRoomLoadoutPreview(Player& player) {
    if (!allowAction(player)) return;
    // A preview failure must not interrupt room admission or opening the deployment UI.
    try { gunsmithSync(player); }
    catch (std::exception const& error) { logger().warn("无法同步房间配装预览: {}", error.what()); }
}

void Entry::Impl::gunsmithSync(Player& player) {
    auto const uuid = playerUuid(player);
    auto const shop = economyService().getCatalog();
    auto const own = ownership(uuid);
    auto const rows = armory().getAllItems();
    auto const& cfg = ConfigManager::getInstance().get().tacz;
    auto const locale = i18n::playerLocale(player);
    std::string packError;
    auto const pack = TaczPackCatalog::runtime(packError);
    json weapons = json::array(), attachments = json::array(), throwables = json::array();
    json loadouts = json::array(), presets = json::array();
    std::vector<std::pair<AttachmentSlot, std::string>> oemParts;
    std::unordered_set<std::string> knownAttachmentIds;
    std::vector<ArmoryItem const*> visibleAttachments;
    auto const resolveEntityId = shopEntityResolver(rows);
    auto const addUnique = [](std::vector<std::string>& ids, std::string const& id) {
        if (std::ranges::find(ids, id) == ids.end()) ids.push_back(id);
    };
    auto const priceOf = [](economy::ShopItem const* product) {
        return product ? static_cast<int>(std::clamp<int64_t>(product->price, 0, INT_MAX)) : 0;
    };
    auto const currencyOf = [](economy::ShopItem const* product) {
        return product ? economy::toString(product->currency) : std::string_view{"kill_points"};
    };
    for (auto const& item : rows) {
        if (!item.enabled || item.category != ArmoryCategory::Attachment || !item.attachmentSlot || item.taczEntityId.empty()) continue;
        bool const owned = unlocked(item, uuid, shop, own, rows);
        auto const* product = armory_access::resolveProduct(shop, item, resolveEntityId);
        if (!owned && !product) continue;
        visibleAttachments.push_back(&item);
        knownAttachmentIds.insert(item.taczEntityId);
        attachments.push_back(gunsmithDto(GunsmithAttachmentDto{item.taczEntityId, std::string(toSlotName(*item.attachmentSlot)),
                              ArmoryManager::displayLabel(item), owned, priceOf(product), std::string(currencyOf(product)), false}, item.id));
    }
    for (auto const& builtin : throwable_defaults::items) {
        auto const managed = std::ranges::find_if(rows, [&](ArmoryItem const& item) {
            return item.category == ArmoryCategory::Throwable && item.taczEntityId == builtin.itemId;
        });
        if (managed == rows.end()) {
            throwables.push_back({{"id", builtin.armoryId}, {"itemId", builtin.itemId},
                {"displayName", builtin.displayName}, {"unlocked", true}, {"price", 0}, {"currency", "kill_points"}});
        }
    }
    for (auto const& item : rows) {
        if (item.category == ArmoryCategory::Throwable && !item.taczEntityId.empty()) {
            bool const owned = unlocked(item, uuid, shop, own, rows);
            auto const* product = armory_access::resolveProduct(shop, item, resolveEntityId);
            if (item.enabled && (owned || product)) {
                throwables.push_back({{"id", item.id}, {"itemId", item.taczEntityId},
                    {"displayName", ArmoryManager::displayLabel(item)}, {"unlocked", owned},
                    {"price", priceOf(product)}, {"currency", currencyOf(product)}});
            }
            continue;
        }
        if (!item.enabled || !armory_access::isWeapon(item.category) || item.taczEntityId.empty()) continue;
        bool const owned = unlocked(item, uuid, shop, own, rows);
        auto const* product = armory_access::resolveProduct(shop, item, resolveEntityId);
        if (!owned && !product) continue;
        GunsmithWeaponDto dto{item.taczEntityId, ArmoryManager::displayLabel(item), std::string(toString(item.category)),
                              product ? product->caliber : item.defaultAmmoId, owned, item.allowModify, priceOf(product), {}, {}};
        auto const templateStack = item.allowModify ? TaczNbtCodec::decodeItemStack(item.rawItemNbtB64) : std::nullopt;
        if (pack && templateStack && templateStack->mUserData) for (auto const* attachment : visibleAttachments) {
            auto const slot = *attachment->attachmentSlot;
            auto const& id = attachment->taczEntityId;
            if (WhitelistAuditor::isAttachmentAllowedForWeapon(id, slot, item, rows)
                && pack->allows(item.taczEntityId, slot, id, TaczNbtCodec::selectedAdapter(*templateStack->mUserData, slot))
                && WhitelistAuditor::isCompatibleAttachment(*attachment, slot, item, {}, cfg)) {
                addUnique(dto.compatibleAttachmentIds, id);
            }
        }
        for (auto const& [slot, id] : WhitelistAuditor::extractFactoryOemAttachments(item, cfg)) {
            addUnique(dto.compatibleAttachmentIds, id);
            addUnique(dto.oemAttachmentIds, id);
            oemParts.emplace_back(slot, id);
        }
        auto weapon = gunsmithDto(dto, item.id, currencyOf(product));
        weapon["weaponType"] = weaponTypeOf(pack.get(), item.taczEntityId);
        weapons.push_back(std::move(weapon));
    }
    for (auto const& [slot, id] : oemParts) {
        // Keep any visible armory row's price/ownership; OEM access remains scoped to its weapon.
        if (!knownAttachmentIds.insert(id).second) continue;
        auto name = TaczPackCatalog::factoryOemDisplayName(TaczPackCatalog::displayNameForId(id, true),
            [locale](std::string const& label) { return i18n::trfLocale("gunsmith.factory_oem_name", locale, label); });
        attachments.push_back(gunsmithDto(GunsmithAttachmentDto{id, std::string(toSlotName(slot)),
            std::move(name), true, 0, "kill_points", true}));
    }
    auto const pref = db.getPreference(uuid).value_or(PlayerPreferenceRecord{});
    auto fill = [](GunsmithLoadoutSlotDto& dto, TaczGunMeta const& meta, bool primary) {
        auto& id = primary ? dto.primaryGunId : dto.secondaryGunId;
        auto& slots = primary ? dto.primaryAttachments : dto.secondaryAttachments;
        id = meta.gunId;
        for (size_t i = 0; i < meta.attachmentIds.size(); ++i) {
            if (!meta.attachmentIds[i].empty()) slots.emplace_back(toSlotName(static_cast<AttachmentSlot>(i)), meta.attachmentIds[i]);
        }
    };
    for (auto const& row : armory().getPlayerLoadouts(uuid)) {
        GunsmithLoadoutSlotDto dto;
        dto.slotIndex = row.slotIndex;
        dto.name = row.name;
        dto.isActive = pref.lastLoadoutRef == "custom:" + std::to_string(row.slotIndex);
        dto.meleeId = row.meleeArmoryId;
        if (!row.tacticalArmoryIds.empty()) dto.tacticalId = row.tacticalArmoryIds.front();
        if (row.tacticalArmoryIds.size() > 1) dto.tacticalId2 = row.tacticalArmoryIds[1];
        if (auto const* heavy = armoryRow(rows, row.heavyGunId, ArmoryCategory::Heavy))
            dto.heavyGunId = heavy->taczEntityId;
        auto const copy = [&](std::optional<CustomizedWeaponSpec> const& gun, bool primary) {
            if (!gun) return;
            TaczGunMeta meta;
            meta.gunId = gun->gunId;
            meta.attachmentIds = gun->attachments;
            fill(dto, meta, primary);
        };
        copy(row.primary, true);
        copy(row.secondary, false);
        loadouts.push_back(gunsmithDto(dto));
    }
    for (auto const& kit : armory().getEnabledKits()) {
        if (!kit.isDefault && !products::presetAccessible(shop, kit.id, own.contains(kit.id))) continue;
        GunsmithLoadoutSlotDto dto;
        dto.name = kit.displayName;
        for (auto const& item : kit.items) {
            if (auto stack = TaczNbtCodec::decodeItemStack(item.rawItemNbtB64)) {
                auto const meta = TaczNbtCodec::extractGunMeta(*stack);
                if (meta) {
                    auto const* weapon = armoryRow(rows, item.armoryItemId, ArmoryCategory::Primary);
                    if (!weapon) weapon = armoryRow(rows, item.armoryItemId, ArmoryCategory::Secondary);
                    if (!weapon) weapon = armoryRow(rows, item.armoryItemId, ArmoryCategory::Heavy);
                    if (!weapon) weapon = armoryRow(rows, meta->gunId, ArmoryCategory::Primary);
                    if (!weapon) weapon = armoryRow(rows, meta->gunId, ArmoryCategory::Secondary);
                    if (!weapon) weapon = armoryRow(rows, meta->gunId, ArmoryCategory::Heavy);
                    bool const heavy = armory_preview::isHeavyPresetGun(
                        weapon && weapon->category == ArmoryCategory::Heavy,
                        weaponTypeOf(pack.get(), meta->gunId), meta->gunId);
                    if (heavy) {
                        (void)armory_preview::selectFirstHeavyPresetGun(dto.heavyGunId, meta->gunId);
                        continue;
                    }
                    if (weapon && weapon->category == ArmoryCategory::Secondary) {
                        if (dto.secondaryGunId.empty()) fill(dto, *meta, false);
                    } else if (dto.primaryGunId.empty()) fill(dto, *meta, true);
                    else if (dto.secondaryGunId.empty()) fill(dto, *meta, false);
                }
            }
        }
        auto const tactical = armory().throwableItems(player, "kit:" + kit.id);
        for (size_t i = 0; i < tactical.size() && i < 2; ++i) {
            for (auto const& throwable : throwables) {
                if (throwable.value("itemId", std::string{}) != tactical[i]) continue;
                (i == 0 ? dto.tacticalId : dto.tacticalId2) = throwable.value("id", std::string{});
                break;
            }
        }
        json data = gunsmithDto(dto);
        data["presetId"] = kit.id;
        presets.push_back(std::move(data));
    }
    auto const* room = rooms().findPlayerRoom(uuid);
    auto const rules = room ? room->hostConfig() : HostConfigDto{};
    bool const canThrow = cfg.allowThrowables && throws::ready(player) && rules.allowThrowables;
    (void)gateway().sendGunsmithSync(player, {{"primaryReserveMagazines", cfg.primaryReserveMagazines},
        {"secondaryReserveMagazines", cfg.secondaryReserveMagazines}, {"allowThrowables", canThrow},
        {"allowHeavyWeapons", cfg.allowHeavyWeapons && rules.allowHeavyWeapons}, {"throwablesAvailable", canThrow},
        {"heavyWeaponsAvailable", cfg.allowHeavyWeapons}, {"throwableCount", room ? room->throwableCount() : cfg.throwableCount},
        {"heavyReserveMagazines", cfg.heavyReserveMagazines}, {"throwableRefillOnRespawn", cfg.throwableRefillOnRespawn},
        {"heavyRefillOnRespawn", cfg.heavyRefillOnRespawn}, {"throwableKillRefill", cfg.throwableKillRefill},
        {"heavyKillRefill", cfg.heavyKillRefill}, {"throwables", throwables}, {"weapons", weapons},
        {"attachments", attachments}, {"loadouts", loadouts}, {"presets", presets}});
}

void Entry::Impl::gunsmithAction(Player& player, GunsmithActionType action, json const& p) {
    if (!allowAction(player)) return;
    if (action == GunsmithActionType::StopInspect3D) {
        restoreInspect(player);
        (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback, {{"ok", true}, {"code", "inspect_stopped"}, {"message", ""}});
        return;
    }
    auto reply = [&](bool ok, std::string message) {
        auto const code = action == GunsmithActionType::SaveLoadout ? "loadout_saved"
            : action == GunsmithActionType::StartInspect3D ? "inspect_started" : "";
        if (*code == '\0') { sendFeedback(player, ok, std::move(message)); return; }
        if (!ok && message.empty()) message = playerText(player, "cmd.error.failed");
        (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback, {{"ok", ok}, {"code", code}, {"message", std::move(message)}});
    };
    if (action == GunsmithActionType::RequestSync) {
        auto const uuid = playerUuid(player);
        auto const* room = rooms().findPlayerRoom(uuid);
        auto const* member = room ? room->findPlayer(uuid) : nullptr;
        // Read-only deployment previews are also useful to eliminated SND participants.
        bool const canPreview = canUseDeployment(room, member) && room->config().bounds.contains(playerLocation(player));
        if (supportsWorkshop(player) || canPreview) gunsmithSync(player);
        else reply(false, playerText(player, "cmd.error.lobby_or_waiting_only"));
        return;
    }
    if (!supportsWorkshop(player)) { reply(false, playerText(player, "cmd.error.lobby_or_waiting_only")); return; }
    restoreInspect(player);
    int const slot = arena_detail::readInt(p.at("slotIndex"));
    if (slot < 1 || slot > ConfigManager::getInstance().get().loadout.maxCustomSlotsPerPlayer) {
        reply(false, {});
        return;
    }
    auto const uuid = playerUuid(player);
    auto const rows = armory().getAllItems();
    auto const own = ownership(uuid);
    auto const shop = economyService().getCatalog();
    auto const& cfg = ConfigManager::getInstance().get();
    std::string err;
    bool ok = false;
    if (action == GunsmithActionType::SaveLoadout) {
        PlayerCustomLoadout out;
        out.uuid = uuid;
        out.slotIndex = slot;
        out.name = p.at("name").get<std::string>();
        auto existing = armory().getPlayerLoadout(uuid, slot);
        if (existing) { out.source = existing->source; out.baseKitId = existing->baseKitId; }
        auto build = [&](bool primary, std::optional<CustomizedWeaponSpec>& target) {
            auto const gunId = p.value(primary ? "primaryGunId" : "secondaryGunId", std::string{});
            auto const parts = p.value(primary ? "primaryAttachments" : "secondaryAttachments", json::array());
            if (!parts.is_array() || parts.size() > kAttachmentSlotCount) return false;
            if (gunId.empty()) return parts.empty();
            auto const* row = armoryRow(rows, gunId, primary ? ArmoryCategory::Primary : ArmoryCategory::Secondary);
            if (!row || row->taczEntityId.empty() || !unlocked(*row, uuid, shop, own, rows)) return false;
            // Bind preset lookup to the validated base armory ID before reading either slot's attachments.
            // Only source/baseKitId from the existing server-side loadout identify a trusted preset.
            auto& spec = target.emplace();
            spec.baseArmoryId = row->id;
            spec.gunId = row->taczEntityId;
            auto const trustedTemplate = armory().trustedGunTemplateForLoadout(out, primary);
            for (auto const& pair : parts) {
                if (!pair.is_array() || pair.size() != 2) return false;
                auto const position = parseAttachmentSlot(pair.at(0).get<std::string>());
                if (!position) return false;
                auto& id = spec.attachments[static_cast<size_t>(*position)];
                if (!id.empty()) return false;
                auto const rawPartId = pair.at(1).get<std::string>();
                auto const* part = armoryRow(rows, rawPartId, ArmoryCategory::Attachment);
                auto const& partId = part ? part->taczEntityId : rawPartId;
                if (!WhitelistAuditor::isTrustedVirtualOemAttachment(*row, trustedTemplate, cfg.tacz, *position, partId)
                    && (!part || part->attachmentSlot != position || !unlocked(*part, uuid, shop, own, rows))) return false;
                id = partId;
            }
            auto audit = WhitelistAuditor::rebuildGunStack(*row, spec.attachments, rows, cfg.tacz, trustedTemplate);
            if (!audit.ok) { err = std::move(audit.error); return false; }
            spec.bakedItemNbtB64 = std::move(audit.bakedItemNbtB64);
            spec.fireMode = audit.meta.fireMode;
            return true;
        };
        auto addUtility = [&](char const* key, ArmoryCategory category, auto add) {
            auto const id = p.value(key, std::string{});
            if (id.empty()) return true;
            auto const* row = armoryRow(rows, id, category);
            if (!row) {
                auto const* builtin = category == ArmoryCategory::Throwable
                    ? throwable_defaults::findArmoryId(id) : nullptr;
                if (!builtin) return false;
                auto const managed = std::ranges::find_if(rows, [&](ArmoryItem const& item) {
                    return item.category == ArmoryCategory::Throwable && item.taczEntityId == builtin->itemId;
                });
                if (managed != rows.end()) return false;
                add(id);
                return true;
            }
            if (row->category != category || !unlocked(*row, uuid, shop, own, rows)) return false;
            add(row->id);
            return true;
        };
        auto addFirstTactical = [&] {
            auto const id = p.value("tacticalId", std::string{});
            if (id.empty()) return true;
            if (auto const* row = armoryRow(rows, id, ArmoryCategory::Tactical)) {
                if (!unlocked(*row, uuid, shop, own, rows)) return false;
                out.tacticalArmoryIds.push_back(row->id);
                return true;
            }
            return addUtility("tacticalId", ArmoryCategory::Throwable,
                [&](auto const& selected) { out.tacticalArmoryIds.push_back(selected); });
        };
        ok = !out.name.empty() && out.name.size() <= 64 && build(true, out.primary) && build(false, out.secondary)
            && (out.primary || out.secondary)
            && addUtility("meleeId", ArmoryCategory::Melee, [&](auto const& id) { out.meleeArmoryId = id; })
            && addFirstTactical()
            && addUtility("tacticalId2", ArmoryCategory::Throwable, [&](auto const& id) {
                // Preserve an empty A slot when only B was selected.
                if (out.tacticalArmoryIds.empty()) out.tacticalArmoryIds.emplace_back();
                out.tacticalArmoryIds.push_back(id);
            })
            && addUtility("heavyGunId", ArmoryCategory::Heavy, [&](auto const& id) { out.heavyGunId = id; })
            && db.upsertLoadout(out);
    } else if (action == GunsmithActionType::ClonePreset) {
        auto const id = p.at("presetId").get<std::string>();
        ok = armory().clonePresetToCustomSlot(uuid, slot, id, {}, err);
    } else if (action == GunsmithActionType::DeleteLoadout) {
        ok = db.deleteLoadout(uuid, slot);
        auto pref = db.getPreference(uuid);
        if (ok && pref && pref->lastLoadoutRef == "custom:" + std::to_string(slot)) {
            pref->lastLoadoutRef.clear();
            ok = db.upsertPreference(*pref);
        }
    }
    if (action == GunsmithActionType::SetActiveLoadout ||
        (action == GunsmithActionType::SaveLoadout && ok && p.value("equipAfterSave", false))) {
        ok = false;
        if (armory().getPlayerLoadout(uuid, slot)) {
            auto const ref = "custom:" + std::to_string(slot);
            if (auto* room = rooms().findPlayerRoom(uuid)) {
                auto const duringRespawn = canUseDeployment(room, room->findPlayer(uuid));
                ok = room->selectLoadout(player, ref, duringRespawn, err);
                if (ok) (void)gateway().sendRoomState(player, RoomSyncKind::WaitingSnapshot, room->waitingSnapshot(uuid));
            } else {
                auto record = db.getPreference(uuid).value_or(PlayerPreferenceRecord{});
                record.uuid = uuid;
                record.lastName = player.getRealName();
                record.lastLoadoutRef = ref;
                ok = db.upsertPreference(record);
            }
        }
    } else if (action == GunsmithActionType::StartInspect3D) {
        auto const weaponSlot = p.at("weaponSlot").get<std::string>();
        auto const loadout = armory().getPlayerLoadout(uuid, slot);
        if (loadout && (weaponSlot == "primary" || weaponSlot == "secondary") && !ArenaProtector::hasOpenVanillaScreen(player)) {
            bool const primary = weaponSlot == "primary";
            auto const& weapon = primary ? loadout->primary : loadout->secondary;
            auto const* row = weapon ? armoryRow(rows, weapon->baseArmoryId,
                primary ? ArmoryCategory::Primary : ArmoryCategory::Secondary) : nullptr;
            if (row && weapon && unlocked(*row, uuid, shop, own, rows)) {
                auto const trusted = armory().trustedGunTemplateForLoadout(*loadout, primary);
                auto audit = WhitelistAuditor::rebuildGunStack(*row, weapon->attachments, rows, cfg.tacz, trusted);
                // Stored loadouts can predate a delisting. Authorize installed parts as well as loose grants.
                if (audit.ok) for (std::size_t i = 0; i < kAttachmentSlotCount; ++i) {
                    auto const& id = audit.meta.attachmentIds[i];
                    auto const partSlot = static_cast<AttachmentSlot>(i);
                    if (id.empty() || WhitelistAuditor::isTrustedVirtualOemAttachment(*row, trusted, cfg.tacz, partSlot, id)) continue;
                    auto const* part = armoryRow(rows, id, ArmoryCategory::Attachment);
                    if (!part || part->attachmentSlot != partSlot || !unlocked(*part, uuid, shop, own, rows)) {
                        reply(false, playerText(player, "ui.gunsmith.attachment.locked"));
                        return;
                    }
                }
                auto stack = audit.ok ? TaczNbtCodec::decodeItemStack(audit.bakedItemNbtB64) : std::nullopt;
                if (stack && TaczGateway::isGunItem(*stack)) {
                    Inspect state;
                    if (auto const* room = rooms().findPlayerRoom(uuid)) state.roomId = room->config().id;
                    state.loadoutSlot = slot;
                    state.primary = primary;
                    state.baseArmoryId = row->id;
                    state.gunId = row->taczEntityId;
                    state.allowModify = row->allowModify;
                    state.lastSavedAttachments = weapon->attachments;
                    auto& inv = player.getInventory();
                    auto const& original = inv.getItem(0);
                    if (!isFunctionalItem(original) && !TaczNbtCodec::isInspectTemporary(original)) state.original = original;
                    state.originalSlot = player.getSelectedItemSlot();
                    std::vector<std::pair<int, ItemStack>> grants;
                    if (state.allowModify) {
                        for (auto const& part : rows) {
                            if (!part.attachmentSlot || part.taczEntityId.empty() || part.category != ArmoryCategory::Attachment
                                || !unlocked(part, uuid, shop, own, rows)
                                || !WhitelistAuditor::isAttachmentAllowedForWeapon(part.taczEntityId, *part.attachmentSlot, *row, rows)
                                || !WhitelistAuditor::isCompatibleAttachment(part, *part.attachmentSlot, *row, trusted, cfg.tacz)) continue;
                            if (!state.allowedAttachmentIds.insert(part.taczEntityId).second) continue;
                            auto decoded = TaczNbtCodec::decodeItemStack(part.rawItemNbtB64);
                            if (!decoded || !TaczNbtCodec::isTaczAttachment(*decoded, cfg.tacz)) continue;
                            for (int index = 9; index < std::min(36, inv.getContainerSize()); ++index) {
                                if (!inv.getItem(index).isNull() || std::ranges::find(state.tempAttachmentSlots, index) != state.tempAttachmentSlots.end()) continue;
                                decoded->set(1);
                                markInspectStack(*decoded);
                                state.tempAttachmentSlots.push_back(index);
                                grants.emplace_back(index, std::move(*decoded));
                                break;
                            }
                        }
                    }
                    emptyInspectMagazine(*stack);
                    TaczGateway::setAttachmentLock(*stack, !state.allowModify);
                    markInspectStack(*stack, true);
                    inspection.emplace(uuid, std::move(state));
                    inv.setItem(0, *stack);
                    for (auto const& [index, part] : grants) inv.setItem(index, part);
                    (void)player.setSelectedSlot(0);
                    player.refreshInventory();
                    (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback,
                        {{"ok", true}, {"code", "inspect_started"}, {"gunId", row->taczEntityId},
                         {"gunName", ArmoryManager::displayLabel(*row)}, {"allowModify", row->allowModify}, {"message", ""}});
                    return;
                }
                err = std::move(audit.error);
            }
        }
    }
    reply(ok, std::move(err));
    if (ok && action != GunsmithActionType::StartInspect3D) gunsmithSync(player);
}

void Entry::Impl::economyAction(Player& player, EconomyActionType action, json const& payload) {
    if (!allowAction(player)) return;
    auto const uuid = playerUuid(player);
    if (isInActiveMatch(rooms().findPlayerRoom(uuid))) {
        // The deployment gunsmith still uses read-only prices. Never allow purchases or supply activation here.
        if (action == EconomyActionType::RequestCatalog && supportsWorkshop(player)) {
            (void)gateway().sendEconomySync(player, EconomySyncKind::ShopCatalog, shopCatalogSnapshot());
        } else if (action == EconomyActionType::Purchase || action == EconomyActionType::ActivateSupply) {
            (void)gateway().sendEconomySync(player, EconomySyncKind::PurchaseResult, {{"ok", false}, {"message",
                playerText(player, action == EconomyActionType::Purchase ? "ui.shop.match_locked" : "economy.supply.not_allowed")}});
        }
        return;
    }
    if (action == EconomyActionType::RequestCatalog) {
        (void)gateway().sendEconomySync(player, EconomySyncKind::ShopCatalog, shopCatalogSnapshot());
        return;
    }
    if (action == EconomyActionType::RequestInventory) { sendInventory(player); return; }
    auto const locale = i18n::playerLocale(player);
    bool ok = false;
    std::string message;
    if (action == EconomyActionType::ActivateSupply) {
        auto const sku = payload.at("skuId").get<std::string>();
        auto const nonce = payload.at("txNonce").get<std::string>();
        if (!supportsWorkshop(player, false)) message = i18n::tr("economy.supply.not_allowed", locale);
        else {
            ok = !nonce.empty() && nonce.size() <= 128 && economyService().activateSupplyForNextMatch(uuid, sku, true);
            message = ok ? i18n::trfLocale("economy.supply.activated", locale, sku) : i18n::tr("economy.supply.unavailable", locale);
        }
    } else if (action == EconomyActionType::Purchase) {
        economy::PurchaseRequest req;
        req.uuid = uuid;
        req.txNonce = payload.at("txNonce").get<std::string>();
        req.skuId = payload.at("skuId").get<std::string>();
        economy::detail::readInteger(payload.at("quantity"), req.quantity);
        payload.at("expectedCurrency").get_to(req.expectedCurrency);
        economy::detail::readInteger(payload.at("expectedUnitPrice"), req.expectedUnitPrice);
        req.shopCatalogHash = payload.at("shopCatalogHash").get<std::string>();
        auto const stock = products::view();
        auto const result = economyService().executePurchase(req, stock.purchasePolicy(req.skuId));
        ok = result == PurchaseResult::Success || result == PurchaseResult::AlreadyProcessedIdempotent;
        auto const* product = stock.catalog.findItem(req.skuId);
        if (ok) message = i18n::trfLocale("economy.purchase.success", locale, product ? product->displayName : req.skuId, req.quantity);
        else if (result == PurchaseResult::PriceMismatch) {
            message = i18n::tr("economy.purchase.price_changed", locale);
            (void)gateway().sendEconomySync(player, EconomySyncKind::ShopCatalog, shopCatalogSnapshot());
        } else if (result == PurchaseResult::AlreadyOwned) message = i18n::tr("economy.purchase.already_owned", locale);
        else if (result == PurchaseResult::LimitReached) message = i18n::tr("economy.purchase.limit_reached", locale);
        else if (result == PurchaseResult::PrerequisiteMissing) message = i18n::trfLocale("economy.purchase.prerequisite_missing", locale,
            product ? product->prerequisiteItemId : std::string{});
        else if (result == PurchaseResult::ItemNotFound || result == PurchaseResult::Disabled) {
            message = i18n::tr("economy.purchase.unavailable", locale);
            (void)gateway().sendEconomySync(player, EconomySyncKind::ShopCatalog, shopCatalogSnapshot());
        }
        else if (result == PurchaseResult::InsufficientFunds) {
            auto const state = economyService().exportClientSnapshot(uuid);
            auto const key = req.expectedCurrency == economy::CurrencyType::KillPoints ? "killPoints" : "arenaCoins";
            auto const balance = state ? state->at("wallet").value(key, int64_t{0}) : 0;
            auto const shortage = req.quantity > 0 && req.expectedUnitPrice >= 0 && req.expectedUnitPrice <= INT64_MAX / req.quantity
                ? std::max<int64_t>(0, req.expectedUnitPrice * req.quantity - balance) : 0;
            message = i18n::trfLocale("economy.purchase.insufficient_funds", locale,
                i18n::tr(req.expectedCurrency == economy::CurrencyType::KillPoints ? "economy.currency.kill_points" : "economy.currency.arena_coin", locale),
                shortage);
        } else message = i18n::tr("economy.purchase.failed", locale);
    }
    (void)gateway().sendEconomySync(player, EconomySyncKind::PurchaseResult, {{"ok", ok}, {"message", message}});
    sendInventory(player);
    if (ok && action == EconomyActionType::Purchase && supportsWorkshop(player)) gunsmithSync(player);
}

bool Entry::Impl::handleUtility(Player& player, ItemStack const& item, BlockPos const* pos) {
    auto const kind = identifyFunctionalItem(item);
    if (!kind) return false;
    if (!allowAction(player)) return true;
    auto const uuid = playerUuid(player);
    auto const tick = rooms().currentTick();
    auto const& spec = specOf(*kind);
    if (spec.opOnly && !isOpPlayer(player)) return true;
    if (setup().isInSetup(uuid) && *kind != FunctionalItemKind::AdminPanel) {
        if (spec.setupSlot && identifyFunctionalItem(player.getSelectedItem()) == kind) {
            if (pos) {
                pendingSetupUses.erase(uuid);
                auto const before = setup().activeSessionSnapshot(uuid);
                setup().handleBlockInteract(player, *pos, tick);
                setupChanged(player, before);
            } else {
                // These are separate Bedrock hooks. Priority alone cannot order
                // the packets, so give the exact block click the rest of this tick.
                pendingSetupUses.insert_or_assign(uuid, PendingSetupUse{*kind, playerLocation(player).dimension, tick});
            }
        }
        return true;
    }
    if (spec.setupSlot) return true;
    if (auto const it = lastAction.find(uuid); it != lastAction.end() && tick - it->second < 3) return true;
    lastAction[uuid] = tick;
    auto* room = rooms().findPlayerRoom(uuid);
    auto const* member = room ? room->findPlayer(uuid) : nullptr;
    if (spec.hostOnly && (!member || !room->isHost(uuid))) return true;
    bool const waiting = member && isWaiting(room->state());
    bool const active = isInActiveMatch(room);
    bool const lobbyState = !room && lobbyUtilityAccess(player);
    using K = FunctionalItemKind;
    switch (*kind) {
    case K::LobbyHub: if (lobbyState) open(player, ScreenKind::PlayerHub); break;
    case K::GunsmithKit: if (supportsWorkshop(player)) open(player, ScreenKind::Gunsmith); break;
    case K::ArmoryShop: if (lobbyState) open(player, ScreenKind::ArmoryShop); break;
    case K::AdminPanel: if (!room) open(player, ScreenKind::AdminPanel); break;
    case K::TeamSelector:
        if (waiting) open(player, ScreenKind::WaitingHub, "team_select");
        break;
    case K::LoadoutSelector:
        if (waiting || canUseDeployment(room, member)) open(player, ScreenKind::WaitingHub);
        break;
    case K::ReadyToggle:
        // Preserve the room's existing countdown-cancellation rule for ready players.
        if (waiting || (member && room->state() == RoomState::Countdown)) {
            roomAction(player, RoomActionType::ToggleReady, json::object());
        }
        break;
    case K::HostConsole:
        if (waiting || active) open(player, ScreenKind::HostConsole);
        break;
    case K::LeaveRoom: (void)promptLeave(player); break;
    default: break; // OP tools are routed to SetupSessionManager above.
    }
    return true;
}

void Entry::Impl::installListeners() {
    auto& bus = ll::event::EventBus::getInstance();
    auto add = [&]<class Event>(auto handler, ll::event::EventPriority prio = ll::event::EventPriority::Normal) {
        auto listener = bus.emplaceListener<Event>(std::move(handler), prio);
        if (!listener) throw std::runtime_error("LeviLamina event listener registration failed");
        listeners.push_back(std::move(listener));
    };
    add.operator()<ll::event::ServerLevelTickEvent>([this](auto& event) {
        if (!enabled) return;
        auto const now = Clock::now();
        auto& level = event.level();
        bot_metrics::levelTick();
        auto const& bots = ConfigManager::getInstance().get().botSettings;
        if (appliedBots != bots && !shutdown->isShuttingDown()) {
            botnotice::configure({bots.hideAnnouncements, bots.compactConsole});
            if (appliedBots.enabled != bots.enabled || appliedBots.allowHostBots != bots.allowHostBots
                || appliedBots.maxPerRoom != bots.maxPerRoom || appliedBots.maxGlobal != bots.maxGlobal) {
                rooms().refreshBotPolicy(level);
            }
            appliedBots = bots;
        }
        flushSetupUses(level);
        auto const tick = rooms().currentTick() + 1;
        auto& maps = rooms().mapQueue();
        maps.setPreviousMspt(previousMspt);
        maps.tick(level, tick);
        shutdown->tick(level, tick);
        rooms().onServerTick(level);
        BotManager::getInstance().tick(level, tick);
        SpectateManager::getInstance().tick(level, tick);
        if (!shutdown->isShuttingDown()) {
            // Also covers /bo reload and the form reload path. A name-only edit must not replace armor.
            auto const& cfg = ConfigManager::getInstance().get();
            if (appliedUniforms != cfg.teamAppearance) {
                rooms().refreshTeamAppearance(level);
                appliedUniforms = cfg.teamAppearance;
            }
        }
        gateway().tick(level, tick);
        if (tick % 5 == 0) refreshOperatorStatus(level, tick % 20 == 0);
        CombatEngine::getInstance().onServerTickEnd(tick);
        setup().tick();
        auto& tags = NameTagManager::getInstance();
        if (shutdown->isShuttingDown()) tags.reset();
        else tags.tick(level, tick, ConfigManager::getInstance().get().nameTags,
                       [](std::string const& uuid) { return setup().isInSetup(uuid); });
        flushCoverImport(level);
        refreshSavedTemplates(level, tick);
        leave.pruneExpired(tick);
        if (!inspection.empty()) level.forEachPlayer(std::function<bool(Player&)>{[this](Player& player) {
            auto const uuid = playerUuid(player);
            if (auto it = inspection.find(uuid); it != inspection.end()) {
                auto* room = rooms().findPlayerRoom(uuid);
                auto const domain = room ? room->config().id : std::string{};
                if (it->second.roomId != domain || !supportsWorkshop(player)) restoreInspect(player, it->second.roomId == domain
                    && (!room || room->state() != RoomState::InGame) && !setup().isInSetup(uuid));
                else if (rooms().currentTick() % 10 == 0) {
                    try { syncInspectLoadout(player, true); }
                    catch (std::exception const& error) { logger().warn("Gun inspection sync failed: {}", error.what()); }
                }
            }
            return true;
        }});
        previousMspt = std::chrono::duration<double, std::milli>(Clock::now() - now).count();
    });
    add.operator()<ll::event::PlayerJoinEvent>([this](auto& event) {
        if (!enabled || event.isCancelled()) return;
        join(event.self());
    }, ll::event::EventPriority::Lowest);
    add.operator()<ll::event::PlayerDisconnectEvent>([this](auto& event) {
        if (!enabled) return;
        auto& player = event.self();
        auto const uuid = playerUuid(player);
        restoreInspect(player);
        leave.invalidate(uuid);
        knownOp.erase(uuid);
        knownGameType.erase(uuid);
        lastAction.erase(uuid);
        if (pendingCoverImport && pendingCoverImport->uuid == uuid) pendingCoverImport->uuid.clear();
        adminRevisions.erase(uuid);
        pendingSetupUses.erase(uuid);
        NameTagManager::getInstance().forget(player);
        AdminFormMenu::onPlayerDisconnect(player);
        rooms().onPlayerDisconnect(player);
        if (setup().hasEditReservation(uuid)) returnToLobby(player);
        setup().onPlayerDisconnect(uuid);
        gateway().onPlayerLeave(uuid);
    });
    add.operator()<ll::event::PlayerUseItemEvent>([this](auto& event) {
        if (enabled && !event.isCancelled() && handleUtility(event.self(), event.item())) event.cancel();
    }, ll::event::EventPriority::Normal);
    add.operator()<ll::event::PlayerSwingEvent>([this](auto& event) {
        auto& player = event.self();
        if (!enabled || !allowAction(player) || !isOpPlayer(player)) return;
        auto const uuid = playerUuid(player);
        if (!setup().isInSetup(uuid)) return;
        auto const before = setup().activeSessionSnapshot(uuid);
        if (setup().handleSwingAttack(player, rooms().currentTick())) setupChanged(player, before);
    }, ll::event::EventPriority::High);
    add.operator()<ll::event::PlayerInteractBlockEvent>([this](auto& event) {
        if (enabled && !event.isCancelled() && handleUtility(event.self(), event.item(), &event.blockPos())) event.cancel();
    }, ll::event::EventPriority::High);
    add.operator()<ll::event::PlayerDestroyBlockEvent>([this](auto& event) {
        auto& player = event.self();
        if (!enabled || !allowAction(player)) return;
        auto const uuid = playerUuid(player);
        if (!setup().isInSetup(uuid)) return;
        auto const before = setup().activeSessionSnapshot(uuid);
        if (setup().handleBlockAttack(player, event.pos(), rooms().currentTick())) {
            event.cancel();
            setupChanged(player, before);
        }
    }, ll::event::EventPriority::Highest);
    add.operator()<ll::event::ServerStoppingEvent>([this](auto&) {
        if (!enabled) return;
        clearGameCommandCallbacks();
        AdminFormMenu::clear();
        CombatEngine::getInstance().disable();
        BotManager::getInstance().despawnAllBots();
        clearPlayers(currentLevel());
    }, ll::event::EventPriority::High);
}

void Entry::Impl::clearPlayers(Level* level) {
    NameTagManager::getInstance().reset();
    if (level) {
        level->forEachPlayer(std::function<bool(Player&)>{[this](Player& player) {
            auto const uuid = playerUuid(player);
            restoreInspect(player);
            if (setup().isInSetup(uuid)) returnToLobby(player);
            return true;
        }});
    }
    rooms().shutdownAll(level);
    if (level) SpectateManager::getInstance().cleanupAll(*level);
    setup().clearAll();
    inspection.clear();
    knownOp.clear();
    knownGameType.clear();
    lastAction.clear();
    adminRevisions.clear();
    pendingSetupUses.clear();
    pendingTemplateSync.clear();
}

bool requestGameStop(bool force, std::string& error) {
    auto* level = currentLevel();
    if (!activeShutdown || !level) { error = i18n::tr("cmd.error.world_unavailable"); return false; }
    if (!activeShutdown->beginGracefulShutdown(*level, force, i18n::tr("cmd.gamestop.desc"), stopCallbacks)) {
        error = i18n::tr("cmd.gamestop.already_running");
        return false;
    }
    return true;
}

Entry::Entry() : mImpl(std::make_unique<Impl>()) {}
Entry::~Entry() = default;
Entry& Entry::getInstance() { static Entry instance; return instance; }

bool Entry::load() {
    if (mImpl->loaded) return true;
    auto const mod = ll::mod::NativeMod::current();
    if (!mod) return false;
    auto const version = ll::getLoaderVersion();
    if (!gamemod_tacz::supportsLoader(version.major, version.minor, version.patch, version.preRelease.has_value())) {
        logger().error("BedrockOps (server) requires stable LeviLamina {}, got {}", gamemod_tacz::loaderRange, version.to_string());
        return false;
    }
    std::string error;
    if (!TaczGateway::checkRuntimeAbi(error)) {
        logger().error("TaCZ SDK 运行时检查失败: {}", error);
        return false;
    }
    mImpl->dataDir = mod->getDataDir();
    auto& config = ConfigManager::getInstance();
    auto const configPath = mod->getConfigDir() / "config.json";
    auto const dbPath = mImpl->dataDir / "gamemod.db";
    auto const shop = mImpl->dataDir / "shop.json";
    // Check precursor state before ConfigManager::load or SQLite may create it.
    // Empty loader-created directories and external working-directory assets are not evidence.
    try {
        namespace fs = std::filesystem;
        bool priorInstallation = false;
        auto const dataStatus = fs::symlink_status(mImpl->dataDir);
        if (dataStatus.type() != fs::file_type::not_found) {
            if (!fs::is_directory(dataStatus)) throw std::runtime_error("BedrockOps 数据根不是普通目录");
            auto const present = [](fs::path const& p) { return fs::symlink_status(p).type() != fs::file_type::not_found; };
            for (auto const* name : {"gamemod.db", "gamemod.db-wal", "gamemod.db-shm", "gamemod.db-journal",
                                     "armory.json", "kits.json", "slot_ledger.json"}) {
                if (present(mImpl->dataDir / name)) { priorInstallation = true; break; }
            }
            auto const templates = mImpl->dataDir / "templates";
            auto const templateStatus = fs::symlink_status(templates);
            if (!priorInstallation && fs::is_directory(templateStatus)) {
                for (auto const& item : fs::directory_iterator(templates)) {
                    auto const id = item.path().filename().string();
                    if (arena_detail::isTemplateId(id) && fs::is_directory(item.symlink_status())
                        && present(item.path() / "template.json") && present(item.path() / (id + ".sgpk"))) {
                        priorInstallation = true;
                        break;
                    }
                }
            } else if (templateStatus.type() != fs::file_type::not_found && !fs::is_directory(templateStatus)) {
                throw std::runtime_error("BedrockOps 模板根不是普通目录");
            }
        }
        if (!EconomyService::prepareShopCatalog(shop, priorInstallation, &error)) {
            logger().error("无法准备 BedrockOps 商城: {}", error);
            return false;
        }
    } catch (std::exception const& ex) {
        logger().error("无法安全检查 BedrockOps 持久数据: {}", ex.what());
        return false;
    }
    if (!config.load(configPath, &error)) {
        logger().error("无法加载 BedrockOps 配置: {}", error);
        return false;
    }
    if (!i18n::init({}, config.get().language)) logger().warn("无法加载 BedrockOps 语言资源");
    if (!mImpl->db.open(dbPath, &error) || !economyService().open(dbPath, shop, &error)) {
        logger().error("无法打开 BedrockOps 数据库或商城: {}", error);
        mImpl->db.close();
        return false;
    }
    WeaponProgression::getInstance().initialize(&mImpl->db);
    armory().initialize(mImpl->dataDir, &mImpl->db);
    mImpl->loaded = true;
    return true;
}

bool Entry::enable() {
    if (mImpl->enabled) return true;
    if (!mImpl->loaded || !mImpl->db.isOpen()) return false;
    auto* impl = mImpl.get();
    auto const& cfg = ConfigManager::getInstance().get();
    std::string status;
    if (!TaczGateway::checkRuntimeAbi(status)) {
        logger().error("TaCZ SDK 运行时检查失败: {}", status);
        return false;
    }
    if (!armory().reload(status) || !rooms().initialize(impl->dataDir, &impl->db, status)) {
        logger().error("无法初始化军械库或动态房间: {}", status);
        return false;
    }
    if (!armory().ensureShopArmoryBacked(economyService().getCatalog(), status)) logger().warn("商城军械模板补录未完成: {}", status);
    if (!HologramLibFacade::getInstance().initialize(cfg.hologramLib.minApiVersion, status)) {
        logger().warn("HologramLib 不可用: {}", status);
    }
    impl->enabled = true;
    try {
        impl->appliedBots = cfg.botSettings;
        botnotice::configure({cfg.botSettings.hideAnnouncements, cfg.botSettings.compactConsole});
        if (!botnotice::enable()) logger().warn("AI 公告过滤未完全启用，请检查服务端日志");
        bot_metrics::enable();
        BotManager::enableAimSync();
        impl->shutdown = std::make_unique<GracefulShutdown>(rooms().mapQueue(), rooms().slots());
        stopCallbacks = {
            .onDespawnBots = [] { BotManager::getInstance().despawnAllBots(); },
            .onClearRooms = [impl] { impl->clearPlayers(currentLevel()); },
            // Both connections share gamemod.db. Checkpointing main flushes committed pages from both.
            .onWalCheckpoint = [] {
                if (!economyService().checkpointWal()) throw std::runtime_error("gamemod.db WAL checkpoint failed");
            },
            .onError = [](auto const& error) { logger().error("{}", i18n::trf("cmd.gamestop.save_failed", error)); },
        };
        if (!impl->shutdown->installStopHook(stopCallbacks)) throw std::runtime_error("原生 stop 命令拦截未安装");
        activeShutdown = impl->shutdown.get();
        auto& protector = ArenaProtector::getInstance();
        protector.setCallbacks([impl](Player const& p) {
            return PlayerProtectionState{rooms().findPlayerRoom(playerUuid(p)) != nullptr, setup().isInSetup(playerUuid(p)), isOpPlayer(p), impl->inspection.contains(playerUuid(p))};
        }, [](int dim, float x, float y, float z) { return rooms().isPointInAnyProtectedArea(dim, x, y, z); });
        protector.setRoomDestructionPolicy([](int dim, float x, float y, float z) { return rooms().destructionPolicy(dim, x, y, z); },
            [](BlockSource const& source, BlockPos const& pos) { rooms().recordDirty(source, pos); });
        protector.enable();
        CombatEngine::getInstance().enable();
        gateway().setRequireCompanionClient(true);
        gateway().enable({
            .onRoomAction = [impl](Player& player, RoomActionType action, json const& data) {
                try { impl->roomAction(player, action, data); }
                catch (std::exception const&) {
                    if (action == RoomActionType::CreateRoom) {
                        (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback,
                            {{"ok", false}, {"code", "build_failed"}, {"message", playerText(player, "cmd.error.failed")}});
                    } else sendFeedback(player, false);
                }
            },
            .onGunsmithAction = [impl](Player& player, GunsmithActionType action, json const& data) {
                try { impl->gunsmithAction(player, action, data); }
                catch (std::exception const&) {
                    if (action == GunsmithActionType::StartInspect3D || action == GunsmithActionType::SaveLoadout) {
                        if (action == GunsmithActionType::StartInspect3D) impl->restoreInspect(player);
                        (void)gateway().sendRoomState(player, RoomSyncKind::ActionFeedback, {{"ok", false},
                            {"code", action == GunsmithActionType::StartInspect3D ? "inspect_started" : "loadout_saved"},
                            {"message", playerText(player, "cmd.error.failed")}});
                    } else sendFeedback(player, false);
                }
            },
            .onEconomyAction = [impl](Player& player, EconomyActionType action, json const& data) {
                try { impl->economyAction(player, action, data); } catch (std::exception const&) {
                    (void)gateway().sendEconomySync(player, EconomySyncKind::PurchaseResult,
                        {{"ok", false}, {"message", playerText(player, "economy.purchase.failed")}});
                }
            },
            .onClientAccepted = [impl](Player& player) { if (impl->allowAction(player)) impl->lobby(player); },
            .onGetCatalogHashes = [](std::string& a, std::string& shopHash) {
                a = std::to_string(std::hash<std::string>{}(json(armory().getAllItems()).dump()));
                shopHash = economyService().getCatalog().catalogHash;
            },
            .isBotPlayer = [](Player const& player) { return player.isSimulatedPlayer(); },
            .onMapPresentation = [impl](Player& player, std::string_view scope, std::string const& id) {
                return impl->mapPresentation(player, scope, id);
            },
            .onReadLocalCover = [path = impl->dataDir](std::string_view sha256) {
                return map_covers::readImported(path, sha256);
            },
        });
        AdminFormMenu::bind({
            .canOpen = [impl](Player const& player) {
                return impl->allowAction(player) && !rooms().findPlayerRoom(playerUuid(player));
            },
            .execute = [impl](Player& player, json const& payload) { return impl->adminCommand(player, payload, true); },
            .openNative = [impl](Player& player) { impl->open(player, ScreenKind::AdminPanel); },
        });
        rooms().setBeforeInventoryReset([impl](Player& p) { impl->restoreInspect(p); });
        setRoomLoadoutPreviewSync([impl](Player& p) { impl->syncRoomLoadoutPreview(p); });
        rooms().setOnRoomsChanged([impl] {
            if (auto* level = currentLevel()) impl->refreshRoomAdmins(*level);
        });
        // equipLoadoutToPlayer invokes this after releasing the armory mutex.
        armory().setItemAccessPredicate([impl](std::string_view uuid, ArmoryItem const& item) {
            auto const id = std::string(uuid);
            auto const rows = armory().getAllItems();
            auto const shop = economyService().getCatalog();
            auto const owned = ownership(id);
            return impl->unlocked(item, id, shop, owned, rows);
        });
        logger().debug("正在注册游戏与登录事件");
        impl->installListeners();
        if (auto* level = currentLevel()) level->forEachPlayer(std::function<bool(Player&)>{[impl](Player& player) {
            impl->join(player);
            return true;
        }});
        logger().debug("正在注册服务端指令");
        registerGameCommands({
            [impl](Player& p) { impl->open(p, rooms().findPlayerRoom(playerUuid(p)) ? ScreenKind::WaitingHub : ScreenKind::PlayerHub); },
            [impl](Player& p) { impl->open(p, ScreenKind::Gunsmith); },
            [impl](Player& p) { impl->open(p, ScreenKind::WaitingHub); },
            [impl](Level& level) {
                auto const catalog = shopCatalogSnapshot();
                auto const roomList = rooms().roomListSnapshot();
                level.forEachPlayer(std::function<bool(Player&)>{[&](Player& viewer) {
                    if (!impl->allowAction(viewer)) return true;
                    impl->sendAdminSnapshot(viewer);
                    auto const* room = rooms().findPlayerRoom(playerUuid(viewer));
                    if (!room || room->state() == RoomState::Unconfigured) {
                        (void)gateway().sendRoomState(viewer, RoomSyncKind::RoomList, roomList);
                        impl->lobby(viewer);
                    }
                    (void)gateway().sendEconomySync(viewer, EconomySyncKind::ShopCatalog, catalog);
                    sendInventory(viewer);
                    if (supportsWorkshop(viewer)) impl->gunsmithSync(viewer);
                    return true;
                }});
            },
        });
    } catch (std::exception const& error) {
        logger().error("无法启用 BedrockOps: {}", error.what());
        disable();
        return false;
    }
    return true;
}

bool Entry::disable() {
    if (!mImpl->enabled) return true;
    mImpl->enabled = false;
    mImpl->pendingCoverImport.reset(); // Join owned worker on lifecycle stop, never on a game tick.
    setRoomLoadoutPreviewSync({});
    rooms().setOnRoomsChanged({});
    armory().setItemAccessPredicate({});
    activeShutdown = nullptr;
    stopCallbacks = {};
    mImpl->shutdown.reset();
    clearGameCommandCallbacks();
    AdminFormMenu::clear();
    CombatEngine::getInstance().disable();
    BotManager::getInstance().despawnAllBots();
    mImpl->clearPlayers(currentLevel());
    botnav::BotNavigation::getInstance().shutdown();
    botnotice::disable();
    BotManager::disableAimSync();
    bot_metrics::disable();
    gateway().disable();
    ArenaProtector::getInstance().disable();
    auto& bus = ll::event::EventBus::getInstance();
    for (auto const& listener : mImpl->listeners) bus.removeListener(listener);
    mImpl->listeners.clear();
    HologramLibFacade::getInstance().shutdown();
    rooms().setBeforeInventoryReset({});
    rooms().releaseRuntime();
    return true;
}

bool Entry::unload() {
    disable();
    WeaponProgression::getInstance().initialize(nullptr);
    economyService().close();
    mImpl->db.close();
    mImpl->loaded = false;
    return true;
}
} // namespace gamemod_tacz

LL_REGISTER_MOD(gamemod_tacz::Entry, gamemod_tacz::Entry::getInstance());
