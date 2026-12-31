#pragma once

#include <array>
#include <string>
#include <string_view>

namespace gamemod_tacz::client::ui {
struct Shortcuts {
    enum Action { Hub, Scores, Throwable, Settings, Count };
    static constexpr std::array<std::string_view, Count> labels{"玩家中心", "计分板", "切换投掷物", "全局设置"};
    static constexpr int tabCode = 9;
    static constexpr int settingsCode = 0x79; // VK_F10, independent of keyboard text input.
    std::array<int, Count> key{'K', tabCode, '3', settingsCode};

    // The LL event carries a Windows virtual key, independent of keyboard text input.
    static constexpr bool allowed(int code, Action action) {
        if (code == tabCode) return action == Scores;
        if (code >= '0' && code <= '9') return action == Throwable && code == '3';
        if (code >= 0x70 && code <= 0x7b) return true; // F1–F12
        if (code >= 0x60 && code <= 0x69) return true; // numeric keypad
        if (code < 'A' || code > 'Z') return false;
        return std::string_view("WASDEQTZ").find(static_cast<char>(code)) == std::string_view::npos;
    }
    constexpr bool valid() const {
        for (int i = 0; i < Count; ++i) {
            if (!allowed(key[i], static_cast<Action>(i))) return false;
            for (int j = 0; j < i; ++j) if (key[i] == key[j]) return false;
        }
        return true;
    }
    // Only migrate defaults from the old layout. A new explicit H or F8 must survive reload.
    constexpr void migrateDefaults(bool oldLayout, bool hasSettings) {
        auto const available = [&](Action action, int code) {
            for (int i = 0; i < Count; ++i)
                if (i != action && key[i] == code) return false;
            return true;
        };
        if (oldLayout && key[Hub] == 'H' && available(Hub, 'K')) key[Hub] = 'K';
        if (oldLayout && key[Settings] == 0x77 && available(Settings, settingsCode))
            key[Settings] = settingsCode;
        if (!hasSettings && !available(Settings, settingsCode)) {
            for (int code = 0x70; code <= 0x7b; ++code)
                if (available(Settings, code)) { key[Settings] = code; break; }
        }
    }
    std::string name(Action action) const {
        int const code = key[action];
        if (code == tabCode) return "Tab";
        if (code >= 0x70) return "F" + std::to_string(code - 0x6f);
        if (code >= 0x60) return "Num" + std::to_string(code - 0x60);
        return std::string(1, static_cast<char>(code));
    }
};
} // namespace gamemod_tacz::client::ui
