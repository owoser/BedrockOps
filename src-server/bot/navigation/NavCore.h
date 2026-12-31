#pragma once

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gamemod_tacz::botnav {

inline constexpr std::uint32_t kInvalidNode = std::numeric_limits<std::uint32_t>::max();

struct NavCell {
    int x = 0;
    int y = 0;
    int z = 0;

    bool operator==(NavCell const&) const = default;
};

struct NavCellHash {
    std::size_t operator()(NavCell const& c) const noexcept {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) * 0x9E3779B1u;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.y)) * 0x85EBCA77u;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.z)) * 0xC2B2AE3Du;
        h ^= h >> 17;
        h *= 0x9E3779B97F4A7C15ull;
        return static_cast<std::size_t>(h ^ (h >> 29));
    }
};

enum class TemplateState : std::uint8_t { Absent, Collecting, Building, Ready, Failed };
enum class BotPhase : std::uint8_t { Idle, WaitingPath, Moving, Yielding, Arrived, Failed };
enum class PathStatus : std::uint8_t { Found, Unreachable, StartBlocked, GoalBlocked, BudgetExceeded, Invalid };
enum class BotAction : std::uint8_t { Move, Wait };

inline char const* toString(TemplateState state) {
    switch (state) {
    case TemplateState::Absent: return "absent";
    case TemplateState::Collecting: return "collecting";
    case TemplateState::Building: return "building";
    case TemplateState::Ready: return "ready";
    case TemplateState::Failed: return "failed";
    }
    return "unknown";
}

inline char const* toString(BotPhase phase) {
    switch (phase) {
    case BotPhase::Idle: return "idle";
    case BotPhase::WaitingPath: return "waiting";
    case BotPhase::Moving: return "moving";
    case BotPhase::Yielding: return "yielding";
    case BotPhase::Arrived: return "arrived";
    case BotPhase::Failed: return "failed";
    }
    return "unknown";
}

inline char const* toString(PathStatus status) {
    switch (status) {
    case PathStatus::Found: return "found";
    case PathStatus::Unreachable: return "unreachable";
    case PathStatus::StartBlocked: return "start_blocked";
    case PathStatus::GoalBlocked: return "goal_blocked";
    case PathStatus::BudgetExceeded: return "budget_exceeded";
    case PathStatus::Invalid: return "invalid";
    }
    return "unknown";
}

struct VoxelSnapshot {
    std::uint32_t sizeX = 0;
    std::uint32_t sizeY = 0;
    std::uint32_t sizeZ = 0;
    std::vector<std::uint8_t> solid;

    std::uint64_t volume() const {
        return static_cast<std::uint64_t>(sizeX) * static_cast<std::uint64_t>(sizeY) * static_cast<std::uint64_t>(sizeZ);
    }

    bool inBounds(int x, int y, int z) const {
        return x >= 0 && y >= 0 && z >= 0 && static_cast<std::uint32_t>(x) < sizeX
            && static_cast<std::uint32_t>(y) < sizeY && static_cast<std::uint32_t>(z) < sizeZ;
    }

    std::size_t index(int x, int y, int z) const {
        return (static_cast<std::size_t>(y) * sizeZ + static_cast<std::size_t>(z)) * sizeX + static_cast<std::size_t>(x);
    }

    // A narrow/tall collision or a fluid can block a column without providing
    // a safe standing surface. 0 = free, 1 = support, 2 = obstruction only.
    bool supports(int x, int y, int z) const {
        return inBounds(x, y, z) && !solid.empty() && solid[index(x, y, z)] == 1;
    }

    bool solidAt(int x, int y, int z) const {
        return inBounds(x, y, z) && !solid.empty() && solid[index(x, y, z)] != 0;
    }
};

struct PathResult {
    PathStatus status = PathStatus::Invalid;
    std::vector<std::uint32_t> nodes;
    std::uint32_t expanded = 0;
};

// Immutable walk graph built from one template-local voxel snapshot.
// Nodes are feet cells (floor below solid, feet and head free). Edges are
// horizontal steps with dy in {-1, 0, +1}, so multiple layers connect through stairs.
class WalkGraph {
public:
    static std::shared_ptr<WalkGraph> build(VoxelSnapshot const& voxels);

    std::uint32_t nodeCount() const { return static_cast<std::uint32_t>(cells_.size()); }
    std::uint32_t edgeCount() const { return edgeCount_; }
    std::uint32_t layerCount() const { return layerCount_; }
    std::uint32_t regionCount() const { return regionCount_; }
    bool empty() const { return cells_.empty(); }

    std::optional<std::uint32_t> nodeAt(NavCell cell) const {
        auto it = index_.find(cell);
        if (it == index_.end()) return std::nullopt;
        return it->second;
    }

    NavCell cellOf(std::uint32_t node) const { return cells_[node]; }

    std::span<std::uint32_t const> neighbors(std::uint32_t node) const {
        if (node >= cells_.size()) return {};
        return std::span<std::uint32_t const>{neighbors_}.subspan(offsets_[node], offsets_[node + 1] - offsets_[node]);
    }

    std::uint32_t regionOf(std::uint32_t node) const {
        if (node >= regions_.size()) return kInvalidNode;
        return regions_[node];
    }

    PathResult findPath(
        std::uint32_t start,
        std::uint32_t goal,
        std::vector<std::uint32_t> const& blockedSorted,
        std::vector<std::pair<std::uint32_t, std::uint32_t>> const& trafficSorted,
        std::uint32_t maxExpansions
    ) const;

private:
    std::vector<NavCell> cells_;
    std::unordered_map<NavCell, std::uint32_t, NavCellHash> index_;
    std::vector<std::uint32_t> offsets_;
    std::vector<std::uint32_t> neighbors_;
    std::vector<std::uint32_t> regions_;
    std::uint32_t layerCount_ = 0;
    std::uint32_t regionCount_ = 0;
    std::uint32_t edgeCount_ = 0;
};

inline std::shared_ptr<WalkGraph> WalkGraph::build(VoxelSnapshot const& voxels) {
    auto graph = std::make_shared<WalkGraph>();
    if (voxels.sizeX == 0 || voxels.sizeY == 0 || voxels.sizeZ == 0 || voxels.solid.size() != voxels.volume()) {
        return graph;
    }
    int const sx = static_cast<int>(voxels.sizeX);
    int const sy = static_cast<int>(voxels.sizeY);
    int const sz = static_cast<int>(voxels.sizeZ);
    for (int y = 1; y + 1 < sy; ++y) {
        for (int z = 0; z < sz; ++z) {
            for (int x = 0; x < sx; ++x) {
                if (!voxels.supports(x, y - 1, z) || voxels.solidAt(x, y, z) || voxels.solidAt(x, y + 1, z)) continue;
                std::uint32_t const id = static_cast<std::uint32_t>(graph->cells_.size());
                NavCell const cell{x, y, z};
                graph->cells_.push_back(cell);
                graph->index_.emplace(cell, id);
            }
        }
    }
    if (graph->cells_.empty()) return graph;

    int lastLayer = -1;
    for (auto const& cell : graph->cells_) {
        if (cell.y != lastLayer) {
            ++graph->layerCount_;
            lastLayer = cell.y;
        }
    }

    static constexpr int kDirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    graph->offsets_.reserve(graph->cells_.size() + 1);
    for (std::size_t i = 0; i < graph->cells_.size(); ++i) {
        NavCell const c = graph->cells_[i];
        graph->offsets_.push_back(static_cast<std::uint32_t>(graph->neighbors_.size()));
        for (auto const& d : kDirs) {
            for (int dy : {0, 1, -1}) {
                // A one-block step needs an extra head cell over the lower floor.
                if (dy > 0 && voxels.solidAt(c.x, c.y + 2, c.z)) continue;
                if (dy < 0 && voxels.solidAt(c.x + d[0], c.y + 1, c.z + d[1])) continue;
                auto it = graph->index_.find(NavCell{c.x + d[0], c.y + dy, c.z + d[1]});
                if (it != graph->index_.end()) graph->neighbors_.push_back(it->second);
            }
        }
    }
    graph->offsets_.push_back(static_cast<std::uint32_t>(graph->neighbors_.size()));
    graph->edgeCount_ = static_cast<std::uint32_t>(graph->neighbors_.size() / 2);

    graph->regions_.assign(graph->cells_.size(), kInvalidNode);
    std::vector<std::uint32_t> queue;
    for (std::size_t i = 0; i < graph->cells_.size(); ++i) {
        if (graph->regions_[i] != kInvalidNode) continue;
        std::uint32_t const region = graph->regionCount_++;
        queue.clear();
        queue.push_back(static_cast<std::uint32_t>(i));
        graph->regions_[i] = region;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            std::uint32_t const node = queue[head];
            for (std::uint32_t nb : graph->neighbors(node)) {
                if (graph->regions_[nb] == kInvalidNode) {
                    graph->regions_[nb] = region;
                    queue.push_back(nb);
                }
            }
        }
    }
    return graph;
}

