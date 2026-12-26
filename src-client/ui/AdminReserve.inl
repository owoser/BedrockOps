// Included by Admin.inl. Reserve multipliers are server-owned configuration.
namespace {
constexpr int adminDefaultPrimaryReserve = 6;
constexpr int adminDefaultSecondaryReserve = 3;
constexpr int adminMinReserve = 1;
constexpr int adminMaxReserve = 32;

Json const& adminReserveConfig(ClientSnapshot const& s) {
    return field(field(s.admin, "config"), "tacz");
}

std::pair<int, int> adminReserveValues(Json const& config) {
    return {integer(config, "primaryReserveMagazines", adminDefaultPrimaryReserve),
            integer(config, "secondaryReserveMagazines", adminDefaultSecondaryReserve)};
}

bool adminReserveValid(int primary, int secondary, int throwables, int heavy) {
    return primary >= adminMinReserve && primary <= adminMaxReserve &&
           secondary >= adminMinReserve && secondary <= adminMaxReserve &&
           throwables >= 0 && throwables <= 8 && heavy >= 0 && heavy <= 8;
}
} // namespace

void ClientUiHost::Impl::openReserve() {
    auto const s = session.snapshot();
    auto const& config = adminReserveConfig(*s);
    auto const revision = integer<std::uint64_t>(config, "reserveRevision");
    auto const [primary, secondary] = adminReserveValues(config);
    auto const throwables = integer(config, "throwableCount", 2);
    auto const heavy = integer(config, "heavyReserveMagazines", 1);
    if (!revision || !adminReserveValid(primary, secondary, throwables, heavy) || screen != Screen::AdminPanel ||
        adminTab != AdminTab::Rooms || !s->accepted || !boolean(s->admin, "isOp") ||
        boolean(field(s->admin, "setup"), "active") || !adminRequestId.empty() ||
        !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) || isRespawnLocked(*s)) {
        notify("请刷新管理员配置后重试");
        return;
    }
    blur();
    reserveDraftPrimary = primary;
    reserveDraftSecondary = secondary;
    reserveDraftThrowables = throwables;
    reserveDraftHeavy = heavy;
    reserveAllowThrowables = boolean(config, "allowThrowables", true);
    reserveAllowHeavy = boolean(config, "allowHeavyWeapons", true);
    reserveThrowableRespawn = boolean(config, "throwableRefillOnRespawn", true);
    reserveHeavyRespawn = boolean(config, "heavyRefillOnRespawn", true);
    reserveThrowableKill = boolean(config, "throwableKillRefill", false);
    reserveHeavyKill = boolean(config, "heavyKillRefill", false);
    reserveRevision = revision;
    reserveEpoch = s->connectionEpoch;
    editingReserve = true;
    listOffset = 0;
}

void ClientUiHost::Impl::saveReserve() {
    auto const s = session.snapshot();
    auto const& config = adminReserveConfig(*s);
    auto const revision = integer<std::uint64_t>(config, "reserveRevision");
    if (!editingReserve || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !s->accepted ||
        s->connectionEpoch != reserveEpoch || !boolean(s->admin, "isOp") || !adminRequestId.empty() ||
        boolean(field(s->admin, "setup"), "active") || !str(s->waiting, "roomId").empty() ||
        isInActiveMatch(*s) || isRespawnLocked(*s) || !reserveRevision || revision != reserveRevision ||
        !adminReserveValid(reserveDraftPrimary, reserveDraftSecondary, reserveDraftThrowables, reserveDraftHeavy)) {
        notify("配置或权限已变化，请重新读取");
        return;
    }
    auto requestId = nonce();
    if (!session.sendRoomAction(Room::AdminCommand,
            {{"op", "set_tacz_config"},
             {"primaryReserveMagazines", static_cast<std::uint64_t>(reserveDraftPrimary)},
             {"secondaryReserveMagazines", static_cast<std::uint64_t>(reserveDraftSecondary)},
             {"allowThrowables", reserveAllowThrowables}, {"allowHeavyWeapons", reserveAllowHeavy},
             {"throwableCount", static_cast<std::uint64_t>(reserveDraftThrowables)},
             {"heavyReserveMagazines", static_cast<std::uint64_t>(reserveDraftHeavy)},
             {"throwableRefillOnRespawn", reserveThrowableRespawn}, {"heavyRefillOnRespawn", reserveHeavyRespawn},
             {"throwableKillRefill", reserveThrowableKill}, {"heavyKillRefill", reserveHeavyKill},
             {"revision", reserveRevision},
             {"requestId", requestId}})) {
        notify("管理员请求未发出 · 会话未就绪");
        return;
    }
    blur();
    reserveRequest = adminRequestId = std::move(requestId);
    adminRequestDeadline = ClientClock::now() + 8s;
}

