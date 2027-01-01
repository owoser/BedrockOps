// Included by Admin.inl. AFK administration edits a draft; the server validates and persists it.
namespace {
constexpr int afkTimeoutStepSec = 5;
constexpr int afkWarningStepSec = 5;

void clampAfkWarning(AfkSettings& draft) {
    auto const maxWarning = draft.warn ? std::min(AfkSettings::kMaxWarningSec, draft.timeoutSec - 1)
                                       : AfkSettings::kMaxWarningSec;
    draft.warningSec = std::clamp(draft.warningSec, AfkSettings::kMinWarningSec, maxWarning);
}
} // namespace

void ClientUiHost::Impl::resetAfkSettings() {
    editingAfkSettings = false;
    afkSettingsDraft = {};
    afkSettingsRequestId.clear();
    afkSettingsRevision = 0;
    afkSettingsEpoch = 0;
}

void ClientUiHost::Impl::openAfkSettings() {
    auto const s = session.snapshot();
    auto const revision = integer<std::uint64_t>(s->admin, "afkSettingsRevision");
    auto settings = AfkSettings::read(field(s->admin, "afkSettings"));
    if (!settings || !revision || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !s->accepted ||
        !boolean(s->admin, "isOp") || boolean(field(s->admin, "setup"), "active") || !adminRequestId.empty() ||
        !botNavigationRequestId.empty() || !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) ||
        isRespawnLocked(*s)) {
        notify("请刷新管理员配置后重试");
        return;
    }
    blur();
    afkSettingsDraft = std::move(*settings);
    afkSettingsRevision = revision;
    afkSettingsEpoch = s->connectionEpoch;
    editingAfkSettings = true;
    listOffset = 0;
}

void ClientUiHost::Impl::saveAfkSettings() {
    auto const s = session.snapshot();
    if (!editingAfkSettings || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !s->accepted ||
        s->connectionEpoch != afkSettingsEpoch || !boolean(s->admin, "isOp") || !adminRequestId.empty() ||
        !botNavigationRequestId.empty() || boolean(field(s->admin, "setup"), "active") ||
        !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) || isRespawnLocked(*s) || !afkSettingsRevision ||
        integer<std::uint64_t>(s->admin, "afkSettingsRevision") != afkSettingsRevision) {
        notify("配置或权限已变化，请重新读取");
        return;
    }
    if (!afkSettingsDraft.valid()) {
        notify("超时须为 15–600 秒，警告须早于超时");
        return;
    }
    auto requestId = nonce();
    auto request = ui::afkSettingsRequest(afkSettingsDraft, afkSettingsRevision, requestId);
    if (!request || !session.sendRoomAction(Room::AdminCommand, std::move(*request))) {
        notify("管理员请求未发出 · 会话未就绪");
        return;
    }
    blur();
    afkSettingsRequestId = adminRequestId = std::move(requestId);
    adminRequestDeadline = ClientClock::now() + 8s;
    notify("等待服务器确认…");
}

