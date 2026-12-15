#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace gamemod_tacz::client::ui {

using FeedbackClock = std::chrono::steady_clock;
inline float feedbackOpacity(FeedbackClock::time_point now, FeedbackClock::time_point eventAt) {
    using namespace std::chrono_literals;
    auto const remaining = eventAt + 3s - now;
    return std::clamp(std::chrono::duration<float>(remaining).count() / .25f, 0.f, 1.f);
}

enum class FeedbackSource { None, Local, Room, Purchase };
// The seq floor is captured when the local event is shown. An older event cannot come back when a
// newer one expires or a screen changes. Packet identity, not message text, establishes freshness.
constexpr FeedbackSource latestFeedback(bool local, std::uint64_t localFloor, std::uint64_t room, std::uint64_t purchase) {
    auto const latest = std::max(room, purchase);
    if (local && latest <= localFloor) return FeedbackSource::Local;
    if (!latest) return FeedbackSource::None;
    return room > purchase ? FeedbackSource::Room : FeedbackSource::Purchase;
}

} // namespace gamemod_tacz::client::ui