inline PathResult WalkGraph::findPath(
    std::uint32_t start,
    std::uint32_t goal,
    std::vector<std::uint32_t> const& blockedSorted,
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const& trafficSorted,
    std::uint32_t maxExpansions
) const {
    PathResult result;
    if (start >= cells_.size() || goal >= cells_.size()) {
        result.status = PathStatus::Invalid;
        return result;
    }
    auto isBlocked = [&](std::uint32_t node) {
        return std::binary_search(blockedSorted.begin(), blockedSorted.end(), node);
    };
    auto extraCost = [&](std::uint32_t node) -> std::uint32_t {
        auto it = std::lower_bound(
            trafficSorted.begin(),
            trafficSorted.end(),
            node,
            [](std::pair<std::uint32_t, std::uint32_t> const& p, std::uint32_t value) { return p.first < value; }
        );
        if (it != trafficSorted.end() && it->first == node) return it->second;
        return 0;
    };
    if (start == goal && !isBlocked(goal)) {
        result.status = PathStatus::Found;
        result.nodes.push_back(start);
        return result;
    }
    if (isBlocked(goal)) {
        result.status = PathStatus::GoalBlocked;
        return result;
    }
    if (maxExpansions == 0) {
        result.status = PathStatus::BudgetExceeded;
        return result;
    }

    auto heuristic = [&](std::uint32_t node) -> std::uint32_t {
        NavCell const& a = cells_[node];
        NavCell const& b = cells_[goal];
        int const dx = std::abs(a.x - b.x);
        int const dy = std::abs(a.y - b.y);
        int const dz = std::abs(a.z - b.z);
        return static_cast<std::uint32_t>(std::max(dx + dz, dy));
    };

    struct OpenEntry {
        std::uint32_t node;
        std::uint32_t g;
        std::uint32_t h;
    };
    auto worse = [](OpenEntry const& a, OpenEntry const& b) {
        std::uint32_t const fa = a.g + a.h;
        std::uint32_t const fb = b.g + b.h;
        if (fa != fb) return fa > fb;
        if (a.h != b.h) return a.h > b.h;
        return a.node > b.node;
    };

    std::uint32_t const inf = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> dist(cells_.size(), inf);
    std::vector<std::uint32_t> parent(cells_.size(), kInvalidNode);
    std::vector<std::uint8_t> closed(cells_.size(), 0);
    std::vector<OpenEntry> heap;
    heap.reserve(64);
    dist[start] = 0;
    heap.push_back(OpenEntry{start, 0, heuristic(start)});

    while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end(), worse);
        OpenEntry const cur = heap.back();
        heap.pop_back();
        if (closed[cur.node]) continue;
        closed[cur.node] = 1;
        ++result.expanded;
        if (cur.node == goal) {
            std::vector<std::uint32_t> reversed;
            for (std::uint32_t v = goal; v != kInvalidNode; v = parent[v]) {
                reversed.push_back(v);
                if (v == start) break;
            }
            result.nodes.assign(reversed.rbegin(), reversed.rend());
            result.status = PathStatus::Found;
            return result;
        }
        if (result.expanded >= maxExpansions) {
            result.status = PathStatus::BudgetExceeded;
            return result;
        }
        for (std::uint32_t nb : neighbors(cur.node)) {
            if (closed[nb] || isBlocked(nb)) continue;
            std::uint64_t const candidate = static_cast<std::uint64_t>(cur.g) + 1u + extraCost(nb);
            std::uint32_t const nd = candidate >= inf ? inf : static_cast<std::uint32_t>(candidate);
            if (nd < dist[nb]) {
                dist[nb] = nd;
                parent[nb] = cur.node;
                heap.push_back(OpenEntry{nb, nd, heuristic(nb)});
                std::push_heap(heap.begin(), heap.end(), worse);
            }
        }
    }
    result.status = PathStatus::Unreachable;
    return result;
}

struct AStarJob {
    std::uint64_t jobId = 0;
    std::string roomId;
    std::string templateId;
    std::string uuid;
    std::uint64_t templateGeneration = 0;
    std::uint64_t roomEpoch = 0;
    std::uint64_t roomRevision = 0;
    std::uint64_t spawnTick = 0;
    std::uint64_t goalGeneration = 0;
    std::uint32_t startNode = kInvalidNode;
    std::uint32_t goalNode = kInvalidNode;
    std::uint32_t maxExpansions = 0;
    std::shared_ptr<const WalkGraph> graph;
    std::vector<std::uint32_t> blocked;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> traffic;
};

struct AStarResult {
    std::uint64_t jobId = 0;
    std::string roomId;
    std::string templateId;
    std::string uuid;
    std::uint64_t templateGeneration = 0;
    std::uint64_t roomEpoch = 0;
    std::uint64_t roomRevision = 0;
    std::uint64_t spawnTick = 0;
    std::uint64_t goalGeneration = 0;
    std::uint32_t startNode = kInvalidNode;
    PathStatus status = PathStatus::Invalid;
    std::vector<std::uint32_t> nodes;
    std::uint32_t expanded = 0;
};

inline AStarResult solveAStar(AStarJob const& job) {
    AStarResult result;
    result.jobId = job.jobId;
    result.roomId = job.roomId;
    result.templateId = job.templateId;
    result.uuid = job.uuid;
    result.templateGeneration = job.templateGeneration;
    result.roomEpoch = job.roomEpoch;
    result.roomRevision = job.roomRevision;
    result.spawnTick = job.spawnTick;
    result.goalGeneration = job.goalGeneration;
    result.startNode = job.startNode;
    if (!job.graph) {
        result.status = PathStatus::Invalid;
        return result;
    }
    PathResult path = job.graph->findPath(job.startNode, job.goalNode, job.blocked, job.traffic, job.maxExpansions);
    result.status = path.status;
    result.nodes = std::move(path.nodes);
    result.expanded = path.expanded;
    return result;
}

template <class T>
class BoundedQueue {
public:
    explicit BoundedQueue(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

    bool tryPush(T value) {
        std::lock_guard lock(mutex_);
        if (closed_ || queue_.size() >= capacity_) return false;
        queue_.push_back(std::move(value));
        notEmpty_.notify_one();
        return true;
    }

    bool tryPop(T& out) {
        std::lock_guard lock(mutex_);
        if (queue_.empty()) return false;
        out = std::move(queue_.front());
        queue_.pop_front();
        notFull_.notify_one();
        return true;
    }

    bool waitPop(T& out) {
        std::unique_lock lock(mutex_);
        notEmpty_.wait(lock, [this] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) return false;
        out = std::move(queue_.front());
        queue_.pop_front();
        notFull_.notify_one();
        return true;
    }

    bool waitPush(T value) {
        std::unique_lock lock(mutex_);
        notFull_.wait(lock, [this] { return closed_ || queue_.size() < capacity_; });
        if (closed_) return false;
        queue_.push_back(std::move(value));
        notEmpty_.notify_one();
        return true;
    }

    bool hasSpace() const {
        std::lock_guard lock(mutex_);
        return !closed_ && queue_.size() < capacity_;
    }

    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }

    std::size_t capacity() const { return capacity_; }

    void close() {
        std::lock_guard lock(mutex_);
        closed_ = true;
        notEmpty_.notify_all();
        notFull_.notify_all();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable notEmpty_;
    std::condition_variable notFull_;
    std::deque<T> queue_;
    std::size_t capacity_;
    bool closed_ = false;
};

struct NavTunables {
    std::uint32_t maxExpansions = 4096;
    std::uint32_t maxStuckAttempts = 2;
    std::uint64_t stuckWindowTicks = 40;
    std::uint64_t yieldTicks = 8;
    std::uint64_t deadlockTicks = 40;
    std::uint32_t lookahead = 8;
    std::uint32_t trafficNextPenalty = 16;
    std::uint32_t trafficNearPenalty = 6;
    std::uint32_t trafficFarPenalty = 2;
    std::uint32_t trafficOccupiedPenalty = 32;
    std::uint32_t trafficGoalPenalty = 4;
    std::uint32_t nearestNodeRadius = 2;
    bool stuckRecovery = true;
    bool reducedLoad = false;
};

struct RoomSpec {
    std::string roomId;
    std::string templateId;
    std::uint64_t templateGeneration = 0;
    std::uint64_t epoch = 0;
    int dimension = 0;
    NavCell origin{};
    std::uint32_t sizeX = 0;
    std::uint32_t sizeY = 0;
    std::uint32_t sizeZ = 0;
    std::vector<NavCell> goals;
    std::vector<NavCell> spawns;
};

struct GoalInfo {
    std::uint32_t index = 0;
    bool valid = false;
    bool reachable = false;
    bool blocked = false;
    std::uint32_t region = 0;
};

struct TemplateInfo {
    std::string templateId;
    std::uint64_t generation = 0;
    TemplateState state = TemplateState::Absent;
    std::uint32_t nodes = 0;
    std::uint32_t edges = 0;
    std::uint32_t layers = 0;
    std::uint32_t regions = 0;
    std::uint32_t rooms = 0;
    std::uint32_t pendingJobs = 0;
    std::uint32_t goals = 0;
    std::uint32_t reachableGoals = 0;
    std::uint32_t spawns = 0;
    std::uint32_t spawnGoalPairs = 0;
    std::uint32_t reachablePairs = 0;
    std::string error;
};

struct RoomInfo {
    std::string roomId;
    std::string templateId;
    std::uint64_t templateGeneration = 0;
    std::uint64_t epoch = 0;
    std::uint64_t revision = 0;
    TemplateState templateState = TemplateState::Absent;
    bool templateReady = false;
    bool invalidated = false;
    bool hasSpawns = false;
    int dimension = 0;
    NavCell origin{};
    std::uint32_t nodes = 0;
    std::uint32_t edges = 0;
    std::uint32_t regions = 0;
    std::uint32_t dynamicBlocked = 0;
    std::uint32_t bots = 0;
    std::uint32_t moving = 0;
    std::uint32_t waiting = 0;
    std::uint32_t arrived = 0;
    std::uint32_t failed = 0;
    std::uint32_t spawns = 0;
    std::uint32_t spawnGoalPairs = 0;
    std::uint32_t reachablePairs = 0;
    std::vector<GoalInfo> goals;
};

struct TemplateScanRequest {
    std::string templateId;
    std::uint64_t generation = 0;
    std::string sampleRoomId;
    int dimension = 0;
    NavCell origin{};
    std::uint32_t sizeX = 0;
    std::uint32_t sizeY = 0;
    std::uint32_t sizeZ = 0;
};

struct NavigationStats {
    std::uint32_t templateCache = 0;
    std::uint32_t templatesReady = 0;
    std::uint32_t rooms = 0;
    std::uint32_t bots = 0;
    std::uint32_t moving = 0;
    std::uint32_t waiting = 0;
    std::uint32_t arrived = 0;
    std::uint32_t failed = 0;
    std::uint32_t queuedJobs = 0;
    std::uint32_t queuedResults = 0;
    std::uint32_t activeJobs = 0;
    std::uint64_t jobsSubmitted = 0;
    std::uint64_t jobsApplied = 0;
    std::uint64_t jobsStaleRejected = 0;
    std::uint64_t jobsUnreachable = 0;
    std::uint64_t jobsBudget = 0;
    std::uint64_t jobsFailed = 0;
    std::uint64_t pathWaitCount = 0;
    std::uint64_t pathWaitTotalMs = 0;
    std::uint64_t pathWaitMaxMs = 0;
    std::uint64_t arrivals = 0;
    std::uint64_t stuckEvents = 0;
    std::uint64_t yieldEvents = 0;
    std::uint64_t deadlocksBroken = 0;
    std::uint64_t nativeNavCalls = 0;
    std::uint64_t nativeNavFailures = 0;
    std::uint64_t nativeStopCalls = 0;
    std::uint64_t nativeWaypointFallbacks = 0;
    std::uint64_t nativeFallbackCalls = 0;
    std::uint64_t nativeResolutionFailures = 0;
};

struct BotDirective {
    BotAction action = BotAction::Wait;
    std::uint32_t node = kInvalidNode;
    NavCell cell{};
};

struct BotSnapshot {
    bool exists = false;
    std::string uuid;
    std::string roomId;
    std::uint64_t spawnTick = 0;
    std::uint64_t generation = 0;
    std::uint64_t requestTick = 0;
    BotPhase phase = BotPhase::Idle;
    NavCell cell{};
    NavCell goalCell{};
    std::uint32_t node = kInvalidNode;
    float speed = 0.0f;
    std::string error;
};

class NavModel {
public:
    explicit NavModel(NavTunables tunables = {});