void ClientUiHost::Impl::drawReserve(UiRenderer& r, Rect a, ClientSnapshot const& s, bool allowed) {
    auto const& config = adminReserveConfig(s);
    auto const currentRevision = integer<std::uint64_t>(config, "reserveRevision");
    bool const stale = !reserveRevision || reserveRevision != currentRevision;
    bool const editable = allowed && !stale;
    bool const valid = adminReserveValid(reserveDraftPrimary, reserveDraftSecondary,
                                         reserveDraftThrowables, reserveDraftHeavy);
    auto const third = (a.w + 3.f) / 3.f;
    button(r, {a.x, a.y, third - 3.f, 18.f}, "返回", [this] {
        blur();
        editingReserve = false;
        listOffset = 0;
    });
    button(r, {a.x + third, a.y, third - 3.f, 18.f}, stale ? "重新读取" : "撤销修改",
           [this] { openReserve(); }, allowed, Amber);
    button(r, {a.x + third * 2, a.y, third - 3.f, 18.f}, allowed ? "保存并应用" : "等待确认…",
           [this] { saveReserve(); }, editable && valid, Green);
    a.y += 21.f;
    a.h -= 21.f;
    auto const warning = !allowed                    ? "正在等待服务器确认…"
                         : stale                     ? "配置已变化 · 请重新读取"
                         : !valid                    ? "枪械倍率须为 1–32，投掷物与重型补给为 0–8"
                                                     : "全服生效 · 含双投掷位各自补给数量与击杀/重生补充";
    if (a.h >= 40.f) {
        r.text({a.x, a.y, a.w, 14.f}, warning, stale || !allowed || !valid ? Amber : Muted, .84f);
        a.y += 16.f;
        a.h -= 16.f;
    }
    rows(r, a, 10, 24.f, [&](int i, Rect row) {
        if (i < 4) {
            if (i >= 2) {
                bool const throwable = i == 2;
                auto const label = throwable ? "允许投掷物" : "允许重型武器";
                bool const value = throwable ? reserveAllowThrowables : reserveAllowHeavy;
                r.text({row.x, row.y, row.w - 72.f, row.h}, label, White, .9f);
                button(r, {row.x + row.w - 68.f, row.y, 68.f, row.h}, value ? "开启" : "关闭",
                       [this, throwable] {
                           if (throwable) reserveAllowThrowables = !reserveAllowThrowables;
                           else reserveAllowHeavy = !reserveAllowHeavy;
                       }, editable, value ? Green : Muted);
                return;
            }
            bool const primary = i == 0;
            int const value = primary ? reserveDraftPrimary : reserveDraftSecondary;
            auto const set = [this, primary](int next) {
                if (primary) reserveDraftPrimary = next;
                else reserveDraftSecondary = next;
            };
            auto const valueX = row.x + row.w - 76.f;
            r.text({row.x, row.y, std::max(0.f, valueX - row.x - 4.f), row.h},
                   primary ? "主武器备弹倍率" : "副武器备弹倍率", White, .92f);
            button(r, {row.x + row.w - 102.f, row.y, 22.f, row.h}, "−",
                   [set, value] { set(value - 1); }, editable && value > adminMinReserve);
            r.text({valueX, row.y, 48.f, row.h}, std::format("×{}", value), Cyan, .95f, Align::Center);
            button(r, {row.x + row.w - 22.f, row.y, 22.f, row.h}, "+",
                   [set, value] { set(value + 1); }, editable && value < adminMaxReserve);
        } else if (i == 4 || i == 5) {
            bool const throwable = i == 4;
            int const value = throwable ? reserveDraftThrowables : reserveDraftHeavy;
            auto const label = throwable ? "每投掷位补给数（0–8）" : "重型储备弹匣（0–8）";
            r.text({row.x, row.y, row.w - 74.f, row.h}, label, White, .86f);
            button(r, {row.x + row.w - 72.f, row.y, 22.f, row.h}, "−", [this, throwable, value] {
                auto& target = throwable ? reserveDraftThrowables : reserveDraftHeavy;
                target = std::max(0, value - 1);
            }, editable && value > 0);
            r.text({row.x + row.w - 49.f, row.y, 27.f, row.h}, std::to_string(value), Cyan, .9f, Align::Center);
            button(r, {row.x + row.w - 22.f, row.y, 22.f, row.h}, "+", [this, throwable, value] {
                auto& target = throwable ? reserveDraftThrowables : reserveDraftHeavy;
                target = std::min(8, value + 1);
            }, editable && value < 8);
        } else if (i >= 6) {
            bool* value = i == 6 ? &reserveThrowableRespawn : i == 7 ? &reserveHeavyRespawn
                            : i == 8 ? &reserveThrowableKill : &reserveHeavyKill;
            std::string_view label = i == 6 ? "投掷物重生补满" : i == 7 ? "重型武器重生补充"
                                     : i == 8 ? "投掷物击杀补充" : "重型武器击杀补充";
            r.text({row.x, row.y, row.w - 72.f, row.h}, label, White, .86f);
            button(r, {row.x + row.w - 68.f, row.y, 68.f, row.h}, *value ? "开启" : "关闭",
                   [value] { *value = !*value; }, editable, *value ? Green : Muted);
        }
    });
}
