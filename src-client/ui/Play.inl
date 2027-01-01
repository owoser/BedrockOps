// Player-facing, server-authoritative room and equipment views.
namespace {
std::pair<std::string_view, Color> playStage(std::string_view state) {
    if (state == "waiting") return {"等待加入", Green};
    if (state == "preparing") return {"正在备战", Green};
    if (state == "countdown") return {"开局倒计时", Amber};
    if (state == "in_game") return {"对局进行中", Cyan};
    if (state == "ending") return {"正在结算", Muted};
    if (state == "maintenance") return {"维护中", Muted};
    if (state == "unconfigured") return {"地图铺设中", Muted};
    return {"状态未同步", Muted};
}

bool playWatchable(Json const& room) {
    return str(room, "state") == "in_game" && boolean(room, "allowSpectate", true) && !boolean(room, "isPrivate");
}

bool playWaiting(std::string_view state) { return state == "waiting" || state == "preparing"; }

bool playJoinable(Json const& room) {
    if (boolean(room, "isPrivate")) return false;
    int const humans = integer(room, "playerCount"), limit = integer(room, "maxPlayers", 16);
    // BOTs do not consume a permanent human seat. Trust explicit server eligibility for live matches.
    return boolean(room, "canJoin", playWaiting(str(room, "state")) && humans < limit);
}

void playHeading(UiRenderer& r, Rect b, std::string_view title, Color tint = Cyan) {
    r.fill({b.x, b.y + 2.f, 2.f, b.h - 4.f}, tint);
    r.text({b.x + 7.f, b.y, b.w - 7.f, b.h}, title, White, 1.10f);
}

void playEmpty(UiRenderer& r, Rect a, std::string_view title, std::string_view hint) {
    if (a.h < 24.f) return;
    auto const h = std::min(a.h, 74.f), y = a.y + 0.25f * (a.h - h);
    r.drawPanel({a.x, y, a.w, h});
    r.text({a.x + 6.f, y, a.w - 12.f, h < 37.f ? h : h * .55f}, title, White, 1.f, Align::Center);
    if (h >= 37.f)
        r.text({a.x + 6.f, y + h * .55f, a.w - 12.f, h * .36f}, hint, Muted, 1.f, Align::Center);
}
} // namespace

void ClientUiHost::Impl::resetRoomFilters() {
    roomModeFilter = roomStageFilter = roomAccessFilter = roomSeatsFilter = 0;
    roomSpectateFilter = false;
    listOffset = 0;
}

void ClientUiHost::Impl::resetPlayView() {
    resetRoomFilters();
    weaponFilters = {};
    loadoutPicker = throwableSlot = 0;
    roomListColumns = 1;
    shopOwnershipFilter = shopPriceOrder = shopCurrencyFilter = 0;
    supplyAssetFilter.clear();
    supplyKindFilter.clear();
    gunsmithStatsOffset = gunsmithStatsLimit = 0;
    statsSupplementExpanded = false;
    statsOnlyChanges = false;
}

#include "RoomCards.inl"

namespace {
bool combatTeam(std::string_view team) { return team == "red" || team == "blue"; }

int teamSize(Json const& waiting, std::string_view team) {
    return static_cast<int>(std::ranges::count_if(list(waiting, "members"), [&](auto const& member) {
        return str(member, "team") == team;
    }));
}

int selectedLoadoutSlot(Json const& waiting) {
    auto const ref = str(waiting, "loadoutRef");
    for (int i = 1; i <= 5; ++i)
        if (ref == "custom:" + std::to_string(i)) return i;
    return ref.starts_with("kit:") ? 0 : std::clamp(integer(waiting, "loadoutSlot"), 0, 5);
}

bool roundDeployment(ClientSnapshot const& s) {
    // SND can stage the next loadout but never grants manual respawn control.
    auto const& waiting = s.waiting;
    return !str(waiting, "roomId").empty() && str(waiting, "mode") == "snd" &&
           str(waiting, "roomState") == "in_game" && field(waiting, "alive") == false &&
           combatTeam(str(waiting, "team"));
}

std::string battleMap(Json const& waiting) {
    return str(waiting, "templateName", str(waiting, "roomName", "作战地图"));
}
std::string battleLabel(Json const& waiting) {
    return std::format("{}  ·  #{}  ·  {}", battleMap(waiting), str(waiting, "roomCode", "------"),
                       modeLabel(str(waiting, "mode", "tdm")));
}
void drawBattleInfo(UiRenderer& r, Rect b, Json const& waiting) {
    if (b.w >= 235.f) {
        r.text(b, battleLabel(waiting), White);
    } else {
        r.text({b.x, b.y, b.w, b.h * .5f}, battleMap(waiting), White);
        r.text({b.x, b.y + b.h * .5f, b.w, b.h * .5f},
               std::format("#{} · {}", str(waiting, "roomCode", "------"), modeLabel(str(waiting, "mode", "tdm"))), White);
    }
}

void drawTeamBadge(UiRenderer& r, Rect b, Json const& waiting) {
    auto const team = str(waiting, "team");
    bool const ffa = str(waiting, "mode") == "ffa";
    r.drawBadge(b, ffa ? "个人死斗" : combatTeam(team) ? teamLabel(team) : "未分配", ffa ? Cyan : teamColor(team));
}
} // namespace

void ClientUiHost::Impl::drawWaitingMapBanner(UiRenderer& r, Rect b, Json const& waiting) {
    r.fill(b, Card);
    auto const presentation = mapPresentation(MapScope::Room, str(waiting, "roomCode"), playMapRevision(waiting));
    if (!field(presentation, "cover").is_object()) return;
    drawMapCover(r, b, presentation, CoverFit::Thumbnail);
    r.fill(b, {.025f, .06f, .085f, .56f});
}

void ClientUiHost::Impl::resetWaitingRoom() {
    waitingRoomId.clear();
    waitingRosterOffset = waitingRosterLimit = respawnCooldownPeak = 0;
    waitingRosterBounds = {};
    wasRespawnLocked = false;
    teamPickerOpen = waitingCatalogRequested = waitingLoadoutPane = waitingPresets = false;
    pendingTeamChoice.clear();
    sentTeamChoice.clear();
}

void ClientUiHost::Impl::syncWaitingRoom(ClientSnapshot const& s) {
    auto const id = str(s.waiting, "roomId");
    if (id != waitingRoomId) {
        resetWaitingRoom();
        waitingRoomId = id;
        if (screen == Screen::WaitingHub) listOffset = 0;
    }
    if (waitingRoomId.empty() || isInActiveMatch(s) || str(s.waiting, "mode") == "ffa") {
        teamPickerOpen = false;
        pendingTeamChoice.clear();
        sentTeamChoice.clear();
        return;
    }
    if (!sentTeamChoice.empty()) {
        if (str(s.waiting, "team") == sentTeamChoice) {
            sentTeamChoice.clear();
            pendingTeamChoice.clear();
        } else if ((s.roomFeedbackSeq > teamChoiceFeedbackSeq && !boolean(s.roomFeedback, "ok")) ||
                   ClientClock::now() >= teamChoiceDeadline) {
            // Reopen even when switching from an existing team if the server rejects the move.
            teamPickerOpen = true;
            sentTeamChoice.clear();
        }
    }
}

bool ClientUiHost::Impl::showTeamPicker(ClientSnapshot const& s) const {
    return !waitingRoomId.empty() && !isInActiveMatch(s) && !isRespawnLocked(s) && str(s.waiting, "mode") != "ffa" &&
           sentTeamChoice.empty() && (teamPickerOpen || str(s.waiting, "team") == "unassigned");
}

void ClientUiHost::Impl::closeModal() {
    auto const snap = session.snapshot();
    if (loadoutPage && dialog == Dialog::None) {
        blur();
        loadoutPage = false;
        return;
    }
    if (dialog == Dialog::BuildProgress || buildCancelling) return;
    if (dialog == Dialog::Preferences) {
        dismissPreferences();
    } else if (dialog != Dialog::None) {
        dismissDialog();
    } else if (isRespawnLocked(*snap)) {
        if (screen != Screen::WaitingHub) setScreen(Screen::WaitingHub, false);
    } else if (screen == Screen::LeaveConfirm) {
        setScreen(leaveBack, false);
    } else {
        setScreen(Screen::CloseAll);
    }
}

bool ClientUiHost::Impl::selectWaitingLoadout(Json data) {
    auto const latest = session.snapshot();
    if (str(latest->waiting, "roomId") != waitingRoomId ||
        (isInActiveMatch(*latest) && !isRespawnLocked(*latest) && !roundDeployment(*latest))) return false;
    bool const sent = session.sendRoomAction(Room::SelectLoadout, std::move(data));
    if (!sent) notify("配装请求未发出 · 请重试");
    return sent;
}

void ClientUiHost::Impl::waiting(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    if (waitingRoomId.empty()) {
        r.text(a, "正在同步当前作战房间…", Muted, 1.f, Align::Center);
        return;
    }
    if (!s.gunsmith.is_object() && !waitingCatalogRequested) {
        waitingCatalogRequested = true;
        // Gunsmith RequestSync returns the catalog, custom slots and presets in a single packet.
        gun(Gun::RequestSync);
    }
    if (isRespawnLocked(s)) deployment(r, a, s, true);
    else if (roundDeployment(s)) deployment(r, a, s, false);
    else if (showTeamPicker(s)) teamPicker(r, a, s);
    else briefing(r, a, s);
}

void ClientUiHost::Impl::teamPicker(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    auto const& waiting = s.waiting;
    auto const current = str(waiting, "team");
    int const red = teamSize(waiting, "red"), blue = teamSize(waiting, "blue");
    int const limit = std::max(1, integer(waiting, "maxPlayers", 16) / 2);
    if (pendingTeamChoice.empty()) pendingTeamChoice = combatTeam(current) ? current : red <= blue ? "red" : "blue";
    bool const shortPage = a.h < 145.f;
    float const buttonH = shortPage ? 19.f : 24.f, foot = a.y + a.h - buttonH;
    float const y = a.y + (shortPage ? 28.f : 37.f);
    float const cardH = std::min(foot - y - 6.f, 173.f);
    float const cardY = y + std::max(0.f, (foot - y - 6.f - cardH) * .5f);
    float const gap = std::clamp(a.w * .12f, 30.f, 50.f), w = (a.w - gap) * .5f;
    drawWaitingMapBanner(r, {a.x, a.y, a.w, shortPage ? 25.f : 32.f}, waiting);
    r.fill({a.x, a.y + 1.f, 2.f, shortPage ? 23.f : 30.f}, Cyan);
    r.text({a.x + 6.f, a.y, a.w - 12.f, shortPage ? 13.f : 17.f}, battleLabel(waiting), White,
           shortPage ? 1.f : 1.18f, Align::Center);
    r.text({a.x + 6.f, a.y + (shortPage ? 12.f : 17.f), a.w - 12.f, 13.f}, "选择阵营，确认后进入备战区", Cyan, 1.f, Align::Center);
    for (int i = 0; i < 2; ++i) {
        bool const isRed = i == 0;
        std::string const team = isRed ? "red" : "blue";
        auto const tint = teamColor(team);
        auto const count = isRed ? red : blue;
        bool const selected = pendingTeamChoice == team;
        Rect const b{a.x + static_cast<float>(i) * (w + gap), cardY, w, cardH};
        button(b, [this, team] { pendingTeamChoice = team; }, true, [&] {
            r.fill(b, selected || b.contains(r.mouse) ? tint : Color{tint.r * .45f, tint.g * .45f, tint.b * .45f});
            r.fill(b.inset(selected ? 2.f : 1.f), isRed ? Color{.16f, .061f, .075f} : Color{.052f, .092f, .16f});
            r.fill({b.x, b.y, b.w, selected ? 3.f : 1.f}, tint);
            bool const tagged = selected || current == team;
            auto const badgeW = tagged ? std::min(b.w - 8.f, 64.f) : 0.f;
            if (cardH >= 65.f && b.w - badgeW >= 39.f)
                r.text({b.x + 5.f, b.y + 5.f, b.w - badgeW - 10.f, 13.f}, isRed ? "红队" : "蓝队", tint);
            if (tagged)
                r.drawBadge({b.x + b.w - badgeW - 4.f, b.y + 5.f, badgeW, 12.f},
                            current == team ? "我的阵营" : "已选中", tint);
            auto const titleH = cardH < 65.f ? 13.f : 21.f;
            auto const titleY = b.y + b.h - titleH - (cardH < 65.f ? 3.f : 9.f);
            auto const artTop = b.y + (tagged || cardH >= 65.f ? 19.f : 4.f);
            auto const crest = std::min({54.f, w - 10.f, titleY - artTop - 1.f});
            auto const crestY = artTop + (titleY - artTop - crest) * .5f;
            r.icon({b.x + (b.w - crest) * .5f, crestY, crest, crest},
                   isRed ? "team_red_crest.png" : "team_blue_crest.png", {1.f, 1.f, 1.f}, isRed ? "红" : "蓝", true);
            r.text({b.x + 4.f, titleY, b.w - 8.f, titleH}, std::format("{}  {} / {}", teamLabel(team), count, limit),
                   tint, cardH >= 92.f ? 1.5f : 1.f, Align::Center);
            if (cardH >= 65.f)
                r.drawProgressBar({b.x + 8.f, b.y + b.h - 5.f, b.w - 16.f, 2.f},
                                  static_cast<float>(count) / static_cast<float>(limit), tint);
        });
    }
    float const badge = std::min(gap - 4.f, 36.f);
    Rect const vs{a.x + (a.w - badge) * .5f, cardY + (cardH - badge) * .5f, badge, badge};
    r.fill(vs, Amber);
    r.fill(vs.inset(1.f), Back);
    r.text(vs, "对阵", Amber, 1.35f, Align::Center);
    float const confirmW = a.w * .46f;
    float const supportW = (a.w - confirmW) * .5f - 5.f;
    if (combatTeam(current))
        button(r, {a.x, foot, supportW, buttonH}, "返回等待区", [this] {
            teamPickerOpen = false;
            pendingTeamChoice.clear();
            listOffset = 0;
        }, true, Muted);
    auto const choice = pendingTeamChoice;
    button(r, {a.x + (a.w - confirmW) * .5f, foot, confirmW, buttonH},
           choice == "red" ? "确认加入红队" : "确认加入蓝队", [this, choice] {
               auto const latest = session.snapshot();
               if (!showTeamPicker(*latest) || str(latest->waiting, "roomId") != waitingRoomId) return;
               if (session.sendRoomAction(Room::SelectTeam, {{"team", choice}})) {
                   teamPickerOpen = false;
                   sentTeamChoice = choice;
                   teamChoiceFeedbackSeq = latest->roomFeedbackSeq;
                   teamChoiceDeadline = ClientClock::now() + 4s;
                   listOffset = 0;
               } else notify("选队请求未发出 · 请重试");
           }, (choice == "red" ? red : blue) < limit || current == choice, teamColor(choice));
    button(r, {a.x + a.w - supportW, foot, supportW, buttonH}, "请求撤离", [this] { room(Room::LeaveRoom); }, true, Red);
}

