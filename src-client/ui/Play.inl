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

void ClientUiHost::Impl::openWaitingGunsmith(ClientSnapshot const& s) {
    auto const selected = selectedLoadoutSlot(s.waiting);
    auto const ref = str(s.waiting, "loadoutRef");
    bool const preset = selected == 0 && ref.starts_with("kit:");
    if (selected) slot = selected;
    // Presets have no editable slot: offer to clone that kit to the current custom slot.
    loadout = {};
    secondary = false;
    gunsmithPane = preset ? 1 : 0;
    gunsmithTab = preset ? 2 : 0;
    setScreen(Screen::Gunsmith);
    if (preset) search = ref.substr(4);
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
    if (ffa) {
        auto const readyCount = std::ranges::count_if(members, [](Json const& row) { return boolean(row, "ready"); });
        r.drawBadge({a.x, a.y, a.w, summaryH}, std::format("作战编队 · {} / {} 人 · {} 就绪", members.size(),
                    integer(waiting, "maxPlayers", 16), readyCount), Cyan);
    } else {
        float const w = (a.w - 4.f) * .5f;
        r.drawBadge({a.x, a.y, w, summaryH}, std::format("红队  {} 人", teamSize(waiting, "red")), Red);
        r.drawBadge({a.x + w + 4.f, a.y, w, summaryH}, std::format("蓝队  {} 人", teamSize(waiting, "blue")), Blue);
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
        auto const name = std::string(boolean(m, "isHost") ? "★ " : "") + (bot ? "[机器人] " : "") + str(m, "name", "干员");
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
    auto const workshopLabel = deploy ? "进入枪匠台改枪" : "打开枪匠台改装";
    button(r, {a.x, end - workshopH, a.w, workshopH}, workshopLabel, [this] {
        auto const latest = session.snapshot();
        if (str(latest->waiting, "roomId") != waitingRoomId) return;
        if (!isInActiveMatch(*latest) || isRespawnLocked(*latest)) openWaitingGunsmith(*latest);
    }, !isInActiveMatch(s) || isRespawnLocked(s), Amber);
    auto const previewH = end - workshopH - 2.f - a.y;
    if (previewH < 12.f) return;
    bool const stacked = !deploy && previewH >= 76.f;
    float const gap = 4.f, w = stacked ? a.w : (a.w - gap) * .5f;
    float const h = stacked ? std::min(61.f, (previewH - gap) * .5f) : std::min(104.f, previewH);
    float const y = a.y + (previewH - (stacked ? 2.f * h + gap : h)) * .5f;
    auto const& gateway = ClientTaczGateway::getInstance();
    for (int i = 0; i < 2; ++i) {
        Rect const b{a.x + (stacked ? 0.f : static_cast<float>(i) * (w + gap)),
                     y + (stacked ? static_cast<float>(i) * (h + gap) : 0.f), w, h};
        auto const id = str(kit, i == 0 ? "primaryGunId" : "secondaryGunId");
        auto const entry = std::ranges::find_if(weapons, [&](auto const& v) { return str(v, "gunId") == id; });
        auto const name = id.empty() ? i == 0 ? "未装备主武器" : "未装备副武器"
                                    : gateway.resolveDisplayName(id, entry == weapons.end() ? std::string{} : str(*entry, "displayName"));
        auto const parts = attachments(kit, i == 0 ? "primaryAttachments" : "secondaryAttachments");
        auto const partCount = std::ranges::count_if(parts, [](auto const& part) { return !part.second.empty(); });
        r.drawCard(b);
        r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, i == 0 ? Cyan : Amber);
        bool const largePicture = deploy && h >= 74.f;
        float const artW = largePicture ? b.w - 12.f : std::min(56.f, b.w * .36f);
        float const artH = largePicture ? h - 46.f : std::min(28.f, h - 4.f);
        Rect const art{b.x + 5.f, largePicture ? b.y + 3.f : b.y + (h - artH) * .5f, artW, artH};
        if (artH >= 10.f) {
            r.fill(art, Back);
            if (largePicture) {
                auto const corner = std::min(12.f, art.w * .15f);
                auto const accent = i == 0 ? Cyan : Amber;
                r.fill({art.x, art.y, corner, 1.f}, accent);
                r.fill({art.x, art.y, 1.f, corner}, accent);
                r.fill({art.x + art.w - corner, art.y + art.h - 1.f, corner, 1.f}, accent);
                r.fill({art.x + art.w - 1.f, art.y + art.h - corner, 1.f, corner}, accent);
            }
            drawTaczPreview(r, art.inset(1.f), id, false, id.empty() ? (i == 0 ? "weapon_rifle.png" : "weapon_pistol.png")
                                                                     : gateway.classifyWeaponIcon(id));
        }
        auto const textX = largePicture ? b.x + 6.f : b.x + artW + 8.f;
        auto const textW = b.x + b.w - textX - 4.f;
        auto const nameTint = id.empty() ? Muted : White;
        if (h >= 38.f) {
            auto const textY = largePicture ? b.y + artH + 3.f : b.y + (h - 37.f) * .5f;
            r.text({textX, textY, textW, 12.f}, i == 0 ? "主武器" : "副武器", i == 0 ? Cyan : Amber);
            r.text({textX, textY + 12.f, textW, 13.f}, name, nameTint);
            if (!id.empty()) r.text({textX, textY + 25.f, textW, 12.f}, std::format("{} 配件 · 已就绪", partCount), Muted);
        } else if (h >= 23.f) {
            auto const textY = b.y + (h - 22.f) * .5f;
            r.text({textX, textY, textW, 11.f}, name, nameTint);
            if (!id.empty()) r.text({textX, textY + 11.f, textW, 11.f}, std::format("{} 配件", partCount), Muted);
        } else {
            r.text({textX, b.y, textW, h}, name, nameTint);
        }
    }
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
        r.text({a.x, y, w - 74, 17}, label, can ? White : Muted, .80f);
        if (!can) r.icon({a.x + w - 70, y, 14, 17}, "ui_lock.png", Muted, "L");
        button(
            r, {a.x + w - 54, y, 54, 17}, templateAllows ? val ? "开启" : "关闭" : "模板锁定",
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
        default:
            break;
        }
    };
    auto const foot = a.y + a.h - 18;
    if (!compact || !hostMembers) {
        if (compact) {
            rows(r, {a.x, a.y, a.w, a.h - 21.f}, 12, 19.f, [&](int i, Rect b) { renderRule(i, b.y); });
        } else {
            auto const step = std::clamp((a.h - 40.f) / 12.f, 16.f, 20.f);
            for (int i = 0; i < 12; ++i)
                renderRule(i, a.y + 17.f + static_cast<float>(i) * step);
            auto const hintY = a.y + 17.f + 12.f * step;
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
                                            "botDifficulty", "spawnProtectionSec"})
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
        auto const bots = std::ranges::count_if(members, [](Json const& m) { return boolean(m, "isBot"); });
        playHeading(r, {bx, a.y, bw, 16.f}, std::format("成员管控 · {} 人 +{} 机器人", members.size() - static_cast<std::size_t>(bots), bots), Amber);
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
        auto const label = (host ? "[房主] " : bot ? "[机器人] " : "") + str(m, "name");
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
                                                   {"primaryAttachments", Json::array()},
                                                   {"secondaryAttachments", Json::array()}};
            loadoutName = str(loadout, "name");
        }
    }
    bool const compact = a.w < 390.f || a.h < 211.f;
    if (compact) {
        constexpr std::array<std::string_view, 3> paneLabels{"出战方案", "组装", "性能"};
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
    bool const showLoadout = !compact || gunsmithPane == 0;
    bool const showAssembly = !compact || gunsmithPane == 1;
    bool const showStats = !compact || gunsmithPane == 2;
    float const lw = std::clamp(a.w * .20f, 76.f, 115.f), rw = std::clamp(a.w * .34f, 115.f, 190.f),
                mw = a.w - lw - rw - 12;
    Rect const left = (compact ? a : Rect{a.x, a.y, lw, a.h}).inset(5);
    Rect const middle = (compact ? a : Rect{a.x + lw + 6, a.y, mw, a.h}).inset(5);
    Rect const right = (compact ? a : Rect{a.x + a.w - rw, a.y, rw, a.h}).inset(5);
    if (showLoadout) r.drawPanel(compact ? a : Rect{a.x, a.y, lw, a.h});
    if (showAssembly) r.drawPanel(compact ? a : Rect{a.x + lw + 6, a.y, mw, a.h});
    if (showStats) r.drawPanel(compact ? a : Rect{a.x + a.w - rw, a.y, rw, a.h}, Amber);
    auto const gunKey = secondary ? "secondaryGunId" : "primaryGunId";
    auto const partsKey = secondary ? "secondaryAttachments" : "primaryAttachments";
    auto const gunId = str(loadout, gunKey);
    auto const equipped = attachments(loadout, partsKey);
    auto const weaponIt = std::ranges::find_if(weaponList, [&](auto const& v) { return str(v, "gunId") == gunId; });
    auto& gateway = ClientTaczGateway::getInstance();
    if (showLoadout) {
        if (!compact) playHeading(r, {left.x, left.y, left.w, 14.f}, "01  出战方案", Cyan);
        auto const tabW = left.w / 5;
        for (int i = 1; i <= 5; ++i) {
            auto const pos =
                std::ranges::find_if(loadouts, [&](auto const& v) { return integer(v, "slotIndex") == i; });
            bool const active = pos != loadouts.end() && boolean(*pos, "isActive");
            Rect const slotTab{left.x + static_cast<float>(i - 1) * tabW, left.y + (compact ? 0.f : 16.f), tabW - 1.f, 16.f};
            tabButton(r, slotTab, std::to_string(i), slot == i, [this, i] {
                if (slot != i) {
                    if (gunsDirty) notify("已切换方案 · 未保存草稿已丢弃");
                    stopInspect();
                    slot = i;
                    loadout = {};
                    gunsDirty = false;
                    clearPreview();
                    listOffset = 0;
                    gunsmithStatsOffset = 0;
                }
            });
            if (active) r.fill({slotTab.x + 2.f, slotTab.y + slotTab.h - 2.f, slotTab.w - 4.f, 1.f}, Green);
        }
        textBox(r, {left.x, left.y + (compact ? 18.f : 36.f), left.w, 17}, Input::LoadoutName, "方案名称");
        button(r, {left.x, left.y + (compact ? 37.f : 57.f), compact ? left.w * .32f : left.w, 17}, "新建方案", [this] {
            stopInspect();
            loadout = Json{{"slotIndex", slot},
                           {"name", "新方案"},
                           {"primaryGunId", ""},
                           {"secondaryGunId", ""},
                           {"meleeId", ""},
                           {"tacticalId", ""},
                           {"primaryAttachments", Json::array()},
                           {"secondaryAttachments", Json::array()}};
            loadoutName = "新方案";
            gunsDirty = true;
            gunsmithTab = 1;
            gunsmithPane = 1;
            gunsmithWeaponCategory = 0;
            search.clear();
            listOffset = 0;
            clearPreview();
        });
        button(r,
               {left.x + (compact ? left.w * .34f : 0.f), left.y + (compact ? 37.f : 77.f),
                compact ? left.w * .32f : left.w, 17},
               "克隆预设", [this] {
                   gunsmithTab = 2;
                   gunsmithPane = 1;
                   gunsmithWeaponCategory = 0;
                   listOffset = 0;
                   search.clear();
               });
        button(
            r,
            {left.x + (compact ? left.w * .68f : 0.f), left.y + (compact ? 37.f : 97.f),
             compact ? left.w * .32f : left.w, 17},
            "设为出战", [this] { gun(Gun::SetActiveLoadout, {{"slotIndex", slot}}); },
            !gunsDirty &&
                std::ranges::any_of(loadouts, [&](auto const& v) { return integer(v, "slotIndex") == slot; }));
        tabButton(r, {left.x, left.y + (compact ? 56.f : 120.f), left.w * (compact ? .28f : .5f) - 1, 17}, "主武器",
                  !secondary, [this] {
                      stopInspect();
                      secondary = false;
                      gunsmithWeaponCategory = 0;
                      clearPreview();
                      listOffset = 0;
                  });
        tabButton(r,
                  {left.x + left.w * (compact ? .29f : .5f), left.y + (compact ? 56.f : 120.f),
                   left.w * (compact ? .28f : .5f), 17},
                  "副武器", secondary, [this] {
                      stopInspect();
                      secondary = true;
                      gunsmithWeaponCategory = 0;
                      clearPreview();
                      listOffset = 0;
                  });
        auto const foot = left.y + left.h - 19;
        auto previewY = left.y + (compact ? 76.f : 141.f);
        auto const nameY = compact ? left.y + left.h - 15.f : foot - 18.f;
        if (nameY - previewY >= 48.f) {
            bool const activeSlot = std::ranges::any_of(loadouts, [&](auto const& v) {
                return integer(v, "slotIndex") == slot && boolean(v, "isActive");
            });
            r.drawBadge({left.x, previewY, left.w, 14.f}, gunsDirty ? "未保存的草稿" : activeSlot ? "当前出战" : "编辑方案",
                        gunsDirty ? Amber : activeSlot ? Green : Muted);
            previewY += 18.f;
        }
        if (nameY >= previewY) {
            Rect const box{left.x, previewY, left.w, nameY - previewY - 2.f};
            if (box.h >= 18.f) {
                r.drawCard(box);
                if (gunId.empty()) {
                    r.text(box.inset(3.f), "当前槽位未装备", Muted, 1.f, Align::Center);
                } else {
                    drawTaczPreview(r, box.inset(4.f), gunId, false, gateway.classifyWeaponIcon(gunId));
                }
            }
            if (!gunId.empty()) {
                auto const label = weaponIt != weaponList.end() ? str(*weaponIt, "displayName") : std::string{};
                r.text({left.x, nameY, left.w, 14.f}, gateway.resolveDisplayName(gunId, label), White, 1.f, Align::Center);
            }
        }
        Rect const inspect{left.x + (compact ? left.w * .58f : 0.f), compact ? left.y + 56.f : foot,
                           compact ? left.w * .42f : left.w, 17};
        button(r, inspect, "3D 检视 · Z", [this] { requestLoadoutSave(true); }, !gunId.empty(), Amber);
        r.offerTooltip(inspect, "3D 检视：进入后按 Z 键改枪");
    }
    if (showAssembly) {
        if (!compact) playHeading(r, {middle.x, middle.y, middle.w, 14.f}, "02  装备与配件", Cyan);
        auto const tw = middle.w / 3;
        auto chooseTab = [this](int t) {
            if (gunsmithTab == t) return;
            gunsmithTab = t;
            gunsmithWeaponCategory = 0;
            listOffset = 0;
            search.clear();
        };
        tabButton(r, {middle.x, middle.y + (compact ? 0.f : 16.f), tw - 2, 16}, "配件", gunsmithTab == 0,
                  [=] { chooseTab(0); });
        tabButton(r, {middle.x + tw, middle.y + (compact ? 0.f : 16.f), tw - 2, 16}, "武器", gunsmithTab == 1,
                  [=] { chooseTab(1); });
        tabButton(r, {middle.x + 2 * tw, middle.y + (compact ? 0.f : 16.f), tw, 16}, "预设", gunsmithTab == 2,
                  [=] { chooseTab(2); });
        float rowY = middle.y + (compact ? 18.f : 37.f);
        auto setPart = [this, partsKey, equipped](std::string_view type, std::string const& id) {
            auto next = equipped;
            std::erase_if(next, [=](auto const& item) { return slotName(item.first) == type; });
            if (!id.empty()) next.emplace_back(type, id);
            loadout[partsKey] = std::move(next);
            gunsDirty = true;
            clearPreview();
        };
        if (gunsmithTab == 0) {
            auto const partColumns = compact ? 6 : 3;
            auto const sw = middle.w / static_cast<float>(partColumns);
            for (int i = 0; i < 6; ++i) {
                auto const slotType = slots[static_cast<std::size_t>(i)];
                auto const present =
                    std::ranges::find_if(equipped, [=](auto const& p) { return slotName(p.first) == slotType; });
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
                auto const part =
                    present == equipped.end() ? partList.end() : std::ranges::find_if(partList, [&](auto const& v) {
                        return str(v, "attachmentId") == present->second;
                    });
                r.text({b.x + 3, b.y + 17, b.w - 5, 14},
                       present == equipped.end() ? "空位" : gateway.resolveDisplayName(
                           present->second, part != partList.end() ? str(*part, "displayName") : std::string{}),
                       Muted, .80f);
                targets.push_back({b, [this, i] {
                                       selectedPart = i;
                                       listOffset = 0;
                                   }});
            }
            rowY += compact ? 18.f : 73.f;
        }
        auto const q = lower(search);
        std::vector<Json const*> filtered;
        if (gunsmithTab == 1) {
            std::array<bool, gunsmithFilterLabels.size()> present{};
            present[0] = true;
            std::vector<std::pair<Json const*, int>> candidates;
            for (auto const& entry : weaponList) {
                auto const id = str(entry, "gunId");
                if (id.empty()) continue;
                auto const category = str(entry, "category");
                auto const type = weaponCategory(entry, id);
                bool const wrongSlot = category == "primary" ? secondary
                                       : category == "secondary" || category == "pistol" || type == 6 ? !secondary
                                                                                                       : false;
                if (type == attachmentCategory || wrongSlot) continue;
                present[static_cast<std::size_t>(type)] = true;
                candidates.emplace_back(&entry, type);
            }
            if (!present[static_cast<std::size_t>(gunsmithWeaponCategory)]) {
                gunsmithWeaponCategory = 0;
                listOffset = 0;
            }
            int const nTabs = static_cast<int>(std::ranges::count(present, true));
            int const columns = std::min(nTabs, std::max(1, static_cast<int>(middle.w / 43.f)));
            auto const stride = middle.w / static_cast<float>(columns);
            int n = 0;
            for (int i = 0; i < static_cast<int>(present.size()); ++i) {
                if (!present[static_cast<std::size_t>(i)]) continue;
                tabButton(r, {middle.x + static_cast<float>(n % columns) * stride,
                              rowY + static_cast<float>(n / columns) * 16.f, stride - 2.f, 14.f},
                          gunsmithFilterLabels[static_cast<std::size_t>(i)], gunsmithWeaponCategory == i, [this, i] {
                              gunsmithWeaponCategory = i;
                              listOffset = 0;
                          });
                ++n;
            }
            rowY += static_cast<float>((nTabs + columns - 1) / columns) * 16.f;
            for (auto const& [entry, type] : candidates) {
                if (gunsmithWeaponCategory != 0 && gunsmithWeaponCategory != type) continue;
                auto const id = str(*entry, "gunId");
                if (q.empty() || matches(q, gateway.resolveDisplayName(id, str(*entry, "displayName")), id))
                    filtered.push_back(entry);
            }
        }
        auto const partType = slots[static_cast<std::size_t>(selectedPart)];
        auto const findW = (gunsmithTab == 0 ? middle.w - 44 : middle.w);
        textBox(r, {middle.x, rowY, findW, 17}, Input::Search,
                gunsmithTab == 0   ? "搜索白名单配件"
                : gunsmithTab == 1 ? "搜索武器"
                                   : "搜索预设");
        if (gunsmithTab == 0)
            button(
                r, {middle.x + findW + 3, rowY, 41, 17}, "卸下", [=] { setPart(partType, {}); },
                std::ranges::any_of(equipped, [=](auto const& p) { return slotName(p.first) == partType; }));
        rowY += compact ? 18.f : 21.f;
        auto const* oemIds = weaponIt != weaponList.end() ? &list(*weaponIt, "oemAttachmentIds") : nullptr;
        auto const isOemForCurrentWeapon = [oemIds](std::string_view id) {
            return oemIds && std::ranges::any_of(*oemIds, [id](Json const& value) {
                auto const* key = value.get_ptr<std::string const*>();
                return key && *key == id;
            });
        };
        auto entries = [&](Json const& items, auto&& can) {
            for (auto const& item : items)
                if (can(item)) filtered.push_back(&item);
        };
        if (gunsmithTab == 0 && weaponIt != weaponList.end()) {
            auto const& allow = list(*weaponIt, "compatibleAttachmentIds");
            entries(partList, [&](auto const& v) {
                auto const id = str(v, "attachmentId");
                return !id.empty() && slotName(str(v, "slotType")) == partType &&
                       std::ranges::any_of(allow, [&](auto const& key) { return key == id; }) &&
                       matches(q, gateway.resolveDisplayName(id, str(v, "displayName")), id);
            });
            std::stable_partition(filtered.begin(), filtered.end(), [&](Json const* entry) {
                return isOemForCurrentWeapon(str(*entry, "attachmentId"));
            });
        } else if (gunsmithTab == 2)
            entries(list(s.gunsmith, "presets"),
                    [&](auto const& v) { return matches(q, str(v, "name"), str(v, "presetId")); });
        if (filtered.empty()) {
            auto const message = !s.gunsmith.is_object() ? "等待武器目录同步"
                                : gunsmithTab == 0 && q.empty() ? "该槽位暂无可用兼容配件"
                                                                 : "无匹配条目";
            r.text({middle.x, rowY, middle.w, 20}, message, Muted, .80f, Align::Center);
        }
        rows(r, {middle.x, rowY, middle.w, middle.y + middle.h - rowY}, static_cast<int>(filtered.size()),
             compact ? 17.f : 23.f, [&](int i, Rect b) {
                 auto const& v = *filtered[static_cast<std::size_t>(i)];
                 auto const id = str(v, gunsmithTab == 0 ? "attachmentId" : gunsmithTab == 1 ? "gunId" : "presetId");
                 bool const oem = gunsmithTab == 0 && isOemForCurrentWeapon(id);
                 bool const open = oem || boolean(v, "unlocked", true);
                 r.drawCard(b);
                 if (oem) r.fill({b.x, b.y + 1.f, 2.f, b.h - 2.f}, Amber);
                 auto label = str(v, "displayName", str(v, "name"));
                 if (gunsmithTab < 2) {
                     bool const part = gunsmithTab == 0;
                     auto const fallback = part ? std::string("slot_") + std::string(partType) + ".png"
                                                : std::string(gateway.classifyWeaponIcon(id));
                     drawTaczPreview(r, {b.x + 3, b.y + 1, 24, b.h - 2}, id, part, fallback);
                     label = gateway.resolveDisplayName(id, label);
                 } else if (label.empty()) {
                     label = id;
                 }
                 if (oem && !label.contains("原厂")) label += " (原厂)";
                 auto const textX = gunsmithTab < 2 ? 30.f : 3.f;
                 bool const showQuote = gunsmithTab != 2 && !open;
                 auto const quoteW = std::min(82.f, std::max(46.f, b.w * .38f));
                 auto const actionW = showQuote ? quoteW + 3.f : 49.f;
                 r.text({b.x + textX, b.y, b.w - textX - actionW, b.h}, label, oem ? Amber : open ? White : Muted);
                 if (gunsmithTab == 2) {
                     button(
                         r, {b.x + b.w - 46, b.y + 1, 45, b.h - 2}, "克隆",
                         [this, id] {
                             gun(Gun::ClonePreset, {{"slotIndex", slot}, {"presetId", id}});
                             gunsDirty = false;
                         },
                         !id.empty(), Amber);
                 } else if (open) {
                     bool const selected = gunsmithTab == 0 ? std::ranges::any_of(equipped, [&](auto const& p) {
                         return slotName(p.first) == partType && p.second == id;
                     }) : id == gunId;
                     button(
                         r, {b.x + b.w - 44, b.y + 1, 43, b.h - 2}, selected ? "已装备" : "装备",
                         [this, id, gunKey, partsKey, setPart, partType] {
                             stopInspect();
                             if (gunsmithTab == 0)
                                 setPart(partType, id);
                             else {
                                 loadout[gunKey] = id;
                                 loadout[partsKey] = Json::array();
                                 gunsDirty = true;
                                 clearPreview();
                             }
                         },
                         !selected);
                 } else {
                     auto const& items = list(s.shop, "items");
                     auto const found = std::ranges::find_if(items, [&](auto const& item) {
                         if (!boolean(item, "enabled", true)) return false;
                         auto const itemId = str(item, "itemId");
                         return itemId == id || productEntity(item, s.gunsmith, itemId) == id;
                     });
                     auto const quote = std::format("{} {}", formatAmount(integer<std::int64_t>(v, "price")),
                                                    currencyLabel(str(v, "currency")));
                     Rect const buy{b.x + b.w - quoteW - 1.f, b.y + 1.f, quoteW, b.h - 2.f};
                     auto const canBuy = !isInActiveMatch(s);
                     button(
                         buy, [this, item = found != items.end() ? *found : Json{},
                               hash = str(s.shop, "catalogHash", s.shopCatalogHash)] {
                             if (isInActiveMatch(*session.snapshot())) return;
                             if (item.is_object())
                                 openPurchase(item, hash);
                             else
                                 setScreen(Screen::ArmoryShop);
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
    float const w = a.w / 7.f;
    for (std::size_t i = 0; i < categories.size(); ++i)
        tabButton(r, {a.x + static_cast<float>(i) * w, a.y, w - 2, 18}, categoryLabels[i], shopCategory == static_cast<int>(i),
                  [this, i] {
                      shopCategory = static_cast<int>(i);
                      listOffset = 0;
                  });
    auto const& wallet = field(s.inventory, "wallet");
    bool const inlineFilters = a.w >= 492.f;
    auto const searchW = inlineFilters ? a.w * .43f : a.w;
    textBox(r, {a.x, a.y + 23.f, searchW, 19.f}, Input::Search, "搜索名称、口径或标签");
    static constexpr std::array ownershipLabels{"所有状态", "可购买", "已拥有"};
    static constexpr std::array orderLabels{"默认顺序", "价格升序", "价格降序"};
    static constexpr std::array currencyLabels{"全部币种", "击杀点", "竞技币"};
    auto const filterX = inlineFilters ? a.x + searchW + 4.f : a.x;
    auto const filterY = a.y + (inlineFilters ? 23.f : 46.f);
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
