// Included by Play.inl. Room browsing and map presentation share the native hit layout.
namespace {
using MapScope = net::MapPresentationScope;

std::string playMapName(Json const& data) {
    return str(data, "templateName", str(data, "templateId", "未知地图"));
}

std::string playRoomName(Json const& data) {
    auto const name = str(data, "roomName");
    return name.empty() ? playMapName(data) : name;
}

std::uint64_t playMapRevision(Json const& data) {
    return integer<std::uint64_t>(data, "presentationRevision");
}

bool playLobbyAllowed(ClientSnapshot const& s) {
    return s.accepted && !hasRoomMembership(s) && !isInActiveMatch(s) && !isRespawnLocked(s) &&
           !boolean(field(s.lobby, "buildProgress"), "active");
}

Json const* playFindPublicRoom(Json const& rooms, std::string_view id, std::string_view code) {
    if (id.empty() && code.empty()) return nullptr;
    auto const& entries = list(rooms, "rooms");
    auto const entry = std::ranges::find_if(entries, [&](Json const& v) {
        return !boolean(v, "isPrivate") && (id.empty() || str(v, "roomId") == id) &&
               (code.empty() || str(v, "roomCode") == code);
    });
    return entry != entries.end() ? &*entry : nullptr;
}

void playCoverPill(UiRenderer& r, Rect b, std::string_view label, Color color = White) {
    r.fill(b, {.026f, .065f, .090f, .86f});
    r.text(b.inset(2.f), label, color, .86f, Align::Center);
}

void playPrimary(UiRenderer& r, Rect b, std::string_view label, bool enabled) {
    if (!enabled) {
        r.drawButton(b, label, false, Amber);
        return;
    }
    r.primary(b, label, false);
}

std::string playMapFacts(Json const& map, int limit) {
    auto const x = integer(map, "sizeX"), y = integer(map, "sizeY"), z = integer(map, "sizeZ");
    auto const capacity = std::format("上限 {} 人", limit);
    return x > 0 && y > 0 && z > 0 ? std::format("{} × {} × {} 格  ·  {}", x, y, z, capacity) : capacity;
}

// Two native caption lines with a full tooltip when the authored text needs more room.
void playMapDescription(UiRenderer& r, Rect b, Json const& presentation) {
    auto const details = str(presentation, "description");
    if (details.empty()) {
        r.text(b, presentation.is_null() ? "正在同步地图资料…" : "暂无地图简介", Muted);
        return;
    }
    auto const lineH = std::clamp(r.textLineHeight(.90f), 11.f, 16.f);
    if (b.h < 2.f * lineH) {
        r.text(b, details, White, .90f);
        return;
    }
    auto const columns = std::max(1, static_cast<int>(b.w / (lineH * .92f)));
    auto end = std::size_t{0};
    auto const stop = details.find_first_of("\r\n");
    for (int i = 0; i < columns && end < details.size() && end != stop; ++i) {
        ++end;
        while (end < details.size() && (static_cast<unsigned char>(details[end]) & 0xc0) == 0x80) ++end;
    }
    r.text({b.x, b.y, b.w, lineH}, std::string_view{details}.substr(0, end), White, .90f);
    if (end < details.size()) {
        auto const next = details.find_first_not_of(" \r\n", end);
        if (next != std::string::npos) {
            r.text({b.x, b.y + lineH, b.w, lineH}, std::string_view{details}.substr(next), White, .90f);
            r.offerTooltip(b, details);
        }
    }
}
} // namespace

void ClientUiHost::Impl::drawRoomLobbyActions(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    constexpr float gap = 4.f;
    auto const createW = std::min(65.f, a.w * .60f);
    auto const refreshW = std::min(46.f, std::max(0.f, a.w - createW - gap));
    auto const right = a.x + a.w, createX = right - createW;
    auto const allowed = playLobbyAllowed(s) && !buildRequested && !buildCancelling;
    button(r, {createX - gap - refreshW, a.y, refreshW, a.h}, "刷新", [this] { room(Room::RequestList); });
    Rect const createButton{createX, a.y, createW, a.h};
    auto const canCreate = allowed && !joinAwaitingReply;
    button(createButton, [this] {
        if (!playLobbyAllowed(*session.snapshot()) || buildRequested || buildCancelling || joinAwaitingReply) return;
        blur();
        password.clear();
        createSearch.clear();
        createMapOffset = 0;
        dialog = Dialog::Create;
    }, canCreate, [&] { playPrimary(r, createButton, "创建房间", canCreate); }, Cue::Confirm);
}

