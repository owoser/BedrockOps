#include "net/ClientNetSession.h"

#include "net/GamePackets.h"
#include "ThrowCompatibility.h"
#include "covers/CoverCache.h"
#include "ll/api/io/Logger.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/network/packet/PacketRegistrar.h"
#include "mc/network/NetworkIdentifier.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <optional>
#include <random>
#include <string_view>
#include <tuple>
#include <utility>

namespace gamemod_tacz::client {
namespace {
using namespace std::chrono_literals;

constexpr std::size_t kMapInterestLimit = 128;
constexpr auto kMapInterestLifetime = 1s;
constexpr auto kMapResponseTimeout = 2s;
constexpr auto kMapRefresh = 12s;
constexpr auto kMapGrantGrace = 26s; // enlarged viewer keeps its last queried ref; cache must still mark it visible
constexpr auto kLocalRequestTimeout = 25s;

struct MapInterest {
    std::optional<std::uint64_t> revision;
    ClientClock::time_point visibleAt{};
    ClientClock::time_point refreshAt{};
    std::optional<Json> presentation;
};

struct MapQuery {
    std::string requestId;
    ClientClock::time_point deadline;
    std::map<std::string, std::optional<std::uint64_t>, std::less<>> ids;
};

struct LocalCoverRequest {
    std::string hash;
    std::string requestId;
    ClientClock::time_point deadline;
    net::LocalCoverAssembler assembler;
    std::optional<std::vector<std::uint8_t>> answer; // null while in flight; empty = terminal failure
    bool sent = false;
};

std::optional<std::size_t> localSizeField(Json const& payload, char const* key) {
    auto const it = payload.find(key);
    if (it == payload.end() || !it->is_number_unsigned()) return std::nullopt;
    auto const value = it->get<std::uint64_t>();
    return std::in_range<std::size_t>(value) ? std::optional<std::size_t>(value) : std::nullopt;
}

std::int64_t monoMs(ClientClock::time_point now) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

Json parse(std::string const& text) {
    // Packet strings are size-bounded by the shared codec. Bound nesting too
    // before nlohmann builds a recursive value tree (including destruction).
    int depth = 0;
    bool quoted = false, escaped = false;
    for (auto ch : text) {
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == '"')
                quoted = false;
        } else if (ch == '"')
            quoted = true;
        else if (ch == '{' || ch == '[') {
            if (++depth > 48) return {};
        } else if (ch == '}' || ch == ']') {
            if (--depth < 0) return {};
        }
    }
    return Json::parse(text, nullptr, false);
}

bool validContainer(Json const& json) {
    return json.is_array() || json.is_object();
}

bool hasMatchHud(net::HudPhase phase) {
    return phase >= net::HudPhase::Countdown && phase <= net::HudPhase::Spectating;
}

std::string_view stringField(Json const& value, char const* key) {
    auto const field = value.find(key);
    if (field == value.end()) return {};
    auto const* text = field->get_ptr<std::string const*>();
    return text ? std::string_view(*text) : std::string_view{};
}

std::int64_t matchIdOf(Json const& value) {
    auto const field = value.find("matchId");
    if (field == value.end()) return 0;
    if (auto const* n = field->get_ptr<Json::number_unsigned_t const*>())
        return std::in_range<std::int64_t>(*n) ? static_cast<std::int64_t>(*n) : 0;
    if (auto const* n = field->get_ptr<Json::number_integer_t const*>()) return *n > 0 ? *n : 0;
    return 0;
}

bool matchesSettlement(HudSnapshot const& hud, Json const& envelope) {
    auto const roomCode = stringField(envelope, "roomCode");
    return !hud.spectator && !roomCode.empty() && hud.roomCode == roomCode && matchIdOf(envelope) > 0 &&
           matchIdOf(hud.objective) == matchIdOf(envelope);
}

template <typename PacketT> struct Handler final : ll::network::IPacketHandler {
    using Forward = void (*)(void*, NetworkIdentifier const&, PacketT const&);
    void* session = nullptr;
    Forward forward = nullptr;

    void handle(NetworkIdentifier const& sender, NetEventCallback&, ll::network::PacketSide side,
                ll::network::Packet const& packet) const override {
        if (side == ll::network::PacketSide::Client && forward) {
            forward(session, sender, static_cast<PacketT const&>(packet));
        }
    }

    bool attach(ll::network::PacketRegistrar& registry) {
        return registry.registerHandler(ll::network::getPacketId<PacketT>, ll::network::getPacketRuntimeId<PacketT>,
                                        *this, ll::network::PacketSide::Client);
    }

    void detach(ll::network::PacketRegistrar& registry) {
        registry.unregisterHandler(ll::network::getPacketRuntimeId<PacketT>, ll::network::PacketSide::Client);
    }
};
} // namespace

struct ClientNetSession::Impl {
    mutable std::mutex mutex;
    std::mutex lifecycle;
    ClientSnapshot state;
    mutable std::shared_ptr<ClientSnapshot const> published;
    bool enabled = false, tacz = false, rejected = false, helloSent = false;
    std::string version;
    std::string nonceRoot;
    std::uint64_t combatSerial = 0;
    std::uint64_t nonceSeq = 0, screenRevision = 0, gunsmithRevision = 0, hostRevision = 0, feedbackSeq = 0;
    std::uint32_t seq = 0, lastPong = 0;
    std::array<std::pair<std::uint32_t, std::int64_t>, 16> probes{};
    std::optional<NetworkIdentifier> remote;
    SubClientId coverSenderSubId = SubClientId::PrimaryClient;
    std::uint64_t connectionEpoch = 0;
    std::array<std::map<std::string, MapInterest, std::less<>>, 3> mapInterests;
    std::array<std::optional<MapQuery>, 3> mapQueries;
    std::optional<LocalCoverRequest> localCover;
    std::string mapRoomId;
    bool mapRoomIsBuild = false;
    ClientClock::time_point nextMapQuery{};
    std::size_t nextMapScope = 0;
    bool serverAllowsHttpMapCovers = false;
    std::int64_t lastSettlementId = 0;
    std::string lastSettlementRoom;
    PlayerCenterSettlement pendingSettlement;
    ClientClock::time_point discoveryEnd{}, nextHello{}, nextPing{}, lastPongAt{};
    double lastRtt = 0.0, jitter = 0.0, ping = 0.0;

