#include "bot/navigation/BotNavigation.h"

#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/platform/UUID.h"
#include "mc/scripting/modules/gametest/ScriptNavigationResult.h"
#include "mc/server/SimulatedPlayer.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/dimension/DimensionType.h"
#include "mc/world/phys/AABB.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gamemod_tacz::botnav {
namespace {

constexpr std::uint32_t kMaxTemplateBlocks = 2000000;
constexpr std::uint32_t kMaxTemplateSide = 512;
constexpr std::size_t kJobQueueCapacity = 128;
constexpr std::size_t kResultQueueCapacity = 128;
constexpr std::uint64_t kNativeRefreshTicks = 40;
constexpr std::uint64_t kNativeRefreshReducedTicks = 80;
constexpr std::uint64_t kNativeRetryTicks = 10;
constexpr std::uint64_t kNativeRetryReducedTicks = 24;
constexpr std::uint64_t kFallbackRefreshTicks = 30;
constexpr std::uint64_t kFallbackProgressTicks = 90;
constexpr std::uint32_t kFallbackAttempts = 3;
constexpr std::uint32_t kFallbackAttemptsReduced = 2;
constexpr std::size_t kMaxCachedTemplates = 24;
constexpr std::uint64_t kChunkWaitTimeoutTicks = 600;
constexpr std::uint64_t kChunkWaitReducedTicks = 1200;

std::string templateKey(std::string_view templateId, std::uint64_t generation) {
    std::string key(templateId);
    key.push_back('\x1f');
    key += std::to_string(generation);
    return key;
}

struct RoomEntry {
    std::string roomId;
    std::string templateId;
    std::uint64_t generation = 0;
    int dimension = 0;
    NavCell origin{};
    std::uint32_t sizeX = 0;
    std::uint32_t sizeY = 0;
    std::uint32_t sizeZ = 0;
};

struct Binding {
    enum class Mode : std::uint8_t { None, Path, Fallback };

    std::string roomId;
    std::uint64_t spawnTick = 0;
    NavCell goalCell{};
    std::int64_t uniqueId = 0;
    std::uint64_t runtimeId = 0;
    mce::UUID uuidValue;
    bool nativeActive = false;
    Mode mode = Mode::None;
    std::uint32_t commandedNode = kInvalidNode;
    std::uint64_t nextIssueTick = 0;
    std::uint64_t progressTick = 0;
    NavCell lastProgressCell{};
    std::uint32_t fallbackAttempts = 0;
};

struct WorkerTask {
    bool build = false;
    std::string templateId;
    std::uint64_t generation = 0;
    std::uint64_t serial = 0;
    VoxelSnapshot voxels;
    AStarJob job;
};

struct WorkerResult {
    bool build = false;
    std::string templateId;
    std::uint64_t generation = 0;
    std::uint64_t serial = 0;
    std::shared_ptr<WalkGraph> graph;
    AStarResult path;
};

} // namespace

struct BotNavigation::Impl {
    struct Scan {
        std::string templateId;
        std::uint64_t generation = 0;
        std::string roomId;
        int dimension = 0;
        NavCell origin{};
        std::uint32_t sizeX = 0;
        std::uint32_t sizeY = 0;
        std::uint32_t sizeZ = 0;
        VoxelSnapshot voxels;
        std::size_t cursor = 0;
        bool complete = false;
        std::uint64_t chunkWaitTicks = 0;
    };

    NavModel model;
    std::unordered_map<std::string, RoomEntry> rooms;
    std::unordered_map<std::string, Binding> bindings;
    std::unordered_map<std::string, Scan> scans;
    std::unordered_map<std::string, std::uint64_t> serials;
    std::unordered_map<std::string, std::uint64_t> templateTouch;
    std::uint64_t touchCounter = 0;
    std::unique_ptr<BoundedQueue<WorkerTask>> jobs;
    std::unique_ptr<BoundedQueue<WorkerResult>> results;
    std::thread worker;
    std::atomic<bool> stopping{false};
    bool shutdown = false;
    bool hasTick = false;
    std::uint64_t lastTick = 0;
    std::chrono::steady_clock::time_point deadline{};
    bool stuckRecovery = true;
    bool reducedLoad = false;
    std::optional<std::thread::id> mainThread;
    std::size_t nativeRotation = 0;
    std::size_t admitRoomRotation = 0;
    std::size_t admitBotRotation = 0;
    std::size_t scanRotation = 0;
    std::uint64_t nativeNavCalls = 0;
    std::uint64_t nativeNavFailures = 0;
    std::uint64_t nativeStopCalls = 0;
    std::uint64_t nativeWaypointFallbacks = 0;
    std::uint64_t nativeFallbackCalls = 0;
    std::uint64_t nativeResolutionFailures = 0;

    Impl() { startWorker(); }

    ~Impl() { stopWorker(); }

    bool onMainThread() {
        auto const current = std::this_thread::get_id();
        if (!mainThread) {
            mainThread = current;
            return true;
        }
        return *mainThread == current;
    }

