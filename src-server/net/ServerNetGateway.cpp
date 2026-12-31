#include "net/ServerNetGateway.h"
#include "net/ServerTickStats.h"
#include "ThrowCompatibility.h"

#include "ll/api/io/Logger.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/network/packet/PacketRegistrar.h"
#include "ll/api/service/Bedrock.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/NetworkPeer.h"
#include "mc/network/NetworkSystem.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/network/connection/DisconnectFailReason.h"
#include "mc/server/ServerInstance.h"
#include "mc/server/ServerPerformanceData.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <future>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace gamemod_tacz::net {

namespace {

constexpr std::uint64_t kHandshakeTimeoutTicks = 200; // 10 seconds at 20 TPS
constexpr std::uint64_t kPeerRttRefreshTicks   = 20;  // 1 second at 20 TPS

std::int64_t steadyNowMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()
    )
        .count();
}

std::int32_t sampleOfficialMspt100() {
    auto server = ll::service::getServerInstance();
    if (!server || !server->mServerPerformanceData) return kTickStatsUnavailable;
    auto const& perf = *server->mServerPerformanceData;
    auto const& game = *perf.mServerGameTickTime;
    return gameSampleMspt100(game.mAverageOverLastSecond, game.mNumberOfSamplesInLastSecond);
}

ServerPlayer* resolveServerPlayer(NetworkIdentifier const& netId, SubClientId subId) {
    auto handler = ll::service::getServerNetworkHandler();
    if (!handler) {
        return nullptr;
    }
    return handler->_getServerPlayer(netId, subId);
}

std::uint32_t queryPeerRttMs(NetworkIdentifier const& netId) {
    auto netSys = ll::service::getNetworkSystem();
    if (!netSys) {
        return 0;
    }
    auto* peer = netSys->getPeerForUser(netId);
    if (!peer) {
        return 0;
    }
    auto const status = peer->getNetworkStatus();
    auto const avgMs  = status.mAveragePing->count();
    auto const curMs  = status.mCurrentPing->count();
    auto const chosen = avgMs > 0 ? avgMs : curMs;
    return chosen > 0 ? static_cast<std::uint32_t>(std::min<long long>(chosen, 9999)) : 0u;
}

nlohmann::json parsePayloadOrEmpty(std::string const& raw) {
    if (raw.empty()) {
        return nlohmann::json::object();
    }
    auto parsed = nlohmann::json::parse(raw, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return nlohmann::json::object();
    }
    return parsed;
}

using Json = nlohmann::json;
using CoverBytes = std::vector<std::uint8_t>;

constexpr int kCoverQueryBurst = 4;
constexpr std::size_t kCoverQueueLimit = 64;
constexpr std::size_t kCoverStreams = 4;
constexpr std::size_t kCoverGrants = 128;
constexpr std::int64_t kGrantLifetimeMs = 30'000;
constexpr std::int64_t kStreamLifetimeMs = 23'000;
constexpr std::size_t kChunksPerStreamTick = 4;

struct PresentationGrant {
    MapPresentationScope scope;
    std::string id;
    std::string hash;
    std::uint64_t revision;
    std::int64_t expires;
};

struct CoverAction {
    std::string uuid;
    std::uint64_t generation;
    RoomActionType type;
    std::string payload;
};

struct CoverStream {
    std::string uuid;
    std::uint64_t generation;
    std::string requestId;
    std::string hash;
    std::int64_t expires;
    std::future<std::optional<CoverBytes>> read;
    CoverBytes bytes;
    std::size_t offset = 0;
    bool abandoned = false;
    std::int64_t nextChunkMs = 0;
};

struct ClientSessionState {
    std::uint64_t joinedAtTick      = 0;
    bool          handshakeAccepted = false;
    bool          isBot             = false;
    int           smoothedPingMs    = 0;
    std::string   clientVersion;
    std::int64_t  centerRefillMs = 0;
    int           centerTokens = 8;
    std::optional<NetworkIdentifier> acceptedConnection;
    SubClientId acceptedSubId = SubClientId::PrimaryClient;
    bool mapCapability = false, combatCapability = false, tickStatsCapability = false;
    std::uint64_t coverGeneration = 0;
    std::string mapRoomId;
    bool mapRoomIsBuild = false;
    std::int64_t nextCoverReadMs = 0;
    std::int64_t coverRefillMs = 0;
    int coverTokens = kCoverQueryBurst;
    std::vector<PresentationGrant> coverGrants;
};

void invalidateCovers(ClientSessionState& session, std::uint64_t generation) {
    session.coverGeneration = generation;
    session.coverGrants.clear();
}

bool allowCoverQuery(ClientSessionState& session, std::int64_t now) {
    auto const refill = std::clamp((now - session.coverRefillMs) / 350, std::int64_t{0},
                                   static_cast<std::int64_t>(kCoverQueryBurst));
    if (refill > 0) {
        session.coverTokens = std::min(kCoverQueryBurst, session.coverTokens + static_cast<int>(refill));
        session.coverRefillMs = now;
    }
    if (session.coverTokens == 0) return false;
    --session.coverTokens;
    return true;
}

