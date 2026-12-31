#pragma once

#include "sgpk/SgpkFormat.h"

#include <cstdint>
#include <vector>

namespace gamemod_tacz {

// Same content policy for export, import, and cache lookup. Entities are reserved by SGPK.
[[nodiscard]] inline constexpr sgpk::ContentMask templateContentMask(bool includeContainerItems) noexcept {
    return includeContainerItems ? sgpk::ContentMask::Default
                                 : sgpk::ContentMask::Blocks | sgpk::ContentMask::BlockEntities;
}

// Template-relative coordinates. An entry with an empty items vector explicitly describes an empty
// container; no entry is not itself evidence that the optional Items section was absent.
struct ContainerEntry {
    int dx{};
    int dy{};
    int dz{};
    std::vector<sgpk::ItemData> items; // owned bytes, independent of the SGPK reader
};

} // namespace gamemod_tacz
