#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Pure, SDK-free policy used by BotNotices and its unit tests. No game or logger state lives here
// except the process-wide IdentityRegistry singleton; all ownership is held explicitly by BO.
namespace gamemod_tacz::botnotice {

inline constexpr std::string_view kVanillaPlayerJoinedKey = "multiplayer.player.joined";
inline constexpr std::string_view kVanillaPlayerLeftKey   = "multiplayer.player.left";
inline constexpr std::string_view kServerLoggerTitle       = "Server";
inline constexpr std::string_view kDefaultConsoleSinkName  = "ll_default_console";

enum class AnnouncementKind : std::uint8_t { None, Joined, Left };

// Apply the correction only to a vanilla total we can account for exactly.
// A different plugin may have already replaced or filtered the reported count.
[[nodiscard]] constexpr int announcedPlayers(int reported, int enumerated, int ownedBots) noexcept {
    return reported == enumerated && ownedBots > 0 && ownedBots <= reported ? reported - ownedBots : reported;
}

struct AnnouncementRef {
    AnnouncementKind kind = AnnouncementKind::None;
    std::string_view playerName{};

    [[nodiscard]] constexpr explicit operator bool() const noexcept { return kind != AnnouncementKind::None; }
    [[nodiscard]] constexpr bool operator==(AnnouncementRef const&) const = default;
};

[[nodiscard]] inline std::string_view stripLeadingColorCodes(std::string_view text) noexcept {
    while (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xC2
           && static_cast<unsigned char>(text[1]) == 0xA7) {
        text.remove_prefix(3);
    }
    return text;
}

[[nodiscard]] inline std::string_view stripAnnouncementPrefix(std::string_view message) noexcept {
    message = stripLeadingColorCodes(message);
    if (message.starts_with('%')) message.remove_prefix(1);
    return message;
}

[[nodiscard]] inline AnnouncementKind classifyAnnouncementKey(std::string_view message) noexcept {
    message = stripAnnouncementPrefix(message);
    if (message == kVanillaPlayerJoinedKey) return AnnouncementKind::Joined;
    if (message == kVanillaPlayerLeftKey) return AnnouncementKind::Left;
    return AnnouncementKind::None;
}

// Only a single translated parameter is accepted. Unknown shapes (for example a prefixed key with
// extra parameters, or a localized raw string) fail open instead of guessing who the message is about.
[[nodiscard]] inline AnnouncementRef classifyTranslatedAnnouncement(
    std::string_view message, std::span<std::string const> params
) noexcept {
    auto const kind = classifyAnnouncementKey(message);
    if (kind == AnnouncementKind::None || params.size() != 1) return {};
    auto const name = stripLeadingColorCodes(params.front());
    if (name.empty()) return {};
    return {kind, name};
}

// Identities held by this plugin, in order: reserved for a create, active, or held while disconnecting.
// A name or UUID can only be owned once; ambiguous or duplicate ownership is rejected (fail open).
class IdentityRegistry {
public:
    enum class Phase : std::uint8_t { PendingCreate, Active, Disconnecting };

    [[nodiscard]] bool beginCreate(std::string_view name) {
        if (name.empty()) return false;
        std::lock_guard lock{mMutex};
        if (indexOfName(name) != npos) return false;
        mEntries.push_back(Entry{std::string(name), {}, Phase::PendingCreate, 0, false});
        return true;
    }

    [[nodiscard]] bool commitCreate(std::string_view name, std::string_view uuid) {
        if (uuid.empty()) return false;
        std::lock_guard lock{mMutex};
        auto const index = indexOfName(name);
        if (index == npos || mEntries[index].phase != Phase::PendingCreate) return false;
        if (indexOfUuid(uuid) != npos) return false;
        mEntries[index].uuid = std::string(uuid);
        mEntries[index].phase = Phase::Active;
        return true;
    }

    [[nodiscard]] bool cancelCreate(std::string_view name) {
        std::lock_guard lock{mMutex};
        auto const index = indexOfName(name);
        if (index == npos || mEntries[index].phase != Phase::PendingCreate) return false;
        eraseAt(index);
        return true;
    }