void ClientUiHost::Impl::roomLobby(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    if (joinAwaitingReply && s.roomFeedbackSeq > joinFeedbackSeq) {
        auto const errorCode = str(s.roomFeedback, "code");
        if (!boolean(s.roomFeedback, "ok") &&
            (errorCode == "password_required" || errorCode == "password_incorrect")) {
            auto const code = str(s.roomFeedback, "roomCode", pendingJoinCode);
            auto const id = str(s.roomFeedback, "roomId", selectedRoom);
            if ((!code.empty() && code == pendingJoinCode) || (!id.empty() && id == selectedRoom))
                askJoinPassword(id, code, joinSpectate, str(s.roomFeedback, "message"));
        }
        joinAwaitingReply = false;
    }
    auto const& available = list(s.rooms, "rooms");
    auto const q = lower(search);
    std::vector<Json const*> visibleRooms;
    std::size_t openCount = 0;
    auto const passesFilters = [&](Json const& entry) {
        if (boolean(entry, "isPrivate")) return false;
        auto const state = str(entry, "state"), rawMode = str(entry, "mode", "tdm");
        auto const currentMode = rawMode == "td" ? std::string_view{"tdm"} : std::string_view{rawMode};
        bool const locked = boolean(entry, "hasPassword");
        bool const full = integer(entry, "playerCount") >= integer(entry, "maxPlayers", 16);
        if (roomModeFilter && modes[static_cast<std::size_t>(roomModeFilter - 1)] != currentMode) return false;
        if ((roomStageFilter == 1 && !playWaiting(state)) || (roomStageFilter == 2 && state != "in_game") ||
            (roomStageFilter == 3 && state != "countdown") || (roomStageFilter == 4 && state != "ending")) return false;
        if ((roomAccessFilter == 1 && locked) || (roomAccessFilter == 2 && !locked) ||
            (roomSpectateFilter && !playWatchable(entry)) || (roomSeatsFilter == 1 && full) ||
            (roomSeatsFilter == 2 && !full)) return false;
        return matches(q, str(entry, "templateName"), str(entry, "templateId")) ||
               matches(q, str(entry, "roomName"), "#" + str(entry, "roomCode"));
    };
    auto const canQuickJoin = [](Json const& entry) {
        return !str(entry, "roomId").empty() && playWaiting(str(entry, "state")) && playJoinable(entry) &&
               !boolean(entry, "hasPassword");
    };
    Json const* quick = nullptr;
    for (auto const& entry : available) {
        if (!boolean(entry, "isPrivate")) ++openCount;
        if (!passesFilters(entry)) continue;
        visibleRooms.push_back(&entry);
        if (canQuickJoin(entry) && (!quick || integer(entry, "playerCount") > integer(*quick, "playerCount")))
            quick = &entry;
    }
    constexpr float controlH = 20.f, gap = 4.f;
    auto const actionW = std::min(68.f, a.w * .24f), quickX = a.x + a.w - actionW;
    auto const codeX = quickX - actionW - gap;
    textBox(r, {a.x, a.y, codeX - a.x - gap, controlH}, Input::Search, "搜索地图、房间或房间码");
    bool const canInteract = playLobbyAllowed(s) && !joinAwaitingReply && !buildRequested && !buildCancelling;
    button(r, {codeX, a.y, actionW, controlH}, "房间码加入", [this] {
        if (!playLobbyAllowed(*session.snapshot()) || joinAwaitingReply || buildRequested || buildCancelling) return;
        focusRoomCode = true;
        dialog = Dialog::JoinCode;
    }, canInteract);
    button(r, {quickX, a.y, actionW, controlH}, "快速加入",
           [this, id = quick ? str(*quick, "roomId") : std::string{}, canQuickJoin] {
        auto const latest = session.snapshot();
        auto const* entry = playFindPublicRoom(latest->rooms, id, {});
        if (!playLobbyAllowed(*latest) || joinAwaitingReply || buildRequested || buildCancelling) return;
        if (entry && canQuickJoin(*entry)) sendJoin(id, {}, {});
        else notify("房间状态已更新 · 请重新选择");
    }, quick && canInteract, Cyan);

    constexpr std::array modeChoices{"全部模式", "团队死斗", "据点争夺", "爆破模式", "个人死斗"};
    constexpr std::array stageLabels{"任意阶段", "备战等待", "对局进行中", "开局倒计时", "正在结算"};
    constexpr std::array accessLabels{"任意密码", "免密码", "密码房"};
    constexpr std::array seatLabels{"任意人数", "有空位", "已满员"};
    auto const filterY = a.y + controlH + gap;
    bool const wide = a.w >= 448.f;
    auto const cell = [&](int col, int columns, float y) {
        auto const w = (a.w - static_cast<float>(columns - 1) * gap) / static_cast<float>(columns);
        return Rect{a.x + static_cast<float>(col) * (w + gap), y, w, controlH};
    };
    auto const filterRect = [&](int i) {
        auto const secondY = filterY + controlH + gap;
        return wide ? cell(i - 1, 5, secondY) : cell(i % 3, 3, i < 3 ? filterY : secondY);
    };
    auto const select = [&](int i, std::string_view id, auto const& labels, int& value) {
        std::vector<DropdownOption> choices;
        for (std::size_t n = 0; n < labels.size(); ++n) choices.push_back({labels[n], n == static_cast<std::size_t>(value)});
        drawDropdown(r, filterRect(i), id, labels[static_cast<std::size_t>(value)], std::move(choices),
                     [&value](std::size_t n) { value = static_cast<int>(n); });
    };
    if (wide) {
        for (int i = 0; i < static_cast<int>(modeChoices.size()); ++i)
            tabButton(r, cell(i, 5, filterY), modeChoices[static_cast<std::size_t>(i)], roomModeFilter == i,
                      [this, i] { roomModeFilter = i; });
    } else {
        select(0, "lobby.mode", modeChoices, roomModeFilter);
    }
    select(1, "lobby.stage", stageLabels, roomStageFilter);
    select(2, "lobby.password", accessLabels, roomAccessFilter);
    select(3, "lobby.seats", seatLabels, roomSeatsFilter);
    tabButton(r, filterRect(4), "仅可观战", roomSpectateFilter, [this] {
        roomSpectateFilter = !roomSpectateFilter;
        listOffset = 0;
    });
    button(r, filterRect(5), "重置筛选", [this] {
        search.clear();
        resetRoomFilters();
    }, roomModeFilter || roomStageFilter || roomAccessFilter || roomSeatsFilter || roomSpectateFilter || !q.empty(), Muted);

    auto const headingY = filterY + 2.f * (controlH + gap) + 1.f;
    r.text({a.x, headingY, a.w * .5f, 16.f}, "公开房间", White, 1.06f);
    r.text({a.x + a.w * .5f, headingY, a.w * .5f, 16.f},
           std::format("显示 {} 间，共 {} 间", visibleRooms.size(), openCount), Muted, .92f, Align::Right);
    auto const listY = headingY + 19.f;
    Rect const area{a.x, listY, a.w, a.y + a.h - listY};
    if (visibleRooms.empty())
        playEmpty(r, area, s.rooms.is_null() ? "正在同步房间" : openCount ? "无匹配战局" : "暂无公开战局",
                  openCount ? "可重置筛选，或使用房间码直接加入" : "可使用房间码加入，或选择地图创建房间");

    constexpr float roomGap = 7.f, minWidth = 164.f;
    auto const cells = static_cast<int>(visibleRooms.size());
    auto const columns = std::clamp(static_cast<int>((a.w + roomGap - 14.f) / (minWidth + roomGap)), 1, std::max(1, cells));
    if (roomListColumns != columns) {
        listOffset = listOffset * roomListColumns / columns;
        roomListColumns = columns;
    }
    auto const widthIdeal = std::min(260.f, (a.w - static_cast<float>(columns - 1) * roomGap) / static_cast<float>(columns));
    auto const step = std::max(70.f, std::min(area.h, std::clamp(widthIdeal * .63f, 94.f, 155.f) + roomGap - 3.f));
    rows(r, area, (cells + columns - 1) / columns, step, [&](int row, Rect line) {
        auto const cellWidth = std::min(260.f, (line.w - static_cast<float>(columns - 1) * roomGap) / static_cast<float>(columns));
        for (int col = 0; col < columns && row * columns + col < cells; ++col) {
            auto const& v = *visibleRooms[static_cast<std::size_t>(row * columns + col)];
            auto const id = str(v, "roomId"), code = str(v, "roomCode");
            auto const [stage, tint] = playStage(str(v, "state"));
            auto const mode = modeLabel(str(v, "mode", "tdm"));
            auto const map = playMapName(v), roomName = playRoomName(v);
            bool const locked = boolean(v, "hasPassword"), enabled = canInteract && !id.empty();
            Rect const b{line.x + static_cast<float>(col) * (cellWidth + roomGap), line.y, cellWidth, line.h};
            button(b, [this, id, code] {
                auto const latest = session.snapshot();
                if (!playLobbyAllowed(*latest) || joinAwaitingReply || buildRequested || buildCancelling ||
                    !playFindPublicRoom(latest->rooms, id, code)) return;
                blur();
                selectedRoom = id;
                pendingJoinCode = code;
                dialog = Dialog::RoomDetails;
            }, enabled, [&] {
                float const hover = enabled && dialog == Dialog::None ? r.hover(b) : 0.f;
                auto const presentation = mapPresentation(MapScope::Room, code, playMapRevision(v));
                r.fill(b, Line);
                if (hover > 0) r.fill(b, {Cyan.r, Cyan.g, Cyan.b, hover});
                auto const image = b.inset(1.f + hover);
                r.fill(image, Panel);
                drawMapCover(r, image, presentation, CoverFit::Card);
                auto const pad = 5.f;
                playCoverPill(r, {b.x + pad, b.y + pad, std::min(57.f, b.w * .46f), 15.f}, mode);
                r.fill({b.x + pad, b.y + pad, 1.f, 15.f}, Cyan);
                auto const codeW = std::min(76.f, b.w * .46f);
                auto const shownCode = code.empty() ? std::string{"------"} : code;
                playCoverPill(r, {b.x + b.w - pad - codeW, b.y + pad, codeW, 15.f},
                              b.w >= 163.f ? "房间码 " + shownCode : "#" + shownCode);
                if (hover) playCoverPill(r, {b.x + b.w - pad - 55.f, b.y + pad + 18.f, 55.f, 15.f}, "查看详情", Cyan);
                auto const bottom = b.y + b.h - pad - 13.f;
                auto const titleH = b.h > 85.f ? 22.f : 17.f;
                r.text({b.x + pad + 1.f, bottom - titleH, b.w - 2.f * pad - 2.f, titleH},
                       map, White, titleH > 17.f ? 1.31f : 1.06f);
                r.fill({b.x + pad + 1.f, bottom + 5.f, 2.5f, 2.5f}, tint);
                auto const stateW = b.w * .41f;
                r.text({b.x + pad + 6.f, bottom, stateW - pad - 6.f, 13.f}, stage, tint, .86f);
                int const cap = integer(v, "maxPlayers", 16);
                auto const lockLabel = locked ? std::string("密码房") : str(v,"mode") == "ffa" ?
                    std::string("混战") : std::format("{}v{}",cap/2,cap/2);
                auto const humans = integer(v, "playerCount"), bots = integer(v, "botCount");
                auto const roster = std::format("{}  玩家 {}/{}", lockLabel, humans, cap);
                auto const rosterWidth = b.w - stateW - pad - 1.f;
                auto const iconW = !locked || b.w < 183.f ? 0.f : 10.f;
                if (iconW > 0.f)
                    r.icon({b.x + stateW, bottom + 1.f, iconW, 10.f}, "ui_lock.png", White, "", true);
                r.text({b.x + stateW + iconW, bottom, rosterWidth - iconW, 13.f}, roster, White, .86f, Align::Right);
                if (hover) r.offerTooltip(b, std::format("{} · 玩家 {}/{} · {} {} · 观战 {}", roomName, humans, cap,
                    boolean(v,"plannedBots") ? "预计 Bot" : "Bot", bots, integer(v,"spectatorCount")));
            });
        }
    });
}

