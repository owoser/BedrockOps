#pragma once

#include "BotSettings.h"
#include "room/RoomTypes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace gamemod_tacz::bot_policy {

enum class Load { Normal, Busy, Critical };

// Degrade only on sustained load; the gap on recovery avoids oscillation.
struct Pressure {
    Load load = Load::Normal;
    int lowWindows = 0, recovered = 0;
    void observe(double tps) {
        if (!std::isfinite(tps) || tps <= 0) return;
        lowWindows = tps <= 16 ? std::min(lowWindows + 1, 3) : 0;
        recovered = tps >= 18 ? std::min(recovered + 1, 2) : 0;
        if (lowWindows == 3) load = Load::Critical;
        else if (recovered == 2) load = Load::Normal;
        else if (tps < 18 && load != Load::Critical) load = Load::Busy;
        else if (load == Load::Critical && tps > 16) load = Load::Busy;
    }
};

inline int available(BotSettings const& cfg, int occupied, Load load) {
    if (!cfg.enabled || !cfg.allowHostBots || (cfg.adaptiveLoad && load == Load::Critical)) return 0;
    return std::clamp(cfg.maxGlobal - occupied, 0, cfg.maxPerRoom);
}

inline unsigned interval(float nearestHumanSq, Load load) {
    unsigned const base = nearestHumanSq <= 24 * 24 ? 1 : nearestHumanSq <= 64 * 64 ? 3 : 8;
    return base * (load == Load::Normal ? 1 : load == Load::Busy ? 2 : 3);
}

// Prefer diverse, interior destinations. Never treat the waiting platform or a
// guessed world origin as walkable. The navigation layer must project each hint.
inline std::vector<Location> destinations(RoomConfig const& cfg, Location start, unsigned lane) {
    std::vector<Location> result;
    auto append = [&](Location p) {
        if (p.dimension != start.dimension || !cfg.bounds.contains(p) || !std::isfinite(p.distanceSqTo(start))
            || p.distanceSqTo(start) < 4 || result.size() >= 32) return;
        if (std::ranges::none_of(result, [&](auto const& old) { return old.distanceSqTo(p) < 1; })) result.push_back(p);
    };
    if (cfg.mode == GameModeType::Domination || cfg.mode == GameModeType::SearchAndDestroy) {
        auto const first = cfg.mode == GameModeType::Domination ? PointRole::CaptureA : PointRole::BombSiteA;
        unsigned const count = first == PointRole::CaptureA ? 3u : 2u;
        for (unsigned i = 0; i < count; ++i) {
            auto const& points = cfg.getRolePoints(static_cast<PointRole>(static_cast<unsigned>(first) + (lane + i) % count));
            if (!points.empty()) append(points.front());
        }
    }
    auto const& b = cfg.bounds;
    if (b.enabled) {
        float const x = (b.minX + b.maxX) / 2, z = (b.minZ + b.maxZ) / 2;
        auto spot = [&](float dx, float dz) {
            append({start.dimension, std::floor(x + dx * (b.maxX - b.minX)) + .5f, start.y,
                std::floor(z + dz * (b.maxZ - b.minZ)) + .5f});
        };
        // First cross the edge of the spawn zone, then circulate among quadrants.
        float const offset = (static_cast<int>(lane % 3) - 1) * .09f;
        if (std::abs(start.x - x) >= std::abs(start.z - z)) spot(start.x < x ? .04f : -.04f, offset);
        else spot(offset, start.z < z ? .04f : -.04f);
        for (unsigned i = 0; i < 4; ++i) {
            auto const quadrant = (i + lane) % 4;
            spot(quadrant < 2 ? -.24f : .24f, quadrant == 0 || quadrant == 3 ? -.24f : .24f);
        }
    }
    for (auto role : {PointRole::NeutralSpawn, PointRole::RedSpawn, PointRole::BlueSpawn}) {
        for (auto const& p : cfg.getRolePoints(role)) append(p);
    }
    return result;
}

// One visit per room per round; both cursors survive exhaustion of the
// per-tick budget. Take a value before calling engine code (it may remove a room).
class FairQueue {
    std::deque<std::string> rooms;
    std::unordered_map<std::string, std::deque<std::string>> members;
public:
    bool empty() const { return rooms.empty(); }
    void add(std::string const& room, std::string const& uuid) {
        auto& row = members[room];
        if (row.empty()) rooms.push_back(room);
        row.push_back(uuid);
    }
    void remove(std::string const& room, std::string const& uuid) {
        auto it = members.find(room);
        if (it == members.end()) return;
        std::erase(it->second, uuid);
        if (!it->second.empty()) return;
        members.erase(it);
        std::erase(rooms, room);
    }
    std::string next() {
        auto& row = members.at(rooms.front());
        if (rooms.size() > 1) {
            rooms.push_back(std::move(rooms.front()));
            rooms.pop_front();
        }
        auto uuid = row.front();
        if (row.size() > 1) {
            row.push_back(std::move(row.front()));
            row.pop_front();
        }
        return uuid;
    }
};

// Each sampled tick has the same weight. Sorting happens only on admin reads.
struct Samples {
    std::array<double, 200> values{};
    std::size_t count = 0, next = 0;
    void add(double value) {
        values[next] = value;
        next = (next + 1) % values.size();
        count = std::min(count + 1, values.size());
    }
    double mean() const {
        double sum = 0;
        for (std::size_t i = 0; i < count; ++i) sum += values[i];
        return count ? sum / static_cast<double>(count) : 0;
    }
    double percentile(unsigned p) const {
        if (!count) return 0;
        auto ordered = values;
        auto const index = (count * std::clamp(p, 1u, 100u) + 99) / 100 - 1;
        std::nth_element(ordered.begin(), ordered.begin() + index, ordered.begin() + count);
        return ordered[index];
    }
};
} // namespace gamemod_tacz::bot_policy