    void startWorker() {
        jobs = std::make_unique<BoundedQueue<WorkerTask>>(kJobQueueCapacity);
        results = std::make_unique<BoundedQueue<WorkerResult>>(kResultQueueCapacity);
        stopping.store(false);
        worker = std::thread([this] { workerLoop(); });
    }

    void stopWorker() {
        if (stopping.exchange(true)) return;
        if (jobs) jobs->close();
        if (results) results->close();
        if (worker.joinable()) worker.join();
    }

    void ensureStarted() {
        if (!shutdown) return;
        shutdown = false;
        model = NavModel();
        rooms.clear();
        bindings.clear();
        scans.clear();
        serials.clear();
        templateTouch.clear();
        touchCounter = 0;
        hasTick = false;
        lastTick = 0;
        stuckRecovery = true;
        reducedLoad = false;
        nativeRotation = 0;
        admitRoomRotation = 0;
        admitBotRotation = 0;
        scanRotation = 0;
        nativeNavCalls = 0;
        nativeNavFailures = 0;
        nativeStopCalls = 0;
        nativeWaypointFallbacks = 0;
        nativeFallbackCalls = 0;
        nativeResolutionFailures = 0;
        startWorker();
    }

    void evictTemplates() {
        while (model.readyTemplates().size() > kMaxCachedTemplates) {
            std::string victimId;
            std::uint64_t victimGeneration = 0;
            std::uint64_t victimTouch = std::numeric_limits<std::uint64_t>::max();
            bool found = false;
            for (auto const& [id, generation] : model.readyTemplates()) {
                if (model.roomsForTemplate(id, generation) != 0) continue;
                std::string const key = templateKey(id, generation);
                auto const it = templateTouch.find(key);
                std::uint64_t const touch = it != templateTouch.end() ? it->second : 0;
                if (!found || touch < victimTouch) {
                    found = true;
                    victimId = id;
                    victimGeneration = generation;
                    victimTouch = touch;
                }
            }
            if (!found || !model.dropTemplate(victimId, victimGeneration)) break;
            templateTouch.erase(templateKey(victimId, victimGeneration));
        }
    }

    void workerLoop() {
        for (;;) {
            WorkerTask task;
            if (!jobs->waitPop(task)) break;
            WorkerResult result;
            if (task.build) {
                result.build = true;
                result.templateId = task.templateId;
                result.generation = task.generation;
                result.serial = task.serial;
                try {
                    result.graph = WalkGraph::build(task.voxels);
                } catch (...) {
                    result.graph = nullptr;
                }
            } else {
                result.build = false;
                try {
                    result.path = solveAStar(task.job);
                } catch (...) {
                    result.path = AStarResult{};
                    result.path.jobId = task.job.jobId;
                    result.path.roomId = task.job.roomId;
                    result.path.templateId = task.job.templateId;
                    result.path.uuid = task.job.uuid;
                    result.path.templateGeneration = task.job.templateGeneration;
                    result.path.roomEpoch = task.job.roomEpoch;
                    result.path.roomRevision = task.job.roomRevision;
                    result.path.spawnTick = task.job.spawnTick;
                    result.path.goalGeneration = task.job.goalGeneration;
                    result.path.startNode = task.job.startNode;
                    result.path.status = PathStatus::Invalid;
                }
            }
            if (!results->waitPush(std::move(result))) break;
        }
    }

    SimulatedPlayer* resolve(Level& level, Binding const& binding) const {
        auto* actor = level.fetchEntity(ActorUniqueID{binding.uniqueId}, false);
        if (!actor || !actor->isPlayer() || actor->getRuntimeID().rawID != binding.runtimeId || !actor->isSimulatedPlayer()) return nullptr;
        auto* player = static_cast<Player*>(actor);
        if (!(player->getUuid() == binding.uuidValue)) return nullptr;
        return SimulatedPlayer::tryGetFromEntity(player->getEntityContext(), false);
    }

    static bool nativeNavigate(SimulatedPlayer& sim, Vec3 const& target, float speed) {
        auto result = sim.simulateNavigateToLocation(target, speed);
        return result.mIsFullPath && !result.mPath->empty();
    }

    void scanTemplates(Level& level, std::uint64_t tick);
    void updateBots(Level& level, std::uint64_t tick);
    void admitJobs(std::uint64_t tick);
};

