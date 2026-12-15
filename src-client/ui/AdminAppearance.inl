// Included by Admin.inl. Never treat a local toggle as an applied server setting.
void ClientUiHost::Impl::openAppearance() {
    auto const s = session.snapshot();
    auto const revision = integer<std::uint64_t>(s->admin, "appearanceRevision");
    auto config = AppearanceSettings::read(s->admin);
    if (!config || !revision || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !s->accepted ||
        !boolean(s->admin, "isOp") || boolean(field(s->admin, "setup"), "active") || !adminRequestId.empty() ||
        !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) || isRespawnLocked(*s)) {
        notify("请刷新管理员配置后重试");
        return;
    }
    blur();
    appearanceDraft = std::move(*config);
    teamRed = appearanceDraft.teamAppearance.redColor;
    teamBlue = appearanceDraft.teamAppearance.blueColor;
    appearanceRevision = revision;
    appearanceEpoch = s->connectionEpoch;
    editingAppearance = true;
    listOffset = 0;
}

void ClientUiHost::Impl::saveAppearance() {
    auto const s = session.snapshot();
    if (!editingAppearance || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !s->accepted ||
        s->connectionEpoch != appearanceEpoch || !boolean(s->admin, "isOp") || !adminRequestId.empty() ||
        boolean(field(s->admin, "setup"), "active") || !str(s->waiting, "roomId").empty() ||
        isInActiveMatch(*s) || isRespawnLocked(*s) || !appearanceRevision ||
        integer<std::uint64_t>(s->admin, "appearanceRevision") != appearanceRevision) {
        notify("配置或权限已变化，请重新读取");
        return;
    }
    appearanceDraft.teamAppearance.redColor = teamRed;
    appearanceDraft.teamAppearance.blueColor = teamBlue;
    if (!appearanceDraft.valid()) {
        notify("请为两队填写不同的 #RRGGBB 颜色");
        return;
    }
    auto requestId = nonce();
    if (!session.sendRoomAction(Room::AdminCommand, {{"op", "set_appearance"}, {"requestId", requestId},
            {"appearanceRevision", appearanceRevision}, {"nameTags", appearanceDraft.nameTags},
            {"teamAppearance", appearanceDraft.teamAppearance}})) {
        notify("管理员请求未发出 · 会话未就绪");
        return;
    }
    blur();
    appearanceRequest = adminRequestId = std::move(requestId);
    adminRequestDeadline = ClientClock::now() + 8s;
}

