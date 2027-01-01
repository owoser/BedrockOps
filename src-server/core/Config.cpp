#include "core/Config.h"

#include "storage/JsonStorage.h"

#include <algorithm>
#include <stdexcept>
#include <system_error>

namespace gamemod_tacz {

namespace {

void readUiStyle(nlohmann::json const& j, char const* key, UiStylePreference& target) {
    if (!j.is_object()) {
        return;
    }
    auto const it = j.find(key);
    if (it != j.end() && it->is_string()) {
        if (auto parsed = parseUiStylePreference(it->get<std::string>()); parsed.has_value()) {
            target = *parsed;
        }
    }
}

void readEffectiveMode(nlohmann::json const& j, char const* key, EffectiveUiMode& target) {
    if (!j.is_object()) {
        return;
    }
    auto const it = j.find(key);
    if (it != j.end() && it->is_string()) {
        if (auto parsed = parseEffectiveUiMode(it->get<std::string>()); parsed.has_value()) {
            target = *parsed;
        }
    }
}

} // namespace

void to_json(nlohmann::json& j, UiConfig const& cfg) {
    j = nlohmann::json{
        {"defaultPreference",      std::string(toString(cfg.defaultPreference))},
        {"desktopDefault",         std::string(toString(cfg.desktopDefault))   },
        {"mobileDefault",          std::string(toString(cfg.mobileDefault))    },
        {"consoleDefault",         std::string(toString(cfg.consoleDefault))   },
        {"chestOpenDelayTicks",    cfg.chestOpenDelayTicks                     },
        {"allowPlayerSwitchStyle", cfg.allowPlayerSwitchStyle                  },
    };
}

void from_json(nlohmann::json const& j, UiConfig& cfg) {
    cfg = UiConfig{};
    if (!j.is_object()) {
        return;
    }
    readUiStyle(j, "defaultPreference", cfg.defaultPreference);
    readEffectiveMode(j, "desktopDefault", cfg.desktopDefault);
    readEffectiveMode(j, "mobileDefault", cfg.mobileDefault);
    readEffectiveMode(j, "consoleDefault", cfg.consoleDefault);
    detail::jsonReadValue(j, "chestOpenDelayTicks", cfg.chestOpenDelayTicks);
    detail::jsonReadValue(j, "allowPlayerSwitchStyle", cfg.allowPlayerSwitchStyle);
    cfg.chestOpenDelayTicks = std::max(7, cfg.chestOpenDelayTicks);
}

void to_json(nlohmann::json& j, LoadoutConfig const& cfg) {
    j = nlohmann::json{
        {"maxCustomSlotsPerPlayer",   cfg.maxCustomSlotsPerPlayer  },
        {"strictAttachmentWhitelist", cfg.strictAttachmentWhitelist},
        {"autoProvideAmmo",           cfg.autoProvideAmmo          },
    };
}

void from_json(nlohmann::json const& j, LoadoutConfig& cfg) {
    cfg = LoadoutConfig{};
    if (!j.is_object()) {
        return;
    }
    detail::jsonReadValue(j, "maxCustomSlotsPerPlayer", cfg.maxCustomSlotsPerPlayer);
    detail::jsonReadValue(j, "strictAttachmentWhitelist", cfg.strictAttachmentWhitelist);
    detail::jsonReadValue(j, "autoProvideAmmo", cfg.autoProvideAmmo);
    cfg.maxCustomSlotsPerPlayer = std::clamp(cfg.maxCustomSlotsPerPlayer, 1, 5);
}

void to_json(nlohmann::json& j, DefaultsConfig const& cfg) {
    j = nlohmann::json{
        {"maxPlayers",          cfg.maxPlayers         },
        {"minPlayers",          cfg.minPlayers         },
        {"countdownSec",        cfg.countdownSec       },
        {"waitTimeoutSec",      cfg.waitTimeoutSec     },
        {"targetScore",         cfg.targetScore        },
        {"matchDurationSec",    cfg.matchDurationSec   },
        {"endingDurationSec",   cfg.endingDurationSec  },
        {"respawnDelaySec",     cfg.respawnDelaySec    },
        {"spawnProtectionSec",  cfg.spawnProtectionSec },
        {"regenDelaySec",       cfg.regenDelaySec      },
        {"regenHpPerSec",       cfg.regenHpPerSec      },
        {"friendlyFire",        cfg.friendlyFire       },
        {"allowJoinInProgress", cfg.allowJoinInProgress},
        {"enforceTeamBalance",  cfg.enforceTeamBalance },
    };
}

void from_json(nlohmann::json const& j, DefaultsConfig& cfg) {
    cfg = DefaultsConfig{};
    if (!j.is_object()) {
        return;
    }
    detail::jsonReadValue(j, "maxPlayers", cfg.maxPlayers);
    detail::jsonReadValue(j, "minPlayers", cfg.minPlayers);
    detail::jsonReadValue(j, "countdownSec", cfg.countdownSec);
    detail::jsonReadValue(j, "waitTimeoutSec", cfg.waitTimeoutSec);
    detail::jsonReadValue(j, "targetScore", cfg.targetScore);
    detail::jsonReadValue(j, "matchDurationSec", cfg.matchDurationSec);
    detail::jsonReadValue(j, "endingDurationSec", cfg.endingDurationSec);
    detail::jsonReadValue(j, "respawnDelaySec", cfg.respawnDelaySec);
    detail::jsonReadValue(j, "spawnProtectionSec", cfg.spawnProtectionSec);
    detail::jsonReadValue(j, "regenDelaySec", cfg.regenDelaySec);
    detail::jsonReadValue(j, "regenHpPerSec", cfg.regenHpPerSec);
    detail::jsonReadValue(j, "friendlyFire", cfg.friendlyFire);
    detail::jsonReadValue(j, "allowJoinInProgress", cfg.allowJoinInProgress);
    detail::jsonReadValue(j, "enforceTeamBalance", cfg.enforceTeamBalance);
}

void to_json(nlohmann::json& j, TaczConfig const& cfg) {
    j = nlohmann::json{
        {"blockExplosiveTerrainDamage", cfg.blockExplosiveTerrainDamage},
        {"blockBulletGlassBreak",       cfg.blockBulletGlassBreak      },
        {"primaryReserveMagazines", cfg.primaryReserveMagazines},
        {"secondaryReserveMagazines", cfg.secondaryReserveMagazines},
        {"allowThrowables", cfg.allowThrowables}, {"allowHeavyWeapons", cfg.allowHeavyWeapons},
        {"throwableCount", cfg.throwableCount}, {"heavyReserveMagazines", cfg.heavyReserveMagazines},
        {"throwableRefillOnRespawn", cfg.throwableRefillOnRespawn}, {"heavyRefillOnRespawn", cfg.heavyRefillOnRespawn},
        {"throwableKillRefill", cfg.throwableKillRefill}, {"heavyKillRefill", cfg.heavyKillRefill},
        {"provideSpareAmmoInBoxes",     cfg.provideSpareAmmoInBoxes    },
        {"defaultAmmoBoxLevel",         cfg.defaultAmmoBoxLevel        },
        {"gunItemId",                   cfg.gunItemId                  },
        {"attachmentItemId",            cfg.attachmentItemId           },
        {"ammoItemId",                  cfg.ammoItemId                 },
        {"ammoBoxItemId",               cfg.ammoBoxItemId              },
    };
}

void from_json(nlohmann::json const& j, TaczConfig& cfg) {
    cfg = TaczConfig{};
    if (!j.is_object()) {
        return;
    }
    detail::jsonReadValue(j, "blockExplosiveTerrainDamage", cfg.blockExplosiveTerrainDamage);
    detail::jsonReadValue(j, "blockBulletGlassBreak", cfg.blockBulletGlassBreak);
    auto readMultiplier = [&](char const* name, int& value) {
        auto const it = j.find(name);
        if (it != j.end() && it->is_number_integer() && *it >= 1 && *it <= 32) value = it->get<int>();
    };
    readMultiplier("primaryReserveMagazines", cfg.primaryReserveMagazines);
    readMultiplier("secondaryReserveMagazines", cfg.secondaryReserveMagazines);
    detail::jsonReadValue(j, "allowThrowables", cfg.allowThrowables);
    detail::jsonReadValue(j, "allowHeavyWeapons", cfg.allowHeavyWeapons);
    auto readBounded = [&](char const* name, int& value) {
        auto const it = j.find(name);
        if (it != j.end() && it->is_number_integer() && *it >= 0 && *it <= 8) value = it->get<int>();
    };
    readBounded("throwableCount", cfg.throwableCount);
    readBounded("heavyReserveMagazines", cfg.heavyReserveMagazines);
    detail::jsonReadValue(j, "throwableRefillOnRespawn", cfg.throwableRefillOnRespawn);
    detail::jsonReadValue(j, "heavyRefillOnRespawn", cfg.heavyRefillOnRespawn);
    detail::jsonReadValue(j, "throwableKillRefill", cfg.throwableKillRefill);
    detail::jsonReadValue(j, "heavyKillRefill", cfg.heavyKillRefill);
    detail::jsonReadValue(j, "provideSpareAmmoInBoxes", cfg.provideSpareAmmoInBoxes);
    detail::jsonReadValue(j, "defaultAmmoBoxLevel", cfg.defaultAmmoBoxLevel);
    cfg.defaultAmmoBoxLevel = std::clamp(cfg.defaultAmmoBoxLevel, 0, 2);
    detail::jsonReadValue(j, "gunItemId", cfg.gunItemId);
    detail::jsonReadValue(j, "attachmentItemId", cfg.attachmentItemId);
    detail::jsonReadValue(j, "ammoItemId", cfg.ammoItemId);
    detail::jsonReadValue(j, "ammoBoxItemId", cfg.ammoBoxItemId);
}

void to_json(nlohmann::json& j, HologramLibConfig const& cfg) {
    j = nlohmann::json{
        {"minApiVersion",          cfg.minApiVersion         },
        {"enableSetupVisuals",     cfg.enableSetupVisuals    },
    };
}

void from_json(nlohmann::json const& j, HologramLibConfig& cfg) {
    cfg = HologramLibConfig{};
    if (!j.is_object()) {
        return;
    }
    if (auto const it = j.find("minApiVersion"); it != j.end() && it->is_number_unsigned()) {
        cfg.minApiVersion = it->get<uint32_t>();
    } else if (it != j.end() && it->is_number_integer()) {
        auto const val = it->get<int64_t>();
        if (val >= 0) {
            cfg.minApiVersion = static_cast<uint32_t>(val);
        }
    }
    detail::jsonReadValue(j, "enableSetupVisuals", cfg.enableSetupVisuals);
}

void to_json(nlohmann::json& j, DebugConfig const& cfg) {
    j = nlohmann::json{
        {"verboseLog",      cfg.verboseLog     },
        {"enableTestHooks", cfg.enableTestHooks},
    };
}

void from_json(nlohmann::json const& j, DebugConfig& cfg) {
    cfg = DebugConfig{};
    if (!j.is_object()) {
        return;
    }
    detail::jsonReadValue(j, "verboseLog", cfg.verboseLog);
    detail::jsonReadValue(j, "enableTestHooks", cfg.enableTestHooks);
}

void to_json(nlohmann::json& j, PluginConfig const& cfg) {
    j = nlohmann::json{
        {"schemaVersion", cfg.schemaVersion},
        {"commandPrefix", cfg.commandPrefix},
        {"language",      cfg.language     },
        {"globalLobby",   cfg.globalLobby  },
        {"ui",            cfg.ui           },
        {"lobbyBounds", cfg.lobbyBounds},
        {"lobbyProtectRadius", cfg.lobbyProtectRadius},
        {"arenaPool", {{"dimensionId", cfg.arenaPool.dimensionId}, {"originOffsetX", cfg.arenaPool.originOffsetX},
                       {"originOffsetZ", cfg.arenaPool.originOffsetZ}, {"slotSpacing", cfg.arenaPool.slotSpacing},
                       {"baseY", cfg.arenaPool.baseY}, {"maxSlots", cfg.arenaPool.maxSlots},
                       {"lobbyMinDistance", cfg.arenaPool.lobbyMinDistance}, {"maxTemplateSpan", cfg.arenaPool.maxTemplateSpan},
                       {"cachedReuseTtlSec", cfg.arenaPool.cachedReuseTtl.count()},
                       {"cleanupPolicy", cfg.arenaPool.cleanupPolicy == CleanupPolicy::Immediate ? "immediate" : "cached_reuse"}}},
        {"loadout",       cfg.loadout      },
        {"defaults",      cfg.defaults     },
        {"tacz",          cfg.tacz         },
        {"hologramLib",   cfg.hologramLib  },
        {"debug",         cfg.debug        },
        {"mapCovers", {{"allowHttp", cfg.allowHttpMapCovers}}},
        {"nameTags", cfg.nameTags},
        {"teamAppearance", cfg.teamAppearance},
        {"botSettings", cfg.botSettings},
        {"afkSettings", cfg.afkSettings},
    };
}

void from_json(nlohmann::json const& j, PluginConfig& cfg) {
    cfg = PluginConfig{};
    if (!j.is_object()) {
        return;
    }
    auto appearance = AppearanceSettings::read(j, true);
    if (!appearance) throw std::invalid_argument("Invalid nameTags or teamAppearance settings");
    cfg.nameTags = appearance->nameTags;
    cfg.teamAppearance = std::move(appearance->teamAppearance);
    if (auto const bot = j.find("botSettings"); bot != j.end()) {
        auto settings = BotSettings::read(*bot, true);
        if (!settings) throw std::invalid_argument("Invalid botSettings");
        cfg.botSettings = *settings;
    }
    if (auto const afk = j.find("afkSettings"); afk != j.end()) {
        auto settings = AfkSettings::read(*afk, true);
        if (!settings) throw std::invalid_argument("Invalid afkSettings");
        cfg.afkSettings = *settings;
    }
    detail::jsonReadValue(j, "schemaVersion", cfg.schemaVersion);
    detail::jsonReadValue(j, "commandPrefix", cfg.commandPrefix);
    detail::jsonReadValue(j, "language", cfg.language);
    detail::jsonReadValue(j, "globalLobby", cfg.globalLobby);
    detail::jsonReadValue(j, "ui", cfg.ui);
    detail::jsonReadValue(j, "lobbyBounds", cfg.lobbyBounds);
    detail::jsonReadValue(j, "lobbyProtectRadius", cfg.lobbyProtectRadius);
    cfg.lobbyProtectRadius = std::clamp(cfg.lobbyProtectRadius, 1.0f, 512.0f);
    if (auto const it = j.find("arenaPool"); it != j.end() && it->is_object()) {
        auto& pool = cfg.arenaPool;
        detail::jsonReadValue(*it, "dimensionId", pool.dimensionId);
        detail::jsonReadValue(*it, "originOffsetX", pool.originOffsetX);
        detail::jsonReadValue(*it, "originOffsetZ", pool.originOffsetZ);
        detail::jsonReadValue(*it, "slotSpacing", pool.slotSpacing);
        detail::jsonReadValue(*it, "baseY", pool.baseY);
        detail::jsonReadValue(*it, "maxSlots", pool.maxSlots);
        detail::jsonReadValue(*it, "lobbyMinDistance", pool.lobbyMinDistance);
        detail::jsonReadValue(*it, "maxTemplateSpan", pool.maxTemplateSpan);
        int ttl = 240;
        detail::jsonReadValue(*it, "cachedReuseTtlSec", ttl);
        pool.cachedReuseTtl = std::chrono::seconds(std::clamp(ttl, 0, 3600));
        std::string policy;
        detail::jsonReadValue(*it, "cleanupPolicy", policy);
        pool.cleanupPolicy = policy == "immediate" ? CleanupPolicy::Immediate : CleanupPolicy::CachedReuse;
    }
    detail::jsonReadValue(j, "loadout", cfg.loadout);
    detail::jsonReadValue(j, "defaults", cfg.defaults);
    detail::jsonReadValue(j, "tacz", cfg.tacz);
    detail::jsonReadValue(j, "hologramLib", cfg.hologramLib);
    detail::jsonReadValue(j, "debug", cfg.debug);
    if (auto const cover = j.find("mapCovers"); cover != j.end() && cover->is_object()) {
        if (auto const allow = cover->find("allowHttp"); allow != cover->end() && allow->is_boolean()) {
            cfg.allowHttpMapCovers = allow->get<bool>();
        }
    }
}

ConfigManager& ConfigManager::getInstance() {
    static ConfigManager instance;
    return instance;
}

void ConfigManager::enforceInvariants(PluginConfig& cfg) noexcept {
    cfg.ui.chestOpenDelayTicks         = std::max(7, cfg.ui.chestOpenDelayTicks);
    cfg.loadout.maxCustomSlotsPerPlayer = std::clamp(cfg.loadout.maxCustomSlotsPerPlayer, 1, 5);
}

bool ConfigManager::load(std::filesystem::path const& path, std::string* outError) {
    std::error_code ec;
    auto const exists = std::filesystem::exists(path, ec);
    if (ec || (!exists && path == mPath)) {
        if (outError) *outError = "Config missing or inaccessible: " + JsonStorage::pathToUtf8(path);
        return false;
    }
    nlohmann::json document;
    PluginConfig loaded;
    if (!exists) {
        document = loaded;
        if (!JsonStorage::writeJsonAtomic(path, document, outError)) return false;
    } else {
        auto input = JsonStorage::readJsonFile(path, outError);
        if (!input) return false;
        if (!input->is_object()) {
            if (outError) *outError = "Config JSON root must be an object: " + JsonStorage::pathToUtf8(path);
            return false;
        }
        document = std::move(*input);
        try {
            document.get_to(loaded);
        } catch (std::exception const& e) {
            if (outError) *outError = e.what();
            return false;
        }
    }
    enforceInvariants(loaded);
    mPath = path;
    mConfig = std::move(loaded);
    mDocument = std::move(document);
    ++mAppearanceRevision;
    ++mBotSettingsRevision;
    ++mAfkSettingsRevision;
    ++mReserveRevision;
    return true;
}

bool ConfigManager::save(std::string* outError) const {
    if (mPath.empty()) {
        if (outError != nullptr) {
            *outError = "Config path is empty; call load(path) before save()";
        }
        return false;
    }
    auto document = mDocument;
    document.update(nlohmann::json(mConfig), true);
    if (!JsonStorage::writeJsonAtomic(mPath, document, outError)) return false;
    mDocument = std::move(document);
    ++mReserveRevision;
    return true;
}

bool ConfigManager::setAppearance(std::uint64_t expected, AppearanceSettings settings, std::string& error) {
    if (!expected || expected != mAppearanceRevision || !settings.valid()) {
        error = "名牌或队服参数无效，或配置已变化，请重新打开";
        return false;
    }
    // Only patch the two groups. Never flush defaults, unrelated in-memory edits or stale disk values.
    auto document = JsonStorage::readJsonFile(mPath);
    if (!document || *document != mDocument) {
        error = "磁盘配置已变化或无法读取，请核对后重载";
        return false;
    }
    document->update({{"nameTags", settings.nameTags}, {"teamAppearance", settings.teamAppearance}}, true);
    if (!JsonStorage::writeJsonAtomic(mPath, *document)) {
        error = "未能写入服务器配置，原设置保持不变";
        return false;
    }
    mDocument = std::move(*document);
    mConfig.nameTags = settings.nameTags;
    mConfig.teamAppearance = std::move(settings.teamAppearance);
    ++mAppearanceRevision;
    return true;
}

bool ConfigManager::setReserve(std::uint64_t expected, int primary, int secondary, std::string& error,
                               nlohmann::json const& equipment) {
    error.clear();
    if (!expected || expected != mReserveRevision || primary < 1 || primary > 32 || secondary < 1 || secondary > 32) {
        error = "备弹倍率须为 1–32 的整数，设置变化后请刷新";
        return false;
    }
    auto document = JsonStorage::readJsonFile(mPath);
    if (!document || *document != mDocument) {
        error = "磁盘配置已变化或无法读取，请核对后重载";
        return false;
    }
    nlohmann::json patch{{"primaryReserveMagazines", primary}, {"secondaryReserveMagazines", secondary}};
    if (!equipment.is_null()) {
        for (auto key : {"allowThrowables", "allowHeavyWeapons", "throwableRefillOnRespawn", "heavyRefillOnRespawn",
                         "throwableKillRefill", "heavyKillRefill"}) {
            if (!equipment.contains(key) || !equipment.at(key).is_boolean()) {
                error = "战备开关参数不完整，请刷新后重试";
                return false;
            }
            patch[key] = equipment.at(key);
        }
        for (auto key : {"throwableCount", "heavyReserveMagazines"}) {
            auto it = equipment.find(key);
            if (it == equipment.end() || !it->is_number_unsigned() || it->get<uint64_t>() > 8) {
                error = "投掷物和重型武器倍率须为 0–8 的整数";
                return false;
            }
            patch[key] = *it;
        }
    }
    document->update({{"tacz", patch}}, true);
    auto next = document->at("tacz").get<TaczConfig>();
    if (!JsonStorage::writeJsonAtomic(mPath, *document)) {
        error = "保存备弹倍率失败，原设置保持不变";
        return false;
    }
    mDocument = std::move(*document);
    mConfig.tacz = std::move(next);
    ++mReserveRevision;
    return true;
}

bool ConfigManager::setBotSettings(std::uint64_t expected, BotSettings settings, std::string& error) {
    error.clear();
    if (!expected || expected != mBotSettingsRevision || !settings.valid()) {
        error = "AI 参数无效，或配置已变化，请重新打开";
        return false;
    }
    // Only patch the botSettings group. Never flush defaults, unrelated in-memory edits or stale disk values.
    auto document = JsonStorage::readJsonFile(mPath);
    if (!document || *document != mDocument) {
        error = "磁盘配置已变化或无法读取，请核对后重载";
        return false;
    }
    document->update({{"botSettings", settings}}, true);
    if (!JsonStorage::writeJsonAtomic(mPath, *document)) {
        error = "未能写入服务器配置，原设置保持不变";
        return false;
    }
    mDocument = std::move(*document);
    mConfig.botSettings = settings;
    ++mBotSettingsRevision;
    return true;
}

bool ConfigManager::setAfkSettings(std::uint64_t expected, AfkSettings settings, std::string& error) {
    error.clear();
    if (!expected || expected != mAfkSettingsRevision || !settings.valid()) {
        error = "挂机设置无效，或配置已变化，请重新打开";
        return false;
    }
    // Only patch the afkSettings group. Never flush defaults, unrelated in-memory edits or stale disk values.
    auto document = JsonStorage::readJsonFile(mPath);
    if (!document || *document != mDocument) {
        error = "磁盘配置已变化或无法读取，请核对后重载";
        return false;
    }
    document->update({{"afkSettings", settings}}, true);
    if (!JsonStorage::writeJsonAtomic(mPath, *document)) {
        error = "未能写入服务器配置，原设置保持不变";
        return false;
    }
    mDocument = std::move(*document);
    mConfig.afkSettings = std::move(settings);
    ++mAfkSettingsRevision;
    return true;
}

bool ConfigManager::reload(std::string* outError) {
    if (mPath.empty()) {
        if (outError != nullptr) {
            *outError = "Config path is empty; call load(path) before reload()";
        }
        return false;
    }
    return load(mPath, outError);
}

PluginConfig const& ConfigManager::get() const noexcept {
    return mConfig;
}

PluginConfig& ConfigManager::mutableConfig() noexcept {
    return mConfig;
}

std::filesystem::path const& ConfigManager::path() const noexcept {
    return mPath;
}

bool ConfigManager::setGlobalLobby(Location const& loc, std::string* outError) {
    auto const previous = mConfig.globalLobby;
    mConfig.globalLobby.configured = true;
    mConfig.globalLobby.spawn      = loc;
    if (mPath.empty() || save(outError)) return true;
    mConfig.globalLobby = previous;
    return false;
}

} // namespace gamemod_tacz
