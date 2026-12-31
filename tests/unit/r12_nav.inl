// R12 navigation pure-core tests. BotNavigation.h is not needed here; the facade
// (SDK/native calls) stays out of the L0 test translation unit.
#include "bot/navigation/NavCore.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace gamemod_tacz::botnav;

VoxelSnapshot r12FlatMap(int sx, int sz, std::vector<std::pair<int, int>> const& walls = {}) {
    VoxelSnapshot voxels;
    voxels.sizeX = static_cast<std::uint32_t>(sx);
    voxels.sizeY = 4;
    voxels.sizeZ = static_cast<std::uint32_t>(sz);
    voxels.solid.assign(static_cast<std::size_t>(voxels.volume()), 0);
    for (int x = 0; x < sx; ++x) {
        for (int z = 0; z < sz; ++z) {
            voxels.solid[voxels.index(x, 0, z)] = 1;
            bool const wall = std::find(walls.begin(), walls.end(), std::pair{x, z}) != walls.end();
            if (wall) {
                voxels.solid[voxels.index(x, 1, z)] = 1;
                voxels.solid[voxels.index(x, 2, z)] = 1;
            }
        }
    }
    return voxels;
}

RoomSpec r12Room(std::string id, int sizeX, int sizeZ) {
    RoomSpec spec;
    spec.roomId = std::move(id);
    spec.templateId = "tpl";
    spec.templateGeneration = 1;
    spec.dimension = 0;
    spec.origin = NavCell{0, 0, 0};
    spec.sizeX = static_cast<std::uint32_t>(sizeX);
    spec.sizeY = 4;
    spec.sizeZ = static_cast<std::uint32_t>(sizeZ);
    spec.spawns = {NavCell{0, 1, 0}};
    return spec;
}

bool r12UsesCell(WalkGraph const& graph, std::vector<std::uint32_t> const& nodes, NavCell cell) {
    return std::any_of(nodes.begin(), nodes.end(), [&](std::uint32_t node) { return graph.cellOf(node) == cell; });
}

} // namespace

void testR12NavGraphLayersAndAStar() {
    VoxelSnapshot voxels;
    voxels.sizeX = 6;
    voxels.sizeY = 5;
    voxels.sizeZ = 2;
    voxels.solid.assign(static_cast<std::size_t>(voxels.volume()), 0);
    for (int x = 0; x < 6; ++x) {
        for (int z = 0; z < 2; ++z) {
            voxels.solid[voxels.index(x, 0, z)] = 1;
            if (x >= 2) voxels.solid[voxels.index(x, 1, z)] = 1;
        }
    }
    auto graph = WalkGraph::build(voxels);
    CHECK(graph != nullptr);
    CHECK(graph->nodeCount() == 12u);
    CHECK(graph->layerCount() == 2u);
    CHECK(graph->regionCount() == 1u);
    CHECK(graph->edgeCount() > 0u);
    auto start = graph->nodeAt(NavCell{0, 1, 0});
    auto goal = graph->nodeAt(NavCell{5, 2, 0});
    CHECK(start.has_value() && goal.has_value());
    std::vector<std::uint32_t> blocked;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> traffic;
    PathResult path = graph->findPath(*start, *goal, blocked, traffic, 1000u);
    CHECK(path.status == PathStatus::Found);
    CHECK(path.nodes.size() == 6u);
    CHECK(graph->cellOf(path.nodes.front()) == (NavCell{0, 1, 0}));
    CHECK(graph->cellOf(path.nodes.back()) == (NavCell{5, 2, 0}));
    for (std::size_t i = 1; i < path.nodes.size(); ++i) {
        NavCell const a = graph->cellOf(path.nodes[i - 1]);
        NavCell const b = graph->cellOf(path.nodes[i]);
        CHECK(std::abs(a.x - b.x) + std::abs(a.z - b.z) == 1);
        CHECK(std::abs(a.y - b.y) <= 1);
    }
    auto stepA = graph->nodeAt(NavCell{2, 2, 0});
    auto stepB = graph->nodeAt(NavCell{2, 2, 1});
    CHECK(stepA.has_value() && stepB.has_value());
    blocked = {*stepA, *stepB};
    std::sort(blocked.begin(), blocked.end());
    CHECK(graph->findPath(*start, *goal, blocked, traffic, 1000u).status == PathStatus::Unreachable);
    blocked = {*goal};
    CHECK(graph->findPath(*start, *goal, blocked, traffic, 1000u).status == PathStatus::GoalBlocked);
    CHECK(graph->findPath(*start, *goal, {}, traffic, 1u).status == PathStatus::BudgetExceeded);
    CHECK(graph->findPath(9999u, *start, {}, traffic, 10u).status == PathStatus::Invalid);
    // Obstruction-only cells cannot support a new floor. The lower step needs
    // a third clear cell to stand up while ascending or descending.
    for (int z = 0; z < 2; ++z) voxels.solid[voxels.index(1, 3, z)] = 2;
    auto low = WalkGraph::build(voxels);
    CHECK(low->regionCount() == 2u);
    CHECK(!low->nodeAt({1, 4, 0}));
    CHECK(low->findPath(*low->nodeAt({0, 1, 0}), *low->nodeAt({5, 2, 0}), {}, {}, 1000u).status == PathStatus::Unreachable);
}