void ClientUiHost::Impl::drawAppearance(UiRenderer& r, Rect a, ClientSnapshot const& s, bool allowed) {
    auto const stale = !appearanceRevision || appearanceRevision != integer<std::uint64_t>(s.admin, "appearanceRevision");
    auto const editable = allowed && !stale;
    auto const red = teamColorRgb(teamRed), blue = teamColorRgb(teamBlue);
    auto const valid = red && blue && red != blue;
    auto const third = (a.w + 3.f) / 3.f;
    button(r, {a.x, a.y, third - 3.f, 18.f}, "返回", [this] {
        blur();
        editingAppearance = false;
        listOffset = 0;
    });
    button(r, {a.x + third, a.y, third - 3.f, 18.f}, stale ? "重新读取" : "撤销修改", [this] { openAppearance(); }, allowed, Amber);
    button(r, {a.x + third * 2, a.y, third - 3.f, 18.f}, allowed ? "保存并应用" : "等待确认…",
           [this] { saveAppearance(); }, editable && valid, Green);
    a.y += 21.f;
    a.h -= 21.f;
    auto const warning = !allowed ? "正在等待服务器确认…" : stale ? "配置已变化 · 请重新读取" :
                         !valid ? "两队颜色须不同，格式为 #RRGGBB" : "全服生效 · 敌人名牌不穿墙，个人死斗无队服";
    if (a.h >= 40.f) {
        r.text({a.x, a.y, a.w, 14.f}, warning, stale || !valid ? Amber : Muted, .84f);
        a.y += 16.f;
        a.h -= 16.f;
    }
    auto& tags = appearanceDraft.nameTags;
    auto& team = appearanceDraft.teamAppearance;
    bool colorVisible = false;
    rows(r, a, 9, 23.f, [&](int i, Rect row) {
        auto const half = (row.w + 4.f) * .5f;
        Rect left{row.x, row.y, half - 4.f, row.h}, right{row.x + half, row.y, half - 4.f, row.h};
        auto toggle = [&](Rect b, std::string_view label, bool& value, bool active = true) {
            button(r, b, std::format("{}：{}", label, value ? "开" : "关"), [flag = &value] { *flag = !*flag; },
                   editable && active, value ? Cyan : Muted);
        };
        switch (i) {
        case 0: {
            auto const seconds = tags.enemyVisibleSeconds;
            auto const width = std::min(36.f, row.w * .18f);
            auto const can = editable && tags.enabled;
            button(r, {row.x, row.y, width, row.h}, "−", [this, seconds] {
                appearanceDraft.nameTags.enemyVisibleSeconds = std::max(.5, seconds - .5);
            }, can && seconds > .5);
            r.text({row.x + width, row.y, row.w - 2 * width, row.h}, std::format("敌人名牌 · {:g} 秒", seconds),
                   tags.enabled ? White : Muted, .95f, Align::Center);
            button(r, {row.x + row.w - width, row.y, width, row.h}, "+", [this, seconds] {
                appearanceDraft.nameTags.enemyVisibleSeconds = std::min(10., seconds + .5);
            }, can && seconds < 10.);
            break;
        }
        case 1: toggle(left, "动态名牌", tags.enabled); toggle(right, "大厅常驻", tags.lobbyAlwaysVisible, tags.enabled); break;
        case 2: toggle(left, "队友常驻", tags.teammateAlwaysVisible, tags.enabled);
                toggle(right, "队友隔墙", tags.teammateThroughWalls, tags.enabled && tags.teammateAlwaysVisible); break;
        case 3: toggle(left, "视野内识别", tags.revealOnSight, tags.enabled);
                toggle(right, "机器人名牌", tags.showBotNameTags, tags.enabled); break;
        case 4: toggle(left, "命中后识别", tags.revealOnDamageDealt, tags.enabled);
                toggle(right, "受击后识别", tags.revealOnDamageReceived, tags.enabled); break;
        case 5:
            toggle(left, "阵营队服", team.enabled);
            button(r, right, team.armorStyle == "helmet" ? "样式：仅头盔" : "样式：全套皮甲", [this] {
                auto& style = appearanceDraft.teamAppearance.armorStyle;
                style = style == "helmet" ? "full_leather" : "helmet";
            }, editable && team.enabled, Amber);
            break;
        case 6: toggle(left, "候场穿戴", team.applyInWaitingRoom, team.enabled);
                toggle(right, "机器人穿戴", team.applyToBots, team.enabled); break;
        case 7: {
            colorVisible = editable && team.enabled;
            auto colorField = [&](Rect b, Input input, std::string const& value, std::string_view label, Color tint) {
                r.text({b.x, b.y, 23.f, b.h}, label, tint, .84f);
                b.x += 24.f; b.w -= 24.f;
                if (colorVisible) textBox(r, b, input, "#RRGGBB");
                else r.drawTextInput(b, value, "#RRGGBB", false, false);
                if (auto rgb = teamColorRgb(value)) {
                    r.fill({b.x, b.y + b.h - 2.f, b.w, 2.f},
                           {float(*rgb >> 16) / 255.f, float((*rgb >> 8) & 255) / 255.f, float(*rgb & 255) / 255.f});
                }
            };
            colorField(left, Input::TeamRed, teamRed, "红队", Red);
            colorField(right, Input::TeamBlue, teamBlue, "蓝队", Blue);
            break;
        }
        case 8: r.text(row, "皮甲提供原生护甲 · 旧房规禁用队服时不配发", Muted, .84f); break;
        }
    });
    if (!colorVisible && (focused == Input::TeamRed || focused == Input::TeamBlue)) blur();
}
