#include "bot/notice/BotNotices.h"

#include "core/Logger.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerDisconnectEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/io/Formatter.h"
#include "ll/api/io/LogLevel.h"
#include "ll/api/io/Logger.h"
#include "ll/api/io/LoggerRegistry.h"
#include "ll/api/io/Sink.h"
#include "ll/api/memory/Hook.h"

#include "mc/network/LoopbackPacketSender.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/NetworkIdentifierWithSubId.h"
#include "mc/network/Packet.h"
#include "mc/network/packet/TextPacket.h"
#include "mc/network/packet/TextPacketPayload.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace gamemod_tacz::botnotice {
namespace {

std::atomic<bool> gEnabled{false};
std::mutex        gControlMutex;

struct RuntimeState {
    std::shared_ptr<ll::io::Logger>   serverLogger;
    std::shared_ptr<ll::io::SinkBase> originalConsoleSink;
    std::shared_ptr<ll::io::SinkBase> filteringSink;
    ll::event::ListenerPtr            disconnectListener;
    ll::event::ListenerPtr            tickListener;
    bool                              packetHooksInstalled        = false;
    bool                              consoleFilterInstalled      = false;
    bool                              lifecycleListenersInstalled = false;
};

RuntimeState gState; // guarded by gControlMutex

void logWarning(std::string_view message) noexcept {
    try {
        gamemod_tacz::logger().warn(std::string{message});
    } catch (...) {
    }
}

// Only replaces the console sink of the "Server" logger. Non-matching lines are forwarded to the
// original sink byte-for-byte through its own append(); the default file sink is never touched.
// Fail open on any unexpected condition.
class FilteringConsoleSink final : public ll::io::SinkBase {
public:
    explicit FilteringConsoleSink(std::shared_ptr<ll::io::SinkBase> inner) : mInner(std::move(inner)) {}

    void append(ll::io::LogMessageView const& view) override {
        try {
            if (mInner && gEnabled.load(std::memory_order_acquire) && reduceConsoleServerInfoEnabled()
                && shouldSuppressConsoleMessage(
                    view.tit, view.lvl == ll::io::LogLevel::Info, view.msg, identityRegistry()
                )) {
                return;
            }
        } catch (...) {
            // Forward below: filtering must never lose an unrelated or exceptional line.
        }
        try {
            if (mInner) mInner->append(view);
        } catch (...) {
        }
    }

    void flush() override {
        try {
            if (mInner) mInner->flush();
        } catch (...) {
        }
    }

    void setFormatter(ll::Polymorphic<ll::io::Formatter> formatter) override {
        try {
            if (mInner) mInner->setFormatter(std::move(formatter));
        } catch (...) {
        }
    }