void testR12NavBoundedQueueAndStaleResults() {
    BoundedQueue<int> queue(2);
    CHECK(queue.capacity() == 2u);
    CHECK(queue.tryPush(1));
    CHECK(queue.tryPush(2));
    CHECK(!queue.tryPush(3));
    CHECK(queue.size() == 2u && !queue.hasSpace());
    int value = 0;
    CHECK(queue.tryPop(value) && value == 1);
    CHECK(queue.hasSpace());
    CHECK(queue.tryPush(3));
    CHECK(queue.tryPop(value) && value == 2);
    CHECK(queue.tryPop(value) && value == 3);
    CHECK(!queue.tryPop(value));
    queue.close();
    CHECK(!queue.tryPush(4));

    auto graph = WalkGraph::build(r12FlatMap(5, 5));
    NavTunables tune;
    tune.stuckWindowTicks = 4;
    tune.maxStuckAttempts = 1;
    NavModel model(tune);
    RoomSpec room = r12Room("r", 5, 5);
    room.goals = {NavCell{4, 1, 4}};
    CHECK(model.addRoom(room));
    CHECK(model.installTemplate("tpl", 1, graph));
    CHECK(model.requestMove("bot", "r", 42, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 10));
    auto job1 = model.beginJob("bot", 10);
    CHECK(job1.has_value());
    CHECK(job1->spawnTick == 42u && job1->roomEpoch == 0u && job1->templateGeneration == 1u);
    auto result1 = solveAStar(*job1);
    CHECK(result1.status == PathStatus::Found);
    CHECK(model.applyPathResult(result1, 20));
    CHECK(model.inspectBot("bot").phase == BotPhase::Moving);
    CHECK(model.stats().jobsApplied == 1u && model.stats().pathWaitCount == 1u
        && model.stats().pathWaitTotalMs == 500u);
    CHECK(!model.applyPathResult(result1, 21));
    CHECK(model.stats().jobsStaleRejected == 1u);

    CHECK(model.requestMove("bot2", "r", 7, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 30));
    auto job2 = model.beginJob("bot2", 30);
    CHECK(job2.has_value());
    auto staleToken = solveAStar(*job2);
    staleToken.spawnTick = 8;
    CHECK(!model.applyPathResult(staleToken, 31));
    CHECK(model.inspectBot("bot2").phase == BotPhase::WaitingPath);
    auto job3 = model.beginJob("bot2", 32);
    CHECK(job3.has_value());
    CHECK(model.applyPathResult(solveAStar(*job3), 33));
    CHECK(model.inspectBot("bot2").phase == BotPhase::Moving);

    CHECK(model.requestMove("bot2", "r", 7, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 34));
    auto job4 = model.beginJob("bot2", 34);
    CHECK(job4.has_value());
    auto oldLife = solveAStar(*job4);
    CHECK(model.requestMove("bot2", "r", 8, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 35));
    CHECK(!model.applyPathResult(oldLife, 36));

    CHECK(model.requestMove("bot2", "r", 9, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 40));
    auto job5 = model.beginJob("bot2", 40);
    CHECK(job5.has_value());
    auto result5 = solveAStar(*job5);
    CHECK(model.setRoomEpoch("r", 1));
    CHECK(!model.applyPathResult(result5, 41));
    CHECK(model.inspectRoom("r").epoch == 1u);

    CHECK(model.requestMove("bot", "r", 42, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 50));
    auto job6 = model.beginJob("bot", 50);
    CHECK(job6.has_value());
    auto result6 = solveAStar(*job6);
    model.clearTemplate("tpl");
    CHECK(!model.applyPathResult(result6, 51));
    CHECK(model.inspectBot("bot").phase == BotPhase::Failed);
    CHECK(model.inspectBot("bot").error == "template_cleared");
    CHECK(model.inspectRoom("r").invalidated);
    CHECK(model.pendingScanRequests().empty());
    CHECK(!model.roomReady("r"));
}

