#include "armory/ArmoryManager.h"

#include "admin/ProductAdmin.h"
#include "economy/EconomyService.h"

#include "armory/TaczNbtCodec.h"
#include "armory/TaczPackCatalog.h"
#include "armory/ThrowableDefaults.h"
#include "armory/WeaponProgression.h"
#include "armory/WeaponRules.h"
#include "armory/WhitelistAuditor.h"
#include "core/Config.h"
#include "core/I18n.h"
#include "economy/EconomyTypes.h"
#include "integration/TaczAdapter.h"
#include "integration/TaczGateway.h"
#include "integration/ThrowBridge.h"
#include "storage/JsonStorage.h"
#include "storage/SqliteDb.h"

#include "mc/deps/shared_types/legacy/actor/ArmorSlot.h"
#include "mc/platform/UUID.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/item/ItemStack.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace gamemod_tacz {

namespace {

constexpr size_t kMaxTacticalPerLoadout = 6;



[[nodiscard]] int64_t nowEpochSeconds() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

[[nodiscard]] std::optional<int> parseStrictInt(std::string_view text) noexcept {
    if (text.empty()) {
        return std::nullopt;
    }
    int   value = 0;
    auto* begin = text.data();
    auto* end   = text.data() + text.size();
    auto  res   = std::from_chars(begin, end, value);
    if (res.ec != std::errc{} || res.ptr != end) {
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] std::string sanitizeSlug(std::string_view raw) {
    // Prefer the part after ':' for namespaced IDs (e.g. "tacz:scope_acog" -> "scope_acog").
    if (auto const colon = raw.find(':'); colon != std::string_view::npos && colon + 1 < raw.size()) {
        raw = raw.substr(colon + 1);
    }
    std::string out;
    out.reserve(raw.size());
    for (char const ch : raw) {
        unsigned char const uc = static_cast<unsigned char>(ch);
        if ((uc >= 'a' && uc <= 'z') || (uc >= '0' && uc <= '9') || ch == '_' || ch == '-') {
            out.push_back(ch);
        } else if (uc >= 'A' && uc <= 'Z') {
            out.push_back(static_cast<char>(uc + ('a' - 'A')));
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.front() == '_') {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out;
}

[[nodiscard]] bool hasAnyAttachment(std::array<std::string, kAttachmentSlotCount> const& arr) noexcept {
    for (auto const& id : arr) {
        if (!id.empty()) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::string resolveStackLabel(ItemStack const& stack, std::string const& fallback,
                                            std::string_view taczId, bool attachment) {
    if (std::string custom = stack.getCustomName(); !custom.empty()) {
        return custom;
    }
    if (!taczId.empty()) return TaczPackCatalog::displayNameForId(taczId, attachment);
    if (std::string desc = stack.getDescriptionName(); !desc.empty() && !desc.starts_with("item.tacz:")) return desc;
    return fallback;
}

[[nodiscard]] CustomizedWeaponSpec buildWeaponSpecFromArmoryItem(ArmoryItem const& item) {
    CustomizedWeaponSpec spec;
    spec.baseArmoryId    = item.id;
    spec.gunId           = item.taczEntityId;
    spec.fireMode        = "AUTO";
    spec.bakedItemNbtB64 = item.rawItemNbtB64;

    if (!item.rawItemNbtB64.empty()) {
        if (auto stackOpt = TaczNbtCodec::decodeItemStack(item.rawItemNbtB64); stackOpt && !stackOpt->isNull()) {
            if (auto meta = TaczNbtCodec::extractGunMeta(*stackOpt)) {
                if (!meta->gunId.empty()) {
                    spec.gunId = meta->gunId;
                }
                if (!meta->fireMode.empty()) {
                    spec.fireMode = meta->fireMode;
                }
                spec.attachments = meta->attachmentIds;
            }
        }
    }
    return spec;
}

void clearPlayerEquipment(Player& player) {
    Inventory& inv = player.getInventory();
    inv.clearInventory(-1);
    player.setArmor(SharedTypes::Legacy::ArmorSlot::Head, ItemStack::EMPTY_ITEM());
    player.setArmor(SharedTypes::Legacy::ArmorSlot::Torso, ItemStack::EMPTY_ITEM());
    player.setArmor(SharedTypes::Legacy::ArmorSlot::Legs, ItemStack::EMPTY_ITEM());
    player.setArmor(SharedTypes::Legacy::ArmorSlot::Feet, ItemStack::EMPTY_ITEM());
    player.setOffhandSlot(ItemStack::EMPTY_ITEM());
}

// A legacy/malformed gun must not bypass the native lock by failing SDK identity detection.
[[nodiscard]] bool prepareMatchStack(ItemStack& stack, TaczConfig const& cfg) {
    if (stack.isNull() || TaczNbtCodec::isRetiredRefitItem(stack)) return false;
    if (!TaczGateway::isGunItem(stack)) {
        auto const type = detail::toAsciiLower(stack.getTypeName());
        if (type == "tacz:modern_kinetic_gun" || type == detail::toAsciiLower(cfg.gunItemId)) return false;
        TaczNbtCodec::lockMatchEquipment(stack);
        return true;
    }
    TaczGateway::setAttachmentLock(stack, true);
    return TaczGateway::hasAttachmentLock(stack);
}

void placeInSlotOrAdd(Inventory& inv, int preferredSlot, ItemStack& stack) {
    if (stack.isNull()) {
        return;
    }
    int const invSize = inv.getContainerSize();
    if (preferredSlot >= 0 && preferredSlot < invSize && inv.getItem(preferredSlot).isNull()) {
        inv.setItem(preferredSlot, stack);
        return;
    }
    inv.add(stack);
}

} // namespace

ArmoryManager& ArmoryManager::getInstance() {
    static ArmoryManager instance;
    return instance;
}

void ArmoryManager::initialize(std::filesystem::path const& dataDir, SqliteDb* db) {
    {
        std::lock_guard lock(mMutex);
        mDataDir    = dataDir;
        mArmoryPath = dataDir / "armory.json";
        mKitsPath   = dataDir / "kits.json";
        mDb         = db;
        mHasLoaded  = false;
        mArmory     = {};
        mKits       = {};
    }
}

bool ArmoryManager::reload(std::string& outError) {
    outError.clear();
    TaczPackCatalog::checkForPackChanges();
    // Prime the catalogue while the registered TaCZ mod is active; an unavailable
    // catalogue does not prevent trusted administrator kits or non-TaCZ rooms.
    std::string packStatus;
    auto const pack = TaczPackCatalog::runtime(packStatus);
    std::lock_guard lock(mMutex);

    std::string armoryErr;
    ArmoryData  loadedArmory = JsonStorage::loadArmory(mArmoryPath, &armoryErr);
    if (!armoryErr.empty()) {
        outError = armoryErr;
        return false;
    }

    for (auto& row : loadedArmory.items) {
        if (armory_access::isWeapon(row.category)) {
            auto const* info = pack ? pack->gun(row.taczEntityId) : nullptr;
            if ((info && (info->gunType == "rpg" || info->gunType == "rocket_launcher"))
                || row.taczEntityId == "tacz:rpg7" || row.taczEntityId == "tacz:m320")
                row.category = ArmoryCategory::Heavy;
        } else if (row.iconItemId.starts_with("bedrock_throw:")) {
            row.category = ArmoryCategory::Throwable;
            row.taczEntityId = row.iconItemId;
        }
    }
    std::string kitsErr;
    KitsData    loadedKits = JsonStorage::loadKits(mKitsPath, &kitsErr);
    if (!kitsErr.empty()) {
        outError = kitsErr;
        return false;
    }

    // A live reload may adjust presentation but cannot orphan/rebind an item or kit
    // that can already be referenced by a loadout, purchase, or another SKU.
    for (auto const& old : mArmory.items) {
        auto const next = std::ranges::find(loadedArmory.items, old.id, &ArmoryItem::id);
        if (next == loadedArmory.items.end() || products::armoryKey(*next) != products::armoryKey(old)
            || next->enabled != old.enabled || next->category != old.category
            || next->rawItemNbtB64 != old.rawItemNbtB64 || next->attachmentSlot != old.attachmentSlot) {
            outError = "重载不能移除或改绑已有军械：" + old.id;
            return false;
        }
    }
    for (auto const& old : mKits.kits) {
        auto const next = std::ranges::find(loadedKits.kits, old.id, &PresetKit::id);
        if (next == loadedKits.kits.end() || next->enabled != old.enabled || next->items != old.items) {
            outError = "重载不能移除或替换已有套装：" + old.id;
            return false;
        }
    }
    std::unordered_set<std::string> itemIds, kitIds;
    for (auto const& item : loadedArmory.items) if (!itemIds.insert(detail::toAsciiLower(item.id)).second) {
        outError = "重载军械 ID 重复：" + item.id;
        return false;
    }
    for (auto const& kit : loadedKits.kits) if (!kitIds.insert(detail::toAsciiLower(kit.id)).second) {
        outError = "重载套装 ID 重复：" + kit.id;
        return false;
    }
    auto const catalog = economy::EconomyService::getInstance().getCatalog();
    if (mHasLoaded) for (auto const& item : loadedArmory.items) {
        if (findItemLocked(item.id)) continue;
        auto const key = products::armoryKey(item);
        if (std::ranges::any_of(mArmory.items, [&](auto const& old) { return products::armoryKey(old) == key; })
            || products::groupState(catalog, key, loadedArmory.items).archived) {
            outError = "重载不能重新录入已有或归档军械的别名：" + item.id;
            return false;
        }
    }
    if (mHasLoaded) for (auto const& kit : loadedKits.kits) {
        if (!findKitLocked(kit.id) && products::groupState(catalog, products::presetKey(kit.id), loadedArmory.items).archived) {
            outError = "重载不能重新录入归档套装：" + kit.id;
            return false;
        }
    }
    mArmory = std::move(loadedArmory);
    mKits   = std::move(loadedKits);
    mHasLoaded = true;
    products::invalidate();
    return true;
}

bool ArmoryManager::saveArmory(std::string* outError) const {
    std::lock_guard lock(mMutex);
    return saveArmoryLocked(outError);
}

bool ArmoryManager::saveKits(std::string* outError) const {
    std::lock_guard lock(mMutex);
    return saveKitsLocked(outError);
}

bool ArmoryManager::saveArmoryLocked(std::string* outError) const {
    if (mArmoryPath.empty()) {
        if (outError) {
            *outError = "ArmoryManager 尚未初始化，无法保存 armory.json";
        }
        return false;
    }
    return JsonStorage::saveArmory(mArmoryPath, mArmory, outError);
}

bool ArmoryManager::saveKitsLocked(std::string* outError) const {
    if (mKitsPath.empty()) {
        if (outError) {
            *outError = "ArmoryManager 尚未初始化，无法保存 kits.json";
        }
        return false;
    }
    return JsonStorage::saveKits(mKitsPath, mKits, outError);
}

std::vector<ArmoryItem> ArmoryManager::getAllItems() const {
    std::lock_guard lock(mMutex);
    return mArmory.items;
}

std::optional<ArmoryItem> ArmoryManager::findItemLocked(std::string const& id) const {
    if (id.empty()) {
        return std::nullopt;
    }
    for (auto const& item : mArmory.items) {
        if (item.id == id) {
            return item;
        }
    }
    return std::nullopt;
}

std::optional<ArmoryItem> ArmoryManager::findItem(std::string const& id) const {
    std::lock_guard lock(mMutex);
    return findItemLocked(id);
}

std::optional<ArmoryItem>
ArmoryManager::findItemByTaczEntityIdLocked(ArmoryCategory cat, std::string const& taczId) const {
    if (taczId.empty()) {
        return std::nullopt;
    }
    for (auto const& item : mArmory.items) {
        if (item.category == cat && item.taczEntityId == taczId) {
            return item;
        }
    }
    return std::nullopt;
}

std::optional<ArmoryItem> ArmoryManager::findItemByTaczEntityId(ArmoryCategory cat, std::string const& taczId) const {
    std::lock_guard lock(mMutex);
    return findItemByTaczEntityIdLocked(cat, taczId);
}

std::vector<ArmoryItem> ArmoryManager::getEnabledItems(ArmoryCategory cat) const {
    std::lock_guard         lock(mMutex);
    std::vector<ArmoryItem> result;
    for (auto const& item : mArmory.items) {
        if (item.enabled && item.category == cat) {
            result.push_back(item);
        }
    }
    return result;
}

std::vector<ArmoryItem> ArmoryManager::getAttachmentsForSlot(
    AttachmentSlot slot, std::string const& baseWeaponId, std::string const& trustedTemplateB64
) const {
    TaczPackCatalog::checkForPackChanges();
    std::lock_guard lock(mMutex);
    auto const base = findItemLocked(baseWeaponId);
    auto const& cfg = ConfigManager::getInstance().get().tacz;
    if (!base || !base->enabled || !base->allowModify) return {};
    std::vector<ArmoryItem> result;
    for (auto const& item : mArmory.items) {
        if (!item.enabled || item.category != ArmoryCategory::Attachment) continue;
        if (!WhitelistAuditor::isAttachmentAllowedForWeapon(item.taczEntityId, slot, *base, mArmory.items)) continue;
        if (WhitelistAuditor::isCompatibleAttachment(item, slot, *base, trustedTemplateB64, cfg)) result.push_back(item);
    }
    return result;
}

std::string ArmoryManager::trustedGunTemplateForLoadout(PlayerCustomLoadout const& loadout, bool primary) const {
    if (loadout.source != LoadoutSourceType::FromPresetClone || loadout.baseKitId.empty()) return {};
    auto const& weapon = primary ? loadout.primary : loadout.secondary;
    if (!weapon || weapon->baseArmoryId.empty()) return {};
    auto const kit = findKit(loadout.baseKitId);
    if (!kit || !kit->enabled || !kit->allowCustomizeBase) return {};
    // Reject ambiguity. A saved player may never nominate an arbitrary B64 stack.
    std::string result;
    for (auto const& item : kit->items) {
        if (item.armoryItemId != weapon->baseArmoryId || item.rawItemNbtB64.empty()) continue;
        if (!result.empty() && result != item.rawItemNbtB64) return {};
        result = item.rawItemNbtB64;
    }
    return result;
}

std::vector<PresetKit> ArmoryManager::getAllKits() const {
    std::lock_guard lock(mMutex);
    return mKits.kits;
}

std::vector<PresetKit> ArmoryManager::getEnabledKits() const {
    std::lock_guard        lock(mMutex);
    std::vector<PresetKit> result;
    for (auto const& kit : mKits.kits) {
        if (kit.enabled) {
            result.push_back(kit);
        }
    }
    return result;
}

std::optional<PresetKit> ArmoryManager::findKitLocked(std::string const& id) const {
    if (id.empty()) {
        return std::nullopt;
    }
    for (auto const& kit : mKits.kits) {
        if (kit.id == id) {
            return kit;
        }
    }
    return std::nullopt;
}

std::optional<PresetKit> ArmoryManager::findKit(std::string const& id) const {
    std::lock_guard lock(mMutex);
    return findKitLocked(id);
}

std::optional<PresetKit> ArmoryManager::getDefaultKitLocked() const {
    for (auto const& kit : mKits.kits) {
        if (kit.enabled && kit.isDefault) {
            return kit;
        }
    }
    for (auto const& kit : mKits.kits) {
        if (kit.enabled) {
            return kit;
        }
    }
    return std::nullopt;
}

std::optional<PresetKit> ArmoryManager::getDefaultKit() const {
    auto const catalog = economy::EconomyService::getInstance().getCatalog();
    auto const kits = getEnabledKits();
    auto const adminDefault = std::ranges::find_if(kits, [](auto const& kit) { return kit.isDefault && !kit.items.empty(); });
    if (adminDefault != kits.end()) return *adminDefault;
    auto const fallback = std::ranges::find_if(kits, [&](auto const& kit) {
        return !kit.items.empty() && products::presetAccessible(catalog, kit.id, false);
    });
    return fallback != kits.end() ? std::optional<PresetKit>{*fallback} : std::nullopt;
}

bool ArmoryManager::canUsePreset(std::string const& uuid, std::string const& kitId) const {
    auto const kit = findKit(kitId);
    if (!kit || !kit->enabled || kit->items.empty()) return false;
    // Explicit administrator defaults are gameplay grants, not storefront offers.
    if (kit->isDefault) return true;
    auto& service = economy::EconomyService::getInstance();
    auto const catalog = service.getCatalog();
    if (products::presetAccessible(catalog, kitId, false)) return true;
    if (uuid.empty()) return false;
    if (auto const data = service.exportClientSnapshot(uuid)) {
        auto const& owned = data->at("ownerships");
        if (std::ranges::any_of(owned, [&](auto const& row) { return row.at("itemId") == kitId; })) return true;
    }
    // A saved selection preserves the reference, not proof of entitlement.
    return false;
}

std::string ArmoryManager::matchArmoryIdForStackLocked(ItemStack const& stack) const {
    if (stack.isNull()) return {};
    auto unique = [&](auto const& predicate) -> std::string {
        std::string id;
        for (auto const& item : mArmory.items) {
            if (!item.enabled || !predicate(item)) continue;
            if (!id.empty()) return {};
            id = item.id;
        }
        return id;
    };
    auto const& cfg = ConfigManager::getInstance().get().tacz;
    if (TaczNbtCodec::isTaczGun(stack, cfg)) {
        auto const meta = TaczNbtCodec::extractGunMeta(stack);
        auto gun = stack.clone();
        gun.set(1);
        auto const exact = TaczNbtCodec::encodeItemStack(gun);
        auto matchesGun = [&](ArmoryItem const& item) {
            return (item.category == ArmoryCategory::Primary || item.category == ArmoryCategory::Secondary
                    || item.category == ArmoryCategory::Heavy)
                && item.taczEntityId == meta->gunId;
        };
        if (!exact.empty()) {
            auto const matches = std::ranges::count_if(mArmory.items, [&](ArmoryItem const& item) {
                return item.enabled && matchesGun(item) && item.rawItemNbtB64 == exact;
            });
            if (matches > 1) return {};
            if (matches == 1) return unique([&](ArmoryItem const& item) { return matchesGun(item) && item.rawItemNbtB64 == exact; });
        }
        return unique(matchesGun);
    }
    if (TaczNbtCodec::isTaczAttachment(stack, cfg)) {
        auto const id = TaczNbtCodec::extractAttachmentId(stack);
        return unique([&](ArmoryItem const& item) { return item.category == ArmoryCategory::Attachment && item.taczEntityId == *id; });
    }
    auto const exact = TaczNbtCodec::encodeItemStack(stack);
    if (!exact.empty()) {
        auto matched = unique([&](ArmoryItem const& item) { return item.rawItemNbtB64 == exact; });
        if (!matched.empty()) return matched;
    }
    auto const type = detail::toAsciiLower(stack.getTypeName());
    return unique([&](ArmoryItem const& item) {
        return (item.category == ArmoryCategory::Melee || item.category == ArmoryCategory::Tactical)
            && detail::toAsciiLower(item.iconItemId) == type;
    });
}

bool ArmoryManager::resolveAutoCategory(ItemStack const& stack, std::optional<ArmoryCategory>& outCategory,
                                        std::optional<AttachmentSlot>& outSlot, std::string& outError) {
    outCategory.reset();
    outSlot.reset();
    outError.clear();
    auto const& cfg = ConfigManager::getInstance().get().tacz;
    if (throws::known(stack.getTypeName())) {
        outCategory = ArmoryCategory::Throwable;
        return true;
    }
    if (TaczNbtCodec::isTaczGun(stack, cfg)) {
        auto const catalog = TaczPackCatalog::runtime(outError);
        auto const meta = TaczNbtCodec::extractGunMeta(stack);
        if (auto const* info = catalog && meta ? catalog->gun(meta->gunId) : nullptr) {
            outCategory = info->gunType == "rpg" || info->gunType == "rocket_launcher"
                ? ArmoryCategory::Heavy : info->isPistol ? ArmoryCategory::Secondary : ArmoryCategory::Primary;
            return true;
        }
    } else if (TaczNbtCodec::isTaczAttachment(stack, cfg)) {
        auto const catalog = TaczPackCatalog::runtime(outError);
        auto const id = TaczNbtCodec::extractAttachmentId(stack);
        if (catalog && id && (outSlot = catalog->attachmentSlot(*id))) {
            outCategory = ArmoryCategory::Attachment;
            return true;
        }
    }
    outError = i18n::tr("armory.category.auto_unrecognized");
    return false;
}

std::string ArmoryManager::displayLabel(ArmoryItem const& item) {
    if (item.category == ArmoryCategory::Throwable) {
        auto label = throwable_defaults::displayNameFor(item.id, item.displayName);
        if (label == item.displayName) label = throwable_defaults::displayNameFor(item.taczEntityId, item.displayName);
        if (label != item.displayName || !label.empty()) return std::string(label);
    }
    if (!item.displayName.empty() && !item.displayName.starts_with("item.tacz:")) return item.displayName;
    if (!item.taczEntityId.empty()) return TaczPackCatalog::displayNameForId(item.taczEntityId, item.category == ArmoryCategory::Attachment);
    return item.id;
}

void ArmoryManager::addShopTaczIdentities(nlohmann::json& catalog) const {
    auto const rows = getAllItems();
    for (auto& item : catalog.at("items")) {
        auto const& id = item.at("itemId").get_ref<std::string const&>();
        item["taczEntityId"] = resolveShopTaczEntityId(id, rows);
    }
}

bool ArmoryManager::ensureShopArmoryBacked(economy::ShopCatalog const& shop, std::string& error) {
    auto const index = TaczPackCatalog::runtime(error);
    if (!index) return false;
    auto rows = getAllItems();
    for (auto const& product : shop.items) {
        bool const attachment = product.category == economy::ShopCategory::Attachment;
        bool const weapon = product.category == economy::ShopCategory::Primary || product.category == economy::ShopCategory::Secondary;
        if (!product.permanent || (!attachment && !weapon)) continue;
        auto const key = products::productKey(product, rows);
        auto const state = products::groupState(shop, key, rows);
        if (!product.enabled || state.archived) continue;
        std::string const id(resolveShopTaczEntityId(product.itemId, rows));
        if (id.empty() || std::ranges::any_of(rows, [&](auto const& row) {
            return row.id == product.itemId || products::armoryKey(row) == key;
        })) continue;
        // Bootstrap only a legacy listed SKU. Never regenerate an archived template
        // or synthesize a suffixed alias to get around an existing row.
        auto const* gun = weapon ? index->gun(id) : nullptr;
        auto const slot = attachment ? index->attachmentSlot(id) : std::nullopt;
        if (!gun && !slot) continue;
        auto const& armoryId = product.itemId;
        auto stack = gun ? TaczGateway::buildGunStack(id, 0, false) : TaczGateway::buildAttachmentStack(id);
        if (stack.isNull()) continue;
        auto const category = gun ? (gun->gunType == "rpg" || gun->gunType == "rocket_launcher"
            ? ArmoryCategory::Heavy : gun->isPistol ? ArmoryCategory::Secondary : ArmoryCategory::Primary)
            : ArmoryCategory::Attachment;
        if (!addItemFromStack(stack, category, armoryId, product.displayName, false, gun != nullptr, slot, {}, error)) return false;
        rows = getAllItems();
    }
    return true;
}

bool ArmoryManager::addItemFromStack(
    ItemStack const&              stack,
    ArmoryCategory                cat,
    std::string const&            id,
    std::string const&            displayName,
    bool                          isBareGun,
    bool                          allowModify,
    std::optional<AttachmentSlot> attSlot,
    std::string const&            ammoIdHint,
    std::string&                  outError
) {
    outError.clear();
    if (stack.isNull()) {
        outError = "物品为空，无法上架到军械库";
        return false;
    }
    if (id.empty()) {
        outError = "军械库物品 ID 不能为空";
        return false;
    }

    auto const& taczCfg = ConfigManager::getInstance().get().tacz;
    if (throws::known(stack.getTypeName())) cat = ArmoryCategory::Throwable;
    bool const weapon = armory_access::isWeapon(cat);
    bool const gun = TaczNbtCodec::isTaczGun(stack, taczCfg);
    bool const attachment = TaczNbtCodec::isTaczAttachment(stack, taczCfg);
    if ((cat == ArmoryCategory::Attachment && !attachment) || (isBareGun && (!weapon || !gun))
        || ((weapon || cat == ArmoryCategory::Attachment) && !gun && !attachment && TaczNbtCodec::isTaczItemType(stack, taczCfg))
        || (attachment && cat != ArmoryCategory::Attachment) || (gun && !weapon)
        || TaczNbtCodec::isRetiredRefitItem(stack)
        || TaczNbtCodec::readCustomTag(stack, std::string(TaczNbtCodec::kActionTagKey))) {
        outError = "物品类型或原生 TaCZ 身份不符合军械库分类";
        return false;
    }
    std::string packReason;
    auto const catalog = TaczPackCatalog::runtime(packReason);
    std::string ammoId = ammoIdHint;
    auto const gunMeta = gun ? TaczNbtCodec::extractGunMeta(stack) : std::nullopt;
    if (gunMeta && catalog) {
        auto const* facts = catalog->gun(gunMeta->gunId);
        if (!facts || (!ammoId.empty() && ammoId != facts->ammoId)) {
            outError = "TaCZ 枪包身份或登记弹种不匹配：" + gunMeta->gunId;
            return false;
        }
        if (facts->gunType == "rpg" || facts->gunType == "rocket_launcher") cat = ArmoryCategory::Heavy;
        else if (cat == ArmoryCategory::Heavy) { outError = "该武器不属于重型武器"; return false; }
        ammoId = facts->ammoId;
    }
    auto const attId = attachment ? TaczNbtCodec::extractAttachmentId(stack) : std::nullopt;
    if (attId && catalog) {
        auto const actualSlot = catalog->attachmentSlot(*attId);
        if (!actualSlot || (attSlot && *attSlot != *actualSlot)) {
            outError = "配件槽位与 TaCZ 枪包登记不一致：" + *attId;
            return false;
        }
        attSlot = actualSlot;
    }
    ItemStack cleanStack = stack.clone();
    if (isBareGun) TaczNbtCodec::clearInstalledAttachments(cleanStack);
    if (gun || attachment) cleanStack.set(1);
    std::string const encoded = TaczNbtCodec::encodeItemStack(cleanStack);
    if (encoded.empty()) {
        outError = "序列化物品 NBT 失败";
        return false;
    }

    ArmoryItem item;
    item.id            = id;
    item.category      = cat;
    item.iconItemId    = cleanStack.getTypeName().empty() ? std::string("minecraft:iron_horse_armor")
                                                          : cleanStack.getTypeName();
    item.lore          = cleanStack.getCustomLore();
    item.isBareGun     = isBareGun;
    item.allowModify   = allowModify;
    item.attachmentSlot = attSlot;
    item.defaultAmmoId = ammoId;
    if (cat == ArmoryCategory::Primary) {
        item.defaultAmmoStacks = 3;
    } else if (cat == ArmoryCategory::Secondary) {
        item.defaultAmmoStacks = 2;
    } else if (cat == ArmoryCategory::Heavy) {
        item.defaultAmmoStacks = 1;
    } else {
        item.defaultAmmoStacks = 0;
    }
    item.rawItemNbtB64 = encoded;
    item.enabled       = true;

    if (cat == ArmoryCategory::Throwable) item.taczEntityId = stack.getTypeName();
    if (attId) item.taczEntityId = *attId;
    if (gunMeta) item.taczEntityId = gunMeta->gunId;
    item.displayName = !displayName.empty() && !displayName.starts_with("item.tacz:") ? displayName
        : resolveStackLabel(cleanStack, id, item.taczEntityId, attachment);

    std::lock_guard lock(mMutex);
    auto const key = products::armoryKey(item);
    if (std::ranges::any_of(mArmory.items, [&](auto const& old) {
        return detail::toAsciiLower(old.id) == detail::toAsciiLower(id) || (products::armoryKey(old) == key
            && (!armory_access::isWeapon(old.category) || old.rawItemNbtB64 == item.rawItemNbtB64));
    })) {
        outError = "军械 ID 或物品已入库，不能用重新入库覆盖";
        return false;
    }
    auto rows = mArmory.items;
    rows.push_back(item);
    auto const shop = economy::EconomyService::getInstance().getCatalog();
    auto const group = products::groupState(shop, key, rows);
    if (group.archived || std::ranges::any_of(shop.items, [&](auto const& sku) {
        return products::productKey(sku, mArmory.items) != products::productKey(sku, rows)
            && (!sku.enabled || detail::toAsciiLower(sku.itemId) != detail::toAsciiLower(id));
    })) {
        outError = "不能重新录入归档军械或改绑历史商品";
        return false;
    }
    mArmory.items.push_back(std::move(item));
    if (saveArmoryLocked(&outError)) { products::invalidate(); return true; }
    mArmory.items.pop_back();
    return false;
}

bool ArmoryManager::setItemCategory(std::string const& id, ArmoryCategory newCat, std::string& outError) {
    outError.clear();
    auto const isWeapon = [](ArmoryCategory category) {
        return category == ArmoryCategory::Primary || category == ArmoryCategory::Secondary;
    };
    std::lock_guard lock(mMutex);
    auto const item = std::ranges::find(mArmory.items, id, &ArmoryItem::id);
    if (item == mArmory.items.end() || !isWeapon(item->category) || !isWeapon(newCat)) {
        outError = "仅支持在主武器与副武器之间切换";
        return false;
    }
    if (products::groupState(economy::EconomyService::getInstance().getCatalog(), products::armoryKey(*item), mArmory.items).archived) {
        outError = "已归档物品须先恢复";
        return false;
    }
    auto const oldCat = item->category;
    auto const oldAmmoStacks = item->defaultAmmoStacks;
    item->category = newCat;
    item->defaultAmmoStacks = newCat == ArmoryCategory::Primary ? 3 : (newCat == ArmoryCategory::Secondary ? 2 : 1);
    if (saveArmoryLocked(&outError)) { products::invalidate(); return true; }
    item->category = oldCat;
    item->defaultAmmoStacks = oldAmmoStacks;
    return false;
}

std::vector<std::string> ArmoryManager::throwableItems(Player& player, std::string const& loadoutRef) const {
    std::vector<ArmoryItem> rows;
    std::vector<PresetKit> kits;
    ItemAccessPredicate access;
    {
        std::lock_guard lock(mMutex);
        rows = mArmory.items;
        kits = mKits.kits;
        access = mItemAccessPredicate;
    }
    auto allowed = [&](ArmoryItem const& item) {
        return item.enabled && item.category == ArmoryCategory::Throwable && !item.taczEntityId.empty()
            && (!access || access(player.getUuid().asString(), item));
    };
    std::string effective = loadoutRef.empty() ? resolveDefaultLoadoutRef() : loadoutRef;
    std::vector<std::string> result;
    auto resolve = [&](std::string const& id) -> std::optional<std::string> {
        auto const row = std::ranges::find(rows, id, &ArmoryItem::id);
        if (row != rows.end()) {
            if (allowed(*row) && row->category == ArmoryCategory::Throwable && throws::known(row->taczEntityId))
                return row->taczEntityId;
            return std::nullopt;
        }
        if (auto const* builtin = throwable_defaults::findArmoryId(id)) {
            auto const managed = std::ranges::find_if(rows, [&](ArmoryItem const& item) {
                return item.category == ArmoryCategory::Throwable && item.taczEntityId == builtin->itemId;
            });
            if (managed == rows.end()) {
                if (throws::known(std::string(builtin->itemId))) return std::string(builtin->itemId);
            } else if (allowed(*managed) && throws::known(managed->taczEntityId)) {
                return managed->taczEntityId;
            }
        }
        return std::nullopt;
    };
    if (effective.starts_with("custom:")) {
        auto slot = parseStrictInt(std::string_view(effective).substr(7));
        if (slot) if (auto loadout = getPlayerLoadout(player.getUuid().asString(), *slot)) {
            result = throwable_defaults::resolveSelected(loadout->tacticalArmoryIds, resolve);
        }
    } else if (effective.starts_with("kit:")) {
        auto const id = effective.substr(4);
        auto const kit = std::ranges::find(kits, id, &PresetKit::id);
        if (kit != kits.end() && kit->enabled && canUsePreset(player.getUuid().asString(), id)) {
            for (auto const& slot : kit->items) {
                if (result.size() == 2) break;
                auto itemId = resolve(slot.armoryItemId);
                if (slot.armoryItemId.empty()) {
                    auto stack = TaczNbtCodec::decodeItemStack(slot.rawItemNbtB64);
                    if (!stack || TaczNbtCodec::readCustomTag(*stack, std::string(TaczNbtCodec::kActionTagKey))) continue;
                    auto const type = stack->getTypeName();
                    for (auto const& builtin : throwable_defaults::items) {
                        if (type == builtin.itemId) {
                            itemId = resolve(std::string(builtin.armoryId));
                            break;
                        }
                    }
                }
                if (itemId) result.push_back(std::move(*itemId));
            }
        }
    }
    return result;
}

bool ArmoryManager::removeItem(std::string const& id, std::string& outError) {
    return products::changeSourceArchive("armory", id, true, outError);
}

bool ArmoryManager::setWeaponUnlockPrice(std::string const& id, int price, std::string& outError) {
    outError.clear();
    if (price < 0 || price > 1000000) {
        outError = "武器解锁价格必须在 0 到 1000000 之间";
        return false;
    }
    std::lock_guard lock(mMutex);
    auto const item = std::ranges::find(mArmory.items, id, &ArmoryItem::id);
    if (item == mArmory.items.end() || !item->enabled || !armory_access::isWeapon(item->category)) {
        outError = "只能为已上架的枪械设定价格";
        return false;
    }
    int const previous = item->requiredKills;
    item->requiredKills = price;
    if (saveArmoryLocked(&outError)) { products::invalidate(); return true; }
    item->requiredKills = previous;
    return false;
}

int ArmoryManager::importChestToArmory(
    Level&                        level,
    BlockLocation const&          chestLoc,
    std::optional<ArmoryCategory>  category,
    std::optional<AttachmentSlot> defaultSlot,
    std::vector<std::string>&     outImportedIds,
    std::string&                  outError
) {
    outImportedIds.clear();
    outError.clear();

    auto chestItems = TaczAdapter::readChestContents(level, chestLoc, outError);
    if (!outError.empty()) {
        return 0;
    }

    auto const& taczCfg = ConfigManager::getInstance().get().tacz;
    std::string packReason;
    auto const catalog = TaczPackCatalog::runtime(packReason);
    std::unordered_set<std::string> seenBatchKeys;
    int importedCount = 0;
    std::lock_guard lock(mMutex);
    auto const previous = mArmory;
    auto const shop = economy::EconomyService::getInstance().getCatalog();

    for (std::size_t idx = 0; idx < chestItems.size(); ++idx) {
        ItemStack const& raw = chestItems[idx];
        if (raw.isNull() || TaczNbtCodec::isRetiredRefitItem(raw)
            || TaczNbtCodec::readCustomTag(raw, std::string(TaczNbtCodec::kActionTagKey))) continue;
        auto chosen = category;
        auto slot = defaultSlot;
        if (!chosen) {
            std::optional<AttachmentSlot> recognizedSlot;
            std::string ignored;
            if (!resolveAutoCategory(raw, chosen, recognizedSlot, ignored)) continue;
            if (recognizedSlot) {
                if (slot && slot != recognizedSlot) continue;
                slot = recognizedSlot;
            } else slot.reset();
        }
        auto cat = throws::known(raw.getTypeName()) ? ArmoryCategory::Throwable : *chosen;
        bool const weapon = armory_access::isWeapon(cat);
        bool const gun = TaczNbtCodec::isTaczGun(raw, taczCfg);
        bool const attachment = TaczNbtCodec::isTaczAttachment(raw, taczCfg);
        if ((cat == ArmoryCategory::Attachment && !attachment) || (attachment && cat != ArmoryCategory::Attachment)
            || (gun && !weapon) || (weapon && !gun && TaczNbtCodec::isTaczItemType(raw, taczCfg))) continue;
        ItemStack cleanStack = raw.clone();
        if (gun || attachment) cleanStack.set(1);
        std::string taczEntityId, ammoId;
        if (cat == ArmoryCategory::Throwable) taczEntityId = raw.getTypeName();
        bool bare = false;
        if (attachment) {
            taczEntityId = *TaczNbtCodec::extractAttachmentId(cleanStack);
            if (catalog) {
                auto const actual = catalog->attachmentSlot(taczEntityId);
                if (!actual || (slot && *slot != *actual)) continue;
                slot = actual;
            }
        } else if (gun) {
            auto const meta = TaczNbtCodec::extractGunMeta(cleanStack);
            taczEntityId = meta->gunId;
            bare = !hasAnyAttachment(meta->attachmentIds);
            if (catalog) {
                auto const* facts = catalog->gun(taczEntityId);
                if (!facts) continue;
                if (facts->gunType == "rpg" || facts->gunType == "rocket_launcher") cat = ArmoryCategory::Heavy;
                else if (cat == ArmoryCategory::Heavy) continue;
                ammoId = facts->ammoId;
            }
        }
        auto const encoded = TaczNbtCodec::encodeItemStack(cleanStack);
        if (encoded.empty() || !seenBatchKeys.insert(encoded).second) continue;

        std::string baseSlug = sanitizeSlug(!taczEntityId.empty() ? taczEntityId : cleanStack.getTypeName());
        if (baseSlug.empty()) {
            baseSlug = std::string(toString(cat)) + "_" + std::to_string(idx);
        }

        // Preserve differently configured versions of the same TaCZ weapon and their prices.
        std::string finalId = baseSlug;
        auto const existingIt = std::ranges::find_if(mArmory.items, [&](ArmoryItem const& item) {
            return item.category == cat && item.rawItemNbtB64 == encoded;
        });
        if (existingIt != mArmory.items.end()) {
            finalId = existingIt->id;
        } else {
            int suffix = 2;
            while (findItemLocked(finalId).has_value()) {
                finalId = baseSlug + "_" + std::to_string(suffix++);
            }
        }

        ArmoryItem entry;
        entry.id             = finalId;
        entry.category       = cat;
        entry.displayName    = resolveStackLabel(cleanStack, finalId, taczEntityId, attachment);
        entry.iconItemId     = cleanStack.getTypeName().empty() ? std::string("minecraft:iron_horse_armor")
                                                                : cleanStack.getTypeName();
        entry.lore           = cleanStack.getCustomLore();
        entry.isBareGun      = bare;
        entry.allowModify    = true;
        entry.attachmentSlot = slot;
        entry.taczEntityId   = taczEntityId;
        entry.defaultAmmoStacks =
            (cat == ArmoryCategory::Primary) ? 3 : (cat == ArmoryCategory::Secondary ? 2 : (cat == ArmoryCategory::Heavy ? 1 : 0));
        entry.rawItemNbtB64 = encoded;
        entry.defaultAmmoId = ammoId;
        entry.enabled       = true;

        // Matching imports are not updates: that would overwrite a template and
        // resurrect disabled/archived identities. Distinct weapon configurations
        // still share one commerce group and can remain separate templates.
        auto const key = products::armoryKey(entry);
        if (existingIt != mArmory.items.end() || std::ranges::any_of(mArmory.items, [&](auto const& old) {
            return products::armoryKey(old) == key && (!weapon || old.rawItemNbtB64 == encoded);
        })) continue;
        auto candidate = mArmory.items;
        candidate.push_back(entry);
        if (products::groupState(shop, key, candidate).archived || std::ranges::any_of(shop.items, [&](auto const& sku) {
            return products::productKey(sku, mArmory.items) != products::productKey(sku, candidate)
                && (!sku.enabled || detail::toAsciiLower(sku.itemId) != detail::toAsciiLower(finalId));
        })) continue;
        mArmory.items.push_back(std::move(entry));

        outImportedIds.push_back(finalId);
        ++importedCount;
    }

    if (importedCount == 0) {
        outError = category ? "箱子中没有找到可导入的有效物品" : i18n::tr("armory.category.auto_empty_chest");
        return 0;
    }

    if (!saveArmoryLocked(&outError)) {
        mArmory = previous;
        outImportedIds.clear();
        return 0;
    }
    products::invalidate();
    return importedCount;
}

bool ArmoryManager::upsertKitLocked(
    std::string const&           kitId,
    std::string const&           displayName,
    bool                         isDefault,
    std::vector<KitSlotItem>     items,
    std::string const&           iconItemId,
    std::optional<BlockLocation> previewChestLoc,
    std::string&                 outError
) {
    if (kitId.empty()) {
        outError = "套装 ID 不能为空";
        return false;
    }
    if (items.empty()) {
        outError = "套装物品列表为空";
        return false;
    }

    auto it = std::ranges::find_if(mKits.kits, [&](auto const& kit) {
        return detail::toAsciiLower(kit.id) == detail::toAsciiLower(kitId);
    });
    auto const group = products::groupState(economy::EconomyService::getInstance().getCatalog(), products::presetKey(kitId), mArmory.items);
    if (group.archived || (it != mKits.kits.end() && (it->id != kitId || !it->enabled || group.count != 0))) {
        outError = "不能重新录入归档套装、相同 ID 的别名或改写已有商品的套装";
        return false;
    }
    auto const previous = mKits;
    if (isDefault) {
        for (auto& existing : mKits.kits) {
            existing.isDefault = false;
        }
    }
    if (it != mKits.kits.end()) {
        it->displayName = !displayName.empty() ? displayName : kitId;
        it->isDefault   = isDefault;
        it->items       = std::move(items);
        if (!iconItemId.empty()) {
            it->iconItemId = iconItemId;
        }
        it->previewChestLoc = previewChestLoc;
        it->enabled         = true;
    } else {
        PresetKit kit;
        kit.id                 = kitId;
        kit.displayName        = !displayName.empty() ? displayName : kitId;
        kit.iconItemId         = !iconItemId.empty() ? iconItemId : std::string("minecraft:iron_chestplate");
        kit.isDefault          = isDefault;
        kit.allowCustomizeBase = true;
        kit.items              = std::move(items);
        kit.previewChestLoc    = previewChestLoc;
        kit.enabled            = true;
        mKits.kits.push_back(std::move(kit));
    }

    if (saveKitsLocked(&outError)) { products::invalidate(); return true; }
    mKits = previous;
    return false;
}

bool ArmoryManager::createOrUpdateKitFromHand(
    Player const&      op,
    std::string const& kitId,
    std::string const& displayName,
    bool               isDefault,
    std::string&       outError
) {
    outError.clear();
    auto const& stack = op.getSelectedItem();
    if (stack.isNull() || TaczNbtCodec::isRetiredRefitItem(stack)
        || TaczNbtCodec::readCustomTag(stack, std::string(TaczNbtCodec::kActionTagKey)).has_value()) {
        outError = "请手持可保存为套装的物品";
        return false;
    }
    auto encoded = TaczNbtCodec::encodeItemStack(stack);
    if (encoded.empty()) {
        outError = "无法保存手持物品数据";
        return false;
    }
    std::lock_guard lock(mMutex);
    std::vector<KitSlotItem> items;
    items.push_back({.hotbarSlot = 0, .rawItemNbtB64 = std::move(encoded), .armoryItemId = matchArmoryIdForStackLocked(stack)});
    return upsertKitLocked(kitId, displayName, isDefault, std::move(items), stack.getTypeName(), std::nullopt, outError);
}

bool ArmoryManager::createOrUpdateKitFromInventory(
    Player const&      op,
    std::string const& kitId,
    std::string const& displayName,
    bool               isDefault,
    std::string&       outError
) {
    outError.clear();
    if (kitId.empty()) {
        outError = "套装 ID 不能为空";
        return false;
    }

    Inventory& inv     = op.getInventory();
    int const  invSize = inv.getContainerSize();

    std::lock_guard          lock(mMutex);
    std::vector<KitSlotItem> kitItems;
    std::string              iconItemId;

    for (int slot = 0; slot < invSize; ++slot) {
        ItemStack const& st = inv.getItem(slot);
        if (st.isNull()) {
            continue;
        }
        if (TaczNbtCodec::isRetiredRefitItem(st)
            || TaczNbtCodec::readCustomTag(st, std::string(TaczNbtCodec::kActionTagKey)).has_value()) {
            continue;
        }
        std::string encoded = TaczNbtCodec::encodeItemStack(st);
        if (encoded.empty()) {
            continue;
        }
        if (iconItemId.empty()) {
            iconItemId = st.getTypeName();
        }
        KitSlotItem entry;
        entry.hotbarSlot    = slot;
        entry.rawItemNbtB64 = std::move(encoded);
        entry.armoryItemId  = matchArmoryIdForStackLocked(st);
        kitItems.push_back(std::move(entry));
    }

    if (kitItems.empty()) {
        outError = "当前背包中没有可保存为套装的物品";
        return false;
    }

    return upsertKitLocked(kitId, displayName, isDefault, std::move(kitItems), iconItemId, std::nullopt, outError);
}

bool ArmoryManager::createOrUpdateKitFromChest(
    Level&               level,
    BlockLocation const& chestLoc,
    std::string const&   kitId,
    std::string const&   displayName,
    bool                 isDefault,
    std::string&         outError
) {
    outError.clear();
    if (kitId.empty()) {
        outError = "套装 ID 不能为空";
        return false;
    }

    auto chestItems = TaczAdapter::readChestContents(level, chestLoc, outError);
    if (!outError.empty()) {
        return false;
    }

    std::lock_guard          lock(mMutex);
    std::vector<KitSlotItem> kitItems;
    std::string              iconItemId;

    for (size_t i = 0; i < chestItems.size(); ++i) {
        ItemStack const& st = chestItems[i];
        if (st.isNull()) {
            continue;
        }
        if (TaczNbtCodec::isRetiredRefitItem(st)
            || TaczNbtCodec::readCustomTag(st, std::string(TaczNbtCodec::kActionTagKey)).has_value()) {
            continue;
        }
        std::string encoded = TaczNbtCodec::encodeItemStack(st);
        if (encoded.empty()) {
            continue;
        }
        if (iconItemId.empty()) {
            iconItemId = st.getTypeName();
        }
        KitSlotItem entry;
        entry.hotbarSlot    = static_cast<int>(i);
        entry.rawItemNbtB64 = std::move(encoded);
        entry.armoryItemId  = matchArmoryIdForStackLocked(st);
        kitItems.push_back(std::move(entry));
    }

    if (kitItems.empty()) {
        outError = "目标箱子中没有可保存为套装的物品";
        return false;
    }

    return upsertKitLocked(kitId, displayName, isDefault, std::move(kitItems), iconItemId, chestLoc, outError);
}

bool ArmoryManager::deleteKit(std::string const& kitId, std::string& outError) {
    return products::changeSourceArchive("preset", kitId, true, outError);
}

bool ArmoryManager::checkDbAndSlot(std::string const& uuid, int slotIndex, std::string& outError) const {
    if (mDb == nullptr || !mDb->isOpen()) {
        outError = "数据库未初始化或未打开";
        return false;
    }
    if (uuid.empty()) {
        outError = "玩家 UUID 不能为空";
        return false;
    }
    int const maxSlots = std::max(1, ConfigManager::getInstance().get().loadout.maxCustomSlotsPerPlayer);
    if (slotIndex < 1 || slotIndex > maxSlots) {
        outError = "自定义方案槽位越界，有效范围: 1~" + std::to_string(maxSlots);
        return false;
    }
    return true;
}

void ArmoryManager::normalizeHeavy(PlayerCustomLoadout& row) const {
    for (auto* spec : {&row.primary, &row.secondary}) {
        if (!*spec) continue;
        auto base = findItem((*spec)->baseArmoryId);
        if (!base || base->category != ArmoryCategory::Heavy) continue;
        if (row.heavyGunId.empty()) row.heavyGunId = base->id;
        spec->reset();
    }
}

std::vector<PlayerCustomLoadout> ArmoryManager::getPlayerLoadouts(std::string const& uuid) const {
    if (mDb == nullptr || !mDb->isOpen() || uuid.empty()) {
        return {};
    }
    auto all = mDb->getAllLoadouts(uuid);
    for (auto& row : all) normalizeHeavy(row);
    return all;
}

std::optional<PlayerCustomLoadout> ArmoryManager::getPlayerLoadout(std::string const& uuid, int slotIndex) const {
    std::string ignoreErr;
    if (!checkDbAndSlot(uuid, slotIndex, ignoreErr)) {
        return std::nullopt;
    }
    auto row = mDb->getLoadout(uuid, slotIndex);
    if (row) normalizeHeavy(*row);
    return row;
}

bool ArmoryManager::clonePresetToCustomSlot(
    std::string const& uuid,
    int                slotIndex,
    std::string const& kitId,
    std::string const& customName,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }

    std::optional<PresetKit> kitOpt;
    std::vector<ArmoryItem>  armorySnapshot;
    ItemAccessPredicate     accessPredicate;
    {
        std::lock_guard lock(mMutex);
        kitOpt         = findKitLocked(kitId);
        armorySnapshot = mArmory.items;
        accessPredicate = mItemAccessPredicate;
    }

    if (!kitOpt || !canUsePreset(uuid, kitId)) {
        outError = "预设套装不存在或已禁用: " + kitId;
        return false;
    }
    if (!kitOpt->allowCustomizeBase) {
        outError = "该预设套装不允许作为自定义二次改造起点";
        return false;
    }

    auto findInSnapshot = [&](std::string const& id) -> ArmoryItem const* {
        if (id.empty()) {
            return nullptr;
        }
        for (auto const& it : armorySnapshot) {
            if (it.id == id) {
                return &it;
            }
        }
        return nullptr;
    };
    auto hasItemAccess = [&](ArmoryItem const& item) {
        if (!item.enabled) return false;
        if (accessPredicate) return accessPredicate(uuid, item);
        return !armory_access::isWeapon(item.category)
            || WeaponProgression::getInstance().hasWeaponAccess(uuid, item);
    };

    TaczConfig const&   taczCfg = ConfigManager::getInstance().get().tacz;
    PlayerCustomLoadout loadout;
    loadout.uuid           = uuid;
    loadout.slotIndex      = slotIndex;
    loadout.name           = !customName.empty() ? customName : (kitOpt->displayName + " 改造");
    loadout.source         = LoadoutSourceType::FromPresetClone;
    loadout.baseKitId      = kitOpt->id;
    loadout.updatedAtEpoch = nowEpochSeconds();

    for (auto const& slotItem : kitOpt->items) {
        auto const* matched = findInSnapshot(slotItem.armoryItemId);
        auto const stack = TaczNbtCodec::decodeItemStack(slotItem.rawItemNbtB64);
        if (!stack || stack->isNull()) continue;
        if (TaczNbtCodec::isTaczAmmo(*stack, taczCfg) || TaczNbtCodec::isTaczAmmoBox(*stack, taczCfg)) continue;
        if (TaczNbtCodec::isTaczGun(*stack, taczCfg)) {
            auto const meta = TaczNbtCodec::extractGunMeta(*stack);
            if (!matched || !hasItemAccess(*matched) || matched->taczEntityId != meta->gunId
                || (matched->category != ArmoryCategory::Primary && matched->category != ArmoryCategory::Secondary
                    && matched->category != ArmoryCategory::Heavy)) {
                outError = "套装中包含未明确上架或尚未解锁的武器：" + meta->gunId;
                return false;
            }
            if (matched->category == ArmoryCategory::Heavy) {
                if (loadout.heavyGunId.empty()) loadout.heavyGunId = matched->id;
                continue;
            }
            auto& dest = matched->category == ArmoryCategory::Primary ? loadout.primary : loadout.secondary;
            if (dest) continue;
            auto rebuilt = WhitelistAuditor::rebuildGunStack(*matched, meta->attachmentIds, armorySnapshot, taczCfg,
                                                            slotItem.rawItemNbtB64);
            if (!rebuilt.ok) { outError = std::move(rebuilt.error); return false; }
            dest.emplace();
            dest->baseArmoryId = matched->id;
            dest->gunId = rebuilt.meta.gunId;
            dest->fireMode = rebuilt.meta.fireMode;
            dest->attachments = std::move(rebuilt.meta.attachmentIds);
            dest->bakedItemNbtB64 = std::move(rebuilt.bakedItemNbtB64);
            continue;
        }
        if (!matched || !hasItemAccess(*matched) || TaczNbtCodec::isTaczItemType(*stack, taczCfg)) continue;
        if (matched->category == ArmoryCategory::Primary || matched->category == ArmoryCategory::Secondary) {
            auto& dest = matched->category == ArmoryCategory::Primary ? loadout.primary : loadout.secondary;
            if (!dest) dest = buildWeaponSpecFromArmoryItem(*matched);
        } else if (matched->category == ArmoryCategory::Melee && loadout.meleeArmoryId.empty()) {
            loadout.meleeArmoryId = matched->id;
        } else if (matched->category == ArmoryCategory::Tactical && loadout.tacticalArmoryIds.size() < kMaxTacticalPerLoadout) {
            loadout.tacticalArmoryIds.push_back(matched->id);
        } else if (matched->category == ArmoryCategory::Throwable && loadout.tacticalArmoryIds.size() < kMaxTacticalPerLoadout) {
            loadout.tacticalArmoryIds.push_back(matched->id);
        } else if (matched->category == ArmoryCategory::Heavy && loadout.heavyGunId.empty()) {
            loadout.heavyGunId = matched->id;
        }
    }
    if (!loadout.primary && !loadout.secondary) {
        outError = "套装没有可克隆的军械库武器";
        return false;
    }

    if (!mDb->upsertLoadout(loadout)) {
        outError = "保存自定义配装到数据库失败: " + mDb->lastError();
        return false;
    }
    return true;
}

bool ArmoryManager::initBareGunCustomSlot(
    std::string const& uuid,
    int                slotIndex,
    std::string const& primaryArmoryId,
    std::string const& customName,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }

    auto weaponOpt = findItem(primaryArmoryId);
    if (!weaponOpt || !weaponOpt->enabled || !weaponOpt->isBareGun || weaponOpt->category != ArmoryCategory::Primary) {
        outError = "未找到已启用的主武器: " + primaryArmoryId;
        return false;
    }

    if (!WeaponProgression::getInstance().hasWeaponAccess(uuid, *weaponOpt)) {
        outError = "尚未解锁该武器";
        return false;
    }
    PlayerCustomLoadout loadout;
    loadout.uuid           = uuid;
    loadout.slotIndex      = slotIndex;
    loadout.name           = !customName.empty() ? customName : ("自定义-" + weaponOpt->displayName);
    loadout.source         = LoadoutSourceType::FromBareGun;
    auto rebuilt = WhitelistAuditor::rebuildGunStack(
        *weaponOpt, {}, getAllItems(), ConfigManager::getInstance().get().tacz);
    if (!rebuilt.ok) { outError = std::move(rebuilt.error); return false; }
    loadout.primary.emplace();
    loadout.primary->baseArmoryId = weaponOpt->id;
    loadout.primary->gunId = rebuilt.meta.gunId;
    loadout.primary->fireMode = rebuilt.meta.fireMode;
    loadout.primary->attachments = std::move(rebuilt.meta.attachmentIds);
    loadout.primary->bakedItemNbtB64 = std::move(rebuilt.bakedItemNbtB64);
    loadout.updatedAtEpoch = nowEpochSeconds();

    if (!mDb->upsertLoadout(loadout)) {
        outError = "保存自定义配装到数据库失败: " + mDb->lastError();
        return false;
    }
    return true;
}

bool ArmoryManager::setCustomSlotWeapon(
    std::string const& uuid,
    int                slotIndex,
    bool               isPrimary,
    std::string const& armoryItemId,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }

    auto                existingOpt = mDb->getLoadout(uuid, slotIndex);
    PlayerCustomLoadout loadout;
    if (existingOpt.has_value()) {
        loadout = std::move(*existingOpt);
    } else {
        loadout.uuid      = uuid;
        loadout.slotIndex = slotIndex;
        loadout.name      = "自定义方案 #" + std::to_string(slotIndex);
        loadout.source    = LoadoutSourceType::FromBareGun;
    }

    if (armoryItemId.empty()) {
        if (isPrimary) {
            loadout.primary.reset();
        } else {
            loadout.secondary.reset();
        }
    } else {
        auto const expectedCat = isPrimary ? ArmoryCategory::Primary : ArmoryCategory::Secondary;
        auto       itemOpt     = findItem(armoryItemId);
        if (!itemOpt || !itemOpt->enabled || itemOpt->category != expectedCat) {
            outError = "军械库中不存在该" + std::string(toDisplayName(expectedCat)) + ": " + armoryItemId;
            return false;
        }
        if (!WeaponProgression::getInstance().hasWeaponAccess(uuid, *itemOpt)) {
            outError = "尚未解锁该武器";
            return false;
        }
        CustomizedWeaponSpec spec = buildWeaponSpecFromArmoryItem(*itemOpt);
        auto const& cfg = ConfigManager::getInstance().get().tacz;
        if (!itemOpt->taczEntityId.empty()) {
            if (itemOpt->isBareGun) spec.attachments = {};
            auto rebuilt = WhitelistAuditor::rebuildGunStack(*itemOpt, spec.attachments, getAllItems(), cfg);
            if (!rebuilt.ok) { outError = std::move(rebuilt.error); return false; }
            spec.attachments = std::move(rebuilt.meta.attachmentIds);
            spec.fireMode = std::move(rebuilt.meta.fireMode);
            spec.bakedItemNbtB64 = std::move(rebuilt.bakedItemNbtB64);
        } else if (auto stack = TaczNbtCodec::decodeItemStack(itemOpt->rawItemNbtB64);
                   !stack || TaczNbtCodec::isTaczItemType(*stack, cfg) || TaczNbtCodec::isRetiredRefitItem(*stack)) {
            outError = "军械库武器模板无效";
            return false;
        }
        if (isPrimary) {
            loadout.primary = std::move(spec);
        } else {
            loadout.secondary = std::move(spec);
        }
    }

    loadout.updatedAtEpoch = nowEpochSeconds();
    if (!mDb->upsertLoadout(loadout)) {
        outError = "更新武器配置失败: " + mDb->lastError();
        return false;
    }
    return true;
}

bool ArmoryManager::setCustomSlotAttachment(
    std::string const& uuid,
    int                slotIndex,
    bool               isPrimary,
    AttachmentSlot     slot,
    std::string const& attachmentArmoryOrTaczId,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }
    if (static_cast<std::size_t>(slot) >= kAttachmentSlotCount) {
        outError = "无效的配件槽位";
        return false;
    }

    auto loadoutOpt = mDb->getLoadout(uuid, slotIndex);
    if (!loadoutOpt) {
        outError = "自定义方案槽位为空，请先选择基础武器或克隆预设套装";
        return false;
    }

    auto& targetWeaponOpt = isPrimary ? loadoutOpt->primary : loadoutOpt->secondary;
    if (!targetWeaponOpt || targetWeaponOpt->empty()) {
        outError = isPrimary ? "该方案尚未装备主武器" : "该方案尚未装备副武器";
        return false;
    }

    auto const baseWeapon = findItem(targetWeaponOpt->baseArmoryId);
    auto const expectedCategory = isPrimary ? ArmoryCategory::Primary : ArmoryCategory::Secondary;
    if (!baseWeapon || !baseWeapon->enabled || !baseWeapon->allowModify || baseWeapon->category != expectedCategory
        || baseWeapon->taczEntityId != targetWeaponOpt->gunId) {
        outError = "该武器已下架或不允许改装";
        return false;
    }
    if (!WeaponProgression::getInstance().hasWeaponAccess(uuid, *baseWeapon)) {
        outError = "尚未解锁该武器";
        return false;
    }
    auto requested = targetWeaponOpt->attachments;
    requested[static_cast<std::size_t>(slot)] = attachmentArmoryOrTaczId;
    auto const trusted = trustedGunTemplateForLoadout(*loadoutOpt, isPrimary);
    auto rebuilt = WhitelistAuditor::rebuildGunStack(
        *baseWeapon, requested, getAllItems(), ConfigManager::getInstance().get().tacz, trusted
    );
    if (!rebuilt.ok) {
        outError = std::move(rebuilt.error);
        return false;
    }
    targetWeaponOpt->attachments = std::move(rebuilt.meta.attachmentIds);
    targetWeaponOpt->fireMode = std::move(rebuilt.meta.fireMode);
    targetWeaponOpt->bakedItemNbtB64 = std::move(rebuilt.bakedItemNbtB64);

    loadoutOpt->updatedAtEpoch = nowEpochSeconds();
    if (!mDb->upsertLoadout(*loadoutOpt)) {
        outError = "保存配件修改失败: " + mDb->lastError();
        return false;
    }
    return true;
}

bool ArmoryManager::setCustomSlotMelee(
    std::string const& uuid,
    int                slotIndex,
    std::string const& meleeArmoryId,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }

