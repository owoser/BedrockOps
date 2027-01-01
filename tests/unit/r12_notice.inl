// Include bot/notice/BotNotices.h with the other test_core.cpp headers first.

void testServerListPopulation() {
    using gamemod_tacz::botnotice::announcedPlayers;
    CHECK(announcedPlayers(11, 11, 8) == 3);
    CHECK(announcedPlayers(3, 3, 2) == 1);
    CHECK(announcedPlayers(2, 2, 2) == 0);
    CHECK(announcedPlayers(3, 11, 8) == 3);
    CHECK(announcedPlayers(3, 3, 4) == 3);
    CHECK(announcedPlayers(5, 5, 0) == 5);
    CHECK(announcedPlayers(6, 5, 2) == 6);
}

void testR12BotNoticeAnnouncementFilter() {
    using namespace gamemod_tacz::botnotice;
    struct Reset {
        ~Reset() {
            identityRegistry().clear();
            configure(Settings{});
        }
    } reset;
    identityRegistry().clear();
    configure(Settings{});

    CHECK(classifyAnnouncementKey("multiplayer.player.joined") == AnnouncementKind::Joined);
    CHECK(classifyAnnouncementKey("multiplayer.player.left") == AnnouncementKind::Left);
    CHECK(classifyAnnouncementKey("%multiplayer.player.joined") == AnnouncementKind::Joined);
    CHECK(classifyAnnouncementKey("\xC2\xA7" "amultiplayer.player.left") == AnnouncementKind::Left);
    CHECK(classifyAnnouncementKey("multiplayer.player.joined.renamed") == AnnouncementKind::None);
    CHECK(classifyAnnouncementKey("multiplayer.player.left ") == AnnouncementKind::None);
    CHECK(classifyAnnouncementKey("chat.type.text") == AnnouncementKind::None);
    CHECK(classifyAnnouncementKey("death.attack.player") == AnnouncementKind::None);
    CHECK(classifyAnnouncementKey("") == AnnouncementKind::None);

    std::array<std::string, 1> botName{"BedrockOpsBot1"};
    std::array<std::string, 1> realName{"Steve"};
    std::span<std::string const> botParams{botName};
    std::span<std::string const> realParams{realName};

    auto const joined = classifyTranslatedAnnouncement("multiplayer.player.joined", botParams);
    CHECK(joined.kind == AnnouncementKind::Joined);
    CHECK(joined.playerName == "BedrockOpsBot1");
    CHECK(!classifyTranslatedAnnouncement("multiplayer.player.joined", std::span<std::string const>{}));
    std::array<std::string, 2> twoParams{"BedrockOpsBot1", "extra"};
    CHECK(!classifyTranslatedAnnouncement("multiplayer.player.joined", std::span<std::string const>{twoParams}));
    std::array<std::string, 1> formattedName{"\xC2\xA7" "aBedrockOpsBot1"};
    auto const formatted = classifyTranslatedAnnouncement(
        "multiplayer.player.left", std::span<std::string const>{formattedName}
    );
    CHECK(formatted.kind == AnnouncementKind::Left);
    CHECK(formatted.playerName == "BedrockOpsBot1");

    CHECK(identityRegistry().beginCreate("BedrockOpsBot1"));
    CHECK(shouldSuppressTranslatedAnnouncement("multiplayer.player.joined", botParams, identityRegistry()));
    CHECK(shouldSuppressTranslatedAnnouncement("multiplayer.player.left", botParams, identityRegistry()));
    CHECK(shouldSuppressTranslatedAnnouncement(
        "multiplayer.player.joined", std::span<std::string const>{formattedName}, identityRegistry()
    ));
    CHECK(!shouldSuppressTranslatedAnnouncement("multiplayer.player.joined", realParams, identityRegistry()));
    CHECK(!shouldSuppressTranslatedAnnouncement("chat.type.text", botParams, identityRegistry()));
    CHECK(!shouldSuppressTranslatedAnnouncement("death.attack.player", botParams, identityRegistry()));
    CHECK(!shouldSuppressTranslatedAnnouncement("multiplayer.player.joined.renamed", botParams, identityRegistry()));
    std::array<std::string, 1> emptyName{""};
    CHECK(!shouldSuppressTranslatedAnnouncement(
        "multiplayer.player.joined", std::span<std::string const>{emptyName}, identityRegistry()
    ));
}

