#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace gamemod_tacz {

enum class MapCoverSource { None, Remote, Local };
inline constexpr std::size_t kMaxMapDescriptionCharacters = 120;
inline constexpr std::uint64_t kMaxMapPresentationRevision = (std::uint64_t{1} << 53) - 1;

struct MapCoverRef {
    MapCoverSource source = MapCoverSource::None;
    std::string url;
    std::uint64_t revision = 0;
    std::string sha256;
    bool operator==(MapCoverRef const&) const = default;
};

struct MapPresentation {
    std::string description;
    MapCoverRef cover;
    std::uint64_t revision = 0;
    bool operator==(MapPresentation const&) const = default;
};

[[nodiscard]] inline bool validMapDescription(std::string_view text) noexcept {
    if (text.size() > 4 * kMaxMapDescriptionCharacters) return false;
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size();) {
        auto const first = static_cast<unsigned char>(text[i++]);
        unsigned int value = first;
        unsigned int min = 0;
        unsigned int tails = 0;
        if (first >= 0xC2 && first <= 0xDF) { value &= 0x1F; min = 0x80; tails = 1; }
        else if (first >= 0xE0 && first <= 0xEF) { value &= 0x0F; min = 0x800; tails = 2; }
        else if (first >= 0xF0 && first <= 0xF4) { value &= 0x07; min = 0x10000; tails = 3; }
        else if (first >= 0x80) return false;
        if (tails > text.size() - i) return false;
        while (tails-- != 0) {
            auto const next = static_cast<unsigned char>(text[i++]);
            if ((next & 0xC0) != 0x80) return false;
            value = (value << 6) | (next & 0x3F);
        }
        if (value < min || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)
            || (value < 0x20 && value != '\n' && value != '\t') || (value >= 0x7F && value <= 0x9F)
            || ++count > kMaxMapDescriptionCharacters) return false;
    }
    return true;
}

[[nodiscard]] inline std::uint64_t readMapRevision(nlohmann::json const& j) {
    if (!j.is_number_unsigned() && (!j.is_number_integer() || j.get<std::int64_t>() < 0)) {
        throw std::invalid_argument("invalid map presentation revision");
    }
    auto const value = j.get<std::uint64_t>();
    if (value > kMaxMapPresentationRevision) throw std::invalid_argument("map presentation revision is too large");
    return value;
}

inline void to_json(nlohmann::json& j, MapCoverRef const& cover) {
    j = {{"source", cover.source == MapCoverSource::Remote ? "remote" : cover.source == MapCoverSource::Local ? "local" : "none"},
         {"url", cover.url}, {"revision", cover.revision}, {"sha256", cover.sha256}};
}

inline void from_json(nlohmann::json const& j, MapCoverRef& cover) {
    MapCoverRef parsed;
    auto const source = j.at("source").get<std::string>();
    if (source == "remote") parsed.source = MapCoverSource::Remote;
    else if (source == "local") parsed.source = MapCoverSource::Local;
    else if (source != "none") throw std::invalid_argument("unknown cover source");
    parsed.url = j.value("url", std::string{});
    parsed.sha256 = j.value("sha256", std::string{});
    if (j.contains("revision")) parsed.revision = readMapRevision(j.at("revision"));
    cover = std::move(parsed);
}

inline void to_json(nlohmann::json& j, MapPresentation const& presentation) {
    j = {{"description", presentation.description}, {"cover", presentation.cover}, {"revision", presentation.revision}};
}

inline void from_json(nlohmann::json const& j, MapPresentation& presentation) {
    MapPresentation parsed;
    parsed.description = j.value("description", std::string{});
    if (!validMapDescription(parsed.description)) throw std::invalid_argument("invalid map description");
    if (j.contains("cover")) j.at("cover").get_to(parsed.cover);
    if (j.contains("revision")) parsed.revision = readMapRevision(j.at("revision"));
    else parsed.revision = parsed.cover.revision;
    if (parsed.cover.revision > parsed.revision) throw std::invalid_argument("cover revision exceeds map presentation revision");
    presentation = std::move(parsed);
}

// A history/settlement image may resolve only from the client's exact cached digest.
[[nodiscard]] inline MapPresentation historicalMapPresentation(MapPresentation presentation) {
    presentation.revision = 0;
    if (presentation.cover.sha256.empty()) presentation.cover = {};
    else {
        presentation.cover.url.clear();
        presentation.cover.revision = 0;
    }
    return presentation;
}

} // namespace gamemod_tacz