std::uint64_t presentationRevision(Json const& presentation) {
    auto const it = presentation.find("revision");
    return it != presentation.end() && it->is_number_unsigned() ? it->get<std::uint64_t>() : 0;
}

bool isPlayerCenterPeer(ClientSessionState const& session, NetworkIdentifier const& identifier, SubClientId subId) {
    return session.handshakeAccepted && !session.isBot && session.acceptedConnection &&
           *session.acceptedConnection == identifier && session.acceptedSubId == subId;
}

bool allowPlayerCenterQuery(ClientSessionState& session) {
    constexpr std::int64_t refillPeriodMs = 200;
    auto const now = steadyNowMs();
    auto const refill = std::clamp((now - session.centerRefillMs) / refillPeriodMs, std::int64_t{0}, std::int64_t{8});
    if (refill > 0) {
        session.centerTokens = std::min(8, session.centerTokens + static_cast<int>(refill));
        session.centerRefillMs = now;
    }
    if (session.centerTokens == 0) return false;
    --session.centerTokens;
    return true;
}

bool validPlayerCenterQuery(nlohmann::json const& payload) {
    auto const kind = payload.find("kind");
    auto const id = payload.find("requestId");
    if (kind == payload.end() || id == payload.end()) return false;
    auto const* key = kind->get_ptr<std::string const*>();
    if (!key || !isPlayerCenterQuery(*key)) return false;
    if (auto const* label = id->get_ptr<std::string const*>()) return !label->empty() && label->size() <= 128;
    return id->is_number_integer();
}

} // namespace

struct ServerNetGateway::Impl {
    mutable std::mutex                             mutex;
    bool                                           enabled                = false;
    bool                                           requireCompanionClient = true;
    ServerGatewayCallbacks                         callbacks;
    std::unordered_map<std::string, ClientSessionState> sessions;
    std::uint64_t nextCoverGeneration = 0;
    std::deque<CoverAction> coverActions; // network callbacks enqueue; main tick resolves Player and ACL
    std::vector<CoverStream> coverStreams; // main-thread only; worker owns a copied hash/reader only
    ServerTickStats tickStats;
    TickWindow tickWindow;

    template <class PacketT, class Fn>
    class LambdaHandler final : public ll::network::IPacketHandler {
    public:
        explicit LambdaHandler(Fn fn) : mFn(std::move(fn)) {}
        void handle(
            NetworkIdentifier const&   netId,
            NetEventCallback&,
            ll::network::PacketSide,
            ll::network::Packet const& packet
        ) const override {
            mFn(netId, static_cast<PacketT const&>(packet));
        }

    private:
        Fn mFn;
    };

    std::unique_ptr<ll::network::IPacketHandler> helloHandler;
    std::unique_ptr<ll::network::IPacketHandler> rttPingHandler;
    std::unique_ptr<ll::network::IPacketHandler> roomActionHandler;
    std::unique_ptr<ll::network::IPacketHandler> gunsmithActionHandler;
    std::unique_ptr<ll::network::IPacketHandler> economyActionHandler;

    void handleClientHello(NetworkIdentifier const& netId, ClientHelloPacket const& pkt) {
        auto* player = resolveServerPlayer(netId, pkt.mSenderSubId);
        if (!player) {
            return;
        }
        auto const uuid = player->getUuid().asString();

        ServerWelcomePacket welcome;
        welcome.serverProtocolVersion = kProtocolVersion;
        welcome.serverCapabilities    = CapabilityFlags::kAll;
        welcome.telemetryIntervalMs   = 1000;
        welcome.hudActive             = true;

        bool const versionOk = pkt.protocolVersion >= kMinProtocolVersion && pkt.protocolVersion == kProtocolVersion;
        bool const capsOk    = (pkt.capabilityFlags & CapabilityFlags::kUiNative) != 0;

        if (!versionOk) {
            welcome.accepted     = false;
            welcome.rejectReason = "基岩行动 (Bedrock Ops) 配套客户端协议版本不兼容，请更新至最新版客户端模组。";
            if (welcome.canSendTo(*player)) {
                welcome.sendTo(*player);
            }
            ServerNetGateway::getInstance().disconnectWithReason(*player, welcome.rejectReason);
            return;
        }
        auto const throwVersion = compatibleThrowVersion();
        if (throwVersion.empty() || pkt.throwVersion != throwVersion || !(pkt.capabilityFlags & CapabilityFlags::kThrowVersion)) {
            welcome.accepted = false;
            welcome.rejectReason = throwVersion.empty()
                ? "服务器未加载兼容的 BedrockThrow 正式版，请联系服主检查前置。"
                : "请更新基岩行动客户端，并安装与服务器相同的 BedrockThrow v" + throwVersion + "。";
            if (welcome.canSendTo(*player)) welcome.sendTo(*player);
            ServerNetGateway::getInstance().disconnectWithReason(*player, welcome.rejectReason);
            return;
        }
        if (!capsOk) {
            welcome.accepted     = false;
            welcome.rejectReason = "基岩行动 (Bedrock Ops) 配套客户端缺少必需原生 UI 能力，请检查客户端模组完整性。";
            if (welcome.canSendTo(*player)) {
                welcome.sendTo(*player);
            }
            ServerNetGateway::getInstance().disconnectWithReason(*player, welcome.rejectReason);
            return;
        }

        std::string armoryHash;
        std::string shopHash;
        std::function<void(Player&)> acceptedCb;
        {
            std::lock_guard lock(mutex);
            if (callbacks.onGetCatalogHashes) {
                callbacks.onGetCatalogHashes(armoryHash, shopHash);
            }
            acceptedCb             = callbacks.onClientAccepted;
            auto& st               = sessions[uuid];
            bool const sameConnection = st.handshakeAccepted && st.acceptedConnection &&
                                        *st.acceptedConnection == netId && st.acceptedSubId == pkt.mSenderSubId;
            if (!sameConnection) invalidateCovers(st, ++nextCoverGeneration);
            st.combatCapability = (pkt.capabilityFlags & CapabilityFlags::kCombatFeedback) != 0;
            st.mapCapability = (pkt.capabilityFlags & CapabilityFlags::kMapPresentation) != 0;
            st.tickStatsCapability = (pkt.capabilityFlags & CapabilityFlags::kTickStats) != 0;
            st.handshakeAccepted   = true;
            st.clientVersion       = pkt.clientModVersion;
            st.acceptedConnection  = netId;
            st.acceptedSubId        = pkt.mSenderSubId;
            st.smoothedPingMs      = static_cast<int>(queryPeerRttMs(netId));
        }

        welcome.accepted          = true;
        welcome.armoryCatalogHash = std::move(armoryHash);
        welcome.shopCatalogHash   = std::move(shopHash);
        if (welcome.canSendTo(*player)) {
            welcome.sendTo(*player);
        }
        if (acceptedCb) {
            acceptedCb(*player);
        }
    }

