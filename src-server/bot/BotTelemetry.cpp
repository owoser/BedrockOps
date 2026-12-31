#include "bot/BotTelemetry.h"
#include "core/Logger.h"
#include "ll/api/memory/Hook.h"
#include "mc/world/Minecraft.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/chunk/ChunkSource.h"
#include "mc/world/level/dimension/Dimension.h"

#include <Windows.h>
#include <Psapi.h>
#include <chrono>
#include <nlohmann/json.hpp>

namespace gamemod_tacz::bot_metrics {
namespace {
using Clock = std::chrono::steady_clock;
struct Counters {
    bot_policy::Samples game, ai, interval;
    bot_policy::Pressure pressure;
    bot_policy::Load cadence = bot_policy::Load::Normal;
    unsigned expensive = 0, slow = 0, spare = 0;
    Clock::time_point previous{}, sampleStart{};
    std::uint64_t ticks = 0, created = 0, recycled = 0;
    double createPeakMs = 0, retirePeakMs = 0;
    int createdPeak = 0, createdThisTick = 0;
};
Counters stats;
bool installed = false;
// Count only updates that actually contained a server level tick, not polling
// calls between ticks or time spent sleeping. No player/world access in this hook.
thread_local std::uint64_t observedTicks = 0;
LL_TYPE_INSTANCE_HOOK(BotGameUpdate, ll::memory::HookPriority::Highest, Minecraft, &Minecraft::update, bool) {
    auto const before = observedTicks;
    auto const start = Clock::now();
    bool const result = origin();
    auto const count = observedTicks - before;
    if (count) {
        double const ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count() / count;
        for (auto i = 0ull; i < count; ++i) {
            stats.game.add(ms);
            // Headroom is a scheduling hint, NOT the public TPS health band.
            stats.expensive = ms >= 45 ? std::min(20u, stats.expensive + 1) : 0;
            stats.slow = ms >= 35 ? std::min(20u, stats.slow + 1) : 0;
            stats.spare = ms < 30 ? std::min(60u, stats.spare + 1) : 0;
            using enum bot_policy::Load;
            if (stats.expensive == 20) stats.cadence = Critical;
            else if (stats.spare == 60) stats.cadence = Normal;
            else if (stats.slow == 20 && stats.cadence == Normal) stats.cadence = Busy;
            else if (stats.spare >= 20 && stats.cadence == Critical) stats.cadence = Busy;
        }
    }
    return result;
}
} // namespace

void enable() {
    if (installed) return;
    stats = {};
    installed = BotGameUpdate::hook() == 0;
    if (!installed) logger().warn("BDS 更新计时不可用，将仅报告实际刻间隔和 AI 耗时");
}
void disable() {
    if (installed && !BotGameUpdate::unhook()) logger().warn("BDS 更新计时卸载失败");
    else installed = false;
}
void levelTick() {
    ++observedTicks;
    ++stats.ticks;
    auto const now = Clock::now();
    if (stats.previous != Clock::time_point{}) {
        auto const ms = std::chrono::duration<double, std::milli>(now - stats.previous).count();
        stats.interval.add(ms);
    }
    // Independent, non-overlapping windows: the whole game can lag outside
    // BO, and an isolated expensive job is not itself proof of low TPS.
    if (stats.ticks == 1) stats.sampleStart = now;
    else if ((stats.ticks - 1) % 40 == 0) {
        stats.pressure.observe(40.0 / std::chrono::duration<double>(now - stats.sampleStart).count());
        stats.sampleStart = now;
    }
    stats.previous = now;
    stats.createdThisTick = 0;
}
void scheduler(double elapsedMs) { stats.ai.add(elapsedMs); }
void lifecycle(bool created, double elapsedMs) {
    if (created) {
        ++stats.created;
        stats.createdPeak = std::max(stats.createdPeak, ++stats.createdThisTick);
        stats.createPeakMs = std::max(stats.createPeakMs, elapsedMs);
    } else {
        ++stats.recycled;
        stats.retirePeakMs = std::max(stats.retirePeakMs, elapsedMs);
    }
}
bot_policy::Load load() { return stats.pressure.load; }
bot_policy::Load workPressure() { return std::max(load(), stats.cadence); }

nlohmann::json snapshot(Level& level) {
    using enum bot_policy::Load;
    nlohmann::json out{{"schedulerMspt", stats.ai.mean()}, {"schedulerMsptP95", stats.ai.percentile(95)},
        {"schedulerMsptP99", stats.ai.percentile(99)}, {"ticks", stats.ticks}, {"created", stats.created},
        {"createdPeak", stats.createdPeak}, {"createPeakMs", stats.createPeakMs}, {"retirePeakMs", stats.retirePeakMs},
        {"recycled", stats.recycled}, {"load", load() == Normal ? "normal" : load() == Busy ? "busy" : "critical"}};
    if (stats.game.count) {
        out["serverMspt"] = stats.game.mean();
        out["serverMsptP95"] = stats.game.percentile(95);
        out["serverMsptP99"] = stats.game.percentile(99);
        out["sampleTicks"] = stats.game.count;
    }
    if (double mean = stats.interval.mean(); mean > 0) out["tps"] = 1000.0 / mean;
    PROCESS_MEMORY_COUNTERS memory{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
        out["memoryMB"] = static_cast<double>(memory.WorkingSetSize) / (1024 * 1024);
    }
    // Read-only snapshots on the server thread; never call getOrLoadChunk here.
    std::size_t chunks = 0;
    bool known = true;
    level.forEachDimension(std::function<bool(Dimension&)>{[&](Dimension& dim) {
        auto const* map = dim.getBlockSourceFromMainChunkSource().getChunkSource().getChunkMap();
        if (map) chunks += std::ranges::count_if(*map, [](auto const& item) { return !item.second.expired(); });
        else known = false;
        return true;
    }});
    if (known) out["loadedChunks"] = chunks;
    return out;
}
} // namespace gamemod_tacz::bot_metrics
