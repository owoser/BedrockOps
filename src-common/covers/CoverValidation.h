#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace bedrockops::covers {

inline constexpr std::size_t kMaxImageBytes = 4u * 1024u * 1024u;
inline constexpr std::uint64_t kMaxImagePixels = 16'000'000;
inline constexpr std::size_t kMaxUrlBytes = 2048;

enum class CoverSource { None, Remote, Local };
struct CoverRef {
    CoverSource source{CoverSource::None};
    std::string url;
    std::uint64_t revision{};
    std::string sha256;
};

struct RemoteUrl {
    std::string url;  // Canonical scheme, DNS name and path; never contains credentials.
    std::string host; // Lowercase DNS name. No numeric or single-label hosts.
    std::uint16_t port{};
    bool https{};
};

// Pure, intentionally restrictive syntax validation. Never resolves or connects.
std::optional<RemoteUrl> validateRemoteUrl(std::string_view url, bool allowHttp = false);
bool isPublicIpv4(std::array<std::uint8_t, 4> address) noexcept;
bool isPublicIpv6(std::array<std::uint8_t, 16> address) noexcept;

enum class ImageFormat { Png, Jpeg };
struct ImageInfo {
    ImageFormat format;
    std::uint32_t width{}, height{};
    std::string sha256;
};

bool isSha256(std::string_view hash) noexcept;
std::optional<std::string> sha256(std::span<const std::uint8_t> bytes);
// Local blob validation: compressed limit, container/framing, complete WIC pixel decode and digest.
// Do not call on a game/render thread while serving requests or painting.
std::optional<ImageInfo> validateImage(std::span<const std::uint8_t> bytes);

} // namespace bedrockops::covers