    void handleRttPing(NetworkIdentifier const& netId, RttPingPacket const& pkt) {
        auto* player = resolveServerPlayer(netId, pkt.mSenderSubId);
        if (!player) {
            return;
        }
        auto const peerRtt = queryPeerRttMs(netId);
        auto const uuid    = player->getUuid().asString();
        ServerTickStats selectedTickStats;
        {
            std::lock_guard lock(mutex);
            if (auto it = sessions.find(uuid); it != sessions.end()) {
                if (peerRtt > 0) {
                    it->second.smoothedPingMs = static_cast<int>(peerRtt);
                }
                bool const declared = it->second.handshakeAccepted && it->second.tickStatsCapability;
                selectedTickStats = tickStatsForCapability(declared, tickStats);
            }
        }
        RttPongPacket pong;
        pong.seq              = pkt.seq;
        pong.clientSendMonoMs = pkt.clientSendMonoMs;
        pong.serverRecvMonoMs = steadyNowMs();
        pong.peerRttMs        = peerRtt;
        pong.tps100           = selectedTickStats.tps100;
        pong.mspt100          = selectedTickStats.mspt100;
        if (pong.canSendTo(*player)) {
            pong.sendTo(*player);
        }
    }

    void handleRoomAction(NetworkIdentifier const& netId, RoomActionPacket const& pkt) {
        if (!isValidRoomAction(pkt.action)) return;
        auto* player = resolveServerPlayer(netId, pkt.mSenderSubId);
        if (!player) {
            return;
        }
        auto const action = static_cast<RoomActionType>(pkt.action);
        if (action == RoomActionType::QueryMapPresentation || action == RoomActionType::RequestLocalCover) {
            auto const limit = action == RoomActionType::QueryMapPresentation ? kMapQueryBytes : kLocalRequestBytes;
            if (pkt.payloadJson.empty() || pkt.payloadJson.size() > limit) return;
            auto uuid = player->getUuid().asString();
            std::lock_guard lock(mutex);
            auto const it = sessions.find(uuid);
            if (!enabled || it == sessions.end() || !it->second.mapCapability ||
                !isPlayerCenterPeer(it->second, netId, pkt.mSenderSubId) || coverActions.size() >= kCoverQueueLimit ||
                !allowCoverQuery(it->second, steadyNowMs())) return;
            coverActions.push_back({std::move(uuid), it->second.coverGeneration, action, pkt.payloadJson});
            return;
        }
        std::function<void(Player&, RoomActionType, nlohmann::json const&)> cb;
        bool limited = false;
        {
            std::lock_guard lock(mutex);
            if (action == RoomActionType::QueryPlayerCenter) {
                if (pkt.payloadJson.size() > 4096) return;
                auto const it = sessions.find(player->getUuid().asString());
                if (!enabled || it == sessions.end() || !isPlayerCenterPeer(it->second, netId, pkt.mSenderSubId))
                    return;
                limited = !allowPlayerCenterQuery(it->second);
            }
            cb = callbacks.onRoomAction;
        }
        if (!cb) return;
        auto payload = parsePayloadOrEmpty(pkt.payloadJson);
        if (action == RoomActionType::QueryPlayerCenter) {
            if (!validPlayerCenterQuery(payload)) return;
            if (limited) {
                (void)ServerNetGateway::getInstance().sendPlayerCenter(*player, {
                    {"kind", payload["kind"]}, {"requestId", payload["requestId"]}, {"ok", false},
                    {"error", "rate_limited"}
                });
                return;
            }
        }
        cb(*player, action, payload);
    }