    void configure(bool stuckRecovery, bool reducedLoad);
    NavTunables const& tunables() const { return tunables_; }

    bool addRoom(RoomSpec const& spec, std::string* error = nullptr);
    bool removeRoom(std::string_view roomId);
    bool roomExists(std::string_view roomId) const;
    bool roomReady(std::string_view roomId) const;
    bool roomInvalidated(std::string_view roomId) const;
    bool setRoomEpoch(std::string_view roomId, std::uint64_t epoch);
    bool setDynamicBlocked(std::string_view roomId, NavCell localCell, bool blocked);
    bool clearDynamicBlocked(std::string_view roomId);

    bool installTemplate(
        std::string_view templateId,
        std::uint64_t generation,
        std::shared_ptr<const WalkGraph> graph,
        std::string* error = nullptr
    );
    bool setTemplateState(
        std::string_view templateId,
        std::uint64_t generation,
        TemplateState state,
        std::string error = {}
    );
    TemplateState templateState(std::string_view templateId, std::uint64_t generation) const;
    void clearTemplate(std::string_view templateId);
    void rebuildTemplate(std::string_view templateId);
    std::vector<TemplateScanRequest> pendingScanRequests() const;
    std::uint32_t roomsForTemplate(std::string_view templateId, std::uint64_t generation) const;
    bool dropTemplate(std::string_view templateId, std::uint64_t generation);
    std::vector<std::pair<std::string, std::uint64_t>> readyTemplates() const;

    bool requestMove(
        std::string_view uuid,
        std::string_view roomId,
        std::uint64_t spawnTick,
        NavCell startCell,
        NavCell goalCell,
        float speed,
        std::uint64_t tick,
        std::string* error = nullptr
    );
    void stopBot(std::string_view uuid);
    void forgetBot(std::string_view uuid);
    void failBot(std::string_view uuid, std::string_view reason);
    bool updateBotPosition(std::string_view uuid, NavCell cell, std::uint64_t tick);
    std::optional<AStarJob> beginJob(std::string_view uuid, std::uint64_t tick);
    bool cancelJob(std::uint64_t jobId);
    bool applyPathResult(AStarResult const& result, std::uint64_t tick);
    BotDirective stepBot(std::string_view uuid, std::uint64_t tick);
    BotSnapshot inspectBot(std::string_view uuid) const;
    std::vector<std::string> botIds() const;
    // A short-lived index rebuilt once per tick, not a full scan per room.
    using Waiting = std::unordered_map<std::string, std::vector<std::string>>;
    Waiting waitingByRoom() const {
        Waiting out;
        for (auto const& [id, bot] : bots_) {
            if (bot.phase == BotPhase::WaitingPath && !bot.inFlightJobId) out[bot.roomId].push_back(id);
        }
        return out;
    }
    std::uint32_t activeJobCount() const { return static_cast<std::uint32_t>(activeJobs_.size()); }

    TemplateInfo inspectTemplate(std::string_view templateId) const;
    std::vector<TemplateInfo> listTemplates() const;
    RoomInfo inspectRoom(std::string_view roomId) const;
    std::vector<RoomInfo> listRooms() const;
    NavigationStats stats() const;

private:
    struct TemplateSlot {
        std::string templateId;
        std::uint64_t generation = 0;
        TemplateState state = TemplateState::Absent;
        std::uint32_t sizeX = 0;
        std::uint32_t sizeY = 0;
        std::uint32_t sizeZ = 0;
        std::shared_ptr<const WalkGraph> graph;
        std::string error;
    };
    struct Room {
        RoomSpec spec;
        // Actor IDs only: no borrowed game pointer and no invalid iterators on rehash.
        std::vector<std::string> members;
        std::unordered_set<std::uint32_t> dynamicBlocked;
        std::uint64_t revision = 0;
        std::uint32_t inFlightJobs = 0;
        std::uint64_t lastSeenTick = 0;
        bool invalidated = false;
    };
    struct Bot {
        std::string uuid;
        std::string roomId;
        std::uint64_t spawnTick = 0;
        std::uint64_t generation = 0;
        std::uint64_t requestTick = 0;
        std::uint64_t pathRequestTick = 0;
        std::uint64_t lastProgressTick = 0;
        std::uint64_t yieldUntilTick = 0;
        NavCell cell{};
        NavCell goalCell{};
        std::uint32_t node = kInvalidNode;
        std::uint32_t goalNode = kInvalidNode;
        std::uint64_t inFlightJobId = 0;
        std::uint32_t inFlightStartNode = kInvalidNode;
        std::uint32_t pathIndex = 0;
        std::uint32_t yieldNode = kInvalidNode;
        std::uint32_t blockedTicks = 0;
        std::uint32_t stuckAttempts = 0;
        float speed = 0.0f;
        BotPhase phase = BotPhase::Idle;
        bool needsReplanAfterYield = false;
        std::vector<std::uint32_t> path;
        std::string lastError;
    };
    struct ActiveJob {
        std::string roomId;
        std::string templateId;
        std::uint64_t templateGeneration = 0;
        std::string uuid;
    };

    TemplateSlot const* slotFor(std::string_view templateId, std::uint64_t generation) const;
    TemplateSlot* slotFor(std::string_view templateId, std::uint64_t generation);
    WalkGraph const* readyGraph(Room const& room) const;
    std::uint32_t resolveNode(WalkGraph const& graph, NavCell cell, std::uint32_t radius) const;
    void cancelInFlight(Bot& bot);
    void failBotInternal(Bot& bot, std::string_view reason);
    void resetBotForTemplate(Bot& bot, std::uint64_t tick, bool clearError);
    std::vector<Bot*> botsInRoom(std::string_view roomId, std::string_view exclude = {});
    std::vector<Bot const*> botsInRoom(std::string_view roomId, std::string_view exclude = {}) const;
    static bool outranks(Bot const& a, Bot const& b);
    static std::uint32_t nextClaimNode(Bot const& bot);
    std::uint32_t chooseYieldNode(Bot const& bot, Room const& room, WalkGraph const& graph, std::uint32_t nextNode) const;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> trafficFor(Room const& room, std::string_view excludeUuid) const;
    BotDirective movingDirective(Bot& bot, Room& room, WalkGraph const& graph, std::uint64_t tick);
    TemplateInfo templateInfoFor(TemplateSlot const& slot) const;
    RoomInfo roomInfoFor(Room const& room) const;