void BotNavigation::Impl::scanTemplates(Level& level, std::uint64_t tick) {
    (void)tick;
    for (auto it = scans.begin(); it != scans.end();) {
        if (model.templateState(it->second.templateId, it->second.generation) != TemplateState::Collecting) {
            it = scans.erase(it);
        } else {
            ++it;
        }
    }
    int budget = reducedLoad ? 512 : 2048;
    std::uint64_t const chunkTimeout = reducedLoad ? kChunkWaitReducedTicks : kChunkWaitTimeoutTicks;
    auto requests = model.pendingScanRequests();
    std::size_t const requestCount = requests.size();
    for (std::size_t requestIndex = 0; requestIndex < requestCount; ++requestIndex) {
        TemplateScanRequest const& request = requests[(scanRotation + requestIndex) % requestCount];
        std::string const key = templateKey(request.templateId, request.generation);
        if (request.sizeX > kMaxTemplateSide || request.sizeY > kMaxTemplateSide || request.sizeZ > kMaxTemplateSide
            || static_cast<std::uint64_t>(request.sizeX) * request.sizeY * request.sizeZ > kMaxTemplateBlocks) {
            model.setTemplateState(request.templateId, request.generation, TemplateState::Failed, "template_too_large");
            continue;
        }
        auto sit = scans.find(key);
        if (sit == scans.end()) {
            if (budget <= 0 || scans.size() >= 8) continue;
            Scan scan;
            scan.templateId = request.templateId;
            scan.generation = request.generation;
            scan.roomId = request.sampleRoomId;
            scan.dimension = request.dimension;
            scan.origin = request.origin;
            scan.sizeX = request.sizeX;
            scan.sizeY = request.sizeY;
            scan.sizeZ = request.sizeZ;
            scan.voxels.sizeX = request.sizeX;
            scan.voxels.sizeY = request.sizeY;
            scan.voxels.sizeZ = request.sizeZ;
            scan.voxels.solid.assign(static_cast<std::size_t>(scan.voxels.volume()), 0);
            sit = scans.emplace(key, std::move(scan)).first;
        }
        Scan& scan = sit->second;
        if (scan.complete) {
            if (!jobs->hasSpace()) continue;
            auto serialIt = serials.emplace(scan.templateId, 0).first;
            std::string const templateId = scan.templateId;
            std::uint64_t const generation = scan.generation;
            WorkerTask task;
            task.build = true;
            task.templateId = templateId;
            task.generation = generation;
            task.serial = serialIt->second;
            task.voxels = std::move(scan.voxels);
            bool const pushed = jobs->tryPush(std::move(task));
            scans.erase(sit);
            if (pushed) model.setTemplateState(templateId, generation, TemplateState::Building);
            continue;
        }
        if (budget <= 0) continue;
        if (!model.roomExists(scan.roomId) || model.roomInvalidated(scan.roomId)) {
            scans.erase(sit);
            continue;
        }
        auto dimension = level.getDimension(DimensionType{scan.dimension}).lock();
        if (!dimension) {
            std::string const templateId = scan.templateId;
            std::uint64_t const generation = scan.generation;
            scans.erase(sit);
            model.setTemplateState(templateId, generation, TemplateState::Failed, "dimension_missing");
            continue;
        }
        auto& source = dimension->getBlockSourceFromMainChunkSource();
        Vec3 const minCorner{
            static_cast<float>(scan.origin.x),
            static_cast<float>(scan.origin.y),
            static_cast<float>(scan.origin.z)
        };
        float const upperX = std::nextafter(
            static_cast<float>(scan.origin.x + static_cast<int>(scan.sizeX)),
            -std::numeric_limits<float>::infinity()
        );
        float const upperY = std::nextafter(
            static_cast<float>(scan.origin.y + static_cast<int>(scan.sizeY)),
            -std::numeric_limits<float>::infinity()
        );
        float const upperZ = std::nextafter(
            static_cast<float>(scan.origin.z + static_cast<int>(scan.sizeZ)),
            -std::numeric_limits<float>::infinity()
        );
        if (!source.hasChunksAt(AABB{minCorner, Vec3{upperX, upperY, upperZ}}, true)) {
            ++scan.chunkWaitTicks;
            if (scan.chunkWaitTicks > chunkTimeout) {
                std::string const templateId = scan.templateId;
                std::uint64_t const generation = scan.generation;
                scans.erase(sit);
                model.setTemplateState(templateId, generation, TemplateState::Failed, "chunks_not_loaded");
            }
            continue;
        }
        scan.chunkWaitTicks = 0;
        std::size_t const volume = scan.voxels.solid.size();
        std::size_t const slice = static_cast<std::size_t>(scan.sizeX) * scan.sizeZ;
        while (scan.cursor < volume && budget > 0) {
            if ((scan.cursor % 64) == 0 && std::chrono::steady_clock::now() >= deadline) break;
            std::size_t const index = scan.cursor;
            int const x = static_cast<int>(index % scan.sizeX);
            int const z = static_cast<int>((index / scan.sizeX) % scan.sizeZ);
            int const y = static_cast<int>(index / slice);
            BlockPos const pos{scan.origin.x + x, scan.origin.y + y, scan.origin.z + z};
            auto const& block = source.getBlock(pos);
            std::uint8_t kind = 0;
            if (!source.getExtraBlock(pos).isAir()) kind = 2;
            else if (!block.isAir()) {
                // Ask the actual block type rather than treating grass, gates
                // and liquids as solid floors. Slabs/stairs project onto the
                // upper cell; final motion still uses native player physics.
                auto const shape = block.getBlockType().getCollisionShape(block, source, pos, {});
                auto const size = shape.max - shape.min;
                if (size.x > 0 && size.y > 0 && size.z > 0) {
                    kind = size.x >= .6f && size.z >= .6f && size.y <= 1.01f ? 1 : 2;
                }
            }
            scan.voxels.solid[index] = kind;
            ++scan.cursor;
            --budget;
        }
        if (scan.cursor >= volume) scan.complete = true;
    }
    if (requestCount > 0) ++scanRotation;
}

