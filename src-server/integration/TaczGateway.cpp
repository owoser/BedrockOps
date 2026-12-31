#include "integration/TaczGateway.h"
#include "armory/WeaponRules.h"

#include "armory/TaczNbtCodec.h"
#include "armory/TaczPackCatalog.h"
#include "core/Logger.h"

#include "ll/api/data/VersionRequirement.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/mod/Mod.h"
#include "ll/api/mod/ModManagerRegistry.h"
#include "tacz/api/DefaultAssets.h"
#include "tacz/api/LogicalSide.h"
#include "tacz/api/ResourceLocation.h"
#include "tacz/api/TimelessAPI.h"
#include "tacz/api/entity/IGunOperator.h"
#include "tacz/api/event/common/EntityHurtByGunEvent.h"
#include "tacz/api/event/common/EntityKillByGunEvent.h"
#include "tacz/api/event/common/GunFireEvent.h"
#include "tacz/api/event/common/GunShootEvent.h"
#include "tacz/api/event/common/GunReloadEvent.h"
#include "tacz/api/event/server/AmmoHitBlockEvent.h"
#include "tacz/api/item/IAmmo.h"
#include "tacz/api/item/IAmmoBox.h"
#include "tacz/api/item/IAttachment.h"
#include "tacz/api/item/attachment/AttachmentType.h"
#include "tacz/api/item/IGun.h"
#include "tacz/api/item/builder/GunItemBuilder.h"
#include "tacz/api/item/builder/AttachmentItemBuilder.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <exception>
#include <memory>
#include <optional>
#include <utility>

