#include "integration/ThrowStock.h"
#include "integration/ThrowContract.h"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace gamemod_tacz::throws;
using namespace gamemod_tacz::throws::contract;

void expect(bool condition, char const* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<std::string> releaseCalls;
int32_t resetResult = BT_OK;
int32_t configureResult = BT_OK;
int32_t unbindResult = BT_OK;
uint64_t configuredScope = 0;
int64_t configuredActor = 0;
uint32_t configuredTeam = 0;
uint32_t configuredFlags = 0;
int32_t configuredSlot = -1;
int64_t unboundActor = 0;

int32_t BT_CALL fakeReset(uint64_t scope, int64_t actor) {
    expect(scope == 77, "reset_actor receives the owned scope");
    expect(actor == -9, "reset_actor receives the actor id");
    releaseCalls.emplace_back("reset");
    return resetResult;
}

int32_t BT_CALL fakeConfigure(uint64_t scope, int64_t actor, uint32_t team, uint32_t flags, int32_t slot) {
    releaseCalls.emplace_back("revoke");
    configuredScope = scope;
    configuredActor = actor;
    configuredTeam = team;
    configuredFlags = flags;
    configuredSlot = slot;
    return configureResult;
}

int32_t BT_CALL fakeUnbind(BtScopeUnbindRequest const* request) {
    expect(request != nullptr, "unbind receives a request");
    expect(request->struct_size == sizeof(*request), "unbind request has its full size");
    expect(request->api_version == BT_SCOPE_API_VERSION, "unbind request has the scope API version");
    unboundActor = request->actor_id;
    releaseCalls.emplace_back("unbind");
    return unbindResult;
}

int32_t BT_CALL fakeCreateScope(BtScopeRequest const*, BtScopeCreateResult*) { return BT_OK; }
int32_t BT_CALL fakeDestroyScope(BtScopeIdRequest const*) { return BT_OK; }
int32_t BT_CALL fakeBind(BtScopeActorRequest const*) { return BT_OK; }
int32_t BT_CALL fakeSpectate(BtScopeActorRequest const*) { return BT_OK; }
int32_t BT_CALL fakeOutline(BtScopeVisibilityRequest const*, BtScopeVisibilityResult*) { return BT_OK; }
int32_t BT_CALL fakeManage(uint64_t) { return BT_OK; }
int32_t BT_CALL fakeStatus(int64_t, BtMatchStatus*) { return BT_OK; }
int32_t BT_CALL fakeHasItem(char const*) { return BT_OK; }
int32_t BT_CALL fakeDamageItem(int64_t, int64_t, char*, uint32_t) { return BT_OK; }
int32_t BT_CALL fakeFlash(BtFlashRequest const*, BtFlashResult*) { return BT_OK; }

BtScopeApi completeScopeApi() {
    BtScopeApi api{};
    api.struct_size = sizeof(api);
    api.api_version = BT_SCOPE_API_VERSION;
    api.create_scope = fakeCreateScope;
    api.destroy_scope = fakeDestroyScope;
    api.bind_player = fakeBind;
    api.spectate = fakeSpectate;
    api.unbind = fakeUnbind;
    api.query_outline = fakeOutline;
    return api;
}

BtMatchApi completeMatchApi() {
    BtMatchApi api{};
    api.struct_size = sizeof(api);
    api.api_version = BT_MATCH_API_VERSION;
    api.manage = fakeManage;
    api.configure_actor = fakeConfigure;
    api.reset_actor = fakeReset;
    api.status = fakeStatus;
    api.has_item = fakeHasItem;
    api.damage_item = fakeDamageItem;
    return api;
}

BtServerApi completeServerApi() {
    BtServerApi api{};
    api.struct_size = sizeof(api);
    api.api_version = BT_SERVER_API_VERSION;
    api.query_flash = fakeFlash;
    return api;
}

void resetReleaseFake(int32_t reset = BT_OK, int32_t configure = BT_OK, int32_t unbind = BT_OK) {
    releaseCalls.clear();
    resetResult = reset;
    configureResult = configure;
    unbindResult = unbind;
    configuredScope = 0;
    configuredActor = 0;
    configuredTeam = 0;
    configuredFlags = 0;
    configuredSlot = -1;
    unboundActor = 0;
}

} // namespace

