#pragma once

#include "AfkSettings.h"
#include "AppearanceSettings.h"
#include "BotSettings.h"
#include "core/Types.h"
#include "arena/SlotPool.h"

#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

namespace gamemod_tacz {

// Legacy config compatibility only; no runtime UI fallback.
struct UiConfig {
    UiStylePreference defaultPreference      = UiStylePreference::Auto;
    EffectiveUiMode   desktopDefault         = EffectiveUiMode::Chest;
    EffectiveUiMode   mobileDefault          = EffectiveUiMode::Form;
    EffectiveUiMode   consoleDefault         = EffectiveUiMode::Form;
    int               chestOpenDelayTicks    = 7;
    bool              allowPlayerSwitchStyle = true;

    [[nodiscard]] bool operator==(UiConfig const&) const noexcept = default;
};

struct LoadoutConfig {
    int  maxCustomSlotsPerPlayer   = 5;
    bool strictAttachmentWhitelist = true;
    bool autoProvideAmmo           = true;

    [[nodiscard]] bool operator==(LoadoutConfig const&) const noexcept = default;
};

struct DefaultsConfig {
    int   maxPlayers          = 16;
    int   minPlayers          = 2;
    int   countdownSec        = 10;
    int   waitTimeoutSec      = 120;
    int   targetScore         = 50;
    int   matchDurationSec    = 600;
    int   endingDurationSec   = 8;
    int   respawnDelaySec     = 3;
    float spawnProtectionSec  = 2.5f;
    float regenDelaySec       = 5.0f;
    float regenHpPerSec       = 4.0f;
    bool  friendlyFire        = false;
    bool  allowJoinInProgress = true;
    bool  enforceTeamBalance  = true;

    [[nodiscard]] bool operator==(DefaultsConfig const&) const noexcept = default;
};

struct TaczConfig {
    bool        blockExplosiveTerrainDamage = true;
    bool        blockBulletGlassBreak       = true;
    int primaryReserveMagazines = 6;
    int secondaryReserveMagazines = 3;
    bool allowThrowables = true;
    bool allowHeavyWeapons = true;
    int throwableCount = 2;
    int heavyReserveMagazines = 1;
    bool throwableRefillOnRespawn = true;
    bool heavyRefillOnRespawn = true;
    bool throwableKillRefill = false;
    bool heavyKillRefill = false;
    bool        provideSpareAmmoInBoxes     = false;
    int         defaultAmmoBoxLevel         = 1;
    std::string gunItemId                   = "tacz:modern_kinetic_gun";
    std::string attachmentItemId            = "tacz:attachment";
    std::string ammoItemId                  = "tacz:ammo";
    std::string ammoBoxItemId               = "tacz:ammo_box";

    [[nodiscard]] bool operator==(TaczConfig const&) const noexcept = default;
};

struct HologramLibConfig {
    uint32_t minApiVersion          = 0x012B00u;
    bool     enableSetupVisuals     = true;

    [[nodiscard]] bool operator==(HologramLibConfig const&) const noexcept = default;
};

struct DebugConfig {
    bool verboseLog      = false;
    bool enableTestHooks = false;

    [[nodiscard]] bool operator==(DebugConfig const&) const noexcept = default;
};

inline bool operator==(ArenaPoolConfig const& a, ArenaPoolConfig const& b) noexcept {
    return a.dimensionId == b.dimensionId && a.originOffsetX == b.originOffsetX && a.originOffsetZ == b.originOffsetZ
        && a.slotSpacing == b.slotSpacing && a.baseY == b.baseY && a.maxSlots == b.maxSlots
        && a.cleanupPolicy == b.cleanupPolicy && a.lobbyMinDistance == b.lobbyMinDistance
        && a.maxTemplateSpan == b.maxTemplateSpan && a.cachedReuseTtl == b.cachedReuseTtl;
}

struct PluginConfig {
    int               schemaVersion = 1;
    std::string       commandPrefix = "bo";
    std::string       language      = "zh_CN";
    GlobalLobbyConfig globalLobby{false, Location{0, 0.5f, 65.0f, 0.5f, 0.0f, 0.0f}, true, true, false};
    UiConfig          ui;
    ArenaPoolConfig   arenaPool;
    ArenaBounds       lobbyBounds;
    float             lobbyProtectRadius = 16.0f;
    LoadoutConfig     loadout;
    DefaultsConfig    defaults;
    TaczConfig        tacz;
    HologramLibConfig hologramLib;
    DebugConfig       debug;
    bool              allowHttpMapCovers = false;
    NameTagConfig     nameTags;
    TeamAppearanceConfig teamAppearance;
    BotSettings       botSettings;
    AfkSettings       afkSettings;

