#include "ui/BotAdminProtocol.h"

namespace r12_admin {
using namespace gamemod_tacz;
using gamemod_tacz::client::ui::botNavigationActionAllowed;
using gamemod_tacz::client::ui::botNavigationRequest;
using gamemod_tacz::client::ui::botSettingsRequest;

void botSettingsWireContract() {
    BotSettings const defaults;
    CHECK(defaults.enabled && defaults.allowHostBots && defaults.hideAnnouncements && defaults.compactConsole &&
          defaults.navigation && defaults.stuckRecovery && defaults.adaptiveLoad);
    CHECK_EQ(defaults.maxPerRoom, 15);
    CHECK_EQ(defaults.maxGlobal, 128);
    CHECK_EQ(defaults.budgetMs, 2);
    CHECK(defaults.valid());

    auto const wire = nlohmann::json(defaults);
    CHECK_EQ(wire.size(), std::size_t{10});
    CHECK(wire.at("enabled").is_boolean());
    CHECK(wire.at("maxPerRoom").is_number_integer());
    CHECK_EQ(wire.at("maxPerRoom").get<int>(), 15);
    auto const parsed = BotSettings::read(wire);
    CHECK(parsed.has_value() && *parsed == defaults);

    // Wire edits must be complete, correctly typed, in range and contain no extensions.
    auto missing = wire;
    missing.erase("budgetMs");
    CHECK(!BotSettings::read(missing));
    auto extra = wire;
    extra["unexpected"] = true;
    CHECK(!BotSettings::read(extra));
    auto wrongBool = wire;
    wrongBool["enabled"] = 1;
    CHECK(!BotSettings::read(wrongBool));
    auto wrongInt = wire;
    wrongInt["maxPerRoom"] = "15";
    CHECK(!BotSettings::read(wrongInt));
    auto floatInt = wire;
    floatInt["maxGlobal"] = 128.0;
    CHECK(!BotSettings::read(floatInt));
    auto const rejectInt = [&wire](char const* key, int value) {
        auto copy = wire;
        copy[key] = value;
        CHECK(!BotSettings::read(copy));
    };
    rejectInt("maxPerRoom", 0);
    rejectInt("maxPerRoom", 33);
    rejectInt("maxGlobal", 0);
    rejectInt("maxGlobal", 241);
    auto expanded = wire;
    expanded["maxGlobal"] = 240;
    CHECK(BotSettings::read(expanded)->maxGlobal == 240);
    rejectInt("budgetMs", 0);
    rejectInt("budgetMs", 6);
    CHECK(!BotSettings::read(nlohmann::json::array()));

    // Disk upgrades fill missing keys, ignore unknown keys, but still reject bad values.
    auto const partial = nlohmann::json{{"enabled", false}, {"vendor", 13}};
    auto const disk = BotSettings::read(partial, true);
    CHECK(disk.has_value());
    CHECK(!disk->enabled);
    CHECK(disk->allowHostBots && disk->hideAnnouncements && disk->compactConsole && disk->navigation &&
          disk->stuckRecovery && disk->adaptiveLoad);
    CHECK_EQ(disk->maxPerRoom, 15);
    CHECK_EQ(disk->maxGlobal, 128);
    CHECK_EQ(disk->budgetMs, 2);
    CHECK(BotSettings::read(nlohmann::json::object(), true) == BotSettings{});
    CHECK(!BotSettings::read(nlohmann::json{{"maxPerRoom", 33}}, true));
    CHECK(!BotSettings::read(nlohmann::json{{"enabled", 1}}, true));
    CHECK(!BotSettings::read(nlohmann::json{{"budgetMs", 2.0}}, true));
    CHECK(!BotSettings::read(nlohmann::json::array(), true));
}

void botSettingsPersistenceAndCas() {
    TempDirGuard tmp("r12_admin_config");
    auto const path = tmp.path() / "config.json";
    nlohmann::json const original{{"extension", {{"vendor", 1}}}, {"nameTags", {{"vendor", 13}}},
                                  {"mapCovers", {{"allowHttp", true}, {"extra", "keep"}}}};
    CHECK(JsonStorage::writeJsonAtomic(path, original));

    ConfigManager mgr;
    std::string error;
    CHECK(mgr.load(path, &error));
    CHECK(error.empty());
    CHECK(mgr.get().botSettings == BotSettings{});
    CHECK(mgr.botSettingsRevision() > 0);
    CHECK(mgr.appearanceRevision() > 0);
    CHECK(JsonStorage::readJsonFile(path) == original);

    BotSettings desired;
    desired.enabled = false;
    desired.allowHostBots = false;
    desired.hideAnnouncements = false;
    desired.navigation = false;
    desired.maxPerRoom = 7;
    desired.maxGlobal = 64;
    desired.budgetMs = 3;
    auto const rev = mgr.botSettingsRevision();
    auto const appearanceBefore = mgr.appearanceRevision();
    CHECK(!mgr.setBotSettings(0, desired, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.botSettingsRevision(), rev);
    CHECK(mgr.setBotSettings(rev, desired, error));
    CHECK(error.empty());
    CHECK(mgr.get().botSettings == desired);
    CHECK_EQ(mgr.botSettingsRevision(), rev + 1);
    CHECK_EQ(mgr.appearanceRevision(), appearanceBefore);

    auto const changed = JsonStorage::readJsonFile(path).value();
    CHECK(changed.at("extension") == original.at("extension"));
    CHECK(changed.at("nameTags") == original.at("nameTags"));
    CHECK(changed.at("mapCovers") == original.at("mapCovers"));
    CHECK(!changed.contains("globalLobby"));
    auto const persisted = BotSettings::read(changed.at("botSettings"));
    CHECK(persisted.has_value() && *persisted == desired);

    // The previous revision is single-use, and invalid drafts never reach disk.
    auto const afterSave = mgr.botSettingsRevision();
    CHECK(!mgr.setBotSettings(rev, desired, error));
    CHECK(JsonStorage::readJsonFile(path).value() == changed);
    auto invalid = desired;
    invalid.maxPerRoom = 33;
    CHECK(!mgr.setBotSettings(afterSave, invalid, error));
    CHECK_EQ(mgr.botSettingsRevision(), afterSave);

    CHECK(mgr.reload(&error));
    CHECK(mgr.get().botSettings == desired);
    CHECK(mgr.get().nameTags == NameTagConfig{});
    auto const reloaded = mgr.botSettingsRevision();
    CHECK(reloaded > afterSave);

    // A concurrent disk edit is detected before writing.
    CHECK(JsonStorage::writeJsonAtomic(path, original));
    CHECK(!mgr.setBotSettings(reloaded, desired, error));
    CHECK(JsonStorage::readJsonFile(path) == original);

    // Out-of-range disk values fail the whole load without changing the in-memory generation.
    auto bad = original;
    bad["botSettings"] = {{"maxPerRoom", 33}};
    CHECK(JsonStorage::writeJsonAtomic(path, bad));
    CHECK(!mgr.reload(&error));
    CHECK_EQ(mgr.botSettingsRevision(), reloaded);
    CHECK(mgr.get().botSettings == desired);

    // Missing disk keys take defaults; unknown keys are preserved by the next patch.
    auto partial = original;
    partial["botSettings"] = {{"enabled", false}, {"vendor", 1}};
    CHECK(JsonStorage::writeJsonAtomic(path, partial));
    ConfigManager partialMgr;
    CHECK(partialMgr.load(path, &error));
    CHECK(!partialMgr.get().botSettings.enabled);
    CHECK_EQ(partialMgr.get().botSettings.maxPerRoom, 15);
    BotSettings restored;
    CHECK(partialMgr.setBotSettings(partialMgr.botSettingsRevision(), restored, error));
    auto const patched = JsonStorage::readJsonFile(path).value();
    auto const patchedSettings = BotSettings::read(patched.at("botSettings"), true);
    CHECK(patchedSettings.has_value() && *patchedSettings == restored);
    CHECK_EQ(patched.at("botSettings").at("vendor").get<int>(), 1);
    CHECK(patched.at("extension") == original.at("extension"));
}

void botAdminRequestContract() {
    auto const settings = botSettingsRequest(BotSettings{}, 7, "req-settings");
    CHECK(settings.has_value());
    CHECK(settings->at("op") == "set_bot_settings");
    CHECK(settings->at("requestId") == "req-settings");
    CHECK(settings->at("botSettingsRevision").is_number_unsigned());
    CHECK_EQ(settings->at("botSettingsRevision").get<std::uint64_t>(), std::uint64_t{7});
    CHECK(settings->at("botSettings").is_object());
    CHECK_EQ(settings->at("botSettings").size(), std::size_t{10});
    auto const roundTrip = BotSettings::read(settings->at("botSettings"));
    CHECK(roundTrip.has_value() && *roundTrip == BotSettings{});
    BotSettings invalid;
    invalid.budgetMs = 6;
    CHECK(!botSettingsRequest(invalid, 7, "req").has_value());
    CHECK(!botSettingsRequest(BotSettings{}, 0, "req").has_value());
    CHECK(!botSettingsRequest(BotSettings{}, 7, "").has_value());

    auto const inspectAll = botNavigationRequest("inspect", "", 9, "req-inspect");
    CHECK(inspectAll.has_value());
    CHECK(inspectAll->at("op") == "bot_navigation");
    CHECK(inspectAll->at("action") == "inspect");
    CHECK(inspectAll->at("templateId").is_string() && inspectAll->at("templateId").get<std::string>().empty());
    CHECK_EQ(inspectAll->at("botSettingsRevision").get<std::uint64_t>(), std::uint64_t{9});
    CHECK(botNavigationRequest("inspect", "tpl_a", 9, "req").has_value());
    CHECK(botNavigationRequest("rebuild", "tpl_a", 9, "req").has_value());
    CHECK(botNavigationRequest("clear", "tpl_a", 9, "req").has_value());
    CHECK(!botNavigationRequest("rebuild", "", 9, "req").has_value());
    CHECK(!botNavigationRequest("clear", "", 9, "req").has_value());
    CHECK(!botNavigationRequest("check", "tpl_a", 9, "req").has_value());
    CHECK(!botNavigationRequest("inspect", "tpl_a", 0, "req").has_value());
    CHECK(!botNavigationRequest("inspect", "tpl_a", 9, "").has_value());
    CHECK(botNavigationActionAllowed("inspect", ""));
    CHECK(botNavigationActionAllowed("inspect", "tpl_a"));
    CHECK(botNavigationActionAllowed("rebuild", "tpl_a"));
    CHECK(!botNavigationActionAllowed("rebuild", ""));
    CHECK(!botNavigationActionAllowed("clear", ""));
    CHECK(!botNavigationActionAllowed("other", "tpl_a"));
}

} // namespace r12_admin