void ClientUiHost::Impl::briefing(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    auto const& waiting = s.waiting;
    bool const ffa = str(waiting, "mode") == "ffa";
    bool const active = isInActiveMatch(s), compact = a.w < 385.f || a.h < 190.f;
    bool const shortPage = a.h < 165.f;
    float const barH = shortPage ? 21.f : 25.f, footH = shortPage ? 18.f : 24.f;
    float const badgeW = std::min(68.f, a.w * .25f), switchW = ffa || active ? 0.f : std::min(84.f, a.w * .28f);
    drawWaitingMapBanner(r, {a.x, a.y, a.w - switchW, barH}, waiting);
    drawTeamBadge(r, {a.x + 2.f, a.y + 1.f, badgeW, barH - 2.f}, waiting);
    drawBattleInfo(r, {a.x + badgeW + 6.f, a.y, a.w - badgeW - switchW - 11.f, barH}, waiting);
    if (switchW > 0.f)
        button(r, {a.x + a.w - switchW, a.y, switchW, barH}, "切换阵营", [this] {
            teamPickerOpen = true;
            pendingTeamChoice.clear();
            listOffset = 0;
        }, sentTeamChoice.empty());
    float const foot = a.y + a.h - footH, footW = (a.w - 8.f) / 3.f;
    bool const ready = boolean(waiting, "ready");
    bool const haveTeam = ffa || combatTeam(str(waiting, "team"));
    auto const phase = str(waiting, "roomState");
    auto const code = str(waiting, "roomCode");
    auto const [phaseLabel, phaseTint] = playStage(phase);
    bool const liveCountdown = phase == "countdown" && !code.empty() && s.hud.roomCode == code &&
                               s.hud.phase == net::HudPhase::Countdown;
    auto const readyLabel = active ? liveCountdown ? std::format("开局倒计时 · {} 秒", std::max(0, s.hud.timeRemainingSec))
                                                   : std::string{phaseLabel}
                                   : !sentTeamChoice.empty() ? "等待阵营确认" : ready ? "取消准备" : "一键准备";
    r.fill({a.x, a.y + barH - 1.f, a.w - switchW, 1.f}, phaseTint);
    button(r, {a.x, foot, footW, footH}, readyLabel, [this] {
        auto const latest = session.snapshot();
        if (!isInActiveMatch(*latest) && str(latest->waiting, "roomId") == waitingRoomId) room(Room::ToggleReady);
    }, !active && haveTeam && sentTeamChoice.empty(), ready ? Green : Cyan);
    if (boolean(waiting, "isHost"))
        button(r, {a.x + footW + 4.f, foot, footW, footH}, "房主控制台", [this] { setScreen(Screen::HostConsole); },
               true, Amber);
    button(r, {a.x + a.w - footW, foot, footW, footH}, "请求撤离", [this] { room(Room::LeaveRoom); }, true, Red);
    float y = a.y + barH + 3.f;
    if (compact) {
        float const w = (a.w - 3.f) * .5f, h = shortPage ? 14.f : 17.f;
        tabButton(r, {a.x, y, w, h}, "作战编队", !waitingLoadoutPane, [this] {
            waitingLoadoutPane = false;
            listOffset = 0;
        });
        tabButton(r, {a.x + w + 3.f, y, w, h}, "出战配装", waitingLoadoutPane, [this] {
            waitingLoadoutPane = true;
            listOffset = 0;
        });
        y += h + 2.f;
    }
    Rect const body{a.x, y, a.w, foot - y - 3.f};
    if (compact) {
        if (waitingLoadoutPane) drawWaitingLoadout(r, body, s, false);
        else drawRoster(r, body, s);
    } else {
        float const left = (body.w - 6.f) * .58f;
        drawRoster(r, {body.x, body.y, left, body.h}, s);
        drawWaitingLoadout(r, {body.x + left + 6.f, body.y, body.w - left - 6.f, body.h}, s, false);
    }
}

void ClientUiHost::Impl::drawRoster(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    r.drawPanel(a);
    auto const& waiting = s.waiting;
    auto const& members = list(waiting, "members");
    bool const ffa = str(waiting, "mode") == "ffa";
    a = a.inset(4.f);
    float const summaryH = a.h >= 70.f ? 19.f : 13.f;
    bool const planned = boolean(waiting, "plannedBots");
    int const botCount = integer(waiting, "botCount");
    if (ffa) {
        auto const readyCount = std::ranges::count_if(members, [](Json const& row) {
            return !boolean(row, "isBot") && boolean(row, "ready");
        });
        r.drawBadge({a.x, a.y, a.w, summaryH}, std::format("玩家 {}/{} · {} {} · {} 就绪",
                    integer(waiting, "playerCount"), integer(waiting, "maxPlayers", 16),
                    planned ? "预计 Bot" : "Bot", botCount, readyCount), Cyan);
    } else {
        // Team allocation happens at countdown. Keep the estimate room-wide.
        float const planWidth = planned && botCount > 0 ? std::min(70.f, a.w * .33f) : 0.f;
        float const w = (a.w - 4.f - planWidth) * .5f;
        auto const teamLabel = [&](std::string_view name, std::string_view team) {
            if (planned) return std::format("{}  玩家 {}", name, teamSize(waiting, team));
            auto const bots = std::ranges::count_if(members, [&](Json const& m) {
                return boolean(m, "isBot") && str(m, "team") == team;
            });
            return std::format("{}  玩家 {} · Bot {}", name, teamSize(waiting, team) - bots, bots);
        };
        r.drawBadge({a.x, a.y, w, summaryH}, teamLabel("红队", "red"), Red);
        if (planWidth > 0.f)
            r.drawBadge({a.x + w + 2.f, a.y, planWidth, summaryH}, std::format("预计 Bot {}", botCount), Amber);
        r.drawBadge({a.x + w + 4.f + planWidth, a.y, w, summaryH}, teamLabel("蓝队", "blue"), Blue);
    }
    std::vector<Json const*> roster;
    roster.reserve(members.size());
    auto const appendTeam = [&](std::string_view team) {
        for (auto const& entry : members) {
            auto const entryTeam = str(entry, "team");
            if (ffa || (team.empty() ? !combatTeam(entryTeam) : team == entryTeam)) roster.push_back(&entry);
        }
    };
    if (!ffa) { appendTeam("red"); appendTeam("blue"); }
    appendTeam({});
    // Keep roster scrolling independent from preset navigation when both columns are visible.
    waitingRosterBounds = a;
    auto const listY = a.y + summaryH + 2.f;
    auto const listHeight = a.y + a.h - listY;
    if (roster.empty()) r.text({a.x, listY, a.w, listHeight}, "等待干员加入", Muted, 1.f, Align::Center);
    scrollRows(r, {a.x, listY, a.w, listHeight}, static_cast<int>(roster.size()), 17.f,
               waitingRosterOffset, waitingRosterLimit, [&](int i, Rect b) {
        auto const& m = *roster[static_cast<std::size_t>(i)];
        auto const team = str(m, "team");
        auto const tint = ffa ? Cyan : combatTeam(team) ? teamColor(team) : Muted;
        bool const ready = boolean(m, "ready");
        bool const bot = boolean(m, "isBot");
        int const ping = bot ? -1 : integer(m, "pingMs", -1);
        float const pingW = std::clamp(b.w * .23f, 34.f, 54.f);
        float const readyW = std::min(47.f, b.w * .23f), pingX = b.x + b.w - pingW, readyX = pingX - readyW;
        float const nameX = b.x + 5.f, nameW = (readyX - nameX) * .51f;
        r.drawCard(b);
        r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, tint);
        auto const name = (boolean(m, "isHost") ? "★ " : "") + rosterName(bot, str(m, "name", "干员"));
        r.text({nameX, b.y, nameW - 2.f, b.h}, name, White);
        r.text({nameX + nameW, b.y, readyX - nameX - nameW - 2.f, b.h}, str(m, "loadoutName", "默认方案"), Muted);
        r.text({readyX, b.y, readyW - 2.f, b.h}, ready ? "就绪" : "未就绪", ready ? Green : Muted);
        if (!bot) {
            r.icon({pingX, b.y + 1.f, 9.f, b.h - 2.f}, pingIcon(ping), pingColor(ping), "", true);
            r.offerTooltip({pingX, b.y, pingW, b.h}, ping >= 0 ? std::format("网络延迟：{} 毫秒", ping) : "网络延迟未同步");
        }
        r.text({pingX + 10.f, b.y, pingW - 13.f, b.h}, ping >= 0 ? std::format("{} ms", ping) : "—", pingColor(ping),
               1.f, Align::Right);
    });
}

