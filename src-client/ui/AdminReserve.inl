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

bool adminReserveValid(int primary, int secondary) {
    return primary >= adminMinReserve && primary <= adminMaxReserve &&
           secondary >= adminMinReserve && secondary <= adminMaxReserve;
}
} // namespace

void ClientUiHost::Impl::openReserve() {
    auto const s = session.snapshot();
    auto const& config = adminReserveConfig(*s);
    auto const revision = integer<std::uint64_t>(config, "reserveRevision");
    auto const [primary, secondary] = adminReserveValues(config);
    if (!revision || !adminReserveValid(primary, secondary) || screen != Screen::AdminPanel ||
        adminTab != AdminTab::Rooms || !s->accepted || !boolean(s->admin, "isOp") ||
        boolean(field(s->admin, "setup"), "active") || !adminRequestId.empty() ||
        !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) || isRespawnLocked(*s)) {
        notify("请刷新管理员配置后重试");
        return;
    }
    blur();
    reserveDraftPrimary = primary;
    reserveDraftSecondary = secondary;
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
        !adminReserveValid(reserveDraftPrimary, reserveDraftSecondary)) {
        notify("配置或权限已变化，请重新读取");
        return;
    }
    auto requestId = nonce();
    if (!session.sendRoomAction(Room::AdminCommand,
            {{"op", "set_reserve"},
             {"primary", static_cast<std::uint64_t>(reserveDraftPrimary)},
             {"secondary", static_cast<std::uint64_t>(reserveDraftSecondary)},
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
    bool const valid = adminReserveValid(reserveDraftPrimary, reserveDraftSecondary);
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
                         : !valid                    ? "倍率须为 1–32 的整数"
                                                     : "全服生效 · 下次配发装备时计入初始备弹";
    if (a.h >= 40.f) {
        r.text({a.x, a.y, a.w, 14.f}, warning, stale || !allowed || !valid ? Amber : Muted, .84f);
        a.y += 16.f;
        a.h -= 16.f;
    }
    rows(r, a, 3, 24.f, [&](int i, Rect row) {
        if (i < 2) {
            bool const primary = i == 0;
            int const value = primary ? reserveDraftPrimary : reserveDraftSecondary;
            auto const set = [this, primary, value](int next) {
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
        } else {
            r.text(row, "初始备弹 = 弹匣容量 × 对应槽位倍率", valid ? Muted : Amber, .84f);
        }
    });
}