    std::tuple<Handler<net::ServerWelcomePacket>, Handler<net::RttPongPacket>, Handler<net::UiOpenScreenPacket>,
               Handler<net::RoomStateSyncPacket>, Handler<net::GunsmithSyncPacket>, Handler<net::EconomySyncPacket>,
               Handler<net::HudMatchStatePacket>, Handler<net::KillFeedEventPacket>,
               Handler<net::ScoreboardSnapshotPacket>, Handler<net::HitMarkerEventPacket>>
        handlers;

    template <typename P> void bind(Handler<P>& handler) {
        handler.session = this;
        handler.forward = [](void* self, NetworkIdentifier const& sender, P const& packet) {
            auto& impl = *static_cast<Impl*>(self);
            std::lock_guard lock(impl.mutex);
            if (!impl.enabled || !impl.state.joined || (impl.remote && *impl.remote != sender)) return;
            if constexpr (std::is_same_v<P, net::ServerWelcomePacket>) {
                if (impl.helloSent && !impl.state.accepted && !impl.rejected) {
                    impl.remote = sender;
                    impl.coverSenderSubId = packet.mSenderSubId;
                    impl.receive(packet);
                    impl.published.reset();
                }
            } else if (impl.state.accepted) {
                if constexpr (std::is_same_v<P, net::RoomStateSyncPacket>) {
                    auto const kind = static_cast<net::RoomSyncKind>(packet.syncKind);
                    auto const coverPeer = impl.mapEnabled() && impl.coverSenderSubId == packet.mSenderSubId;
                    if (kind == net::RoomSyncKind::MapPresentation || kind == net::RoomSyncKind::LocalCoverChunk) {
                        if (coverPeer) impl.receiveCoverState(kind, packet.payloadJson);
                        return; // Streaming never invalidates/copies the normal UI snapshot.
                    }
                    if (kind == net::RoomSyncKind::CombatFeedback && impl.coverSenderSubId != packet.mSenderSubId) return;
                    impl.receive(packet, coverPeer);
                } else {
                    impl.receive(packet);
                }
                impl.published.reset();
            }
        };
    }

    [[nodiscard]] bool mapEnabled() const {
        return enabled && state.joined && state.accepted && remote &&
               (state.serverCapabilities & net::CapabilityFlags::kMapPresentation) != 0;
    }

    std::string coverRequestId() {
        return nonceRoot + ":" + std::to_string(connectionEpoch) + ":" + std::to_string(++nonceSeq);
    }

    void invalidateMaps() {
        for (auto& scope : mapInterests) scope.clear();
        for (auto& query : mapQueries) query.reset();
        if (localCover) {
            // Keep the identity until tick can cancel at the server, not its buffered data.
            localCover->deadline = {};
            localCover->assembler = {};
            localCover->answer.reset();
        }
    }

    void setServerHttpPolicy(bool allowed) {
        if (serverAllowsHttpMapCovers == allowed) return;
        // Publish the gate synchronously: an already-open viewer may still hold an old URL.
        // CoverCache releases its mutex before invoking the session's requester.
        bedrockops::covers::coverCache().setServerHttpAllowed(allowed);
        serverAllowsHttpMapCovers = allowed;
        invalidateMaps();
    }

    void updateServerHttpPolicy(Json const& payload) {
        if (!payload.is_object()) return;
        auto const field = payload.find("allowHttpMapCovers");
        // Missing in older snapshots is not a new policy; a present malformed value cannot opt in.
        if (field != payload.end()) setServerHttpPolicy(field->is_boolean() && field->get<bool>());
    }

    void updateMapRoom(std::string_view roomId, bool building = false) {
        if (mapRoomId == roomId && mapRoomIsBuild == building) return;
        mapRoomId = roomId;
        mapRoomIsBuild = building;
        invalidateMaps();
    }

    [[nodiscard]] bool hasCoverGrant(std::string_view hash, ClientClock::time_point now) const {
        for (auto const& scope : mapInterests) {
            if (std::ranges::any_of(scope, [&](auto const& entry) {
                auto const& interest = entry.second;
                return interest.presentation && now < interest.refreshAt + kMapGrantGrace - kMapRefresh &&
                       net::localCoverHash(*interest.presentation) == hash;
            })) return true;
        }
        return false;
    }

    void reset(bool joined) {
        state = {};
        published.reset();
        state.joined = joined;
        state.connectionEpoch = ++connectionEpoch;
        invalidateMaps();
        localCover.reset();
        mapRoomId.clear();
        mapRoomIsBuild = false;
        nextMapQuery = {};
        nextMapScope = 0;
        setServerHttpPolicy(false);
        pendingSettlement = {};
        lastSettlementId = 0;
        lastSettlementRoom.clear();
        state.screenRevision = ++screenRevision;
        state.gunsmithRevision = ++gunsmithRevision;
        remote.reset();
        rejected = false;
        helloSent = false;
        probes.fill({});
        nextHello = nextPing = lastPongAt = {};
        discoveryEnd = joined ? ClientClock::now() + 15s : ClientClock::time_point{};
        lastPong = 0;
        lastRtt = jitter = ping = 0.0;
    }