void ClientUiHost::Impl::drawWaitingLoadout(UiRenderer& r, Rect a, ClientSnapshot const& s, bool deploy) {
    auto const& waiting = s.waiting;
    auto const& presets = list(s.gunsmith, "presets");
    auto const& loadouts = list(s.gunsmith, "loadouts");
    auto const& weapons = list(s.gunsmith, "weapons");
    auto const& throwables = list(s.gunsmith, "throwables");
    auto const selected = selectedLoadoutSlot(waiting);
    auto const ref = str(waiting, "loadoutRef");
    bool const canChange = (!isInActiveMatch(s) && sentTeamChoice.empty() &&
                            (combatTeam(str(waiting, "team")) || str(waiting, "mode") == "ffa")) || deploy;
    r.drawPanel(a, deploy ? Green : Cyan);
    a = a.inset(a.h < 62.f ? 3.f : 5.f);
    float const end = a.y + a.h;
    bool const dense = a.h < 86.f;
    if (a.h >= 105.f) {
        playHeading(r, {a.x, a.y, a.w, 15.f}, deploy ? "下次出战" : "出战配装", deploy ? Green : Cyan);
        a.y += 17.f;
    }
    if (presets.empty()) waitingPresets = false;
    float const tabH = dense ? 13.f : 17.f;
    if (waitingPresets) {
        tabButton(r, {a.x, a.y, a.w, tabH}, "‹  返回方案", true, [this] { waitingPresets = false; listOffset = 0; });
        a.y += tabH + 2.f;
        rows(r, {a.x, a.y, a.w, end - a.y}, static_cast<int>(presets.size()), dense ? 16.f : 20.f, [&](int i, Rect b) {
            auto const& preset = presets[static_cast<std::size_t>(i)];
            auto const id = str(preset, "presetId");
            bool const current = ref == "kit:" + id;
            auto const label = str(preset, "name", id) + (current ? "  ·  当前出战" : "");
            button(r, b, label, [this, id] {
                if (selectWaitingLoadout({{"presetId", id}})) {
                    waitingPresets = false;
                    listOffset = 0;
                }
            }, canChange && !id.empty(), current ? Green : Cyan);
        });
        return;
    }
    float const stride = a.w / (presets.empty() ? 5.f : 6.f);
    for (int i = 1; i <= 5; ++i) {
        Rect const tab{a.x + static_cast<float>(i - 1) * stride, a.y, stride - 2.f, tabH};
        auto const label = (stride >= 42.f ? "方案 " : "") + std::to_string(i);
        button(tab, [this, i] { selectWaitingLoadout({{"slotIndex", i}}); }, canChange, [&] {
            if (canChange) r.drawTab(tab, label, selected == i);
            else r.drawButton(tab, label, false);
        });
    }
    if (!presets.empty())
        tabButton(r, {a.x + 5.f * stride, a.y, stride, tabH}, "预设", selected == 0 && ref.starts_with("kit:"), [this] {
            waitingPresets = true;
            listOffset = 0;
        });
    a.y += tabH + 2.f;
    auto const custom = std::ranges::find_if(loadouts, [&](auto const& v) { return integer(v, "slotIndex") == selected; });
    auto const preset = std::ranges::find_if(presets, [&](auto const& v) { return ref == "kit:" + str(v, "presetId"); });
    static Json const noLoadout;
    auto const& kit = selected > 0 && custom != loadouts.end() ? *custom : preset != presets.end() ? *preset : noLoadout;
    auto const title = str(waiting, "loadoutName", str(kit, "name", "未选择出战方案"));
    bool const selectedLoadout = !ref.empty() || selected > 0;
    float const titleH = dense ? 12.f : 15.f;
    float const badgeW = std::min(65.f, a.w * .37f);
    r.text({a.x + 2.f, a.y, a.w - badgeW - 6.f, titleH}, title, White, 1.f);
    r.drawBadge({a.x + a.w - badgeW, a.y, badgeW, titleH},
                !s.gunsmith.is_object() ? "同步中" : selectedLoadout ? "当前出战" : "未选择",
                s.gunsmith.is_object() && selectedLoadout ? Green : Muted);
    a.y += titleH + 1.f;
    float const workshopH = dense ? 14.f : 21.f;
    auto const workshopLabel = "打开战备调整装备";
    button(r, {a.x, end - workshopH, a.w, workshopH}, workshopLabel, [this] {
        auto const latest = session.snapshot();
        if (str(latest->waiting, "roomId") != waitingRoomId) return;
        if ((!isInActiveMatch(*latest) || isRespawnLocked(*latest) || roundDeployment(*latest)) &&
            (str(latest->waiting, "roomId") == waitingRoomId)) {
            auto const previewSlot = selectedLoadoutSlot(latest->waiting);
            if (previewSlot > 0 && previewSlot != slot && gunsDirty && loadout.is_object() &&
                integer(loadout, "slotIndex") == slot) {
                notify("当前方案有未保存修改，请先保存或放弃草稿");
                return;
            }
            if (previewSlot > 0 && previewSlot != slot) {
                slot = previewSlot;
                loadout = {};
                gunsDirty = false;
            }
            loadoutReturnScreen = Screen::WaitingHub;
            loadoutPage = true;
            listOffset = 0;
            gun(Gun::RequestSync);
        }
    }, !isInActiveMatch(s) || isRespawnLocked(s) || roundDeployment(s), Cyan);
    auto const previewH = end - workshopH - 2.f - a.y;
    if (previewH < 12.f) return;
    auto const slots = loadout_preview::layout({a.x, a.y, a.w, previewH}, deploy);
    auto const& gateway = ClientTaczGateway::getInstance();
    auto drawSlot = [&](Rect b, std::string_view label, std::string const& id, std::string_view kind,
                        bool enabled, bool locked, std::string_view reason, std::string_view fallback,
                        int count = -1, int partCount = -1) {
        bool const empty = id.empty();
        std::string name = id;
        if (kind == "gun" && !empty) {
            auto const entry = std::ranges::find_if(weapons, [&](auto const& v) { return str(v, "gunId") == id; });
            name = gateway.resolveDisplayName(id, entry == weapons.end() ? std::string{} : str(*entry, "displayName"));
        } else if (kind == "throwable" && !empty) {
            auto const entry = std::ranges::find_if(throwables, [&](auto const& v) {
                return str(v, "id") == id || str(v, "itemId") == id || str(v, "taczEntityId") == id;
            });
            if (entry != throwables.end()) name = str(*entry, "displayName", id);
        }
        if (partCount >= 0 && !empty) name += std::format(" · {} 配件", partCount);
        if (!enabled && !reason.empty()) name += " · " + std::string(reason);
        loadout_preview::drawSlot(r, b, label, name, empty, enabled, locked, reason, count,
            [&](Rect icon) {
                if (empty) return;
                if (kind == "throwable") drawThrowablePreview(r, icon, id);
                else drawTaczPreview(r, icon, id, false, fallback);
            });
    };
    auto drawGun = [&](int i, Rect b) {
        auto const id = str(kit, i == 0 ? "primaryGunId" : "secondaryGunId");
        auto const entry = std::ranges::find_if(weapons, [&](auto const& v) { return str(v, "gunId") == id; });
        bool const isPreset = preset != presets.end() && &kit == &*preset;
        bool const locked = !id.empty() && !isPreset && entry != weapons.end() && !boolean(*entry, "unlocked", true);
        bool const allowed = !id.empty() && (isPreset || (entry != weapons.end() && boolean(*entry, "unlocked", true)));
        auto const parts = attachments(kit, i == 0 ? "primaryAttachments" : "secondaryAttachments");
        auto const partCount = std::ranges::count_if(parts, [](auto const& part) { return !part.second.empty(); });
        drawSlot(b, i == 0 ? "主武器" : "副武器", id, "gun", allowed,
                 locked, id.empty() ? "" : locked ? "未解锁" : allowed ? "" : "不可用",
                 id.empty() ? (i == 0 ? "weapon_rifle.png" : "weapon_pistol.png") : gateway.classifyWeaponIcon(id), -1,
                 static_cast<int>(partCount));
    };
    drawGun(0, slots.primary); drawGun(1, slots.secondary);
    auto drawThrow = [&](int index, Rect b) {
        auto const id = str(kit, index == 0 ? "tacticalId" : "tacticalId2");
        auto const item = std::ranges::find_if(throwables, [&](auto const& v) {
            return str(v, "id") == id || str(v, "itemId") == id;
        });
        auto const count = std::clamp(integer(s.gunsmith, "throwableCount", 2), 0, 8);
        bool const roomDisabled = !boolean(s.gunsmith, "allowThrowables", true) || !boolean(s.host, "allowThrowables", true) ||
                                  !boolean(s.host, "throwablesAvailable", true);
        bool const locked = roomDisabled || (!id.empty() && item != throwables.end() && !boolean(*item, "unlocked", true));
        bool const allowed = !roomDisabled &&
                             boolean(s.host, "throwablesAvailable", true) &&
                             !id.empty() && item != throwables.end() && boolean(*item, "enabled", true) &&
                             !locked;
        auto const displayId = item == throwables.end() ? id : str(*item, "taczEntityId", str(*item, "id", str(*item, "itemId", id)));
        auto const itemView = item == throwables.end() ? Json{} : *item;
        auto const entity = throwableEntity(itemView, s.gunsmith, id);
        drawSlot(b, index == 0 ? "投掷 A" : "投掷 B", entity.empty() ? displayId : entity, "throwable", allowed, locked,
                 roomDisabled ? "本房禁用" : id.empty() ? "" : locked ? "未解锁" : allowed ? "" : "不可用",
                 "weapon_tactical_grenade.png", id.empty() ? -1 : count);
    };
    drawThrow(0, slots.throwableA); drawThrow(1, slots.throwableB);
    auto const heavyId = str(kit, "heavyGunId");
    auto const heavy = std::ranges::find_if(weapons, [&](auto const& v) { return str(v, "gunId") == heavyId; });
    bool const selectedPreset = preset != presets.end() && &kit == &*preset;
    bool const heavyRoomDisabled = !boolean(s.gunsmith, "allowHeavyWeapons", true) || !boolean(s.host, "allowHeavyWeapons", true) ||
                                   !boolean(s.host, "heavyWeaponsAvailable", true);
    bool const heavyLocked = heavyRoomDisabled || (!selectedPreset && !heavyId.empty() && heavy != weapons.end() &&
                                                    !boolean(*heavy, "unlocked", true));
    bool const heavyEnabled = !heavyId.empty() && !heavyRoomDisabled &&
                              (selectedPreset || (heavy != weapons.end() && boolean(*heavy, "unlocked", true)));
    auto const heavyReason = heavyRoomDisabled ? "本房禁用" : heavyId.empty() ? "" : heavyLocked ? "未解锁" : heavyEnabled ? "" : "不可用";
    drawSlot(slots.heavy, "重武器", heavyId, "gun", heavyEnabled, heavyLocked, heavyReason,
             "weapon_lmg.png");
}

