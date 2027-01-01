#pragma once
#include <filesystem>
#include <memory>

namespace gamemod_tacz::client::ui {
enum class Cue { Hover, Tap, Confirm, Back, Error, Silent };

// Owns a private mixer. No changes to Minecraft's master volume or other audio sessions.
class MenuAudio {
    struct Mixer;
    std::unique_ptr<Mixer> mixer;
  public:
    MenuAudio();
    ~MenuAudio();
    void load(std::filesystem::path const&);
    void close();
    void play(Cue cue, float gain);
};
} // namespace gamemod_tacz::client::ui
