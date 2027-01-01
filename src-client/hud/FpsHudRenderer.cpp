#include "hud/FpsHudRenderer.h"
#include "hud/CombatFeedLayout.h"
#include "hud/ThrowableHudModel.h"

#include "integration/ClientTaczGateway.h"
#include "ui/JsonView.h"
#include "ui/RosterName.h"
#include "ui/UiRenderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace gamemod_tacz::client {
namespace {
using namespace ui;
using namespace std::chrono_literals;

Color teamColor(unsigned team) {
    return team == 1 ? Red : team == 2 ? Blue : White;
}
Color teamColor(Json const& row) {
    auto const team = data::str(row, "team");
    return team == "red" ? Red
           : team == "blue"
               ? Blue
               : teamColor(static_cast<unsigned>(data::integer(row, "team", data::integer(row, "owner"))));
}
Color faded(Color color, float a) {
    color.a *= a;
    return color;
}
void drawEnding(UiRenderer& r, HudSnapshot const& state, float y) {
    auto title = data::str(state.objective, "endingTitle");
    if (title.empty()) {
        // An older server may only provide the FFA winner name (no result summary).
        auto const winner = data::str(state.objective, "winnerName");
        title = winner.empty() ? "对局结束" : winner + " 获胜";
    }
    auto const reason = data::str(state.objective, "endingReason");
    auto const mvp = data::str(state.objective, "mvpName");
    auto const team = data::str(state.objective, "winnerTeam");
    auto const tint = team == "red" ? Red : team == "blue" ? Blue : Amber;
    auto const width = std::min(460.f, r.width - 16.f);
    if (width <= 0.f) return;
    Rect const result{(r.width - width) * .5f, y, width, reason.empty() && mvp.empty() ? 23.f : (mvp.empty() || reason.empty()) ? 43.f : 61.f};
    r.drawPanel(result, tint);
    r.text({result.x + 8.f, y + 2.f, result.w - 16.f, 19.f}, title, tint, 1.5f, Align::Center);
    if (!reason.empty()) {
        Rect const badge{result.x + 5.f, y + 23.f, result.w - 10.f, 15.f};
        r.fill(badge, Back);
        r.fill({badge.x, badge.y, 1.f, badge.h}, tint);
        r.text(badge.inset(3.f), reason, White, 1.f, Align::Center);
    }
    if (!mvp.empty()) {
        auto const line = reason.empty() ? y + 23.f : y + 42.f;
        r.text({result.x + 8, line, result.w - 16, 15}, "全场最佳：" + mvp, Amber, .95f, Align::Center);
    }
}
void shadowLabel(UiRenderer& r, Rect b, std::string_view label, Color tint, float size, Align align = Align::Center) {
    r.text({b.x + 1, b.y + 1, b.w, b.h}, label, {0, 0, 0, tint.a * .8f}, size, align);
    r.text(b, label, tint, size, align);
}

float metricsWidth(float width) { return width >= 740 ? 176.f : width >= 540 ? 122.f : 68.f; }
struct TopLayout {
    float available, tape, offset, extra;
    bool split;
};
TopLayout topLayout(float width, HudPreferences const& p, bool ending) {
    float const available = width - (p.metricsVisible() ? 2 * (metricsWidth(width) + 12) : 16);
    if (!p.compass || ending) return {available, 0, 0, 0, false};
    bool const split = p.compassLayout == 2;
    float const tape =
        split ? std::clamp(available - 176.f, 106.f, 236.f) : std::min(available, p.compassLayout == 0 ? 360.f : 320.f);
    return {available, tape, p.compassLayout == 0 ? 30.f : 0.f, split ? 0.f : 30.f, split};
}

void drawCompass(UiRenderer& r, HudPreferences const& p, TopLayout const& layout, bool ffa) {
    if (!layout.tape) return;
    constexpr std::string_view names[]{"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
    constexpr Color gold{1, .82f, .38f};
    float const mid = r.width * .5f, y = p.compassLayout == 1 ? (ffa ? 54.f : 42.f) : 5.f;
    float const half = layout.tape * .5f;
    float const scale = layout.tape / (layout.split ? 90.f : 120.f);
    // Work on unwrapped degrees so the tape is continuous across north.
    int const base = static_cast<int>(p.heading / 5) * 5;
    for (int a = base - 60; a <= base + 60; a += 5) {
        float const dx = (a - p.heading) * scale, dist = std::abs(dx);
        if (dist >= half) continue;
        int const bearing = (a + 360) % 360;
        bool const cardinal = bearing % 45 == 0, numbered = bearing % 15 == 0;
        float const fade = std::clamp((half - dist) / (half * .24f), 0.f, 1.f);
        float const h = cardinal ? 9.f : numbered ? 6.f : 3.f;
        float const x = mid + dx;
        if (dist > 2) {
            r.fill({x, y + 10 - h, 1, h}, {0, 0, 0, .55f * fade});
            r.fill({x - 1, y + 9 - h, 1, h}, faded(White, fade));
        }
        if (layout.tape < 160 || !numbered || dist < 23 || dist > half - 9 || (!cardinal && scale < 1.65f)) continue;
        auto const label = cardinal ? std::string(names[bearing / 45]) : std::to_string(bearing);
        auto const alpha = fade * std::clamp((dist - 23) / 7.f, 0.f, 1.f);
        shadowLabel(r, {x - 13, y + 9, 26, 14}, label, faded(bearing == 0 ? Cyan : White, alpha),
                    cardinal ? .83f : .72f);
    }
    for (int i = 0; i < 3; ++i)
        r.fill({mid - 3 + i, y + i, 7.f - 2 * i, 1}, gold);
    r.fill({mid, y + 3, 1, 6}, gold);
    auto const direction = static_cast<int>((p.heading + 22.5f) / 45.f) % 8;
    // A short tape can hide both adjacent cardinals. Keep the bearing readable.
    auto const degrees = std::format("{:03}°", std::lround(p.heading) % 360);
    if (layout.tape < 160)
        shadowLabel(r, {mid - 25, y + 9, 50, 15}, std::format("{} {}", names[direction], degrees), gold, .78f);
    else
        shadowLabel(r, {mid - 18, y + 9, 36, 15}, degrees, gold, .98f);
}

float drawMetrics(UiRenderer& r, ClientSnapshot const& s, HudPreferences const& p, float fps) {
    if (!p.metricsVisible()) return 0;
    Color const ping = s.pingMs < 0 ? Muted : s.pingMs <= 60 ? Green : s.pingMs <= 120 ? Amber : Red;
    Color const tps = s.tps100 < 0 ? Muted : s.tps100 >= 1900 ? Green : s.tps100 >= 1600 ? Amber : Red;
    Color const mspt = s.mspt100 < 0 ? Muted : s.mspt100 < 3500 ? Green : s.mspt100 <= 5000 ? Amber : Red;
    auto const number = [](int n) { return n < 0 ? std::string("—") : std::to_string(n); };
    auto const decimal = [](int n) { return n < 0 ? std::string("—") : std::format("{}.{:02}", n / 100, n % 100); };
    struct Field {
        std::string_view label;
        std::string value;
        Color tint;
        float labelW, valueW;
    };
    constexpr float gap = 10, inset = 4, height = 13;
    std::array<Field, 3> row;
    size_t count = 0;
    float y = 5, width = 0;
    auto flush = [&] {
        float x = p.pingRight ? r.width - 6 - width : 6.f;
        for (size_t i = 0; i < count; ++i) {
            auto const& f = row[i];
            Rect const box{x, y, f.labelW, height};
            if (f.label.empty()) r.icon(box, pingIcon(s.pingMs), ping, "|", true);
            else shadowLabel(r, box, f.label, {.84f, .89f, .91f}, .75f, Align::Left);
            x += f.labelW + inset;
            shadowLabel(r, {x, y, f.valueW, height}, f.value, f.tint, .79f, Align::Left);
            x += f.valueW + gap;
        }
        y += height + 3;
        count = 0;
        width = 0;
    };
    auto field = [&](std::string_view label, std::string value, Color tint) {
        // Allow one logical pixel for snapping each text box to the GUI grid.
        float const lw = label.empty() ? 12.f : r.textWidth(label, .75f, height) + 1;
        float const vw = r.textWidth(value, .79f, height) + 1;
        float const size = lw + inset + vw;
        if (count && (count == row.size() || width + gap + size > metricsWidth(r.width))) flush();
        width += (count ? gap : 0) + size;
        row[count++] = {label, std::move(value), tint, lw, vw};
    };
    if (p.latency) field({}, number(s.pingMs) + " ms", ping);
    if (p.jitter) field("JIT", number(s.pingMs < 0 ? -1 : s.jitterMs), White);
    if (p.fps) field("FPS", number(fps > 0 ? static_cast<int>(std::round(fps)) : -1), White);
    if (p.tps) field("TPS", decimal(s.tps100), tps);
    if (p.mspt) field("MSPT", decimal(s.mspt100), mspt);
    if (count) flush();
    return y - 3;
}

void drawTeamTop(UiRenderer& r, HudSnapshot const& state, ClientClock::time_point now, TopLayout const& layout) {
    float const x = r.width * .5f - 104;
    float const mid = r.width * .5f;
    auto const left = state.blueScore;
    auto const right = state.redScore;
    int secs = std::clamp(state.timeRemainingSec, 0, 86400);
    if (state.phase == net::HudPhase::InGame && state.received != ClientClock::time_point{}) {
        auto const elapsed =
            static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - state.received).count());
        secs = std::max(0, secs - std::max(0, elapsed));
    }
    bool const goal = state.targetScore > 0;
    auto const time = std::format("{:02}:{:02}", secs / 60, secs % 60);
    auto const center = goal ? std::to_string(state.targetScore) : time;
    float const gap = layout.split ? layout.tape * .5f + 5 : std::max(20.f, 6.f + center.size() * 4.5f);
    float const wing = std::min(82.f, layout.available * .5f - gap);
    float const y0 = layout.offset;
    r.artwork({mid - gap - wing, 6 + y0, wing, 20}, "score_teal.png");
    r.artwork({mid + gap, 6 + y0, wing, 20}, "score_orange.png");
    auto const score = [&](int value, float direction) {
        float const w = std::min(48.f, wing);
        auto const cx = mid + direction * (gap + w * .5f);
        shadowLabel(r, {cx - w * .5f, 5 + y0, w, 20}, std::to_string(value), White, value >= 1000 ? 1.1f : 1.48f);
    };
    score(left, -1);
    score(right, 1);
    if (layout.split) {
        shadowLabel(r, {mid - gap, 28, 2 * gap, 14}, goal ? center + "  ·  " + time : time, White, .94f);
    } else {
        shadowLabel(r, {mid - gap, 6 + y0, 2 * gap, 20}, center, White, 1.22f);
        if (goal) shadowLabel(r, {mid - 38, 21 + y0, 76, 20}, time, White, .97f);
    }
    float y = 43 + layout.extra;
    if (state.phase == net::HudPhase::MatchEnd) {
        drawEnding(r, state, y);
        return;
    }
    if (state.mode == net::HudMode::Domination) {
        auto const& canonical = data::list(state.objective, "zones");
        auto const& zones = canonical.empty() ? data::list(state.objective, "points") : canonical;
        for (std::size_t i = 0; i < 3; ++i) {
            auto const label = std::string(1, static_cast<char>('A' + i));
            auto const at = std::ranges::find_if(zones, [&](Json const& zone) {
                auto const id = data::str(zone, "id", data::str(zone, "name"));
                return id == label || (id.starts_with("capture_") && id.back() == static_cast<char>('a' + i));
            });
            auto const& zone = at != zones.end() ? *at : data::field(state.objective, label);
            Rect cell{x + 4 + i * 68, y, 64, 15};
            auto const tint = teamColor(zone);
            auto const contested = data::boolean(zone, "contested");
            r.drawBadge(cell, contested ? label + "  争夺中" : label, contested ? Amber : tint);
            r.drawProgressBar({cell.x, cell.y + 13, cell.w, 2}, data::real(zone, "progress"), tint);
        }
        y += 18;
    } else if (state.mode == net::HudMode::SearchDestroy) {
        auto const label =
            data::str(state.objective, "label",
                      data::boolean(state.objective, "bombPlanted")
                          ? "炸弹已安放 · " + data::str(state.objective, "bombSite")
                          : std::format("爆破目标  /  回合 {}", data::integer(state.objective, "roundNumber", 1)));
        r.drawBadge({x + 25, y, 158, 14}, label, Amber);
        r.icon({x + 28, y, 14, 14}, "hud_bomb_plant.png", Amber, "!");
        r.drawProgressBar({x + 26, y + 13, 156, 2}, data::real(state.objective, "progress"), Amber);
        y += 18;
    }
    if (state.spectator || state.phase == net::HudPhase::Spectating) {
        r.drawBadge({x + 50, y, 108, 14}, "观战模式", Amber);
        r.icon({x + 52, y, 14, 14}, "hud_spectate.png", Amber, "O");
    } else if (state.phase == net::HudPhase::Countdown || state.phase == net::HudPhase::RoundEnd) {
        r.drawBadge({x + 50, y, 108, 14}, state.phase == net::HudPhase::Countdown ? "部署中" : "回合结束", Amber);
    }
}
void drawFadeProgress(UiRenderer& r, Rect bar, float ratio, float ghostFrom, float ghostAge, Color tint,
                      bool fillFromLeft, float pulse, float breath) {
    if (!(bar.w > 0.f && bar.h > 0.f)) return;
    ratio = std::clamp(ratio, 0.f, 1.f);
    ghostFrom = std::clamp(ghostFrom, 0.f, 1.f);
    r.fill(bar, {.015f, .02f, .025f, .86f});
    constexpr int segments = 20;
    float const w = bar.w / static_cast<float>(segments);
    auto const xAt = [&](int i) {
        return fillFromLeft ? bar.x + static_cast<float>(i) * w : bar.x + bar.w - static_cast<float>(i + 1) * w;
    };
    for (int i = 0; i < segments; ++i) {
        float const t = (static_cast<float>(i) + .5f) / static_cast<float>(segments);
        float const a = ratio > t ? std::clamp((.18f + .80f * t) * (.90f + .20f * breath) +
                                                    .16f * pulse * (.4f + .6f * t), 0.f, 1.f)
                                  : .13f * (1.f - t);
        r.fill({xAt(i), bar.y, w + .35f, bar.h}, faded(tint, a));
    }
    if (ratio > 0.f && bar.w >= 1.f) {
        float const tip = fillFromLeft ? bar.x + bar.w * ratio - 1.f : bar.x + bar.w * (1.f - ratio);
        r.fill({std::clamp(tip, bar.x, bar.x + bar.w - 1.f), bar.y, 1.5f, bar.h}, {1.f, 1.f, 1.f, .92f});
    }
    if (ghostAge >= 0.f && ghostAge < .60f && ratio > ghostFrom) {
        float const a = fillFromLeft ? bar.x + bar.w * ghostFrom : bar.x + bar.w * (1.f - ghostFrom);
        float const b = fillFromLeft ? bar.x + bar.w * ratio : bar.x + bar.w * (1.f - ratio);
        r.fill({std::min(a, b), bar.y, std::abs(b - a), bar.h},
               {1.f, 1.f, 1.f, .30f * (1.f - ghostAge / .60f)});
    }
}
void drawPersonal(UiRenderer& r, ClientSnapshot const& s, HudPreferences const& p, ClientClock::time_point now) {
    auto const& opt = p.combat;
    auto age = [&](auto const& event) { return std::chrono::duration<float>(now-event.received).count(); };
    constexpr Color gold{1.f,.81f,.31f}, teal{.42f,1.f,.90f};
    float const cx = r.width/2, cy = r.height/2;
    int row = 0;
    for (auto it = s.combat.rbegin(); it != s.combat.rend() && row < 4; ++it) {
        auto const& e = *it;
        float const t = age(e);
        if (t >= 2.f) break;
        float const a = p.motion ? std::min(1.f,(2.f-t)*3.f) : 1.f;
        float const shift = p.motion == 2 ? 6.f*std::pow(std::max(0.f,1.f-t*7),2.f) : 0.f;
        auto line = [&](std::string const& text, Color tint, float scale) {
            if (row >= 4) return;
            Rect box{cx+19+shift, cy+9+row++*13.f,cx-23-shift,13};
            r.text({box.x+1,box.y+1,box.w,box.h},text,{0,0,0,.83f*a},scale);
            r.text(box,text,faded(tint,a),scale);
        };
        if (opt.text && (e.kill || e.assist)) {
            std::string action = e.assist ? "击杀助攻" : e.revenge ? "复仇击杀" : e.headshot ? "爆头击杀" : "击杀";
            if (e.revenge && e.headshot) action += " · 爆头";
            if (e.score) action += std::format("  {:+}",e.score);
            if (opt.chain && e.chain > 1) action += std::format("  ·  {} 连杀",e.chain);
            line(action, e.assist ? teal : e.headshot ? gold : White, 1.08f);
        }
        if (opt.damage && e.damage > 0) {
            auto amount = std::format("{:.2f}",e.damage);
            if (amount == "0.00") amount = "<0.01";
            else {
                while (amount.ends_with('0')) amount.pop_back();
                if (amount.ends_with('.')) amount.pop_back();
            }
            line("伤害  " + amount, White, .94f);
        }
        if (opt.text && e.kill) {
            if (e.ammo > 0) line(std::format("备弹 +{}", e.ammo), teal, .94f);
            std::string detail;
            auto add = [&](std::string const& label) { if (!detail.empty()) detail += " · "; detail += label; };
            if (e.longshot()) add(std::format("远距离击杀 {:.0f}m",e.distance));
            if (e.first) add("首杀");
            if (e.stopped > 0) add(std::format("终结 {} 连杀",e.stopped));
            if (!detail.empty()) line(detail, e.headshot ? gold : teal, .87f);
        }
    }
    if (!opt.icons) return;
    CombatEvent const* icons[5]{};
    int count = 0;
    for (auto it = s.combat.rbegin(); it != s.combat.rend() && count < 5; ++it) {
        if (it->kill) {
            icons[count++] = &*it;
            if (!opt.chain || it->chain == 1) break;
        }
    }
    if (!count) return;
    auto const t = age(*icons[0]);
    if (t >= 3.f) return;
    auto const alpha = p.motion ? std::min(1.f,(3.f-t)*2.5f) : 1.f;
    float const y = r.height-std::clamp(r.height*.17f,46.f,72.f);
    float const slide = p.motion == 2 ? std::max(0.f,1.f-t*6.f) : 0.f;
    for (int i=0; i<count; ++i) {
        auto const head = icons[i]->headshot;
        auto const size = 18.f + (i ? 0.f : 6.f*slide);
        float const x = cx + ((count-1)*.5f-i)*21.f + (i ? slide*(icons[0]->chain>5 ? 21.f : 10.5f) : 0.f);
        Rect const b{x-size*.5f,y-size*.5f-(i ? 0 : 5*slide),size,size};
        constexpr auto file = "kill_headshot.png";
        r.icon({b.x+1,b.y+1,size,size},file,{0,0,0,.65f*alpha},"×",true);
        r.icon(b,file,faded(head ? gold : White,alpha),"×",true);
    }
    if (opt.chain && icons[0]->chain > 5)
        r.text({cx+56,y-8,55,16},std::format("×{}",icons[0]->chain),faded(White,alpha),1.15f);
}
void drawFeed(UiRenderer& r, ClientSnapshot const& s, ClientClock::time_point now, HudPreferences const& p,
              float y) {
    auto const ffa = s.hud.mode == net::HudMode::FreeForAll;
    auto const layout = topLayout(r.width, p, false);
    float const w = std::min(218.f, r.width * .40f);
    // Reserve the center only when a visible row would actually cross it.
    float const extent = layout.split ? layout.tape * .5f + (ffa ? 174.f : 87.f)
                                      : std::max(ffa ? 230.f : 114.f, layout.tape * .5f);
    float const freeWidth = r.width * .5f - std::min(extent, layout.available * .5f) - 15;
    if (freeWidth < w && std::any_of(s.feed.begin(), s.feed.end(), [&](auto const& item) {
            if (now - item.received >= 5s) return false;
            auto const& gateway = ClientTaczGateway::getInstance();
            auto const type = gateway.classifyWeaponType(item.gunId);
            float const scale = hud::combatFeedIconScale(item.gunId, type);
            auto const row = hud::combatFeedLayout(
                w, std::min(23.f, std::max(9.f, w * .14f)), scale, item.headshot || item.wallbang,
                r.textWidth(rosterName(item.killerBot, item.killer), .79f, 15),
                r.textWidth(rosterName(item.victimBot, item.victim), .79f, 15));
            return row.requiredWidth > freeWidth;
        })) {
        float bottom = ffa ? 71.f : 48.f;
        if (!ffa && (s.hud.mode == net::HudMode::Domination || s.hud.mode == net::HudMode::SearchDestroy)) bottom += 18;
        if (s.hud.spectator || s.hud.phase != net::HudPhase::InGame) bottom += 17;
        y = std::max(y, bottom + layout.extra);
    }
    auto const smooth = [](float v) {
        v = std::clamp(v, 0.f, 1.f);
        return v * v * (3 - 2 * v);
    };
    if (p.motion && s.feedShiftAt != ClientClock::time_point{}) {
        float const elapsed = std::chrono::duration<float>(now - s.feedShiftAt).count();
        y += 17 * (1 - smooth(elapsed / .195f));
    }
    auto const self = ffa && !s.hud.spectator ? data::str(s.hud.objective, "selfName") : std::string{};
    constexpr Color mint{70.f/255, 230.f/255, 177.f/255}, coral{1.f, 98.f/255, 107.f/255};
    constexpr Color cold{226.f/255, 232.f/255, 240.f/255}, slate{162.f/255, 177.f/255, 195.f/255};
    for (auto const& item : s.feed) {
        float const t = std::chrono::duration<float>(now - item.received).count();
        if (t >= 5) continue;
        float const u = std::clamp(t / .3f, 0.f, 1.f), v = std::clamp((t - 4.74f) / .26f, 0.f, 1.f);
        float const a = p.motion ? std::min(1.f, u * 2.2f) * (1 - smooth(v)) : 1.f;
        float const wave = std::sin(3.14159265f * u);
        float const offset = p.motion == 2   ? 68 * (1 - u) * (1 - u) * (1 - u) - 4 * wave * wave + 72 * v * v
                             : p.motion == 1 ? 14 * (1 - smooth(u) + smooth(v))
                                             : 0.f;
        bool const killed = !self.empty() && !item.victimBot && item.victim == self;
        bool const scored = !self.empty() && !item.killerBot && item.killer == self;
        bool const involved = scored || killed;
        auto const leftColor = !ffa ? teamColor(item.killerTeam) : scored ? mint : killed ? coral : cold;
        auto const rightColor = !ffa ? teamColor(item.victimTeam) : killed ? mint : scored ? coral : slate;
        float const right = r.width - 7 + offset;
        if (involved) r.fill({right + 2, y + 2, 2, 11}, faded(killed ? coral : mint, a));
        auto const killer = rosterName(item.killerBot, item.killer);
        auto const victim = rosterName(item.victimBot, item.victim);
        bool const mark = item.headshot || item.wallbang;
        auto const& gateway = ClientTaczGateway::getInstance();
        bool const throwable = item.gunId.starts_with("bedrock_throw:");
        auto const weaponType = throwable ? std::string{} : gateway.classifyWeaponType(item.gunId);
        bool const pistol = weaponType == "pistol";
        float const requestedScale = hud::combatFeedIconScale(item.gunId, weaponType);
        auto const row = hud::combatFeedLayout(w, std::min(23.f, std::max(9.f, w * .14f)), requestedScale,
                                               mark, r.textWidth(killer, .79f, 15),
                                               r.textWidth(victim, .79f, 15));
        float const iconSide = row.iconSide;
        float const markSide = row.markSide;
        float const gap = row.gap;
        float const killerWidth = row.killerWidth;
        float const victimWidth = row.victimWidth;
        float const vx = right - victimWidth;
        float const markX = vx - gap - markSide;
        float const gun = markX - (mark ? gap : 0.f) - iconSide;
        shadowLabel(r, {gun - gap - killerWidth, y, killerWidth, 15}, killer,
                    faded(leftColor, a), .79f, Align::Right);
        auto const icon = [&](float x, float size, std::string_view file, Color color, std::string_view fallback) {
            auto const top = y + (15 - size) * .5f;
            r.icon({x + 1, top + 1, size, size}, file, {0, 0, 0, .7f * a}, fallback, true);
            r.icon({x, top, size, size}, file, faded(color, a), fallback, true);
        };
        if (throwable) {
            icon(gun, iconSide, "weapon_tactical_grenade.png", White, "x");
        } else {
            auto const texture = gateway.resolveGunTexturePath(item.gunId);
            Rect const box{gun, y + (15.f - iconSide) * .5f, iconSide, iconSide};
            bool const drawn = r.silhouetteImageFile(box, texture, faded(White, a));
            if (!drawn) {
                icon(gun, iconSide, gateway.classifyWeaponIcon(item.gunId), White, pistol ? "P" : "x");
            }
        }
        if (mark)
            icon(markX, markSide, item.headshot ? "kill_headshot.png" : "kill_wallbang.png", Amber,
                 item.headshot ? "H" : "W");
        shadowLabel(r, {vx, y, victimWidth, 15}, victim, faded(rightColor, a), .79f, Align::Right);
        y += 17 * (p.motion ? 1 - smooth((t - 4.805f) / .195f) : 1.f);
    }
}
bool drawScoreboard(UiRenderer& r, ScoreboardSnapshot const& scoreboard) {
    if (scoreboard.roomCode.empty() && scoreboard.rows.empty()) return false;
    float const w = std::min(590.f, r.width - 24), h = std::min(335.f, r.height - 26), x = (r.width - w) * .5f,
                y = (r.height - h) * .5f;
    if (w < 175 || h < 105) return false;
    r.fill({0, 0, r.width, r.height}, {0, 0, 0, .44f});
    r.fill({x, y, w, h}, {.07f, .09f, .11f, .91f});
    r.fill({x, y, w, 2}, Cyan);
    r.icon({x + 7, y + 7, 16, 16}, "hud_leaderboard.png", Cyan, "=");
    r.text({x + 29, y + 5, w - 156, 19}, scoreboard.roomName + "  #" + scoreboard.roomCode, White, 1.15f);
    r.drawBadge({x + w - 117, y + 7, 110, 15}, scoreboard.ranked ? "排位战" : "非排位",
                scoreboard.ranked ? Amber : Muted);
    auto rows = scoreboard.rows;
    std::ranges::stable_sort(rows, [](auto const& a, auto const& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.kills != b.kills) return a.kills > b.kills;
        return a.deaths < b.deaths;
    });
    bool const ffa = scoreboard.mode == net::HudMode::FreeForAll;
    auto table = [&](Rect t, std::string_view title, Color tint, unsigned team) {
        bool const narrow = t.w < 190.f;
        auto const nameW = t.w * (narrow ? .32f : .42f);
        auto const cell = (t.w - nameW) / 6;
        r.fill({t.x, t.y, t.w, 13}, tint);
        r.text({t.x + 3, t.y, t.w - 6, 13}, title, Back);
        constexpr float rowH = 12.f;
        bool const showColumns = t.h >= 27.f + rowH;
        if (showColumns) {
            r.text({t.x + 3, t.y + 14, nameW - 3, rowH}, "玩家", Muted);
            constexpr std::string_view cols[]{"击杀", "死亡", "助攻", "爆头", "得分", "延迟"};
            constexpr std::string_view shortCols[]{"杀", "死", "助", "头", "分", "延"};
            for (int i = 0; i < 6; ++i)
                r.text({t.x + nameW + static_cast<float>(i) * cell, t.y + 14, cell, rowH},
                       (narrow ? shortCols : cols)[i], Muted, 1.f, Align::Center);
        }
        auto inGroup = [=](auto const& row) {
            return ffa || (team == 3 ? (row.team != 1 && row.team != 2) : row.team == team);
        };
        auto const rowCount = std::ranges::count_if(rows, inGroup);
        float const headerH = showColumns ? 27.f : 14.f;
        auto const capacity = static_cast<decltype(rowCount)>(std::max(0.f, (t.h - headerH) / rowH));
        // Reserve one whole line for the overflow hint before drawing any rows.
        auto const visible = rowCount <= capacity ? rowCount : std::max(decltype(capacity){}, capacity - 1);
        float rowY = t.y + headerH;
        unsigned index = 0;
        for (auto const& row : rows) {
            if (index >= static_cast<unsigned>(visible)) break;
            if (!inGroup(row)) continue;
            r.fill({t.x, rowY, t.w, rowH - 1},
                   row.isSelf ? Color{.13f, .25f, .25f, .9f} : faded(index % 2 ? Back : Card, .7f));
            auto const label = (ffa ? std::to_string(index + 1) + " " : std::string{}) + (row.isHost ? "★ " : "") +
                               rosterName(row.isBot, row.name);
            r.text({t.x + 3, rowY, nameW - 5, rowH}, label, row.alive ? White : Muted);
            int const values[]{row.kills, row.deaths, row.assists, row.headshots, row.score};
            for (int i = 0; i < 5; ++i)
                r.text({t.x + nameW + static_cast<float>(i) * cell, rowY, cell, rowH}, std::to_string(values[i]),
                       White, 1.f, Align::Center);
            int const ping = !row.isBot && row.pingMs > 0 ? row.pingMs : -1;
            auto const px = t.x + t.w - cell;
            float const iconW = cell >= 31.f ? 12.f : 0.f;
            if (iconW > 0.f) r.icon({px, rowY, iconW, rowH}, pingIcon(ping), pingColor(ping));
            r.text({px + iconW, rowY, cell - iconW, rowH}, ping >= 0 ? std::to_string(ping) : "—", pingColor(ping),
                   1.f, Align::Center);
            rowY += rowH;
            ++index;
        }
        if (auto const hidden = rowCount - visible; hidden > 0 && capacity > 0)
            r.text({t.x + 3, rowY, t.w - 5, rowH}, std::format("… +{}", hidden), Muted);
    };
    auto const tH = h - 43;
    if (ffa)
        table({x + 7, y + 30, w - 14, tH}, "个人死斗 · 积分排名", Cyan, 0);
    else {
        auto const tw = (w - 20) * .5f;
        bool const spectators =
            std::ranges::any_of(rows, [](auto const& row) { return row.team != 1 && row.team != 2; });
        float const spectatorH = spectators ? std::clamp(tH * .27f, 36.f, 66.f) : 0.f;
        float const teamH = tH - spectatorH;
        table({x + 7, y + 30, tw, teamH}, "红队", Red, 1);
        table({x + 13 + tw, y + 30, tw, teamH}, "蓝队", Blue, 2);
        if (spectators) table({x + 7, y + 30 + teamH, w - 14, spectatorH}, "观战 / 未分队", Muted, 3);
    }
    return true;
}
} // namespace