    bool isCoverPeerLocked(Player const& player, std::string const& uuid, std::uint64_t generation) const {
        auto const it = sessions.find(uuid);
        return enabled && it != sessions.end() && it->second.mapCapability && it->second.coverGeneration == generation &&
               isPlayerCenterPeer(it->second, player.getNetworkIdentifier(), player.getClientSubId());
    }

    bool grantsLocalCover(Player& player, std::string const& uuid, std::uint64_t generation, std::string_view hash,
                          std::int64_t now) {
        std::vector<PresentationGrant> grants;
        decltype(callbacks.onMapPresentation) project;
        {
            std::lock_guard lock(mutex);
            if (!isCoverPeerLocked(player, uuid, generation)) return false;
            project = callbacks.onMapPresentation;
            for (auto const& grant : sessions.at(uuid).coverGrants)
                if (grant.hash == hash && now < grant.expires) grants.push_back(grant);
        }
        if (!project) return false;
        return std::ranges::any_of(grants, [&](auto const& grant) {
            auto current = project(player, mapPresentationScopeName(grant.scope), grant.id);
            return current && localCoverHash(*current) == hash && presentationRevision(*current) == grant.revision;
        });
    }

    void sendPresentation(Player& player, CoverAction const& action, Json const& payload, std::int64_t now) {
        auto const scope = parseMapPresentationScope(mapStringField(payload, "scope"));
        auto const requestId = mapStringField(payload, "requestId");
        auto const ids = payload.find("ids");
        if (!scope || !isCoverRequestId(requestId) || ids == payload.end() || !ids->is_array() || ids->empty() ||
            ids->size() > kMapQueryItems || payload.size() != 3) return;
        std::vector<std::string> checkedIds;
        for (auto const& id : *ids) {
            auto const* text = id.get_ptr<std::string const*>();
            if (!text || !isMapIdentity(*text) || std::ranges::find(checkedIds, *text) != checkedIds.end()) return;
            checkedIds.push_back(*text);
        }
        decltype(callbacks.onMapPresentation) project;
        {
            std::lock_guard lock(mutex);
            if (!isCoverPeerLocked(player, action.uuid, action.generation)) return;
            project = callbacks.onMapPresentation;
        }
        if (!project) return;
        auto items = Json::array();
        std::vector<PresentationGrant> newGrants;
        for (auto const& id : checkedIds) {
            auto const current = project(player, mapPresentationScopeName(*scope), id);
            if (!current) continue;
            auto presentation = boundedMapPresentation(*current);
            if (*scope != MapPresentationScope::Admin) presentation.erase("coverDisabled");
            if (auto const hash = localCoverHash(presentation); !hash.empty())
                newGrants.push_back({*scope, id, std::string(hash), presentationRevision(presentation), now + kGrantLifetimeMs});
            items.push_back({{"id", id}, {"presentation", std::move(presentation)}});
        }
        RoomStateSyncPacket answer;
        answer.syncKind = static_cast<std::uint8_t>(RoomSyncKind::MapPresentation);
        answer.payloadJson = Json{{"scope", mapPresentationScopeName(*scope)}, {"requestId", requestId},
                                   {"items", std::move(items)}}.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (answer.payloadJson.size() > kMapAnswerBytes || !answer.canSendTo(player)) return;
        {
            std::lock_guard lock(mutex);
            if (!isCoverPeerLocked(player, action.uuid, action.generation)) return;
            auto& grants = sessions.at(action.uuid).coverGrants;
            std::erase_if(grants, [&](auto const& g) {
                return now >= g.expires || (g.scope == *scope && std::ranges::find(checkedIds, g.id) != checkedIds.end());
            });
            for (auto& grant : newGrants) {
                if (grants.size() >= kCoverGrants) grants.erase(grants.begin());
                grants.push_back(std::move(grant));
            }
        }
        answer.sendTo(player);
    }

    void failCover(Player const& player, std::string const& uuid, std::uint64_t generation, std::string_view requestId,
                   std::string_view hash) {
        {
            std::lock_guard lock(mutex);
            if (!isCoverPeerLocked(player, uuid, generation)) return;
        }
        RoomStateSyncPacket answer;
        answer.syncKind = static_cast<std::uint8_t>(RoomSyncKind::LocalCoverChunk);
        answer.payloadJson = Json{{"requestId", requestId}, {"sha256", hash}, {"ok", false}}.dump();
        if (answer.canSendTo(player)) answer.sendTo(player);
    }