    NavTunables tunables_;
    std::unordered_map<std::string, TemplateSlot> templates_;
    std::unordered_map<std::string, Room> rooms_;
    std::unordered_map<std::string, Bot> bots_;
    std::unordered_map<std::uint64_t, ActiveJob> activeJobs_;
    std::uint64_t nextJobId_ = 0;
    NavigationStats stats_;
};

inline NavModel::NavModel(NavTunables tunables) : tunables_(tunables) {}

inline void NavModel::configure(bool stuckRecovery, bool reducedLoad) {
    tunables_.stuckRecovery = stuckRecovery;
    tunables_.reducedLoad = reducedLoad;
    if (reducedLoad) {
        tunables_.maxExpansions = 1024;
        tunables_.maxStuckAttempts = 1;
        tunables_.stuckWindowTicks = 60;
        tunables_.lookahead = 4;
        tunables_.trafficNextPenalty = 12;
        tunables_.trafficNearPenalty = 4;
        tunables_.trafficFarPenalty = 1;
    } else {
        tunables_.maxExpansions = 4096;
        tunables_.maxStuckAttempts = 2;
        tunables_.stuckWindowTicks = 40;
        tunables_.lookahead = 8;
        tunables_.trafficNextPenalty = 16;
        tunables_.trafficNearPenalty = 6;
        tunables_.trafficFarPenalty = 2;
    }
}

inline NavModel::TemplateSlot const* NavModel::slotFor(std::string_view templateId, std::uint64_t generation) const {
    for (auto const& [key, slot] : templates_) {
        (void)key;
        if (slot.templateId == templateId && slot.generation == generation) return &slot;
    }
    return nullptr;
}

inline NavModel::TemplateSlot* NavModel::slotFor(std::string_view templateId, std::uint64_t generation) {
    for (auto& [key, slot] : templates_) {
        (void)key;
        if (slot.templateId == templateId && slot.generation == generation) return &slot;
    }
    return nullptr;
}

inline WalkGraph const* NavModel::readyGraph(Room const& room) const {
    if (room.invalidated) return nullptr;
    TemplateSlot const* slot = slotFor(room.spec.templateId, room.spec.templateGeneration);
    if (!slot || slot->state != TemplateState::Ready || !slot->graph) return nullptr;
    return slot->graph.get();
}

inline std::uint32_t NavModel::resolveNode(WalkGraph const& graph, NavCell cell, std::uint32_t radius) const {
    if (auto exact = graph.nodeAt(cell)) return *exact;
    std::uint32_t best = kInvalidNode;
    int bestDistance = std::numeric_limits<int>::max();
    int const r = static_cast<int>(radius);
    for (int dy = -r; dy <= r; ++dy) {
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                NavCell const probe{cell.x + dx, cell.y + dy, cell.z + dz};
                auto node = graph.nodeAt(probe);
                if (!node) continue;
                int const distance = dx * dx + dy * dy + dz * dz;
                if (distance < bestDistance || (distance == bestDistance && *node < best)) {
                    bestDistance = distance;
                    best = *node;
                }
            }
        }
    }
    return best;
}

inline void NavModel::cancelInFlight(Bot& bot) {
    if (bot.inFlightJobId == 0) return;
    auto it = activeJobs_.find(bot.inFlightJobId);
    if (it != activeJobs_.end()) {
        auto rit = rooms_.find(it->second.roomId);
        if (rit != rooms_.end() && rit->second.inFlightJobs > 0) --rit->second.inFlightJobs;
        activeJobs_.erase(it);
    }
    bot.inFlightJobId = 0;
    bot.inFlightStartNode = kInvalidNode;
}

inline void NavModel::failBotInternal(Bot& bot, std::string_view reason) {
    cancelInFlight(bot);
    bot.phase = BotPhase::Failed;
    bot.path.clear();
    bot.pathIndex = 0;
    bot.blockedTicks = 0;
    bot.stuckAttempts = 0;
    bot.needsReplanAfterYield = false;
    bot.yieldUntilTick = 0;
    bot.yieldNode = kInvalidNode;
    bot.lastError = std::string(reason);
}

inline void NavModel::resetBotForTemplate(Bot& bot, std::uint64_t tick, bool clearError) {
    cancelInFlight(bot);
    bot.path.clear();
    bot.pathIndex = 0;
    bot.blockedTicks = 0;
    bot.stuckAttempts = 0;
    bot.needsReplanAfterYield = false;
    bot.yieldUntilTick = 0;
    bot.yieldNode = kInvalidNode;
    bot.phase = BotPhase::WaitingPath;
    bot.pathRequestTick = tick;
    bot.lastProgressTick = tick;
    if (clearError) bot.lastError.clear();
}

inline std::vector<NavModel::Bot*> NavModel::botsInRoom(std::string_view roomId, std::string_view exclude) {
    std::vector<Bot*> out;
    auto const room = rooms_.find(std::string(roomId));
    if (room == rooms_.end()) return out;
    out.reserve(room->second.members.size());
    for (auto const& id : room->second.members) if (id != exclude) out.push_back(&bots_.at(id));
    return out;
}

inline std::vector<NavModel::Bot const*> NavModel::botsInRoom(std::string_view roomId, std::string_view exclude) const {
    std::vector<Bot const*> out;
    auto const room = rooms_.find(std::string(roomId));
    if (room == rooms_.end()) return out;
    out.reserve(room->second.members.size());
    for (auto const& id : room->second.members) if (id != exclude) out.push_back(&bots_.at(id));
    return out;
}

inline bool NavModel::outranks(Bot const& a, Bot const& b) {
    if (a.requestTick != b.requestTick) return a.requestTick < b.requestTick;
    return a.uuid < b.uuid;
}

inline std::uint32_t NavModel::nextClaimNode(Bot const& bot) {
    if (bot.phase == BotPhase::Moving) {
        if (bot.pathIndex < bot.path.size()) return bot.path[bot.pathIndex];
        return kInvalidNode;
    }
    if (bot.phase == BotPhase::Yielding) return bot.yieldNode;
    return kInvalidNode;
}

inline bool NavModel::addRoom(RoomSpec const& spec, std::string* error) {
    auto fail = [&](std::string_view message) {
        if (error) *error = std::string(message);
        return false;
    };
    if (spec.roomId.empty() || spec.templateId.empty()) return fail("invalid_room");
    if (spec.sizeX == 0 || spec.sizeY == 0 || spec.sizeZ == 0) return fail("invalid_extents");
    if (auto existing = rooms_.find(spec.roomId); existing != rooms_.end()) {
        if (!existing->second.invalidated) return fail("room_exists");
        for (auto it = bots_.begin(); it != bots_.end();) {
            if (it->second.roomId == existing->first) it = bots_.erase(it);
            else ++it;
        }
        for (auto it = activeJobs_.begin(); it != activeJobs_.end();) {
            if (it->second.roomId == existing->first) it = activeJobs_.erase(it);
            else ++it;
        }
        rooms_.erase(existing);
    }
    std::string const key = spec.templateId + '\x1f' + std::to_string(spec.templateGeneration);
    auto tit = templates_.find(key);
    if (tit != templates_.end()) {
        if (tit->second.sizeX != spec.sizeX || tit->second.sizeY != spec.sizeY || tit->second.sizeZ != spec.sizeZ) {
            return fail("template_extent_mismatch");
        }
        if (tit->second.state == TemplateState::Failed) tit->second.state = TemplateState::Collecting;
    } else {
        TemplateSlot slot;
        slot.templateId = spec.templateId;
        slot.generation = spec.templateGeneration;
        slot.state = TemplateState::Collecting;
        slot.sizeX = spec.sizeX;
        slot.sizeY = spec.sizeY;
        slot.sizeZ = spec.sizeZ;
        templates_.emplace(key, std::move(slot));
    }
    Room room;
    room.spec = spec;
    rooms_.emplace(spec.roomId, std::move(room));
    return true;
}

