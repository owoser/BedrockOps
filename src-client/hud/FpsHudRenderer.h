#pragma once

#include "net/ClientNetSession.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace gamemod_tacz::client {
namespace ui {
class UiRenderer;
}
struct CombatPreferences {
    bool sound = true, hits = true, kills = true, assists = true;
    bool damage = true, text = true, icons = true, chain = true;
    int volume = 70;
};
struct HudPreferences {
    CombatPreferences combat;
    int motion = 2;
    bool overlayWithModal = false;
    bool showPing = true;
    bool pingRight = true;
    bool compass = true;
    int compassLayout = 2; // A above, B below, C between scores
    float heading = 0.f; // Frame-only, clockwise from north.
};
class FpsHudRenderer {
  public:
    void reset();
    void draw(ui::UiRenderer&, ClientSnapshot const&, HudPreferences const&, bool modal, bool scoreboardHeld);
    void drawInspect(ui::UiRenderer&, std::string_view gunName, bool allowModify, std::string_view returnKey) const;

  private:
    struct FfaSideState {
        std::string key;
        int score = 0;
        int rank = 0;
        bool known = false;
        float progress = 0.f;
        float ghost = 0.f;
        ClientClock::time_point scoreAt{};
        ClientClock::time_point progressAt{};
    };
    struct FfaHudState {
        bool active = false;
        bool initialized = false;
        std::int64_t matchId = 0;
        std::string roomCode;
        std::string leadKey;
        FfaSideState left, right;
        ClientClock::time_point rankAt{};
        ClientClock::time_point leadAt{};
        bool swapped = false;
        bool leftWasSelf = false;
    };
    ClientClock::time_point mLastFrame{};
    float mFps = 0;
    FfaHudState mFfa;
    void drawTop(ui::UiRenderer&, HudSnapshot const&, HudPreferences const&, ClientClock::time_point);
    void drawFfaTop(ui::UiRenderer&, HudSnapshot const&, HudPreferences const&, ClientClock::time_point);
    void resetFfa();
};
} // namespace gamemod_tacz::client
