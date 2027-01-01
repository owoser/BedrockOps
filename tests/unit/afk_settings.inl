namespace afk_settings_tests {
using namespace gamemod_tacz;
using gamemod_tacz::client::ui::afkSettingsRequest;

void afkSettingsWireContract() {
    AfkSettings const defaults;
    CHECK(defaults.enabled && defaults.kick && defaults.warn);
    CHECK_EQ(defaults.timeoutSec, 90);
    CHECK_EQ(defaults.warningSec, 15);
    CHECK(defaults.valid());

    auto const wire = nlohmann::json(defaults);
    CHECK_EQ(wire.size(), std::size_t{5});
    CHECK(wire.at("enabled").is_boolean());
    CHECK(wire.at("timeoutSec").is_number_integer());
    auto const parsed = AfkSettings::read(wire);
    CHECK(parsed.has_value() && *parsed == defaults);

    // Wire edits must be complete, correctly typed, in range and contain no extensions.
    auto missing = wire;
    missing.erase("kick");
    CHECK(!AfkSettings::read(missing));
    auto extra = wire;
    extra["unexpected"] = true;
    CHECK(!AfkSettings::read(extra));
    auto wrongBool = wire;
    wrongBool["warn"] = 1;
    CHECK(!AfkSettings::read(wrongBool));
    auto wrongInt = wire;
    wrongInt["timeoutSec"] = "90";
    CHECK(!AfkSettings::read(wrongInt));
    auto floatInt = wire;
    floatInt["timeoutSec"] = 90.0;
    CHECK(!AfkSettings::read(floatInt));
    auto const rejectInt = [&wire](char const* key, int value) {
        auto copy = wire;
        copy[key] = value;
        CHECK(!AfkSettings::read(copy));
    };
    rejectInt("timeoutSec", 14);
    rejectInt("timeoutSec", 601);
    rejectInt("warningSec", 0);
    rejectInt("warningSec", 601);

    auto boundary = wire;
    boundary["timeoutSec"] = 15;
    boundary["warningSec"] = 14;
    CHECK(AfkSettings::read(boundary).has_value());
    auto expanded = wire;
    expanded["timeoutSec"] = 600;
    expanded["warningSec"] = 599;
    CHECK(AfkSettings::read(expanded).has_value());
    auto equalWarning = wire;
    equalWarning["timeoutSec"] = 90;
    equalWarning["warningSec"] = 90;
    CHECK(!AfkSettings::read(equalWarning));
    equalWarning["warn"] = false;
    CHECK(AfkSettings::read(equalWarning).has_value());
    CHECK(!AfkSettings::read(nlohmann::json::array()));

    // Disk upgrades fill missing keys, ignore unknown keys, but still reject bad values.
    auto const partial = nlohmann::json{{"enabled", false}, {"vendor", 13}};
    auto const disk = AfkSettings::read(partial, true);
    CHECK(disk.has_value());
    CHECK(!disk->enabled);
    CHECK(disk->kick && disk->warn);
    CHECK_EQ(disk->timeoutSec, 90);
    CHECK_EQ(disk->warningSec, 15);
    CHECK(AfkSettings::read(nlohmann::json{{"warn", false}, {"timeoutSec", 15}, {"warningSec", 15}}, true)
              .has_value());
    CHECK(!AfkSettings::read(nlohmann::json{{"timeoutSec", 14}}, true));
    CHECK(!AfkSettings::read(nlohmann::json{{"warn", 1}}, true));
    CHECK(!AfkSettings::read(nlohmann::json{{"timeoutSec", 90.0}}, true));
    CHECK(!AfkSettings::read(nlohmann::json::array(), true));
}

void afkSettingsPersistenceAndCas() {
    TempDirGuard tmp("afk_settings_config");
    auto const path = tmp.path() / "config.json";
    nlohmann::json const original{{"extension", {{"vendor", 1}}}, {"nameTags", {{"vendor", 13}}},
                                  {"mapCovers", {{"allowHttp", true}, {"extra", "keep"}}}};
    CHECK(JsonStorage::writeJsonAtomic(path, original));

    ConfigManager mgr;
    std::string error;
    CHECK(mgr.load(path, &error));
    CHECK(error.empty());
    CHECK(mgr.get().afkSettings == AfkSettings{});
    CHECK(mgr.afkSettingsRevision() > 0);
    CHECK(JsonStorage::readJsonFile(path) == original);

    AfkSettings desired;
    desired.enabled = false;
    desired.kick = false;
    desired.timeoutSec = 120;
    desired.warn = true;
    desired.warningSec = 30;
    auto const rev = mgr.afkSettingsRevision();
    CHECK(!mgr.setAfkSettings(0, desired, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.afkSettingsRevision(), rev);
    CHECK(mgr.setAfkSettings(rev, desired, error));
    CHECK(error.empty());
    CHECK(mgr.get().afkSettings == desired);
    CHECK_EQ(mgr.afkSettingsRevision(), rev + 1);

    auto const changed = JsonStorage::readJsonFile(path).value();
    CHECK(changed.at("extension") == original.at("extension"));
    CHECK(changed.at("nameTags") == original.at("nameTags"));
    CHECK(changed.at("mapCovers") == original.at("mapCovers"));
    CHECK(!changed.contains("globalLobby"));
    auto const persisted = AfkSettings::read(changed.at("afkSettings"));
    CHECK(persisted.has_value() && *persisted == desired);

    // The previous revision is single-use, and invalid drafts never reach disk.
    auto const afterSave = mgr.afkSettingsRevision();
    CHECK(!mgr.setAfkSettings(rev, desired, error));
    CHECK(JsonStorage::readJsonFile(path).value() == changed);
    auto invalid = desired;
    invalid.timeoutSec = 30;
    invalid.warningSec = 30;
    CHECK(!mgr.setAfkSettings(afterSave, invalid, error));
    CHECK_EQ(mgr.afkSettingsRevision(), afterSave);

    CHECK(mgr.reload(&error));
    CHECK(mgr.get().afkSettings == desired);
    auto const reloaded = mgr.afkSettingsRevision();
    CHECK(reloaded > afterSave);

    // A concurrent disk edit is detected before writing.
    CHECK(JsonStorage::writeJsonAtomic(path, original));
    CHECK(!mgr.setAfkSettings(reloaded, desired, error));
    CHECK(JsonStorage::readJsonFile(path) == original);

    // Out-of-range disk values fail the whole load without changing the in-memory generation.
    auto bad = original;
    bad["afkSettings"] = {{"timeoutSec", 14}};
    CHECK(JsonStorage::writeJsonAtomic(path, bad));
    CHECK(!mgr.reload(&error));
    CHECK_EQ(mgr.afkSettingsRevision(), reloaded);
    CHECK(mgr.get().afkSettings == desired);

    // Missing disk keys take defaults; unknown keys are preserved by the next patch.
    auto partial = original;
    partial["afkSettings"] = {{"enabled", false}, {"vendor", 7}};
    CHECK(JsonStorage::writeJsonAtomic(path, partial));
    ConfigManager partialMgr;
    CHECK(partialMgr.load(path, &error));
    CHECK(!partialMgr.get().afkSettings.enabled);
    CHECK_EQ(partialMgr.get().afkSettings.timeoutSec, 90);
    AfkSettings restored;
    CHECK(partialMgr.setAfkSettings(partialMgr.afkSettingsRevision(), restored, error));
    auto const patched = JsonStorage::readJsonFile(path).value();
    auto const patchedSettings = AfkSettings::read(patched.at("afkSettings"), true);
    CHECK(patchedSettings.has_value() && *patchedSettings == restored);
    CHECK_EQ(patched.at("afkSettings").at("vendor").get<int>(), 7);
    CHECK(patched.at("extension") == original.at("extension"));
}

void afkAdminRequestContract() {
    auto const settings = afkSettingsRequest(AfkSettings{}, 7, "req-afk");
    CHECK(settings.has_value());
    CHECK(settings->at("op") == "set_afk_settings");
    CHECK(settings->at("requestId") == "req-afk");
    CHECK_EQ(settings->at("afkSettingsRevision").get<std::uint64_t>(), std::uint64_t{7});
    CHECK(settings->at("afkSettings").is_object());
    CHECK_EQ(settings->at("afkSettings").size(), std::size_t{5});
    auto const roundTrip = AfkSettings::read(settings->at("afkSettings"));
    CHECK(roundTrip.has_value() && *roundTrip == AfkSettings{});
    AfkSettings invalid;
    invalid.warningSec = invalid.timeoutSec;
    CHECK(!afkSettingsRequest(invalid, 7, "req").has_value());
    CHECK(!afkSettingsRequest(AfkSettings{}, 0, "req").has_value());
    CHECK(!afkSettingsRequest(AfkSettings{}, 7, "").has_value());
}

} // namespace afk_settings_tests
