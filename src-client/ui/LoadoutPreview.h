#pragma once

#include "UiRenderer.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace gamemod_tacz::client::ui::loadout_preview {

struct FiveSlots {
    Rect primary;
    Rect secondary;
    Rect throwableA;
    Rect throwableB;
    Rect heavy;
};

inline FiveSlots layout(Rect area, bool deployment) {
    constexpr float gap = 3.f;
    float const rowHeight = deployment ? (area.h - gap * 2.f) / 3.f : (area.h - gap * 3.f) / 4.f;
    float const pairWidth = (area.w - gap) * .5f;
    float const gunWidth = deployment ? pairWidth : area.w;
    float y = area.y;
    Rect primary{area.x, y, gunWidth, rowHeight};
    Rect secondary{deployment ? area.x + pairWidth + gap : area.x,
                   deployment ? y : y + rowHeight + gap, gunWidth, rowHeight};
    y += deployment ? rowHeight + gap : 2.f * (rowHeight + gap);
    Rect throwableA{area.x, y, pairWidth, rowHeight};
    Rect throwableB{area.x + pairWidth + gap, y, pairWidth, rowHeight};
    y += rowHeight + gap;
    return {primary, secondary, throwableA, throwableB, {area.x, y, area.w, rowHeight}};
}

template <class Renderer, class DrawArt>
void drawSlot(Renderer& r, Rect b, std::string_view label, std::string_view name, bool empty,
              bool enabled, bool locked, std::string_view reason, int count, DrawArt&& drawArt) {
    r.drawCard(b);
    r.fill({b.x, b.y + 1.f, 2.f, std::max(0.f, b.h - 2.f)}, enabled ? Cyan : Muted);
    if (b.w < 24.f || b.h < 24.f) {
        if (empty) {
            std::string text = std::string(label) + " · 未装备";
            if (!reason.empty()) text += " · " + std::string(reason);
            r.text({b.x + 3.f, b.y + 1.f, std::max(1.f, b.w - 6.f), std::max(1.f, b.h - 2.f)}, text, Muted);
            return;
        }
        float const iconW = b.w >= 84.f && b.h >= 16.f ? std::min(14.f, b.h - 2.f) : 0.f;
        float const countW = count >= 0 ? std::min(25.f, b.w * .34f) : 0.f;
        if (iconW > 0.f) {
            Rect const icon{b.x + 2.f, b.y + (b.h - iconW) * .5f, iconW, iconW};
            drawArt(icon);
        }
        float const textX = b.x + 3.f + iconW;
        float const textW = std::max(1.f, b.x + b.w - textX - countW - 3.f);
        r.text({textX, b.y + 1.f, textW, std::max(1.f, b.h - 2.f)}, name,
               enabled ? White : locked ? Muted : Amber);
        if (count >= 0)
            r.text({b.x + b.w - countW - 2.f, b.y + 1.f, countW, std::max(1.f, b.h - 2.f)},
                   count == 0 ? "×0" : "×" + std::to_string(count), Muted, .8f, Align::Right);
        return;
    }
    if (empty) {
        for (float x = b.x + 5.f; x < b.x + b.w - 4.f; x += 8.f)
            r.fill({x, b.y + 1.f, std::min(4.f, b.x + b.w - 4.f - x), 1.f}, Muted);
        r.text({b.x + 6.f, b.y + 2.f, b.w - 12.f, 12.f}, label, Muted);
        std::string emptyText = "未装备";
        if (!reason.empty()) emptyText += " · " + std::string(reason);
        r.text({b.x + 6.f, b.y + 14.f, b.w - 12.f, std::max(1.f, b.h - 16.f)}, emptyText, Muted);
        if (locked) r.icon({b.x + b.w - 13.f, b.y + 2.f, 10.f, 10.f}, "ui_lock.png", Muted, "L", true);
        return;
    }
    float const iconW = std::min(62.f, b.w * .31f);
    Rect const icon{b.x + 4.f, b.y + 3.f, iconW, std::max(12.f, b.h - 6.f)};
    drawArt(icon);
    float const tx = icon.x + icon.w + 5.f;
    float const tw = std::max(10.f, b.x + b.w - tx - 4.f);
    float const lockW = locked ? 14.f : 0.f;
    float const countW = count >= 0 ? 22.f : 0.f;
    float const labelW = std::max(1.f, tw - lockW - countW);
    r.text({tx, b.y + 2.f, labelW, 12.f}, label, enabled ? Cyan : Muted);
    if (count >= 0)
        r.text({tx + labelW, b.y + 2.f, countW, 12.f}, count == 0 ? "×0" : "×" + std::to_string(count),
               Muted, .8f, Align::Right);
    r.text({tx, b.y + 14.f, std::max(1.f, tw - lockW), std::max(1.f, b.h - 15.f)}, name,
           enabled ? White : locked ? Muted : Amber);
    if (locked) r.icon({b.x + b.w - 13.f, b.y + 2.f, 10.f, 10.f}, "ui_lock.png", Muted, "L", true);
}

} // namespace gamemod_tacz::client::ui::loadout_preview
