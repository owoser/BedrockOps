#pragma once

#include "AfkSettings.h"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace gamemod_tacz::client::ui {

inline std::optional<nlohmann::json> afkSettingsRequest(
    AfkSettings const& settings,
    std::uint64_t revision,
    std::string const& requestId
) {
    if (!revision || !settings.valid() || requestId.empty()) return std::nullopt;
    return nlohmann::json{
        {"op", "set_afk_settings"},
        {"requestId", requestId},
        {"afkSettingsRevision", revision},
        {"afkSettings", settings},
    };
}

} // namespace gamemod_tacz::client::ui
