#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace gamemod_tacz::net {

// The request and reply envelopes carry only bounded metadata; picture bytes use
// their own small, sequential chunks, never a room/admin/player-center snapshot.
inline constexpr std::size_t kMapQueryBytes = 4096;
inline constexpr std::size_t kMapAnswerBytes = 128 * 1024;
inline constexpr std::size_t kMapQueryItems = 16;
inline constexpr std::size_t kMapIdentityBytes = 128;
inline constexpr std::size_t kMapDescriptionBytes = 1024;
inline constexpr std::size_t kMapCoverUrlBytes = 2048;
inline constexpr std::size_t kLocalCoverBytes = 4 * 1024 * 1024;
inline constexpr std::size_t kLocalChunkBytes = 8 * 1024;
inline constexpr std::size_t kLocalChunkPacketBytes = 12 * 1024;
inline constexpr std::size_t kLocalRequestBytes = 256;

static_assert(((kLocalChunkBytes + 2) / 3) * 4 + 512 < kLocalChunkPacketBytes);

enum class MapPresentationScope : std::uint8_t { Template, Room, Admin };

[[nodiscard]] constexpr std::string_view mapPresentationScopeName(MapPresentationScope scope) noexcept {
    switch (scope) {
    case MapPresentationScope::Template: return "template";
    case MapPresentationScope::Room: return "room";
    case MapPresentationScope::Admin: return "admin";
    }
    return {};
}

[[nodiscard]] constexpr std::optional<MapPresentationScope> parseMapPresentationScope(std::string_view value) noexcept {
    if (value == "template") return MapPresentationScope::Template;
    if (value == "room") return MapPresentationScope::Room;
    if (value == "admin") return MapPresentationScope::Admin;
    return std::nullopt;
}

[[nodiscard]] inline bool isMapIdentity(std::string_view text) noexcept {
    return !text.empty() && text.size() <= kMapIdentityBytes && std::ranges::none_of(text, [](unsigned char c) {
        return c < 0x20 || c == 0x7f;
    });
}

[[nodiscard]] inline bool isCoverRequestId(std::string_view text) noexcept {
    return !text.empty() && text.size() <= 80 && std::ranges::all_of(text, [](char c) {
        return (c >= '0' && c <= '9') || c == '-' || c == ':';
    });
}