void ClientUiHost::Impl::deployment(UiRenderer& r, Rect a, ClientSnapshot const& s, bool manual) {
    auto const& waiting = s.waiting;
    bool const shortPage = a.h < 155.f;
    float const barH = shortPage ? 21.f : 29.f, footH = shortPage ? 20.f : 24.f;
    float const teamW = std::min(68.f, a.w * .24f), scoreW = std::min(96.f, a.w * .34f);
    drawWaitingMapBanner(r, {a.x, a.y, a.w - scoreW, barH}, waiting);
    drawTeamBadge(r, {a.x + 2.f, a.y + 1.f, teamW, barH - 2.f}, waiting);
    drawBattleInfo(r, {a.x + teamW + 5.f, a.y, a.w - teamW - scoreW - 9.f, barH}, waiting);
    float const scoreX = a.x + a.w - scoreW;
    auto const scoreH = barH - 2.f;
    r.fill({scoreX, a.y + 1.f, scoreW - 1.f, scoreH}, Back);
    if (str(waiting, "mode") == "ffa") {
        r.text({scoreX, a.y + 1.f, scoreW - 1.f, scoreH}, "个人死斗", Cyan, 1.f, Align::Center);
    } else {
        auto const roomCode = str(waiting, "roomCode");
        bool const liveScore = !roomCode.empty() && s.hud.roomCode == roomCode && s.hud.phase >= net::HudPhase::Countdown;
        auto const red = liveScore ? s.hud.redScore : integer(waiting, "redScore");
        auto const blue = liveScore ? s.hud.blueScore : integer(waiting, "blueScore");
        auto const scoreHalf = (scoreW - 12.f) * .5f;
        r.text({scoreX, a.y + 1.f, scoreHalf, scoreH}, std::to_string(red), Red, 1.15f, Align::Center);
        r.text({scoreX + scoreHalf, a.y + 1.f, 12.f, scoreH}, ":", White, 1.f, Align::Center);
        r.text({scoreX + scoreHalf + 12.f, a.y + 1.f, scoreHalf, scoreH}, std::to_string(blue), Blue, 1.15f, Align::Center);
    }
    float const foot = a.y + a.h - footH;
    float const w = std::min(a.w, 452.f), y = a.y + barH + 4.f;
    drawWaitingLoadout(r, {a.x + (a.w - w) * .5f, y, w, foot - y - 4.f}, s, true);
    float const primaryW = a.w * (a.w >= 290.f ? .54f : .50f), actionW = (a.w - primaryW) * .5f - 4.f;
    Rect const respawn{a.x + (a.w - primaryW) * .5f, foot, primaryW, footH};
    int const seconds = std::max(0, integer(waiting, "respawnCooldownSec"));
    bool const ready = manual && boolean(waiting, "respawnReady") && seconds == 0;
    if (ready) r.fill(respawn, Green);
    button(r, ready ? respawn.inset(1.f) : respawn,
           ready ? (a.w < 230.f ? "立即复活" : "立即复活 · 重返战场")
                 : manual ? std::format("复活冷却中 ({}s)", seconds) : "等待下一回合部署", [this] {
        auto const latest = session.snapshot();
        if (isRespawnLocked(*latest) && str(latest->waiting, "roomId") == waitingRoomId &&
            boolean(latest->waiting, "respawnReady")) room(Room::RespawnNow);
    }, ready, Green);
    if (manual && !ready) {
        respawnCooldownPeak = std::max(respawnCooldownPeak, seconds);
        auto const progress = 1.f - static_cast<float>(seconds) / static_cast<float>(std::max(1, respawnCooldownPeak));
        r.drawProgressBar({respawn.x + 1.f, foot + footH - 3.f, respawn.w - 2.f, 2.f}, progress, Muted);
    } else respawnCooldownPeak = 0;
    if (boolean(waiting, "isHost"))
        button(r, {a.x, foot, actionW, footH}, a.w < 240.f ? "房主管理" : "房主控制台", [this] {
            setScreen(Screen::HostConsole);
        }, true, Amber);
    button(r, {a.x + a.w - actionW, foot, actionW, footH}, "请求撤离", [this] { room(Room::LeaveRoom); }, true, Red);
}
void ClientUiHost::Impl::hostConsole(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    auto const hostRoom = str(s.host, "roomId");
    auto const waitingRoom = str(s.waiting, "roomId");
    if (!s.host.is_object() || s.hostRevision <= hostRequestRevision || hostRoom.empty() ||
        (!waitingRoom.empty() && hostRoom != waitingRoom)) {
        hostDraft = {};
        hostReceived = {};
        hostRevision = 0;
        hostSubmitting = hostDirty = false;
        if (focused == Input::HostPassword) blur();
        r.text(a, "正在同步当前房间配置…", Muted, .9f, Align::Center);
        return;
    }
    bool const first = !hostDraft.is_object() || str(hostReceived, "roomId") != hostRoom;
    bool const accepted = hostSubmitting && s.hostRevision > hostSubmitRevision;
    if (first || accepted || (!hostDirty && !hostSubmitting && s.hostRevision != hostRevision)) {
        if (focused == Input::HostPassword) blur();
        hostDraft = hostReceived = s.host;
        hostRevision = s.hostRevision;
        password = str(hostDraft, "password");
        hostSubmitting = hostDirty = false;
    } else if (hostSubmitting && s.roomFeedbackSeq > hostSubmitFeedbackSeq && !boolean(s.roomFeedback, "ok")) {
        hostSubmitting = false; // Rejected: keep the draft so the player can amend and retry.
    }
    if (hostSubmitting) {
        r.text(a, "正在等待服务端确认房主配置…", Amber, .9f, Align::Center);
        return;
    }
    bool const inMatch = hostMatchInProgress(s);
    bool const botsOn = boolean(inMatch ? s.host : hostDraft, "botsEnabled");
    auto const seatBots = std::max(1, std::max(1, integer(s.waiting, "maxPlayers", 16)) - 1);
    // Missing fields keep the old per-room cap and allow host control; present fields are outbound-only server limits.
    auto const botAvailable = std::max(0, integer(s.host, "botAvailable", seatBots));
    bool const botHostAllowed = boolean(s.host, "botHostAllowed", true);
    auto const maxBots = std::min(seatBots, botAvailable);
    bool const botEditable = !inMatch && botsOn && botHostAllowed && maxBots > 0;
    bool const compact = a.w < 350.f || a.h < 236.f;
    if (compact) {
        auto const tabW = a.w * .5f;
        tabButton(r, {a.x, a.y, tabW - 2, 17}, "房间规则", !hostMembers, [this] {
            hostMembers = false;
            listOffset = 0;
        });
        tabButton(r, {a.x + tabW + 2, a.y, tabW - 2, 17}, "成员管控", hostMembers, [this] {
            hostMembers = true;
            listOffset = 0;
        });
        a.y += 20;
        a.h -= 20;
    }
    auto const w = compact ? a.w - 14.f : a.w * .55f - 5;
    if (!compact) {
        auto const code = str(s.host, "roomCode");
        auto const [phaseLabel, phaseTint] = playStage(str(s.host, "roomState"));
        playHeading(r, {a.x, a.y, w, 16.f}, std::format("房间规则   #{} · {}", code.empty() ? "------" : code, phaseLabel), phaseTint);
    }
    auto toggle = [&](float y, std::string_view label, std::string_view key, bool templateAllows = true,
                      bool lockedInMatch = false) {
        if (!templateAllows) hostDraft[std::string(key)] = false;
        bool const locked = lockedInMatch && inMatch;
        bool const can = templateAllows && !locked;
        auto const val = boolean(locked ? s.host : hostDraft, key);
        auto const blockedLabel = key == "allowThrowables" || key == "allowHeavyWeapons" ? "管理员关闭" : "模板锁定";
        r.text({a.x, y, w - 74, 17}, label, can ? White : Muted, .80f);
        if (!can) r.icon({a.x + w - 70, y, 14, 17}, "ui_lock.png", Muted, "L");
        button(
            r, {a.x + w - 54, y, 54, 17}, templateAllows ? val ? "开启" : "关闭" : blockedLabel,
            [this, key, val] {
                hostDraft[std::string(key)] = !val;
                hostDirty = true;
            },
            can, val ? Green : Muted);
    };
    auto num = [&](float y, std::string_view label, std::string_view key, int lo, int hi, int step, int def,
                   std::optional<bool> editable = std::nullopt) {
        bool const can = editable.value_or(!inMatch);
        auto const val = integer(inMatch ? s.host : hostDraft, key, def);
        r.text({a.x, y, w - 94, 16}, label, can ? White : Muted, .80f);
        button(
            r, {a.x + w - 87, y, 18, 16}, "−",
            [this, key, val, step, lo, hi] {
                hostDraft[std::string(key)] = std::clamp(val - step, lo, hi);
                hostDirty = true;
            },
            can && val > lo);
        r.text({a.x + w - 66, y, 42, 16}, std::to_string(val), can ? Cyan : Muted, .81f, Align::Center);
        button(
            r, {a.x + w - 18, y, 18, 16}, "+",
            [this, key, val, step, lo, hi] {
                hostDraft[std::string(key)] = std::clamp(val + step, lo, hi);
                hostDirty = true;
            },
            can && val < hi);
    };
    auto const renderRule = [&](int i, float y) {
        if (i == 0 || i == 2 || i == 5 || i == 7) {
            auto const accent = i == 7 ? Amber : i == 5 ? Muted : Cyan;
            r.fill({a.x, y - 2.f, w, 1.f}, accent);
        }
        switch (i) {
        case 0:
            toggle(y, "私密房间", "isPrivate");
            break;
        case 1:
            r.text({a.x, y, 44, 16}, "密码", White, .80f);
            textBox(r, {a.x + 45, y, w - 45, 16}, Input::HostPassword, "留空则取消密码", true);
            break;
        case 2: {
            auto const rawMode = str(inMatch ? s.host : hostDraft, "mode", "tdm");
            auto const current = rawMode == "td" ? std::string("tdm") : rawMode;
            std::vector<DropdownOption> choices;
            for (auto const entry : modes)
                choices.push_back({std::string(modeLabel(entry)), entry == current});
            drawDropdown(r, {a.x, y, w, 16}, "host.mode", modeLabel(current), std::move(choices),
                         [this, hostRoom](std::size_t n) {
                auto const latest = session.snapshot();
                if (hostMatchInProgress(*latest) || hostSubmitting || str(latest->host, "roomId") != hostRoom) return;
                hostDraft["mode"] = modes[n];
                hostDirty = true;
            }, false, !inMatch);
            break;
        }
        case 3:
            num(y, boolean(s.host,"scoreLocked") ? "目标分（模板）" : "目标分数", "targetScore", 1, 10000, 5, 30, !inMatch && !boolean(s.host,"scoreLocked"));
            break;
        case 4:
            num(y, boolean(s.host,"durationLocked") ? "秒数（模板）" : "局长（秒）", "matchTimeSec", 30, 3600, 30, 480, !inMatch && !boolean(s.host,"durationLocked"));
            break;
        case 5:
            toggle(y, "爆炸破坏", "allowExplosionDestroy", boolean(s.host, "templateAllowsExplode"));
            break;
        case 6:
            toggle(y, "碎玻璃", "allowGlassBreak", boolean(s.host, "templateAllowsGlass"));
            break;
        case 7: {
            auto const val = boolean(inMatch ? s.host : hostDraft, "botsEnabled");
            bool const canTurnOn = botHostAllowed && maxBots > 0;
            // A saved/draft "on" state must always be switchable off so other edits can be submitted.
            bool const can = !inMatch && (val || canTurnOn);
            r.text({a.x, y, w - 74, 17}, std::format("启用机器人（可用 {}）", botAvailable), can ? White : Muted, .80f);
            if (!can) r.icon({a.x + w - 70, y, 14, 17}, "ui_lock.png", Muted, "L");
            button(
                r, {a.x + w - 54, y, 54, 17},
                val ? "开启" : !botHostAllowed ? "管理员禁用" : maxBots == 0 ? "无可用" : "关闭",
                [this, val, maxBots] {
                    hostDraft["botsEnabled"] = !val;
                    if (!val && integer(hostDraft, "botTargetCount", 0) > maxBots)
                        hostDraft["botTargetCount"] = maxBots;
                    hostDirty = true;
                },
                can, val ? Green : Muted);
            break;
        }
        case 8:
            num(y, "机器人数量", "botTargetCount", 0, maxBots, 1, 0, botEditable);
            break;
        case 9: {
            auto const difficulty = std::clamp(integer(inMatch ? s.host : hostDraft, "botDifficulty", 1), 0, 2);
            constexpr std::array names{"简单", "普通", "困难"};
            std::vector<DropdownOption> choices;
            for (std::size_t i = 0; i < names.size(); ++i)
                choices.push_back({names[i], i == static_cast<std::size_t>(difficulty)});
            drawDropdown(r, {a.x, y, w, 16}, "host.difficulty", std::string("机器人难度：") + names[difficulty],
                         std::move(choices), [this, hostRoom](std::size_t n) {
                auto const latest = session.snapshot();
                if (hostMatchInProgress(*latest) || hostSubmitting || str(latest->host, "roomId") != hostRoom ||
                    !boolean(hostDraft, "botsEnabled")) return;
                hostDraft["botDifficulty"] = static_cast<int>(n);
                hostDirty = true;
            }, false, botEditable);
            break;
        }
        case 10:
        case 11: {
            auto const seconds = real(inMatch ? s.host : hostDraft, "spawnProtectionSec", 2.5f);
            bool const enabled = seconds > 0;
            bool const can = !inMatch && s.host.contains("spawnProtectionSec");
            auto set = [this](float value) {
                hostDraft["spawnProtectionSec"] = value;
                hostDirty = true;
            };
            if (i == 10) {
                r.text({a.x,y,w-60,17}, "出生保护", can ? White : Muted, .8f);
                button(r,{a.x+w-54,y,54,17}, enabled ? "开启" : "关闭",
                       [set,enabled] { set(enabled ? 0.f : 2.5f); }, can, enabled ? Green : Muted);
            } else {
                r.text({a.x,y,w-94,16}, "保护秒数", can && enabled ? White : Muted,.8f);
                button(r,{a.x+w-87,y,18,16}, "−", [set,seconds] { set(std::clamp(seconds-.5f,.5f,30.f)); },
                       can && seconds > .5f);
                r.text({a.x+w-66,y,42,16}, enabled ? std::format("{:g}s", seconds) : "—",
                       can && enabled ? Cyan : Muted,.81f,Align::Center);
                button(r,{a.x+w-18,y,18,16}, "+", [set,seconds] { set(std::clamp(seconds+.5f,.5f,30.f)); },
                       can && enabled && seconds < 30);
            }
            break;
        }
        case 12:
            toggle(y, "允许投掷物", "allowThrowables", boolean(s.host, "throwablesAvailable", true), true);
            break;
        case 13:
            toggle(y, "允许重武器", "allowHeavyWeapons", boolean(s.host, "heavyWeaponsAvailable", true), true);
            break;
        default:
            break;
        }
    };
    auto const foot = a.y + a.h - 18;
    if (!compact || !hostMembers) {
        if (compact) {
            rows(r, {a.x, a.y, a.w, a.h - 21.f}, 14, 19.f, [&](int i, Rect b) { renderRule(i, b.y); });
        } else {
            auto const step = std::clamp((a.h - 40.f) / 14.f, 16.f, 20.f);
            for (int i = 0; i < 14; ++i)
                renderRule(i, a.y + 17.f + static_cast<float>(i) * step);
            auto const hintY = a.y + 17.f + 14.f * step;
            if (foot - hintY >= 22.f)
                r.drawBadge({a.x, hintY, w, 18.f}, inMatch ? "本局规则已锁定" : hostDirty ? "草稿 · 尚未提交" : "已同步服务端配置",
                            inMatch || hostDirty ? Amber : Cyan);
        }
        button(
            r, {a.x, foot, compact ? a.w : w, 18}, "应用房主配置",
            [this] {
                auto const current = session.snapshot();
                if (str(current->host, "roomId") != str(hostDraft, "roomId")) {
                    notify("房间已变更 · 请等待当前房间配置同步");
                    return;
                }
                hostDraft["password"] = password;
                auto update = hostDraft;
                if (hostMatchInProgress(*current)) {
                    // Do not send stale rule edits made before the match locked them.
                    for (auto const* key : {"mode", "targetScore", "matchTimeSec", "botsEnabled", "botTargetCount",
                                            "botDifficulty", "spawnProtectionSec", "allowThrowables", "allowHeavyWeapons"})
                        update[key] = field(current->host, key);
                }
                if (session.sendRoomAction(Room::UpdateHostConfig, std::move(update))) {
                    hostSubmitFeedbackSeq = current->roomFeedbackSeq;
                    hostSubmitRevision = current->hostRevision;
                    hostSubmitting = hostDirty = true;
                } else {
                    notify("配置请求未发出");
                }
            },
            true, Amber);
    }
    if (compact && !hostMembers) return;
    auto const bx = compact ? a.x : a.x + w + 11, bw = compact ? a.w : a.w - w - 11;
    auto const& members = list(s.waiting, "members");
    auto const rosterY = compact ? 0.f : 19.f;
    if (!compact) {
        playHeading(r, {bx, a.y, bw, 16.f}, std::format("成员管控 · 玩家 {} · {} {} · 观战 {}",
                    integer(s.waiting, "playerCount"), boolean(s.waiting, "plannedBots") ? "预计 Bot" : "Bot",
                    integer(s.waiting, "botCount"), integer(s.waiting, "spectatorCount")), Amber);
    }
    Rect const roster{bx, a.y + rosterY, bw, a.h - rosterY - 23.f};
    if (!compact) waitingRosterBounds = roster;
    if (members.empty()) playEmpty(r, roster, "暂无干员", "成员会随房间快照更新");
    scrollRows(r, roster, static_cast<int>(members.size()), 21.f, compact ? listOffset : waitingRosterOffset,
               compact ? listLimit : waitingRosterLimit, [&](int i, Rect b) {
        auto const& m = members[static_cast<std::size_t>(i)];
        r.drawCard(b);
        auto const tint = teamColor(str(m, "team"));
        bool const host = boolean(m, "isHost"), bot = boolean(m, "isBot");
        r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, tint);
        auto const label = (host ? "[房主] " : "") + rosterName(bot, str(m, "name"));
        r.text({b.x + 6.f, b.y, b.w - 50.f, b.h}, label, White);
        auto const uuid = str(m, "uuid");
        button(r, {b.x + b.w - 41.f, b.y + 1.f, 39.f, b.h - 2.f}, host || bot ? "锁定" : "踢出", [this, uuid] {
            selectedMember = uuid;
            dialog = Dialog::Kick;
        }, !uuid.empty() && !host && !bot, Red);
    });
    button(
        r, {bx, foot, bw, 18}, inMatch ? "对局进行中" : "强制开始",
        [this] {
            if (!hostMatchInProgress(*session.snapshot())) dialog = Dialog::ForceStart;
        },
        !inMatch, inMatch ? Muted : Red);
}
void ClientUiHost::Impl::leave(UiRenderer& r, Rect a) {
    auto const scene = str(context, "scene");
    auto const loc = scene == "waiting"                                              ? "等待区"
                     : (scene == "spectating" || scene == "spectate")                ? "观战"
                     : (scene == "in_game" || scene == "inGame" || scene == "match") ? "局内战斗"
                                                                                     : "当前战局";
    float const w = std::min(a.w - 10, 246.f), h = 97, x = a.x + (a.w - w) * .5f, y = a.y + (a.h - h) * .5f;
    r.drawPanel({x, y, w, h}, Amber);
    r.icon({x + 9, y + 6, 20, 20}, "hud_spectate.png", Amber, "!");
    r.text({x + 34, y + 5, w - 40, 22}, std::string("当前位置：") + loc, White, 1.05f);
    r.text({x + 10, y + 32, w - 20, 23}, "撤离后将离开此战局，是否继续？", Muted, .91f);
    auto const prompt = field(context, "promptId");
    button(r, {x + 10, y + 70, w * .5f - 14, 22}, "取消", [this] { closeModal(); });
    button(
        r, {x + w * .5f + 4, y + 70, w * .5f - 14, 22}, "确认撤离",
        [this, prompt] {
            if (session.sendConfirmLeave(prompt))
                setScreen(Screen::CloseAll, false);
            else
                notify("无法确认 · 撤离信标已失效");
        },
        prompt.is_string() || prompt.is_number_integer(), Red);
}