    void startCover(Player& player, CoverAction const& action, Json const& payload, std::int64_t now) {
        auto const requestId = mapStringField(payload, "requestId");
        auto const hash = mapStringField(payload, "sha256");
        if (!isCoverRequestId(requestId) || !isLocalCoverHash(hash)) return;
        if (payload.size() == 3 && payload.value("cancel", Json(false)) == true) {
            for (auto& stream : coverStreams)
                if (stream.uuid == action.uuid && stream.generation == action.generation && stream.requestId == requestId &&
                    stream.hash == hash) stream.abandoned = true;
            return;
        }
        if (payload.size() != 2) return;
        if (coverStreams.size() >= kCoverStreams ||
            std::ranges::any_of(coverStreams, [&](auto const& s) { return s.uuid == action.uuid; }) ||
            !grantsLocalCover(player, action.uuid, action.generation, hash, now)) {
            failCover(player, action.uuid, action.generation, requestId, hash);
            return;
        }
        decltype(callbacks.onReadLocalCover) read;
        {
            std::lock_guard lock(mutex);
            if (!isCoverPeerLocked(player, action.uuid, action.generation)) return;
            auto& session = sessions.at(action.uuid);
            if (now >= session.nextCoverReadMs && callbacks.onReadLocalCover) {
                session.nextCoverReadMs = now + 600;
                read = callbacks.onReadLocalCover;
            }
        }
        if (!read) {
            failCover(player, action.uuid, action.generation, requestId, hash);
            return;
        }
        try {
            CoverStream stream{action.uuid, action.generation, std::string(requestId), std::string(hash),
                               now + kStreamLifetimeMs, {}, {}};
            stream.read = std::async(std::launch::async, [read = std::move(read), hash = stream.hash] {
                return read(hash);
            });
            coverStreams.push_back(std::move(stream));
        } catch (...) {
            // Do not silently fall back to doing disk work on the game tick.
            failCover(player, action.uuid, action.generation, requestId, hash);
        }
    }