void BotNavigation::Impl::updateBots(Level& level, std::uint64_t tick) {
    int nativeBudget = reducedLoad ? 2 : 8;
    std::uint64_t const refresh = reducedLoad ? kNativeRefreshReducedTicks : kNativeRefreshTicks;
    std::uint64_t const retry = reducedLoad ? kNativeRetryReducedTicks : kNativeRetryTicks;
    std::uint64_t const fallbackRefresh = reducedLoad ? kFallbackRefreshTicks * 2 : kFallbackRefreshTicks;
    std::uint32_t const fallbackMax = reducedLoad ? kFallbackAttemptsReduced : kFallbackAttempts;
    std::vector<std::string> ids = model.botIds();
    std::size_t const botCount = ids.size();
    // Native movement continues between decisions. Keep a persistent cursor
    // instead of rebuilding and applying directives for all 128 actors at once.
    auto const slice = std::min<std::size_t>(botCount, reducedLoad ? 18 : 36);
    std::size_t visited = 0;
    for (; visited < slice; ++visited) {
        if (visited > 0 && std::chrono::steady_clock::now() >= deadline) break;
        std::string const& uuid = ids[(nativeRotation + visited) % botCount];
        BotSnapshot snapshot = model.inspectBot(uuid);
        if (!snapshot.exists) {
            bindings.erase(uuid);
            continue;
        }
        auto bit = bindings.find(uuid);
        if (bit == bindings.end()) {
            model.failBot(uuid, "unbound_bot");
            continue;
        }
        Binding& binding = bit->second;
        auto rit = rooms.find(snapshot.roomId);
        if (rit == rooms.end()) {
            model.failBot(uuid, "unknown_room");
            bindings.erase(bit);
            continue;
        }
        RoomEntry const& room = rit->second;
        SimulatedPlayer* sim = resolve(level, binding);
        if (!sim) {
            model.failBot(uuid, "entity_lost");
            ++nativeResolutionFailures;
            binding.nativeActive = false;
            binding.mode = Binding::Mode::None;
            binding.commandedNode = kInvalidNode;
            continue;
        }
        if (!sim->isAlive() || !sim->isInWorld() || !sim->hasDimension()
            || static_cast<int>(sim->getDimensionId()) != room.dimension) {
            model.failBot(uuid, "entity_unavailable");
            ++nativeResolutionFailures;
            binding.nativeActive = false;
            binding.mode = Binding::Mode::None;
            binding.commandedNode = kInvalidNode;
            continue;
        }
        Vec3 const position = sim->getFeetPos();
        NavCell const cell{
            static_cast<int>(std::floor(position.x)) - room.origin.x,
            static_cast<int>(std::floor(position.y)) - room.origin.y,
            static_cast<int>(std::floor(position.z)) - room.origin.z
        };
        model.updateBotPosition(uuid, cell, tick);
        snapshot = model.inspectBot(uuid);
        auto stopNative = [&]() {
            if (binding.nativeActive) {
                sim->simulateStopMoving();
                ++nativeStopCalls;
            }
            binding.nativeActive = false;
            binding.mode = Binding::Mode::None;
            binding.commandedNode = kInvalidNode;
        };
        if (snapshot.phase == BotPhase::Idle || snapshot.phase == BotPhase::Arrived
            || snapshot.phase == BotPhase::Failed) {
            stopNative();
            binding.nextIssueTick = 0;
            binding.fallbackAttempts = 0;
            continue;
        }
        if (snapshot.phase == BotPhase::WaitingPath) {
            bool const fallbackAllowed = !model.roomReady(room.roomId) && !model.roomInvalidated(room.roomId);
            if (!fallbackAllowed) {
                stopNative();
                binding.nextIssueTick = 0;
                binding.fallbackAttempts = 0;
                continue;
            }
            if (binding.mode != Binding::Mode::Fallback) {
                stopNative();
                binding.mode = Binding::Mode::Fallback;
                binding.nextIssueTick = 0;
                binding.progressTick = tick;
                binding.lastProgressCell = cell;
                binding.fallbackAttempts = 0;
            }
            if (!(cell == binding.lastProgressCell)) {
                binding.lastProgressCell = cell;
                binding.progressTick = tick;
                binding.fallbackAttempts = 0;
            }
            if (tick > binding.progressTick && tick - binding.progressTick >= kFallbackProgressTicks) {
                binding.progressTick = tick;
                ++binding.fallbackAttempts;
                if (binding.fallbackAttempts >= fallbackMax) {
                    model.failBot(uuid, "native_fallback_stuck");
                    stopNative();
                    continue;
                }
                binding.nextIssueTick = tick;
            }
            if (tick >= binding.nextIssueTick && nativeBudget > 0) {
                Vec3 const target{
                    static_cast<float>(room.origin.x + snapshot.goalCell.x) + 0.5f,
                    static_cast<float>(room.origin.y + snapshot.goalCell.y),
                    static_cast<float>(room.origin.z + snapshot.goalCell.z) + 0.5f
                };
                ++nativeNavCalls;
                ++nativeFallbackCalls;
                --nativeBudget;
                bool const ok = nativeNavigate(*sim, target, snapshot.speed);
                binding.nativeActive = true;
                if (ok) {
                    binding.nextIssueTick = tick + fallbackRefresh;
                } else {
                    ++nativeNavFailures;
                    ++binding.fallbackAttempts;
                    sim->simulateMoveToLocation(target, snapshot.speed, true);
                    ++nativeWaypointFallbacks;
                    if (binding.fallbackAttempts >= fallbackMax) {
                        model.failBot(uuid, "native_fallback_failed");
                        stopNative();
                        continue;
                    }
                    binding.nextIssueTick = tick + retry;
                }
            }
            continue;
        }
        BotDirective const directive = model.stepBot(uuid, tick);
        if (directive.action == BotAction::Move) {
            bool const needIssue = binding.mode != Binding::Mode::Path || binding.commandedNode != directive.node
                || tick >= binding.nextIssueTick;
            if (needIssue && nativeBudget > 0) {
                NavCell const& targetCell = directive.cell;
                Vec3 const target{
                    static_cast<float>(room.origin.x + targetCell.x) + 0.5f,
                    static_cast<float>(room.origin.y + targetCell.y),
                    static_cast<float>(room.origin.z + targetCell.z) + 0.5f
                };
                --nativeBudget;
                ++nativeNavCalls;
                bool const ok = nativeNavigate(*sim, target, snapshot.speed);
                binding.mode = Binding::Mode::Path;
                binding.commandedNode = directive.node;
                binding.nativeActive = true;
                binding.fallbackAttempts = 0;
                if (ok) {
                    binding.nextIssueTick = tick + refresh;
                } else {
                    ++nativeNavFailures;
                    sim->simulateMoveToLocation(target, snapshot.speed, true);
                    ++nativeWaypointFallbacks;
                    binding.nextIssueTick = tick + retry;
                }
            }
        } else {
            stopNative();
        }
    }
    if (botCount) nativeRotation = (nativeRotation + visited + (visited == botCount)) % botCount;
}