void ClientUiHost::Impl::drawLoadoutPage(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    auto const& loadouts = list(s.gunsmith, "loadouts");
    auto const& throwables = list(s.gunsmith, "throwables");
    auto const& weapons = list(s.gunsmith, "weapons");
    auto const allowThrows = boolean(s.gunsmith, "allowThrowables", true) &&
                             boolean(s.host, "allowThrowables", true) && boolean(s.host, "throwablesAvailable", true);
    auto const allowHeavy = boolean(s.gunsmith, "allowHeavyWeapons", true) &&
                            boolean(s.host, "allowHeavyWeapons", true) && boolean(s.host, "heavyWeaponsAvailable", true);
    auto const selectedPlan = std::ranges::find_if(loadouts, [&](auto const& v) {
        return integer(v, "slotIndex") == slot;
    });
    if (!loadout.is_object() || integer(loadout, "slotIndex") != slot ||
        (!gunsDirty && gunRevision != s.gunsmithRevision && focused != Input::LoadoutName)) {
        gunRevision = s.gunsmithRevision;
        loadout = selectedPlan != loadouts.end() ? *selectedPlan : Json{{"slotIndex", slot}, {"name", ""},
            {"primaryGunId", ""}, {"secondaryGunId", ""}, {"meleeId", ""}, {"tacticalId", ""},
            {"tacticalId2", ""}, {"heavyGunId", ""}, {"primaryAttachments", Json::array()},
            {"secondaryAttachments", Json::array()}};
        loadoutName = str(loadout, "name");
        gunsDirty = false;
    }
    auto const& gateway = ClientTaczGateway::getInstance();
    auto gunName = [&](std::string const& id) {
        if (id.empty()) return std::string("未装备");
        auto const it = std::ranges::find_if(weapons, [&](auto const& v) { return str(v, "gunId") == id; });
        return gateway.resolveDisplayName(id, it == weapons.end() ? "" : str(*it, "displayName"));
    };
    auto drawGunArt = [&](Rect box, std::string const& id) {
        if (id.empty()) {
            r.text(box, "+", Muted);
            return;
        }
        drawTaczPreview(r, box, id, false, gateway.classifyWeaponIcon(id));
    };
    auto drawThrowableArt = [&](Rect box, std::string const& id) {
        if (id.starts_with("bedrock_throw:")) {
            drawThrowablePreview(r, box, id);
            return;
        }
        auto const item = std::ranges::find_if(throwables, [&](Json const& entry) { return str(entry, "id") == id; });
        if (item == throwables.end()) drawThrowablePreview(r, box, Json::object(), s.gunsmith, id);
        else drawThrowablePreview(r, box, *item, s.gunsmith, id);
    };
    auto choiceCard = [&](Rect row, std::string const& id, std::string_view label, bool isThrow,
                          bool chosen, bool enabled, std::string const& reason, auto select) {
        button(row, std::move(select), enabled, [&] {
            if (enabled) r.interactiveCard(row);
            else r.drawCard(row);
            auto const tint = !enabled ? Muted : chosen ? Cyan : White;
            if (chosen) r.fill({row.x, row.y, 2, row.h}, Cyan);
            auto const w = row.w * (isThrow ? .18f : .36f);
            Rect const art{row.x + 4, row.y + 2, w, row.h - 4};
            r.fill(art, Back);
            if (isThrow) drawThrowableArt(art.inset(2), id);
            else drawGunArt(art.inset(2), id);
            if (!enabled) r.fill(art, Color{Back.r, Back.g, Back.b, .35f});
            float const x = art.x + w + 5;
            float const badge = !enabled ? 17.f : chosen ? 33.f : 3.f;
            float const textW = std::max(1.f, row.x + row.w - x - badge);
            bool const twoLines = !enabled && !reason.empty() && row.h >= 26.f;
            r.text({x, row.y, textW, twoLines ? row.h * .54f : row.h}, label, tint, .93f);
            if (twoLines) r.text({x, row.y + row.h * .54f, textW, row.h * .46f}, reason, Amber, .74f);
            if (!enabled) r.icon({row.x + row.w - 15, row.y, 12, row.h}, "ui_lock.png", Muted, "L", true);
            else if (chosen) r.text({row.x + row.w - 30, row.y, 29, row.h}, "已选", Cyan, .76f);
            if (!enabled) r.offerTooltip(row, std::format("{} · {}", label, reason));
            else if (r.textWidth(label, .93f, row.h) > textW) r.offerTooltip(row, label);
        });
    };
    auto lockReason = [](Json const& item, bool allowed) -> std::string {
        if (!allowed) return "房间或管理员已关闭";
        if (!boolean(item, "enabled", true)) return "暂不可用";
        auto const price = integer<std::int64_t>(item, "price");
        auto const currency = str(item, "currency");
        if (price > 0 && (currency == "kill_points" || currency == "arena_coins"))
            return std::format("商店 · {} {}", formatAmount(price), currencyLabel(currency));
        return "请在商店查看解锁条件";
    };
    auto const tabW = a.w / 5.f;
    for (int i = 1; i <= 5; ++i) {
        auto const entry = std::ranges::find_if(loadouts, [&](auto const& v) { return integer(v, "slotIndex") == i; });
        tabButton(r, {a.x + (i - 1) * tabW, a.y, tabW - 2, 20},
                  entry == loadouts.end() ? std::format("方案 {} · 空", i) : std::format("方案 {}", i),
                  slot == i, [this, i] {
                      slot = i;
                      loadout = {};
                      gunsDirty = false;
                      listOffset = 0;
                  });
    }
    a.y += 24;
    a.h -= 24;
    auto const leftW = a.w * .48f;
    Rect const left{a.x, a.y, leftW - 4, a.h}, right{a.x + leftW + 2, a.y, a.w - leftW - 2, a.h};
    r.drawPanel(left);
    r.drawPanel(right);
    textBox(r, {left.x + 5, left.y + 5, left.w - 10, 20}, Input::LoadoutName, "方案名称");
    button(r, {left.x + 5, left.y + 27, left.w * .48f - 7, 17}, "保存方案", [this] {
        requestLoadoutSave(false);
    }, true, Amber);
    button(r, {left.x + left.w * .52f, left.y + 27, left.w * .48f - 7, 17}, "设为出战", [this] {
        loadout["equipAfterSave"] = true;
        requestLoadoutSave(false);
        loadout.erase("equipAfterSave");
    }, true, Cyan);
    button(r, {left.x + 5, left.y + 46, left.w - 10, 14}, "重置本方案", [this] {
        loadout = Json{{"slotIndex", slot}, {"name", loadoutName}, {"primaryGunId", ""}, {"secondaryGunId", ""},
                       {"meleeId", ""}, {"tacticalId", ""}, {"tacticalId2", ""}, {"heavyGunId", ""},
                       {"primaryAttachments", Json::array()}, {"secondaryAttachments", Json::array()}};
        gunsDirty = true;
        notify("已清空草稿，选择主武器或副武器后保存");
    }, true, Amber);
    r.text({left.x + 5, left.y + 61, left.w - 10, 12}, "复制来源方案", Muted, .76f);
    auto const sourceW = (left.w - 10) / 5.f;
    for (int i = 1; i <= 5; ++i)
        tabButton(r, {left.x + 5 + (i - 1) * sourceW, left.y + 73, sourceW - 2, 14}, std::to_string(i),
                  copySourceSlot == i, [this, i] { copySourceSlot = i; });
    button(r, {left.x + 5, left.y + 88, left.w - 10, 15}, "复制到当前方案", [this, sourcePlans = loadouts] {
        auto const source = std::ranges::find_if(sourcePlans, [&](auto const& v) {
            return integer(v, "slotIndex") == copySourceSlot;
        });
        if (source == sourcePlans.end() || copySourceSlot == slot) return;
        loadout = *source;
        loadout["slotIndex"] = slot;
        loadoutName = str(loadout, "name") + " 副本";
        loadout["name"] = loadoutName;
        gunsDirty = true;
        (void)saveLoadout();
    }, copySourceSlot != slot);
    auto const primary = str(loadout, "primaryGunId"), secondaryGun = str(loadout, "secondaryGunId");
    auto const cardY = left.y + 105;
    auto drawGunCard = [&](Rect card, std::string_view label, std::string const& id, bool isSecondary) {
        r.drawCard(card);
        drawGunArt({card.x + 4, card.y + 2, card.w - 8, 23}, id);
        r.text({card.x + 4, card.y + 25, card.w - 8, 11}, label, Cyan, .72f);
        r.text({card.x + 4, card.y + 36, card.w - 8, 13}, gunName(id), White, .84f);
        r.offerTooltip(card, gunName(id));
        targets.push_back({card, [this, isSecondary] {
            secondary = isSecondary;
            loadoutPage = false;
            gunsmithPane = 0;
            setScreen(Screen::Gunsmith);
        }});
    };
    auto const gunCardW = (left.w - 14.f) * .5f;
    drawGunCard({left.x + 5, cardY, gunCardW, 50}, "主武器 · 改装", primary, false);
    drawGunCard({left.x + 9 + gunCardW, cardY, gunCardW, 50}, "副武器 · 改装", secondaryGun, true);
    if (allowHeavy && left.h >= 190) {
        auto const heavy = str(loadout, "heavyGunId");
        Rect const card{left.x + 5, cardY + 53, left.w - 10, 32};
        r.drawCard(card);
        float const artW = card.w * .43f;
        drawGunArt({card.x + 3, card.y + 3, artW - 6, 26}, heavy);
        r.text({card.x + artW, card.y + 1, card.w - artW - 4, 13}, "重武器 · 第四格", Amber, .76f);
        r.text({card.x + artW, card.y + 13, card.w - artW - 4, 17}, gunName(heavy), White, .9f);
        targets.push_back({card, [this] { blur(); loadoutPicker = 3; listOffset = 0; }});
    }
    auto const count = std::clamp(integer(s.gunsmith, "throwableCount", 2), 0, 8);
    float const throwY = cardY + (allowHeavy ? 88 : 53);
    if (allowThrows && throwY + 32 <= left.y + left.h) {
        for (int i = 0; i < 2; ++i) {
            auto const id = str(loadout, i ? "tacticalId2" : "tacticalId");
            auto const entry = std::ranges::find_if(throwables, [&](auto const& item) { return str(item, "id") == id; });
            Rect const card{left.x + 5 + i * (gunCardW + 4), throwY, gunCardW, 30};
            r.interactiveCard(card);
            if (entry != throwables.end())
                drawThrowablePreview(r, {card.x + 3, card.y + 3, 24, 24}, *entry, s.gunsmith, id);
            r.text({card.x + 29, card.y + 1, card.w - 31, 13}, i ? "投掷位 B" : "投掷位 A", Cyan, .72f);
            r.text({card.x + 29, card.y + 13, card.w - 31, 15}, entry == throwables.end() ? "未装备" :
                   std::format("{} ×{}", str(*entry, "displayName", id), count), White, .76f);
            targets.push_back({card, [this, i] { blur(); loadoutPicker = 2; throwableSlot = i; listOffset = 0; }});
        }
    }
    r.offerTooltip({left.x + 5, left.y + left.h - 18, left.w - 10, 15},
                   selectedPlan != loadouts.end() && boolean(*selectedPlan, "isActive") ? "当前出战方案"
                                                                                         : "可保存、复制或调整装备");

    auto const pickerW = (right.w - 10.f) * .25f;
    constexpr std::array<std::string_view, 4> pickerLabels{"主武器", "副武器", "投掷物", "重武器"};
    for (int i = 0; i < 4; ++i)
        tabButton(r, {right.x + 5 + i * pickerW, right.y + 5, pickerW - 2, 19}, pickerLabels[i],
                  loadoutPicker == i, [this, i] { blur(); loadoutPicker = i; listOffset = 0; });
    auto const pickerY = right.y + 28;
    if (loadoutPicker == 0 || loadoutPicker == 1) {
        auto const secondarySlot = loadoutPicker == 1;
        auto const gunKey = secondarySlot ? "secondaryGunId" : "primaryGunId";
        auto const partsKey = secondarySlot ? "secondaryAttachments" : "primaryAttachments";
        auto const equipped = str(loadout, gunKey);
        auto const filterSlot = static_cast<std::size_t>(secondarySlot);
        auto const& filter = weaponFilters[filterSlot];
        auto const query = lower(filter.query);
        std::array<int, weapon_picker::labels.size()> counts{};
        std::set<std::string> seen;
        std::vector<weapon_picker::Choice> candidates;
        for (std::size_t i = 0; i < weapons.size(); ++i) {
            auto const& weapon = weapons[i];
            auto const id = str(weapon, "gunId");
            if (id.empty()) continue;
            auto const type = weaponCategory(weapon, id);
            if (!weapon_picker::fitsSlot(str(weapon, "category"), secondarySlot, type) || !seen.insert(id).second)
                continue;
            auto const unlocked = boolean(weapon, "unlocked") && boolean(weapon, "enabled", true);
            if (filter.unlockedOnly && !unlocked) continue;
            if (!query.empty() && !matches(query, gateway.resolveDisplayName(id, str(weapon, "displayName")), id)
                && !matches(query, str(weapon, "displayName"))) continue;
            ++counts[0];
            ++counts[weapon_picker::filterIndex(type)];
            if (filter.accepts(type, unlocked)) candidates.push_back({i, unlocked, id == equipped});
        }
        weapon_picker::sortChoices(candidates);

        float const x = right.x + 5, w = right.w - 10;
        float const categoryW = std::min(96.f, w * .38f);
        float const toggleW = w >= 222.f ? 60.f : 44.f;
        bool const stack = w < 205.f && right.h >= 122.f;
        std::vector<DropdownOption> options;
        for (std::size_t i = 0; i < counts.size(); ++i)
            options.push_back({std::format("{}  {}", weapon_picker::labels[i], counts[i]), i == filter.category});
        drawDropdown(r, {x, pickerY, stack ? w - toggleW - 3.f : categoryW, 18.f},
                     secondarySlot ? "loadout.secondary" : "loadout.primary",
                     weapon_picker::labels[filter.category], std::move(options),
                     [this, filterSlot](std::size_t i) {
                         if (i >= weapon_picker::labels.size()) return;
                         weaponFilters[filterSlot].category = i;
                         listOffset = 0;
                     });
        tabButton(r, {x + w - toggleW, pickerY, toggleW, 18.f}, w >= 222.f ? "仅已解锁" : "已解锁",
                  filter.unlockedOnly, [this, filterSlot] {
                      auto& current = weaponFilters[filterSlot];
                      current.unlockedOnly = !current.unlockedOnly;
                      listOffset = 0;
                  });
        float const searchX = stack ? x : x + categoryW + 3.f;
        float const searchW = stack ? w : std::max(1.f, w - categoryW - toggleW - 6.f);
        float const searchY = stack ? pickerY + 21.f : pickerY;
        textBox(r, {searchX, searchY, searchW, 18.f}, Input::WeaponSearch,
                searchW < 86.f ? "搜索" : "搜索枪名或 ID");
        Rect const area{x, searchY + 22.f, w, std::max(0.f, right.y + right.h - searchY - 26.f)};
        if (candidates.empty()) {
            bool const filtered = filter.unlockedOnly || filter.category || !filter.query.empty();
            if (filtered)
                button(r, {x, area.y, w, 20.f}, "没有匹配的武器 · 清空筛选", [this, filterSlot] {
                    blur();
                    weaponFilters[filterSlot] = {};
                    listOffset = 0;
                });
            else r.text({x, area.y, w, 20.f}, "暂无可选武器", Muted, .88f, Align::Center);
        }
        rows(r, area, static_cast<int>(candidates.size()), 36, [&](int i, Rect row) {
            auto const& candidate = candidates[static_cast<std::size_t>(i)];
            auto const& weapon = weapons[candidate.index];
            auto const id = str(weapon, "gunId");
            choiceCard(row, id, gunName(id), false, candidate.equipped, candidate.unlocked,
                       candidate.unlocked ? std::string{} : lockReason(weapon, true),
                       [this, id, gunKey, partsKey] {
                           if (str(loadout, gunKey) == id) return;
                           loadout[gunKey] = id;
                           loadout[partsKey] = Json::array();
                           gunsDirty = true;
                           listOffset = 0;
                       });
        });
    } else if (loadoutPicker == 2) {
        auto const label = [&](std::string const& id) -> std::string {
            if (id.empty()) return "空";
            for (auto const& item : throwables) if (str(item, "id") == id) return str(item, "displayName", id);
            return id;
        };
        auto const first = str(loadout, "tacticalId"), second = str(loadout, "tacticalId2");
        r.text({right.x + 5, pickerY, right.w - 10, 15},
               allowThrows ? std::format("每位 ×{} · 当前合计 {} 枚", count, count * (!first.empty() + !second.empty())) : "房间或管理员已关闭投掷物",
               allowThrows ? Cyan : Muted, .80f);
        tabButton(r, {right.x + 5, pickerY + 17, (right.w - 12) * .5f, 18},
                  std::format("A · {}", label(first)), throwableSlot == 0,
                  [this] { throwableSlot = 0; listOffset = 0; });
        tabButton(r, {right.x + 7 + (right.w - 12) * .5f, pickerY + 17, (right.w - 12) * .5f, 18},
                  std::format("B · {}", label(second)), throwableSlot == 1,
                  [this] { throwableSlot = 1; listOffset = 0; });
        button(r, {right.x + 5, pickerY + 38, right.w - 10, 16}, "清空所选投掷位", [this] {
            loadout[throwableSlot ? "tacticalId2" : "tacticalId"] = "";
            gunsDirty = true;
        }, allowThrows);
        // The gunsmith snapshot already resolves SKU aliases, prerequisites and
        // permanent ownership. A stale shop view must not relock a usable item.
        std::vector<weapon_picker::Choice> choices;
        for (std::size_t i = 0; i < throwables.size(); ++i) {
            auto const& item = throwables[i];
            auto const id = str(item, "id");
            if (id.empty() || str(item, "itemId").empty()) continue;
            choices.push_back({i, boolean(item, "enabled", true) && boolean(item, "unlocked"),
                               id == (throwableSlot ? second : first)});
        }
        weapon_picker::sortChoices(choices);
        auto const listY = pickerY + 57;
        rows(r, {right.x + 5, listY, right.w - 10, std::max(0.f, right.y + right.h - listY - 4.f)},
             static_cast<int>(choices.size()), 30, [&](int i, Rect row) {
                 auto const& choice = choices[static_cast<std::size_t>(i)];
                 auto const& item = throwables[choice.index];
                 auto const id = str(item, "id");
                 bool const enabled = allowThrows && choice.unlocked;
                 choiceCard(row, str(item, "itemId"), std::format("{} ×{}", str(item, "displayName", id), count), true,
                            choice.equipped, enabled, enabled ? std::string{} : lockReason(item, allowThrows), [this, id] {
                     loadout[throwableSlot ? "tacticalId2" : "tacticalId"] = id;
                     gunsDirty = true;
                     listOffset = 0;
                 });
             });
    } else {
        auto const heavyY = pickerY;
        r.text({right.x + 5, heavyY, right.w - 10, 15}, allowHeavy ? "第四格 · 重武器" : "管理员已关闭重武器",
               allowHeavy ? Amber : Muted, .84f);
        button(r, {right.x + 5, heavyY + 17, right.w - 10, 17}, "清空重武器", [this] {
            loadout["heavyGunId"] = "";
            gunsDirty = true;
        }, allowHeavy);
        std::vector<weapon_picker::Choice> heavyItems;
        std::set<std::string> seen;
        auto const equipped = str(loadout, "heavyGunId");
        for (std::size_t i = 0; i < weapons.size(); ++i) {
            auto const& weapon = weapons[i];
            auto const id = str(weapon, "gunId");
            auto const declared = str(weapon, "category");
            if (declared != "rpg" && declared != "heavy" && (!declared.empty() || weaponCategory(weapon, id) != 7))
                continue;
            if (id.empty() || !seen.insert(id).second) continue;
            heavyItems.push_back({i, boolean(weapon, "enabled", true) && boolean(weapon, "unlocked"), id == equipped});
        }
        weapon_picker::sortChoices(heavyItems);
        if (heavyItems.empty()) r.text({right.x + 5, heavyY + 37, right.w - 10, 20}, "暂无可选重武器", Muted);
        rows(r, {right.x + 5, heavyY + 37, right.w - 10, std::max(0.f, right.y + right.h - heavyY - 42)},
             static_cast<int>(heavyItems.size()), 36, [&](int i, Rect row) {
                 auto const& choice = heavyItems[static_cast<std::size_t>(i)];
                 auto const& weapon = weapons[choice.index];
                 auto const id = str(weapon, "gunId");
                 auto const enabled = allowHeavy && choice.unlocked;
                 choiceCard(row, id, gunName(id), false, choice.equipped, enabled,
                            enabled ? std::string{} : lockReason(weapon, allowHeavy),
                            [this, id] { loadout["heavyGunId"] = id; gunsDirty = true; listOffset = 0; });
             });
    }
}

