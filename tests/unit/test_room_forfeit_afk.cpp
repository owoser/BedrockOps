#include "room/RoomTypes.h"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

using namespace gamemod_tacz;

void expect(bool condition, char const* message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

void testRoomPopulationByPhase() {
    for (auto state : {RoomState::Waiting, RoomState::Preparing, RoomState::Countdown}) {
        expect(roomPopulation(state, 2, 2, 0, 8) == RoomPopulation{2, 8, 0, true},
               "waiting players must see the planned AI allocation");
    }
    expect(roomPopulation(RoomState::InGame, 11, 3, 1, 10) == RoomPopulation{3, 8, 1, false},
           "live bots are counted independently of plans and spectators");
    expect(roomPopulation(RoomState::Ending, 0, 0, 1, 8) == RoomPopulation{0, 0, 1, false},
           "retired bots must not reappear during settlement");
    expect(roomPopulation(RoomState::InGame, 1, 1, 0, 4) != roomPopulation(RoomState::InGame, 1, 1, 1, 4),
           "spectating changes the published room snapshot");
}

void testRoomForfeitPreservesAiMatchesAndStopsWithoutHumans() {
    // A team may lose every human while its bots are still participating.
    expect(rosterForfeitKind(true, RosterPresence{4, 1, 2, 2}) == RosterForfeitKind::None,
           "remaining bots keep a humanless team in the match");
    expect(rosterForfeitKind(true, RosterPresence{2, 1, 1, 1}) == RosterForfeitKind::None,
           "one human against one bot remains competitive");

    // Spectators are not part of RosterPresence; an empty eligible roster must end.
    expect(rosterForfeitKind(true, RosterPresence{4, 0, 2, 2}) == RosterForfeitKind::NoHumans,
           "AI-only teams are aborted once the last real participant leaves");
    expect(rosterForfeitKind(true, RosterPresence{1, 1, 0, 1}) == RosterForfeitKind::RedTeamLeft,
           "a team with no human or AI participants forfeits");
    expect(rosterForfeitKind(true, RosterPresence{1, 1, 1, 0}) == RosterForfeitKind::BlueTeamLeft,
           "the other completely empty team forfeits symmetrically");

    expect(rosterForfeitKind(false, RosterPresence{4, 1, 0, 0}) == RosterForfeitKind::None,
           "FFA continues with one human and multiple bots");
    expect(rosterForfeitKind(false, RosterPresence{2, 2, 0, 0}) == RosterForfeitKind::None,
           "FFA continues while multiple humans remain");
    expect(rosterForfeitKind(false, RosterPresence{1, 1, 0, 0}) == RosterForfeitKind::OtherPlayersLeft,
           "FFA ends once only one competitor remains");
    expect(rosterForfeitKind(false, RosterPresence{3, 0, 0, 0}) == RosterForfeitKind::NoHumans,
           "FFA bots cannot keep scoring after all humans leave");
    expect(rosterForfeitKind(false, RosterPresence{0, 0, 0, 0}) == RosterForfeitKind::NoHumans,
           "spectating alone never keeps an active match alive");
}

void testRoomAfkWarningKickAndResetPolicy() {
    expect(isAfkEligible(true, true, false, true, false, false),
           "an alive participating human inside the match is AFK-tracked");
    expect(!isAfkEligible(false, true, false, true, false, false),
           "waiting, preparing and ending rooms never run AFK enforcement");
    expect(!isAfkEligible(true, true, true, true, false, false),
           "AI participants are excluded from AFK enforcement");
    expect(!isAfkEligible(true, true, false, true, false, true),
           "spectating players are excluded from AFK enforcement");
    expect(!isAfkEligible(true, true, false, false, false, false),
           "players waiting to respawn are excluded from AFK enforcement");
    expect(!isAfkEligible(true, true, false, true, true, false),
           "pending native respawn is also excluded from AFK enforcement");
    expect(!isAfkEligible(true, false, false, true, false, false),
           "ineligible teams are excluded from AFK enforcement");

    auto const beforeWarning = evaluateAfkIdle(true, true, true, afkTicksFromSeconds(74), 90, 15, AfkNoticeStage::None);
    expect(beforeWarning.action == AfkAction::None, "AFK warning waits until the configured lead time");

    auto const warning = evaluateAfkIdle(true, true, true, afkTicksFromSeconds(75), 90, 15, AfkNoticeStage::None);
    expect(warning.action == AfkAction::Warn && warning.remainingSec == 15,
           "AFK warning reports the exact remaining timeout");

    auto const duplicate = evaluateAfkIdle(true, true, true, afkTicksFromSeconds(76), 90, 15, AfkNoticeStage::Warned);
    expect(duplicate.action == AfkAction::None, "an AFK warning is emitted only once per idle period");

    auto const removed = evaluateAfkIdle(true, true, true, afkTicksFromSeconds(90), 90, 15, AfkNoticeStage::Warned);
    expect(removed.action == AfkAction::Remove, "auto-removal fires at the configured timeout");

    auto const reminder = evaluateAfkIdle(true, false, true, afkTicksFromSeconds(90), 90, 15, AfkNoticeStage::Warned);
    expect(reminder.action == AfkAction::ExpiredNotice,
           "with auto-removal disabled the timeout only emits an expiry reminder");
    auto const repeatedReminder = evaluateAfkIdle(true, false, true, afkTicksFromSeconds(91), 90, 15, AfkNoticeStage::Expired);
    expect(repeatedReminder.action == AfkAction::None, "the disabled-auto-removal reminder is not repeated");

    expect(evaluateAfkIdle(true, false, false, afkTicksFromSeconds(120), 90, 15, AfkNoticeStage::None).action == AfkAction::None,
           "disabling both warning and removal leaves the player in place");
    expect(evaluateAfkIdle(false, true, true, afkTicksFromSeconds(120), 90, 15, AfkNoticeStage::None).action == AfkAction::None,
           "the AFK check can be disabled globally");
    expect(evaluateAfkIdle(true, true, true, afkTicksFromSeconds(120), 0, 15, AfkNoticeStage::None).action == AfkAction::None,
           "a non-positive timeout disables the check");

    auto const clampedWarning = evaluateAfkIdle(true, true, true, 0, 15, 30, AfkNoticeStage::None);
    expect(clampedWarning.action == AfkAction::Warn && clampedWarning.remainingSec == 15,
           "warning lead time is clamped to the timeout");

    RoomPlayer member;
    member.lastActiveTick = 40;
    member.afkNoticeStage = AfkNoticeStage::Warned;
    member.hasActivityViewSample = true;
    resetPlayerAfkTracking(member, 500);
    expect(member.lastActiveTick == 500 && member.afkNoticeStage == AfkNoticeStage::None && !member.hasActivityViewSample,
           "real activity and configuration reloads reset the timer and notice stage");

    expect(!hasMeaningfulViewChange(45.f, 10.f, 45.4f, 10.5f),
           "sub-degree mouse noise does not bypass AFK detection");
    expect(hasMeaningfulViewChange(45.f, 10.f, 46.6f, 10.f),
           "a deliberate yaw turn counts as activity");
    expect(hasMeaningfulViewChange(45.f, 10.f, 45.f, 11.6f),
           "a deliberate pitch turn counts as activity");
    expect(hasMeaningfulViewChange(179.f, 0.f, -179.f, 0.f),
           "yaw activity handles the 180-degree wrap");
    expect(!hasMeaningfulViewChange(std::numeric_limits<float>::quiet_NaN(), 0.f, 10.f, 10.f),
           "invalid rotation samples never count as activity");
}