void ClientUiHost::Impl::drawJoinCode(UiRenderer& r, ClientSnapshot const& s) {
    auto const w = std::min(266.f, r.width - 20.f);
    constexpr float h = 104.f, pad = 10.f, gap = 4.f;
    auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
    r.drawPanel({x, y, w, h}, Cyan);
    playHeading(r, {x + pad, y + 6.f, w - 2.f * pad, 18.f}, "房间码加入");
    textBox(r, {x + pad, y + 30.f, w - 2.f * pad, 20.f}, Input::RoomCode, "输入 6 位数字房间码");
    r.text({x + pad, y + 53.f, w - 2.f * pad, 15.f}, "密码房须通过密码校验", Muted, .91f);
    auto const buttonW = (w - 2.f * pad - gap) * .5f, foot = y + h - 30.f;
    button(r, {x + pad, foot, buttonW, 20.f}, "取消", [this] { dismissDialog(); });
    auto const valid = [](std::string_view code) {
        return code.size() == 6 && std::ranges::all_of(code, [](char c) { return c >= '0' && c <= '9'; });
    };
    button(r, {x + pad + buttonW + gap, foot, buttonW, 20.f}, "加入房间", [this, valid] {
        auto const latest = session.snapshot();
        if (!valid(roomCode) || !playLobbyAllowed(*latest) || joinAwaitingReply) return;
        auto const* known = playFindPublicRoom(latest->rooms, {}, roomCode);
        if (known && boolean(*known, "hasPassword")) askJoinPassword({}, roomCode);
        else sendJoin({}, roomCode, {});
    }, valid(roomCode) && playLobbyAllowed(s) && !joinAwaitingReply, Amber);
}

