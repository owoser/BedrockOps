#pragma once
#include "../../third_party/bedrock-throw-sdk/include/bedrock_throw_match_api.h"
#include "../../third_party/bedrock-throw-sdk/include/bedrock_throw_scope_api.h"
#include "../../third_party/bedrock-throw-sdk/include/bedrock_throw_server_api.h"

namespace gamemod_tacz::throws::contract {
inline constexpr int slot = 2;

template<class T>
bool header(T const* table, unsigned version) {
    return table && table->struct_size >= sizeof(T) && table->api_version == version;
}
inline bool usable(BtScopeApi const* s, BtMatchApi const* m, BtServerApi const* v) {
    return header(s, BT_SCOPE_API_VERSION) && s->create_scope && s->destroy_scope && s->bind_player &&
        s->spectate && s->unbind && s->query_outline &&
        header(m, BT_MATCH_API_VERSION) && m->manage && m->configure_actor && m->reset_actor &&
        m->status && m->has_item && m->damage_item &&
        header(v, BT_SERVER_API_VERSION) && v->query_flash;
}

inline unsigned permissions(bool friendly, bool fight, bool protectedSpawn, bool canThrow) {
    return (friendly ? BT_FRIENDLY_FIRE : 0u) | (fight && !protectedSpawn ? BT_TARGETABLE : 0u) |
        (fight && canThrow ? BT_CAN_THROW : 0u);
}

// Preserve only the original action while BT observes death or a change of
// selected slot. Never re-enable targeting on a defeated actor.
inline unsigned downFlags(unsigned previous, bool busy) {
    return previous & (BT_FRIENDLY_FIRE | (busy ? BT_CAN_THROW : 0u));
}

inline bool release(BtScopeApi const& rooms, BtMatchApi const& match, uint64_t scope, int64_t actor, bool spectator) {
    // reset_actor checks scope ownership. unbind only takes an actor ID, so
    // never unbind a stale actor now owned by another room.
    // BT can forget the binding first in its own disconnect listener.
    // There is then nothing left to release for this scope.
    auto const result = match.reset_actor(scope, actor);
    if (result == BT_NOT_FOUND) return true;
    if (result != BT_OK) return false;
    bool revoked = spectator || match.configure_actor(scope, actor, 0, 0, slot) == BT_OK;
    BtScopeUnbindRequest req{sizeof(req), BT_SCOPE_API_VERSION, actor};
    return rooms.unbind(&req) == BT_OK && revoked;
}
} // namespace gamemod_tacz::throws::contract
