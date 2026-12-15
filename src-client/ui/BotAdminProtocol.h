#pragma once

#include "BotSettings.h"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace gamemod_tacz::client::ui {

// Cache management accepts only these actions. Mutations always name one template;
// an empty template on inspect asks for the aggregate cache view.
inline constexpr bool botNavigationActionAllowed(std::string_view action, std::string_view templateId) noexcept {
    return action == "inspect" || ((action == "rebuild" || action == "clear") && !templateId.empty());
}

inline std::optional<nlohmann::json> botSettingsRequest(
    BotSettings const& settings,
    std::uint64_t revision,
    std::string const& requestId
) {
    if (!revision || !settings.valid() || requestId.empty()) return std::nullopt;
    return nlohmann::json{
        {"op", "set_bot_settings"},
        {"requestId", requestId},
        {"botSettingsRevision", revision},
        {"botSettings", settings},
    };
}

inline std::optional<nlohmann::json> botNavigationRequest(
    std::string_view action,
    std::string_view templateId,
    std::uint64_t revision,
    std::string const& requestId
) {
    if (!revision || requestId.empty() || !botNavigationActionAllowed(action, templateId)) return std::nullopt;
    return nlohmann::json{
        {"op", "bot_navigation"},
        {"action", action},
        {"templateId", templateId},
        {"botSettingsRevision", revision},
        {"requestId", requestId},
    };
}

} // namespace gamemod_tacz::client::ui