void ClientUiHost::Impl::gunsmith(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    if (inspectState != InspectState::None) {
        auto const message = inspectState == InspectState::Starting ? "正在等待服务端准备手持检视…"
                                                                    : "正在等待服务端保存方案…";
        r.text(a, message, Amber, 1.f, Align::Center);
        return;
    }
    auto const& loadouts = list(s.gunsmith, "loadouts");
    auto const& weaponList = list(s.gunsmith, "weapons");
    auto const& partList = list(s.gunsmith, "attachments");
    if (s.gunsmithRevision != gunRevision || !loadout.is_object()) {
        clearPreview();
        gunRevision = s.gunsmithRevision;
        if (!gunsDirty || !loadout.is_object()) {
            auto pos = std::ranges::find_if(loadouts, [&](auto const& v) { return integer(v, "slotIndex") == slot; });
            loadout = pos != loadouts.end() ? *pos
                                            : Json{{"slotIndex", slot},
                                                   {"name", ""},
                                                   {"primaryGunId", ""},
                                                   {"secondaryGunId", ""},
                                                   {"meleeId", ""},
                                                   {"tacticalId", ""},
                                                   {"tacticalId2", ""},
                                                   {"heavyGunId", ""},
                                                   {"primaryAttachments", Json::array()},
                                                   {"secondaryAttachments", Json::array()}};
            loadoutName = str(loadout, "name");
        }
    }
    float const stride = a.w / 3.f;
    tabButton(r, {a.x, a.y, stride - 2, 17}, "主武器", !secondary, [this] {
        secondary = false; clearPreview(); listOffset = 0;
    });
    tabButton(r, {a.x + stride, a.y, stride - 2, 17}, "副武器", secondary, [this] {
        secondary = true; clearPreview(); listOffset = 0;
    });
    button(r, {a.x + stride * 2, a.y, stride, 17}, "3D 检视", [this] { requestLoadoutSave(true); },
           !str(loadout, secondary ? "secondaryGunId" : "primaryGunId").empty(), Amber);
    a.y += 20;
    a.h -= 20;
    bool const compact = a.w < 390.f || a.h < 211.f;
    if (compact) {
        constexpr std::array<std::string_view, 2> paneLabels{"改装", "性能"};
        auto const stride = a.w / static_cast<float>(paneLabels.size());
        for (std::size_t i = 0; i < paneLabels.size(); ++i) {
            auto const pane = static_cast<int>(i);
            tabButton(r, {a.x + static_cast<float>(i) * stride, a.y, stride - 2, 16}, paneLabels[i],
                      gunsmithPane == pane, [this, pane] {
                          gunsmithPane = pane;
                          listOffset = 0;
                      });
        }
        a.y += 19;
        a.h -= 19;
    }
    bool const showAssembly = !compact || gunsmithPane == 0;
    bool const showStats = !compact || gunsmithPane == 1;
    float const rw = std::clamp(a.w * .34f, 115.f, 190.f), mw = a.w - rw - 6.f;
    Rect const middle = (compact ? a : Rect{a.x, a.y, mw, a.h}).inset(5);
    Rect const right = (compact ? a : Rect{a.x + a.w - rw, a.y, rw, a.h}).inset(5);
    if (showAssembly) r.drawPanel(compact ? a : Rect{a.x, a.y, mw, a.h});
    if (showStats) r.drawPanel(compact ? a : Rect{a.x + a.w - rw, a.y, rw, a.h}, Amber);
    auto const partsKey = secondary ? "secondaryAttachments" : "primaryAttachments";
    auto const gunId = str(loadout, secondary ? "secondaryGunId" : "primaryGunId");
    auto const equipped = attachments(loadout, partsKey);
    auto const weaponIt = std::ranges::find_if(weaponList, [&](auto const& v) { return str(v, "gunId") == gunId; });
    auto& gateway = ClientTaczGateway::getInstance();
    if (showAssembly) {
        if (!compact) {
            playHeading(r, {middle.x, middle.y, 68.f, 14.f}, "配件改装", Cyan);
            if (!gunId.empty()) {
                drawTaczPreview(r, {middle.x + 70, middle.y, 39, 15}, gunId, false, gateway.classifyWeaponIcon(gunId));
                auto const& weapons = list(s.gunsmith, "weapons");
                auto const gun = std::ranges::find_if(weapons, [&](auto const& v) { return str(v, "gunId") == gunId; });
                r.text({middle.x + 112, middle.y, middle.w - 112, 14}, gateway.resolveDisplayName(gunId,
                    gun == weapons.end() ? "" : str(*gun, "displayName")), White, .85f);
            }
        }
        auto rowY = middle.y + (compact ? 0.f : 18.f);
        auto setPart = [this, partsKey, equipped](std::string_view type, std::string const& id) {
            auto next = equipped;
            std::erase_if(next, [=](auto const& item) { return slotName(item.first) == type; });
            if (!id.empty()) next.emplace_back(type, id);
            loadout[partsKey] = std::move(next);
            gunsDirty = true;
            clearPreview();
        };
        auto const partColumns = compact ? 6 : 3;
        auto const sw = middle.w / static_cast<float>(partColumns);
        for (int i = 0; i < 6; ++i) {
            auto const slotType = slots[static_cast<std::size_t>(i)];
            auto const present = std::ranges::find_if(equipped, [=](auto const& p) { return slotName(p.first) == slotType; });
            Rect b{middle.x + static_cast<float>(i % partColumns) * sw,
                   rowY + static_cast<float>(i / partColumns) * 36.f, sw - 2, compact ? 16.f : 33.f};
            if (compact) {
                tabButton(r, b, slotLabels[static_cast<std::size_t>(i)], selectedPart == i, [this, i] {
                    selectedPart = i;
                    listOffset = 0;
                });
                continue;
            }
            r.drawCard(b, i == selectedPart);
            r.icon({b.x + 2, b.y + 3, 15, 15}, std::string("slot_") + std::string(slotType) + ".png",
                   i == selectedPart ? Cyan : Muted, "+");
            r.text({b.x + 18, b.y + 2, b.w - 20, 14}, slotLabels[static_cast<std::size_t>(i)], White, .80f);
            auto const part = present == equipped.end() ? partList.end() : std::ranges::find_if(partList, [&](auto const& v) {
                return str(v, "attachmentId") == present->second;
            });
            r.text({b.x + 3, b.y + 17, b.w - 5, 14},
                   present == equipped.end() ? "空位" : gateway.resolveDisplayName(
                       present->second, part != partList.end() ? str(*part, "displayName") : std::string{}), Muted, .80f);
            targets.push_back({b, [this, i] { selectedPart = i; listOffset = 0; }});
        }
        rowY += compact ? 18.f : 73.f;
        auto const partType = slots[static_cast<std::size_t>(selectedPart)];
        auto const findW = middle.w - 44.f;
        textBox(r, {middle.x, rowY, findW, 17}, Input::Search, "搜索白名单配件");
        button(r, {middle.x + findW + 3, rowY, 41, 17}, "卸下", [=] { setPart(partType, {}); },
               std::ranges::any_of(equipped, [=](auto const& p) { return slotName(p.first) == partType; }));
        rowY += compact ? 18.f : 21.f;
        auto const* oemIds = weaponIt != weaponList.end() ? &list(*weaponIt, "oemAttachmentIds") : nullptr;
        auto const isOemForCurrentWeapon = [oemIds](std::string_view id) {
            return oemIds && std::ranges::any_of(*oemIds, [id](Json const& value) {
                auto const* key = value.get_ptr<std::string const*>();
                return key && *key == id;
            });
        };
        auto const q = lower(search);
        std::vector<Json const*> filtered;
        if (weaponIt != weaponList.end()) {
            auto const& allow = list(*weaponIt, "compatibleAttachmentIds");
            for (auto const& item : partList) {
                auto const id = str(item, "attachmentId");
                if (!id.empty() && slotName(str(item, "slotType")) == partType &&
                    std::ranges::any_of(allow, [&](auto const& key) { return key == id; }) &&
                    matches(q, gateway.resolveDisplayName(id, str(item, "displayName")), id)) filtered.push_back(&item);
            }
            std::stable_partition(filtered.begin(), filtered.end(), [&](Json const* entry) {
                return isOemForCurrentWeapon(str(*entry, "attachmentId"));
            });
        }
        if (filtered.empty())
            r.text({middle.x, rowY, middle.w, 20}, !s.gunsmith.is_object() ? "等待武器目录同步" :
                   weaponIt == weaponList.end() ? "请先在战备方案中选择此槽位武器" : "该槽位暂无可用兼容配件",
                   Muted, .80f, Align::Center);
        rows(r, {middle.x, rowY, middle.w, middle.y + middle.h - rowY}, static_cast<int>(filtered.size()),
             compact ? 17.f : 23.f, [&](int i, Rect b) {
                 auto const& item = *filtered[static_cast<std::size_t>(i)];
                 auto const id = str(item, "attachmentId");
                 bool const oem = isOemForCurrentWeapon(id);
                 bool const open = oem || boolean(item, "unlocked", true);
                 r.drawCard(b);
                 if (oem) r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, Amber);
                 auto label = gateway.resolveDisplayName(id, str(item, "displayName", id));
                 if (oem && !label.contains("原厂")) label += " (原厂)";
                 auto const quoteW = std::min(82.f, std::max(46.f, b.w * .38f));
                 r.text({b.x + 30.f, b.y, b.w - 30.f - (open ? 49.f : quoteW + 3.f), b.h},
                        label, oem ? Amber : open ? White : Muted);
                 drawTaczPreview(r, {b.x + 3, b.y + 1, 24, b.h - 2}, id, true,
                                 std::string("slot_") + std::string(partType) + ".png");
                 if (open) {
                     bool const selected = std::ranges::any_of(equipped, [&](auto const& p) {
                         return slotName(p.first) == partType && p.second == id;
                     });
                     button(r, {b.x + b.w - 44, b.y + 1, 43, b.h - 2}, selected ? "已装备" : "装备",
                            [this, id, setPart, partType] { stopInspect(); setPart(partType, id); }, !selected);
                 } else {
                     auto const& items = list(s.shop, "items");
                     auto const found = std::ranges::find_if(items, [&](auto const& product) {
                         if (!boolean(product, "enabled", true)) return false;
                         auto const productId = str(product, "itemId");
                         return productId == id || productEntity(product, s.gunsmith, productId) == id;
                     });
                     auto const quote = std::format("{} {}", formatAmount(integer<std::int64_t>(item, "price")),
                                                    currencyLabel(str(item, "currency")));
                     Rect const buy{b.x + b.w - quoteW - 1.f, b.y + 1.f, quoteW, b.h - 2.f};
                     auto const canBuy = !isInActiveMatch(s);
                     button(buy, [this, product = found != items.end() ? *found : Json{},
                                  hash = str(s.shop, "catalogHash", s.shopCatalogHash)] {
                         if (isInActiveMatch(*session.snapshot())) return;
                         if (product.is_object()) openPurchase(product, hash);
                         else setScreen(Screen::ArmoryShop);
                     }, canBuy, [&] {
                         r.drawButton(buy, {}, canBuy, Amber);
                         r.money({buy.x + 3.f, buy.y, buy.w - 6.f, buy.h}, quote, canBuy ? Amber : Muted,
                                 .88f, Align::Center);
                         r.offerTooltip(buy, quote);
                     });
                 }
             });
    }
    if (!showStats) return;
    gunsmithProperties(r, right, gunId, equipped, compact);
    button(
        r, {right.x, right.y + right.h - 19, right.w, 19}, gunsDirty ? "保存方案 *" : "保存方案",
        [this] { requestLoadoutSave(false); },
        !str(loadout, "primaryGunId").empty() || !str(loadout, "secondaryGunId").empty(), Amber);
}

