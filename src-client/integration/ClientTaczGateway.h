#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gamemod_tacz::client {

// Only owned presentation values leave the TaCZ integration. No SDK objects,
// ItemStack references, or shooter-cache data are retained by the menu.
enum class GunStatGroup : std::uint8_t { Ballistics, Handling, Recoil, Spread, Movement, Effects, Diagrams };
enum class GunStatTrend : std::uint8_t { Neutral, Better, Worse };

struct GunStatRow {
    GunStatGroup group;
    std::string label;
    std::string value;
    GunStatTrend trend = GunStatTrend::Neutral;
    // Only actual SDK diagrams have endpoints in the SDK's normalized scale.
    // First endpoint is factory; second is the current configuration.
    std::optional<std::pair<float, float>> diagram;
    std::string factoryValue;
    std::string difference;
    bool changed = false;
    std::string source; // Custom modifier identity, shown only in the hover detail.
};

enum class GunPreviewStatus : std::uint8_t { Unavailable, ExclusiveUnsupported, Ready };

struct GunStatsPreview {
    GunPreviewStatus status = GunPreviewStatus::Unavailable;
    bool hasFactoryBaseline = false;
    bool diagramsOmitted = false;
    std::string fireMode;
    std::vector<GunStatRow> rows;
};

class ClientTaczGateway {
  public:
    static ClientTaczGateway& getInstance();

    [[nodiscard]] bool supportsInstalledSdk() const;
    [[nodiscard]] bool available() const;
    [[nodiscard]] GunStatsPreview
    previewGunConfig(std::string_view gunId,
                     std::vector<std::pair<std::string, std::string>> const& attachments, int reserveMultiplier) const;
    [[nodiscard]] std::string classifyWeaponType(std::string_view gunId) const;
    [[nodiscard]] std::string_view classifyWeaponIcon(std::string_view gunId) const;
    [[nodiscard]] std::string resolveDisplayName(std::string_view entityId, std::string_view fallbackName) const;
    [[nodiscard]] std::filesystem::path resolveGunTexturePath(std::string_view gunId) const;
    [[nodiscard]] std::filesystem::path resolveAttachmentTexturePath(std::string_view attachmentId) const;
    void clearPackCache();
};

} // namespace gamemod_tacz::client
