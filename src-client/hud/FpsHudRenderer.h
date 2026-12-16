#pragma once

#include "net/ClientNetSession.h"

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
    bool pingRight = false;
};
class FpsHudRenderer {
  public:
    void reset();
    void draw(ui::UiRenderer&, ClientSnapshot const&, HudPreferences const&, bool modal, bool scoreboardHeld);
    void drawInspect(ui::UiRenderer&, std::string_view gunName, bool allowModify, std::string_view returnKey) const;

  private:
    ClientClock::time_point mLastFrame{};
    float mFps = 0;
};
} // namespace gamemod_tacz::client