    [[nodiscard]] bool registerBot(std::string_view uuid, std::string_view name) {
        if (uuid.empty() || name.empty()) return false;
        std::lock_guard lock{mMutex};
        if (indexOfName(name) != npos || indexOfUuid(uuid) != npos) return false;
        mEntries.push_back(Entry{std::string(name), std::string(uuid), Phase::Active, 0, false});
        return true;
    }

    [[nodiscard]] bool beginDisconnect(std::string_view uuid) {
        std::lock_guard lock{mMutex};
        auto const index = indexOfUuid(uuid);
        if (index == npos || mEntries[index].phase == Phase::PendingCreate) return false;
        mEntries[index].phase = Phase::Disconnecting;
        ++mEntries[index].disconnectHolds;
        return true;
    }

    [[nodiscard]] bool endDisconnect(std::string_view uuid) {
        std::lock_guard lock{mMutex};
        auto const index = indexOfUuid(uuid);
        if (index == npos || mEntries[index].phase != Phase::Disconnecting) return false;
        if (mEntries[index].disconnectHolds > 0) --mEntries[index].disconnectHolds;
        if (mEntries[index].disconnectHolds == 0) eraseAt(index);
        return true;
    }

    // Explicit reclaim for callers that know the bot is gone (for example its entity vanished).
    [[nodiscard]] bool forget(std::string_view uuid) {
        std::lock_guard lock{mMutex};
        auto const index = indexOfUuid(uuid);
        if (index == npos) return false;
        eraseAt(index);
        return true;
    }

    // Disconnect event without an explicit guard: keep owning the name until the next server tick,
    // after the synchronous leave broadcast has been filtered.
    [[nodiscard]] bool markReclaimOnDisconnect(std::string_view uuid) {
        std::lock_guard lock{mMutex};
        auto const index = indexOfUuid(uuid);
        if (index == npos || mEntries[index].phase != Phase::Active) return false;
        mEntries[index].reclaimOnTick = true;
        return true;
    }

    [[nodiscard]] std::size_t reclaimMarked() {
        std::lock_guard lock{mMutex};
        std::size_t removed = 0;
        for (std::size_t index = 0; index < mEntries.size();) {
            if (mEntries[index].reclaimOnTick && mEntries[index].phase != Phase::Disconnecting) {
                eraseAt(index);
                ++removed;
            } else {
                ++index;
            }
        }
        return removed;
    }

    [[nodiscard]] bool ownsName(std::string_view name) const {
        if (name.empty()) return false;
        std::lock_guard lock{mMutex};
        return indexOfName(name) != npos;
    }

    [[nodiscard]] bool ownsUuid(std::string_view uuid) const {
        if (uuid.empty()) return false;
        std::lock_guard lock{mMutex};
        return indexOfUuid(uuid) != npos;
    }

    [[nodiscard]] bool isReclaimMarked(std::string_view uuid) const {
        std::lock_guard lock{mMutex};
        auto const index = indexOfUuid(uuid);
        return index != npos && mEntries[index].reclaimOnTick;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard lock{mMutex};
        return mEntries.size();
    }

    [[nodiscard]] std::size_t count(Phase phase) const {
        std::lock_guard lock{mMutex};
        return static_cast<std::size_t>(std::count_if(
            mEntries.begin(), mEntries.end(), [phase](Entry const& entry) { return entry.phase == phase; }
        ));
    }

    void clear() noexcept {
        std::lock_guard lock{mMutex};
        mEntries.clear();
    }

private:
    struct Entry {
        std::string   name;
        std::string   uuid;
        Phase         phase           = Phase::PendingCreate;
        std::uint32_t disconnectHolds = 0;
        bool          reclaimOnTick   = false;
    };

    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    [[nodiscard]] std::size_t indexOfName(std::string_view name) const noexcept {
        for (std::size_t index = 0; index < mEntries.size(); ++index) {
            if (mEntries[index].name == name) return index;
        }
        return npos;
    }