inline bool NavModel::removeRoom(std::string_view roomId) {
    auto rit = rooms_.find(std::string(roomId));
    if (rit == rooms_.end()) return false;
    std::string const templateId = rit->second.spec.templateId;
    std::uint64_t const generation = rit->second.spec.templateGeneration;
    for (auto it = bots_.begin(); it != bots_.end();) {
        if (it->second.roomId == roomId) {
            cancelInFlight(it->second);
            it = bots_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = activeJobs_.begin(); it != activeJobs_.end();) {
        if (it->second.roomId == roomId) it = activeJobs_.erase(it);
        else ++it;
    }
    rooms_.erase(rit);
    bool anyRoom = false;
    for (auto const& [id, room] : rooms_) {
        (void)id;
        if (room.spec.templateId == templateId && room.spec.templateGeneration == generation) {
            anyRoom = true;
            break;
        }
    }
    if (!anyRoom) {
        if (TemplateSlot* slot = slotFor(templateId, generation); slot && slot->state != TemplateState::Ready) {
            templates_.erase(templateId + '\x1f' + std::to_string(generation));
        }
    }
    return true;
}

inline bool NavModel::roomExists(std::string_view roomId) const {
    return rooms_.find(std::string(roomId)) != rooms_.end();
}

inline bool NavModel::roomReady(std::string_view roomId) const {
    auto it = rooms_.find(std::string(roomId));
    return it != rooms_.end() && readyGraph(it->second) != nullptr;
}

inline bool NavModel::roomInvalidated(std::string_view roomId) const {
    auto it = rooms_.find(std::string(roomId));
    return it == rooms_.end() || it->second.invalidated;
}

inline bool NavModel::setRoomEpoch(std::string_view roomId, std::uint64_t epoch) {
    auto rit = rooms_.find(std::string(roomId));
    if (rit == rooms_.end()) return false;
    Room& room = rit->second;
    if (room.spec.epoch == epoch) return true;
    room.spec.epoch = epoch;
    ++room.revision;
    for (Bot const* cb : botsInRoom(roomId)) {
        Bot& bot = const_cast<Bot&>(*cb);
        if (bot.phase == BotPhase::Idle || bot.phase == BotPhase::Arrived) continue;
        resetBotForTemplate(bot, room.lastSeenTick, true);
    }
    return true;
}

inline bool NavModel::setDynamicBlocked(std::string_view roomId, NavCell localCell, bool blocked) {
    auto rit = rooms_.find(std::string(roomId));
    if (rit == rooms_.end()) return false;
    Room& room = rit->second;
    WalkGraph const* graph = readyGraph(room);
    if (!graph) return false;
    auto node = graph->nodeAt(localCell);
    if (!node) return false;
    bool changed = blocked ? room.dynamicBlocked.insert(*node).second : room.dynamicBlocked.erase(*node) > 0;
    if (!changed) return true;
    ++room.revision;
    std::uint64_t const tick = room.lastSeenTick;
    for (Bot const* cb : botsInRoom(roomId)) {
        Bot& bot = const_cast<Bot&>(*cb);
        bool invalidPath = false;
        if (blocked) {
            for (std::uint32_t n : bot.path) {
                if (n == *node) {
                    invalidPath = true;
                    break;
                }
            }
        }
        cancelInFlight(bot);
        if (invalidPath && bot.phase != BotPhase::Idle && bot.phase != BotPhase::Arrived && bot.phase != BotPhase::Failed) {
            bot.path.clear();
            bot.pathIndex = 0;
            bot.phase = BotPhase::WaitingPath;
            bot.pathRequestTick = tick;
            bot.lastProgressTick = tick;
            bot.blockedTicks = 0;
            bot.needsReplanAfterYield = false;
            bot.yieldUntilTick = 0;
        }
    }
    return true;
}

inline bool NavModel::clearDynamicBlocked(std::string_view roomId) {
    auto rit = rooms_.find(std::string(roomId));
    if (rit == rooms_.end()) return false;
    Room& room = rit->second;
    if (room.dynamicBlocked.empty()) return true;
    room.dynamicBlocked.clear();
    ++room.revision;
    for (Bot const* cb : botsInRoom(roomId)) {
        Bot& bot = const_cast<Bot&>(*cb);
        cancelInFlight(bot);
    }
    return true;
}

inline bool NavModel::installTemplate(
    std::string_view templateId,
    std::uint64_t generation,
    std::shared_ptr<const WalkGraph> graph,
    std::string* error
) {
    TemplateSlot* slot = slotFor(templateId, generation);
    if (!slot) {
        if (error) *error = "template_absent";
        return false;
    }
    if (!graph) {
        if (error) *error = "no_graph";
        return false;
    }
    slot->graph = std::move(graph);
    slot->state = TemplateState::Ready;
    slot->error.clear();
    for (auto& [rid, room] : rooms_) {
        (void)rid;
        if (room.spec.templateId != templateId || room.spec.templateGeneration != generation || room.invalidated) continue;
        ++room.revision;
        for (Bot const* cb : botsInRoom(room.spec.roomId)) {
            Bot& bot = const_cast<Bot&>(*cb);
            if (bot.phase == BotPhase::Idle || bot.phase == BotPhase::Arrived) continue;
            resetBotForTemplate(bot, room.lastSeenTick, true);
        }
    }
    return true;
}

inline bool NavModel::setTemplateState(
    std::string_view templateId,
    std::uint64_t generation,
    TemplateState state,
    std::string error
) {
    TemplateSlot* slot = slotFor(templateId, generation);
    if (!slot) return false;
    if (state == TemplateState::Ready) return false;
    slot->state = state;
    slot->error = std::move(error);
    return true;
}

inline TemplateState NavModel::templateState(std::string_view templateId, std::uint64_t generation) const {
    TemplateSlot const* slot = slotFor(templateId, generation);
    return slot ? slot->state : TemplateState::Absent;
}

inline void NavModel::clearTemplate(std::string_view templateId) {
    for (auto it = templates_.begin(); it != templates_.end();) {
        if (it->second.templateId == templateId) it = templates_.erase(it);
        else ++it;
    }
    for (auto& [rid, room] : rooms_) {
        (void)rid;
        if (room.spec.templateId != templateId) continue;
        room.invalidated = true;
        ++room.revision;
        for (Bot const* cb : botsInRoom(room.spec.roomId)) {
            Bot& bot = const_cast<Bot&>(*cb);
            if (bot.phase == BotPhase::Idle || bot.phase == BotPhase::Failed) continue;
            failBotInternal(bot, "template_cleared");
        }
    }
}

inline void NavModel::rebuildTemplate(std::string_view templateId) {
    for (auto it = templates_.begin(); it != templates_.end();) {
        if (it->second.templateId == templateId) it = templates_.erase(it);
        else ++it;
    }
    for (auto& [rid, room] : rooms_) {
        (void)rid;
        if (room.spec.templateId != templateId) continue;
        room.invalidated = false;
        ++room.revision;
        std::string key = room.spec.templateId + '\x1f' + std::to_string(room.spec.templateGeneration);
        if (!templates_.contains(key)) {
            TemplateSlot slot;
            slot.templateId = room.spec.templateId;
            slot.generation = room.spec.templateGeneration;
            slot.state = TemplateState::Collecting;
            slot.sizeX = room.spec.sizeX;
            slot.sizeY = room.spec.sizeY;
            slot.sizeZ = room.spec.sizeZ;
            templates_.emplace(std::move(key), std::move(slot));
        }
        for (Bot const* cb : botsInRoom(room.spec.roomId)) {
            Bot& bot = const_cast<Bot&>(*cb);
            if (bot.phase == BotPhase::Idle || bot.phase == BotPhase::Arrived) continue;
            resetBotForTemplate(bot, room.lastSeenTick, true);
        }
    }
}

inline std::vector<TemplateScanRequest> NavModel::pendingScanRequests() const {
    std::vector<TemplateScanRequest> out;
    std::vector<std::string> roomIds;
    roomIds.reserve(rooms_.size());
    for (auto const& [id, room] : rooms_) {
        (void)room;
        roomIds.push_back(id);
    }
    std::sort(roomIds.begin(), roomIds.end());
    for (auto const& id : roomIds) {
        Room const& room = rooms_.at(id);
        if (room.invalidated) continue;
        TemplateSlot const* slot = slotFor(room.spec.templateId, room.spec.templateGeneration);
        if (!slot || slot->state != TemplateState::Collecting) continue;
        bool seen = false;
        for (auto const& req : out) {
            if (req.templateId == room.spec.templateId && req.generation == room.spec.templateGeneration) {
                seen = true;
                break;
            }
        }
        if (seen) continue;
        TemplateScanRequest req;
        req.templateId = room.spec.templateId;
        req.generation = room.spec.templateGeneration;
        req.sampleRoomId = room.spec.roomId;
        req.dimension = room.spec.dimension;
        req.origin = room.spec.origin;
        req.sizeX = room.spec.sizeX;
        req.sizeY = room.spec.sizeY;
        req.sizeZ = room.spec.sizeZ;
        out.push_back(std::move(req));
    }
    return out;
}

inline std::uint32_t NavModel::roomsForTemplate(std::string_view templateId, std::uint64_t generation) const {
    std::uint32_t count = 0;
    for (auto const& [rid, room] : rooms_) {
        (void)rid;
        if (!room.invalidated && room.spec.templateId == templateId && room.spec.templateGeneration == generation) ++count;
    }
    return count;
}

inline bool NavModel::dropTemplate(std::string_view templateId, std::uint64_t generation) {
    if (roomsForTemplate(templateId, generation) != 0) return false;
    auto it = templates_.find(std::string(templateId) + '\x1f' + std::to_string(generation));
    if (it == templates_.end()) return false;
    templates_.erase(it);
    return true;
}

inline std::vector<std::pair<std::string, std::uint64_t>> NavModel::readyTemplates() const {
    std::vector<std::pair<std::string, std::uint64_t>> out;
    for (auto const& [key, slot] : templates_) {
        (void)key;
        if (slot.state == TemplateState::Ready) out.emplace_back(slot.templateId, slot.generation);
    }
    std::sort(out.begin(), out.end());
    return out;
}

inline bool NavModel::requestMove(
    std::string_view uuid,
    std::string_view roomId,
    std::uint64_t spawnTick,
    NavCell startCell,
    NavCell goalCell,
    float speed,
    std::uint64_t tick,
    std::string* error
) {
    auto fail = [&](std::string_view message) {
        if (error) *error = std::string(message);
        return false;
    };
    if (uuid.empty() || roomId.empty()) return fail("invalid_request");
    if (!std::isfinite(speed) || speed <= 0.0f || speed > 32.0f) return fail("invalid_speed");
    auto rit = rooms_.find(std::string(roomId));
    if (rit == rooms_.end()) return fail("unknown_room");
    if (rit->second.invalidated) return fail("template_cleared");
    auto [it, inserted] = bots_.try_emplace(std::string(uuid));
    Bot& bot = it->second;
    if (inserted) bot.uuid = std::string(uuid);
    cancelInFlight(bot);
    if (inserted || bot.roomId != roomId) {
        if (!inserted) {
            if (auto previous = rooms_.find(bot.roomId); previous != rooms_.end()) std::erase(previous->second.members, bot.uuid);
        }
        rit->second.members.push_back(bot.uuid);
    }
    bool const sameLife = !inserted && bot.spawnTick == spawnTick && bot.roomId == roomId;
    if (!sameLife) bot.stuckAttempts = 0;
    ++bot.generation;
    bot.roomId = std::string(roomId);
    bot.spawnTick = spawnTick;
    bot.cell = startCell;
    bot.goalCell = goalCell;
    bot.speed = speed;
    bot.requestTick = tick;
    bot.pathRequestTick = tick;
    bot.lastProgressTick = tick;
    bot.phase = BotPhase::WaitingPath;
    bot.path.clear();
    bot.pathIndex = 0;
    bot.node = kInvalidNode;
    bot.goalNode = kInvalidNode;
    bot.blockedTicks = 0;
    bot.yieldUntilTick = 0;
    bot.yieldNode = kInvalidNode;
    bot.needsReplanAfterYield = false;
    bot.lastError.clear();
    if (WalkGraph const* graph = readyGraph(rit->second)) bot.node = resolveNode(*graph, startCell, tunables_.nearestNodeRadius);
    rit->second.lastSeenTick = tick;
    return true;
}

inline void NavModel::stopBot(std::string_view uuid) {
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return;
    Bot& bot = it->second;
    cancelInFlight(bot);
    ++bot.generation;
    bot.phase = BotPhase::Idle;
    bot.path.clear();
    bot.pathIndex = 0;
    bot.blockedTicks = 0;
    bot.yieldUntilTick = 0;
    bot.needsReplanAfterYield = false;
    bot.stuckAttempts = 0;
    bot.lastError.clear();
}

inline void NavModel::forgetBot(std::string_view uuid) {
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return;
    cancelInFlight(it->second);
    if (auto room = rooms_.find(it->second.roomId); room != rooms_.end()) std::erase(room->second.members, it->second.uuid);
    bots_.erase(it);
}

inline void NavModel::failBot(std::string_view uuid, std::string_view reason) {
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return;
    if (it->second.phase == BotPhase::Failed) return;
    failBotInternal(it->second, reason);
}

inline bool NavModel::updateBotPosition(std::string_view uuid, NavCell cell, std::uint64_t tick) {
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return false;
    Bot& bot = it->second;
    auto rit = rooms_.find(bot.roomId);
    if (rit == rooms_.end()) return false;
    Room& room = rit->second;
    room.lastSeenTick = tick;
    bot.cell = cell;
    WalkGraph const* graph = readyGraph(room);
    if (!graph) return true;
    bot.node = resolveNode(*graph, cell, tunables_.nearestNodeRadius);
    if (bot.phase != BotPhase::Moving) return true;
    if (bot.node != kInvalidNode && !bot.path.empty()) {
        bool advanced = false;
        if (bot.pathIndex < bot.path.size() && bot.path[bot.pathIndex] == bot.node) {
            do {
                ++bot.pathIndex;
            } while (bot.pathIndex < bot.path.size() && bot.path[bot.pathIndex] == bot.node);
            advanced = true;
        } else {
            for (std::size_t j = bot.pathIndex + 1; j < bot.path.size(); ++j) {
                if (bot.path[j] == bot.node) {
                    bot.pathIndex = static_cast<std::uint32_t>(j + 1);
                    advanced = true;
                    break;
                }
            }
        }
        if (advanced) {
            bot.lastProgressTick = tick;
            bot.stuckAttempts = 0;
            bot.blockedTicks = 0;
            if (bot.pathIndex >= bot.path.size()) {
                bot.phase = BotPhase::Arrived;
                ++stats_.arrivals;
                bot.path.clear();
                bot.pathIndex = 0;
                bot.yieldUntilTick = 0;
                bot.needsReplanAfterYield = false;
            }
            return true;
        }
        bool onPath = false;
        for (std::uint32_t n : bot.path) {
            if (n == bot.node) {
                onPath = true;
                break;
            }
        }
        if (!onPath) {
            bot.path.clear();
            bot.pathIndex = 0;
            bot.phase = BotPhase::WaitingPath;
            bot.pathRequestTick = tick;
            bot.lastProgressTick = tick;
            bot.blockedTicks = 0;
            bot.needsReplanAfterYield = false;
            return true;
        }
    }
    if (tick >= bot.lastProgressTick && tick - bot.lastProgressTick >= tunables_.stuckWindowTicks) {
        ++stats_.stuckEvents;
        if (!tunables_.stuckRecovery || bot.stuckAttempts >= tunables_.maxStuckAttempts) {
            failBotInternal(bot, "stuck");
        } else {
            ++bot.stuckAttempts;
            bot.path.clear();
            bot.pathIndex = 0;
            bot.phase = BotPhase::WaitingPath;
            bot.pathRequestTick = tick;
            bot.lastProgressTick = tick;
            bot.blockedTicks = 0;
            bot.needsReplanAfterYield = false;
        }
    }
    return true;
}

inline std::vector<std::pair<std::uint32_t, std::uint32_t>> NavModel::trafficFor(
    Room const& room,
    std::string_view excludeUuid
) const {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    WalkGraph const* graph = readyGraph(room);
    if (!graph) return out;
    std::unordered_map<std::uint32_t, std::uint64_t> cost;
    for (auto const& id : room.members) {
        if (id == excludeUuid) continue;
        auto const& other = bots_.at(id);
        std::uint32_t const occupied = other.node != kInvalidNode
            ? other.node
            : resolveNode(*graph, other.cell, tunables_.nearestNodeRadius);
        if (occupied != kInvalidNode) cost[occupied] += tunables_.trafficOccupiedPenalty;
        if ((other.phase == BotPhase::Moving || other.phase == BotPhase::Yielding) && !other.path.empty()) {
            for (std::uint32_t k = 0; k < tunables_.lookahead; ++k) {
                std::size_t const idx = static_cast<std::size_t>(other.pathIndex) + k;
                if (idx >= other.path.size()) break;
                std::uint32_t const node = other.path[idx];
                if (k == 0) cost[node] += tunables_.trafficNextPenalty;
                else if (k <= 2) cost[node] += tunables_.trafficNearPenalty;
                else cost[node] += tunables_.trafficFarPenalty;
            }
        }
        if (other.goalNode != kInvalidNode) cost[other.goalNode] += tunables_.trafficGoalPenalty;
    }
    out.reserve(cost.size());
    for (auto const& [node, total] : cost) {
        if (node == kInvalidNode) continue;
        std::uint32_t const clamped = total > std::numeric_limits<std::uint32_t>::max()
            ? std::numeric_limits<std::uint32_t>::max()
            : static_cast<std::uint32_t>(total);
        out.emplace_back(node, clamped);
    }
    std::sort(out.begin(), out.end());
    return out;
}

inline std::optional<AStarJob> NavModel::beginJob(std::string_view uuid, std::uint64_t tick) {
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return std::nullopt;
    Bot& bot = it->second;
    if (bot.phase != BotPhase::WaitingPath || bot.inFlightJobId != 0) return std::nullopt;
    auto rit = rooms_.find(bot.roomId);
    if (rit == rooms_.end()) return std::nullopt;
    Room& room = rit->second;
    WalkGraph const* graph = readyGraph(room);
    if (!graph || room.inFlightJobs != 0) return std::nullopt;
    TemplateSlot const* slot = slotFor(room.spec.templateId, room.spec.templateGeneration);
    if (!slot || slot->state != TemplateState::Ready) return std::nullopt;
    std::uint32_t const startNode = resolveNode(*graph, bot.cell, tunables_.nearestNodeRadius);
    if (startNode == kInvalidNode) {
        failBotInternal(bot, "start_not_walkable");
        return std::nullopt;
    }
    std::uint32_t const goalNode = resolveNode(*graph, bot.goalCell, tunables_.nearestNodeRadius);
    if (goalNode == kInvalidNode) {
        failBotInternal(bot, "goal_not_walkable");
        return std::nullopt;
    }
    bot.node = startNode;
    bot.goalNode = goalNode;
    room.lastSeenTick = tick;
    if (startNode == goalNode && !room.dynamicBlocked.contains(goalNode)) {
        bot.path.clear();
        bot.pathIndex = 0;
        bot.phase = BotPhase::Arrived;
        ++stats_.arrivals;
        bot.lastError.clear();
        return std::nullopt;
    }
    AStarJob job;
    job.jobId = ++nextJobId_;
    job.roomId = room.spec.roomId;
    job.templateId = room.spec.templateId;
    job.uuid = bot.uuid;
    job.templateGeneration = room.spec.templateGeneration;
    job.roomEpoch = room.spec.epoch;
    job.roomRevision = room.revision;
    job.spawnTick = bot.spawnTick;
    job.goalGeneration = bot.generation;
    job.startNode = startNode;
    job.goalNode = goalNode;
    job.maxExpansions = tunables_.maxExpansions;
    job.graph = slot->graph;
    job.blocked.assign(room.dynamicBlocked.begin(), room.dynamicBlocked.end());
    std::sort(job.blocked.begin(), job.blocked.end());
    job.traffic = trafficFor(room, bot.uuid);
    bot.inFlightJobId = job.jobId;
    bot.inFlightStartNode = startNode;
    ++room.inFlightJobs;
    activeJobs_[job.jobId] = ActiveJob{room.spec.roomId, room.spec.templateId, room.spec.templateGeneration, bot.uuid};
    ++stats_.jobsSubmitted;
    return job;
}

inline bool NavModel::cancelJob(std::uint64_t jobId) {
    auto it = activeJobs_.find(jobId);
    if (it == activeJobs_.end()) return false;
    auto rit = rooms_.find(it->second.roomId);
    if (rit != rooms_.end() && rit->second.inFlightJobs > 0) --rit->second.inFlightJobs;
    auto bit = bots_.find(it->second.uuid);
    if (bit != bots_.end() && bit->second.inFlightJobId == jobId) {
        bit->second.inFlightJobId = 0;
        bit->second.inFlightStartNode = kInvalidNode;
    }
    activeJobs_.erase(it);
    return true;
}

inline bool NavModel::applyPathResult(AStarResult const& result, std::uint64_t tick) {
    auto aj = activeJobs_.find(result.jobId);
    if (aj == activeJobs_.end()) {
        ++stats_.jobsStaleRejected;
        return false;
    }
    ActiveJob const active = aj->second;
    activeJobs_.erase(aj);
    if (auto rit = rooms_.find(active.roomId); rit != rooms_.end() && rit->second.inFlightJobs > 0) {
        --rit->second.inFlightJobs;
    }
    auto bit = bots_.find(result.uuid);
    if (bit == bots_.end() || bit->second.inFlightJobId != result.jobId || bit->second.roomId != result.roomId) {
        ++stats_.jobsStaleRejected;
        return false;
    }
    Bot& bot = bit->second;
    auto rit = rooms_.find(result.roomId);
    Room* room = rit != rooms_.end() ? &rit->second : nullptr;
    TemplateSlot const* slot = slotFor(result.templateId, result.templateGeneration);
    bool valid = room && slot && slot->graph && slot->state == TemplateState::Ready
        && !room->invalidated
        && active.roomId == result.roomId && active.templateId == result.templateId
        && active.templateGeneration == result.templateGeneration && active.uuid == result.uuid
        && bot.spawnTick == result.spawnTick && bot.generation == result.goalGeneration
        && room->spec.templateId == result.templateId
        && room->spec.templateGeneration == result.templateGeneration
        && room->spec.epoch == result.roomEpoch && room->revision == result.roomRevision;
    if (!valid) {
        bot.inFlightJobId = 0;
        bot.inFlightStartNode = kInvalidNode;
        ++stats_.jobsStaleRejected;
        return false;
    }
    WalkGraph const& graph = *slot->graph;
    if (result.status == PathStatus::Found) {
        bool const validStart = !result.nodes.empty() && result.nodes.front() == result.startNode
            && resolveNode(graph, bot.cell, tunables_.nearestNodeRadius) == result.startNode;
        if (!validStart) {
            bot.inFlightJobId = 0;
            bot.inFlightStartNode = kInvalidNode;
            ++stats_.jobsStaleRejected;
            return false;
        }
    }
    bot.inFlightJobId = 0;
    bot.inFlightStartNode = kInvalidNode;
    ++stats_.jobsApplied;
    if (result.status != PathStatus::Found) {
        switch (result.status) {
        case PathStatus::Unreachable: ++stats_.jobsUnreachable; break;
        case PathStatus::BudgetExceeded: ++stats_.jobsBudget; break;
        default: ++stats_.jobsFailed; break;
        }
        failBotInternal(bot, toString(result.status));
        return true;
    }
    std::uint64_t const waitTicks = tick > bot.pathRequestTick ? tick - bot.pathRequestTick : 0;
    std::uint64_t const waitMs = waitTicks * 50ull;
    ++stats_.pathWaitCount;
    stats_.pathWaitTotalMs += waitMs;
    if (waitMs > stats_.pathWaitMaxMs) stats_.pathWaitMaxMs = waitMs;
    bot.path = result.nodes;
    bot.pathIndex = 1;
    bot.lastProgressTick = tick;
    bot.blockedTicks = 0;
    bot.yieldUntilTick = 0;
    bot.yieldNode = kInvalidNode;
    bot.needsReplanAfterYield = false;
    bot.lastError.clear();
    if (bot.path.size() <= 1) {
        bot.phase = BotPhase::Arrived;
        ++stats_.arrivals;
        bot.path.clear();
        bot.pathIndex = 0;
    } else {
        bot.phase = BotPhase::Moving;
    }
    (void)graph;
    return true;
}

inline std::uint32_t NavModel::chooseYieldNode(
    Bot const& bot,
    Room const& room,
    WalkGraph const& graph,
    std::uint32_t nextNode
) const {
    if (bot.node == kInvalidNode) return kInvalidNode;
    NavCell const currentCell = graph.cellOf(bot.node);
    NavCell const nextCell = graph.cellOf(nextNode);
    int const stepX = nextCell.x - currentCell.x;
    int const stepZ = nextCell.z - currentCell.z;
    std::vector<Bot const*> const others = botsInRoom(room.spec.roomId, bot.uuid);
    std::uint32_t best = kInvalidNode;
    int bestRank = std::numeric_limits<int>::max();
    for (std::uint32_t candidate : graph.neighbors(bot.node)) {
        if (candidate == nextNode) continue;
        if (room.dynamicBlocked.contains(candidate)) continue;
        NavCell const candidateCell = graph.cellOf(candidate);
        bool blocked = false;
        for (Bot const* other : others) {
            if (other->cell == candidateCell) {
                blocked = true;
                break;
            }
            if (outranks(*other, bot) && nextClaimNode(*other) == candidate) {
                blocked = true;
                break;
            }
        }
        if (blocked) continue;
        int const cx = candidateCell.x - currentCell.x;
        int const cz = candidateCell.z - currentCell.z;
        int const dot = cx * stepX + cz * stepZ;
        int const rank = dot == 0 && (cx != 0 || cz != 0) ? 0 : (dot < 0 ? 1 : 2);
        if (rank < bestRank || (rank == bestRank && candidate < best)) {
            bestRank = rank;
            best = candidate;
        }
    }
    return best;
}

inline BotDirective NavModel::movingDirective(Bot& bot, Room& room, WalkGraph const& graph, std::uint64_t tick) {
    if (bot.path.empty() || bot.pathIndex >= bot.path.size()) {
        if (!bot.path.empty() && bot.node == bot.path.back()) {
            bot.phase = BotPhase::Arrived;
            ++stats_.arrivals;
            bot.path.clear();
            bot.pathIndex = 0;
        } else {
            bot.path.clear();
            bot.pathIndex = 0;
            bot.phase = BotPhase::WaitingPath;
            bot.pathRequestTick = tick;
            bot.lastProgressTick = tick;
        }
        return BotDirective{BotAction::Wait, kInvalidNode};
    }
    std::uint32_t const nextNode = bot.path[bot.pathIndex];
    NavCell const nextCell = graph.cellOf(nextNode);
    std::vector<Bot const*> const others = static_cast<NavModel const&>(*this).botsInRoom(room.spec.roomId, bot.uuid);
    Bot const* blocker = nullptr;
    for (Bot const* other : others) {
        if (other->cell != nextCell && other->node != nextNode) continue;
        if (!blocker || outranks(*other, *blocker)) blocker = other;
    }
    if (blocker) {
        bool const selfOutranks = outranks(bot, *blocker);
        if (blocker->phase == BotPhase::Yielding) {
            ++bot.blockedTicks;
            return BotDirective{BotAction::Wait, kInvalidNode};
        }
        if (blocker->phase == BotPhase::Moving && selfOutranks) {
            ++bot.blockedTicks;
            return BotDirective{BotAction::Wait, kInvalidNode};
        }
        std::uint32_t const candidate = chooseYieldNode(bot, room, graph, nextNode);
        if (candidate != kInvalidNode) {
            bot.phase = BotPhase::Yielding;
            bot.yieldNode = candidate;
            bot.yieldUntilTick = tick + tunables_.yieldTicks;
            bot.needsReplanAfterYield = true;
            bot.blockedTicks = 0;
            ++stats_.yieldEvents;
            return BotDirective{BotAction::Move, candidate, graph.cellOf(candidate)};
        }
        ++bot.blockedTicks;
        if (bot.blockedTicks >= tunables_.deadlockTicks) {
            bot.blockedTicks = 0;
            ++stats_.deadlocksBroken;
            if (!tunables_.stuckRecovery || bot.stuckAttempts >= tunables_.maxStuckAttempts) {
                failBotInternal(bot, "deadlock");
                return BotDirective{BotAction::Wait, kInvalidNode};
            }
            ++bot.stuckAttempts;
            bot.path.clear();
            bot.pathIndex = 0;
            bot.phase = BotPhase::WaitingPath;
            bot.pathRequestTick = tick;
            bot.lastProgressTick = tick;
            bot.needsReplanAfterYield = false;
            bot.yieldUntilTick = 0;
            return BotDirective{BotAction::Wait, kInvalidNode};
        }
        return BotDirective{BotAction::Wait, kInvalidNode};
    }
    for (Bot const* other : others) {
        if (nextClaimNode(*other) == nextNode && outranks(*other, bot)) {
            ++bot.blockedTicks;
            return BotDirective{BotAction::Wait, kInvalidNode};
        }
    }
    bot.blockedTicks = 0;
    // Coalesce only straight, flat, unoccupied runs. Never cut a turn, skip a
    // height change, or issue native navigation through another actor's claim.
    auto destination = nextNode;
    auto cell = nextCell;
    if (bot.node != kInvalidNode) {
        auto const origin = graph.cellOf(bot.node);
        auto const dx = nextCell.x - origin.x, dz = nextCell.z - origin.z;
        for (size_t i = bot.pathIndex + 1; !tunables_.reducedLoad && origin.y == nextCell.y && i < bot.path.size() && i < bot.pathIndex + 4; ++i) {
            auto const candidate = bot.path[i];
            auto const p = graph.cellOf(candidate);
            if (p.y != cell.y || p.x - cell.x != dx || p.z - cell.z != dz || room.dynamicBlocked.contains(candidate)) break;
            if (std::ranges::any_of(others, [&](auto const* peer) {
                return peer->node == candidate || peer->cell == p || nextClaimNode(*peer) == candidate;
            })) break;
            destination = candidate;
            cell = p;
        }
    }
    return BotDirective{BotAction::Move, destination, cell};
}

inline BotDirective NavModel::stepBot(std::string_view uuid, std::uint64_t tick) {
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return BotDirective{};
    Bot& bot = it->second;
    auto rit = rooms_.find(bot.roomId);
    if (rit == rooms_.end()) return BotDirective{};
    Room& room = rit->second;
    room.lastSeenTick = tick;
    WalkGraph const* graph = readyGraph(room);
    if (!graph) return BotDirective{BotAction::Wait, kInvalidNode};
    switch (bot.phase) {
    case BotPhase::Idle:
    case BotPhase::WaitingPath:
    case BotPhase::Arrived:
    case BotPhase::Failed:
        return BotDirective{BotAction::Wait, kInvalidNode};
    case BotPhase::Yielding: {
        if (tick < bot.yieldUntilTick) {
            if (bot.yieldNode != kInvalidNode && bot.node != bot.yieldNode && !room.dynamicBlocked.contains(bot.yieldNode)) {
                return {BotAction::Move, bot.yieldNode, graph->cellOf(bot.yieldNode)};
            }
            return {};
        }
        bool const replan = bot.needsReplanAfterYield;
        bot.needsReplanAfterYield = false;
        bot.yieldNode = kInvalidNode;
        if (replan) {
            bot.path.clear();
            bot.pathIndex = 0;
            bot.phase = BotPhase::WaitingPath;
            bot.pathRequestTick = tick;
            bot.lastProgressTick = tick;
            bot.blockedTicks = 0;
            return BotDirective{BotAction::Wait, kInvalidNode};
        }
        bot.phase = BotPhase::Moving;
        return movingDirective(bot, room, *graph, tick);
    }
    case BotPhase::Moving:
        return movingDirective(bot, room, *graph, tick);
    }
    return BotDirective{};
}

inline BotSnapshot NavModel::inspectBot(std::string_view uuid) const {
    BotSnapshot snapshot;
    auto it = bots_.find(std::string(uuid));
    if (it == bots_.end()) return snapshot;
    Bot const& bot = it->second;
    snapshot.exists = true;
    snapshot.uuid = bot.uuid;
    snapshot.roomId = bot.roomId;
    snapshot.spawnTick = bot.spawnTick;
    snapshot.generation = bot.generation;
    snapshot.requestTick = bot.requestTick;
    snapshot.phase = bot.phase;
    snapshot.cell = bot.cell;
    snapshot.goalCell = bot.goalCell;
    snapshot.node = bot.node;
    snapshot.speed = bot.speed;
    snapshot.error = bot.lastError;
    return snapshot;
}

inline std::vector<std::string> NavModel::botIds() const {
    std::vector<std::string> ids;
    ids.reserve(bots_.size());
    for (auto const& [id, bot] : bots_) {
        (void)bot;
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

inline TemplateInfo NavModel::templateInfoFor(TemplateSlot const& slot) const {
    TemplateInfo info;
    info.templateId = slot.templateId;
    info.generation = slot.generation;
    info.state = slot.state;
    info.error = slot.error;
    if (slot.graph) {
        info.nodes = slot.graph->nodeCount();
        info.edges = slot.graph->edgeCount();
        info.layers = slot.graph->layerCount();
        info.regions = slot.graph->regionCount();
    }
    for (auto const& [rid, room] : rooms_) {
        (void)rid;
        if (room.spec.templateId != slot.templateId || room.spec.templateGeneration != slot.generation || room.invalidated) {
            continue;
        }
        ++info.rooms;
        RoomInfo const roomInfo = roomInfoFor(room);
        info.goals += roomInfo.goals.size() > std::numeric_limits<std::uint32_t>::max()
            ? std::numeric_limits<std::uint32_t>::max()
            : static_cast<std::uint32_t>(roomInfo.goals.size());
        info.reachableGoals += static_cast<std::uint32_t>(
            std::count_if(roomInfo.goals.begin(), roomInfo.goals.end(), [](GoalInfo const& g) { return g.reachable; })
        );
        info.spawns += roomInfo.spawns;
        info.spawnGoalPairs += roomInfo.spawnGoalPairs;
        info.reachablePairs += roomInfo.reachablePairs;
    }
    for (auto const& [jobId, job] : activeJobs_) {
        (void)jobId;
        if (job.templateId == slot.templateId && job.templateGeneration == slot.generation) ++info.pendingJobs;
    }
    return info;
}

inline TemplateInfo NavModel::inspectTemplate(std::string_view templateId) const {
    TemplateSlot const* best = nullptr;
    for (auto const& [key, slot] : templates_) {
        (void)key;
        if (slot.templateId != templateId) continue;
        if (!best || slot.generation > best->generation) best = &slot;
    }
    if (!best) {
        TemplateInfo info;
        info.templateId = std::string(templateId);
        return info;
    }
    return templateInfoFor(*best);
}

inline std::vector<TemplateInfo> NavModel::listTemplates() const {
    std::vector<TemplateSlot const*> slots;
    slots.reserve(templates_.size());
    for (auto const& [key, slot] : templates_) {
        (void)key;
        slots.push_back(&slot);
    }
    std::sort(slots.begin(), slots.end(), [](TemplateSlot const* a, TemplateSlot const* b) {
        if (a->templateId != b->templateId) return a->templateId < b->templateId;
        return a->generation < b->generation;
    });
    std::vector<TemplateInfo> out;
    out.reserve(slots.size());
    for (TemplateSlot const* slot : slots) out.push_back(templateInfoFor(*slot));
    return out;
}

inline RoomInfo NavModel::roomInfoFor(Room const& room) const {
    RoomInfo info;
    info.roomId = room.spec.roomId;
    info.templateId = room.spec.templateId;
    info.templateGeneration = room.spec.templateGeneration;
    info.epoch = room.spec.epoch;
    info.revision = room.revision;
    info.invalidated = room.invalidated;
    info.dimension = room.spec.dimension;
    info.origin = room.spec.origin;
    info.dynamicBlocked = static_cast<std::uint32_t>(room.dynamicBlocked.size());
    info.hasSpawns = !room.spec.spawns.empty();
    info.spawns = static_cast<std::uint32_t>(room.spec.spawns.size());
    TemplateSlot const* slot = slotFor(room.spec.templateId, room.spec.templateGeneration);
    info.templateState = slot ? slot->state : TemplateState::Absent;
    info.templateReady = readyGraph(room) != nullptr;
    WalkGraph const* graph = info.templateReady ? slot->graph.get() : nullptr;
    if (graph) {
        info.nodes = graph->nodeCount();
        info.edges = graph->edgeCount();
        info.regions = graph->regionCount();
    }
    for (Bot const* bot : botsInRoom(room.spec.roomId)) {
        ++info.bots;
        if (bot->phase == BotPhase::Moving || bot->phase == BotPhase::Yielding) ++info.moving;
        else if (bot->phase == BotPhase::WaitingPath) ++info.waiting;
        else if (bot->phase == BotPhase::Arrived) ++info.arrived;
        else if (bot->phase == BotPhase::Failed) ++info.failed;
    }
    std::uint32_t const goalCount = static_cast<std::uint32_t>(room.spec.goals.size());
    std::uint32_t const spawnCount = static_cast<std::uint32_t>(room.spec.spawns.size());
    info.spawnGoalPairs = goalCount * spawnCount;
    std::vector<std::pair<std::uint32_t, bool>> spawnNodes;
    spawnNodes.reserve(room.spec.spawns.size());
    for (NavCell const& cell : room.spec.spawns) {
        std::uint32_t node = kInvalidNode;
        bool usable = false;
        if (graph) {
            node = resolveNode(*graph, cell, tunables_.nearestNodeRadius);
            usable = node != kInvalidNode && !room.dynamicBlocked.contains(node);
        }
        spawnNodes.emplace_back(node, usable);
    }
    info.goals.reserve(room.spec.goals.size());
    for (std::size_t i = 0; i < room.spec.goals.size(); ++i) {
        GoalInfo goal;
        goal.index = static_cast<std::uint32_t>(i);
        if (graph) {
            std::uint32_t const node = resolveNode(*graph, room.spec.goals[i], tunables_.nearestNodeRadius);
            if (node != kInvalidNode) {
                goal.valid = true;
                goal.region = graph->regionOf(node);
                goal.blocked = room.dynamicBlocked.contains(node);
                if (!goal.blocked) {
                    if (room.spec.spawns.empty()) {
                        goal.reachable = true;
                    } else {
                        bool reachable = false;
                        for (auto const& [spawnNode, usable] : spawnNodes) {
                            if (usable && graph->regionOf(spawnNode) == goal.region) {
                                reachable = true;
                                break;
                            }
                        }
                        goal.reachable = reachable;
                    }
                }
            }
        }
        if (goal.reachable) {
            if (room.spec.spawns.empty()) {
                ++info.reachablePairs;
            } else {
                for (auto const& [spawnNode, usable] : spawnNodes) {
                    if (usable && graph && spawnNode != kInvalidNode && graph->regionOf(spawnNode) == goal.region) {
                        ++info.reachablePairs;
                    }
                }
            }
        }
        info.goals.push_back(goal);
    }
    return info;
}

inline RoomInfo NavModel::inspectRoom(std::string_view roomId) const {
    auto it = rooms_.find(std::string(roomId));
    if (it == rooms_.end()) {
        RoomInfo info;
        info.roomId = std::string(roomId);
        return info;
    }
    return roomInfoFor(it->second);
}

inline std::vector<RoomInfo> NavModel::listRooms() const {
    std::vector<std::string> ids;
    ids.reserve(rooms_.size());
    for (auto const& [id, room] : rooms_) {
        (void)room;
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    std::vector<RoomInfo> out;
    out.reserve(ids.size());
    for (auto const& id : ids) out.push_back(roomInfoFor(rooms_.at(id)));
    return out;
}

inline NavigationStats NavModel::stats() const {
    NavigationStats out = stats_;
    out.templateCache = static_cast<std::uint32_t>(templates_.size());
    for (auto const& [key, slot] : templates_) {
        (void)key;
        if (slot.state == TemplateState::Ready) ++out.templatesReady;
    }
    out.rooms = static_cast<std::uint32_t>(rooms_.size());
    out.bots = static_cast<std::uint32_t>(bots_.size());
    for (auto const& [id, bot] : bots_) {
        (void)id;
        if (bot.phase == BotPhase::Moving || bot.phase == BotPhase::Yielding) ++out.moving;
        else if (bot.phase == BotPhase::WaitingPath) ++out.waiting;
        else if (bot.phase == BotPhase::Arrived) ++out.arrived;
        else if (bot.phase == BotPhase::Failed) ++out.failed;
    }
    out.activeJobs = static_cast<std::uint32_t>(activeJobs_.size());
    return out;
}

} // namespace gamemod_tacz::botnav