void testThrowStockAllocationAndReconciliation() {
    auto duplicate = allocate({"frag", "frag"}, 3, {}, true);
    expect(duplicate.size() == 1, "duplicate slots collapse to one stock entry");
    expect(duplicate[0].capacity == 6 && duplicate[0].count == 6,
           "duplicate slots add their capacity and initial count");

    auto shortSlots = allocate({"smoke"}, 4, {}, true);
    expect(shortSlots.size() == 1 && shortSlots[0].id == "smoke" && shortSlots[0].count == 4,
           "a one-slot loadout allocates safely");
    auto emptySlots = allocate({"", ""}, 4, {}, true);
    expect(emptySlots.empty(), "empty short slot lists allocate no stock");
    auto secondOnly = allocate({"", "smoke"}, 2, {}, true);
    expect(secondOnly.size() == 1 && secondOnly[0].id == "smoke" && secondOnly[0].count == 2,
           "an empty first slot does not hide the second slot");

    std::vector<Stock> items{{"frag", 5, 5}, {"smoke", 2, 2}};
    uint64_t spent = 0;
    expect(reconcile(items, spent, 0), "initial consumed count is accepted");
    expect(reconcile(items, spent, 2), "new consumption is reconciled");
    expect(items[0].count == 3 && spent == 2, "consumption reduces only the selected stack");
    expect(reconcile(items, spent, 2), "repeated consumed count is idempotent");
    expect(items[0].count == 3 && spent == 2, "duplicate observations do not charge twice");

    expect(!reconcile(items, spent, 9), "consumption beyond the selected stack is rejected");
    expect(items[0].count == 3 && spent == 2, "over-limit consumption leaves stock and counter unchanged");
    expect(!reconcile(items, spent, 1), "a regressed binding counter is rejected");
    expect(items[0].count == 3 && spent == 2, "counter regression leaves stock and counter unchanged");

    std::vector<Stock> noItems;
    uint64_t emptySpent = 0;
    expect(reconcile(noItems, emptySpent, 0), "an empty stock accepts an unchanged counter");
    expect(!reconcile(noItems, emptySpent, 1), "an empty stock rejects new consumption");
}

void testThrowContractTablesPermissionsAndDeathFlags() {
    auto scope = completeScopeApi();
    auto match = completeMatchApi();
    auto server = completeServerApi();
    expect(usable(&scope, &match, &server), "complete v1 tables are usable");
    expect(!usable(nullptr, &match, &server), "a missing scope table is unavailable");
    expect(!usable(&scope, nullptr, &server), "a missing match table is unavailable");
    expect(!usable(&scope, &match, nullptr), "a missing server table is unavailable");

    auto shortScope = scope;
    --shortScope.struct_size;
    expect(!usable(&shortScope, &match, &server), "a short API table is rejected");
    auto wrongVersion = match;
    ++wrongVersion.api_version;
    expect(!usable(&scope, &wrongVersion, &server), "a mismatched API version is rejected");
    auto missingUnbind = scope;
    missingUnbind.unbind = nullptr;
    expect(!usable(&missingUnbind, &match, &server), "a required scope function pointer is checked");
    auto missingConfigure = match;
    missingConfigure.configure_actor = nullptr;
    expect(!usable(&scope, &missingConfigure, &server), "a required match function pointer is checked");
    auto missingFlash = server;
    missingFlash.query_flash = nullptr;
    expect(!usable(&scope, &match, &missingFlash), "a required server function pointer is checked");

    expect(permissions(true, true, true, true) == (BT_FRIENDLY_FIRE | BT_CAN_THROW),
           "spawn protection keeps friendly-fire policy and throw permission without targeting");
    expect(permissions(false, true, false, true) == (BT_TARGETABLE | BT_CAN_THROW),
           "an unprotected fighting player can be targeted and throw");
    expect(permissions(true, false, false, true) == BT_FRIENDLY_FIRE,
           "a non-fighting player receives no combat actions");

    auto const previous = BT_TARGETABLE | BT_FRIENDLY_FIRE | BT_CAN_THROW;
    expect(downFlags(previous, false) == BT_FRIENDLY_FIRE,
           "death clears targeting and throw permission once BT is idle");
    expect(downFlags(previous, true) == (BT_FRIENDLY_FIRE | BT_CAN_THROW),
           "death preserves an in-progress throw while always clearing targeting");
}

void testThrowContractReleaseOrdering() {
    auto scope = completeScopeApi();
    auto match = completeMatchApi();

    resetReleaseFake();
    expect(release(scope, match, 77, -9, false), "an active player binding releases successfully");
    expect(releaseCalls == std::vector<std::string>{"reset", "revoke", "unbind"},
           "player release resets BT state, revokes permissions, then unbinds");
    expect(configuredScope == 77 && configuredActor == -9 && configuredTeam == 0 &&
               configuredFlags == 0 && configuredSlot == slot,
           "release revokes the matching actor in the owned scope");
    expect(unboundActor == -9, "release unbinds the requested actor");

    resetReleaseFake();
    expect(release(scope, match, 77, -9, true), "a spectator binding releases successfully");
    expect(releaseCalls == std::vector<std::string>{"reset", "unbind"},
           "spectator release resets before unbinding and does not configure combat permissions");

    resetReleaseFake(BT_NOT_FOUND);
    expect(release(scope, match, 77, -9, false), "BT may already have forgotten a disconnected player");
    expect(releaseCalls == std::vector<std::string>{"reset"},
           "a vanished binding must not revoke another room or disable remaining players");

    resetReleaseFake(BT_INVALID);
    expect(!release(scope, match, 77, -9, false), "a failed reset aborts release");
    expect(releaseCalls == std::vector<std::string>{"reset"},
           "failed reset does not revoke or unbind a possibly foreign binding");

    resetReleaseFake(BT_OK, 1);
    expect(!release(scope, match, 77, -9, false), "a failed revoke is reported");
    expect(releaseCalls == std::vector<std::string>{"reset", "revoke", "unbind"},
           "release still unbinds after a failed permission revoke");
}