void BotNavigation::Impl::admitJobs(std::uint64_t tick) {
    int budget = reducedLoad ? 2 : 8;
    std::vector<std::string> roomIds;
    roomIds.reserve(rooms.size());
    for (auto const& [id, room] : rooms) {
        (void)room;
        roomIds.push_back(id);
    }
    std::sort(roomIds.begin(), roomIds.end());
    std::size_t const roomCount = roomIds.size();
    auto const waiting = model.waitingByRoom();
    for (std::size_t r = 0; r < roomCount && budget > 0; ++r) {
        std::string const& roomId = roomIds[(admitRoomRotation + r) % roomCount];
        auto const found = waiting.find(roomId);
        if (found == waiting.end() || !model.roomReady(roomId)) continue;
        auto const& botIds = found->second;
        auto const botCount = botIds.size();
        for (std::size_t b = 0; b < botCount; ++b) {
            if (!jobs->hasSpace()) {
                budget = 0;
                break;
            }
            std::string const& uuid = botIds[(admitBotRotation + b) % botCount];
            auto job = model.beginJob(uuid, tick);
            if (!job) continue;
            WorkerTask task;
            task.build = false;
            std::uint64_t const jobId = job->jobId;
            task.job = std::move(*job);
            if (!jobs->tryPush(std::move(task))) {
                model.cancelJob(jobId);
                budget = 0;
                break;
            }
            --budget;
            break;
        }
    }
    if (roomCount > 0) ++admitRoomRotation;
    ++admitBotRotation;
}

BotNavigation& BotNavigation::getInstance() {
    static BotNavigation instance;
    return instance;
}

BotNavigation::BotNavigation() : mImpl(std::make_unique<Impl>()) {}

BotNavigation::~BotNavigation() {
    if (mImpl) mImpl->stopWorker();
}

