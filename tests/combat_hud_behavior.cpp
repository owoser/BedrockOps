#include "hud/ThrowableHudModel.h"
#include "hud/CombatFeedLayout.h"
#include "ui/RosterName.h"

#include <cassert>

using gamemod_tacz::client::hud::shouldShowThrowableHud;
using gamemod_tacz::client::hud::throwableHudCounts;
using gamemod_tacz::client::hud::throwableHudLayout;
using gamemod_tacz::client::ui::pixelViewport;
using gamemod_tacz::client::hud::combatFeedLayout;
using gamemod_tacz::client::hud::combatFeedIconScale;

static void checkThrowableLayout() {
    // 1550 x 998 capture, vanilla hotbar ends near x=1076. Widths simulate the font metrics.
    for (float logical : {.65f, 1.f, 1.25f}) {
        auto const view = pixelViewport(470.f / logical, 303.f / logical, logical, 4.f, {1550, 998});
        assert(std::round(view.guiWidth * view.scale) == 1550);
        auto const hud = throwableHudLayout(view.guiWidth * view.scale, view.guiHeight * view.scale,
                                            view.scale, 29, 47, 144, 31, 16, 19, 160);
        assert(hud.icon.x > 1100 && hud.icon.w == 56 && hud.icon.x + hud.icon.w < hud.name.x);
        assert(hud.name.w >= 144 && hud.name.y + hud.name.h <= hud.current.y);
        assert(hud.separator.x == hud.current.x + hud.current.w + 2 && hud.separator.w == 16);
        assert(hud.separator.y == hud.reserve.y && hud.separator.h == hud.reserve.h);
        assert(hud.reserve.x == hud.separator.x + hud.separator.w + 2);
        assert(hud.hint.x == hud.reserve.x + hud.reserve.w + 14 && hud.hint.y == hud.current.y);
        assert(hud.hint.x + hud.hint.w == 1525 && hud.current.y + hud.current.h <= 975);
    }
    assert(pixelViewport(640, 360, 1, 3, {}).scale == 3);
    assert(pixelViewport(640, 360, 1, 3, {1200, 900}).scale == 3);
    // A short name exposes any leftover separator width or padding after the reserve disappears.
    auto const single = throwableHudLayout(1550, 998, 3.3f, 29, 47, 24, 31, 16, 0, 0);
    assert(single.separator.w == 0 && single.hint.w == 0 && single.reserve.w == 0);
    assert(single.current.x + single.current.w == 1525 && single.icon.x == 1525 - 31 - 10 - 56);
    // One extra pixel of slash width forces only the hint onto the next line.
    auto const exact = throwableHudLayout(1274, 720, 3, 29, 47, 144, 31, 19, 19, 160);
    assert(exact.hint.y == exact.current.y && exact.hint.x + exact.hint.w == 1256);
    auto const wrapped = throwableHudLayout(1274, 720, 3, 29, 47, 144, 31, 20, 19, 160);
    assert(wrapped.separator.w == 20 && wrapped.separator.y == wrapped.current.y);
    assert(wrapped.reserve.x == wrapped.separator.x + wrapped.separator.w + 2);
    assert(wrapped.icon.x > 943 && wrapped.hint.y > wrapped.current.y + wrapped.current.h);
    assert(wrapped.hint.w >= 160 && wrapped.hint.y + wrapped.hint.h == 702);
    for (float w : {640.f, 960.f, 1280.f, 1550.f, 1920.f, 3840.f}) {
        for (float scale : {1.f, 2.f, 3.3f, 4.f, 5.f}) {
            float const h = std::round(w * .5625f);
            if (h / scale < 180.f) continue;
            for (float hint : {0.f, 150.f, 290.f, 800.f}) {
                auto const hud = throwableHudLayout(w, h, scale, 29, 47, 170, 61, hint ? 16 : 0, hint ? 19 : 0, hint);
                assert(hud.current.w == 61 && hud.icon.x >= 14);
                assert((hud.separator.w > 0) == (hint > 0));
                for (auto box : {hud.icon, hud.name, hud.current, hud.separator, hud.reserve, hud.hint}) {
                    if (!box.w) continue;
                    assert(box.x >= 14 && box.y >= 0 && box.x + box.w <= w - 14 && box.y + box.h <= h - 14);
                    assert(box.x >= w * .5f + 102 * scale || box.y + box.h <= h - 72 * scale);
                }
            }
        }
    }
}