    auto loadoutOpt = mDb->getLoadout(uuid, slotIndex);
    if (!loadoutOpt) {
        outError = "自定义方案槽位为空";
        return false;
    }

    if (!meleeArmoryId.empty()) {
        auto itemOpt = findItem(meleeArmoryId);
        if (!itemOpt || !itemOpt->enabled || itemOpt->category != ArmoryCategory::Melee) {
            outError = "军械库中不存在该近战武器: " + meleeArmoryId;
            return false;
        }
    }

    loadoutOpt->meleeArmoryId  = meleeArmoryId;
    loadoutOpt->updatedAtEpoch = nowEpochSeconds();
    if (!mDb->upsertLoadout(*loadoutOpt)) {
        outError = "更新近战武器失败: " + mDb->lastError();
        return false;
    }
    return true;
}

bool ArmoryManager::toggleCustomSlotTactical(
    std::string const& uuid,
    int                slotIndex,
    std::string const& tacticalArmoryId,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }
    if (tacticalArmoryId.empty()) {
        outError = "战术装备 ID 不能为空";
        return false;
    }

    auto loadoutOpt = mDb->getLoadout(uuid, slotIndex);
    if (!loadoutOpt) {
        outError = "自定义方案槽位为空";
        return false;
    }

    auto& list = loadoutOpt->tacticalArmoryIds;
    auto  it   = std::find(list.begin(), list.end(), tacticalArmoryId);
    if (it != list.end()) {
        list.erase(it);
    } else {
        auto itemOpt = findItem(tacticalArmoryId);
        if (!itemOpt || !itemOpt->enabled || itemOpt->category != ArmoryCategory::Tactical) {
            outError = "军械库中不存在该战术装备: " + tacticalArmoryId;
            return false;
        }
        if (list.size() >= kMaxTacticalPerLoadout) {
            outError = "战术装备已达上限 (" + std::to_string(kMaxTacticalPerLoadout) + " 个)";
            return false;
        }
        list.push_back(tacticalArmoryId);
    }

    loadoutOpt->updatedAtEpoch = nowEpochSeconds();
    if (!mDb->upsertLoadout(*loadoutOpt)) {
        outError = "更新战术装备失败: " + mDb->lastError();
        return false;
    }
    return true;
}