    void receive(net::ServerWelcomePacket const& packet) {
        bool const matched = (packet.serverCapabilities & net::CapabilityFlags::kThrowVersion) != 0;
        state.accepted = packet.accepted && packet.serverProtocolVersion == net::kProtocolVersion && matched;
        if (packet.accepted && !matched)
            ll::mod::NativeMod::current()->getLogger().warn("服务器未校验 BedrockThrow 版本，请同步更新基岩行动双端。");
        rejected = !state.accepted;
        state.hudActive = state.accepted && packet.hudActive;
        state.serverCapabilities = packet.serverCapabilities;
        state.shopCatalogHash = packet.shopCatalogHash;
        ll::mod::NativeMod::current()->getLogger().info(
            "[ClientNet] ServerWelcome: accepted={} proto={} caps={}",
            state.accepted, packet.serverProtocolVersion, state.serverCapabilities
        );
    }

    void receive(net::RttPongPacket const& packet) {
        auto& outstanding = probes[packet.seq % probes.size()];
        if (outstanding.first != packet.seq || outstanding.second != packet.clientSendMonoMs ||
            static_cast<std::int32_t>(packet.seq - lastPong) <= 0)
            return;
        auto const now = ClientClock::now();
        auto const elapsed = monoMs(now) - outstanding.second;
        outstanding = {};
        if (elapsed < 0 || elapsed > 10000) return;
        lastPong = packet.seq;
        auto const rtt = static_cast<double>(elapsed);
        bool const first = state.pingMs < 0;
        jitter = first ? 0.0 : jitter + (std::abs(rtt - lastRtt) - jitter) * 0.2;
        auto const peer = static_cast<double>(std::min(packet.peerRttMs, 9999u));
        auto const sample = peer > 0 ? 0.65 * peer + 0.35 * rtt : rtt;
        ping = first ? sample : ping + (sample - ping) * 0.25;
        state.pingMs = static_cast<int>(std::lround(ping));
        state.jitterMs = static_cast<int>(std::lround(jitter));
        state.tps100 = packet.tps100 >= 0 && packet.tps100 <= 100000 ? packet.tps100 : -1;
        state.mspt100 = packet.mspt100 >= 0 && packet.mspt100 <= 6000000 ? packet.mspt100 : -1;
        lastRtt = rtt;
        lastPongAt = now;
    }

    void receive(net::UiOpenScreenPacket const& packet) {
        if (packet.screenKind > static_cast<std::uint8_t>(net::ScreenKind::AdminPanel)) return;
        auto parsed = parse(packet.contextJson);
        if (packet.screenKind == static_cast<std::uint8_t>(net::ScreenKind::CloseAll) &&
            parsed.is_object() && parsed.value("returnedFromSettlement", Json(false)) == true && lastSettlementId > 0 &&
            matchIdOf(parsed) == lastSettlementId &&
            (state.hud.phase != net::HudPhase::MatchEnd || matchIdOf(state.hud.objective) != lastSettlementId)) {
            // Only an explicitly marked close from the already completed transition may be dropped.
            return;
        }
        state.screen = static_cast<net::ScreenKind>(packet.screenKind);
        state.context = parsed.is_object() ? std::move(parsed) : Json::object();
        state.screenRevision = ++screenRevision;
    }

    static std::string_view roomId(Json const& value) {
        auto const id = value.find("roomId");
        if (id == value.end()) return {};
        auto const* label = id->get_ptr<std::string const*>();
        return label ? std::string_view(*label) : std::string_view{};
    }

    void publishSettlement() {
        if (!pendingSettlement.payload || state.hud.phase != net::HudPhase::MatchEnd ||
            !matchesSettlement(state.hud, *pendingSettlement.payload)) return;
        lastSettlementId = matchIdOf(*pendingSettlement.payload);
        lastSettlementRoom = stringField(*pendingSettlement.payload, "roomCode");
        state.settlement = std::exchange(pendingSettlement, {});
        ll::mod::NativeMod::current()->getLogger().info("[ClientNet] PlayerCenter settlement accepted matchId={}",
                                                       lastSettlementId);
    }

    void receivePlayerCenter(Json parsed) {
        if (!parsed.is_object()) return;
        auto const kind = stringField(parsed, "kind");
        auto const ok = parsed.find("ok");
        auto const id = parsed.find("requestId");
        if (ok == parsed.end() || !ok->is_boolean() || id == parsed.end()) return;
        if (kind == "settlement") {
            auto const report = parsed.find("report");
            auto const ending = parsed.find("endingSeconds");
            // Both packets share the authenticated server and ordered transport. A push alone cannot open UI.
            if (!id->is_null() || !ok->get<bool>() || report == parsed.end() || !report->is_object() ||
                ending == parsed.end() || !ending->is_number_integer() ||
                matchIdOf(*report) <= 0 || (matchIdOf(parsed) == lastSettlementId &&
                    stringField(parsed, "roomCode") == lastSettlementRoom) ||
                !hasMatchHud(state.hud.phase) || !matchesSettlement(state.hud, parsed)) return;
            auto const self = report->find("self");
            if (self == report->end() || !self->is_object() || self->value("self", Json(false)) != true) return;
            auto const duration = ending->get<double>();
            if (duration < 0 || duration > 3600) return;
            auto const now = ClientClock::now();
            pendingSettlement = {std::make_shared<Json const>(std::move(parsed)), now, {},
                                 now + std::chrono::seconds(static_cast<int>(duration))};
            publishSettlement();
            return;
        }
        auto const it = state.playerCenter.find(kind);
        if (it == state.playerCenter.end() || it->second.payload || !id->is_string() ||
            id->get_ref<std::string const&>() != it->second.requestId || ClientClock::now() >= it->second.deadline)
            return;
        if (kind == "report" && ok->get<bool>()) {
            auto const report = parsed.find("report");
            if (report == parsed.end() || !report->is_object() || matchIdOf(*report) != it->second.reportMatchId)
                return;
        }
        ll::mod::NativeMod::current()->getLogger().info("[ClientNet] PlayerCenter response kind={} ok={}", kind,
                                                       ok->get<bool>());
        it->second.payload = std::make_shared<Json const>(std::move(parsed));
    }

