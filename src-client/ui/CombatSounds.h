#pragma once
#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace gamemod_tacz::client::ui {
struct CombatSounds {
    enum Slot { Hit, Kill, Head, Assist, Far, Count };
    std::array<std::vector<short>, Count> pcm;
    std::string title, author;
    // Exports a playable five-event example. Never uses names supplied in a pack.
    std::string exportExample(std::filesystem::path const& root) const;
    int load(std::filesystem::path const& path, bool builtin = false);
};
struct CombatPack {
    std::string id;
    std::filesystem::path path;
    bool builtin;
    static constexpr char defaultId[] = "@builtin:WZ3";
};
std::vector<CombatPack> discoverCombatPacks(std::filesystem::path const& modDir, std::string& selected);
bool isLocalPackPath(std::filesystem::path const& path, bool directory);
}