bool ArmoryManager::renameCustomSlot(
    std::string const& uuid,
    int                slotIndex,
    std::string const& newName,
    std::string&       outError
) {
    outError.clear();
    if (!checkDbAndSlot(uuid, slotIndex, outError)) {
        return false;
    }
    if (newName.empty()) {
        outError = "方案名称不能为空";
        return false;
    }
    if (newName.size() > 64) {
        outError = "方案名称过长 (最多 64 字节)";
        return false;
    }

    auto loadoutOpt = mDb->getLoadout(uuid, slotIndex);
    if (!loadoutOpt) {
        outError = "自定义方案槽位为空";
        return false;
    }

    loadoutOpt->name           = newName;
    loadoutOpt->updatedAtEpoch = nowEpochSeconds();
    if (!mDb->upsertLoadout(*loadoutOpt)) {
        outError = "重命名方案失败: " + mDb->lastError();
        return false;
    }
    return true;
}

std::string ArmoryManager::resolveDefaultLoadoutRef() const {
    auto defKit = getDefaultKit();
    if (!defKit) {
        return {};
    }
    return "kit:" + defKit->id;
}

std::string ArmoryManager::getLoadoutDisplayName(std::string const& uuid, std::string const& loadoutRef) const {
    std::string effective = loadoutRef.empty() ? resolveDefaultLoadoutRef() : loadoutRef;
    if (effective.empty()) {
        return "未选择配装";
    }

    if (effective.starts_with("kit:")) {
        std::string const kitId = effective.substr(4);
        if (auto kit = findKit(kitId)) {
            return !kit->displayName.empty() ? kit->displayName : kit->id;
        }
        return kitId;
    }

    if (effective.starts_with("custom:")) {
        auto const slotOpt = parseStrictInt(std::string_view(effective).substr(7));
        if (slotOpt) {
            if (auto loadout = getPlayerLoadout(uuid, *slotOpt)) {
                return !loadout->name.empty() ? loadout->name : ("自定义方案 #" + std::to_string(*slotOpt));
            }
            return "自定义方案 #" + std::to_string(*slotOpt);
        }
    }

    return effective;
}

