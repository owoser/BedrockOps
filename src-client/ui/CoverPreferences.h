#pragma once

#include <nlohmann/json.hpp>

namespace gamemod_tacz::client::ui {

struct CoverPreferences {
    bool decided = false;
    bool https = true;
    bool http = false; // Remember the explicit option even while all remote covers are off.
    bool invalid = false;
};
inline constexpr CoverPreferences invalidCoverPreferences{true, false, false, true};

inline CoverPreferences readCoverPreferences(nlohmann::json const& document) {
    if (!document.is_object()) return invalidCoverPreferences;
    auto const version = document.find("schemaVersion");
    if (version == document.end() || !version->is_number_integer() || *version != 1) return invalidCoverPreferences;
    auto const decided = document.find("remoteCoversDecided");
    auto const https = document.find("remoteCoversAllowed");
    auto const http = document.find("httpCoversAllowed");
    auto const invalid = document.find("coverPrivacyInvalid");
    if (invalid != document.end() && (!invalid->is_boolean() || *invalid == true)) return invalidCoverPreferences;
    if (decided == document.end() && https == document.end() && http == document.end()) return {};
    if (decided == document.end() || !decided->is_boolean() || https == document.end() || !https->is_boolean() ||
        http == document.end() || !http->is_boolean()) return invalidCoverPreferences;
    if (*decided == true) return {true, *https == true, *http == true, false};
    // Both old false/false and newly saved true/false represent "never chose". HTTP cannot be implicit.
    return *http == false ? CoverPreferences{} : invalidCoverPreferences;
}

} // namespace gamemod_tacz::client::ui