bool BotNavigation::registerRoom(RoomRegistration const& registration) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return false;
    impl.ensureStarted();
    if (registration.roomId.empty() || registration.templateId.empty()) return false;
    if (!registration.bounds.enabled) return false;
    float const loX = std::min(registration.bounds.minX, registration.bounds.maxX);
    float const hiX = std::max(registration.bounds.minX, registration.bounds.maxX);
    float const loY = std::min(registration.bounds.minY, registration.bounds.maxY);
    float const hiY = std::max(registration.bounds.minY, registration.bounds.maxY);
    float const loZ = std::min(registration.bounds.minZ, registration.bounds.maxZ);
    float const hiZ = std::max(registration.bounds.minZ, registration.bounds.maxZ);
    if (!std::isfinite(loX) || !std::isfinite(hiX) || !std::isfinite(loY) || !std::isfinite(hiY)
        || !std::isfinite(loZ) || !std::isfinite(hiZ)) {
        return false;
    }
    int const minX = static_cast<int>(std::floor(loX));
    int const minY = static_cast<int>(std::floor(loY));
    int const minZ = static_cast<int>(std::floor(loZ));
    int const maxX = static_cast<int>(std::floor(hiX));
    int const maxY = static_cast<int>(std::floor(hiY));
    int const maxZ = static_cast<int>(std::floor(hiZ));
    std::int64_t const sx = static_cast<std::int64_t>(maxX) - minX + 1;
    std::int64_t const sy = static_cast<std::int64_t>(maxY) - minY + 1;
    std::int64_t const sz = static_cast<std::int64_t>(maxZ) - minZ + 1;
    if (sx <= 0 || sy <= 0 || sz <= 0) return false;
    bool tooLarge = sx > kMaxTemplateSide || sy > kMaxTemplateSide || sz > kMaxTemplateSide;
    if (!tooLarge) tooLarge = sx * sy * sz > static_cast<std::int64_t>(kMaxTemplateBlocks);

    RoomSpec spec;
    spec.roomId = registration.roomId;
    spec.templateId = registration.templateId;
    spec.templateGeneration = registration.templateGeneration;
    spec.epoch = registration.epoch;
    spec.dimension = registration.bounds.dimension;
    spec.origin = NavCell{minX, minY, minZ};
    spec.sizeX = static_cast<std::uint32_t>(sx);
    spec.sizeY = static_cast<std::uint32_t>(sy);
    spec.sizeZ = static_cast<std::uint32_t>(sz);
    auto toLocal = [&](Location const& loc) -> std::optional<NavCell> {
        if (loc.dimension != spec.dimension) return std::nullopt;
        if (!std::isfinite(loc.x) || !std::isfinite(loc.y) || !std::isfinite(loc.z)) return std::nullopt;
        return NavCell{
            static_cast<int>(std::floor(loc.x)) - minX,
            static_cast<int>(std::floor(loc.y)) - minY,
            static_cast<int>(std::floor(loc.z)) - minZ
        };
    };
    for (auto const& goal : registration.goals) {
        if (auto cell = toLocal(goal)) spec.goals.push_back(*cell);
    }
    for (auto const& spawn : registration.spawns) {
        if (auto cell = toLocal(spawn)) spec.spawns.push_back(*cell);
    }
    // A room id can be registered again for a new round. Replace the previous
    // registration so bounds/template changes never keep stale local coordinates.
    if (impl.model.roomExists(registration.roomId)) {
        impl.model.removeRoom(registration.roomId);
        impl.rooms.erase(registration.roomId);
        for (auto it = impl.bindings.begin(); it != impl.bindings.end();) {
            if (it->second.roomId == registration.roomId) it = impl.bindings.erase(it);
            else ++it;
        }
        for (auto it = impl.scans.begin(); it != impl.scans.end();) {
            if (it->second.roomId == registration.roomId) it = impl.scans.erase(it);
            else ++it;
        }
    }
    std::string error;
    if (!impl.model.addRoom(spec, &error)) return false;
    if (tooLarge) {
        impl.model.setTemplateState(registration.templateId, registration.templateGeneration,
            TemplateState::Failed, "template_too_large");
    }
    impl.templateTouch[templateKey(registration.templateId, registration.templateGeneration)] = ++impl.touchCounter;

    RoomEntry entry;
    entry.roomId = registration.roomId;
    entry.templateId = registration.templateId;
    entry.generation = registration.templateGeneration;
    entry.dimension = spec.dimension;
    entry.origin = spec.origin;
    entry.sizeX = spec.sizeX;
    entry.sizeY = spec.sizeY;
    entry.sizeZ = spec.sizeZ;
    impl.rooms[registration.roomId] = std::move(entry);
    for (auto it = impl.bindings.begin(); it != impl.bindings.end();) {
        if (it->second.roomId == registration.roomId) it = impl.bindings.erase(it);
        else ++it;
    }
    for (auto it = impl.scans.begin(); it != impl.scans.end();) {
        if (it->second.roomId == registration.roomId) it = impl.scans.erase(it);
        else ++it;
    }
    return true;
}

bool BotNavigation::setRoomEpoch(std::string_view roomId, std::uint64_t epoch) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return false;
    impl.ensureStarted();
    return impl.model.setRoomEpoch(roomId, epoch);
}