    void tickCovers(Level& level) {
        auto const now = steadyNowMs();
        for (std::size_t i = 0; i < 8; ++i) {
            CoverAction action;
            {
                std::lock_guard lock(mutex);
                if (!enabled || coverActions.empty()) break;
                action = std::move(coverActions.front());
                coverActions.pop_front();
            }
            auto* player = level.getPlayer(mce::UUID::fromString(action.uuid));
            if (!player) continue;
            auto const payload = parseCoverAction(action.payload);
            if (!payload.is_object()) continue;
            if (action.type == RoomActionType::QueryMapPresentation) sendPresentation(*player, action, payload, now);
            else startCover(*player, action, payload, now);
        }
        std::erase_if(coverStreams, [&](CoverStream& stream) {
            auto* player = stream.abandoned || now >= stream.expires ? nullptr :
                           level.getPlayer(mce::UUID::fromString(stream.uuid));
            if (!player || !grantsLocalCover(*player, stream.uuid, stream.generation, stream.hash, now))
                stream.abandoned = true;
            if (stream.read.valid()) {
                // Never block the game tick on disk. Even an abandoned read keeps
                // its global slot until it actually exits, bounding abandoned workers.
                if (stream.read.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
                try {
                    auto bytes = stream.read.get();
                    if (bytes && bytes->size() <= kLocalCoverBytes) stream.bytes = std::move(*bytes);
                } catch (...) { stream.abandoned = true; }
            }
            if (stream.abandoned || stream.bytes.empty()) {
                if (player) failCover(*player, stream.uuid, stream.generation, stream.requestId, stream.hash);
                return true;
            }
            if (now < stream.nextChunkMs) return false;
            stream.nextChunkMs = now + 45; // also bound wall-clock throughput during tick catch-up
            for (std::size_t i = 0; i < kChunksPerStreamTick && stream.offset < stream.bytes.size(); ++i) {
                auto const count = std::min(kLocalChunkBytes, stream.bytes.size() - stream.offset);
                RoomStateSyncPacket chunk;
                chunk.syncKind = static_cast<std::uint8_t>(RoomSyncKind::LocalCoverChunk);
                chunk.payloadJson = Json{{"requestId", stream.requestId}, {"sha256", stream.hash},
                    {"total", stream.bytes.size()}, {"offset", stream.offset},
                    {"data", encodeLocalCoverChunk(std::span<std::uint8_t const>(stream.bytes).subspan(stream.offset, count))}}.dump();
                if (!chunk.canSendTo(*player) || chunk.payloadJson.size() > kLocalChunkPacketBytes) return true;
                chunk.sendTo(*player);
                stream.offset += count;
            }
            return stream.offset == stream.bytes.size();
        });
    }

    void handleGunsmithAction(NetworkIdentifier const& netId, GunsmithActionPacket const& pkt) {
        auto* player = resolveServerPlayer(netId, pkt.mSenderSubId);
        if (!player) {
            return;
        }
        std::function<void(Player&, GunsmithActionType, nlohmann::json const&)> cb;
        {
            std::lock_guard lock(mutex);
            cb = callbacks.onGunsmithAction;
        }
        if (cb) {
            cb(*player, static_cast<GunsmithActionType>(pkt.action), parsePayloadOrEmpty(pkt.payloadJson));
        }
    }

    void handleEconomyAction(NetworkIdentifier const& netId, EconomyActionPacket const& pkt) {
        auto* player = resolveServerPlayer(netId, pkt.mSenderSubId);
        if (!player) {
            return;
        }
        std::function<void(Player&, EconomyActionType, nlohmann::json const&)> cb;
        {
            std::lock_guard lock(mutex);
            cb = callbacks.onEconomyAction;
        }
        if (cb) {
            cb(*player, static_cast<EconomyActionType>(pkt.action), parsePayloadOrEmpty(pkt.payloadJson));
        }
    }
};

ServerNetGateway& ServerNetGateway::getInstance() {
    static ServerNetGateway instance;
    return instance;
}

ServerNetGateway::ServerNetGateway() : mImpl(std::make_unique<Impl>()) {}
ServerNetGateway::~ServerNetGateway() = default;

void ServerNetGateway::enable(ServerGatewayCallbacks callbacks) {
    ensureAllGamePacketsRegistered();
    auto& registrar = ll::network::PacketRegistrar::getInstance();

    std::lock_guard lock(mImpl->mutex);
    mImpl->callbacks = std::move(callbacks);
    if (mImpl->enabled) {
        return;
    }
    mImpl->coverStreams.reserve(kCoverStreams);

    auto make = []<class PacketT, class Fn>(Fn&& fn) {
        return std::make_unique<Impl::LambdaHandler<PacketT, std::decay_t<Fn>>>(std::forward<Fn>(fn));
    };

    mImpl->helloHandler = make.operator()<ClientHelloPacket>([this](NetworkIdentifier const& netId, ClientHelloPacket const& p) {
        mImpl->handleClientHello(netId, p);
    });
    mImpl->rttPingHandler = make.operator()<RttPingPacket>([this](NetworkIdentifier const& netId, RttPingPacket const& p) {
        mImpl->handleRttPing(netId, p);
    });
    mImpl->roomActionHandler = make.operator()<RoomActionPacket>([this](NetworkIdentifier const& netId, RoomActionPacket const& p) {
        mImpl->handleRoomAction(netId, p);
    });
    mImpl->gunsmithActionHandler = make.operator()<GunsmithActionPacket>([this](NetworkIdentifier const& netId, GunsmithActionPacket const& p) {
        mImpl->handleGunsmithAction(netId, p);
    });
    mImpl->economyActionHandler = make.operator()<EconomyActionPacket>([this](NetworkIdentifier const& netId, EconomyActionPacket const& p) {
        mImpl->handleEconomyAction(netId, p);
    });

    registrar.registerHandler(
        ll::network::getPacketId<ClientHelloPacket>,
        ll::network::getPacketRuntimeId<ClientHelloPacket>,
        *mImpl->helloHandler,
        ll::network::PacketSide::Server
    );
    registrar.registerHandler(
        ll::network::getPacketId<RttPingPacket>,
        ll::network::getPacketRuntimeId<RttPingPacket>,
        *mImpl->rttPingHandler,
        ll::network::PacketSide::Server
    );
    registrar.registerHandler(
        ll::network::getPacketId<RoomActionPacket>,
        ll::network::getPacketRuntimeId<RoomActionPacket>,
        *mImpl->roomActionHandler,
        ll::network::PacketSide::Server
    );
    registrar.registerHandler(
        ll::network::getPacketId<GunsmithActionPacket>,
        ll::network::getPacketRuntimeId<GunsmithActionPacket>,
        *mImpl->gunsmithActionHandler,
        ll::network::PacketSide::Server
    );
    registrar.registerHandler(
        ll::network::getPacketId<EconomyActionPacket>,
        ll::network::getPacketRuntimeId<EconomyActionPacket>,
        *mImpl->economyActionHandler,
        ll::network::PacketSide::Server
    );

    mImpl->enabled = true;
}

void ServerNetGateway::disable() {
    auto& registrar = ll::network::PacketRegistrar::getInstance();
    std::lock_guard lock(mImpl->mutex);
    if (!mImpl->enabled) {
        return;
    }
    registrar.unregisterHandler(ll::network::getPacketRuntimeId<ClientHelloPacket>, ll::network::PacketSide::Server);
    registrar.unregisterHandler(ll::network::getPacketRuntimeId<RttPingPacket>, ll::network::PacketSide::Server);
    registrar.unregisterHandler(ll::network::getPacketRuntimeId<RoomActionPacket>, ll::network::PacketSide::Server);
    registrar.unregisterHandler(ll::network::getPacketRuntimeId<GunsmithActionPacket>, ll::network::PacketSide::Server);
    registrar.unregisterHandler(ll::network::getPacketRuntimeId<EconomyActionPacket>, ll::network::PacketSide::Server);

    mImpl->helloHandler.reset();
    mImpl->rttPingHandler.reset();
    mImpl->roomActionHandler.reset();
    mImpl->gunsmithActionHandler.reset();
    mImpl->economyActionHandler.reset();
    mImpl->sessions.clear();
    mImpl->coverActions.clear();
    mImpl->coverStreams.clear(); // joins bounded local-only reads before their store is torn down
    mImpl->tickStats = {};
    mImpl->tickWindow = {};
    mImpl->callbacks = {};
    mImpl->enabled   = false;
}

void ServerNetGateway::setRequireCompanionClient(bool required) noexcept {
    std::lock_guard lock(mImpl->mutex);
    mImpl->requireCompanionClient = required;
}

bool ServerNetGateway::requireCompanionClient() const noexcept {
    std::lock_guard lock(mImpl->mutex);
    return mImpl->requireCompanionClient;
}

void ServerNetGateway::onPlayerJoin(Player& player, std::uint64_t serverTick) {
    auto const uuid = player.getUuid().asString();
    std::lock_guard lock(mImpl->mutex);
    bool const bot = mImpl->callbacks.isBotPlayer ? mImpl->callbacks.isBotPlayer(player) : player.isSimulatedPlayer();
    auto&      st  = mImpl->sessions[uuid];
    // Keep a same-connection Hello that arrived ahead of PlayerJoin; never inherit another socket/subclient's admission.
    if (st.acceptedConnection && (*st.acceptedConnection != player.getNetworkIdentifier() ||
        st.acceptedSubId != player.getClientSubId())) st = {};
    st.joinedAtTick      = serverTick;
    st.isBot             = bot;
    if (bot) {
        st.handshakeAccepted = true;
        st.smoothedPingMs    = 0;
    }
}

void ServerNetGateway::onPlayerLeave(std::string_view uuid) {
    std::lock_guard lock(mImpl->mutex);
    mImpl->sessions.erase(std::string(uuid));
    std::erase_if(mImpl->coverActions, [&](auto const& action) { return action.uuid == uuid; });
}

void ServerNetGateway::invalidateMapPresentation(Player const& player) {
    std::lock_guard lock(mImpl->mutex);
    auto const it = mImpl->sessions.find(player.getUuid().asString());
    if (it != mImpl->sessions.end() && isPlayerCenterPeer(it->second, player.getNetworkIdentifier(), player.getClientSubId()))
        invalidateCovers(it->second, ++mImpl->nextCoverGeneration);
}

void ServerNetGateway::tick(Level& level, std::uint64_t serverTick) {
    std::vector<std::string> toKick;
    bool const               refreshRtt       = (serverTick % kPeerRttRefreshTicks) == 0;
    bool const               refreshTickStats = tickStatsRefreshDue(serverTick);

    {
        std::lock_guard lock(mImpl->mutex);
        if (!mImpl->enabled) {
            return;
        }
        if (mImpl->requireCompanionClient) {
            for (auto const& [uuid, st] : mImpl->sessions) {
                if (!st.isBot && !st.handshakeAccepted && serverTick >= st.joinedAtTick + kHandshakeTimeoutTicks) {
                    toKick.push_back(uuid);
                }
            }
        }
    }

    for (auto const& uuid : toKick) {
        if (auto* p = level.getPlayer(mce::UUID::fromString(uuid))) {
            disconnectWithReason(
                *p,
                "未检测到 基岩行动 (Bedrock Ops) 配套客户端模组或协议握手超时，请安装同版本 基岩行动 (Bedrock Ops) 客户端后再进服。"
            );
        }
        onPlayerLeave(uuid);
    }

    if (refreshTickStats) {
        auto const mspt100 = sampleOfficialMspt100();
        std::lock_guard lock(mImpl->mutex);
        if (mImpl->enabled) {
            mImpl->tickStats = {mImpl->tickWindow.sample(serverTick, steadyNowMs()), mspt100};
        }
    }

    mImpl->tickCovers(level);
    if (refreshRtt) {
        level.forEachPlayer([this](Player& player) -> bool {
            if (player.isSimulatedPlayer()) {
                return true;
            }
            auto const uuid = player.getUuid().asString();
            auto const rtt  = queryPeerRttMs(player.getNetworkIdentifier());
            std::lock_guard lock(mImpl->mutex);
            if (auto it = mImpl->sessions.find(uuid); it != mImpl->sessions.end() && rtt > 0) {
                it->second.smoothedPingMs = static_cast<int>(rtt);
            }
            return true;
        });
    }
}

bool ServerNetGateway::isHandshakeAccepted(std::string_view uuid) const {
    std::lock_guard lock(mImpl->mutex);
    auto const it = mImpl->sessions.find(std::string(uuid));
    return it != mImpl->sessions.end() && it->second.handshakeAccepted;
}

int ServerNetGateway::getPlayerPingMs(std::string_view uuid) const {
    std::lock_guard lock(mImpl->mutex);
    auto const it = mImpl->sessions.find(std::string(uuid));
    return it != mImpl->sessions.end() ? it->second.smoothedPingMs : 0;
}

bool ServerNetGateway::sendOpenScreen(Player const& player, ScreenKind kind, nlohmann::json const& context) const {
    UiOpenScreenPacket pkt;
    pkt.screenKind  = static_cast<std::uint8_t>(kind);
    pkt.contextJson = context.is_null() ? "{}" : context.dump();
    if (!pkt.canSendTo(player)) {
        return false;
    }
    pkt.sendTo(player);
    return true;
}

bool ServerNetGateway::sendRoomState(Player const& player, RoomSyncKind kind, nlohmann::json const& payload) const {
    auto const value = static_cast<std::uint8_t>(kind);
    if (!isValidRoomSync(value)) return false;
    // Cover responses are issued by the dedicated, admission-bound path only.
    if (kind == RoomSyncKind::MapPresentation || kind == RoomSyncKind::LocalCoverChunk ||
        kind == RoomSyncKind::CombatFeedback) return false;
    if (kind == RoomSyncKind::PlayerCenter || kind == RoomSyncKind::WaitingSnapshot || kind == RoomSyncKind::LobbySummary) {
        std::lock_guard lock(mImpl->mutex);
        auto const it = mImpl->sessions.find(player.getUuid().asString());
        auto const admitted = mImpl->enabled && it != mImpl->sessions.end() &&
            isPlayerCenterPeer(it->second, player.getNetworkIdentifier(), player.getClientSubId());
        if (kind == RoomSyncKind::PlayerCenter && !admitted) return false;
        if (admitted && kind != RoomSyncKind::PlayerCenter) {
            auto room = mapStringField(payload, "roomId");
            bool building = false;
            if (kind == RoomSyncKind::LobbySummary) {
                if (auto const progress = payload.find("buildProgress"); progress != payload.end())
                    room = mapStringField(*progress, "roomId");
                building = !room.empty();
                // OP/config/list refreshes also send LobbySummary to active rooms.
                // Empty build progress only proves the end of a previously tracked build.
                if (!building && !it->second.mapRoomIsBuild) room = it->second.mapRoomId;
            }
            if (it->second.mapRoomId != room || it->second.mapRoomIsBuild != building) {
                it->second.mapRoomId = room;
                it->second.mapRoomIsBuild = building;
                invalidateCovers(it->second, ++mImpl->nextCoverGeneration);
            }
        }
    }
    RoomStateSyncPacket pkt;
    pkt.syncKind    = value;
    pkt.payloadJson = payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (pkt.payloadJson.size() > kMaxJsonPayloadBytes || !pkt.canSendTo(player)) {
        return false;
    }
    pkt.sendTo(player);
    return true;
}

bool ServerNetGateway::sendPlayerCenter(Player const& player, nlohmann::json const& payload) const {
    return payload.is_object() && sendRoomState(player, RoomSyncKind::PlayerCenter, payload);
}

bool ServerNetGateway::sendGunsmithSync(Player const& player, nlohmann::json const& payload) const {
    GunsmithSyncPacket pkt;
    pkt.catalogAndLoadoutsJson = payload.dump();
    if (!pkt.canSendTo(player)) {
        return false;
    }
    pkt.sendTo(player);
    return true;
}

bool ServerNetGateway::sendEconomySync(Player const& player, EconomySyncKind kind, nlohmann::json const& payload) const {
    EconomySyncPacket pkt;
    pkt.syncKind    = static_cast<std::uint8_t>(kind);
    pkt.payloadJson = payload.dump();
    if (!pkt.canSendTo(player)) {
        return false;
    }
    pkt.sendTo(player);
    return true;
}

bool ServerNetGateway::sendHudMatchState(Player const& player, HudMatchStatePacket const& packet) const {
    if (!packet.canSendTo(player)) {
        return false;
    }
    if (packet.phase == static_cast<std::uint8_t>(HudPhase::None)) {
        std::lock_guard lock(mImpl->mutex);
        auto const it = mImpl->sessions.find(player.getUuid().asString());
        if (it != mImpl->sessions.end() && !it->second.mapRoomId.empty() &&
            isPlayerCenterPeer(it->second, player.getNetworkIdentifier(), player.getClientSubId())) {
            it->second.mapRoomId.clear();
            it->second.mapRoomIsBuild = false;
            invalidateCovers(it->second, ++mImpl->nextCoverGeneration);
        }
    }
    packet.sendTo(player);
    return true;
}

bool ServerNetGateway::sendKillFeed(Player const& player, KillFeedEventPacket const& packet) const {
    if (!packet.canSendTo(player)) {
        return false;
    }
    packet.sendTo(player);
    return true;
}

bool ServerNetGateway::sendScoreboard(Player const& player, ScoreboardSnapshotPacket const& packet) const {
    if (!packet.canSendTo(player)) {
        return false;
    }
    packet.sendTo(player);
    return true;
}

bool ServerNetGateway::sendCombatFeedback(Player const& player, nlohmann::json const& event) const {
    bool extended = false;
    {
        std::lock_guard lock(mImpl->mutex);
        auto const it = mImpl->sessions.find(player.getUuid().asString());
        if (!mImpl->enabled || it == mImpl->sessions.end() ||
            !isPlayerCenterPeer(it->second, player.getNetworkIdentifier(), player.getClientSubId())) return false;
        extended = it->second.combatCapability;
    }
    if (!extended) {
        return !event.value("assist", false) && sendHitMarker(player, event.value("head", false),
            event.value("kill", false), event.value("damage", 0.f));
    }
    RoomStateSyncPacket packet;
    packet.syncKind = static_cast<uint8_t>(RoomSyncKind::CombatFeedback);
    packet.payloadJson = event.dump();
    if (packet.payloadJson.size() > 512 || !packet.canSendTo(player)) return false;
    packet.sendTo(player);
    return true;
}

bool ServerNetGateway::sendHitMarker(Player const& player, bool isHeadshot, bool isKill, float damage) const {
    HitMarkerEventPacket pkt;
    pkt.isHeadshot = isHeadshot;
    pkt.isKill     = isKill;
    pkt.damage     = damage;
    if (!pkt.canSendTo(player)) {
        return false;
    }
    pkt.sendTo(player);
    return true;
}

void ServerNetGateway::disconnectWithReason(Player const& player, std::string const& message) const {
    auto handler = ll::service::getServerNetworkHandler();
    if (!handler) {
        return;
    }
    handler->disconnectClientWithMessage(
        player.getNetworkIdentifier(),
        player.getClientSubId(),
        Connection::DisconnectFailReason::Kicked,
        message,
        std::nullopt
    );
}

} // namespace gamemod_tacz::net
