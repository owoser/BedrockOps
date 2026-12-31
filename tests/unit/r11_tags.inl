// Include nametags/NameTagRules.h with the other test_core.cpp headers first.

void testR11NameTagRelationship() {
    using namespace gamemod_tacz::name_tags;
    Role const lobby{Scene::Lobby, Side::None, 0, {}};
    Role const red{Scene::Combat, Side::Red, 0, "arena"};
    Role const blue{Scene::Combat, Side::Blue, 0, "arena"};
    Role const spec{Scene::Spectating, Side::None, 0, "arena"};
    CHECK(classify(lobby, lobby, true) == Label::White);
    CHECK(classify(lobby, {Scene::Lobby, Side::None, 1, {}}, true) == Label::Hidden);
    CHECK(classify(lobby, {}, true) == Label::Hidden);
    CHECK(classify(lobby, red, true) == Label::Hidden);
    CHECK(classify(red, blue, true) == Label::Enemy);
    CHECK(classify(red, red, true) == Label::Teammate); // Roles, not actor identities.
    CHECK(classify(red, {Scene::Combat, Side::None, 0, "arena"}, true) == Label::Hidden);
    CHECK(classify(red, {Scene::Combat, Side::Blue, 0, "other"}, true) == Label::Hidden);
    CHECK(classify(red, {Scene::Combat, Side::Blue, 1, "arena"}, true) == Label::Hidden);
    CHECK(classify(red, {Scene::Excluded, Side::Red, 0, "arena"}, true) == Label::Hidden);
    CHECK(classify(spec, red, true) == Label::Red);
    CHECK(classify(spec, blue, true) == Label::Blue);
    CHECK(classify(red, spec, true) == Label::Hidden);
    CHECK(classify(spec, spec, true) == Label::Hidden);
    Role const waiting{Scene::Staging, Side::None, 0, "arena"};
    CHECK(classify(waiting, waiting, true) == Label::White);
    CHECK(classify(waiting, {Scene::Staging, Side::Red, 0, "arena"}, true) == Label::Red);
    CHECK(classify(waiting, {Scene::Staging, Side::Blue, 0, "arena"}, true) == Label::Blue);
    Role const waitingRed{Scene::Staging, Side::Red, 0, "arena"};
    Role const waitingBlue{Scene::Staging, Side::Blue, 0, "arena"};
    CHECK(classify(waitingRed, waitingRed, true) == Label::StagingTeammate);
    CHECK(classify(waitingRed, waitingBlue, true) == Label::StagingEnemy);
    CHECK(classify(waitingRed, waiting, true) == Label::White);
    CHECK(classify({Scene::Settlement, Side::Blue, 0, "arena"}, {Scene::Settlement, Side::Red, 0, "arena"}, true)
        == Label::Red);
    Role const ffa{Scene::Combat, Side::None, 0, "arena", true};
    CHECK(classify(ffa, ffa, true) == Label::Enemy);
    CHECK(classify(ffa, red, true) == Label::Hidden);
    Role bot = blue;
    bot.bot = true;
    CHECK(classify(red, bot, true) == Label::Enemy);
    CHECK(classify(red, bot, false) == Label::Hidden);
    CHECK(classify(bot, red, true) == Label::Hidden); // Simulated recipients have no client.
}

void testR11NameTagRevealWindow() {
    using namespace gamemod_tacz::name_tags;
    CHECK(revealUntil(10, 2.0) == 50);
    CHECK(revealUntil(10, 0.5) == 20);
    CHECK(revealUntil(10, 10.0) == 210);
    CHECK(revealUntil(10, std::numeric_limits<double>::quiet_NaN()) == 50);
    CHECK(revealUntil(std::numeric_limits<std::uint64_t>::max() - 2, 2.0) == std::numeric_limits<std::uint64_t>::max());
    CHECK(updateWindow(0, 10, 50, true, true, false) == 0);
    CHECK(updateWindow(0, 10, 50, true, false, true) == 0);
    CHECK(updateWindow(0, 10, 50, false, true, true) == 0);
    auto const aToB = updateWindow(0, 10, 50, true, true, true);
    auto const bToA = updateWindow(0, 10, 50, true, false, true);
    CHECK(aToB == 50 && bToA == 0);
    CHECK(revealEnemy(aToB, 12, true));
    CHECK(!revealEnemy(bToA, 12, true));
    CHECK(!revealEnemy(aToB, 12, false));
    CHECK(updateWindow(aToB, 12, 52, true, true, false) == 50); // Occlusion masks rather than clears.
    CHECK(revealEnemy(aToB, 49, true));
    CHECK(!revealEnemy(aToB, 50, true));
    CHECK(updateWindow(aToB, 50, 90, true, false, true) == 0);
    CHECK(updateWindow(aToB, 12, 52, true, true, true) == 52);
}