    void receiveCoverState(net::RoomSyncKind kind, std::string const& raw) {
        auto const limit = kind == net::RoomSyncKind::MapPresentation ? net::kMapAnswerBytes : net::kLocalChunkPacketBytes;
        if (raw.empty() || raw.size() > limit) return;
        auto const now = ClientClock::now();
        auto const payload = parse(raw);
        if (!payload.is_object()) return;
        auto const id = net::mapStringField(payload, "requestId");
        if (!net::isCoverRequestId(id)) return;
        if (kind == net::RoomSyncKind::LocalCoverChunk) {
            if (!localCover || !localCover->sent || localCover->answer || now >= localCover->deadline ||
                id != localCover->requestId || net::mapStringField(payload, "sha256") != localCover->hash ||
                !hasCoverGrant(localCover->hash, now)) return;
            auto const offset = localSizeField(payload, "offset"), total = localSizeField(payload, "total");
            auto const result = payload.size() == 5 && offset && total ? localCover->assembler.append(*offset, *total,
                net::mapStringField(payload, "data")) : net::LocalChunkResult::Invalid;
            if (result == net::LocalChunkResult::Invalid) localCover->answer.emplace();
            if (result == net::LocalChunkResult::Complete) localCover->answer = localCover->assembler.take();
            return;
        }
        auto const scope = net::parseMapPresentationScope(net::mapStringField(payload, "scope"));
        auto const items = payload.find("items");
        if (!scope || payload.size() != 3 || items == payload.end() || !items->is_array() ||
            items->size() > net::kMapQueryItems) return;
        auto const index = static_cast<std::size_t>(*scope);
        auto& query = mapQueries[index];
        if (!query || query->requestId != id || now >= query->deadline) return;
        std::map<std::string, Json, std::less<>> accepted;
        for (auto const& row : *items) {
            auto const rowId = net::mapStringField(row, "id");
            auto const projection = row.find("presentation");
            if (!row.is_object() || !query->ids.contains(rowId) || accepted.contains(rowId) ||
                projection == row.end() || !projection->is_object()) return;
            auto presentation = net::boundedMapPresentation(*projection);
            auto& cover = presentation.at("cover");
            if (!serverAllowsHttpMapCovers && net::mapStringField(cover, "source") == "remote" &&
                net::mapStringField(cover, "url").starts_with("http://")) {
                // Keep the presentation CAS revision, but never publish an unapproved HTTP ref.
                cover = net::boundedMapPresentation(Json::object()).at("cover");
            }
            accepted.emplace(rowId, std::move(presentation));
        }
        auto& interests = mapInterests[index];
        for (auto const& [key, revision] : query->ids) {
            auto const at = interests.find(key);
            if (at == interests.end() || at->second.revision != revision || now - at->second.visibleAt >= kMapInterestLifetime)
                continue;
            auto const result = accepted.find(key);
            if (result == accepted.end()) {
                at->second.presentation.reset();
                at->second.refreshAt = now + 2s;
            } else if (!revision || result->second.value("revision", std::uint64_t{0}) == *revision) {
                at->second.presentation = std::move(result->second);
                at->second.refreshAt = now + kMapRefresh;
            } else {
                // Never roll a row back or let a stale row authorize a new source.
                at->second.presentation.reset();
                at->second.refreshAt = now + 1s;
            }
        }
        query.reset();
    }

    std::optional<net::RoomActionPacket> makeMapQuery(ClientClock::time_point now) {
        if (!mapEnabled()) return std::nullopt;
        for (auto& scope : mapInterests) {
            std::erase_if(scope, [&](auto const& entry) { return now - entry.second.visibleAt > 45s; });
        }
        for (auto& query : mapQueries) if (query && now >= query->deadline) query.reset();
        if (now < nextMapQuery) return std::nullopt;
        for (std::size_t i = 0; i < mapQueries.size(); ++i) {
            auto const index = (nextMapScope + i) % mapQueries.size();
            if (mapQueries[index]) continue;
            MapQuery next{coverRequestId(), now + kMapResponseTimeout, {}};
            auto ids = Json::array();
            for (auto const& [id, interest] : mapInterests[index]) {
                if (now - interest.visibleAt >= kMapInterestLifetime || now < interest.refreshAt) continue;
                next.ids.emplace(id, interest.revision);
                ids.push_back(id);
                if (ids.size() == net::kMapQueryItems) break;
            }
            if (ids.empty()) continue;
            auto const scope = static_cast<net::MapPresentationScope>(index);
            net::RoomActionPacket packet;
            packet.action = static_cast<std::uint8_t>(net::RoomActionType::QueryMapPresentation);
            packet.payloadJson = Json{{"scope", net::mapPresentationScopeName(scope)}, {"requestId", next.requestId},
                                      {"ids", std::move(ids)}}.dump(-1, ' ', false, Json::error_handler_t::replace);
            if (packet.payloadJson.size() > net::kMapQueryBytes) continue;
            mapQueries[index] = std::move(next);
            nextMapScope = (index + 1) % mapQueries.size();
            nextMapQuery = now + 450ms;
            return packet;
        }
        return std::nullopt;
    }