void FpsHudRenderer::drawTop(ui::UiRenderer& r, HudSnapshot const& state, HudPreferences const& prefs,
                             ClientClock::time_point now) {
    auto const layout = topLayout(r.width, prefs, state.phase == net::HudPhase::MatchEnd);
    drawCompass(r, prefs, layout, state.mode == net::HudMode::FreeForAll);
    if (state.mode == net::HudMode::FreeForAll) drawFfaTop(r, state, prefs, now);
    else {
        if (mFfa.active) resetFfa();
        drawTeamTop(r, state, now, layout);
    }
}
void FpsHudRenderer::drawFfaTop(ui::UiRenderer& r, HudSnapshot const& state, HudPreferences const& prefs,
                                ClientClock::time_point now) {
    constexpr Color gold{1.f, .81f, .31f}, cyan{.42f, .92f, 1.f}, ice{.82f, .97f, 1.f};
    constexpr float pi = 3.14159265358979323846f;
    auto const none = ClientClock::time_point{};
    auto const ageOf = [&](ClientClock::time_point at) {
        return at == none ? 1e9f : std::max(0.f, std::chrono::duration<float>(now - at).count());
    };

    auto const matchId = data::integer<std::int64_t>(state.objective, "matchId", 0);
    if (!mFfa.active || mFfa.matchId != matchId || mFfa.roomCode != state.roomCode) {
        resetFfa();
        mFfa.active = true;
        mFfa.matchId = matchId;
        mFfa.roomCode = state.roomCode;
    }
    bool const inGame = state.phase == net::HudPhase::InGame;
    if (!inGame) {
        mFfa.initialized = false;
        mFfa.rankAt = {};
        mFfa.leadAt = {};
        mFfa.leadKey.clear();
    }

    auto const& obj = state.objective;
    auto const hasNumber = [&](std::string_view key) { return data::field(obj, key).is_number(); };
    auto const hasText = [&](std::string_view key) { return data::field(obj, key).is_string(); };
    auto const hasFlag = [&](std::string_view key) { return data::field(obj, key).is_boolean(); };
    auto const value = [&](std::string_view key) { return std::max(0, data::integer(obj, key, 0)); };

    int const target = std::max(0, state.targetScore);
    int const total = value("total");
    bool const spectator = state.spectator || state.phase == net::HudPhase::Spectating;
    int const selfScore = value("selfScore");
    int rawSelfRank = value("rank");
    bool const selfKnown = !spectator && (rawSelfRank > 0 || hasText("selfName"));
    int const selfRank = rawSelfRank > 0 || !selfKnown ? rawSelfRank
                                                       : 1 + (hasNumber("leaderScore") && value("leaderScore") > selfScore);
    std::string selfName = data::str(obj, "selfName");
    if (selfKnown && selfName.empty()) selfName = "自己";

    int const leaderScore = value("leaderScore");
    std::string leaderName = data::str(obj, "leaderName");
    if (leaderName.empty() && total > 0) leaderName = "领先者";
    int const leaderRank = hasNumber("leaderRank") ? value("leaderRank") : (total > 0 ? 1 : 0);
    int const secondScore = value("secondScore");
    std::string secondName = data::str(obj, "secondName");
    if (secondName.empty() && total > 1) secondName = "第二名";
    int const secondRank = hasNumber("secondRank") ? value("secondRank")
                                                    : (total > 1 ? (leaderScore > secondScore ? 2 : 1) : 0);
    int opponentScore = value("opponentScore");
    std::string opponentName = data::str(obj, "opponentName");
    int opponentRank = value("opponentRank");
    if (selfKnown && opponentName.empty() && total > 1) {
        if (selfRank == 1) {
            opponentName = secondName;
            opponentScore = secondScore;
            opponentRank = secondRank;
        } else {
            opponentName = leaderName;
            opponentScore = leaderScore;
            opponentRank = leaderRank;
        }
    }
    if (opponentRank == 0 && !opponentName.empty()) opponentRank = selfRank == 1 ? secondRank : leaderRank;
    bool const leaderExists = total > 0 && !leaderName.empty() && leaderRank > 0;
    bool const secondExists = total > 1 && !secondName.empty();
    bool const opponentExists = selfKnown && opponentRank > 0 && !opponentName.empty();
    bool const leaderTied = hasFlag("leaderTied")
                                ? data::boolean(obj, "leaderTied")
                                : (secondExists && hasNumber("leaderScore") && hasNumber("secondScore") &&
                                   leaderScore == secondScore);
    bool const secondTied = hasFlag("secondTied") ? data::boolean(obj, "secondTied") : leaderTied;
    bool const selfTied = hasFlag("selfTied")
                              ? data::boolean(obj, "selfTied")
                              : (selfKnown && ((leaderName != selfName && hasNumber("leaderScore") && leaderScore == selfScore) ||
                                               (secondExists && secondName != selfName && hasNumber("secondScore") &&
                                                secondScore == selfScore)));
    bool const opponentTied = hasFlag("opponentTied")
                                  ? data::boolean(obj, "opponentTied")
                                  : (opponentExists && ((selfKnown && opponentScore == selfScore) ||
                                                        (opponentName == leaderName && leaderTied) ||
                                                        (secondExists && opponentName == secondName && secondTied)));

    struct Slot {
        std::string name, key;
        int score = 0, rank = 0;
        bool known = false, exists = false, self = false, tied = false;
    };
    auto const makeSlot = [](std::string name, std::string key, int score, int rank, bool known, bool exists,
                             bool self, bool tied) {
        return Slot{name, key, score, rank, known && exists, exists, self, tied};
    };
    Slot const selfSlot = makeSlot(selfName, "self", selfScore, selfRank, hasNumber("selfScore"), selfKnown,
                                   selfKnown, selfTied);
    Slot const leaderSlot = makeSlot(leaderName, "L:" + leaderName, leaderScore, leaderRank,
                                     hasNumber("leaderScore"), leaderExists, false, leaderTied);
    Slot const secondSlot = makeSlot(secondName, "S:" + secondName, secondScore, secondRank,
                                     hasNumber("secondScore"), secondExists, false, secondTied);
    Slot const opponentSlot = makeSlot(opponentName, "O:" + opponentName, opponentScore, opponentRank,
                                       hasNumber("opponentScore"), opponentExists, false, opponentTied);
    Slot const emptySlot = makeSlot("暂无对手", "", 0, 0, false, false, false, false);
    Slot const waitingSlot = makeSlot("等待玩家", "", 0, 0, false, false, false, false);
    Slot left = waitingSlot, right = emptySlot;
    if (selfKnown && selfRank == 1) {
        left = selfSlot;
        if (opponentExists) right = opponentSlot;
        else if (secondExists && secondName != selfName) right = secondSlot;
    } else if (selfKnown) {
        if (leaderExists) left = leaderSlot;
        right = selfSlot;
    } else {
        if (leaderExists) left = leaderSlot;
        if (secondExists) right = secondSlot;
    }

    int diff = 0;
    if (selfKnown) {
        if (selfRank == 1 && opponentExists && hasNumber("opponentScore")) diff = selfScore - opponentScore;
        else if (selfRank != 1 && hasNumber("leaderScore")) diff = selfScore - leaderScore;
    } else if (spectator && hasNumber("leaderScore") && hasNumber("secondScore") && secondExists) {
        diff = leaderScore - secondScore;
    } else if (hasNumber("scoreDiff")) {
        diff = data::integer(obj, "scoreDiff", 0);
    }

    auto const ratioOf = [&](Slot const& slot) {
        return target > 0 && slot.exists && slot.known
                   ? std::clamp(static_cast<float>(slot.score) / static_cast<float>(target), 0.f, 1.f)
                   : 0.f;
    };
    float const leftRatio = ratioOf(left), rightRatio = ratioOf(right);
    bool const strictLead = left.exists && left.known &&
                            ((!right.exists && left.score > 0) || (right.exists && right.known && left.score > right.score));
    auto const initSide = [](FfaSideState& side, Slot const& slot, float ratio) {
        side = {slot.key, slot.score, slot.rank, slot.exists && slot.known, ratio, ratio, {}, {}};
    };
    if (!inGame || !mFfa.initialized) {
        mFfa.initialized = inGame;
        initSide(mFfa.left, left, leftRatio);
        initSide(mFfa.right, right, rightRatio);
        mFfa.rankAt = {};
        mFfa.leadAt = inGame && strictLead ? now : none;
        mFfa.leadKey = inGame && strictLead ? left.key : std::string{};
        mFfa.swapped = false;
        mFfa.leftWasSelf = left.exists && left.self;
    } else {
        bool const leftChanged = left.key != mFfa.left.key;
        bool const rightChanged = right.key != mFfa.right.key;
        bool const rankChanged = leftChanged || rightChanged || (left.exists && left.rank != mFfa.left.rank) ||
                                 (right.exists && right.rank != mFfa.right.rank);
        if (rankChanged) {
            mFfa.rankAt = now;
            mFfa.swapped = leftChanged && rightChanged && left.exists && right.exists && left.self != mFfa.leftWasSelf;
        }
        bool const leftGain = left.exists && left.known &&
                              ((!leftChanged && mFfa.left.known && left.score > mFfa.left.score) ||
                               (left.self && !mFfa.leftWasSelf && mFfa.right.known && left.score > mFfa.right.score));
        bool const rightGain = right.exists && right.known &&
                               ((!rightChanged && mFfa.right.known && right.score > mFfa.right.score) ||
                                (right.self && mFfa.leftWasSelf && mFfa.left.known && right.score > mFfa.left.score));
        if (leftGain) mFfa.left.scoreAt = now;
        else if (leftChanged) mFfa.left.scoreAt = {};
        if (rightGain) mFfa.right.scoreAt = now;
        else if (rightChanged) mFfa.right.scoreAt = {};

        if (leftChanged || leftRatio < mFfa.left.progress - .0005f) {
            mFfa.left.ghost = leftRatio;
            mFfa.left.progressAt = {};
        } else if (leftRatio > mFfa.left.progress + .0005f) {
            mFfa.left.ghost = mFfa.left.progress;
            mFfa.left.progressAt = now;
        }
        if (rightChanged || rightRatio < mFfa.right.progress - .0005f) {
            mFfa.right.ghost = rightRatio;
            mFfa.right.progressAt = {};
        } else if (rightRatio > mFfa.right.progress + .0005f) {
            mFfa.right.ghost = mFfa.right.progress;
            mFfa.right.progressAt = now;
        }
        if (strictLead) {
            if (mFfa.leadAt == none || mFfa.leadKey != left.key) {
                mFfa.leadAt = now;
                mFfa.leadKey = left.key;
            }
        } else {
            mFfa.leadAt = {};
            mFfa.leadKey.clear();
        }
        mFfa.left.key = left.key;
        mFfa.left.score = left.score;
        mFfa.left.rank = left.rank;
        mFfa.left.known = left.exists && left.known;
        mFfa.left.progress = leftRatio;
        mFfa.right.key = right.key;
        mFfa.right.score = right.score;
        mFfa.right.rank = right.rank;
        mFfa.right.known = right.exists && right.known;
        mFfa.right.progress = rightRatio;
        mFfa.leftWasSelf = left.exists && left.self;
    }

    float const breathWave = .5f - .5f * std::cos(
        std::fmod(std::max(0.f, std::chrono::duration<float>(now.time_since_epoch()).count()), 1.5f) * (2.f * pi / 1.5f));
    float const breathAmp = prefs.motion == 2 ? 1.f : prefs.motion == 1 ? .5f : 0.f;
    float const rankMag = prefs.motion == 0 || mFfa.rankAt == none
                              ? 0.f
                              : std::pow(std::clamp(1.f - ageOf(mFfa.rankAt) / .42f, 0.f, 1.f), 2.f) *
                                    (prefs.motion == 2 ? 1.f : .55f);
    auto const bounceAt = [&](ClientClock::time_point at) {
        float const t = ageOf(at) / .34f;
        return prefs.motion == 0 || t >= 1.f ? 0.f
                                              : std::sin(t * pi) * (1.f - .25f * t) *
                                                    (prefs.motion == 2 ? 1.f : .55f);
    };

    float const mid = r.width * .5f;
    std::string const targetText = target > 0 ? std::to_string(target) : "—";
    auto const layout = topLayout(r.width, prefs, state.phase == net::HudPhase::MatchEnd);
    float const centerW =
        layout.split ? layout.tape + 4.f
                     : std::clamp(66.f + 6.f * std::max(0, static_cast<int>(targetText.size()) - 3), 68.f, 92.f);
    float const gap = layout.split ? 4.f : 8.f;
    float const sideW = std::min(168.f, (layout.available - centerW - 2 * gap) * .5f);
    float const slide = mFfa.swapped ? std::min(8.f, gap) * rankMag : 0.f;
    float const top = 5 + layout.offset;
    Rect const leftPanel{mid - centerW * .5f - gap - sideW + slide, top, sideW, 46.f};
    Rect const rightPanel{mid + centerW * .5f + gap - slide, top, sideW, 46.f};

    auto const drawCard = [&](Rect box, Slot const& slot, bool leftSide, Color accent, float bounce,
                              float progress, float ghost, ClientClock::time_point progressAt) {
        if (!(box.w > 0.f && box.h > 0.f)) return;
        bool const near = slot.exists && slot.known && target > 0 && slot.score <= target && target - slot.score <= 5;
        float const breath = near ? .42f + .58f * breathWave * breathAmp : 0.f;
        r.fill(box, leftSide ? Color{.105f, .085f, .052f, .88f} : Color{.032f, .072f, .095f, .88f});
        if (breath > 0.f) r.fill(box, faded(accent, .05f + .09f * breathWave * breathAmp));
        r.fill({box.x, box.y, box.w, 1.f}, faded(accent, .28f + .38f * breath));
        r.fill({box.x, box.y + box.h - 1.f, box.w, 1.f}, faded(accent, .22f + .32f * breath));
        r.fill({leftSide ? box.x : box.x + box.w - 2.f, box.y, 2.f, box.h},
               faded(accent, std::clamp(.74f + .20f * breath + .10f * rankMag, 0.f, .98f)));
        if (rankMag > 0.f) r.fill(box, faded(accent, .09f * rankMag));
        if (!slot.exists) {
            r.text({box.x + 4.f, box.y + 7.f, box.w - 8.f, 14.f}, slot.name, Muted, .72f, Align::Center);
            r.text({box.x + 4.f, box.y + 22.f, box.w - 8.f, 20.f}, "—", Muted, 1.08f, Align::Center);
            return;
        }
        std::string const rankText = slot.rank > 0 ? (slot.tied ? std::format("#{}=", slot.rank)
                                                                 : std::format("#{}", slot.rank))
                                                   : "—";
        float pillW = std::max(10.f, std::min(slot.tied ? 29.f : 21.f, box.w - 10.f));
        float const pillX = leftSide ? box.x + 5.f : box.x + box.w - 5.f - pillW;
        float const titleX = leftSide ? pillX + pillW + 4.f : box.x + 5.f;
        float const titleW = leftSide ? box.x + box.w - 5.f - titleX : pillX - 4.f - titleX;
        if (titleW > 0.f)
            r.text({titleX, box.y + 4.f, titleW, 14.f}, slot.name, leftSide ? White : ice,
                   box.w < 88.f ? .65f : .76f, leftSide ? Align::Left : Align::Right);
        r.fill({pillX, box.y + 5.f, pillW, 13.f}, faded(accent, .24f + .12f * rankMag));
        r.fill({leftSide ? pillX : pillX + pillW - 1.f, box.y + 5.f, 1.f, 13.f}, faded(accent, .86f));
        r.text({pillX, box.y + 4.f, pillW, 15.f}, rankText, accent, .64f + .05f * rankMag, Align::Center);

        std::string const scoreText = slot.known ? std::to_string(slot.score) : "—";
        float scoreSize = scoreText.size() >= 5 ? 1.12f : scoreText.size() == 4 ? 1.22f : 1.40f;
        scoreSize = scoreSize * (box.w < 70.f ? .88f : 1.f) + .22f * bounce +
                    .055f * (near ? breathWave * breathAmp : 0.f);
        float const scoreW = std::max(0.f, box.w - 12.f);
        Rect const scoreRect{box.x + 6.f, box.y + 17.f - 2.2f * bounce, scoreW, 24.f};
        r.money({scoreRect.x + 1.f, scoreRect.y + 1.f, scoreRect.w, scoreRect.h}, scoreText, {0.f, 0.f, 0.f, .78f},
               scoreSize, leftSide ? Align::Left : Align::Right);
        r.money(scoreRect, scoreText, near ? White : (slot.known ? (leftSide ? gold : ice) : Muted), scoreSize,
               leftSide ? Align::Left : Align::Right);
        if (target > 0 && box.w > 14.f)
            drawFadeProgress(r, {box.x + 7.f, box.y + box.h - 4.f, box.w - 14.f, 3.f}, progress, ghost,
                             prefs.motion == 0 ? 1e9f : ageOf(progressAt), accent, leftSide, bounce, breath);
    };

    int secs = std::clamp(state.timeRemainingSec, 0, 86400);
    if (inGame && state.received != none)
        secs = std::max(0, secs - std::max(0, static_cast<int>(
            std::chrono::duration_cast<std::chrono::seconds>(now - state.received).count())));
    if (layout.split) {
        auto const summary = std::format("{} · {:02}:{:02} · {:+d}", targetText, secs / 60, secs % 60, diff);
        shadowLabel(r, {mid - centerW * .5f, 30, centerW, 18}, summary, White, centerW < 135 ? .76f : .92f);
    } else {
        float const centerX = mid - centerW * .5f;
        r.fill({centerX, 5.f + layout.offset, centerW, 46.f}, {.028f, .038f, .046f, .88f});
        r.fill({centerX, 5.f + layout.offset, 1.f, 46.f}, faded(White, .16f));
        r.fill({centerX + centerW - 1.f, 5.f + layout.offset, 1.f, 46.f}, faded(White, .16f));
        float const targetSize = targetText.size() >= 5 ? .98f : targetText.size() == 4 ? 1.08f : 1.28f;
        r.text({centerX + 3.f, 8.f + layout.offset, centerW - 4.f, 21.f}, targetText, {0.f, 0.f, 0.f, .72f}, targetSize,
               Align::Center);
        r.text({centerX + 2.f, 7.f + layout.offset, centerW - 4.f, 21.f}, targetText, target > 0 ? White : Muted,
               targetSize, Align::Center);
        r.text({centerX + 2.f, 26.f + layout.offset, centerW - 4.f, 13.f},
               std::format("{:02}:{:02}", secs / 60, secs % 60), {.76f, .82f, .86f}, .77f, Align::Center);
        r.fill({mid - 23.f, 39.f + layout.offset, 46.f, 11.f}, {.015f, .02f, .025f, .90f});
        r.text({mid - 23.f, 38.f + layout.offset, 46.f, 13.f}, std::format("{:+d}", diff),
               diff > 0   ? gold
               : diff < 0 ? ice
                          : White,
               .78f, Align::Center);
    }
    drawCard(leftPanel, left, true, gold, bounceAt(mFfa.left.scoreAt), mFfa.left.progress, mFfa.left.ghost,
             mFfa.left.progressAt);
    drawCard(rightPanel, right, false, cyan, bounceAt(mFfa.right.scoreAt), mFfa.right.progress, mFfa.right.ghost,
             mFfa.right.progressAt);

    if (strictLead && prefs.motion > 0 && mFfa.leadAt != none) {
        float const phase = std::fmod(ageOf(mFfa.leadAt), 2.2f) / 2.2f;
        float const amp = std::sin(phase * pi) * (prefs.motion == 2 ? 1.f : .5f) * (.70f + .45f * rankMag);
        float const sweepX = leftPanel.x - 16.f + phase * (leftPanel.w + 32.f);
        auto band = [&](float half, float alpha, Color color) {
            float const x0 = std::max(leftPanel.x, sweepX - half), x1 = std::min(leftPanel.x + leftPanel.w, sweepX + half);
            if (x1 > x0) r.fill({x0, leftPanel.y + 1.f, x1 - x0, leftPanel.h - 2.f}, faded(color, alpha * amp));
        };
        band(13.f, .08f, gold);
        band(6.f, .11f, White);
        band(2.f, .16f, White);
    }

    if (state.phase == net::HudPhase::MatchEnd) {
        drawEnding(r, state, 54.f);
        return;
    }
    std::string label;
    Color tint = cyan;
    if (selfKnown) {
        if (total <= 1) {
            label = "单人 · 暂无对手";
            tint = Muted;
        } else {
            label = selfTied ? std::format("并列第 {} / {} 人", selfRank, total)
                             : std::format("排名 {} / {}", selfRank, total);
            tint = selfRank == 1 ? gold : cyan;
        }
    } else if (spectator) {
        label = total > 0 ? std::format("观战 · {} 人", total) : "个人死斗";
        tint = Amber;
    } else {
        label = total > 0 ? std::format("个人死斗 · {} 人", total) : "个人死斗";
    }
    float const badgeW = std::min(230.f, std::max(0.f, r.width - 16.f));
    if (badgeW > 0.f) r.drawBadge({mid - badgeW * .5f, 54.f+layout.extra, badgeW, 14.f}, label, tint);
    if (spectator) {
        r.drawBadge({mid - 54.f, 71.f+layout.extra, 108.f, 14.f}, "观战模式", Amber);
        r.icon({mid - 52.f, 71.f+layout.extra, 14.f, 14.f}, "hud_spectate.png", Amber, "O");
    } else if (state.phase == net::HudPhase::Countdown || state.phase == net::HudPhase::RoundEnd) {
        r.drawBadge({mid - 54.f, 71.f+layout.extra, 108.f, 14.f},
                    state.phase == net::HudPhase::Countdown ? "部署中" : "回合结束", Amber);
    }
}
void FpsHudRenderer::resetFfa() {
    mFfa = {};
}
void FpsHudRenderer::reset() {
    mFeedTarget = -1;
    mLastFrame = {};
    mFps = 0;
    resetFfa();
}
void FpsHudRenderer::drawInspect(ui::UiRenderer& r, std::string_view gunName, bool allowModify) const {
    constexpr float y = 8.f, h = 22.f;
    auto const w = std::min(r.width - 12.f, 472.f);
    auto const x = (r.width - w) * .5f;
    r.fill({x, y, w, h}, {.26f, .52f, .54f, .75f});
    r.fill({x + 1, y + 1, w - 2, h - 2}, {.05f, .08f, .09f, .82f});
    bool const wide = w >= 420.f;
    bool const narrow = w < 220.f;
    auto const keys = wide
        ? (allowModify ? "[Z] 3D 改枪  ·  [ESC] 结束检视" : "[ESC] 结束检视")
        : narrow ? (allowModify ? "[Z]  [ESC]" : "[ESC]")
                 : (allowModify ? "[Z] 改枪  [ESC] 结束" : "[ESC] 结束");
    auto const keyW = std::min(w - 10.f, r.textWidth(keys, 1.f, h) + 2.f);
    auto const leftW = w - keyW - 10.f;
    r.text({x + 5, y, leftW, h}, std::format("{}{}", wide ? "3D 检视中：" : "检视：", gunName), White);
    r.text({x + leftW + 5, y, keyW, h}, keys, Cyan, 1.f, Align::Right);
}
void FpsHudRenderer::draw(ui::UiRenderer& r, ClientSnapshot const& s, HudPreferences const& p, bool modal,
                          bool scoreboardHeld, std::string_view throwableKey, std::string_view heldItemId,
                          bool respawnLocked, bool roundDeployment) {
    auto const now = ClientClock::now();
    auto const dt = std::chrono::duration<float>(now - mLastFrame).count();
    mLastFrame = now;
    if (dt > .001f && dt < .5f) {
        auto const fps = 1.f / dt;
        mFps = mFps > 0 ? std::lerp(mFps, fps, .10f) : fps;
    }
    if (!s.accepted || !s.hudActive) {
        resetFfa();
        return;
    }
    if (modal && !p.overlayWithModal) return;
    if (s.hud.phase < net::HudPhase::Countdown) {
        drawMetrics(r, s, p, mFps);
        resetFfa();
        return;
    }
    // A correlated personal end scene is owned by ClientUiHost. Keep the compact legacy result for
    // observers or when no personal receipt arrived; do not resurrect it after an explicit skip.
    bool const personalEnding = s.hud.phase == net::HudPhase::MatchEnd && s.settlement.payload;
    // Text draws above translucent panels on some GUI scales. Give a visible scoreboard its own frame.
    if (scoreboardHeld && !modal && !personalEnding && drawScoreboard(r, s.scoreboard)) {
        mThrowableId.clear();
        mThrowableOtherId.clear();
        return;
    }
    float const metricsBottom = drawMetrics(r, s, p, mFps);
    if (!personalEnding) drawTop(r, s.hud, p, now);
    if (!modal && !scoreboardHeld && s.hud.phase == net::HudPhase::Spectating) {
        bool const following = data::boolean(s.hud.objective, "following");
        auto const hint = std::format("{}  ·  [{}] 切换视角", following ? "跟随观战" : "自由飞行", throwableKey);
        float const w = std::min(r.width - 12.f, r.textWidth(hint, 1.f, 15.f) + 22.f);
        if (w > 0.f) r.drawBadge({(r.width - w) * .5f, r.height - 66.f, w, 15.f}, hint, Cyan);
    }
    if (!modal && !scoreboardHeld && !s.hud.spectator && s.hud.phase == net::HudPhase::InGame) {
        auto const ticks = data::integer(s.hud.objective, "protectionTicks");
        float const left = ticks * .05f - std::chrono::duration<float>(now - s.hud.received).count();
        if (left > 0.f) {
            float const pulse = p.motion ? .91f + .09f * std::cos(6.28f * left) : 1.f;
            auto const ice = faded(Color{.40f,.91f,1.f}, pulse * std::min(1.f, left * 2.f));
            float const x = r.width * .5f, y = r.height * .5f + 23.f;
            r.icon({x-47,y,13,13}, "hud_spawn_shield.png", ice, "+", true);
            r.text({x-32,y,80,13}, std::format("出生保护  {:.1f}s",std::ceil(left*10.f)*.1f),
                        ice,.78f,Align::Left);
        }
    }
    bool const showCombatFeedback = s.hud.phase != net::HudPhase::MatchEnd;
    auto const& throwableHud = data::field(s.hud.objective, "throwables");
    auto const activeThrowable = data::str(throwableHud, "active");
    auto const otherThrowable = data::str(throwableHud, "other");
    auto const activeId = data::str(throwableHud, "activeId");
    auto const otherId = data::str(throwableHud, "otherId");
    auto const activeCount = data::integer(throwableHud, "count");
    auto const otherCount = data::integer(throwableHud, "otherCount");
    auto const counts = hud::throwableHudCounts(activeId, activeCount, otherId, otherCount);
    bool const showThrowable = throwableHud.is_object() &&
        hud::shouldShowThrowableHud(s.hud.phase == net::HudPhase::InGame, s.hud.spectator,
                                    respawnLocked, roundDeployment, modal, scoreboardHeld,
                                    activeId, heldItemId, counts);
    if (showThrowable) {
        if (mThrowableId != activeId || mThrowableOtherId != otherId) {
            mThrowableId = activeId;
            mThrowableOtherId = otherId;
            mThrowableShown = now;
        }
        int const count = counts.current;
        auto const currentName = activeThrowable.empty() ? activeId : activeThrowable;
        auto const otherName = otherThrowable.empty() ? otherId : otherThrowable;
        float const fade = p.motion ? std::clamp(std::chrono::duration<float>(now - mThrowableShown).count() / .12f, 0.f, 1.f) : 1.f;
        auto pixels = r.pixelCanvas();
        constexpr float textSize = 3.f, countSize = 5.f;
        float const labelHeight = std::ceil(pixels.textLineHeight(textSize));
        float const countHeight = std::ceil(pixels.textLineHeight(countSize));
        auto const currentText = std::to_string(count);
        std::string_view const separator = counts.differentType ? "/" : "";
        auto const reserveText = counts.differentType ? std::to_string(counts.reserve) : std::string{};
        auto const switchHint = counts.differentType ? std::format("[{}] {}", throwableKey, otherName) : std::string{};
        auto const measure = [&](std::string_view label, float size, float height) {
            return label.empty() ? 0.f : pixels.textWidth(label, size, height) + 1.f;
        };
        auto const layout = hud::throwableHudLayout(
            pixels.width, pixels.height, pixels.guiScale(), labelHeight, countHeight,
            measure(currentName, textSize, labelHeight), measure(currentText, countSize, countHeight),
            measure(separator, textSize, labelHeight), measure(reserveText, textSize, labelHeight),
            measure(switchHint, textSize, labelHeight));
        auto const white = faded(Color{1.f, 1.f, 1.f}, fade);
        auto const cyan = faded(Color{.40f, .96f, 1.f}, fade);
        if (!pixels.silhouetteArtwork(layout.icon, activeId, white))
            pixels.icon(layout.icon, "weapon_tactical_grenade.png", white, "G", true);
        pixels.text(layout.name, currentName, cyan, textSize);
        pixels.text(layout.current, currentText, white, countSize);
        if (counts.differentType) {
            pixels.text(layout.separator, separator, faded(Color{.84f, .90f, .94f}, fade), textSize);
            pixels.text(layout.reserve, reserveText, cyan, textSize);
            pixels.text(layout.hint, switchHint, cyan, textSize);
        }
    } else {
        mThrowableId.clear();
        mThrowableOtherId.clear();
    }
    float const targetY = p.pingRight ? metricsBottom + 9 : 9.f;
    auto feedY = [&] {
        float const t = std::clamp(std::chrono::duration<float>(now - mFeedMoved).count() / .18f, 0.f, 1.f);
        return std::lerp(mFeedTarget, mFeedFrom, (1-t)*(1-t)*(1-t));
    };
    if (!p.motion || mFeedTarget < 0 || s.feed.empty()) {
        mFeedFrom = mFeedTarget = targetY;
    } else if (targetY != mFeedTarget) {
        mFeedFrom = feedY();
        mFeedTarget = targetY;
        mFeedMoved = now;
    }
    if (showCombatFeedback && !s.feed.empty()) drawFeed(r, s, now, p, feedY());
    if (showCombatFeedback && !s.hud.spectator && !scoreboardHeld && !modal) drawPersonal(r,s,p,now);
    if (showCombatFeedback && s.hit.received != ClientClock::time_point{}) {
        auto const fade = 1.f - std::chrono::duration<float, std::milli>(now - s.hit.received).count() / 150.f;
        if (fade > 0.f) {
            auto const name = s.hit.kill       ? "hitmarker_kill.png"
                              : s.hit.headshot ? "hitmarker_headshot.png"
                                               : "hitmarker_normal.png";
            auto const tint = s.hit.kill ? Color{.94f, .15f, .15f} : s.hit.headshot ? Amber : White;
            r.icon({r.width * .5f - 12, r.height * .5f - 12, 24, 24}, name, faded(tint, std::clamp(fade, 0.f, 1.f)),
                   "×");
        }
    }
}
} // namespace gamemod_tacz::client