void testR12BotNoticeIdentityLifecycle() {
    using namespace gamemod_tacz::botnotice;
    struct Reset {
        ~Reset() { identityRegistry().clear(); }
    } reset;
    auto& registry = identityRegistry();
    registry.clear();

    CHECK(registry.beginCreate("BedrockOpsBot1"));
    CHECK(!registry.beginCreate("BedrockOpsBot1"));
    CHECK_EQ(registry.size(), std::size_t{1});
    CHECK_EQ(registry.count(IdentityRegistry::Phase::PendingCreate), std::size_t{1});
    CHECK(!registry.beginDisconnect("uuid-1"));
    CHECK(registry.ownsName("BedrockOpsBot1"));

    CHECK(registry.commitCreate("BedrockOpsBot1", "uuid-1"));
    CHECK(!registry.commitCreate("BedrockOpsBot1", "uuid-2"));
    CHECK(!registry.commitCreate("missing", "uuid-3"));
    CHECK_EQ(registry.count(IdentityRegistry::Phase::Active), std::size_t{1});
    CHECK(registry.ownsUuid("uuid-1"));
    CHECK(registry.registerBot("uuid-2", "BedrockOpsBot2"));
    CHECK(!registry.registerBot("uuid-2", "BedrockOpsBot3"));
    CHECK(!registry.registerBot("uuid-3", "BedrockOpsBot2"));

    CHECK(registry.beginDisconnect("uuid-1"));
    CHECK_EQ(registry.count(IdentityRegistry::Phase::Disconnecting), std::size_t{1});
    CHECK(registry.ownsName("BedrockOpsBot1"));
    CHECK(registry.endDisconnect("uuid-1"));
    CHECK(!registry.ownsUuid("uuid-1"));
    CHECK(!registry.ownsName("BedrockOpsBot1"));
    CHECK(!registry.endDisconnect("uuid-1"));
    CHECK(registry.forget("uuid-2"));
    CHECK(!registry.forget("uuid-2"));

    CHECK(registry.beginCreate("BedrockOpsBot3"));
    CHECK(registry.cancelCreate("BedrockOpsBot3"));
    CHECK(!registry.ownsName("BedrockOpsBot3"));
    CHECK(!registry.cancelCreate("BedrockOpsBot3"));
    CHECK(!registry.cancelCreate("uuid-2"));

    CHECK(registry.registerBot("uuid-4", "BedrockOpsBot4"));
    CHECK(registry.markReclaimOnDisconnect("uuid-4"));
    CHECK(registry.isReclaimMarked("uuid-4"));
    CHECK(registry.ownsName("BedrockOpsBot4")); // Still owned until the deferred reclaim tick.
    CHECK_EQ(registry.reclaimMarked(), std::size_t{1});
    CHECK(!registry.ownsUuid("uuid-4"));
    CHECK(!registry.isReclaimMarked("uuid-4"));
    CHECK(!registry.markReclaimOnDisconnect("unknown"));

    CHECK(registry.registerBot("uuid-5", "BedrockOpsBot5"));
    CHECK(registry.markReclaimOnDisconnect("uuid-5"));
    CHECK(registry.beginDisconnect("uuid-5"));
    CHECK_EQ(registry.reclaimMarked(), std::size_t{0}); // An explicit guard keeps ownership.
    CHECK(registry.ownsName("BedrockOpsBot5"));
    CHECK(registry.endDisconnect("uuid-5"));
    CHECK(!registry.ownsName("BedrockOpsBot5"));

    CHECK(!registry.registerBot("", "x"));
    CHECK(!registry.registerBot("u", ""));
    CHECK(!registry.ownsName(""));
    CHECK(!registry.ownsUuid(""));
    registry.clear();
    CHECK_EQ(registry.size(), std::size_t{0});
}

