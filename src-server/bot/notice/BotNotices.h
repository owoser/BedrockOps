#pragma once

#include "bot/notice/NoticePolicy.h"

#include <atomic>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

// BO-only notice filtering. Only the simulated players created by this plugin are tracked here
// (by the name reserved before SimulatedPlayer::create and by the UUID committed after it).
namespace gamemod_tacz::botnotice {

struct Settings {
    // Hide the vanilla "multiplayer.player.joined"/"multiplayer.player.left" broadcasts whose player
    // parameter is a BO-held bot identity.
    bool hideVanillaJoinLeave = true;
    // Hide BO bot lifecycle lines (connected/disconnected/spawned) on the console only. The
    // "ll_default_file" sink and every other logger are untouched.
    bool reduceConsoleServerInfo = true;

    [[nodiscard]] bool operator==(Settings const&) const = default;
};

namespace detail {

struct SettingsStorage {
    std::atomic<bool> hideVanillaJoinLeave{true};
    std::atomic<bool> reduceConsoleServerInfo{true};
};

[[nodiscard]] inline SettingsStorage& settingsStorage() noexcept {
    static SettingsStorage storage;
    return storage;
}

} // namespace detail

// May be called before or after enable(); filters read the current values without reinstalling hooks.
inline void configure(Settings const& value) noexcept {
    auto& storage = detail::settingsStorage();
    storage.hideVanillaJoinLeave.store(value.hideVanillaJoinLeave, std::memory_order_relaxed);
    storage.reduceConsoleServerInfo.store(value.reduceConsoleServerInfo, std::memory_order_relaxed);
}

[[nodiscard]] inline Settings settings() noexcept {
    auto const& storage = detail::settingsStorage();
    return {storage.hideVanillaJoinLeave.load(std::memory_order_relaxed),
            storage.reduceConsoleServerInfo.load(std::memory_order_relaxed)};
}

[[nodiscard]] inline bool hideVanillaJoinLeaveEnabled() noexcept {
    return detail::settingsStorage().hideVanillaJoinLeave.load(std::memory_order_relaxed);
}

[[nodiscard]] inline bool reduceConsoleServerInfoEnabled() noexcept {
    return detail::settingsStorage().reduceConsoleServerInfo.load(std::memory_order_relaxed);
}

struct Status {
    bool enabled                     = false;
    bool packetHooksInstalled        = false;
    bool announcementHooksInstalled  = false;
    bool consoleFilterInstalled      = false;
    bool consoleFilterActive         = false; // our sink is still the active "ll_default_console"
    bool lifecycleListenersInstalled = false;
};

// Server-list counts require a tick listener to identify the world thread. Other filters are independent. Parts
// that cannot be installed degrade to pass-through and are reported by status() and a warning log.
// Returns true when the module is enabled (including a degraded enable); enable() and disable()
// are idempotent. Call enable() before spawning the first bot and disable() before mod unload.
[[nodiscard]] bool enable();
void disable() noexcept;

[[nodiscard]] Status status() noexcept;

// RAII guard for SimulatedPlayer::create. Construct it with the exact creation name immediately
// before the create call; the name is owned while the guard is pending, so the synchronous join
// broadcast is filtered. Call commit(uuid) only after the bot is fully accepted (owned); otherwise
// the destructor releases the reservation. A failed commit leaves the reservation pending.
class BotCreateGuard {
public:
    explicit BotCreateGuard(std::string name)
    : mName(std::move(name)),
      mReserved(identityRegistry().beginCreate(mName)) {}

    ~BotCreateGuard() { cancel(); }

    BotCreateGuard(BotCreateGuard&& other) noexcept
    : mName(std::move(other.mName)),
      mReserved(std::exchange(other.mReserved, false)),
      mCommitted(std::exchange(other.mCommitted, false)) {}

    BotCreateGuard(BotCreateGuard const&)            = delete;
    BotCreateGuard& operator=(BotCreateGuard const&) = delete;
    BotCreateGuard& operator=(BotCreateGuard&&)      = delete;

    [[nodiscard]] bool reserved() const noexcept { return mReserved; }
    [[nodiscard]] bool committed() const noexcept { return mCommitted; }
    [[nodiscard]] std::string_view name() const noexcept { return mName; }

    [[nodiscard]] bool commit(std::string_view uuid) {
        if (!mReserved || mCommitted) return false;
        if (!identityRegistry().commitCreate(mName, uuid)) return false;
        mReserved  = false;
        mCommitted = true;
        return true;
    }

    void cancel() noexcept {
        if (!mReserved) return;
        try {
            static_cast<void>(identityRegistry().cancelCreate(mName));
        } catch (...) {
        }
        mReserved = false;
    }

private:
    std::string mName;
    bool        mReserved  = false;
    bool        mCommitted = false;
};

// RAII guard for a bot disconnect. Construct it before simulateDisconnect() and keep it alive
// until that call returns: the identity stays owned in the Disconnecting phase so the synchronous
// leave broadcast is filtered. The destructor releases the identity.
class BotDisconnectGuard {
public:
    explicit BotDisconnectGuard(std::string_view uuid)
    : mUuid(uuid),
      mHeld(identityRegistry().beginDisconnect(mUuid)) {}

    ~BotDisconnectGuard() { release(); }

    BotDisconnectGuard(BotDisconnectGuard&& other) noexcept
    : mUuid(std::move(other.mUuid)),
      mHeld(std::exchange(other.mHeld, false)) {}

    BotDisconnectGuard(BotDisconnectGuard const&)            = delete;
    BotDisconnectGuard& operator=(BotDisconnectGuard const&) = delete;
    BotDisconnectGuard& operator=(BotDisconnectGuard&&)      = delete;

    [[nodiscard]] bool             held() const noexcept { return mHeld; }
    [[nodiscard]] std::string_view uuid() const noexcept { return mUuid; }

    void release() noexcept {
        if (!mHeld) return;
        try {
            static_cast<void>(identityRegistry().endDisconnect(mUuid));
        } catch (...) {
        }
        mHeld = false;
    }

private:
    std::string mUuid;
    bool        mHeld = false;
};

// Manual registration for callers that do not use BotCreateGuard. Rejects empty or duplicate
// name/UUID ownership. forgetBot is the explicit reclaim path when the bot entity is already gone.
[[nodiscard]] inline bool registerBot(std::string_view uuid, std::string_view name) {
    return identityRegistry().registerBot(uuid, name);
}

[[nodiscard]] inline bool forgetBot(std::string_view uuid) {
    return identityRegistry().forget(uuid);
}

[[nodiscard]] inline std::size_t trackedBotCount() noexcept {
    try {
        return identityRegistry().size();
    } catch (...) {
        return 0;
    }
}

} // namespace gamemod_tacz::botnotice
