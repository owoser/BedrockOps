#include "integration/ThrowBridge.h"
#include "armory/ArmoryManager.h"
#include "armory/ThrowableDefaults.h"
#include "armory/TaczNbtCodec.h"
#include "room/Room.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/network/packet/PlayerHotbarPacket.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/item/ItemStack.h"
#include "integration/ThrowContract.h"
#include "ThrowCompatibility.h"
#include "core/Logger.h"
#include "ll/api/service/Bedrock.h"
#include "mc/world/level/Level.h"
#include <nlohmann/json.hpp>
#include <Windows.h>
#include <bit>
#include <cmath>
#include <utility>

namespace gamemod_tacz::throws {
namespace {
using contract::slot;
struct Api {
    HMODULE module{};
    BtScopeApi const* rooms{};
    BtMatchApi const* match{};
    BtServerApi const* server{};
    bool usable{};
};
template<class F>
auto resolve(HMODULE mod, char const* exportName, unsigned version) {
    auto fn = std::bit_cast<F>(GetProcAddress(mod, exportName));
    auto table = fn ? fn() : nullptr;
    return contract::header(table, version) ? table : nullptr;
}
Api const& api() {
    static Api cache;
    auto mod = GetModuleHandleW(L"BedrockThrow.dll");
    if (mod != cache.module) {
        cache = {};
        if (mod && !compatibleThrowVersion().empty()) {
            cache.module = mod;
            cache.rooms = resolve<GetBedrockThrowScopeApiFn>(mod, "GetBedrockThrowScopeApi", BT_SCOPE_API_VERSION);
            cache.match = resolve<GetBedrockThrowMatchApiFn>(mod, "GetBedrockThrowMatchApi", BT_MATCH_API_VERSION);
            cache.server = resolve<GetBedrockThrowServerApiFn>(mod, "GetBedrockThrowServerApi", BT_SERVER_API_VERSION);
            cache.usable = contract::usable(cache.rooms, cache.match, cache.server);
        }
    }
    return cache;
}
int64_t id(Player& p) { return p.getOrCreateUniqueID().rawID; }
bool scopeObscured(Api const& a, int64_t viewer, int64_t target) {
    BtScopeVisibilityRequest q{sizeof(q), BT_SCOPE_API_VERSION, viewer, target};
    BtScopeVisibilityResult v{sizeof(v), BT_SCOPE_API_VERSION};
    return a.rooms->query_outline(&q, &v) == BT_OK && (v.hidden || !v.outline_visible);
}
int32_t queryFlash(Api const& a, int64_t viewer, BtFlashResult& result) {
    // BT owns the flash clock. The unsigned field carries the full raw actor ID.
    BtFlashRequest request{sizeof(request), BT_SERVER_API_VERSION, static_cast<uint64_t>(viewer), 0};
    return a.server->query_flash(&request, &result);
}
BtMatchStatus status(int64_t actor) {
    BtMatchStatus out{sizeof(out), BT_MATCH_API_VERSION};
    auto const& a = api();
    if (!a.usable || a.match->status(actor, &out) != BT_OK || !contract::header(&out, BT_MATCH_API_VERSION)) return {};
    return out;
}
void selectSlot(Player& p, int i) {
    (void)p.setSelectedSlot(i);
    PlayerHotbarPacket packet{};
    packet.mSelectedSlot = i;
    packet.mShouldSelectSlot = true;
    packet.mContainerId = ContainerID::Inventory;
    p.sendNetworkPacket(packet);
}
void selectWeapon(Player& p) {
    if (p.getSelectedItemSlot() != slot) return;
    auto& inv = p.getInventory();
    for (int i : {0, 1, 3, 4}) {
        if (inv.getItem(i).isNull()) continue;
        selectSlot(p, i);
        break;
    }
}
}
bool available() { return api().usable; }
bool ready(Player& p) { return available() && status(id(p)).ready; }
bool known(std::string const& name) {
    return available() && name.starts_with("bedrock_throw:") && name.find('\0') == std::string::npos &&
           api().match->has_item(name.c_str()) == BT_OK;
}
bool obscured(Player& viewer, Player& target) {
    auto const& a = api();
    if (!a.usable) return false;
    auto const viewerId = id(viewer);
    if (scopeObscured(a, viewerId, id(target))) return true;
    BtFlashResult r{sizeof(r), BT_SERVER_API_VERSION};
    return queryFlash(a, viewerId, r) == BT_OK && r.channels[0].intensity >= .5f;
}
bool visibilityObscured(Player& viewer, Player& target) {
    auto const& a = api();
    return a.usable && scopeObscured(a, id(viewer), id(target));
}
VisualFlash visualFlash(Player& viewer) {
    auto const& a = api();
    if (!a.usable) return {};
    BtFlashResult r{sizeof(r), BT_SERVER_API_VERSION};
    switch (queryFlash(a, id(viewer), r)) {
    case BT_NOT_FOUND: return {.status = FlashStatus::NotFound};
    case BT_UNAVAILABLE: return {};
    case BT_OK: break;
    default: return {.status = FlashStatus::Invalid};
    }
    auto const& visual = r.channels[0]; // BT server API v1 orders the visual channel first.
    if (!contract::header(&r, BT_SERVER_API_VERSION) || r.dimension != static_cast<int>(viewer.getDimensionId()) ||
        !std::isfinite(visual.intensity) || visual.intensity < 0.f || visual.intensity > 1.f ||
        (visual.intensity > 0.f && !visual.hold_remaining && !visual.recover_remaining)) {
        return {.status = FlashStatus::Invalid};
    }
    return {FlashStatus::Sampled, visual.intensity, visual.hold_remaining, visual.recover_remaining, r.revision};
}
std::string damageItem(Player& target, Player* source) {
    char buf[256]{};
    auto const& a = api();
    if (!source || !a.usable || a.match->damage_item(id(target), id(*source), buf, sizeof(buf)) != BT_OK) return {};
    return buf[sizeof(buf) - 1] == 0 ? std::string(buf) : std::string{};
}
Match::~Match() { reset(); }
void Match::reset() {
    auto const& a = api();
    if (scope && a.usable) {
        for (auto const& [uuid, m] : members)
            (void)contract::release(*a.rooms, *a.match, scope, m.actor, m.spectator);
        BtScopeIdRequest req{sizeof(req), BT_SCOPE_API_VERSION, scope};
        if (a.rooms->destroy_scope(&req) != BT_OK)
            logger().warn("BedrockThrow 清理作用域失败 scope={}", scope);
    }
    members.clear();
    scope = 0;
    disabled = false;
}
void Match::disable(char const* reason) {
    if (disabled) return;
    logger().warn("本回合已关闭投掷物，其他装备不受影响 (BedrockThrow {}, scope={})", reason, scope);
    // Do not leave usable stacks behind when a managed scope disappears.
    if (auto level = ll::service::getLevel()) {
        for (auto const& [uuid, m] : members) {
            auto* p = level->getPlayer(ActorUniqueID{m.actor});
            if (!p || p->getUuid().asString() != uuid) continue;
            auto& inv = p->getInventory();
            if (!TaczNbtCodec::readCustomTag(inv.getItem(slot), "BOThrow")) continue;
            inv.setItem(slot, ItemStack::EMPTY_ITEM());
            selectWeapon(*p);
            p->refreshInventory();
        }
    }
    reset();
    disabled = true;
}
void Match::start() {
    reset();
    auto const& a = api();
    if (!a.usable) return disable("API unavailable");
    BtScopeRequest req{sizeof(req), BT_SCOPE_API_VERSION};
    BtScopeCreateResult out{sizeof(out), BT_SCOPE_API_VERSION};
    if (a.rooms->create_scope(&req, &out) != BT_OK || !out.scope_id) return disable("create_scope");
    scope = out.scope_id;
    if (a.match->manage(scope) != BT_OK) disable("manage");
}
void Match::leave(std::string const& uuid) {
    auto it = members.find(uuid);
    if (it == members.end()) return;
    auto const& a = api();
    if (!a.usable || !contract::release(*a.rooms, *a.match, scope, it->second.actor, it->second.spectator))
        return disable("release");
    members.erase(it);
}
Match::Member* Match::bind(Player& p, std::string const& uuid, bool spectator) {
    if (!scope) return nullptr;
    auto const& a = api();
    if (!a.usable) {
        disable("API unavailable");
        return nullptr;
    }
    if (auto it = members.find(uuid); it != members.end()) {
        if (it->second.actor == id(p) && it->second.spectator && spectator) return &it->second;
        leave(uuid);
        if (!scope) return nullptr;
    }
    BtScopeActorRequest req{sizeof(req), BT_SCOPE_API_VERSION, scope, id(p)};
    auto const fn = spectator ? a.rooms->spectate : a.rooms->bind_player;
    if (fn(&req) != BT_OK) {
        disable(spectator ? "spectate" : "bind_player");
        return nullptr;
    }
    auto& member = members[uuid];
    member.actor = req.actor_id;
    member.spectator = spectator;
    return &member;
}
bool Match::configure(Member& m, unsigned team, unsigned flags) {
    auto const& a = api();
    if (!a.usable || a.match->configure_actor(scope, m.actor, team, flags, slot) != BT_OK) {
        disable("configure_actor");
        return false;
    }
    m.flags = flags;
    return true;
}
void Match::watch(Player& p, std::string const& uuid) { bind(p, uuid, true); }
void Match::deploy(Player& p, RoomPlayer const& rp, Room const& room, bool fresh) {
    // Preserve BO stock across respawn, but never reuse BT's binding counter.
    std::vector<Stock> old;
    bool refill = fresh || room.throwableRefillOnRespawn();
    if (auto it = members.find(rp.uuid); it != members.end()) {
        auto& previous = it->second;
        if (!previous.spectator && !rp.isBot && previous.actor == id(p)) {
            auto state = status(previous.actor);
            if (!state.struct_size || !sync(p, previous, state.consumed)) return disable("respawn status");
        }
        old = std::move(previous.items);
        refill = refill || !previous.initialized;
    } else {
        refill = true;
    }
    auto* m = bind(p, rp.uuid, false);
    if (!m || !configure(*m, unsigned(rp.team), 0)) return;
    if (rp.isBot) return;
    auto const count = room.throwableCount();
    std::vector<std::string> ids;
    if (count > 0) {
        ids = ArmoryManager::getInstance().throwableItems(p, rp.activeLoadoutRef);
        std::erase_if(ids, [](auto const& s) { return !known(s); });
    }
    m->items = allocate(ids, count, old, refill);
    m->rewards = 0;
    m->initialized = true;
    m->placed = false;
    m->pending = !m->items.empty();
    auto state = status(m->actor);
    if (!state.struct_size) return disable("deploy status");
    m->spent = state.consumed;
    if (m->pending && state.ready && !state.busy) show(p, *m);
}
void Match::show(Player& p, Member& m) {
    auto& inv = p.getInventory();
    auto const& current = inv.getItem(slot);
    if (!current.isNull() && !TaczNbtCodec::readCustomTag(current, "BOThrow")) return;
    if (m.items.empty() || !m.items.front().count) {
        if (!current.isNull()) inv.setItem(slot, ItemStack::EMPTY_ITEM());
        selectWeapon(p);
        m.placed = false;
    } else {
        auto const& item = m.items.front();
        auto stack = TaczNbtCodec::createTaggedUtilityItem(item.id, {}, {}, "BOThrow", item.id, true);
        if (stack.isNull() || stack.getTypeName() != item.id) return;
        stack.set(std::min(item.count, int(stack.getMaxStackSize())));
        inv.setItem(slot, stack);
        m.placed = true;
    }
    m.pending = false;
    p.refreshInventory();
}
bool Match::sync(Player& p, Member& m, uint64_t consumed) {
    auto const before = m.spent;
    if (!reconcile(m.items, m.spent, consumed)) return false;
    if (before != consumed && (!m.items.front().count || p.getInventory().getItem(slot).isNull())) m.pending = true;
    applyReward(m);
    return true;
}
void Match::update(Player& p, RoomPlayer const& rp, Room& room, uint64_t tick, bool cycle) {
    if (!scope) return;
    auto it = members.find(rp.uuid);
    if (!available() || it == members.end() || it->second.actor != id(p) || it->second.spectator)
        return disable("player binding");
    auto& m = it->second;
    bool const fight = room.canPlayerFight(rp);
    bool canThrow = false;
    if (!rp.isBot && fight && !m.items.empty()) {
        auto const before = m.spent;
        auto const state = status(m.actor);
        if (!state.struct_size || !sync(p, m, state.consumed)) return disable("inventory status");
        if (m.spent > before) {
            room.clearSpawnProtection(rp.uuid);
            room.markPlayerActive(rp.uuid, tick);
        }
        // The core owns stack deductions and all release recovery time.
        if (state.ready && !state.busy) {
            bool const select = cycle && m.placed && p.getSelectedItemSlot() != slot;
            if (select) selectSlot(p, slot);
            bool const swap = cycle && !select && m.placed && tick >= m.nextSwitch;
            if (advance(m.items, swap)) {
                m.pending = true;
                m.nextSwitch = tick + 5;
            }
            if (m.pending) show(p, m);
        }
        canThrow = state.ready && m.placed && room.throwableCount() > 0;
    }
    auto const flags = contract::permissions(room.config().rules.friendlyFire, fight, rp.spawnProtected(tick), canThrow);
    if (flags != m.flags) configure(m, unsigned(rp.team), flags);
}
void Match::down(Player& p, RoomPlayer const& rp) {
    auto it = members.find(rp.uuid);
    if (it == members.end()) return;
    auto& m = it->second;
    if (m.actor != id(p) || m.spectator) return disable("death binding");
    bool busy = false;
    if (!rp.isBot) {
        auto const state = status(m.actor);
        if (!state.struct_size || !sync(p, m, state.consumed)) return disable("death status");
        busy = state.busy != 0;
    }
    // BO intercepts lethal HP before vanilla die. On a logical death, leaving
    // the throw slot invalidates held use even when the last stack is empty.
    // BT resolves the fuse at its saved position, never at the waiting area.
    // For native deaths keep the same binding so BT can observe !isAlive().
    if (busy && !rp.nativeRespawn.pending && p.getSelectedItemSlot() == slot) selectSlot(p, 0);
    m.placed = false;
    m.settling = busy;
    configure(m, unsigned(rp.team), contract::downFlags(m.flags, busy));
}
void Match::settleDeath(Player& p, RoomPlayer const& rp, bool spectating) {
    auto it = members.find(rp.uuid);
    if (it == members.end() || it->second.spectator) return;
    auto& m = it->second;
    if (m.actor != id(p)) return disable("stale death binding");
    if (m.settling) {
        auto const state = status(m.actor);
        if (!state.struct_size || !sync(p, m, state.consumed)) return disable("settle status");
        if (state.busy) {
            if (!rp.nativeRespawn.pending && p.getSelectedItemSlot() == slot) selectSlot(p, 0);
            return;
        }
        m.settling = false;
        if (!configure(m, unsigned(rp.team), contract::downFlags(m.flags, false))) return;
    }
    if (spectating) watch(p, rp.uuid);
}
void Match::reward(Player&, RoomPlayer const& rp) {
    auto it = members.find(rp.uuid);
    if (it == members.end() || !rp.alive || it->second.items.empty()) return;
    auto& m = it->second;
    // Consumption is reconciled on the next update, including an immediate kill on release.
    m.rewards = std::min(16, m.rewards + 1);
}
void Match::applyReward(Member& m) {
    auto left = std::exchange(m.rewards, 0);
    for (auto& s : m.items) {
        if (!left) break;
        int const delta = std::min(left, s.capacity - s.count);
        s.count += delta;
        left -= delta;
        if (delta) m.pending = true;
    }
}
void Match::hud(nlohmann::json& data, RoomPlayer const& rp) const {
    auto it = members.find(rp.uuid);
    if (it == members.end() || !it->second.placed || it->second.items.empty()) return;
    auto const& v = it->second.items;
    auto label = [](std::string const& id) {
        for (auto const& row : throwable_defaults::items)
            if (row.itemId == id) return std::string(row.displayName);
        return id;
    };
    data["throwables"] = {{"active", label(v[0].id)}, {"activeId", v[0].id}, {"count", v[0].count},
        {"other", v.size() > 1 ? label(v[1].id) : ""},
        {"otherId", v.size() > 1 ? v[1].id : ""},
        {"otherCount", v.size() > 1 ? v[1].count : 0}};
}
}