namespace {
void drawPlayerAsset(UiRenderer& r, Rect b, Json const& item, Json const& gunsmith, std::string_view id,
                     std::string_view fallback) {
    auto const category = str(item, "category");
    auto const kind = str(item, "consumableKind");
    if (kind == "double_kill_points") fallback = "hud_boost_card.png";
    else if (kind == "reserve_ammo_boost") fallback = "hud_ammo_supply.png";
    else if (kind == "supply_voucher") fallback = "ui_shop_tag.png";
    if (category == "throwable") {
        drawThrowablePreview(r, b, item, gunsmith, id);
        return;
    }
    auto entity = productEntity(item, gunsmith, id);
    if (entity.empty() && category == "preset") {
        auto const& presets = list(gunsmith, "presets");
        auto const kit = std::ranges::find_if(presets, [&](Json const& v) { return str(v, "presetId") == id; });
        if (kit != presets.end()) entity = str(*kit, "primaryGunId");
    }
    drawTaczPreview(r, b, entity, category == "attachment", fallback);
}
} // namespace

void ClientUiHost::Impl::shop(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    int const categoryColumns = std::clamp(static_cast<int>(a.w / 72.f), 3, static_cast<int>(categories.size()));
    int const categoryRows = (static_cast<int>(categories.size()) + categoryColumns - 1) / categoryColumns;
    float const categoryWidth = a.w / static_cast<float>(categoryColumns);
    float const categoryHeight = static_cast<float>(categoryRows) * 18.f + 5.f;
    for (std::size_t i = 0; i < categories.size(); ++i) {
        auto const row = static_cast<int>(i) / categoryColumns;
        auto const column = static_cast<int>(i) % categoryColumns;
        tabButton(r, {a.x + static_cast<float>(column) * categoryWidth,
                      a.y + static_cast<float>(row) * 18.f, categoryWidth - 2.f, 18.f},
                  categoryLabels[i], shopCategory == static_cast<int>(i), [this, i] {
                      shopCategory = static_cast<int>(i);
                      listOffset = 0;
                  });
    }
    auto const& wallet = field(s.inventory, "wallet");
    bool const inlineFilters = a.w >= 492.f;
    auto const searchW = inlineFilters ? a.w * .43f : a.w;
    textBox(r, {a.x, a.y + categoryHeight, searchW, 19.f}, Input::Search, "搜索名称、口径或标签");
    static constexpr std::array ownershipLabels{"所有状态", "可购买", "已拥有"};
    static constexpr std::array orderLabels{"默认顺序", "价格升序", "价格降序"};
    static constexpr std::array currencyLabels{"全部币种", "击杀点", "竞技币"};
    auto const filterX = inlineFilters ? a.x + searchW + 4.f : a.x;
    auto const filterY = a.y + categoryHeight + (inlineFilters ? 0.f : 23.f);
    float const filterW = (a.x + a.w - filterX - 8.f) / 3.f;
    auto const select = [&](int column, std::string_view id, auto const& labels, int& state) {
        std::vector<DropdownOption> choices;
        for (std::size_t i = 0; i < labels.size(); ++i)
            choices.push_back({labels[i], i == static_cast<std::size_t>(state)});
        drawDropdown(r, {filterX + static_cast<float>(column) * (filterW + 4.f), filterY, filterW, 19.f}, id,
                     labels[static_cast<std::size_t>(state)], std::move(choices),
                     [&state](std::size_t n) { state = static_cast<int>(n); });
    };
    select(0, "shop.status", ownershipLabels, shopOwnershipFilter);
    select(1, "shop.price", orderLabels, shopPriceOrder);
    select(2, "shop.currency", currencyLabels, shopCurrencyFilter);
    auto const cat = categories[static_cast<std::size_t>(shopCategory)];
    auto const q = lower(search);
    auto const hash = str(s.shop, "catalogHash", s.shopCatalogHash);
    auto const& own = list(s.inventory, "ownership");
    auto const& purchaseLimits = field(s.inventory, "purchaseLimitsRemaining");
    auto const quota = [&](Json const& item) {
        return integer<std::int64_t>(purchaseLimits, str(item, "skuId"), -1);
    };
    auto const canAfford = [&](std::string_view currency, std::int64_t price) {
        auto const balance = currency == "kill_points" ? integer<std::int64_t>(wallet, "killPoints", -1)
                           : currency == "arena_coins" ? integer<std::int64_t>(wallet, "arenaCoins", -1) : -1;
        return price >= 0 && (balance < 0 || balance >= price);
    };
    auto owned = [&](std::string_view id) {
        return std::ranges::any_of(own, [&](Json const& v) {
            auto const* literal = v.get_ptr<std::string const*>();
            return literal ? *literal == id : str(v, "itemId") == id;
        });
    };
    auto const& gateway = ClientTaczGateway::getInstance();
    std::vector<Json const*> visibleItems;
    for (auto const& item : list(s.shop, "items")) {
        if (str(item, "category") != cat || !boolean(item, "enabled", true) || str(item, "skuId").empty()) continue;
        auto const id = str(item, "itemId"), currency = str(item, "currency", "kill_points");
        auto const prerequisite = str(item, "prerequisiteItemId");
        bool const ownedItem = boolean(item, "permanent", true) && owned(id);
        bool const availableItem = !ownedItem && (prerequisite.empty() || owned(prerequisite)) && quota(item) != 0 &&
            canAfford(currency, integer<std::int64_t>(item, "price", -1));
        if ((shopOwnershipFilter == 1 && !availableItem) || (shopOwnershipFilter == 2 && !ownedItem)) continue;
        if ((shopCurrencyFilter == 1 && currency != "kill_points") ||
            (shopCurrencyFilter == 2 && currency != "arena_coins")) continue;
        if (q.empty()) {
            visibleItems.push_back(&item);
            continue;
        }
        auto const entity = productEntity(item, s.gunsmith, id);
        if (matches(q, gateway.resolveDisplayName(entity.empty() ? id : entity, str(item, "displayName")), id) ||
            matches(q, str(item, "caliber"), str(item, "description")) ||
            std::ranges::any_of(list(item, "tags"), [&](auto const& tag) {
                return tag.is_string() && matches(q, tag.template get<std::string>());
            }))
            visibleItems.push_back(&item);
    }
    if (shopPriceOrder != 0) {
        // Currencies are not equivalent. Group by currency, then sort prices within each group.
        std::stable_sort(visibleItems.begin(), visibleItems.end(), [this](Json const* lhs, Json const* rhs) {
            auto const lCurrency = str(*lhs, "currency"), rCurrency = str(*rhs, "currency");
            if (lCurrency != rCurrency) return lCurrency < rCurrency;
            auto const lPrice = integer<std::int64_t>(*lhs, "price", -1), rPrice = integer<std::int64_t>(*rhs, "price", -1);
            if ((lPrice < 0) != (rPrice < 0)) return lPrice >= 0;
            return shopPriceOrder == 1 ? lPrice < rPrice : lPrice > rPrice;
        });
    }
    auto const listTop = filterY - a.y + 45.f;
    constexpr float step = 93.f, gap = 5.f;
    r.text({a.x, filterY + 22.f, a.w, 17.f}, std::format("{} · {} 件{}", categoryLabels[static_cast<std::size_t>(shopCategory)],
           visibleItems.size(), shopPriceOrder && !shopCurrencyFilter ? " · 按币种分组" : ""), Cyan);
    Rect const area{a.x, a.y + listTop, a.w, a.h - listTop};
    if (visibleItems.empty())
        playEmpty(r, area, s.shop.is_null() ? "正在同步商品目录" : "没有匹配商品", "可调整分类、所有权、币种或搜索条件");
    int const columns = a.w >= 560.f ? std::min(3, static_cast<int>(a.w / 275.f)) : 1;
    int const cells = static_cast<int>(visibleItems.size());
    rows(r, area, (cells + columns - 1) / columns, step, [&](int row, Rect line) {
        float const cellW = (line.w - static_cast<float>(columns - 1) * gap) / static_cast<float>(columns);
        for (int column = 0; column < columns && row * columns + column < cells; ++column) {
            auto const& item = *visibleItems[static_cast<std::size_t>(row * columns + column)];
            auto const id = str(item, "itemId"), currency = str(item, "currency", "kill_points");
            auto const prerequisite = str(item, "prerequisiteItemId");
            bool const isOwned = boolean(item, "permanent", true) && owned(id);
            bool const missing = !prerequisite.empty() && !owned(prerequisite);
            auto const remaining = quota(item);
            auto const price = integer<std::int64_t>(item, "price", -1), original = integer<std::int64_t>(item, "originalPrice"),
                       limit = integer<std::int64_t>(item, "limitPerPlayer");
            auto const entity = productEntity(item, s.gunsmith, id);
            auto const name = gateway.resolveDisplayName(entity.empty() ? id : entity, str(item, "displayName", id));
            Rect const b{line.x + static_cast<float>(column) * (cellW + gap), line.y, cellW, line.h};
            float const artW = std::clamp(b.w * .21f, 50.f, 116.f), textX = b.x + artW + 13.f;
            float const textW = b.x + b.w - textX - 5.f;
            auto const tint = isOwned ? Green : missing ? Red : Cyan;
            r.interactiveCard(b);
            r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, tint);
            Rect const art{b.x + 6.f, b.y + 5.f, artW, b.h - 10.f};
            r.fill(art, Back);
            auto const fallback = categoryIcon(cat, "ui_shop_tag.png");
            drawPlayerAsset(r, art.inset(4.f), item, s.gunsmith, id, fallback);
            r.text({textX, b.y + 2.f, textW, 15.f}, name, White, 1.10f);
            auto const description = str(item, "description");
            auto const caliber = str(item, "caliber");
            r.text({textX, b.y + 17.f, textW, 12.f}, caliber.empty() ? description : caliber + " · " + description, Muted);
            auto restriction = prerequisite.empty() ? std::string{} : "前置：" + prerequisite;
            if (limit > 0) restriction = remaining >= 0 ? std::format("限购剩余 {}/{}  {}", remaining, limit, restriction)
                                                        : std::format("限购 {}  {}", limit, restriction);
            r.text({textX, b.y + 28.f, textW, 12.f}, restriction, missing ? Red : Muted);
            float const bottom = b.y + b.h - 19.f;
            if (price >= 0) {
                auto const coin = currency == "arena_coins" ? Cyan : Amber;
                auto const unit = currencyLabel(currency);
                auto const quote = std::format("{} {}", formatAmount(price), unit);
                // The amount and currency own their full row; neither is squeezed beside a button or reference price.
                r.icon({textX, bottom - 16.f, 13.f, 13.f}, currencyIcon(currency), coin);
                r.money({textX + 16.f, bottom - 17.f, textW - 16.f, 16.f}, quote, coin);
                if (original > price)
                    r.money({textX, bottom - 31.f, textW, 14.f},
                            std::format("原价 {} {}", formatAmount(original), unit), Muted, .89f);
            }
            button(r, {b.x + b.w - 59.f, bottom, 54.f, 16.f}, isOwned ? "已拥有" : missing ? "未解锁" : remaining == 0 ? "已达限额" : "购买",
                   [this, item, hash] {
                       if (!isInActiveMatch(*session.snapshot())) openPurchase(item, hash);
                   }, !isOwned && !missing && remaining != 0 && price >= 0 && !hash.empty() && !isInActiveMatch(s),
                   isOwned ? Green : Amber);
        }
    });
}
namespace {
std::string_view playSupplyKind(std::string_view kind) {
    if (kind == "double_kill_points") return "击杀点加成";
    if (kind == "reserve_ammo_boost") return "备弹增强";
    if (kind == "supply_voucher") return "补给券";
    if (kind == "tactical_pack") return "战术补给";
    return kind.empty() ? "其他物资" : kind;
}

std::string_view playAssetKind(std::string_view kind) {
    auto const pos = std::ranges::find(categories, kind);
    return pos == categories.end() ? "其他资产" : categoryLabels[static_cast<std::size_t>(pos - categories.begin())];
}
} // namespace

