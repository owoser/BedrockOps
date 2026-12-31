// Include room/TeamUniformPolicy.h with test_core.cpp's other headers first.

void testR11TeamUniformEligibility() {
    using enum RoomState;
    TeamAppearanceConfig settings;
    auto desired = [&](RoomState state, TeamId team = TeamId::Red, bool alive = false, bool bot = false,
                       GameModeType mode = GameModeType::TeamDeathmatch, bool roomEnabled = true) {
        return team_uniform::desiredUniform(settings, roomEnabled, mode, state, team, alive, bot);
    };
    for (auto mode : {GameModeType::TeamDeathmatch, GameModeType::Domination, GameModeType::SearchAndDestroy}) {
        for (auto state : {Waiting, Preparing, Countdown}) {
            CHECK(desired(state, TeamId::Red, false, false, mode));
            CHECK(desired(state, TeamId::Blue, false, false, mode));
            CHECK(!desired(state, TeamId::None, false, false, mode));
        }
        CHECK(desired(InGame, TeamId::Red, true, false, mode));
        CHECK(desired(InGame, TeamId::Blue, true, true, mode));
        CHECK(!desired(InGame, TeamId::Blue, false, false, mode)); // Human death / fill-in staging / SND intermission.
        CHECK(!desired(InGame, TeamId::Blue, false, true, mode));  // Bot death / SND intermission.
    }
    for (auto state : {Unconfigured, Waiting, Preparing, Countdown, InGame, Ending, Maintenance}) {
        CHECK(!desired(state, TeamId::Spectator, true));
        CHECK(!desired(state, TeamId::Red, true, false, GameModeType::FreeForAll));
        CHECK(!desired(state, TeamId::Red, true, false, GameModeType::TeamDeathmatch, false));
    }
    for (auto state : {Unconfigured, Ending, Maintenance}) CHECK(!desired(state, TeamId::Red, true));
    settings.applyInWaitingRoom = false;
    for (auto state : {Waiting, Preparing, Countdown}) CHECK(!desired(state, TeamId::Blue, true));
    CHECK(desired(InGame, TeamId::Blue, true));
    settings.applyToBots = false;
    CHECK(!desired(InGame, TeamId::Blue, true, true));
    CHECK(desired(InGame, TeamId::Blue, true, false));
    settings.enabled = false;
    CHECK(!desired(InGame, TeamId::Blue, true));
}

void testR11TeamUniformStyleAndLiveColors() {
    using team_uniform::Uniform;
    TeamAppearanceConfig settings;
    auto desired = [&](TeamId team) {
        return team_uniform::desiredUniform(settings, true, GameModeType::Domination, RoomState::Waiting, team, false, false);
    };
    CHECK(desired(TeamId::Red) == (Uniform{0xCC2222u, 4}));
    CHECK(desired(TeamId::Blue) == (Uniform{0x2266EEu, 4}));
    auto const& items = team_uniform::kLeatherItems;
    CHECK_EQ(items[0], "minecraft:leather_helmet");
    CHECK_EQ(items[1], "minecraft:leather_chestplate");
    CHECK_EQ(items[2], "minecraft:leather_leggings");
    CHECK_EQ(items[3], "minecraft:leather_boots");
    settings.armorStyle = "helmet";
    settings.redColor = "#a1B2c3";
    settings.blueColor = "#000000";
    CHECK(desired(TeamId::Red) == (Uniform{0xA1B2C3u, 1}));
    CHECK(desired(TeamId::Blue) == (Uniform{0x000000u, 1}));
    settings.redColor = "#fFfFfF";
    CHECK(desired(TeamId::Red) == (Uniform{0xFFFFFFu, 1}));
    settings.redColor = "#12345";
    CHECK(!desired(TeamId::Red));
    settings.redColor = "#12345g";
    CHECK(!desired(TeamId::Red));
    settings.armorStyle = "invalid";
    CHECK(!desired(TeamId::Blue));
}