    void setFlushLevel(ll::io::LogLevel level) override {
        try {
            if (mInner) mInner->setFlushLevel(level);
        } catch (...) {
        }
    }

private:
    std::shared_ptr<ll::io::SinkBase> mInner;
};

[[nodiscard]] AnnouncementRef translatedAnnouncementOf(Packet const& packet) {
    if (packet.getId() != MinecraftPacketIds::Text) return {};
    auto const& text = static_cast<TextPacket const&>(packet);
    auto const& body = text.mBody.get();
    auto const* translated = std::get_if<TextPacketPayload::MessageAndParams>(&body);
    if (!translated) return {};
    if (translated->mType != TextPacketType::Translate) return {};
    auto const& params = translated->mParams.get();
    return classifyTranslatedAnnouncement(
        translated->mMessage.get(), std::span<std::string const>{params}
    );
}

[[nodiscard]] bool shouldSuppressTextPacket(Packet const& packet) noexcept {
    try {
        if (!gEnabled.load(std::memory_order_acquire) || !hideVanillaJoinLeaveEnabled()) return false;
        auto const announcement = translatedAnnouncementOf(packet);
        return announcement.kind != AnnouncementKind::None && identityRegistry().ownsName(announcement.playerName);
    } catch (...) {
        return false;
    }
}

using SendBroadcastPacketPtr  = void (LoopbackPacketSender::*)(Packet const&);
using SendToClientsPtr        = void (LoopbackPacketSender::*)(std::vector<NetworkIdentifierWithSubId> const&, Packet const&);
using SendToClientByIdPtr     = void (LoopbackPacketSender::*)(NetworkIdentifier const&, Packet const&, SubClientId);
using SendToClientByUserPtr   = void (LoopbackPacketSender::*)(UserEntityIdentifierComponent const*, Packet const&);

// Imported ($-thunk) addresses are not constant expressions under dllimport, so these stay const.
inline SendBroadcastPacketPtr const kHookSendBroadcast    = &LoopbackPacketSender::$sendBroadcast;
inline SendToClientsPtr const       kHookSendToClients    = &LoopbackPacketSender::$sendToClients;
inline SendToClientByIdPtr const    kHookSendToClientById = &LoopbackPacketSender::$sendToClient;
inline SendToClientByUserPtr const  kHookSendToClientByUser = &LoopbackPacketSender::$sendToClient;

LL_TYPE_INSTANCE_HOOK(
    BotNoticeSendBroadcastHook,
    ll::memory::HookPriority::Normal,
    LoopbackPacketSender,
    kHookSendBroadcast,
    void,
    Packet const& packet
) {
    if (shouldSuppressTextPacket(packet)) return;
    origin(packet);
}

LL_TYPE_INSTANCE_HOOK(
    BotNoticeSendToClientsHook,
    ll::memory::HookPriority::Normal,
    LoopbackPacketSender,
    kHookSendToClients,
    void,
    std::vector<NetworkIdentifierWithSubId> const& ids,
    Packet const& packet
) {
    if (shouldSuppressTextPacket(packet)) return;
    origin(ids, packet);
}

LL_TYPE_INSTANCE_HOOK(
    BotNoticeSendToClientByIdHook,
    ll::memory::HookPriority::Normal,
    LoopbackPacketSender,
    kHookSendToClientById,
    void,
    NetworkIdentifier const& identifier,
    Packet const& packet,
    SubClientId recipientSubId
) {
    if (shouldSuppressTextPacket(packet)) return;
    origin(identifier, packet, recipientSubId);
}

LL_TYPE_INSTANCE_HOOK(
    BotNoticeSendToClientByUserHook,
    ll::memory::HookPriority::Normal,
    LoopbackPacketSender,
    kHookSendToClientByUser,
    void,
    UserEntityIdentifierComponent const* userIdentifier,
    Packet const& packet
) {
    if (shouldSuppressTextPacket(packet)) return;
    origin(userIdentifier, packet);
}

[[nodiscard]] bool installPacketHooks() {
    // LL_TYPE_INSTANCE_HOOK declares a registrar-only hook counter; manual hook()/unhook() still
    // has to odr-use it or clang-cl (/W4 /WX) reports the inline static member as unused.
    static_cast<void>(&BotNoticeSendBroadcastHook::_AutoHookCount);
    static_cast<void>(&BotNoticeSendToClientsHook::_AutoHookCount);
    static_cast<void>(&BotNoticeSendToClientByIdHook::_AutoHookCount);
    static_cast<void>(&BotNoticeSendToClientByUserHook::_AutoHookCount);
    if (BotNoticeSendBroadcastHook::hook() < 0) return false;
    if (BotNoticeSendToClientsHook::hook() < 0) {
        static_cast<void>(BotNoticeSendBroadcastHook::unhook());
        return false;
    }
    if (BotNoticeSendToClientByIdHook::hook() < 0) {
        static_cast<void>(BotNoticeSendToClientsHook::unhook());
        static_cast<void>(BotNoticeSendBroadcastHook::unhook());
        return false;
    }
    if (BotNoticeSendToClientByUserHook::hook() < 0) {
        static_cast<void>(BotNoticeSendToClientByIdHook::unhook());
        static_cast<void>(BotNoticeSendToClientsHook::unhook());
        static_cast<void>(BotNoticeSendBroadcastHook::unhook());
        return false;
    }
    return true;
}

void uninstallPacketHooks() noexcept {
    static_cast<void>(BotNoticeSendToClientByUserHook::unhook());
    static_cast<void>(BotNoticeSendToClientByIdHook::unhook());
    static_cast<void>(BotNoticeSendToClientsHook::unhook());
    static_cast<void>(BotNoticeSendBroadcastHook::unhook());
}

[[nodiscard]] bool installLifecycleListeners() noexcept {
    auto& bus = ll::event::EventBus::getInstance();
    ll::event::ListenerPtr disconnect;
    ll::event::ListenerPtr tick;
    try {
        disconnect = bus.emplaceListener<ll::event::PlayerDisconnectEvent>(
            [](ll::event::PlayerDisconnectEvent& event) {
                if (!gEnabled.load(std::memory_order_acquire)) return;
                try {
                    auto const uuid = event.self().getUuid().asString();
                    static_cast<void>(identityRegistry().markReclaimOnDisconnect(uuid));
                } catch (...) {
                }
            }
        );
    } catch (...) {
    }
    try {
        tick = bus.emplaceListener<ll::event::ServerLevelTickEvent>([](ll::event::ServerLevelTickEvent&) {
            if (!gEnabled.load(std::memory_order_acquire)) return;
            try {
                static_cast<void>(identityRegistry().reclaimMarked());
            } catch (...) {
            }
        });
    } catch (...) {
    }
    if (!disconnect || !tick) {
        try {
            if (disconnect) static_cast<void>(bus.removeListener<ll::event::PlayerDisconnectEvent>(disconnect));
            if (tick) static_cast<void>(bus.removeListener<ll::event::ServerLevelTickEvent>(tick));
        } catch (...) {
        }
        return false;
    }
    gState.disconnectListener = std::move(disconnect);
    gState.tickListener       = std::move(tick);
    return true;
}

[[nodiscard]] bool installConsoleSink() {
    auto serverLogger = ll::io::LoggerRegistry::getInstance().getOrCreate(std::string(kServerLoggerTitle));
    if (!serverLogger) return false;
    auto original = serverLogger->getSink(std::string(kDefaultConsoleSinkName));
    if (!original) return false; // no default console sink: degrade, never invent a replacement sink

    auto filter = std::make_shared<FilteringConsoleSink>(original);
    auto replaced = serverLogger->setSink(std::string(kDefaultConsoleSinkName), filter);
    if (!replaced) {
        // The sink disappeared between getSink and setSink. Do not leave a sink behind.
        if (serverLogger->getSink(std::string(kDefaultConsoleSinkName)).get() == filter.get()) {
            static_cast<void>(serverLogger->removeSink(std::string(kDefaultConsoleSinkName)));
        }
        return false;
    }
    if (replaced.get() != original.get()) {
        // Another component swapped the sink concurrently; restore theirs if ours is still active.
        if (serverLogger->getSink(std::string(kDefaultConsoleSinkName)).get() == filter.get()) {
            static_cast<void>(serverLogger->setSink(std::string(kDefaultConsoleSinkName), replaced));
        }
        return false;
    }

    gState.serverLogger          = std::move(serverLogger);
    gState.originalConsoleSink   = std::move(original);
    gState.filteringSink         = std::move(filter);
    return true;
}

// Assumes gControlMutex is held. Leaves identityRegistry().clear() to the caller after the control
// mutex is released, so a hook/unhook thread pause can never contend with the registry lock.
void disableLocked() noexcept {
    gEnabled.store(false, std::memory_order_release);

    try {
        auto& bus = ll::event::EventBus::getInstance();
        if (gState.disconnectListener) {
            static_cast<void>(bus.removeListener<ll::event::PlayerDisconnectEvent>(gState.disconnectListener));
            gState.disconnectListener.reset();
        }
        if (gState.tickListener) {
            static_cast<void>(bus.removeListener<ll::event::ServerLevelTickEvent>(gState.tickListener));
            gState.tickListener.reset();
        }
    } catch (...) {
        gState.disconnectListener.reset();
        gState.tickListener.reset();
    }
    gState.lifecycleListenersInstalled = false;

    try {
        if (gState.serverLogger && gState.filteringSink) {
            auto current = gState.serverLogger->getSink(std::string(kDefaultConsoleSinkName));
            if (current && current.get() == gState.filteringSink.get()) {
                if (gState.originalConsoleSink) {
                    static_cast<void>(
                        gState.serverLogger->setSink(std::string(kDefaultConsoleSinkName), gState.originalConsoleSink)
                    );
                } else {
                    static_cast<void>(gState.serverLogger->removeSink(std::string(kDefaultConsoleSinkName)));
                }
            } else {
                // A third party replaced the sink after enable(): leave the current sink untouched.
                logWarning("BotNotices: Server console sink was replaced by another component; leaving it untouched");
            }
        }
    } catch (...) {
    }
    gState.consoleFilterInstalled = false;
    gState.serverLogger.reset();
    gState.originalConsoleSink.reset();
    gState.filteringSink.reset();

    if (gState.packetHooksInstalled) {
        gState.packetHooksInstalled = false;
        try {
            uninstallPacketHooks();
        } catch (...) {
        }
    }
}

} // namespace