namespace gamemod_tacz::TaczGateway {
namespace {

using tacz::api::DefaultAssets;
using tacz::api::LogicalSide;
using tacz::api::ResourceLocation;
using tacz::api::TimelessAPI;
using tacz::api::entity::IGunOperator;
using tacz::api::entity::ShootResult;
using tacz::api::event::common::EntityHurtByGunEvent;
using tacz::api::event::common::EntityKillByGunEvent;
using tacz::api::event::common::GunShootEvent;
using tacz::api::event::server::AmmoHitBlockEvent;
using tacz::api::item::IAmmo;
using tacz::api::item::IAmmoBox;
using tacz::api::item::IAttachment;
using tacz::api::item::AttachmentType;
using tacz::api::item::attachmentTypeToName;
using tacz::api::item::IGun;
using tacz::api::item::builder::GunItemBuilder;

constexpr std::string_view kTaczAbiRange = ">=1.2.0-beta.3 <2.0.0";

bool hasCompatibleTacz(std::string* outError = nullptr) {
    auto const mod = ll::mod::ModManagerRegistry::getInstance().getMod("tacz");
    auto const* version = mod && mod->getManifest().version ? &*mod->getManifest().version : nullptr;
    // beta.3 enlarged the by-value Gun/Attachment index views without changing
    // the import names. Presence or successful linking cannot prove layout compatibility.
    static ll::data::VersionRequirement const range{kTaczAbiRange};
    if (version && range.matches(*version)) {
        if (outError) outError->clear();
        return true;
    }
    if (outError) {
        auto const found = version ? version->to_string() : mod ? "no manifest version" : "no loaded tacz mod";
        *outError = "TaCZ C++ SDK requires official tacz " + std::string{kTaczAbiRange} + "; found " + found;
    }
    return false;
}

std::string idString(ResourceLocation const& id, ResourceLocation const& emptyId) {
    return id.empty() || id == emptyId ? std::string{} : id.toString();
}

std::optional<ResourceLocation> gunIdentity(ItemStackBase const& stack) {
    if (stack.isNull()) return std::nullopt;
    auto id = IGun::getGunId(stack);
    if (!id || id->empty() || *id == DefaultAssets::emptyGunId()) return std::nullopt;
    return id;
}

std::optional<tacz::api::CommonGunIndexView> gunIndex(std::string_view gunId) {
    if (!isTaczLoaded()) return std::nullopt;
    auto const id = ResourceLocation::parse(gunId);
    if (!id || *id == DefaultAssets::emptyGunId()) return std::nullopt;
    return TimelessAPI::getCommonGunIndex(*id);
}

struct Subscription {
    std::string_view       name;
    ll::event::ListenerPtr listener;
};

struct EventSubscriptions {
    // A closed gate also silences listeners already snapshotted by the EventBus.
    std::shared_ptr<std::atomic_bool> active;
    std::array<Subscription, 7> slots{{
        {"EntityHurtByGunEvent::Pre", {}},
        {"EntityKillByGunEvent", {}},
        {"GunShootEvent", {}},
        {"AmmoHitBlockEvent", {}},
        {"GunReloadEvent", {}},
        {"EntityHurtByGunEvent::Post", {}},
        {"GunFireEvent", {}},
    }};
};

EventSubscriptions& subscriptions() {
    static EventSubscriptions state;
    return state;
}

template <class Event, class Callback, class Dispatch>
bool subscribe(Subscription& slot, Callback callback, Dispatch dispatch) {
    if (!callback) return true;
    try {
        slot.listener = ll::event::EventBus::getInstance().emplaceListener<Event>(
            [active = subscriptions().active, callback = std::move(callback), dispatch](Event& event) {
                if (*active) dispatch(callback, event);
            }
        );
        if (slot.listener) {
            logger().info("TaCZ listener registered: {}", slot.name);
            return true;
        }
        logger().error("TaCZ listener registration failed for {} (is TaCZ load() complete?)", slot.name);
    } catch (std::exception const& error) {
        logger().error("TaCZ listener registration failed for {}: {}", slot.name, error.what());
    } catch (...) {
        logger().error("TaCZ listener registration failed for {}: unknown exception", slot.name);
    }
    return false;
}

} // namespace

bool checkRuntimeAbi(std::string& outError) { return hasCompatibleTacz(&outError); }

bool isTaczLoaded() { return hasCompatibleTacz(); }

bool isGunItem(ItemStackBase const& stack) { return isTaczLoaded() && gunIdentity(stack).has_value(); }

bool isAttachmentItem(ItemStackBase const& stack) {
    if (!isTaczLoaded() || stack.isNull()) return false;
    auto const id = IAttachment::getAttachmentId(stack);
    return id && !id->empty() && *id != DefaultAssets::emptyAttachmentId();
}

bool isAmmoItem(ItemStackBase const& stack) {
    if (!isTaczLoaded() || stack.isNull()) return false;
    auto const id = IAmmo::getAmmoId(stack);
    return id && !id->empty() && *id != DefaultAssets::emptyAmmoId();
}

bool isAmmoBoxItem(ItemStackBase const& stack) {
    return isTaczLoaded() && !stack.isNull() && IAmmoBox::isAmmoBox(stack);
}

std::string getGunId(ItemStackBase const& stack) {
    if (!isTaczLoaded()) return {};
    auto const id = gunIdentity(stack);
    return id ? id->toString() : std::string{};
}

std::string getGunDisplayId(ItemStackBase const& stack) {
    if (!isGunItem(stack)) return {};
    return idString(IGun::getGunDisplayId(stack), DefaultAssets::emptyGunId());
}

bool hasAttachmentLock(ItemStackBase const& stack) { return isGunItem(stack) && IGun::hasAttachmentLock(stack); }

void setAttachmentLock(ItemStackBase& stack, bool locked) {
    if (isGunItem(stack)) IGun::setAttachmentLock(stack, locked);
}

bool allowAttachment(ItemStackBase const& gunStack, ItemStackBase const& attStack) {
    return isGunItem(gunStack) && isAttachmentItem(attStack) && IGun::allowAttachment(gunStack, attStack);
}

int queryEffectiveMaxAmmo(ItemStackBase const& gunStack) {
    if (!isTaczLoaded()) return 0;
    auto const id = gunIdentity(gunStack);
    if (!id) return 0;
    if (int const effective = IGun::getMaxAmmoCount(gunStack); effective > 0) return effective;

    auto const index = TimelessAPI::getCommonGunIndex(*id);
    int const baseCapacity = index ? std::max(0, index->getGunData().ammoAmount) : 0;
    auto const meta = TaczNbtCodec::extractGunMeta(gunStack);
    if (!meta) return baseCapacity;
    auto const& magazine = meta->attachmentIds[static_cast<std::size_t>(AttachmentSlot::ExtendedMag)];
    if (magazine.empty() && baseCapacity > 0) return baseCapacity;

    // Read the installed ID from NBT: the SDK slot accessor also depends on loaded
    // gunpack data. Only the verified legacy catalog may supply an extended value.
    std::string error;
    auto const catalog = TaczPackCatalog::runtime(error);
    if (!catalog) return baseCapacity;
    auto const gunId = id->toString();
    auto const* gun = catalog->gun(gunId);
    if (!gun) return baseCapacity;
    int const catalogCapacity = catalog->magazineCapacity(gunId, magazine);
    // Prefer the live index for the base; the extension table gives absolute capacities.
    return baseCapacity > 0 && catalogCapacity == gun->magazineCapacity ? baseCapacity : catalogCapacity;
}

int getCurrentAmmoCount(ItemStackBase const& gunStack) {
    return isGunItem(gunStack) ? std::max(0, IGun::getCurrentAmmoCount(gunStack)) : 0;
}

void setCurrentAmmoCount(ItemStackBase& gunStack, int count) {
    if (isGunItem(gunStack)) IGun::setCurrentAmmoCount(gunStack, count);
}

ItemStack buildGunStack(std::string_view gunId, int ammoCount, bool locked) {
    if (!isTaczLoaded()) return {};
    auto id = ResourceLocation::parse(gunId);
    if (!id || *id == DefaultAssets::emptyGunId()) return {};
    auto stack = GunItemBuilder::create().setId(std::move(*id)).setAmmoCount(ammoCount).build();
    if (!stack.isNull()) IGun::setAttachmentLock(stack, locked);
    return stack;
}

ItemStack buildAttachmentStack(std::string_view attachmentId) {
    if (!isTaczLoaded()) return {};
    auto id = ResourceLocation::parse(attachmentId);
    if (!id || *id == DefaultAssets::emptyAttachmentId() || !TimelessAPI::getCommonAttachmentIndex(*id)) return {};
    return tacz::api::item::builder::AttachmentItemBuilder::create().setId(std::move(*id)).build();
}

std::vector<BuiltInAttachmentSet> getBuiltInAttachments(std::string_view gunId) {
    std::vector<BuiltInAttachmentSet> result;
    auto const index = gunIndex(gunId);
    if (!index) return result;
    auto append = [](std::vector<std::string>& ids, std::string id) {
        if (!id.empty() && std::ranges::find(ids, id) == ids.end()) ids.push_back(std::move(id));
    };
    for (auto const& [type, builtIn] : index->getGunData().getBuiltInAttachments()) {
        auto const slot = attachmentTypeToName(type);
        if (slot == "none" || slot.empty()) continue;
        BuiltInAttachmentSet entry;
        entry.slot = std::string{slot};
        for (auto const& attachment : builtIn.attachments) {
            append(entry.attachments, idString(attachment, DefaultAssets::emptyAttachmentId()));
        }
        if (builtIn.defaultAttachment) {
            entry.defaultAttachment = idString(*builtIn.defaultAttachment, DefaultAssets::emptyAttachmentId());
        }
        if (!entry.attachments.empty() || !entry.defaultAttachment.empty()) result.push_back(std::move(entry));
    }
    return result;
}

std::string getAttachmentTypeName(ItemStackBase const& attachmentStack) {
    if (!isTaczLoaded() || attachmentStack.isNull()) return {};
    auto const type = IAttachment::getType(attachmentStack);
    return type == AttachmentType::NONE ? std::string{} : std::string{attachmentTypeToName(type)};
}

ItemStack buildAmmoBoxStack(std::string_view ammoId, int count, int level) {
    if (!isTaczLoaded()) return {};
    auto const id = ResourceLocation::parse(ammoId);
    if (!id || *id == DefaultAssets::emptyAmmoId() || !TimelessAPI::getCommonAmmoIndex(*id)) return {};

    ItemStack stack;
    // LL 26.60.14 exposes reinit by item name, not a string ItemStack constructor.
    stack.reinit("tacz:ammo_box", 1, 0);
    if (stack.isNull()) return stack;
    IAmmoBox::setAmmoId(stack, *id);
    IAmmoBox::setAmmoCount(stack, std::max(0, count));
    IAmmoBox::setAmmoLevel(stack, std::clamp(level, 0, 2));
    return stack;
}

std::string resolveGunAmmoId(std::string_view gunId) {
    auto const index = gunIndex(gunId);
    return index ? idString(index->getGunData().ammoId, DefaultAssets::emptyAmmoId()) : std::string{};
}

std::string resolveGunDisplayName(std::string_view gunId) {
    auto index = gunIndex(gunId);
    return index ? std::move(index->name) : std::string{};
}

int resolveAmmoMaxStackSize(std::string_view ammoId) {
    if (!isTaczLoaded()) return 0;
    auto const id = ResourceLocation::parse(ammoId);
    if (!id || *id == DefaultAssets::emptyAmmoId()) return 0;
    auto const index = TimelessAPI::getCommonAmmoIndex(*id);
    return index ? std::max(0, index->stackSize) : 0;
}

void cancelReload(Actor& actor) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).cancelReload();
}