void testR12NavRoomLocalDynamicBlockers() {
    std::vector<std::pair<int, int>> walls;
    for (int z = 0; z < 5; ++z) {
        if (z != 2) walls.emplace_back(2, z);
    }
    auto graph = WalkGraph::build(r12FlatMap(5, 5, walls));
    CHECK(graph->nodeCount() == 21u);
    CHECK(graph->regionCount() == 1u);
    NavTunables tune;
    tune.stuckWindowTicks = 1000;
    NavModel model(tune);
    RoomSpec r1 = r12Room("r1", 5, 5);
    RoomSpec r2 = r12Room("r2", 5, 5);
    r2.origin = NavCell{30, 0, 30};
    r1.goals = {NavCell{4, 1, 2}};
    r2.goals = {NavCell{4, 1, 2}};
    CHECK(model.addRoom(r1));
    CHECK(model.addRoom(r2));
    CHECK(model.installTemplate("tpl", 1, graph));

    CHECK(model.requestMove("a", "r1", 1, NavCell{0, 1, 2}, NavCell{4, 1, 2}, 2.0f, 1));
    auto job = model.beginJob("a", 1);
    CHECK(job.has_value());
    auto result = solveAStar(*job);
    CHECK(result.status == PathStatus::Found);
    CHECK(model.setDynamicBlocked("r1", NavCell{2, 1, 2}, true));
    CHECK(!model.applyPathResult(result, 2));
    CHECK(model.inspectRoom("r1").dynamicBlocked == 1u);
    CHECK(model.inspectRoom("r2").dynamicBlocked == 0u);

    CHECK(model.requestMove("a", "r1", 1, NavCell{0, 1, 2}, NavCell{4, 1, 2}, 2.0f, 3));
    auto blockedJob = model.beginJob("a", 3);
    CHECK(blockedJob.has_value());
    auto blockedResult = solveAStar(*blockedJob);
    CHECK(blockedResult.status == PathStatus::Unreachable);
    CHECK(model.applyPathResult(blockedResult, 4));
    CHECK(model.inspectBot("a").phase == BotPhase::Failed);
    CHECK(model.inspectBot("a").error == "unreachable");
    CHECK(model.stats().jobsUnreachable == 1u);

    CHECK(model.requestMove("b", "r2", 2, NavCell{0, 1, 2}, NavCell{4, 1, 2}, 2.0f, 5));
    auto r2Job = model.beginJob("b", 5);
    CHECK(r2Job.has_value());
    auto r2Result = solveAStar(*r2Job);
    CHECK(r2Result.status == PathStatus::Found);
    CHECK(r2Result.nodes.size() == 5u);
    CHECK(model.applyPathResult(r2Result, 6));
    CHECK(model.inspectBot("b").phase == BotPhase::Moving);

    CHECK(model.clearDynamicBlocked("r1"));
    CHECK(model.requestMove("a", "r1", 1, NavCell{0, 1, 2}, NavCell{4, 1, 2}, 2.0f, 7));
    auto reopened = model.beginJob("a", 7);
    CHECK(reopened.has_value());
    CHECK(solveAStar(*reopened).status == PathStatus::Found);
    CHECK(!model.setDynamicBlocked("r1", NavCell{2, 1, 0}, true));
    CHECK(!model.setDynamicBlocked("missing", NavCell{0, 1, 0}, true));
}