    void publishCombat(CombatEvent e) {
        if (!state.accepted || state.hud.phase != net::HudPhase::InGame || state.hud.spectator) return;
        auto& events = state.combat;
        e.received = ClientClock::now();
        e.serial = ++combatSerial;
        if (!e.assist) state.hit = {e.headshot, e.kill, e.received};
        if (e.kill) {
            e.chain = 1;
            for (auto it = events.rbegin(); it != events.rend(); ++it) {
                if (e.received - it->received > 3s) break;
                if (it->kill) { e.chain = std::min(9999, it->chain + 1); break; }
            }
        }
        // Coalesce a burst only within the same target life. Never add an assist's historical damage twice.
        if (e.target) {
            for (auto it = events.begin(); it != events.end(); ++it) {
                if (it->kill || it->assist || it->target != e.target || it->life != e.life) continue;
                if (e.received - it->received <= 2s) e.damage += it->damage;
                events.erase(it);
                break;
            }
        }
        if (events.size() >= 48) events.pop_front();
        events.push_back(e);
    }

    void receive(net::RoomStateSyncPacket const& packet, bool coverPeer) {
        if (!net::isValidRoomSync(packet.syncKind)) return;
        auto parsed = parse(packet.payloadJson);
        if (!validContainer(parsed)) return;
        auto const kind = static_cast<net::RoomSyncKind>(packet.syncKind);
        if (coverPeer && (kind == net::RoomSyncKind::RoomList || kind == net::RoomSyncKind::WaitingSnapshot ||
                          kind == net::RoomSyncKind::HostConfigSnapshot || kind == net::RoomSyncKind::LobbySummary ||
                          kind == net::RoomSyncKind::AdminSnapshot)) updateServerHttpPolicy(parsed);
        switch (kind) {
        case net::RoomSyncKind::CombatFeedback: {
            if (!(state.serverCapabilities & net::CapabilityFlags::kCombatFeedback) || !parsed.is_object() ||
                matchIdOf(parsed) <= 0 || matchIdOf(parsed) != matchIdOf(state.hud.objective)) return;
            try {
                CombatEvent e;
                e.target = parsed.at("target").get<uint64_t>();
                e.life = parsed.at("life").get<uint64_t>();
                e.damage = parsed.value("damage", 0.f);
                e.distance = parsed.value("distance", 0.f);
                e.kill = parsed.value("kill", false);
                e.assist = parsed.value("assist", false);
                e.headshot = parsed.value("head", false);
                e.score = parsed.value("score", 0);
                e.ammo = parsed.value("ammo", 0);
                e.stopped = parsed.value("stopped", 0);
                e.first = parsed.value("first", false);
                e.revenge = parsed.value("revenge", false);
                if (!e.target || !std::isfinite(e.damage) || e.damage < 0 || e.damage > 1e7f ||
                    !std::isfinite(e.distance) || e.distance < 0 || e.distance > 1e8f ||
                    (e.assist && e.kill) || (!e.assist && !e.kill && e.damage == 0)) return;
                publishCombat(e);
            } catch (Json::exception const&) { return; }
            break;
        }
        case net::RoomSyncKind::RoomList:
            state.rooms = std::move(parsed);
            break;
        case net::RoomSyncKind::WaitingSnapshot:
            if (parsed.is_object()) {
                auto const room = roomId(parsed);
                updateMapRoom(room);
                if (room != roomId(state.host)) state.host = {};
                if (!room.empty()) {
                    state.playerCenter.clear();
                    if (state.settlement.payload && room != roomId(*state.settlement.payload)) state.settlement = {};
                    if (pendingSettlement.payload && room != roomId(*pendingSettlement.payload)) pendingSettlement = {};
                }
                state.waiting = std::move(parsed);
            }
            break;
        case net::RoomSyncKind::HostConfigSnapshot:
            if (parsed.is_object()) {
                state.host = std::move(parsed);
                state.hostRevision = ++hostRevision;
            }
            break;
        case net::RoomSyncKind::ActionFeedback:
            if (parsed.is_object()) {
                state.roomFeedback = std::move(parsed);
                state.roomFeedbackSeq = ++feedbackSeq;
                state.roomFeedbackReceived = ClientClock::now();
            }
            break;
        case net::RoomSyncKind::LobbySummary:
            if (parsed.is_object()) {
                auto const progress = parsed.find("buildProgress");
                auto const room = progress != parsed.end() ? roomId(*progress) : std::string_view{};
                if (!room.empty() || mapRoomIsBuild) updateMapRoom(room, !room.empty());
            }
            state.lobby = std::move(parsed);
            state.host = {};
            state.waiting = {};
            break;
        case net::RoomSyncKind::AdminSnapshot:
            if (parsed.is_object()) state.admin = std::move(parsed);
            break;
        case net::RoomSyncKind::PlayerCenter:
            receivePlayerCenter(std::move(parsed));
            break;
        case net::RoomSyncKind::MapPresentation:
        case net::RoomSyncKind::LocalCoverChunk: break; // Routed separately by the authenticated handler.
        }
    }

    void receive(net::GunsmithSyncPacket const& packet) {
        if (auto data = parse(packet.catalogAndLoadoutsJson); data.is_object()) {
            state.gunsmith = std::move(data);
            state.gunsmithRevision = ++gunsmithRevision;
        }
    }

    void receive(net::EconomySyncPacket const& packet) {
        auto parsed = parse(packet.payloadJson);
        if (!validContainer(parsed)) return;
        switch (static_cast<net::EconomySyncKind>(packet.syncKind)) {
        case net::EconomySyncKind::ShopCatalog:
            if (parsed.is_object()) {
                auto it = parsed.find("catalogHash");
                if (it != parsed.end() && it->is_string()) state.shopCatalogHash = it->get<std::string>();
            }
            state.shop = std::move(parsed);
            break;
        case net::EconomySyncKind::WalletAndInventory:
            state.inventory = std::move(parsed);
            break;
        case net::EconomySyncKind::PurchaseResult:
            if (parsed.is_object()) {
                state.purchaseResult = std::move(parsed);
                state.purchaseResultSeq = ++feedbackSeq;
                state.purchaseResultReceived = ClientClock::now();
            }
            break;
        }
    }