void ArmoryManager::setItemAccessPredicate(ItemAccessPredicate predicate) {
    std::lock_guard lock(mMutex);
    mItemAccessPredicate = std::move(predicate);
}

bool ArmoryManager::equipLoadoutToPlayer(
    Player&            player,
    std::string const& loadoutRef,
    bool               autoProvideAmmo,
    std::string&       outError,
    bool               allowHeavyWeapons,
    int                heavyReserveMagazines,
    bool               provideHeavyAmmo
) const {
    outError.clear();

    // Always clear previous inventory, armor, and offhand before dispensing match equipment.
    clearPlayerEquipment(player);

    Inventory&        inv     = player.getInventory();
    TaczConfig const& taczCfg = ConfigManager::getInstance().get().tacz;
    int const heavyReserve = heavyReserveMagazines < 0
        ? std::clamp(taczCfg.heavyReserveMagazines, 0, 8) : std::clamp(heavyReserveMagazines, 0, 8);

    std::vector<ArmoryItem> armorySnapshot;
    std::vector<PresetKit>  kitsSnapshot;
    ItemAccessPredicate   accessPredicate;
    {
        std::lock_guard lock(mMutex);
        armorySnapshot  = mArmory.items;
        kitsSnapshot    = mKits.kits;
        accessPredicate = mItemAccessPredicate;
    }
    auto hasItemAccess = [&](std::string_view uuid, ArmoryItem const& item) {
        if (!item.enabled) return false;
        if (accessPredicate) return accessPredicate(uuid, item);
        return (item.category != ArmoryCategory::Primary && item.category != ArmoryCategory::Secondary)
            || WeaponProgression::getInstance().hasWeaponAccess(uuid, item);
    };

    auto findArmoryById = [&](std::string const& id) -> ArmoryItem const* {
        if (id.empty()) {
            return nullptr;
        }
        for (auto const& it : armorySnapshot) {
            if (it.id == id) {
                return &it;
            }
        }
        return nullptr;
    };

    auto findArmoryByGunId = [&](std::string const& gunId) -> ArmoryItem const* {
        if (gunId.empty()) {
            return nullptr;
        }
        for (auto const& it : armorySnapshot) {
            if ((it.category == ArmoryCategory::Primary || it.category == ArmoryCategory::Secondary
                 || it.category == ArmoryCategory::Heavy)
                && it.taczEntityId == gunId) {
                return &it;
            }
        }
        return nullptr;
    };

    auto findKitById = [&](std::string const& id) -> PresetKit const* {
        for (auto const& kit : kitsSnapshot) {
            if (kit.enabled && kit.id == id) {
                return &kit;
            }
        }
        return nullptr;
    };

    auto const fallbackKit = getDefaultKit();

    std::string packReason;
    auto const catalog = TaczPackCatalog::runtime(packReason);
    auto issueWeapon = [&](ItemStack& gun, bool secondary) {
        int const capacity = TaczGateway::queryEffectiveMaxAmmo(gun);
        int const multiplier = secondary ? taczCfg.secondaryReserveMagazines : taczCfg.primaryReserveMagazines;
        TaczGateway::setReserve(gun, autoProvideAmmo ? weapon::reserveLimit(capacity, multiplier) : 0);
        TaczNbtCodec::markMatchWeapon(gun, secondary);
    };
    auto issueHeavyWeapon = [&](ItemStack& gun) {
        int const capacity = TaczGateway::queryEffectiveMaxAmmo(gun);
        TaczGateway::setReserve(gun, provideHeavyAmmo ? weapon::reserveLimit(capacity, heavyReserve) : 0);
        TaczNbtCodec::markMatchWeapon(gun, false);
        TaczNbtCodec::lockMatchEquipment(gun);
    };

    auto dispensePresetKit = [&](PresetKit const& kit) {
        bool placed = false;
        std::vector<std::pair<int, ItemStack>> extras;
        for (auto const& slotItem : kit.items) {
            auto stack = TaczNbtCodec::decodeItemStack(slotItem.rawItemNbtB64);
            if (!stack || TaczNbtCodec::readCustomTag(*stack, std::string(TaczNbtCodec::kActionTagKey))
                || !prepareMatchStack(*stack, taczCfg) || TaczNbtCodec::isTaczAmmo(*stack, taczCfg)
                || TaczNbtCodec::isTaczAmmoBox(*stack, taczCfg)) continue;
            if (!TaczGateway::isGunItem(*stack)) {
                auto const* entry = findArmoryById(slotItem.armoryItemId);
                if ((entry && entry->category == ArmoryCategory::Throwable)
                    || std::ranges::any_of(throwable_defaults::items, [&](throwable_defaults::Item const& item) {
                        return item.itemId == stack->getTypeName();
                    })) continue;
                int const slot = entry && entry->category == ArmoryCategory::Melee ? 4 : std::max(5, slotItem.hotbarSlot);
                extras.emplace_back(slot, std::move(*stack));
                continue;
            }
            auto const meta = TaczNbtCodec::extractGunMeta(*stack);
            if (!meta || stack->mCount != 1) continue;
            auto const* entry = findArmoryById(slotItem.armoryItemId);
            if (!entry || entry->taczEntityId != meta->gunId) entry = findArmoryByGunId(meta->gunId);
            bool const secondary = entry ? entry->category == ArmoryCategory::Secondary : slotItem.hotbarSlot == 1;
            auto const* gunInfo = catalog ? catalog->gun(meta->gunId) : nullptr;
            bool const heavy = (entry && entry->category == ArmoryCategory::Heavy)
                || (gunInfo && (gunInfo->gunType == "rpg" || gunInfo->gunType == "rocket_launcher"))
                || meta->gunId == "tacz:rpg7" || meta->gunId == "tacz:m320";
            if (heavy && (!taczCfg.allowHeavyWeapons || !allowHeavyWeapons)) continue;
            if (heavy) {
                int const slot = 3;
                if (slot < inv.getContainerSize() && inv.getItem(slot).isNull()) {
                    if (catalog && provideHeavyAmmo) if (auto const* facts = catalog->gun(meta->gunId)) {
                        auto const capacity = TaczGateway::queryEffectiveMaxAmmo(*stack);
                        auto const fireMode = std::ranges::find(facts->fireModes, meta->fireMode) != facts->fireModes.end()
                            ? meta->fireMode : facts->fireModes.front();
                        TaczNbtCodec::fillMagazine(*stack, capacity, facts->chambersRound, fireMode);
                    }
                    issueHeavyWeapon(*stack);
                    inv.setItem(slot, *stack);
                    placed = true;
                }
                continue;
            }
            int const slot = weapon::pickupSlot(inv.getItem(0).isNull(), inv.getItem(1).isNull(), secondary);
            if (slot < 0) continue;
            if (catalog && autoProvideAmmo) if (auto const* facts = catalog->gun(meta->gunId)) {
                auto const capacity = TaczGateway::queryEffectiveMaxAmmo(*stack);
                auto const fireMode = std::ranges::find(facts->fireModes, meta->fireMode) != facts->fireModes.end()
                    ? meta->fireMode : facts->fireModes.front();
                TaczNbtCodec::fillMagazine(*stack, capacity, facts->chambersRound, fireMode);
            }
            issueWeapon(*stack, secondary);
            inv.setItem(slot, *stack);
            placed = true;
        }
        for (auto& [slot, extra] : extras) {
            if (slot < 4 || slot >= inv.getContainerSize()
                || (slot == 4 && !inv.getItem(slot).isNull())
                || (slot >= 5 && !inv.getItem(slot).isNull())) {
                slot = 5;
                while (slot < inv.getContainerSize() && !inv.getItem(slot).isNull()) ++slot;
            }
            if (slot < inv.getContainerSize()) {
                inv.setItem(slot, extra);
                placed = true;
            }
        }
        return placed;
    };

    auto dispenseCustomLoadout = [&](PlayerCustomLoadout const& loadout) {
        auto materialize = [&](std::optional<CustomizedWeaponSpec> const& spec, bool primary) -> std::optional<ItemStack> {
            if (!spec || spec->empty()) return std::nullopt;
            auto const* base = findArmoryById(spec->baseArmoryId);
            auto const category = primary ? ArmoryCategory::Primary : ArmoryCategory::Secondary;
            if (!base || base->category != category || base->taczEntityId != spec->gunId
                || !hasItemAccess(loadout.uuid, *base)) {
                outError = "自定义武器已下架、已更换或未解锁";
                return std::nullopt;
            }
            if (spec->gunId.empty()) {
                auto stack = TaczNbtCodec::decodeItemStack(base->rawItemNbtB64);
                if (stack && !TaczNbtCodec::isTaczItemType(*stack, taczCfg)
                    && !TaczNbtCodec::readCustomTag(*stack, std::string(TaczNbtCodec::kActionTagKey))
                    && prepareMatchStack(*stack, taczCfg)) return stack;
                outError = "自定义武器模板不可用";
                return std::nullopt;
            }
            auto const trustedTemplate = trustedGunTemplateForLoadout(loadout, primary);
            auto rebuilt = WhitelistAuditor::rebuildGunStack(*base, spec->attachments, armorySnapshot, taczCfg, trustedTemplate);
            if (!rebuilt.ok) { outError = std::move(rebuilt.error); return std::nullopt; }
            // Check the actual canonical IDs after reconstruction: historical specs can contain armory aliases.
            // Validate an enabled row tied to the same slot and base allowlist, not an unrelated alias match.
            for (std::size_t i = 0; i < rebuilt.meta.attachmentIds.size(); ++i) {
                auto const& partId = rebuilt.meta.attachmentIds[i];
                if (partId.empty()) continue;
                auto const slot = static_cast<AttachmentSlot>(i);
                if (WhitelistAuditor::isTrustedVirtualOemAttachment(*base, trustedTemplate, taczCfg, slot, partId)) continue;
                bool const authorized = std::ranges::any_of(armorySnapshot, [&](ArmoryItem const& part) {
                    return part.category == ArmoryCategory::Attachment && part.taczEntityId == partId
                        && (part.id == spec->attachments[i] || part.taczEntityId == spec->attachments[i])
                        && (!part.attachmentSlot || *part.attachmentSlot == slot)
                        && (base->allowedAttachmentIds.empty()
                            || std::ranges::find(base->allowedAttachmentIds, part.id) != base->allowedAttachmentIds.end()
                            || std::ranges::find(base->allowedAttachmentIds, partId) != base->allowedAttachmentIds.end())
                        && hasItemAccess(loadout.uuid, part);
                });
                if (!authorized) {
                    outError = "自定义武器配件未解锁或不可用：" + partId;
                    return std::nullopt;
                }
            }
            auto stack = TaczNbtCodec::decodeItemStack(rebuilt.bakedItemNbtB64);
            if (!stack || !prepareMatchStack(*stack, taczCfg)) {
                outError = "无法解码或锁定审核后的自定义武器";
                return std::nullopt;
            }
            return stack;
        };
        auto primary = materialize(loadout.primary, true);
        if (loadout.primary && !primary) return false;
        auto secondary = materialize(loadout.secondary, false);
        if (loadout.secondary && !secondary) return false;
        if (!primary && !secondary) return false;
        if (primary) {
            if (TaczGateway::isGunItem(*primary)) issueWeapon(*primary, false);
            inv.setItem(0, *primary);
        }
        if (secondary) {
            if (TaczGateway::isGunItem(*secondary)) issueWeapon(*secondary, true);
            inv.setItem(1, *secondary);
        }

        if (taczCfg.allowHeavyWeapons && allowHeavyWeapons && !loadout.heavyGunId.empty()) {
            if (auto const* heavy = findArmoryById(loadout.heavyGunId);
                heavy && heavy->category == ArmoryCategory::Heavy && hasItemAccess(loadout.uuid, *heavy)) {
                if (auto stack = TaczNbtCodec::decodeItemStack(heavy->rawItemNbtB64);
                    stack && TaczGateway::isGunItem(*stack) && prepareMatchStack(*stack, taczCfg)) {
                    auto const meta = TaczNbtCodec::extractGunMeta(*stack);
                    if (catalog && provideHeavyAmmo && meta) if (auto const* facts = catalog->gun(meta->gunId)) {
                        auto const capacity = TaczGateway::queryEffectiveMaxAmmo(*stack);
                        auto const fireMode = std::ranges::find(facts->fireModes, meta->fireMode) != facts->fireModes.end()
                            ? meta->fireMode : facts->fireModes.front();
                        TaczNbtCodec::fillMagazine(*stack, capacity, facts->chambersRound, fireMode);
                    }
                    issueHeavyWeapon(*stack);
                    if (3 < inv.getContainerSize()) placeInSlotOrAdd(inv, 3, *stack);
                }
            }
        }

        if (!loadout.meleeArmoryId.empty()) {
            if (ArmoryItem const* melee = findArmoryById(loadout.meleeArmoryId);
                melee && melee->category == ArmoryCategory::Melee && !melee->rawItemNbtB64.empty()
                && hasItemAccess(loadout.uuid, *melee)) {
                if (auto stackOpt = TaczNbtCodec::decodeItemStack(melee->rawItemNbtB64);
                    stackOpt && !TaczNbtCodec::isTaczItemType(*stackOpt, taczCfg)
                    && prepareMatchStack(*stackOpt, taczCfg)) {
                    placeInSlotOrAdd(inv, 4, *stackOpt);
                }
            }
        }

        int tacticalSlot = 5;
        for (auto const& tacId : loadout.tacticalArmoryIds) {
            ArmoryItem const* tac = findArmoryById(tacId);
            if (!tac || tac->category != ArmoryCategory::Tactical || tac->rawItemNbtB64.empty()
                || !hasItemAccess(loadout.uuid, *tac)) {
                continue;
            }
            if (auto stackOpt = TaczNbtCodec::decodeItemStack(tac->rawItemNbtB64);
                stackOpt && !TaczNbtCodec::isTaczItemType(*stackOpt, taczCfg)
                && prepareMatchStack(*stackOpt, taczCfg)) {
                if (tacticalSlot <= 8) {
                    placeInSlotOrAdd(inv, tacticalSlot, *stackOpt);
                    ++tacticalSlot;
                } else {
                    inv.add(*stackOpt);
                }
            }
        }
        return true;
    };

    bool        dispensed = false;
    std::string effective = loadoutRef.empty() ? resolveDefaultLoadoutRef() : loadoutRef;

    if (effective.starts_with("custom:")) {
        auto const slotOpt = parseStrictInt(std::string_view(effective).substr(7));
        if (slotOpt) {
            auto const uuid = player.getUuid().asString();
            if (auto customOpt = getPlayerLoadout(uuid, *slotOpt)) {
                dispensed = dispenseCustomLoadout(*customOpt);
            }
        }
    } else if (effective.starts_with("kit:")) {
        auto const id = effective.substr(4);
        if (PresetKit const* kit = findKitById(id); kit && canUsePreset(player.getUuid().asString(), id)) {
            dispensed = dispensePresetKit(*kit);
        }
    }

    // Fallback to default kit so players never enter combat empty-handed if their ref was removed.
    if (!dispensed) {
        if (fallbackKit) {
            clearPlayerEquipment(player);
            dispensed = dispensePresetKit(*fallbackKit);
            if (dispensed) outError.clear();
        } else if (outError.empty()) {
            outError = "未找到可用的配装或默认预设套装";
        }
    }

    if (!dispensed && outError.empty()) outError = "配装及备用套装无可发放的装备";
    player.refreshInventory();
    return dispensed;
}

} // namespace gamemod_tacz