void testR12NavMultiBotTrafficSplit() {
    std::vector<std::pair<int, int>> walls;
    for (int z = 0; z < 5; ++z) {
        if (z != 1 && z != 3) walls.emplace_back(2, z);
    }
    auto graph = WalkGraph::build(r12FlatMap(5, 5, walls));
    CHECK(graph->regionCount() == 1u);
    NavTunables tune;
    tune.stuckWindowTicks = 1000;
    NavModel model(tune);
    RoomSpec room = r12Room("r", 5, 5);
    room.goals = {NavCell{4, 1, 2}};
    CHECK(model.addRoom(room));
    CHECK(model.installTemplate("tpl", 1, graph));

    CHECK(model.requestMove("a", "r", 1, NavCell{0, 1, 2}, NavCell{4, 1, 2}, 2.0f, 1));
    auto jobA = model.beginJob("a", 1);
    CHECK(jobA.has_value());
    auto pathA = solveAStar(*jobA);
    CHECK(pathA.status == PathStatus::Found);
    CHECK(model.applyPathResult(pathA, 1));
    NavCell const upperDoor{2, 1, 1};
    NavCell const lowerDoor{2, 1, 3};
    bool const aUpper = r12UsesCell(*graph, pathA.nodes, upperDoor);
    bool const aLower = r12UsesCell(*graph, pathA.nodes, lowerDoor);
    CHECK(aUpper != aLower);

    CHECK(model.requestMove("b", "r", 2, NavCell{1, 1, 2}, NavCell{4, 1, 2}, 2.0f, 2));
    auto jobB = model.beginJob("b", 2);
    CHECK(jobB.has_value());
    CHECK(!jobB->traffic.empty());
    auto pathB = solveAStar(*jobB);
    CHECK(pathB.status == PathStatus::Found);
    bool const bUpper = r12UsesCell(*graph, pathB.nodes, upperDoor);
    bool const bLower = r12UsesCell(*graph, pathB.nodes, lowerDoor);
    CHECK(bUpper != bLower);
    CHECK(bUpper != aUpper);
    CHECK(model.applyPathResult(pathB, 2));
    CHECK(model.inspectBot("b").phase == BotPhase::Moving);
}

void testR12NavLocalYielding() {
    std::vector<std::pair<int, int>> walls;
    for (int x = 0; x <= 9; ++x) {
        for (int z = 0; z <= 1; ++z) {
            bool const walkable = z == 0 || (x == 6 && z == 1);
            if (!walkable) walls.emplace_back(x, z);
        }
    }
    auto graph = WalkGraph::build(r12FlatMap(10, 2, walls));
    CHECK(graph->nodeCount() == 11u);
    CHECK(graph->regionCount() == 1u);
    NavTunables tune;
    tune.stuckWindowTicks = 1000;
    tune.yieldTicks = 2;
    tune.deadlockTicks = 4;
    NavModel model(tune);
    RoomSpec room = r12Room("r", 10, 2);
    room.goals = {NavCell{9, 1, 0}, NavCell{0, 1, 0}};
    room.spawns = {NavCell{0, 1, 0}, NavCell{9, 1, 0}};
    CHECK(model.addRoom(room));
    CHECK(model.installTemplate("tpl", 1, graph));

    CHECK(model.requestMove("a", "r", 1, NavCell{0, 1, 0}, NavCell{9, 1, 0}, 2.0f, 1));
    auto jobA = model.beginJob("a", 1);
    CHECK(jobA.has_value());
    auto pathA = solveAStar(*jobA);
    CHECK(pathA.status == PathStatus::Found && pathA.nodes.size() == 10u);
    CHECK(model.applyPathResult(pathA, 1));
    CHECK(model.requestMove("b", "r", 2, NavCell{9, 1, 0}, NavCell{0, 1, 0}, 2.0f, 2));
    auto jobB = model.beginJob("b", 2);
    CHECK(jobB.has_value());
    auto pathB = solveAStar(*jobB);
    CHECK(pathB.status == PathStatus::Found && pathB.nodes.size() == 10u);
    CHECK(model.applyPathResult(pathB, 2));

    NavCell posA{0, 1, 0};
    NavCell posB{9, 1, 0};
    CHECK(model.updateBotPosition("a", posA, 2));
    CHECK(model.updateBotPosition("b", posB, 2));
    bool arrivedA = false;
    bool arrivedB = false;
    std::vector<std::string> const ids{"a", "b"};
    for (std::uint64_t tick = 3; tick <= 400 && !(arrivedA && arrivedB); ++tick) {
        std::vector<std::pair<std::string, BotDirective>> directives;
        for (auto const& id : ids) {
            BotSnapshot const snapshot = model.inspectBot(id);
            if (!snapshot.exists) continue;
            if (snapshot.phase == BotPhase::Arrived) {
                if (id == "a") arrivedA = true;
                else arrivedB = true;
                continue;
            }
            if (snapshot.phase != BotPhase::Moving && snapshot.phase != BotPhase::Yielding) continue;
            directives.emplace_back(id, model.stepBot(id, tick));
        }
        for (auto const& [id, directive] : directives) {
            if (directive.action != BotAction::Move) continue;
            NavCell const otherPos = id == "a" ? posB : posA;
            CHECK(!(directive.cell == otherPos));
            if (id == "a") posA = directive.cell;
            else posB = directive.cell;
        }
        CHECK(model.updateBotPosition("a", posA, tick));
        CHECK(model.updateBotPosition("b", posB, tick));
        for (auto const& id : ids) {
            for (int attempt = 0; attempt < 2; ++attempt) {
                auto job = model.beginJob(id, tick);
                if (!job) break;
                CHECK(model.applyPathResult(solveAStar(*job), tick));
            }
        }
    }
    CHECK(arrivedA && arrivedB);
    CHECK(posA == (NavCell{9, 1, 0}));
    CHECK(posB == (NavCell{0, 1, 0}));
    CHECK(model.inspectBot("a").phase == BotPhase::Arrived);
    CHECK(model.inspectBot("b").phase == BotPhase::Arrived);
    CHECK(model.stats().yieldEvents > 0u);
    CHECK(model.stats().arrivals == 2u);
}