    void receive(net::HudMatchStatePacket const& packet) {
        if (packet.phase > static_cast<std::uint8_t>(net::HudPhase::Spectating) ||
            packet.mode > static_cast<std::uint8_t>(net::HudMode::FreeForAll))
            return;
        auto const phase = static_cast<net::HudPhase>(packet.phase);
        if (!hasMatchHud(phase) || (!state.hud.roomCode.empty() && state.hud.roomCode != packet.roomCode)) {
            state.feed.clear();
            state.feedShiftAt = {};
            state.hit = {};
            if (state.scoreboard.roomCode != packet.roomCode || packet.roomCode.empty()) state.scoreboard = {};
        }
        auto data = parse(packet.objectiveJson);
        if (!hasMatchHud(phase) || packet.roomCode != state.hud.roomCode ||
            matchIdOf(data) != matchIdOf(state.hud.objective) || phase == net::HudPhase::Countdown) {
            state.combat.clear();
            state.hit = {};
        }
        auto const previousPhase = state.hud.phase;
        auto const previousRoomCode = state.hud.roomCode;
        state.hud = {phase,
                     static_cast<net::HudMode>(packet.mode),
                     packet.roomCode,
                     packet.redScore,
                     packet.blueScore,
                     packet.targetScore,
                     packet.timeRemainingSec,
                     packet.isSpectator,
                     data.is_object() ? std::move(data) : Json::object(),
                     ClientClock::now()};
        if (pendingSettlement.payload && !matchesSettlement(state.hud, *pendingSettlement.payload))
            pendingSettlement = {};
        publishSettlement();
        if (phase != net::HudPhase::None && !packet.roomCode.empty() &&
            (packet.roomCode != previousRoomCode || hasMatchHud(phase))) state.playerCenter.clear();
        if (state.settlement.payload) {
            if (phase == net::HudPhase::None && previousPhase == net::HudPhase::MatchEnd &&
                state.hud.objective.value("returnedFromSettlement", Json(false)) == true &&
                matchesSettlement(state.hud, *state.settlement.payload)) {
                state.settlement.returnedToLobby = state.hud.received;
            } else if (phase != net::HudPhase::MatchEnd || !matchesSettlement(state.hud, *state.settlement.payload)) {
                if (phase != net::HudPhase::None || state.settlement.returnedToLobby == ClientClock::time_point{})
                    state.settlement = {};
            }
        }
        if (phase == net::HudPhase::None) {
            updateMapRoom({});
            state.hud.roomCode.clear();
            state.waiting = {};
            state.host = {};
        }
    }

    void receive(net::KillFeedEventPacket const& packet) {
        if (!hasMatchHud(state.hud.phase)) return;
        if (state.feed.size() == 5) {
            auto const now = ClientClock::now();
            state.feedShiftAt = std::min(now, state.feed.front().received + 4805ms);
            state.feed.pop_front();
        }
        state.feed.push_back({packet.killerName, packet.victimName, packet.weaponGunId, packet.weaponDisplayName,
                              packet.killerTeam, packet.victimTeam, packet.killerIsBot, packet.victimIsBot,
                              packet.isHeadshot, packet.isWallbang, ClientClock::now()});
    }

    void receive(net::ScoreboardSnapshotPacket const& packet) {
        if (packet.mode > static_cast<std::uint8_t>(net::HudMode::FreeForAll)) return;
        auto data = parse(packet.rowsJson);
        if (!data.is_array()) return;
        std::vector<net::ScoreboardRowDto> rows;
        for (auto const& row : data) {
            if (rows.size() >= 128) break;
            if (!row.is_object()) continue;
            try {
                rows.push_back(row.get<net::ScoreboardRowDto>());
            } catch (Json::exception const&) { /* Skip just the malformed row. */
            }
        }
        state.scoreboard = {packet.roomName, packet.roomCode, static_cast<net::HudMode>(packet.mode), packet.isRanked,
                            std::move(rows)};
    }

    void receive(net::HitMarkerEventPacket const& packet) {
        if (state.hud.phase != net::HudPhase::InGame || state.hud.spectator) return;
        if (!std::isfinite(packet.damage) || packet.damage < 0 || packet.damage > 1e7f) return;
        CombatEvent e;
        e.damage = packet.damage;
        e.headshot = packet.isHeadshot;
        e.kill = packet.isKill;
        publishCombat(e);
    }

    template <typename Packet, typename Action> bool send(Action action, Json payload) {
        if (!payload.is_object() || !Packet::canSendToServer()) return false;
        {
            std::lock_guard lock(mutex);
            if (!enabled || !state.joined || !state.accepted) return false;
            if (!payload.contains("txNonce")) payload["txNonce"] = nonceRoot + ":" + std::to_string(++nonceSeq);
        }
        Packet packet;
        packet.action = static_cast<std::uint8_t>(action);
        packet.payloadJson = payload.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (packet.payloadJson.size() > net::kMaxJsonPayloadBytes) return false;
        packet.sendToServer();
        return true;
    }
};

ClientNetSession::ClientNetSession() : m(std::make_unique<Impl>()) {}
ClientNetSession::~ClientNetSession() = default;

