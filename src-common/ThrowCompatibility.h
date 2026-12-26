#pragma once

#include "ll/api/data/VersionRequirement.h"
#include "ll/api/mod/Mod.h"
#include "ll/api/mod/ModManagerRegistry.h"
#include <string>

namespace gamemod_tacz {
// The custom 1.0.0 and public 1.0.1 export the same Match ABI. Check the
// package separately and compare the actual loaded versions at BO login.
inline std::string compatibleThrowVersion() {
    auto mod = ll::mod::ModManagerRegistry::getInstance().getMod("BedrockThrow");
    if (!mod || !mod->getManifest().version) return {};
    auto const& version = *mod->getManifest().version;
    static ll::data::VersionRequirement const supported{">=1.0.1 <2.0.0"};
    return supported.matches(version) ? version.to_string() : std::string{};
}
} // namespace gamemod_tacz