void ClientUiHost::Impl::supply(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    auto const tabW = std::min(100.f, (a.w - 8.f) / 3.f);
    tabButton(r, {a.x, a.y, tabW, 19}, "永久资产", !supplies, [this] {
        if (supplies) listOffset = 0;
        supplies = false;
    });
    tabButton(r, {a.x + tabW + 4, a.y, tabW, 19}, "消耗物资", supplies, [this] {
        if (!supplies) listOffset = 0;
        supplies = true;
    });
    button(r, {a.x + a.w - tabW, a.y, tabW, 19}, "刷新库存", [this] { eco(Eco::RequestInventory); });
    auto const& entries = list(s.inventory, supplies ? "supplies" : "ownership");
    auto const& merchandise = list(s.shop, "items");
    auto& activeFilter = supplies ? supplyKindFilter : supplyAssetFilter;
    std::vector<std::string> kinds;
    struct Asset {
        Json const* item;
        Json const* goods;
        std::string id, kind;
    };
    std::vector<Asset> visibleAssets;
    for (auto const& item : entries) {
        auto const sku = str(item, "skuId");
        auto id = item.is_string() ? item.get<std::string>() : str(item, "itemId");
        auto const found = std::ranges::find_if(merchandise, [&](Json const& goods) {
            return !sku.empty() ? str(goods, "skuId") == sku : !id.empty() && str(goods, "itemId") == id;
        });
        auto const& goods = found == merchandise.end() ? item : *found;
        if (id.empty()) id = str(goods, "itemId", sku);
        auto kind = supplies ? str(item, "consumableKind", str(goods, "consumableKind")) : str(goods, "category");
        if (kind.empty()) kind = "other";
        if (std::ranges::find(kinds, kind) == kinds.end()) kinds.push_back(kind);
        visibleAssets.push_back({&item, &goods, std::move(id), std::move(kind)});
    }
    std::ranges::sort(kinds);
    if (!activeFilter.empty() && std::ranges::find(kinds, activeFilter) == kinds.end()) activeFilter.clear();
    if (!activeFilter.empty()) std::erase_if(visibleAssets, [&activeFilter](Asset const& asset) { return asset.kind != activeFilter; });
    auto const kindLabel = [&](std::string_view key) -> std::string_view {
        if (key.empty()) return supplies ? "所有物资" : "所有资产";
        if (key == "other") return supplies ? "其他物资" : "其他资产";
        return supplies ? playSupplyKind(key) : playAssetKind(key);
    };
    auto const switchWidth = std::min(120.f, a.w * .43f);
    std::vector<DropdownOption> choices{{std::string(kindLabel({})), activeFilter.empty()}};
    for (auto const& kind : kinds) choices.push_back({std::string(kindLabel(kind)), activeFilter == kind});
    auto const haveKinds = !kinds.empty();
    drawDropdown(r, {a.x, a.y + 24.f, switchWidth, 19.f}, supplies ? "supply.consumables" : "supply.assets",
                 kindLabel(activeFilter), std::move(choices), [this, consumables = supplies, kinds = std::move(kinds)](std::size_t i) {
        auto& value = consumables ? supplyKindFilter : supplyAssetFilter;
        value = i == 0 ? std::string{} : kinds[i - 1];
    }, false, haveKinds);
    r.text({a.x + switchWidth + 6.f, a.y + 24.f, a.w - switchWidth - 6.f, 19.f},
           std::format("{} / {} 项  ·  {}", visibleAssets.size(), entries.size(),
                       supplies ? "仅符合条件的对局消耗场次" : "下架不影响已有所有权"), Cyan);
    constexpr float listTop = 49.f, step = 53.f;
    Rect const area{a.x, a.y + listTop, a.w, a.h - listTop};
    if (visibleAssets.empty())
        playEmpty(r, area, s.inventory.is_null() ? "正在同步库存" : "暂无匹配物资",
                  entries.empty() ? "可前往装备商城查看可用商品" : "可切换分类查看其他物资");
    rows(r, area, static_cast<int>(visibleAssets.size()), step, [&](int i, Rect b) {
        auto const& entry = visibleAssets[static_cast<std::size_t>(i)];
        auto const& item = *entry.item;
        auto const& goods = *entry.goods;
        auto const entity = productEntity(goods, s.gunsmith, entry.id);
        auto const category = str(goods, "category");
        auto const name = ClientTaczGateway::getInstance().resolveDisplayName(
            entity.empty() ? entry.id : entity, str(goods, "displayName", entry.id));
        auto const remaining = integer(item, "activeMatchesRemaining"), duration = integer(item, "durationMatches");
        auto const quantity = integer<std::int64_t>(item, "quantity");
        auto const active = supplies && remaining > 0;
        r.interactiveCard(b);
        r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, active ? Green : Cyan);
        auto const fallback = categoryIcon(category, supplies ? "ui_supply_crate.png" : "ui_gunsmith.png");
        float const artW = std::clamp(b.w * .15f, 39.f, 80.f);
        Rect const art{b.x + 5.f, b.y + 4.f, artW, b.h - 8.f};
        r.fill(art, Back);
        drawPlayerAsset(r, art.inset(3.f), goods, s.gunsmith, entry.id, fallback);
        float const textX = art.x + art.w + 6.f, actionX = b.x + b.w - 79.f, textW = actionX - textX - 5.f;
        r.text({textX, b.y + 2.f, textW, 15.f}, name, White, 1.10f);
        if (supplies) {
            auto const sku = str(item, "skuId");
            r.text({textX, b.y + 16.f, textW, 14.f}, std::format("{} · 库存 {} · 每次 {} 局", kindLabel(entry.kind), quantity, duration), Muted);
            r.text({textX, b.y + 30.f, textW, 14.f}, active ? std::format("已激活 · 剩余 {} 局", remaining) : "未激活",
                   active ? Green : Muted);
            if (active && duration > 0)
                r.drawProgressBar({textX, b.y + b.h - 4.f, textW, 2.f}, static_cast<float>(remaining) / static_cast<float>(duration), Green);
            bool const sameKindActive = std::ranges::any_of(entries, [&](Json const& other) {
                return integer(other, "activeMatchesRemaining") > 0 && str(other, "consumableKind") == str(item, "consumableKind");
            });
            button(r, {actionX, b.y + 14.f, 74.f, 21.f}, active ? "已激活" : sameKindActive ? "同类已激活" : "下局激活",
                   [this, sku] {
                       if (!isInActiveMatch(*session.snapshot())) eco(Eco::ActivateSupply, {{"skuId", sku}, {"txNonce", nonce()}});
                   }, !sku.empty() && quantity > 0 && !sameKindActive && !isInActiveMatch(s), active ? Green : Amber);
        } else {
            auto const source = str(item, "source");
            r.text({textX, b.y + 17.f, textW, 14.f}, std::format("{} · {}", kindLabel(entry.kind),
                   source.empty() ? "永久拥有" : source == "shop" ? "商城购入" : source), Green);
            button(r, {actionX, b.y + 14.f, 74.f, 21.f}, "前往枪匠台", [this] { setScreen(Screen::Gunsmith); });
        }
    });
}
