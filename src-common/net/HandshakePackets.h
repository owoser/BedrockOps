#pragma once

#include "net/ProtocolVersion.h"

#include "ll/api/network/packet/Packet.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace gamemod_tacz::net {

// A client can visit worlds without BO. A BO server still requires every core packet.
#if defined(GAMEMOD_CLIENT)
inline constexpr bool kOptionalForPeer = true;
#else
inline constexpr bool kOptionalForPeer = false;
#endif

class ClientHelloPacket final : public ll::network::PacketBase<ClientHelloPacket> {
public:
    static constexpr std::string_view          CustomPacketId = "bedrockops:client_hello";
    static constexpr uint                      PacketVersion  = kProtocolVersion;
    static constexpr ll::network::PacketSide   Side           = ll::network::PacketSide::Server;
    static constexpr bool                      Optional       = kOptionalForPeer;

    std::string   clientModVersion;
    std::string   throwVersion;
    std::uint32_t protocolVersion = kProtocolVersion;
    std::uint32_t capabilityFlags = CapabilityFlags::kAll;
    std::string   resourcePackDigest;
    bool          hudEnabled = true;

    ClientHelloPacket()
    : PacketBase(
          PacketPriority::HighPriority,
          NetworkPeer::Reliability::ReliableOrdered,
          SubClientId::PrimaryClient,
          true
      ) {}

    void                                  write(::BinaryStream& stream) const override;
    [[nodiscard]] ::Bedrock::Result<void> read(::ReadOnlyBinaryStream& stream) override;
};

class ServerWelcomePacket final : public ll::network::PacketBase<ServerWelcomePacket> {
public:
    static constexpr std::string_view          CustomPacketId = "bedrockops:server_welcome";
    static constexpr uint                      PacketVersion  = kProtocolVersion;
    static constexpr ll::network::PacketSide   Side           = ll::network::PacketSide::Client;
    static constexpr bool                      Optional       = kOptionalForPeer;

    bool          accepted              = false;
    std::uint32_t serverProtocolVersion = kProtocolVersion;
    std::uint32_t serverCapabilities    = CapabilityFlags::kAll;
    std::string   armoryCatalogHash;
    std::string   shopCatalogHash;
    std::uint32_t telemetryIntervalMs = 1000;
    bool          hudActive           = true;
    std::string   rejectReason;

    ServerWelcomePacket()
    : PacketBase(
          PacketPriority::HighPriority,
          NetworkPeer::Reliability::ReliableOrdered,
          SubClientId::PrimaryClient,
          true
      ) {}

    void                                  write(::BinaryStream& stream) const override;
    [[nodiscard]] ::Bedrock::Result<void> read(::ReadOnlyBinaryStream& stream) override;
};

static_assert(ClientHelloPacket::Optional == kOptionalForPeer);
static_assert(ServerWelcomePacket::Optional == kOptionalForPeer);
static_assert(ClientHelloPacket::PacketVersion == kProtocolVersion);
static_assert(ServerWelcomePacket::PacketVersion == kProtocolVersion);

void ensureCoreHandshakePacketsRegistered();

} // namespace gamemod_tacz::net