void BotNavigation::clearRoom(std::string_view roomId) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    impl.model.removeRoom(roomId);
    impl.rooms.erase(std::string(roomId));
    for (auto it = impl.bindings.begin(); it != impl.bindings.end();) {
        if (it->second.roomId == roomId) it = impl.bindings.erase(it);
        else ++it;
    }
    for (auto it = impl.scans.begin(); it != impl.scans.end();) {
        if (it->second.roomId == roomId) it = impl.scans.erase(it);
        else ++it;
    }
}

void BotNavigation::clearTemplate(std::string_view templateId) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    impl.model.clearTemplate(templateId);
    ++impl.serials[std::string(templateId)];
    for (auto it = impl.scans.begin(); it != impl.scans.end();) {
        if (it->second.templateId == templateId) it = impl.scans.erase(it);
        else ++it;
    }
}

void BotNavigation::rebuildTemplate(std::string_view templateId) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    impl.model.rebuildTemplate(templateId);
    ++impl.serials[std::string(templateId)];
    for (auto it = impl.scans.begin(); it != impl.scans.end();) {
        if (it->second.templateId == templateId) it = impl.scans.erase(it);
        else ++it;
    }
}

bool BotNavigation::setDynamicBlocker(std::string_view roomId, int worldX, int worldY, int worldZ, bool blocked) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return false;
    impl.ensureStarted();
    auto it = impl.rooms.find(std::string(roomId));
    if (it == impl.rooms.end()) return false;
    RoomEntry const& room = it->second;
    NavCell const local{worldX - room.origin.x, worldY - room.origin.y, worldZ - room.origin.z};
    return impl.model.setDynamicBlocked(roomId, local, blocked);
}

void BotNavigation::clearDynamicBlockers(std::string_view roomId) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    (void)impl.model.clearDynamicBlocked(roomId);
}

bool BotNavigation::move(
    SimulatedPlayer& sim,
    std::string_view roomId,
    std::string_view uuid,
    std::uint64_t spawnTick,
    Location goal,
    float speed,
    std::uint64_t tick
) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return false;
    impl.ensureStarted();
    if (uuid.empty() || roomId.empty()) return false;
    if (!std::isfinite(speed) || speed <= 0.0f || speed > 32.0f) return false;
    if (!std::isfinite(goal.x) || !std::isfinite(goal.y) || !std::isfinite(goal.z)) return false;
    auto rit = impl.rooms.find(std::string(roomId));
    if (rit == impl.rooms.end()) return false;
    RoomEntry const& room = rit->second;
    if (goal.dimension != room.dimension) return false;
    mce::UUID const uuidValue = sim.getUuid();
    if (uuidValue.asString() != uuid) return false;
    std::int64_t const uniqueId = sim.getOrCreateUniqueID().rawID;
    std::uint64_t const runtimeId = sim.getRuntimeID().rawID;
    Vec3 const position = sim.getFeetPos();
    NavCell const startCell{
        static_cast<int>(std::floor(position.x)) - room.origin.x,
        static_cast<int>(std::floor(position.y)) - room.origin.y,
        static_cast<int>(std::floor(position.z)) - room.origin.z
    };
    NavCell const goalCell{
        static_cast<int>(std::floor(goal.x)) - room.origin.x,
        static_cast<int>(std::floor(goal.y)) - room.origin.y,
        static_cast<int>(std::floor(goal.z)) - room.origin.z
    };
    auto bit = impl.bindings.find(std::string(uuid));
    if (bit != impl.bindings.end()) {
        Binding const& binding = bit->second;
        bool const sameTarget = binding.roomId == roomId && binding.spawnTick == spawnTick
            && binding.goalCell == goalCell && binding.uniqueId == uniqueId && binding.runtimeId == runtimeId
            && binding.uuidValue == uuidValue;
        if (sameTarget) {
            BotSnapshot const snapshot = impl.model.inspectBot(uuid);
            if (snapshot.exists) {
                if (snapshot.phase == BotPhase::WaitingPath || snapshot.phase == BotPhase::Moving
                    || snapshot.phase == BotPhase::Yielding || snapshot.phase == BotPhase::Arrived) {
                    return true;
                }
                if (snapshot.phase == BotPhase::Failed) return false;
            }
        }
    }
    std::string error;
    if (!impl.model.requestMove(uuid, roomId, spawnTick, startCell, goalCell, speed, tick, &error)) return false;
    sim.simulateStopMoving();
    ++impl.nativeStopCalls;
    Binding& binding = impl.bindings[std::string(uuid)];
    binding.roomId = std::string(roomId);
    binding.spawnTick = spawnTick;
    binding.goalCell = goalCell;
    binding.uniqueId = uniqueId;
    binding.runtimeId = runtimeId;
    binding.uuidValue = uuidValue;
    binding.nativeActive = false;
    binding.mode = Binding::Mode::None;
    binding.commandedNode = kInvalidNode;
    binding.nextIssueTick = 0;
    binding.progressTick = tick;
    binding.lastProgressCell = startCell;
    binding.fallbackAttempts = 0;
    return true;
}