void testR12NavStuckRecoveryAndConfigure() {
    auto graph = WalkGraph::build(r12FlatMap(5, 5));
    NavTunables tune;
    tune.stuckWindowTicks = 4;
    tune.maxStuckAttempts = 1;
    NavModel model(tune);
    RoomSpec room = r12Room("r", 5, 5);
    room.goals = {NavCell{4, 1, 4}};
    CHECK(model.addRoom(room));
    CHECK(model.installTemplate("tpl", 1, graph));

    CHECK(model.requestMove("slow", "r", 1, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 0));
    auto job = model.beginJob("slow", 0);
    CHECK(job.has_value());
    CHECK(model.applyPathResult(solveAStar(*job), 0));
    CHECK(model.inspectBot("slow").phase == BotPhase::Moving);
    CHECK(model.updateBotPosition("slow", NavCell{0, 1, 0}, 4));
    CHECK(model.stats().stuckEvents == 1u);
    CHECK(model.inspectBot("slow").phase == BotPhase::WaitingPath);
    auto retry = model.beginJob("slow", 4);
    CHECK(retry.has_value());
    CHECK(model.applyPathResult(solveAStar(*retry), 4));
    CHECK(model.inspectBot("slow").phase == BotPhase::Moving);
    CHECK(model.updateBotPosition("slow", NavCell{0, 1, 0}, 8));
    CHECK(model.stats().stuckEvents == 2u);
    auto failed = model.inspectBot("slow");
    CHECK(failed.phase == BotPhase::Failed && failed.error == "stuck");
    CHECK(model.stats().failed == 1u);
    CHECK(!model.beginJob("slow", 9).has_value());

    model.configure(false, false);
    CHECK(!model.tunables().stuckRecovery);
    CHECK(model.requestMove("hard", "r", 2, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 100));
    auto job2 = model.beginJob("hard", 100);
    CHECK(job2.has_value());
    CHECK(job2->maxExpansions == 4096u);
    CHECK(model.applyPathResult(solveAStar(*job2), 100));
    CHECK(model.updateBotPosition("hard", NavCell{0, 1, 0}, 140));
    CHECK(model.inspectBot("hard").phase == BotPhase::Failed);
    CHECK(model.stats().stuckEvents == 3u);

    model.configure(true, true);
    CHECK(model.tunables().reducedLoad && model.tunables().stuckRecovery);
    CHECK(model.tunables().maxExpansions == 1024u && model.tunables().lookahead == 4u);
    CHECK(model.requestMove("lite", "r", 3, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 2.0f, 200));
    auto job3 = model.beginJob("lite", 200);
    CHECK(job3.has_value());
    CHECK(job3->maxExpansions == 1024u);
}

