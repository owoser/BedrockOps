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
    int load(std::filesystem::path const& path, bool builtin = false);
};
bool isLocalPackPath(std::filesystem::path const& path, bool directory);
}