bool ClientNetSession::enable(std::string modVersion, bool taczPresent) {
    std::lock_guard lifetime(m->lifecycle);
    {
        std::lock_guard lock(m->mutex);
        if (m->enabled) return true;
        m->version = std::move(modVersion);
        m->tacz = taczPresent;
        std::random_device random;
        m->nonceRoot = std::to_string(monoMs(ClientClock::now())) + "-" + std::to_string(random()) + "-" +
                       std::to_string(random());
    }
    auto& registry = ll::network::PacketRegistrar::getInstance();
    std::array<bool, std::tuple_size_v<decltype(Impl::handlers)>> registered{};
    std::apply(
        [&](auto&... handler) {
            (m->bind(handler), ...);
            std::size_t i = 0;
            ((registered[i++] = handler.attach(registry)), ...);
        },
        m->handlers);
    if (!std::ranges::all_of(registered, [](bool ok) { return ok; })) {
        std::apply(
            [&](auto&... handler) {
                std::size_t i = 0;
                (
                    [&] {
                        if (registered[i++]) handler.detach(registry);
                    }(),
                    ...);
            },
            m->handlers);
        return false;
    }
    std::lock_guard lock(m->mutex);
    m->enabled = true;
    return true;
}

void ClientNetSession::disable() {
    std::lock_guard lifetime(m->lifecycle);
    {
        std::lock_guard lock(m->mutex);
        if (!std::exchange(m->enabled, false)) return;
        m->reset(false);
    }
    auto& registry = ll::network::PacketRegistrar::getInstance();
    std::apply([&](auto&... handler) { (handler.detach(registry), ...); }, m->handlers);
}

void ClientNetSession::join() {
    {
        std::lock_guard lifetime(m->lifecycle);
        std::lock_guard lock(m->mutex);
        if (!m->enabled) return;
        m->reset(true);
    }
    tick();
}

void ClientNetSession::exit() {
    std::lock_guard lifetime(m->lifecycle);
    std::lock_guard lock(m->mutex);
    m->reset(false);
}

bool ClientNetSession::active() const {
    std::lock_guard lock(m->mutex);
    return m->enabled && m->state.joined && m->state.accepted;
}

void ClientNetSession::syncCoverPolicy() const {
    std::lock_guard lock(m->mutex);
    bedrockops::covers::coverCache().setServerHttpAllowed(m->state.accepted && m->serverAllowsHttpMapCovers);
}

void ClientNetSession::tick() {
    std::lock_guard lifetime(m->lifecycle);
    auto const now = ClientClock::now();
    bool discovering = false;
    {
        std::lock_guard lock(m->mutex);
        if (!m->enabled || !m->state.joined || m->rejected) return;
        discovering = !m->state.accepted;
        if (discovering) {
            if (m->helloSent || now >= m->discoveryEnd || now < m->nextHello) return;
            m->nextHello = now + 250ms;
        }
    }
    // Poll LL locally. Send one reliable Hello only on a negotiated channel.
    if (discovering && !net::ClientHelloPacket::canSendToServer()) return;
    bool const canPing = net::RttPingPacket::canSendToServer();
    bool const canCover = net::RoomActionPacket::canSendToServer();
    auto& cache = bedrockops::covers::coverCache();
    std::string checkingHash;
    {
        std::lock_guard lock(m->mutex);
        if (m->localCover) checkingHash = m->localCover->hash;
    }
    auto const visibleCover = !checkingHash.empty() && cache.isLocalVisible(checkingHash);
    std::optional<net::ClientHelloPacket> hello;
    std::optional<net::RttPingPacket> ping;
    std::optional<net::RoomActionPacket> mapQuery;
    std::optional<net::RoomActionPacket> coverAction;
    {
        std::lock_guard lock(m->mutex);
        if (!m->enabled || !m->state.joined) return;
        auto& local = m->localCover;
        if (local && checkingHash == local->hash) {
            bool const stillAllowed = visibleCover && m->hasCoverGrant(local->hash, now) && now < local->deadline;
            if ((local->answer || !stillAllowed) && (local->sent || !stillAllowed)) {
                if (!stillAllowed) local->answer.emplace();
                if (canCover && local->sent && local->answer && local->answer->empty()) {
                    coverAction.emplace();
                    coverAction->action = static_cast<std::uint8_t>(net::RoomActionType::RequestLocalCover);
                    coverAction->payloadJson = Json{{"requestId", local->requestId}, {"sha256", local->hash},
                                                    {"cancel", true}}.dump();
                }
                // Serialize the final handoff with policy/room updates so a completed
                // buffer cannot cross an invalidation between unlock and publication.
                if (local->answer && !local->answer->empty()) cache.submitLocal(local->hash, std::move(*local->answer));
                else cache.failLocal(local->hash);
                local.reset();
            } else if (canCover && !local->sent) {
                coverAction.emplace();
                coverAction->action = static_cast<std::uint8_t>(net::RoomActionType::RequestLocalCover);
                coverAction->payloadJson = Json{{"requestId", local->requestId}, {"sha256", local->hash}}.dump();
                local->sent = true;
            }
        }
        if (canCover && !coverAction) mapQuery = m->makeMapQuery(now);
        if (m->pendingSettlement.payload && now - m->pendingSettlement.received > 10s) m->pendingSettlement = {};
        for (auto& [kind, answer] : m->state.playerCenter) {
            if (!answer.payload && now >= answer.deadline) {
                answer.payload = std::make_shared<Json const>(Json{{"kind", kind}, {"requestId", answer.requestId},
                    {"ok", false}, {"error", "timeout"}});
                m->published.reset();
            }
        }
        while (!m->state.feed.empty() && now - m->state.feed.front().received >= 5s) {
            m->state.feed.pop_front();
            m->published.reset();
        }
        // Five kills spaced three seconds apart can still be part of the visible chain.
        while (!m->state.combat.empty() && now - m->state.combat.front().received > 15s) {
            m->state.combat.pop_front();
            m->published.reset();
        }
        if (m->state.hit.received != ClientClock::time_point{} && now - m->state.hit.received >= 150ms) {
            m->state.hit = {};
            m->published.reset();
        }
        if (m->state.pingMs >= 0 && now - m->lastPongAt > 4s) {
            m->state.pingMs = -1;
            m->state.jitterMs = 0;
            m->state.tps100 = m->state.mspt100 = -1;
            m->published.reset();
        }

        if (!m->state.accepted && !m->rejected) {
            m->helloSent = true;
            hello.emplace();
            hello->clientModVersion = m->version;
            hello->protocolVersion = net::kProtocolVersion;
            hello->capabilityFlags =
                net::CapabilityFlags::kUiNative | net::CapabilityFlags::kFpsHud | net::CapabilityFlags::kRttProbe |
                net::CapabilityFlags::kMapPresentation | net::CapabilityFlags::kCombatFeedback |
                net::CapabilityFlags::kTickStats | net::CapabilityFlags::kThrowVersion;
            hello->throwVersion = compatibleThrowVersion();
            if (m->tacz) hello->capabilityFlags |= net::CapabilityFlags::kTaczSdk;
        } else if (canPing && m->state.accepted && (m->state.serverCapabilities & net::CapabilityFlags::kRttProbe) &&
                   now >= m->nextPing) {
            ping.emplace();
            if (++m->seq == 0) ++m->seq;
            ping->seq = m->seq;
            ping->clientSendMonoMs = monoMs(now);
            m->probes[m->seq % m->probes.size()] = {m->seq, ping->clientSendMonoMs};
            m->nextPing = now + 1s;
        }
    }
    if (hello) hello->sendToServer();
    if (ping) ping->sendToServer();
    if (mapQuery) mapQuery->sendToServer();
    if (coverAction) coverAction->sendToServer();
}