int main() {
    using gamemod_tacz::client::ui::rosterName;
    assert(rosterName(false, "BedrockOpsBot12") == "BedrockOpsBot12");
    assert(rosterName(false, "Alex") == "Alex");
    assert(rosterName(true, "BedrockOpsBot1") == "Bot 1");
    assert(rosterName(true, "BedrockOpsBot12345") == "Bot 12345");
    assert(rosterName(true, "BedrockOpsBot") == "[Bot] BedrockOpsBot");
    assert(rosterName(true, "BedrockOpsBot1x") == "[Bot] BedrockOpsBot1x");
    assert(rosterName(true, "Scout") == "[Bot] Scout");
    checkThrowableLayout();
    assert(combatFeedIconScale("tacz:m320", "rpg") == .85f);
    assert(combatFeedIconScale("tacz:rpg7", "rpg") == 1.10f);
    assert(combatFeedIconScale("bedrock_throw:m67_frag", "") == .65f);

    auto const marked = combatFeedLayout(218.f, 23.f, 1.f, true, 101.f, 39.f);
    assert(marked.gap == 4.f);
    assert(marked.markSide == 13.f);
    assert(marked.requiredWidth == marked.iconSide + marked.markSide + 3.f * marked.gap +
                                    marked.killerWidth + marked.victimWidth);

    auto const narrowWithShortVictim = combatFeedLayout(100.f, 14.f, 1.f, false, 100.f, 4.f);
    assert(narrowWithShortVictim.killerWidth > narrowWithShortVictim.textSpace * .90f);
    assert(narrowWithShortVictim.victimWidth < narrowWithShortVictim.textSpace * .10f);
    assert(narrowWithShortVictim.requiredWidth <= 100.01f);

    auto const distinct = throwableHudCounts("bedrock_throw:m67_frag", 2, "bedrock_throw:m18_smoke", 2);
    assert(distinct.current == 2 && distinct.reserve == 2 && distinct.differentType);

    auto const sameType = throwableHudCounts("bedrock_throw:m67_frag", 2, "bedrock_throw:m67_frag", 2);
    assert(sameType.current == 4 && sameType.reserve == 0 && !sameType.differentType);

    auto const single = throwableHudCounts("bedrock_throw:m67_frag", 2, {}, 0);
    assert(single.current == 2 && single.reserve == 0 && !single.differentType);

    auto const depletedReserve = throwableHudCounts("bedrock_throw:m67_frag", 2, "bedrock_throw:m18_smoke", 0);
    assert(depletedReserve.current == 2 && depletedReserve.reserve == 0 && !depletedReserve.differentType);

    auto const empty = throwableHudCounts("bedrock_throw:m67_frag", 0, {}, 0);
    assert(empty.current == 0);
    assert(!shouldShowThrowableHud(true, false, false, false, false, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", empty));

    assert(shouldShowThrowableHud(true, false, false, false, false, false,
                                  "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
    assert(!shouldShowThrowableHud(true, false, false, false, false, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m18_smoke", distinct));
    assert(!shouldShowThrowableHud(true, false, true, false, false, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
    assert(!shouldShowThrowableHud(true, false, false, true, false, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
    assert(!shouldShowThrowableHud(false, false, false, false, false, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
    assert(!shouldShowThrowableHud(true, true, false, false, false, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
    assert(!shouldShowThrowableHud(true, false, false, false, true, false,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
    assert(!shouldShowThrowableHud(true, false, false, false, false, true,
                                   "bedrock_throw:m67_frag", "bedrock_throw:m67_frag", distinct));
}
