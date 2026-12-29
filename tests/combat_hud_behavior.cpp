#include "hud/ThrowableHudModel.h"
#include "hud/CombatFeedLayout.h"

#include <cassert>

using gamemod_tacz::client::hud::shouldShowThrowableHud;
using gamemod_tacz::client::hud::throwableHudCounts;
using gamemod_tacz::client::hud::combatFeedLayout;
using gamemod_tacz::client::hud::combatFeedIconScale;

int main() {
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
    assert(distinct.current == 2 && distinct.reserve == 2);

    auto const sameType = throwableHudCounts("bedrock_throw:m67_frag", 2, "bedrock_throw:m67_frag", 2);
    assert(sameType.current == 4 && sameType.reserve == 0);

    auto const single = throwableHudCounts("bedrock_throw:m67_frag", 2, {}, 0);
    assert(single.current == 2 && single.reserve == 0);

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