std::shared_ptr<ClientSnapshot const> ClientNetSession::snapshot() const {
    std::lock_guard lock(m->mutex);
    if (!m->published) m->published = std::make_shared<ClientSnapshot const>(m->state);
    return m->published;
}

bool ClientNetSession::sendRoomAction(net::RoomActionType action, Json payload) {
    if (action == net::RoomActionType::QueryPlayerCenter || action == net::RoomActionType::QueryMapPresentation ||
        action == net::RoomActionType::RequestLocalCover) return false; // must bind the reply first
    return m->send<net::RoomActionPacket>(action, std::move(payload));
}

std::optional<Json> ClientNetSession::mapPresentation(net::MapPresentationScope scope, std::string_view id,
                                                      std::optional<std::uint64_t> revision) {
    auto const index = static_cast<std::size_t>(scope);
    if (index >= m->mapInterests.size() || !net::isMapIdentity(id)) return std::nullopt;
    auto const now = ClientClock::now();
    std::lock_guard lock(m->mutex);
    if (!m->mapEnabled()) return std::nullopt;
    auto& interests = m->mapInterests[index];
    auto it = interests.find(id);
    if (it == interests.end()) {
        if (interests.size() >= kMapInterestLimit) {
            auto const oldest = std::ranges::min_element(interests, {}, [](auto const& pair) { return pair.second.visibleAt; });
            interests.erase(oldest);
        }
        it = interests.try_emplace(std::string(id)).first;
    }
    auto& interest = it->second;
    if (interest.revision != revision && revision.has_value()) {
        interest = {};
        interest.revision = revision;
    }
    interest.visibleAt = now;
    if (interest.presentation && now > interest.refreshAt + kMapResponseTimeout) interest.presentation.reset();
    return interest.presentation;
}

void ClientNetSession::invalidateMapPresentation() {
    std::lock_guard lock(m->mutex);
    m->invalidateMaps();
}

bool ClientNetSession::requestLocalCover(std::string_view sha256) {
    if (!net::isLocalCoverHash(sha256)) return false;
    std::lock_guard lock(m->mutex);
    auto const now = ClientClock::now();
    if (!m->mapEnabled() || m->localCover || !m->hasCoverGrant(sha256, now)) return false;
    m->localCover.emplace(LocalCoverRequest{std::string(sha256), m->coverRequestId(), now + kLocalRequestTimeout, {}, {}});
    return true;
}
bool ClientNetSession::sendGunsmithAction(net::GunsmithActionType action, Json payload) {
    return m->send<net::GunsmithActionPacket>(action, std::move(payload));
}
bool ClientNetSession::sendEconomyAction(net::EconomyActionType action, Json payload) {
    return m->send<net::EconomyActionPacket>(action, std::move(payload));
}
std::optional<std::string> ClientNetSession::requestPlayerCenter(std::string_view kind, Json filters) {
    if (!net::isPlayerCenterQuery(kind) || !filters.is_object() || !net::RoomActionPacket::canSendToServer())
        return std::nullopt;
    auto const matchId = kind == "report" ? matchIdOf(filters) : 0;
    if (kind == "report" && matchId == 0) return std::nullopt;
    net::RoomActionPacket packet;
    packet.action = static_cast<std::uint8_t>(net::RoomActionType::QueryPlayerCenter);
    std::string id;
    {
        std::lock_guard lock(m->mutex);
        if (!m->enabled || !m->state.joined || !m->state.accepted || !m->state.hud.roomCode.empty() ||
            !Impl::roomId(m->state.waiting).empty()) return std::nullopt;
        id = m->nonceRoot + ":" + std::to_string(m->connectionEpoch) + ":" + std::to_string(++m->nonceSeq);
        filters["kind"] = kind;
        filters["requestId"] = id;
        packet.payloadJson = filters.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (packet.payloadJson.size() > 4096) return std::nullopt;
        m->state.playerCenter.insert_or_assign(std::string(kind), PlayerCenterAnswer{
            id, ClientClock::now() + std::chrono::seconds(5), matchId, {}});
        m->published.reset();
    }
    packet.sendToServer();
    return id;
}

bool ClientNetSession::sendConfirmLeave(Json const& promptId) {
    if (!(promptId.is_string() || promptId.is_number_integer())) return false;
    return sendRoomAction(net::RoomActionType::ConfirmLeave, {{"promptId", promptId}});
}

} // namespace gamemod_tacz::client