void ClientUiHost::Impl::drawAfkSettings(UiRenderer& r, Rect a, ClientSnapshot const& s, bool allowed) {
    auto const currentRevision = integer<std::uint64_t>(s.admin, "afkSettingsRevision");
    bool const stale = !afkSettingsRevision || afkSettingsRevision != currentRevision;
    bool const editable = allowed && !stale;
    bool const valid = afkSettingsDraft.valid();
    auto const third = (a.w + 3.f) / 3.f;
    button(r, {a.x, a.y, third - 3.f, 18.f}, "返回", [this] {
        blur();
        editingAfkSettings = false;
        listOffset = 0;
    });
    button(r, {a.x + third, a.y, third - 3.f, 18.f}, stale ? "重新读取" : "撤销修改",
           [this] { openAfkSettings(); }, allowed, Amber);
    button(r, {a.x + third * 2.f, a.y, third - 3.f, 18.f}, allowed ? "保存并应用" : "等待确认…",
           [this] { saveAfkSettings(); }, editable && valid, Green);
    a.y += 21.f;
    a.h -= 21.f;
    auto const status = !allowed                           ? "正在等待服务器确认…"
                        : stale                            ? "配置已变化 · 请重新读取"
                        : !valid                           ? "超时须为 15–600 秒，警告须早于超时"
                        : !afkSettingsDraft.enabled        ? "挂机检测已关闭 · 不会提醒或自动移出"
                        : !afkSettingsDraft.kick && !afkSettingsDraft.warn ? "全服生效 · 不提醒，也不自动移出"
                        : !afkSettingsDraft.kick           ? "全服生效 · 超时仅提醒，不自动移出对局"
                                                           : "全服生效 · 超时移出对局并返回大厅，不断开服务器";
    if (a.h >= 40.f) {
        r.text({a.x, a.y, a.w, 14.f}, status, stale || !allowed || !valid ? Amber : Muted, .84f);
        a.y += 16.f;
        a.h -= 16.f;
    }
    rows(r, a, 5, 24.f, [&](int i, Rect row) {
        if (i == 0) {
            r.text({row.x, row.y, row.w - 72.f, row.h}, "启用挂机检测", White, .9f);
            button(r, {row.x + row.w - 68.f, row.y, 68.f, row.h},
                   afkSettingsDraft.enabled ? "开启" : "关闭",
                   [this] { afkSettingsDraft.enabled = !afkSettingsDraft.enabled; }, editable,
                   afkSettingsDraft.enabled ? Green : Muted);
        } else if (i == 1) {
            auto const value = afkSettingsDraft.timeoutSec;
            auto const set = [this](int next) {
                afkSettingsDraft.timeoutSec = std::clamp(next, AfkSettings::kMinTimeoutSec, AfkSettings::kMaxTimeoutSec);
                clampAfkWarning(afkSettingsDraft);
            };
            auto const valueX = row.x + row.w - 76.f;
            r.text({row.x, row.y, std::max(0.f, valueX - row.x - 30.f), row.h},
                   "超时时间（15–600 秒）", White, .92f);
            button(r, {row.x + row.w - 102.f, row.y, 22.f, row.h}, "−",
                   [set, value] { set(value - afkTimeoutStepSec); }, editable && value > AfkSettings::kMinTimeoutSec);
            r.text({valueX, row.y, 48.f, row.h}, std::format("{}s", value), Cyan, .95f, Align::Center);
            button(r, {row.x + row.w - 22.f, row.y, 22.f, row.h}, "+",
                   [set, value] { set(value + afkTimeoutStepSec); }, editable && value < AfkSettings::kMaxTimeoutSec);
        } else if (i == 2) {
            r.text({row.x, row.y, row.w - 72.f, row.h}, "超时后移出对局", White, .9f);
            button(r, {row.x + row.w - 68.f, row.y, 68.f, row.h}, afkSettingsDraft.kick ? "开启" : "关闭",
                   [this] { afkSettingsDraft.kick = !afkSettingsDraft.kick; }, editable,
                   afkSettingsDraft.kick ? Green : Muted);
        } else if (i == 3) {
            r.text({row.x, row.y, row.w - 72.f, row.h}, "提前警告", White, .9f);
            button(r, {row.x + row.w - 68.f, row.y, 68.f, row.h}, afkSettingsDraft.warn ? "开启" : "关闭",
                   [this] {
                       afkSettingsDraft.warn = !afkSettingsDraft.warn;
                       if (afkSettingsDraft.warn) clampAfkWarning(afkSettingsDraft);
                   }, editable, afkSettingsDraft.warn ? Green : Muted);
        } else {
            auto const value = afkSettingsDraft.warningSec;
            auto const maxWarning = afkSettingsDraft.warn
                ? std::min(AfkSettings::kMaxWarningSec, afkSettingsDraft.timeoutSec - 1)
                : AfkSettings::kMaxWarningSec;
            auto const warningEditable = editable && afkSettingsDraft.warn;
            auto const set = [this, maxWarning](int next) {
                afkSettingsDraft.warningSec =
                    std::clamp(next, AfkSettings::kMinWarningSec, maxWarning);
            };
            auto const valueX = row.x + row.w - 76.f;
            r.text({row.x, row.y, std::max(0.f, valueX - row.x - 30.f), row.h},
                   "提前警告时间", afkSettingsDraft.warn ? White : Muted, .88f);
            button(r, {row.x + row.w - 102.f, row.y, 22.f, row.h}, "−",
                   [set, value] { set(value - afkWarningStepSec); },
                   warningEditable && value > AfkSettings::kMinWarningSec);
            r.text({valueX, row.y, 48.f, row.h}, std::format("{}s", value),
                   afkSettingsDraft.warn ? Cyan : Muted, .9f, Align::Center);
            button(r, {row.x + row.w - 22.f, row.y, 22.f, row.h}, "+",
                   [set, value] { set(value + afkWarningStepSec); }, warningEditable && value < maxWarning);
        }
    });
}