void botInitialData(Actor& actor) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).initialData();
}

void botDraw(Actor& actor) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).draw();
}

void botAim(Actor& actor, bool aiming) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).aim(aiming);
}

bool botShoot(Actor& actor, float pitch, float yaw) {
    return isTaczLoaded() && IGunOperator::fromLivingEntity(actor).shoot(pitch, yaw) == ShootResult::SUCCESS;
}

void botReload(Actor& actor) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).reload();
}

void botBolt(Actor& actor) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).bolt();
}

void botMelee(Actor& actor) {
    if (isTaczLoaded()) IGunOperator::fromLivingEntity(actor).melee();
}

bool botIsReloading(Actor const& actor) {
    // The SDK wrapper requires Actor& even for read-only synchronized queries.
    return isTaczLoaded() && IGunOperator::fromLivingEntity(const_cast<Actor&>(actor)).getSynReloadState().isReloading();
}

std::int64_t botShootCooldownMs(Actor const& actor) {
    return isTaczLoaded() ? IGunOperator::fromLivingEntity(const_cast<Actor&>(actor)).getSynShootCoolDown() : -1;
}

bool registerEventHandlers(EventCallbacks callbacks) {
    if (!unregisterEventHandlers()) return false;
    std::string abiError;
    if (!checkRuntimeAbi(abiError)) {
        logger().warn("TaCZ listeners not registered: {}", abiError);
        return false;
    }

    auto& state = subscriptions();
    state.active = std::make_shared<std::atomic_bool>(false);
    auto& slots = state.slots;
    bool const registered =
        subscribe<EntityHurtByGunEvent::Pre>(slots[0], std::move(callbacks.onGunHurtPre), [](auto const& cb, auto& event) {
            if (event.getLogicalSide() != LogicalSide::SERVER || event.isCancelled()) return;
            GunHurtPreContext context{
                event.getBullet(),
                event.getHurtEntity(),
                event.getAttacker(),
                idString(event.getGunId(), DefaultAssets::emptyGunId()),
                idString(event.getGunDisplayId(), DefaultAssets::emptyGunId()),
                event.getBaseAmount(),
                event.isHeadShot(),
                event.getHeadshotMultiplier(),
            };
            cb(context);
            if (context.cancel) event.cancel();
            else if (context.suppressDirectDamage) {
                // Zero both damage parts before TaCZ applies knockback and hit feedback.
                // Cancelling Pre here would also discard the entity-hit explosion.
                event.setBaseAmount(0.f);
                event.setHeadshot(false);
            }
        })
        && subscribe<EntityHurtByGunEvent::Post>(slots[5], std::move(callbacks.onGunHurtPost), [](auto const& cb, auto const& event) {
            if (event.getLogicalSide() == LogicalSide::SERVER && event.getHurtEntity())
                cb(*event.getHurtEntity(), event.getAttacker(), event.getBullet());
        })
        && subscribe<EntityKillByGunEvent>(slots[1], std::move(callbacks.onGunKill), [](auto const& cb, auto const& event) {
            if (event.getLogicalSide() != LogicalSide::SERVER) return;
            cb(GunKillContext{
                event.getKilledEntity(),
                event.getAttacker(),
                idString(event.getGunId(), DefaultAssets::emptyGunId()),
                idString(event.getGunDisplayId(), DefaultAssets::emptyGunId()),
                event.getBaseDamage(),
                event.isHeadShot(),
                event.getHeadshotMultiplier(),
            });
        })
        && subscribe<GunShootEvent>(slots[2], std::move(callbacks.onGunShoot), [](auto const& cb, auto& event) {
            if (event.getLogicalSide() != LogicalSide::SERVER || event.isCancelled()) return;
            GunShootContext context{&event.getShooter(), &event.getGunItemStack()};
            cb(context);
            if (context.cancel) event.cancel();
        })
        && subscribe<tacz::api::event::common::GunFireEvent>(slots[6], std::move(callbacks.shouldBlockRound),
            [](auto const& cb, auto& event) {
                if (event.getLogicalSide() == LogicalSide::SERVER && !event.isCancelled() && cb(event.getShooter()))
                    event.cancel();
            })
        && subscribe<AmmoHitBlockEvent>(slots[3], std::move(callbacks.onAmmoHitBlock), [](auto const& cb, auto const& event) {
            // Telemetry only: cancellation would let the projectile pass through the block.
            cb(AmmoHitBlockContext{
                &event.getBlockSource(),
                &event.getAmmo(),
                event.getBlockX(),
                event.getBlockY(),
                event.getBlockZ(),
                idString(event.getGunId(), DefaultAssets::emptyGunId()),
                idString(event.getAmmoId(), DefaultAssets::emptyAmmoId()),
            });
        })
        && subscribe<tacz::api::event::common::GunReloadEvent>(slots[4], std::move(callbacks.shouldBlockReload),
            [](auto const& cb, auto& event) {
                if (event.getLogicalSide() == LogicalSide::SERVER && cb(event.getEntity())) event.cancel();
            });
    if (!registered) {
        if (!unregisterEventHandlers()) logger().error("TaCZ listener registration rollback incomplete");
        return false;
    }
    *state.active = true;
    return true;
}

