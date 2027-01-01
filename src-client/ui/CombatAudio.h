#pragma once
#include "ui/CombatSounds.h"
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace gamemod_tacz::client {
struct ClientSnapshot;
struct CombatPreferences;
namespace ui {
class CombatAudio {
    struct Mixer;
    std::unique_ptr<Mixer> mixer;
    std::filesystem::path root;
    std::vector<CombatPack> packs;
    uint64_t lastSerial = 0;
  public:
    CombatAudio();
    ~CombatAudio();
    std::string selected, title, status;
    void load(std::filesystem::path const& modDir);
    void reload();
    void step(int direction);
    void openFolder();
    void exportExample();
    void preview(CombatSounds::Slot slot, int volume);
    void close();
    void consume(ClientSnapshot const&, CombatPreferences const&);
};
}
}