bool enable() {
    try {
        std::lock_guard lock{gControlMutex};
        if (gEnabled.load(std::memory_order_acquire)) return true;
        identityRegistry().clear();

        bool const listeners = installLifecycleListeners();
        gState.lifecycleListenersInstalled = listeners;
        if (!listeners) {
            logWarning("BotNotices: lifecycle listeners unavailable; abnormal disconnects rely on explicit guards");
        }

        bool consoleInstalled = false;
        try {
            consoleInstalled = installConsoleSink();
        } catch (...) {
            consoleInstalled = false;
        }
        gState.consoleFilterInstalled = consoleInstalled;
        if (!consoleInstalled) {
            logWarning("BotNotices: console filter unavailable; Server console stays unfiltered");
        }

        bool packetInstalled = false;
        try {
            packetInstalled = installPacketHooks();
        } catch (...) {
            packetInstalled = false;
        }
        gState.packetHooksInstalled = packetInstalled;
        if (!packetInstalled) {
            logWarning("BotNotices: packet filter unavailable; bot join/leave announcements stay visible");
        }

        gEnabled.store(true, std::memory_order_release);
        return true;
    } catch (...) {
        disable();
        return false;
    }
}

void disable() noexcept {
    try {
        {
            std::lock_guard lock{gControlMutex};
            disableLocked();
        }
        identityRegistry().clear();
    } catch (...) {
        gEnabled.store(false, std::memory_order_release);
    }
}

Status status() noexcept {
    try {
        std::lock_guard lock{gControlMutex};
        Status result;
        result.enabled                     = gEnabled.load(std::memory_order_acquire);
        result.packetHooksInstalled        = gState.packetHooksInstalled;
        result.consoleFilterInstalled      = gState.consoleFilterInstalled;
        result.lifecycleListenersInstalled = gState.lifecycleListenersInstalled;
        if (gState.consoleFilterInstalled && gState.serverLogger && gState.filteringSink) {
            auto current = gState.serverLogger->getSink(std::string(kDefaultConsoleSinkName));
            result.consoleFilterActive = current && current.get() == gState.filteringSink.get();
        }
        return result;
    } catch (...) {
        return {};
    }
}

} // namespace gamemod_tacz::botnotice