void ClientUiHost::Impl::drawRoomDetails(UiRenderer& r, ClientSnapshot const& s) {
    auto const* entry = playFindPublicRoom(s.rooms, selectedRoom, pendingJoinCode);
    bool const wide = r.width >= 462.f;
    auto const w = std::min(r.width - 20.f, wide ? 570.f : 420.f);
    auto const h = std::min(r.height - 20.f, entry ? (wide ? 250.f : 318.f) : 98.f);
    constexpr float pad = 10.f, gap = 6.f;
    auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f, right = x + w - pad;
    auto const foot = y + h - 30.f, top = y + 32.f;
    r.drawPanel({x, y, w, h}, Cyan);
    r.fill({x + 1.f, y + 1.f, w - 2.f, 25.f}, Card);
    playHeading(r, {x + pad, y + 4.f, w - 2.f * pad - 25.f, 19.f}, "房间详情");
    button(r, {right - 21.f, y + 4.f, 21.f, 19.f}, "×", [this] { dismissDialog(); });
    if (!entry) {
        r.text({x + pad, top, w - 2.f * pad, 20.f}, "房间已关闭或不再公开", Muted, 1.f, Align::Center);
        button(r, {right - 75.f, foot, 75.f, 20.f}, "返回大厅", [this] { dismissDialog(); });
        return;
    }
    auto const& v = *entry;
    auto const id = str(v, "roomId"), code = str(v, "roomCode"), map = playMapName(v);
    auto const locked = boolean(v, "hasPassword");
    auto const [stage, tint] = playStage(str(v, "state"));
    auto const maxPlayers = integer(v, "maxPlayers", 16), players = integer(v, "playerCount");
    auto const detailW = wide ? (w - 2.f * pad - gap) * .36f : w - 2.f * pad;
    auto const imageH = wide ? std::min(151.f, foot - top - 8.f) : std::clamp(foot - top - 134.f, 58.f, 116.f);
    auto const detailY = wide ? top : top + imageH + gap;
    auto const imageX = wide ? x + pad + detailW + gap : x + pad;
    Rect const image{imageX, top, right - imageX, imageH};
    auto const revision = playMapRevision(v);
    auto const presentation = mapPresentation(MapScope::Room, code, revision);
    r.fill(image, Line);
    r.fill(image.inset(1.f), Back);
    auto const coverReady = drawMapCover(r, image.inset(1.f), presentation, CoverFit::Card);
    r.text({image.x + 8.f, image.y + image.h - 36.f, image.w - 16.f, 21.f}, map, White, 1.28f);
    auto const mapId = str(v, "templateId");
    auto const& templates = list(s.rooms, "templates");
    auto const info = std::ranges::find_if(templates, [&](Json const& t) { return str(t, "templateId") == mapId; });
    // Do not mix current template dimensions with a room pinned to an older map presentation.
    auto const sameMap = info != templates.end() && playMapRevision(*info) == playMapRevision(v);
    r.text({image.x + 8.f, image.y + image.h - 15.f, image.w - 16.f, 13.f},
           playMapFacts(sameMap ? *info : v, maxPlayers), White, .88f);
    if (coverReady) {
        button(image, [this, presentation, map, code, revision] {
            openMapCover(presentation, map, false, MapScope::Room, code, revision);
        }, true, [&] {
            playCoverPill(r, {right - 61.f, image.y + 5.f, 56.f, 15.f}, "放大查看",
                          image.contains(r.mouse) ? Cyan : White);
        });
    }

    r.text({x + pad, detailY, detailW - 60.f, 20.f}, playRoomName(v), White, 1.12f);
    playCoverPill(r, {x + pad + detailW - 60.f, detailY + 2.f, 60.f, 16.f}, stage, tint);
    auto const fact = [&](int row, std::string_view label, std::string_view value) {
        auto const yFact = detailY + 22.f + static_cast<float>(row) * 16.f;
        r.text({x + pad, yFact, detailW * .43f, 15.f}, label, Muted, .92f);
        r.text({x + pad + detailW * .43f, yFact, detailW * .57f, 15.f}, value, White, .92f, Align::Right);
        r.fill({x + pad, yFact + 15.f, detailW, 1.f}, Line);
    };
    fact(0, "房间码", code.empty() ? "未同步" : code);
    fact(1, "模式", modeLabel(str(v, "mode", "tdm")));
    auto const bots = integer(v, "botCount");
    fact(2, "玩家", std::format("{}/{} · {}", players, maxPlayers, locked ? "需密码" : "免密码"));
    fact(3, boolean(v,"plannedBots") ? "预计 Bot" : "Bot",
         std::format("{} · 观战 {}", bots, integer(v,"spectatorCount")));
    auto const descriptionY = wide ? std::max(detailY + 90.f, top + imageH + 4.f) : detailY + 89.f;
    playMapDescription(r, {x + pad, descriptionY, w - 2.f * pad, foot - descriptionY - 5.f}, presentation);
    r.fill({x + 1.f, foot - 4.f, w - 2.f, 1.f}, Line);

    bool const canAct = playLobbyAllowed(s) && !joinAwaitingReply && !id.empty();
    auto const act = [this, id, code](bool watch) {
        auto const latest = session.snapshot();
        auto const* current = playFindPublicRoom(latest->rooms, id, code);
        if (!playLobbyAllowed(*latest) || joinAwaitingReply || !current ||
            !(watch ? playWatchable(*current) : playJoinable(*current))) {
            notify("房间状态已更新 · 请重新选择");
            return;
        }
        if (boolean(*current, "hasPassword")) askJoinPassword(id, {}, watch);
        else sendJoin(id, {}, {}, watch);
    };
    constexpr float joinW = 76.f, watchW = 54.f, returnW = 69.f;
    auto bx = right - joinW;
    bool const joinable = playJoinable(v);
    Rect const joinButton{bx, foot, joinW, 20.f};
    auto const joinLabel = joinable ? "加入房间" : players >= maxPlayers ? "已满员" : "暂不可加入";
    button(joinButton, [act] { act(false); }, canAct && joinable,
           [&] { playPrimary(r, joinButton, joinLabel, canAct && joinable); }, Cue::Confirm);
    if (playWatchable(v)) {
        bx -= watchW + gap;
        button(r, {bx, foot, watchW, 20.f}, "观战", [act] { act(true); }, canAct, Cyan);
    }
    button(r, {bx - gap - returnW, foot, returnW, 20.f}, "返回大厅", [this] { dismissDialog(); });
}