    [[nodiscard]] std::size_t indexOfUuid(std::string_view uuid) const noexcept {
        if (uuid.empty()) return npos;
        for (std::size_t index = 0; index < mEntries.size(); ++index) {
            if (mEntries[index].uuid == uuid) return index;
        }
        return npos;
    }

    void eraseAt(std::size_t index) noexcept { mEntries.erase(mEntries.begin() + static_cast<std::ptrdiff_t>(index)); }

    mutable std::mutex mMutex;
    std::vector<Entry> mEntries;
};

[[nodiscard]] inline IdentityRegistry& identityRegistry() noexcept {
    static IdentityRegistry registry;
    return registry;
}

[[nodiscard]] inline bool shouldSuppressTranslatedAnnouncement(
    std::string_view message, std::span<std::string const> params, IdentityRegistry const& registry
) {
    auto const announcement = classifyTranslatedAnnouncement(message, params);
    return announcement.kind != AnnouncementKind::None && registry.ownsName(announcement.playerName);
}

enum class ConsoleBotLineKind : std::uint8_t { None, Connected, Disconnected, Spawned };

struct ConsoleBotLineRef {
    ConsoleBotLineKind kind = ConsoleBotLineKind::None;
    std::string_view   playerName{};

    [[nodiscard]] constexpr bool operator==(ConsoleBotLineRef const&) const = default;
};

[[nodiscard]] inline std::string_view trimAsciiWhitespace(std::string_view text) noexcept {
    auto const isSpace = [](char value) { return value == ' ' || value == '\t' || value == '\r' || value == '\n'; };
    while (!text.empty() && isSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back())) text.remove_suffix(1);
    return text;
}

[[nodiscard]] inline std::string_view consoleLineName(std::string_view rest, std::string_view separator) noexcept {
    if (auto const position = rest.find(separator); position != std::string_view::npos) {
        rest = rest.substr(0, position);
    }
    rest = trimAsciiWhitespace(rest);
    return trimAsciiWhitespace(stripLeadingColorCodes(rest));
}

// BDS "Server" console forms (verified against public BDS console logs):
//   Player connected: <name>, xuid: <xuid>
//   Player disconnected: <name>, xuid: <xuid>
//   Player Spawned: <name> xuid: <xuid>, pfid: <pfid>
// The identity is only safe to hide when the parsed name is held by BO; anything else passes through.
[[nodiscard]] inline ConsoleBotLineRef classifyBotLifecycleConsoleLine(std::string_view message) noexcept {
    constexpr std::string_view connectedPrefix    = "Player connected: ";
    constexpr std::string_view disconnectedPrefix = "Player disconnected: ";
    constexpr std::string_view spawnedPrefix      = "Player Spawned: ";
    constexpr std::string_view xuidSuffix         = ", xuid: ";
    constexpr std::string_view xuidSpacedSuffix   = " xuid: ";

    if (message.starts_with(disconnectedPrefix)) {
        auto const name = consoleLineName(message.substr(disconnectedPrefix.size()), xuidSuffix);
        if (!name.empty()) return {ConsoleBotLineKind::Disconnected, name};
    } else if (message.starts_with(connectedPrefix)) {
        auto const name = consoleLineName(message.substr(connectedPrefix.size()), xuidSuffix);
        if (!name.empty()) return {ConsoleBotLineKind::Connected, name};
    } else if (message.starts_with(spawnedPrefix)) {
        auto const name = consoleLineName(message.substr(spawnedPrefix.size()), xuidSpacedSuffix);
        if (!name.empty()) return {ConsoleBotLineKind::Spawned, name};
    }
    return {};
}

// Info-level only and only on the "Server" logger: warnings, errors, other mods' loggers and
// other Server lines are never touched.
[[nodiscard]] inline bool shouldSuppressConsoleMessage(
    std::string_view loggerTitle, bool infoLevel, std::string_view message, IdentityRegistry const& registry
) {
    if (!infoLevel || loggerTitle != kServerLoggerTitle) return false;
    auto const line = classifyBotLifecycleConsoleLine(message);
    return line.kind != ConsoleBotLineKind::None && registry.ownsName(line.playerName);
}

} // namespace gamemod_tacz::botnotice