bool unregisterEventHandlers() {
    auto& state = subscriptions();
    if (state.active) {
        *state.active = false;
        state.active.reset();
    }
    bool removedAll = true;
    for (auto& slot : state.slots) {
        if (!slot.listener) continue;
        try {
            auto& bus = ll::event::EventBus::getInstance();
            if (bus.removeListener(slot.listener) || !bus.hasListener(slot.listener)) {
                slot.listener.reset();
                logger().info("TaCZ listener unregistered: {}", slot.name);
                continue;
            }
            logger().error("TaCZ listener still registered: {}", slot.name);
        } catch (std::exception const& error) {
            logger().error("TaCZ listener cleanup failed for {}: {}", slot.name, error.what());
        } catch (...) {
            logger().error("TaCZ listener cleanup failed for {}: unknown exception", slot.name);
        }
        removedAll = false;
    }
    return removedAll;
}

void setReserve(ItemStackBase& gun, int limit) {
    IGun::setMaxDummyAmmoAmount(gun, limit);
    IGun::setDummyAmmoAmount(gun, limit);
}

int rewardReserve(ItemStackBase& gun, int capacity) {
    if (!isGunItem(gun) || !IGun::useDummyAmmo(gun) || !IGun::hasMaxDummyAmmo(gun)) return 0;
    int const before = IGun::getDummyAmmoAmount(gun);
    int const add = weapon::bonusRounds(before, IGun::getMaxDummyAmmoAmount(gun), capacity);
    if (!add) return 0;
    IGun::addDummyAmmoAmount(gun, add);
    return IGun::getDummyAmmoAmount(gun) - before;
}

} // namespace gamemod_tacz::TaczGateway