    [[nodiscard]] bool operator==(PluginConfig const&) const noexcept = default;
};

void to_json(nlohmann::json& j, UiConfig const& cfg);
void from_json(nlohmann::json const& j, UiConfig& cfg);

void to_json(nlohmann::json& j, LoadoutConfig const& cfg);
void from_json(nlohmann::json const& j, LoadoutConfig& cfg);

void to_json(nlohmann::json& j, DefaultsConfig const& cfg);
void from_json(nlohmann::json const& j, DefaultsConfig& cfg);

void to_json(nlohmann::json& j, TaczConfig const& cfg);
void from_json(nlohmann::json const& j, TaczConfig& cfg);

void to_json(nlohmann::json& j, HologramLibConfig const& cfg);
void from_json(nlohmann::json const& j, HologramLibConfig& cfg);

void to_json(nlohmann::json& j, DebugConfig const& cfg);
void from_json(nlohmann::json const& j, DebugConfig& cfg);

void to_json(nlohmann::json& j, PluginConfig const& cfg);
void from_json(nlohmann::json const& j, PluginConfig& cfg);

class ConfigManager {
public:
    ConfigManager() = default;

    [[nodiscard]] static ConfigManager& getInstance();

    [[nodiscard]] bool load(std::filesystem::path const& path, std::string* outError = nullptr);
    [[nodiscard]] bool save(std::string* outError = nullptr) const;
    [[nodiscard]] bool reload(std::string* outError = nullptr);

    [[nodiscard]] PluginConfig const&          get() const noexcept;
    [[nodiscard]] PluginConfig&                mutableConfig() noexcept;
    [[nodiscard]] std::filesystem::path const& path() const noexcept;

    [[nodiscard]] bool setGlobalLobby(Location const& loc, std::string* outError = nullptr);
    [[nodiscard]] std::uint64_t appearanceRevision() const noexcept { return mAppearanceRevision; }
    [[nodiscard]] bool setAppearance(std::uint64_t expected, AppearanceSettings settings, std::string& error);
    [[nodiscard]] std::uint64_t botSettingsRevision() const noexcept { return mBotSettingsRevision; }
    [[nodiscard]] std::uint64_t afkSettingsRevision() const noexcept { return mAfkSettingsRevision; }
    [[nodiscard]] std::uint64_t reserveRevision() const noexcept { return mReserveRevision; }
    [[nodiscard]] bool setReserve(std::uint64_t expected, int primary, int secondary, std::string& error,
                                  nlohmann::json const& equipment = nullptr);
    [[nodiscard]] bool setBotSettings(std::uint64_t expected, BotSettings settings, std::string& error);
    [[nodiscard]] bool setAfkSettings(std::uint64_t expected, AfkSettings settings, std::string& error);

private:
    static void enforceInvariants(PluginConfig& cfg) noexcept;

    std::filesystem::path mPath;
    PluginConfig          mConfig;
    std::uint64_t         mAppearanceRevision = 0;
    mutable std::uint64_t mReserveRevision = 0;
    std::uint64_t         mBotSettingsRevision = 0;
    std::uint64_t         mAfkSettingsRevision = 0;
    mutable nlohmann::json mDocument; // Last loaded/saved document, including unknown keys.
};

} // namespace gamemod_tacz
