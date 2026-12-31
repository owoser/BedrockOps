#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gamemod_tacz::map_covers {

// Worker-only. Import takes a basename from <mod data>/map_covers/ and validates
// PNG/JPEG before publishing it into the separate content-addressed object folder.
[[nodiscard]] bool validImportFilename(std::string_view filename);
[[nodiscard]] std::optional<std::string> importFile(std::filesystem::path const& dataDir, std::string_view filename);
// Worker-only. The network gateway must separately authorize the requested digest.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> readImported(std::filesystem::path const& dataDir, std::string_view sha256);

} // namespace gamemod_tacz::map_covers