void testR12BotNoticeConsoleFilter() {
    using namespace gamemod_tacz::botnotice;
    struct Reset {
        ~Reset() { identityRegistry().clear(); }
    } reset;
    identityRegistry().clear();
    CHECK(identityRegistry().beginCreate("BedrockOpsBot7"));

    auto const connected = classifyBotLifecycleConsoleLine("Player connected: BedrockOpsBot7, xuid: 123456");
    CHECK(connected.kind == ConsoleBotLineKind::Connected);
    CHECK(connected.playerName == "BedrockOpsBot7");
    auto const disconnected = classifyBotLifecycleConsoleLine("Player disconnected: BedrockOpsBot7, xuid: 123456");
    CHECK(disconnected.kind == ConsoleBotLineKind::Disconnected);
    CHECK(disconnected.playerName == "BedrockOpsBot7");
    auto const spawned = classifyBotLifecycleConsoleLine("Player Spawned: Test Player xuid: 42, pfid: demo");
    CHECK(spawned.kind == ConsoleBotLineKind::Spawned);
    CHECK(spawned.playerName == "Test Player");
    auto const spawnedEmptyXuid = classifyBotLifecycleConsoleLine("Player Spawned: BedrockOpsBot7 xuid: , pfid: x");
    CHECK(spawnedEmptyXuid.kind == ConsoleBotLineKind::Spawned);
    CHECK(spawnedEmptyXuid.playerName == "BedrockOpsBot7");
    auto const connectedEmptyXuid = classifyBotLifecycleConsoleLine("Player connected: BedrockOpsBot7, xuid: ");
    CHECK(connectedEmptyXuid.kind == ConsoleBotLineKind::Connected);
    CHECK(connectedEmptyXuid.playerName == "BedrockOpsBot7");
    auto const connectedNoXuid = classifyBotLifecycleConsoleLine("Player connected: BedrockOpsBot7");
    CHECK(connectedNoXuid.kind == ConsoleBotLineKind::Connected);
    CHECK(connectedNoXuid.playerName == "BedrockOpsBot7");

    CHECK(shouldSuppressConsoleMessage(
        "Server", true, "Player connected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));
    CHECK(shouldSuppressConsoleMessage(
        "Server", true, "Player disconnected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));
    CHECK(shouldSuppressConsoleMessage(
        "Server", true, "Player Spawned: BedrockOpsBot7 xuid: 1, pfid: x", identityRegistry()
    ));
    CHECK(!shouldSuppressConsoleMessage(
        "Server", false, "Player connected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));
    CHECK(!shouldSuppressConsoleMessage(
        "BedrockOps", true, "Player connected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));
    CHECK(!shouldSuppressConsoleMessage("Server", true, "Player connected: Steve, xuid: 1", identityRegistry()));
    CHECK(!shouldSuppressConsoleMessage("Server", true, "Player connected: BedrockOpsBot70, xuid: 1", identityRegistry()));
    CHECK(!shouldSuppressConsoleMessage("Server", true, "Player connected: BedrockOpsBot7 joined", identityRegistry()));
    CHECK(!shouldSuppressConsoleMessage("Server", true, "Player connected: xBedrockOpsBot7, xuid: 1", identityRegistry()));
    CHECK(!shouldSuppressConsoleMessage("Server", true, "<BedrockOpsBot7> hello", identityRegistry()));
    CHECK(!shouldSuppressConsoleMessage("Server", true, "BedrockOpsBot7 was slain by Steve", identityRegistry()));
    CHECK(!shouldSuppressConsoleMessage(
        "Server", true, "Exception: Player connected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));

    CHECK(identityRegistry().commitCreate("BedrockOpsBot7", "uuid-7"));
    CHECK(identityRegistry().beginDisconnect("uuid-7"));
    CHECK(shouldSuppressConsoleMessage(
        "Server", true, "Player disconnected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));
    CHECK(identityRegistry().endDisconnect("uuid-7"));
    CHECK(!shouldSuppressConsoleMessage(
        "Server", true, "Player disconnected: BedrockOpsBot7, xuid: 1", identityRegistry()
    ));
}

void testR12BotNoticeGuardsAndSettings() {
    using namespace gamemod_tacz::botnotice;
    struct Reset {
        ~Reset() {
            identityRegistry().clear();
            configure(Settings{});
        }
    } reset;
    identityRegistry().clear();
    configure(Settings{});

    CHECK(hideVanillaJoinLeaveEnabled());
    CHECK(reduceConsoleServerInfoEnabled());
    CHECK(settings() == Settings{});
    configure(Settings{false, false});
    CHECK(!hideVanillaJoinLeaveEnabled());
    CHECK(!reduceConsoleServerInfoEnabled());
    configure(Settings{.hideVanillaJoinLeave = true, .reduceConsoleServerInfo = false});
    auto const current = settings();
    CHECK(current.hideVanillaJoinLeave);
    CHECK(!current.reduceConsoleServerInfo);
    configure(Settings{});
    CHECK(settings() == Settings{});

    {
        BotCreateGuard create{"BedrockOpsBot11"};
        CHECK(create.reserved());
        CHECK(!create.committed());
        CHECK(create.name() == "BedrockOpsBot11");
        CHECK(!create.commit(""));
        CHECK(create.reserved());
        CHECK(create.commit("uuid-11"));
        CHECK(create.committed());
        CHECK(!create.reserved());
        CHECK(identityRegistry().ownsUuid("uuid-11"));
        CHECK(!create.commit("uuid-11"));
        CHECK(!create.commit("uuid-12"));
    }
    CHECK(identityRegistry().ownsUuid("uuid-11")); // A committed bot stays active after the guard dies.

    {
        BotCreateGuard failed{"BedrockOpsBot12"};
        CHECK(failed.reserved());
    }
    CHECK(!identityRegistry().ownsName("BedrockOpsBot12"));

    {
        BotCreateGuard first{"BedrockOpsBot13"};
        {
            BotCreateGuard second{"BedrockOpsBot13"};
            CHECK(!second.reserved());
            CHECK(!second.commit("uuid-13"));
        }
        CHECK(identityRegistry().ownsName("BedrockOpsBot13"));
        CHECK(first.commit("uuid-13"));
    }

    std::array<std::string, 1> botName{"BedrockOpsBot11"};
    std::span<std::string const> botParams{botName};
    {
        BotDisconnectGuard guard{"uuid-11"};
        CHECK(guard.held());
        CHECK(guard.uuid() == "uuid-11");
        CHECK(identityRegistry().ownsName("BedrockOpsBot11"));
        CHECK(shouldSuppressTranslatedAnnouncement("multiplayer.player.left", botParams, identityRegistry()));
    }
    CHECK(!identityRegistry().ownsUuid("uuid-11"));
    CHECK(!identityRegistry().ownsName("BedrockOpsBot11"));
    {
        BotDisconnectGuard missing{"missing"};
        CHECK(!missing.held());
        missing.release();
    }

    {
        BotCreateGuard original{"BedrockOpsBot14"};
        BotCreateGuard moved{std::move(original)};
        CHECK(moved.reserved());
        CHECK(!original.reserved());
        CHECK(!original.commit("uuid-14"));
        CHECK(moved.commit("uuid-14"));
        BotDisconnectGuard held{"uuid-14"};
        BotDisconnectGuard movedHeld{std::move(held)};
        CHECK(!held.held());
        CHECK(movedHeld.held());
        movedHeld.release();
        CHECK(!identityRegistry().ownsUuid("uuid-14"));
    }

    CHECK(forgetBot("uuid-13"));
    CHECK_EQ(trackedBotCount(), std::size_t{0});
    CHECK(registerBot("uuid-15", "BedrockOpsBot15"));
    CHECK_EQ(trackedBotCount(), std::size_t{1});
    CHECK(!registerBot("uuid-15", "BedrockOpsBot16"));
    CHECK(!registerBot("uuid-16", "BedrockOpsBot15"));
    CHECK(forgetBot("uuid-15"));
    CHECK_EQ(trackedBotCount(), std::size_t{0});
    CHECK(!forgetBot("uuid-15"));
}