void testR12NavTemplateSharingHotReloadAndDiagnostics() {
    std::vector<std::pair<int, int>> wideWalls;
    std::vector<std::pair<int, int>> narrowWalls;
    for (int z = 0; z < 6; ++z) {
        if (z != 1 && z != 2) wideWalls.emplace_back(3, z);
        if (z != 2) narrowWalls.emplace_back(3, z);
    }
    auto graph1 = WalkGraph::build(r12FlatMap(6, 6, wideWalls));
    auto graph2 = WalkGraph::build(r12FlatMap(6, 6, narrowWalls));
    CHECK(graph1->nodeCount() == 32u);
    CHECK(graph2->nodeCount() == 31u);
    CHECK(graph1->regionCount() == 1u && graph2->regionCount() == 1u);
    NavModel model;
    auto makeRoom = [](std::string id, std::uint64_t generation, NavCell origin) {
        RoomSpec spec;
        spec.roomId = std::move(id);
        spec.templateId = "tpl";
        spec.templateGeneration = generation;
        spec.origin = origin;
        spec.sizeX = 6;
        spec.sizeY = 4;
        spec.sizeZ = 6;
        spec.dimension = 0;
        spec.goals = {NavCell{5, 1, 2}, NavCell{5, 1, 0}, NavCell{5, 1, 5}};
        spec.spawns = {NavCell{0, 1, 2}, NavCell{0, 1, 0}, NavCell{0, 1, 5}, NavCell{1, 1, 1}};
        return spec;
    };
    CHECK(model.addRoom(makeRoom("r1", 1, NavCell{0, 0, 0})));
    CHECK(model.addRoom(makeRoom("r2", 1, NavCell{20, 0, 20})));
    CHECK(model.installTemplate("tpl", 1, graph1));
    auto info = model.inspectTemplate("tpl");
    CHECK(info.state == TemplateState::Ready && info.generation == 1u);
    CHECK(info.nodes == 32u && info.rooms == 2u && info.layers == 1u && info.regions == 1u);
    CHECK(info.spawns == 8u && info.goals == 6u && info.spawnGoalPairs == 24u && info.reachablePairs == 24u);
    CHECK(info.reachableGoals == 6u);
    auto room1 = model.inspectRoom("r1");
    CHECK(room1.templateReady && !room1.invalidated);
    CHECK(room1.goals.size() == 3u);
    CHECK(room1.goals[0].reachable && room1.goals[1].reachable && room1.goals[2].reachable);
    CHECK(room1.spawnGoalPairs == 12u && room1.reachablePairs == 12u);

    CHECK(model.setDynamicBlocked("r1", NavCell{5, 1, 2}, true));
    auto room1Blocked = model.inspectRoom("r1");
    CHECK(room1Blocked.goals[0].blocked && !room1Blocked.goals[0].reachable);
    CHECK(room1Blocked.goals[1].reachable && room1Blocked.goals[2].reachable);
    CHECK(room1Blocked.reachablePairs == 8u);
    CHECK(model.inspectTemplate("tpl").reachablePairs == 20u);
    CHECK(model.inspectTemplate("tpl").reachableGoals == 5u);
    CHECK(model.inspectRoom("r2").reachablePairs == 12u);

    CHECK(model.addRoom(makeRoom("r3", 2, NavCell{40, 0, 40})));
    CHECK(model.templateState("tpl", 2) == TemplateState::Collecting);
    CHECK(model.templateState("tpl", 1) == TemplateState::Ready);
    auto requests = model.pendingScanRequests();
    CHECK(requests.size() == 1u && requests[0].generation == 2u && requests[0].sampleRoomId == "r3");
    CHECK(model.setTemplateState("tpl", 2, TemplateState::Building));
    CHECK(model.installTemplate("tpl", 2, graph2));
    CHECK(model.inspectRoom("r1").nodes == 32u);
    auto room3 = model.inspectRoom("r3");
    CHECK(room3.nodes == 31u && room3.templateGeneration == 2u);
    CHECK(model.inspectTemplate("tpl").generation == 2u && model.inspectTemplate("tpl").nodes == 31u);
    CHECK(model.listTemplates().size() == 2u);
    CHECK(model.templateState("tpl", 1) == TemplateState::Ready);
    CHECK(model.templateState("tpl", 2) == TemplateState::Ready);

    CHECK(model.requestMove("u", "r3", 5, NavCell{0, 1, 2}, NavCell{5, 1, 2}, 2.0f, 1));
    auto oldJob = model.beginJob("u", 1);
    CHECK(oldJob.has_value());
    auto oldResult = solveAStar(*oldJob);
    model.clearTemplate("tpl");
    CHECK(!model.applyPathResult(oldResult, 2));
    CHECK(model.inspectRoom("r1").invalidated && model.inspectRoom("r3").invalidated);
    CHECK(model.inspectRoom("r3").templateState == TemplateState::Absent);
    CHECK(model.pendingScanRequests().empty());
    CHECK(model.inspectTemplate("tpl").state == TemplateState::Absent);
    auto invalidatedBot = model.inspectBot("u");
    CHECK(invalidatedBot.phase == BotPhase::Failed && invalidatedBot.error == "template_cleared");

    model.rebuildTemplate("tpl");
    CHECK(!model.inspectRoom("r1").invalidated);
    auto rebuildRequests = model.pendingScanRequests();
    CHECK(rebuildRequests.size() == 2u);
    CHECK(rebuildRequests[0].generation == 1u && rebuildRequests[0].sampleRoomId == "r1");
    CHECK(rebuildRequests[1].generation == 2u && rebuildRequests[1].sampleRoomId == "r3");
    CHECK(model.inspectBot("u").phase == BotPhase::WaitingPath);
    CHECK(model.installTemplate("tpl", 1, graph1));
    CHECK(model.removeRoom("r3"));
    CHECK(model.templateState("tpl", 2) == TemplateState::Absent);
}