[[nodiscard]] inline bool isLocalCoverHash(std::string_view text) noexcept {
    return text.size() == 64 && std::ranges::all_of(text, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

[[nodiscard]] inline nlohmann::json parseCoverAction(std::string_view raw) {
    // The deepest legitimate action is a single array of scalar IDs.
    int depth = 0;
    bool inString = false, escaped = false;
    for (char c : raw) {
        if (inString) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') inString = false;
        } else if (c == '"') inString = true;
        else if (c == '{' || c == '[') {
            if (++depth > 2) return {};
        } else if (c == '}' || c == ']') {
            if (--depth < 0) return {};
        }
    }
    auto payload = nlohmann::json::parse(raw, nullptr, false);
    return payload.is_object() ? std::move(payload) : nlohmann::json{};
}

[[nodiscard]] inline std::string_view mapStringField(nlohmann::json const& payload, char const* key) {
    auto const it = payload.find(key);
    if (it == payload.end()) return {};
    auto const* field = it->get_ptr<std::string const*>();
    return field ? std::string_view(*field) : std::string_view{};
}

[[nodiscard]] inline std::string_view localCoverHash(nlohmann::json const& presentation) {
    auto const cover = presentation.find("cover");
    if (cover == presentation.end() || mapStringField(*cover, "source") != "local") return {};
    auto const hash = mapStringField(*cover, "sha256");
    return isLocalCoverHash(hash) ? hash : std::string_view{};
}

[[nodiscard]] inline nlohmann::json boundedMapPresentation(nlohmann::json const& presentation) {
    auto description = mapStringField(presentation, "description");
    if (description.size() > kMapDescriptionBytes) description = {};
    nlohmann::json cover{{"source", "none"}, {"url", ""}, {"revision", std::uint64_t{0}}, {"sha256", ""}};
    if (auto const input = presentation.find("cover"); input != presentation.end() && input->is_object()) {
        auto const source = mapStringField(*input, "source");
        auto const url = mapStringField(*input, "url");
        auto const hash = mapStringField(*input, "sha256");
        auto const revision = input->find("revision");
        if (source == "local" && isLocalCoverHash(hash)) {
            cover["source"] = "local";
            cover["sha256"] = hash;
        } else if (source == "remote" && url.size() <= kMapCoverUrlBytes &&
                   (url.starts_with("https://") || url.starts_with("http://"))) {
            cover["source"] = "remote";
            cover["url"] = url;
            if (isLocalCoverHash(hash)) cover["sha256"] = hash;
        }
        if (revision != input->end() && revision->is_number_unsigned()) cover["revision"] = *revision;
    }
    auto const revision = presentation.find("revision");
    nlohmann::json projection{{"description", description}, {"cover", std::move(cover)},
        {"revision", revision != presentation.end() && revision->is_number_unsigned() ? *revision
                                                                                    : nlohmann::json(std::uint64_t{0})}};
    if (presentation.is_object() && presentation.value("coverDisabled", nlohmann::json(false)) == true)
        projection["coverDisabled"] = true;
    return projection;
}

[[nodiscard]] inline std::string encodeLocalCoverChunk(std::span<std::uint8_t const> bytes) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    if (bytes.empty() || bytes.size() > kLocalChunkBytes) return encoded;
    encoded.reserve(((bytes.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        auto const a = bytes[i];
        bool const hasB = i + 1 < bytes.size(), hasC = i + 2 < bytes.size();
        auto const b = hasB ? bytes[i + 1] : 0;
        auto const c = hasC ? bytes[i + 2] : 0;
        encoded += alphabet[a >> 2];
        encoded += alphabet[((a & 3) << 4) | (b >> 4)];
        encoded += hasB ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
        encoded += hasC ? alphabet[c & 63] : '=';
    }
    return encoded;
}

enum class LocalChunkResult { Invalid, Partial, Complete };

class LocalCoverAssembler {
public:
    // Size, order, duplicate, canonical encoding and length are verified before
    // accepting anything into the final buffer. The cache verifies hash/image.
    [[nodiscard]] LocalChunkResult append(std::size_t offset, std::size_t total, std::string_view encoded) {
        if (total == 0 || total > kLocalCoverBytes || offset >= total || offset != mBytes.size() ||
            (mTotal != 0 && total != mTotal)) return LocalChunkResult::Invalid;
        auto const count = std::min(kLocalChunkBytes, total - offset);
        if (encoded.size() != ((count + 2) / 3) * 4) return LocalChunkResult::Invalid;
        std::vector<std::uint8_t> decoded;
        decoded.reserve(count);
        constexpr auto sextet = [](char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            return c == '+' ? 62 : (c == '/' ? 63 : -1);
        };
        for (std::size_t i = 0; i < encoded.size(); i += 4) {
            auto const a = sextet(encoded[i]), b = sextet(encoded[i + 1]);
            if (a < 0 || b < 0) return LocalChunkResult::Invalid;
            auto const left = count - decoded.size();
            decoded.push_back(static_cast<std::uint8_t>((a << 2) | (b >> 4)));
            if (left == 1) {
                if (encoded[i + 2] != '=' || encoded[i + 3] != '=' || (b & 15) != 0)
                    return LocalChunkResult::Invalid;
                break;
            }
            auto const c = sextet(encoded[i + 2]);
            if (c < 0) return LocalChunkResult::Invalid;
            decoded.push_back(static_cast<std::uint8_t>((b << 4) | (c >> 2)));
            if (left == 2) {
                if (encoded[i + 3] != '=' || (c & 3) != 0) return LocalChunkResult::Invalid;
                break;
            }
            auto const d = sextet(encoded[i + 3]);
            if (d < 0) return LocalChunkResult::Invalid;
            decoded.push_back(static_cast<std::uint8_t>((c << 6) | d));
        }
        if (mTotal == 0) {
            mBytes.reserve(total);
            mTotal = total;
        }
        mBytes.insert(mBytes.end(), decoded.begin(), decoded.end());
        return mBytes.size() == mTotal ? LocalChunkResult::Complete : LocalChunkResult::Partial;
    }

    [[nodiscard]] std::vector<std::uint8_t> take() {
        if (mTotal == 0 || mBytes.size() != mTotal) return {};
        mTotal = 0;
        return std::exchange(mBytes, {});
    }

private:
    std::size_t mTotal = 0;
    std::vector<std::uint8_t> mBytes;
};

} // namespace gamemod_tacz::net
