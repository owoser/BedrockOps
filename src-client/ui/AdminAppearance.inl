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
    pickingGuardColor = false;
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
        notify("请检查轮廓色和两队颜色，队色须不同");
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

static Color guardTint(std::uint32_t rgb) {
    return {float(rgb >> 16) / 255.f, float((rgb >> 8) & 255) / 255.f, float(rgb & 255) / 255.f};
}

void ClientUiHost::Impl::drawGuardPalette(UiRenderer& r, Rect a, bool editable) {
    auto& value = appearanceDraft.nameTags.spawnProtectionColor;
    auto const current = teamColorRgb(value);
    auto const line = std::min(19.f, a.h * .22f);
    Rect fieldBox{a.x + a.w * .26f, a.y, a.w * .42f, line};
    r.fill({a.x, a.y, a.w * .26f - 3, line}, current ? guardTint(*current) : Card);
    if (editable) textBox(r, fieldBox, Input::GuardColor, "#RRGGBB");
    else {
        if (focused == Input::GuardColor) blur();
        r.drawTextInput(fieldBox, value, "#RRGGBB", false, false);
    }
    button(r, {a.x + a.w * .68f + 3, a.y, a.w * .32f - 3, line}, "默认冰蓝", [this] {
        appearanceDraft.nameTags.spawnProtectionColor = NameTagConfig{}.spawnProtectionColor;
    }, editable);
    auto swatch = [&](Rect box, std::uint32_t rgb) {
        auto const selected = current == rgb;
        auto const hot = editable && box.contains(r.mouse);
        if (selected || hot) {
            r.fill(box, selected ? White : Cyan);
            r.fill(box.inset(1), Back);
        }
        r.fill(box.inset(selected || hot ? 2.f : .5f), guardTint(rgb));
        if (editable) targets.push_back({box, [this, rgb] {
            appearanceDraft.nameTags.spawnProtectionColor = std::format("#{:06X}", rgb);
        }});
    };
    constexpr std::uint32_t presets[] = {0x67FFFF, 0x459AFF, 0x9966FF, 0xFF67CC, 0xFF4050,
                                         0xFF952E, 0xFFE444, 0x89FF45, 0x22EFAD, 0xFFFFFF};
    auto const step = a.w / std::size(presets);
    a.y += line + 3;
    for (int i = 0; i < int(std::size(presets)); ++i)
        swatch({a.x + i * step, a.y, step, line}, presets[i]);

    // Hue across columns, pastel to saturated to dark down each column.
    a.y += line + 5;
    a.h -= line * 2 + 8;
    if (a.h < 6.f) return;
    int const cols = std::clamp(int(a.w / 13), 7, 25);
    int const rows = std::clamp(int(a.h / 12), 1, 11);
    float const w = a.w / cols, h = a.h / rows;
    for (int x = 0; x < cols; ++x) {
        float const hue = 6.f * x / (cols - 1);
        for (int y = 0; y < rows; ++y) {
            float const t = rows == 1 ? .5f : float(y) / (rows - 1);
            auto channel = [&](float offset) {
                float const pure = std::clamp(std::abs(std::fmod(hue + offset, 6.f) - 3.f) - 1.f, 0.f, 1.f);
                float const shade = x == cols - 1 ? 1.f - t :
                    t < .5f ? std::lerp(.85f + .15f * pure, pure, t * 2.f) : pure * (1.8f - 1.6f * t);
                return static_cast<std::uint32_t>(std::lround(shade * 255.f));
            };
            swatch({a.x + x * w, a.y + y * h, w, h}, (channel(0) << 16) | (channel(4) << 8) | channel(2));
        }
    }
}

void ClientUiHost::Impl::drawAppearance(UiRenderer& r, Rect a, ClientSnapshot const& s, bool allowed) {
    auto const stale = !appearanceRevision || appearanceRevision != integer<std::uint64_t>(s.admin, "appearanceRevision");
    auto const editable = allowed && !stale;
    auto const red = teamColorRgb(teamRed), blue = teamColorRgb(teamBlue);
    auto const guard = teamColorRgb(appearanceDraft.nameTags.spawnProtectionColor);
    auto const valid = red && blue && red != blue && guard;
    auto const third = (a.w + 3.f) / 3.f;
    button(r, {a.x, a.y, third - 3.f, 18.f}, pickingGuardColor ? "返回外观" : "返回", [this] {
        blur();
        if (pickingGuardColor) {
            pickingGuardColor = false;
            return;
        }
        editingAppearance = false;
        listOffset = 0;
    });
    button(r, {a.x + third, a.y, third - 3.f, 18.f}, stale ? "重新读取" : "撤销修改", [this] { openAppearance(); }, allowed, Amber);
    button(r, {a.x + third * 2, a.y, third - 3.f, 18.f}, allowed ? "保存并应用" : "等待确认…",
           [this] { saveAppearance(); }, editable && valid, Green);
    a.y += 21.f;
    a.h -= 21.f;
    auto const warning = !allowed ? "正在等待服务器确认…" : stale ? "配置已变化 · 请重新读取" :
                         !guard ? "轮廓颜色格式须为 #RRGGBB" :
                         !valid ? "两队颜色须不同，格式为 #RRGGBB" :
                         pickingGuardColor ? "人物轮廓 · 点选色块或输入色值，保存后全服生效" :
                         "全服生效 · 敌人名牌不穿墙，个人死斗无队服";
    if (a.h >= 40.f) {
        r.text({a.x, a.y, a.w, 14.f}, warning, stale || !valid ? Amber : Muted, .84f);
        a.y += 16.f;
        a.h -= 16.f;
    }
    if (pickingGuardColor) {
        drawGuardPalette(r, a, editable);
        return;
    }
    auto& tags = appearanceDraft.nameTags;
    auto& team = appearanceDraft.teamAppearance;
    bool colorVisible = false;
    rows(r, a, 10, 23.f, [&](int i, Rect row) {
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
        case 9:
            toggle(left, "出生保护视觉效果", tags.spawnProtectionVisuals);
            button(r, right, "人物轮廓 · 调色盘", [this] { pickingGuardColor = true; }, editable);
            if (guard) r.fill({right.x, right.y + right.h - 2, right.w, 2}, guardTint(*guard));
            break;
        case 8: r.text(row, "皮甲提供原生护甲 · 旧房规禁用队服时不配发", Muted, .84f); break;
        }
    });
    if (!colorVisible && (focused == Input::TeamRed || focused == Input::TeamBlue)) blur();
}