void testR12NavLifecycleAndGoalResolution() {
    auto graph = WalkGraph::build(r12FlatMap(5, 5));
    NavTunables tune;
    tune.stuckWindowTicks = 1000;
    NavModel model(tune);
    RoomSpec room = r12Room("r", 5, 5);
    room.goals = {NavCell{4, 1, 4}};
    CHECK(model.addRoom(room));
    CHECK(model.installTemplate("tpl", 1, graph));

    CHECK(model.requestMove("b1", "r", 1, NavCell{0, 1, 0}, NavCell{4, 2, 4}, 1.5f, 10));
    auto job = model.beginJob("b1", 10);
    CHECK(job.has_value());
    CHECK(job->goalNode == *graph->nodeAt(NavCell{4, 1, 4}));
    auto result = solveAStar(*job);
    CHECK(result.status == PathStatus::Found && result.nodes.back() == job->goalNode);
    CHECK(model.applyPathResult(result, 11));
    CHECK(model.inspectBot("b1").phase == BotPhase::Moving);

    CHECK(model.requestMove("b2", "r", 2, NavCell{4, 1, 4}, NavCell{4, 1, 4}, 1.5f, 12));
    CHECK(!model.beginJob("b2", 12).has_value());
    auto arrived = model.inspectBot("b2");
    CHECK(arrived.phase == BotPhase::Arrived && model.stats().arrivals >= 1u);

    CHECK(model.requestMove("b3", "r", 3, NavCell{0, 1, 0}, NavCell{40, 1, 40}, 1.5f, 13));
    CHECK(!model.beginJob("b3", 13).has_value());
    auto unreachableGoal = model.inspectBot("b3");
    CHECK(unreachableGoal.phase == BotPhase::Failed && unreachableGoal.error == "goal_not_walkable");

    CHECK(model.requestMove("b4", "r", 4, NavCell{0, 1, 0}, NavCell{4, 1, 4}, 1.5f, 14));
    auto job4 = model.beginJob("b4", 14);
    CHECK(job4.has_value());
    model.stopBot("b4");
    CHECK(model.inspectBot("b4").phase == BotPhase::Idle);
    CHECK(!model.applyPathResult(solveAStar(*job4), 15));
    CHECK(!model.beginJob("b4", 16).has_value());
    model.forgetBot("b4");
    CHECK(!model.inspectBot("b4").exists);
    CHECK(model.botIds().size() == 3u);

    CHECK(model.setRoomEpoch("r", 7));
    CHECK(model.inspectRoom("r").epoch == 7u);
    std::uint64_t const revision = model.inspectRoom("r").revision;
    CHECK(model.setRoomEpoch("r", 7));
    CHECK(model.inspectRoom("r").revision == revision);
    CHECK(model.inspectBot("b1").phase == BotPhase::WaitingPath);
}
