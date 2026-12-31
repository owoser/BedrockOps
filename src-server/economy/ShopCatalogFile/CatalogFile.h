#pragma once

#include "economy/EconomyTypes.h"

#include <filesystem>
#include <string>

namespace gamemod_tacz::economy::catalog_file {

// The JSON document retains operator extensions. The typed projection alone is used for
// purchases and wire output; disk schema revisions do not change its wire version.
struct Document {
    ShopCatalog catalog;
    nlohmann::json json;
    std::string preimage;
    bool needsUpgrade = false;
};

// Only the startup path is allowed to seed an absent catalog. Never guess on evidence of a prior installation.
void prepare(std::filesystem::path const& path, bool priorInstallationEvidence);
[[nodiscard]] Document load(std::filesystem::path const& path);
// Apply after all existing lifecycle and reference gates have accepted the candidate.
void commitUpgrade(std::filesystem::path const& path, Document& document);
[[nodiscard]] Document save(std::filesystem::path const& path, Document const& current, ShopCatalog const& next);
void validate(ShopCatalog const& catalog);

} // namespace gamemod_tacz::economy::catalog_file