void BotNavigation::stop(std::string_view uuid, std::uint64_t tick) {
    (void)tick;
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    impl.model.stopBot(uuid);
}

void BotNavigation::forget(std::string_view uuid) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    impl.model.forgetBot(uuid);
    impl.bindings.erase(std::string(uuid));
}

void BotNavigation::tick(Level& level, std::uint64_t tick, int budgetMs) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    if (impl.hasTick && tick <= impl.lastTick) return;
    impl.deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(500 * budgetMs);
    impl.hasTick = true;
    impl.lastTick = tick;

    int const resultBudget = impl.reducedLoad ? 4 : 16;
    int processed = 0;
    while (processed < resultBudget) {
        WorkerResult result;
        if (!impl.results->tryPop(result)) break;
        ++processed;
        if (result.build) {
            auto const serialIt = impl.serials.find(result.templateId);
            std::uint64_t const serial = serialIt != impl.serials.end() ? serialIt->second : 0;
            if (result.serial != serial) continue;
            if (impl.model.templateState(result.templateId, result.generation) != TemplateState::Building) continue;
            if (!result.graph) {
                impl.model.setTemplateState(result.templateId, result.generation, TemplateState::Failed, "build_failed");
                continue;
            }
            if (result.graph->empty()) {
                impl.model.setTemplateState(result.templateId, result.generation, TemplateState::Failed, "no_walkable_nodes");
                continue;
            }
            std::string error;
            if (!impl.model.installTemplate(result.templateId, result.generation, result.graph, &error)) {
                impl.model.setTemplateState(
                    result.templateId,
                    result.generation,
                    TemplateState::Failed,
                    error.empty() ? "install_failed" : error
                );
                continue;
            }
            impl.templateTouch[templateKey(result.templateId, result.generation)] = ++impl.touchCounter;
            impl.evictTemplates();
        } else {
            (void)impl.model.applyPathResult(result.path, tick);
        }
    }

    impl.scanTemplates(level, tick);
    impl.updateBots(level, tick);
    impl.admitJobs(tick);
}

void BotNavigation::configure(bool stuckRecovery, bool reducedLoad) {
    auto& impl = *mImpl;
    if (!impl.onMainThread()) return;
    impl.ensureStarted();
    if (impl.stuckRecovery == stuckRecovery && impl.reducedLoad == reducedLoad) return;
    impl.stuckRecovery = stuckRecovery;
    impl.reducedLoad = reducedLoad;
    impl.model.configure(stuckRecovery, reducedLoad);
}

void BotNavigation::shutdown() {
    auto& impl = *mImpl;
    if (impl.shutdown) return;
    impl.shutdown = true;
    impl.stopWorker();
    impl.scans.clear();
    impl.bindings.clear();
    impl.rooms.clear();
    impl.serials.clear();
    impl.templateTouch.clear();
    impl.model = NavModel();
    impl.mainThread.reset();
}

TemplateInfo BotNavigation::inspectTemplate(std::string_view templateId) const {
    return mImpl->model.inspectTemplate(templateId);
}

std::vector<TemplateInfo> BotNavigation::listTemplates() const {
    return mImpl->model.listTemplates();
}

RoomInfo BotNavigation::inspectRoom(std::string_view roomId) const {
    return mImpl->model.inspectRoom(roomId);
}

std::vector<RoomInfo> BotNavigation::listRooms() const {
    return mImpl->model.listRooms();
}

NavigationStats BotNavigation::stats() const {
    auto& impl = *mImpl;
    NavigationStats out = impl.model.stats();
    out.queuedJobs = impl.jobs ? static_cast<std::uint32_t>(impl.jobs->size()) : 0u;
    out.queuedResults = impl.results ? static_cast<std::uint32_t>(impl.results->size()) : 0u;
    out.nativeNavCalls = impl.nativeNavCalls;
    out.nativeNavFailures = impl.nativeNavFailures;
    out.nativeStopCalls = impl.nativeStopCalls;
    out.nativeWaypointFallbacks = impl.nativeWaypointFallbacks;
    out.nativeFallbackCalls = impl.nativeFallbackCalls;
    out.nativeResolutionFailures = impl.nativeResolutionFailures;
    return out;
}

BotSnapshot BotNavigation::inspectBot(std::string_view uuid) const {
    return mImpl->model.inspectBot(uuid);
}

bool BotNavigation::templateReady(std::string_view templateId) const {
    return mImpl->model.inspectTemplate(templateId).state == TemplateState::Ready;
}

bool BotNavigation::templateReady(std::string_view templateId, std::uint64_t generation) const {
    return mImpl->model.templateState(templateId, generation) == TemplateState::Ready;
}

bool BotNavigation::roomReady(std::string_view roomId) const {
    return mImpl->model.roomReady(roomId);
}

bool BotNavigation::roomInvalidated(std::string_view roomId) const {
    return mImpl->model.roomInvalidated(roomId);
}

} // namespace gamemod_tacz::botnav
