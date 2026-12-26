// Native shell implementation; included by ClientUiHost.cpp after the view fragments.
namespace {
constexpr Color ShellHead = Back, ShellRail = Back;
constexpr Color ShellSelected{.09f,.185f,.18f};
constexpr Color ShellDim{.23f,.28f,.31f};
constexpr float ShellTop = 33.f;

int coverCacheBudget(Json const& prefs) {
    using namespace bedrockops::covers;
    auto const& value = field(prefs, "coverCacheMiB");
    if (auto const* n = value.get_ptr<Json::number_unsigned_t const*>())
        return static_cast<int>(std::clamp<Json::number_unsigned_t>(*n, kMinDiskBudgetMiB, kMaxDiskBudgetMiB));
    if (auto const* n = value.get_ptr<Json::number_integer_t const*>())
        return static_cast<int>(std::clamp<Json::number_integer_t>(*n, kMinDiskBudgetMiB, kMaxDiskBudgetMiB));
    return kDefaultDiskBudgetMiB;
}

std::string shellNumber(Json const& value, std::string_view key) {
    auto const n = integer<std::int64_t>(value, key, -1);
    return n < 0 ? "—" : std::to_string(n);
}
std::string_view shellResult(std::string_view result) {
    if (result == "win") return "胜利";
    if (result == "loss") return "战败";
    if (result == "draw") return "平局";
    if (result == "aborted") return "中止";
    return "未判定";
}
Color shellResultColor(std::string_view result) {
    if (result == "win") return Cyan;
    if (result == "loss") return Red;
    if (result == "draw") return Amber;
    return Muted;
}
// A presentation-only BO avatar; it is not a skin or an identity source.
void shellAvatar(UiRenderer& r, Rect b) {
    constexpr Color metal{.28f, .42f, .48f}, edge{.18f, .30f, .36f};
    r.drawCard(b);
    auto const scale = std::min(b.w, b.h) / 9.f;
    auto const x = b.x + (b.w - 9.f * scale) * .5f, y = b.y + (b.h - 9.f * scale) * .5f;
    auto const pixel = [&](float left, float top, float w, float h, Color tint) {
        r.fill({x + left * scale, y + top * scale, w * scale, h * scale}, tint);
    };
    pixel(2, 1, 5, 1, metal); pixel(1, 2, 7, 1, metal);
    pixel(1, 3, 7, 1, edge); pixel(1, 4, 7, 3, Back);
    pixel(1, 4, 1, 3, edge); pixel(7, 4, 1, 3, edge);
    pixel(2, 4, 2, 1, Cyan); pixel(5, 4, 2, 1, Cyan);
    pixel(2, 7, 5, 1, metal); pixel(3, 6, 3, 1, edge);
}
std::string shellRatio(Json const& source, std::string_view key, bool percent = false) {
    auto const value = real(source, key, -1.f);
    if (value < 0) return "—";
    return percent ? std::format("{:.1f}%", value * 100.f) : std::format("{:.2f}", value);
}
bool legacyShortcutsValid(Shortcuts const& shortcuts) {
    for (int i = Shortcuts::Hub; i < Shortcuts::Settings; ++i) {
        if (!Shortcuts::allowed(shortcuts.key[i], static_cast<Shortcuts::Action>(i))) return false;
        for (int j = Shortcuts::Hub; j < i; ++j) if (shortcuts.key[i] == shortcuts.key[j]) return false;
    }
    return true;
}
int freeSettingsKey(Shortcuts const& shortcuts) {
    auto const used = [&](int code) {
        for (int i = Shortcuts::Hub; i < Shortcuts::Settings; ++i)
            if (shortcuts.key[i] == code) return true;
        return false;
    };
    if (!used(Shortcuts::settingsCode)) return Shortcuts::settingsCode;
    for (int code = 0x70; code <= 0x7b; ++code) // F1–F12 fallback when an old binding owns F8.
        if (!used(code)) return code;
    return Shortcuts::settingsCode; // Unreachable with three legacy bindings; valid() still guards the result.
}
int freeBindingKey(Shortcuts const& shortcuts, Shortcuts::Action action, std::initializer_list<int> preferred) {
    for (auto code : preferred) {
        bool used = false;
        for (int i = 0; i < Shortcuts::Count; ++i) used = used || (i != action && shortcuts.key[i] == code);
        if (!used && Shortcuts::allowed(code, action)) return code;
    }
    auto const first = action == Shortcuts::Throwable ? static_cast<int>('0') : 0x70;
    auto const last = action == Shortcuts::Throwable ? static_cast<int>('9') : 0x7b;
    for (int code = first; code <= last; ++code) {
        bool used = false;
        for (int i = 0; i < Shortcuts::Count; ++i) used = used || (i != action && shortcuts.key[i] == code);
        if (!used && Shortcuts::allowed(code, action)) return code;
    }
    return action == Shortcuts::Throwable ? '3' : 'C';
}
} // namespace

void ClientUiHost::Impl::loadPreferences(std::filesystem::path const& modDir) {
    combatAudio.selected.clear();
    preferencesPath = modDir / "config" / "client-ui.json";
    style = {};
    selectSettings(SettingsPage::General);
    shortcuts = {};
    prefs = HudPreferences{};
    hudScale = 1.f;
    hudPreview = true;
    reportsAutoOpen = true;
    setCoverPreferences({});
    coverPrivacyNoticeShown = false;
    coverCacheMiB = bedrockops::covers::kDefaultDiskBudgetMiB;
    auto ec = std::error_code{};
    auto const type = std::filesystem::symlink_status(preferencesPath, ec).type();
    if (type == std::filesystem::file_type::not_found &&
        (!ec || ec == std::errc::no_such_file_or_directory)) return;
    // Only an actually absent file gets the fresh default. Unreadable or unknown settings fail closed.
    setCoverPreferences(invalidCoverPreferences);
    if (ec || type != std::filesystem::file_type::regular) return;
    auto const bytes = std::filesystem::file_size(preferencesPath, ec);
    if (ec || bytes > 4096) return;
    std::ifstream file(preferencesPath, std::ios::binary);
    if (!file) return;
    std::array<char, 4097> buffer{};
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    auto const size = file.gcount();
    if (file.bad() || size <= 0 || size >= static_cast<std::streamsize>(buffer.size())) return;
    bool unrecognized = false;
    std::set<std::string> keys;
    auto const value = Json::parse(buffer.begin(), buffer.begin() + size,
        [&](int depth, Json::parse_event_t event, Json& item) {
            if (depth == 1 && event == Json::parse_event_t::key && !keys.insert(item.get<std::string>()).second)
                unrecognized = true;
            if (depth > 0 && (event == Json::parse_event_t::object_start || event == Json::parse_event_t::array_start))
                unrecognized = true;
            return depth <= 2;
        }, false);
    auto const version = field(value, "schemaVersion");
    if (unrecognized || !version.is_number_integer() || version != 1) return;
    Shortcuts saved;
    saved.key[Shortcuts::Hub] = integer(value,"keyHub",saved.key[Shortcuts::Hub]);
    saved.key[Shortcuts::Workshop] = integer(value,"keyWorkshop",saved.key[Shortcuts::Workshop]);
    saved.key[Shortcuts::Scores] = integer(value,"keyScores",saved.key[Shortcuts::Scores]);
    if (value.contains("keyLoadout")) saved.key[Shortcuts::Loadout] = integer(value,"keyLoadout",saved.key[Shortcuts::Loadout]);
    else saved.key[Shortcuts::Loadout] = freeBindingKey(saved, Shortcuts::Loadout, {'C','B','F','I','J','K','L','M','N','O','P','R','U','V','X','Y'});
    if (value.contains("keyThrowable")) saved.key[Shortcuts::Throwable] = integer(value,"keyThrowable",saved.key[Shortcuts::Throwable]);
    if (value.contains("keySettings")) {
        saved.key[Shortcuts::Settings] = integer(value,"keySettings",-1);
        if (saved.valid()) shortcuts = saved;
    } else if (legacyShortcutsValid(saved)) {
        // Keep the older actions and pick free keys for the newly added shortcuts and settings.
        if (!value.contains("keyThrowable"))
            saved.key[Shortcuts::Throwable] = freeBindingKey(saved, Shortcuts::Throwable, {'3','4','5','6','7','8','9','0','1','2'});
        saved.key[Shortcuts::Settings] = freeSettingsKey(saved);
        if (saved.valid()) shortcuts = saved;
    }
    combatAudio.selected = str(value,"combatPack");
    if (combatAudio.selected.size()>128) combatAudio.selected.clear();
    auto& combat = prefs.combat;
    combat.sound = boolean(value,"combatSound",true);
    combat.hits = boolean(value,"combatHits",true);
    combat.kills = boolean(value,"combatKills",true);
    combat.assists = boolean(value,"combatAssists",true);
    combat.damage = boolean(value,"combatDamage",true);
    combat.text = boolean(value,"combatText",true);
    combat.icons = boolean(value,"combatIcons",true);
    combat.chain = boolean(value,"combatChain",true);
    combat.volume = std::clamp(integer(value,"combatVolume",70),0,100);
    style.sound = boolean(value,"uiSound",true);
    style.hover = boolean(value,"uiHoverSound",true);
    style.avatar = boolean(value,"skinAvatar",true);
    style.outer = boolean(value,"skinOuter",true);
    style.volume = std::clamp(integer<int>(value,"uiVolume",65),0,100);
    style.motion = std::clamp(integer<int>(value,"uiMotion",2),0,2);
    prefs.showPing = boolean(value, "showPing", true);
    prefs.latency = boolean(value, "metricPing", true);
    prefs.jitter = boolean(value, "metricJit", true);
    prefs.fps = boolean(value, "metricFps", true);
    prefs.tps = boolean(value, "metricTps", true);
    prefs.mspt = boolean(value, "metricMspt", true);
    prefs.pingRight = boolean(value, "pingRight", true);
    prefs.compass = boolean(value, "compass", true);
    prefs.compassLayout = std::clamp(integer<int>(value, "compassLayout", 2), 0, 2);
    prefs.overlayWithModal = boolean(value, "overlayWithModal");
    hudScale = std::clamp(real(value, "hudScale", 1.f), .65f, 1.30f);
    hudPreview = boolean(value, "hudPreview", true);
    reportsAutoOpen = boolean(value, "autoOpenSettlement", true);
    setCoverPreferences(readCoverPreferences(value));
    coverCacheMiB = coverCacheBudget(value);
}

void ClientUiHost::Impl::storePreferences() {
    if (preferencesPath.empty()) return;
    auto const writePreferences = [&] {
        std::error_code ec;
        std::filesystem::create_directories(preferencesPath.parent_path(), ec);
        if (ec) return false;
        auto temp = preferencesPath;
        temp += L".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out << Json{{"schemaVersion", 1}, {"showPing", prefs.showPing}, {"pingRight", prefs.pingRight},
                        {"metricPing",prefs.latency},{"metricJit",prefs.jitter},{"metricFps",prefs.fps},
                        {"metricTps",prefs.tps},{"metricMspt",prefs.mspt},
                        {"compass", prefs.compass}, {"compassLayout", prefs.compassLayout},
                        {"overlayWithModal", prefs.overlayWithModal}, {"hudScale", hudScale},
                        {"keyHub",shortcuts.key[Shortcuts::Hub]},{"keyLoadout",shortcuts.key[Shortcuts::Loadout]},
                        {"keyWorkshop",shortcuts.key[Shortcuts::Workshop]},{"keyScores",shortcuts.key[Shortcuts::Scores]},
                        {"keyThrowable",shortcuts.key[Shortcuts::Throwable]},{"keySettings",shortcuts.key[Shortcuts::Settings]},
                        {"combatPack",combatAudio.selected},{"combatVolume",prefs.combat.volume},
                        {"combatSound",prefs.combat.sound},{"combatHits",prefs.combat.hits},
                        {"combatKills",prefs.combat.kills},{"combatAssists",prefs.combat.assists},
                        {"combatDamage",prefs.combat.damage},{"combatText",prefs.combat.text},
                        {"combatIcons",prefs.combat.icons},{"combatChain",prefs.combat.chain},
                        {"uiSound",style.sound},{"uiHoverSound",style.hover},{"skinAvatar",style.avatar},
                        {"skinOuter",style.outer},{"uiVolume",style.volume},{"uiMotion",style.motion},
                        {"hudPreview", hudPreview}, {"autoOpenSettlement", reportsAutoOpen},
                         {"remoteCoversDecided", remoteCoversDecided}, {"remoteCoversAllowed", remoteCoversAllowed},
                         {"httpCoversAllowed", httpCoversAllowed}, {"coverPrivacyInvalid", coverPrivacyInvalid},
                          {"coverCacheMiB", coverCacheMiB}}.dump(2) << '\n';
            out.close();
            if (!out) return false;
        }
        return MoveFileExW(temp.c_str(), preferencesPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    };
    if (writePreferences()) notify("设置已保存 · 仅此客户端");
    else notify("设置未能写入磁盘 · 本次会话仍生效");
}

bool ClientUiHost::Impl::settingsContextMatches(ClientSnapshot const& s) const {
    bool const spectating = s.hud.spectator || s.hud.phase == net::HudPhase::Spectating;
    return s.accepted && settingsContextEpoch == s.connectionEpoch && settingsContextScreen == screen &&
           settingsContextRoomId == str(s.waiting, "roomId") && settingsContextHudRoom == s.hud.roomCode &&
           settingsContextInMatch == isInActiveMatch(s) && settingsContextRespawnLocked == isRespawnLocked(s) &&
           settingsContextSpectating == spectating && settingsContextSettlement == settlementVisible();
}

void ClientUiHost::Impl::rememberSettingsContext(ClientSnapshot const& s) {
    settingsContextValid = s.accepted;
    if (!s.accepted) return;
    settingsContextEpoch = s.connectionEpoch;
    settingsContextScreen = screen;
    settingsContextRoomId = str(s.waiting, "roomId");
    settingsContextHudRoom = s.hud.roomCode;
    settingsContextInMatch = isInActiveMatch(s);
    settingsContextRespawnLocked = isRespawnLocked(s);
    settingsContextSpectating = s.hud.spectator || s.hud.phase == net::HudPhase::Spectating;
    settingsContextSettlement = settlementVisible();
}

void ClientUiHost::Impl::openPreferences() {
    auto const snap = session.snapshot();
    if (!enabled || !snap->accepted || dialog != Dialog::None) return;
    blur();
    closeDropdown();
    clearCoverLayers();
    selectSettings(SettingsPage::General);
    dialog = Dialog::Preferences;
    tab = false;
    targets.clear();
    textFields.clear();
    dropdownAnchors.clear();
    popupScroll.clear();
    rememberSettingsContext(*snap);
}

void ClientUiHost::Impl::dismissPreferences() {
    if (dialog != Dialog::Preferences) return;
    selectSettings(SettingsPage::General);
    dialog = Dialog::None;
    closeDropdown();
    clearCoverLayers();
    blur();
    textFields.clear();
    dropdownAnchors.clear();
    popupScroll.clear();
    targets.clear();
    // Room, team, loadout and list selections belong to the page underneath and remain intact.
}

void ClientUiHost::Impl::clearTransientSettingsInput() {
    tab = false;
    blur();
    releaseKeyboard();
    suppressedKeys.fill(false);
    forwardedKeys.fill(false);
    suppressedMouse.fill(false);
    targets.clear();
    textFields.clear();
    dropdownAnchors.clear();
    popupScroll.clear();
}

void ClientUiHost::Impl::drawSettingsButton(UiRenderer& r, Rect b) {
    bool const canOpen = enabled && session.snapshot()->accepted;
    button(b, [this] { openPreferences(); }, canOpen, [&] {
        r.interactiveCard(b);
        r.icon(b.inset(4), "ui_settings.png", White, "·", true);
        r.offerTooltip(b, std::string("客户端设置 · ") + shortcuts.name(Shortcuts::Settings));
    });
}

Rect ClientUiHost::Impl::drawShell(UiRenderer& r, ClientSnapshot const& s, bool inMatch, bool deployLocked) {
    auto const waitingScreen = screen == Screen::WaitingHub;
    bool const rootNavigation = !inMatch && !deployLocked && !hasRoomMembership(s) &&
                                screen != Screen::LeaveConfirm && !waitingScreen;
    bool const narrow = r.width < 570.f || r.width / r.height <= 1.42f;
    bool const waitingBack = loadoutPage || screen == Screen::HostConsole || (screen == Screen::Gunsmith && !waitingRoomId.empty());
    bool const canClose = !(deployLocked && waitingScreen);
    float const rail = !rootNavigation ? 0.f : narrow ? 33.f : std::clamp(r.width * .157f, 98.f, 138.f);
    r.fill({0, 0, r.width, r.height}, Back);
    r.fill({0, 0, r.width, ShellTop}, ShellHead);
    r.fill({0, ShellTop - 1, r.width, 1}, Line);
    r.artwork({7, 3, 31, 27}, "bo_mark.png");
    r.text({43, 2, 103, 17}, "基岩行动", White, 1.26f);
    r.text({43, 19, 103, 11}, "BEDROCK OPS", Muted, .72f);

    auto right = r.width - 6.f;
    if (canClose) {
        Rect b{right - 25, 6, 25, 21};
        button(r, b, "×", [this] { closeModal(); }, true, Muted);
        r.offerTooltip(b, "关闭 · ESC");
        right -= 31;
    }
    if (waitingBack) {
        bool const inRoom = !str(s.waiting, "roomId").empty();
        button(r, {right - 68, 6, 68, 21}, inRoom ? (deployLocked ? "返回部署" : "返回等待区") : "返回",
               [this, inRoom] {
                   if (loadoutPage) {
                       loadoutPage = false;
                       if (!inRoom) setScreen(loadoutReturnScreen, false);
                   } else setScreen(Screen::WaitingHub, false);
               });
        right -= 74;
    }
    if (!loadoutPage && (waitingScreen || (!isInActiveMatch(s) && hasRoomMembership(s))) &&
        (!isInActiveMatch(s) || deployLocked || roundDeployment(s))) {
        Rect const b{right - 54.f, 6.f, 54.f, 21.f};
        button(r, b, "战备", [this] {
            loadoutReturnScreen = screen;
            loadoutPage = true;
            gun(Gun::RequestSync);
        }, true, Cyan);
        right -= 60.f;
    }
    if (s.accepted) {
        drawSettingsButton(r, {right - 23, 6, 23, 21});
        right -= 29;
    }
    if (rootNavigation) {
        // Both wallets are actionable. Hide the optional latency readout before squeezing either at narrow widths.
        if (r.width >= 398.f) {
            auto const color = pingColor(s.pingMs);
            r.icon({right - 64, 10, 13, 13}, pingIcon(s.pingMs), color, "|", true);
            r.text({right - 48, 6, 48, 21}, s.pingMs >= 0 ? std::format("{} 毫秒", s.pingMs) : "—", color);
            r.offerTooltip({right - 66, 6, 66, 21}, "网络延迟");
            right -= 70;
        }
        auto const& balances = field(reportsOverview(s), "balances");
        auto const& wallet = field(s.inventory, "wallet");
        // Budget for the pair together at minimum width rather than filling one and dropping the second.
        auto const walletWidth = std::clamp((right - 151.f - 4.f) * .5f, 42.f, 102.f);
        for (auto const key : {std::string_view{"arena_coins"}, std::string_view{"kill_points"}}) {
            bool const coins = key == "arena_coins";
            auto const camel = coins ? "arenaCoins" : "killPoints";
            auto const tint = coins ? Cyan : Amber;
            // Inventory refreshes after transactions; prefer that live balance to a cached overview.
            auto const amount = integer<std::int64_t>(wallet, camel,
                integer<std::int64_t>(balances, key, integer<std::int64_t>(balances, camel, -1)));
            auto const value = amount < 0 ? std::string{"—"} : formatAmount(amount);
            auto const w = walletWidth;
            if (right - w < 150.9f) break;
            Rect b{right - w, 6, w, 21};
            button(b, [this, key] {
                auto const latest = session.snapshot();
                if (hasRoomMembership(*latest) || isInActiveMatch(*latest)) return;
                if (screen != Screen::PlayerHub) setScreen(Screen::PlayerHub, false);
                openReportsLedger(key);
            }, true, [&] {
                if (auto const hot = r.hover(b)) r.fill(b, {Cyan.r, Cyan.g, Cyan.b, .11f * hot});
                r.icon({b.x + 3, b.y + 4, 13, 13}, currencyIcon(key), tint, "$", true);
                r.money({b.x + 20, b.y, b.w - 23, b.h}, value, tint, 1.04f);
                r.offerTooltip(b, std::string(currencyLabel(key)) + " · " + value + " · 查看收支流水");
            });
            right -= w + 4;
        }
    } else if (prefs.overlayWithModal && s.hudActive) {
        // An opaque main screen would hide the gameplay HUD. Surface the live
        // essentials in the header when opted in, leaving body and modal hitboxes intact.
        auto const width = std::min(136.f, right - 151.f);
        auto const statusW = std::min(width, 110.f * hudScale);
        if (statusW >= 60) {
            auto const label = inMatch ? (s.hud.mode == net::HudMode::FreeForAll
                                          ? std::format("名次 #{}", shellNumber(s.hud.objective, "rank"))
                                          : std::format("战局  {} : {}", s.hud.redScore, s.hud.blueScore))
                                       : prefs.showPing && prefs.latency && s.pingMs >= 0 ? std::format("延迟 {} 毫秒", s.pingMs)
                                                                       : std::string("已连接");
            auto const x = prefs.pingRight ? right - statusW : 151.f;
            r.drawBadge({x, 7, statusW, 19}, label, Cyan);
        }
    }

    std::string pageTitle = waitingScreen ? (deployLocked ? "重新部署" : roundDeployment(s) ? "下轮部署"
                                             : showTeamPicker(s) ? "选择阵营" : "候场备战室") : title(screen);
    if (screen == Screen::PlayerHub) {
        if (!reportsPage) pageTitle = "行动总览";
        else switch (*reportsPage) {
        case ReportPage::Career: pageTitle = "生涯战绩"; break;
        case ReportPage::History: pageTitle = "对局记录"; break;
        case ReportPage::Report: pageTitle = "个人战报"; break;
        case ReportPage::Ledger:
            pageTitle = reportLedgerDetail.is_object()
                            ? (reportLedgerDetailIsPurchase() ? "购买详情" : "交易详情") : "收支流水";
            break;
        case ReportPage::Leaderboard: pageTitle = "排行榜"; break;
        }
    }
    auto const shellX = rail + 9.f;
    auto const shellW = r.width - shellX - 9.f;
    Rect const body{shellX, ShellTop + 32.f, shellW, r.height - ShellTop - 51.f};
    if (rootNavigation) {
        r.fill({0, ShellTop, rail, r.height - ShellTop}, ShellRail);
        r.fill({rail - 1, ShellTop, 1, r.height - ShellTop}, Line);
        auto const playerName = str(s.lobby, "playerName");
        Rect const avatar{narrow ? 6.f : 10.f, ShellTop + 7.f, narrow ? 21.f : 25.f, 25};
        r.drawCard(avatar);
        if (!style.avatar || !face.draw(r, avatar)) shellAvatar(r, avatar);
        r.offerTooltip(avatar, playerName.empty() ? "身份同步中" : playerName + " · 在线");
        if (!narrow) {
            r.text({avatar.x + avatar.w + 7, avatar.y, rail - avatar.x - avatar.w - 13, 13},
                   playerName.empty() ? "身份同步中" : playerName, White, 1.06f);
            auto const statusY = avatar.y + 14.f;
            auto const statusH = std::min(20.f, std::max(15.f, r.textLineHeight()));
            r.fill({avatar.x + avatar.w + 7, statusY + (statusH - 3.f) * .5f, 3, 3}, Cyan);
            r.text({avatar.x + avatar.w + 13, statusY, rail - avatar.x - avatar.w - 20, statusH},
                   "已连接", Muted);
        }
        auto const nav = [&](float y, std::string_view label, std::string_view glyph, bool selected, auto action,
                             Color tint = Cyan) {
            Rect const b{narrow ? 3.f : 6.f, y, rail - (narrow ? 7.f : 13.f), 22.f};
            button(b, std::move(action), true, [&] {
                auto const hot = r.hover(b);
                if (selected || hot) r.fill(b, selected ? ShellSelected : Color{tint.r,tint.g,tint.b,.1f*hot});
                if (selected) r.fill({b.x, b.y, 1.5f, b.h}, tint);
                r.icon({b.x + (narrow ? 5.f : 7.f), b.y + 4, 14, 14}, glyph, selected || hot ? tint : Muted, "+", true);
                if (!narrow) {
                    bool const arrow = selected && b.w >= 96.f;
                    r.text({b.x + 26, b.y, b.w - (arrow ? 42.f : 30.f), b.h}, label,
                           selected || tint.r > .9f ? tint : White, .94f);
                    if (arrow) r.text({b.x + b.w - 14, b.y, 9, b.h}, "›", tint, .90f, Align::Right);
                } else {
                    r.offerTooltip(b, label);
                }
            });
        };
        float y = ShellTop + 42;
        auto const go = [&](Screen next, std::string_view label, std::string_view icon) {
            nav(y, label, icon, screen == next && !reportsPage && !loadoutPage, [this, next] {
                loadoutPage = false;
                if (!isInActiveMatch(*session.snapshot())) setScreen(next);
            });
            y += 24;
        };
        go(Screen::PlayerHub, "行动总览", "ui_dogtag.png");
        go(Screen::RoomLobby, "房间大厅", "ui_match.png");
        nav(y, "战备", "hud_preset_kit.png", loadoutPage, [this] {
            loadoutReturnScreen = screen;
            loadoutPage = true;
            listOffset = 0;
            gun(Gun::RequestSync);
        });
        y += 24;
        go(Screen::Gunsmith, "枪匠台", "ui_gunsmith.png");
        go(Screen::ArmoryShop, title(Screen::ArmoryShop), "ui_shop_tag.png");
        go(Screen::SupplyCenter, "物资中心", "ui_supply_crate.png");
        r.fill({6, y + 1, rail - 13, 1}, Line);
        y += 6;
        auto const report = [&](ReportPage page, std::string_view label, std::string_view icon) {
            nav(y, label, icon, !loadoutPage && screen == Screen::PlayerHub &&
                (reportsPage == page || (page == ReportPage::History && reportsPage == ReportPage::Report)), [this, page] {
                auto const latest = session.snapshot();
                if (hasRoomMembership(*latest) || isInActiveMatch(*latest)) return;
                if (screen != Screen::PlayerHub) setScreen(Screen::PlayerHub, false);
                openReports(page);
            });
            y += 24;
        };
        report(ReportPage::Career, "生涯战绩", "hud_killstreak.png");
        report(ReportPage::History, "对局记录", "mode_td.png");
        report(ReportPage::Ledger, "收支流水", "currency_coin.png");
        report(ReportPage::Leaderboard, "排行榜", "hud_leaderboard.png");
        if (boolean(s.lobby, "isOp") || (screen == Screen::AdminPanel && boolean(s.admin, "isOp")))
            nav(std::max(y + 5, r.height - 47), "管理员终端", "hud_spawn_shield.png", screen == Screen::AdminPanel,
                [this] { if (!isInActiveMatch(*session.snapshot())) setScreen(Screen::AdminPanel); }, Amber);
    }
    float rightAction = shellX + shellW;
    if (loadoutPage) pageTitle = "战备方案";
    else if (screen == Screen::RoomLobby && dialog == Dialog::None) {
        constexpr float actionsWidth = 115.f;
        drawRoomLobbyActions(r, {rightAction - actionsWidth, ShellTop + 6.f, actionsWidth, 21.f}, s);
        rightAction -= actionsWidth + 5.f;
        if (boolean(s.lobby, "isOp") && shellW >= 278.f) {
            Rect const admin{rightAction - 68.f, ShellTop + 6.f, 68.f, 21.f};
            button(r, admin, "管理封面", [this] {
                auto const latest = session.snapshot();
                if (boolean(latest->lobby, "isOp") && !hasRoomMembership(*latest) && !isInActiveMatch(*latest)) {
                    setScreen(Screen::AdminPanel);
                    adminTab = AdminTab::Templates;
                    listOffset = 0;
                }
            }, true, Amber);
            rightAction -= 73.f;
        }
    } else if (screen == Screen::PlayerHub && !reportsPage) {
        bool const hasLast = hasLastMatchReport();
        button(r, {rightAction - 94.f, ShellTop + 7.f, 94.f, 20.f}, "查看上局结算  ›",
               [this] { openLastMatchReport(); }, hasLast);
        rightAction -= 99.f;
    }
    if (loadoutPage) r.text({shellX+81,ShellTop+5,78,24}, "LOADOUT", Muted,.8f);
    else if (screen == Screen::PlayerHub && !reportsPage && rightAction-shellX > 163.f)
        r.text({shellX+81,ShellTop+5,78,24}, "OVERVIEW", Muted,.8f);
    r.text({shellX, ShellTop + 4.f, std::max(0.f, rightAction - shellX - 9.f), 25.f},
           pageTitle, White, 1.32f);
    return body;
}

void ClientUiHost::Impl::playerHub(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    float const heroH = std::clamp(a.h * .49f, 114.f, a.h - 128.f);
    Rect const hero{a.x, a.y, a.w, heroH};
    r.fill(hero, Line);
    if (!r.artwork(hero.inset(1), hero.w / hero.h > 2.7f ? "bo_hero_wide.png" : "bo_hero_compact.png", true)) {
        r.fill(hero.inset(1), Panel);
        r.fill({hero.x + hero.w * .56f, hero.y + 1, hero.w * .44f - 1, hero.h - 2}, Card);
        r.artwork({hero.x + hero.w * .61f, hero.y + 10.f, hero.w * .33f, hero.h - 20}, "bo_mark.png");
    }
    r.surface(hero.inset(1), "shade.png");
    r.fill({hero.x+hero.w-18,hero.y+8,10,1}, Muted);
    r.fill({hero.x+hero.w-9,hero.y+8,1,10}, Muted);
    auto const x = hero.x + std::clamp(hero.w * .042f, 10.f, 24.f);
    auto const y = hero.y + std::max(2.f,(hero.h - 110.f) * .5f);
    auto const labelW = std::min(hero.w - 22, std::max(192.f, hero.w * .51f));
    auto const& roomOverview = field(s.lobby, "roomOverview");
    auto const openRooms = shellNumber(roomOverview, "openRooms");
    r.fill({x,y+6,14,1}, Cyan);
    r.text({x+19,y,labelW-19,13}, "BEDROCK OPS", Cyan,.82f);
    auto const titleSize = hero.w >= 405.f ? 2.7f : 2.32f;
    float const headline = hero.w >= 405.f ? 25.f : 21.f;
    if (!r.surface({x, y+32.f-headline*.5f, headline*4.22f, headline}, "headline.png"))
        r.text({x, y+14, labelW, 36}, "准备出击", White, titleSize);
    r.text({x, y+51, labelW, 18}, std::format("{} 个公开房间  ·  {} 名玩家在线", openRooms,
                                               shellNumber(roomOverview, "playersOnline")), White,.9f);
    Rect const deploy{x, y+78, 96, 27};
    button(deploy, [this] { setScreen(Screen::RoomLobby); }, true, [&] {
        r.primary(deploy, "进入大厅", true);
    }, Cue::Confirm);
    button(r, {deploy.x + deploy.w + 6, deploy.y, 70, deploy.h}, "房码加入", [this] {
        setScreen(Screen::RoomLobby);
        dialog = Dialog::JoinCode;
        focusRoomCode = true;
    });

    auto const& overview = reportsOverview(s);
    auto const& recent = list(overview, "recent");
    auto const& career = field(overview, "career");
    float const below = hero.y + hero.h + 8.f;
    auto const belowH = a.y + a.h - below;
    bool const compact = a.w < 390;
    // On narrower viewports give names and covers room; the summary narrows first.
    float const recentW = a.w * (compact ? .63f : .57f) - 4.f;
    Rect const rec{a.x, below, recentW, belowH};
    Rect const svc{rec.x + rec.w + 8.f, below, a.w - rec.w - 8.f, belowH};
    const auto cap = [&](Rect b, std::string_view heading, std::string_view label, auto action) {
        r.fill(b, Panel);
        r.fill({b.x + 1, b.y + 24, b.w - 2, 1}, Line);
        r.text({b.x + 9, b.y + 1, b.w - (compact ? 59.f : 76.f), 23}, heading, White, 1.08f);
        auto const w = compact ? 41.f : 62.f;
        button(r, {b.x + b.w - w - 5, b.y + 3, w, 18}, label, action);
    };
    cap(rec, "最近对局", compact ? "全部" : "全部记录  ›", [this] { openReports(ReportPage::History); });
    cap(svc, compact ? "生涯" : "生涯概览", compact ? "详情" : "详细战绩  ›", [this] { openReports(ReportPage::Career); });
    if (!overview.is_object() || !boolean(overview, "ok", true)) {
        bool const failed = overview.is_object() || !reportSendError.empty();
        auto const error = str(overview, "error");
        auto const state = !reportSendError.empty() ? reportSendError
                         : !failed ? "正在同步个人战绩…"
                         : error == "timeout" ? "个人数据请求超时" : "个人数据暂不可用";
        r.text({rec.x + 8, rec.y + 30, rec.w - 16, 20}, state, failed ? Amber : Muted);
        auto const tick = std::chrono::duration_cast<std::chrono::milliseconds>(ClientClock::now().time_since_epoch()).count() / 320;
        if (!failed) {
            for (int i = 0; i < 3; ++i) r.fill({rec.x + 8.f + 10.f * i, rec.y + 54, 7, 2}, !style.motion || i == tick % 3 ? Cyan : ShellDim);
        }
        button(r, {rec.x + 8, rec.y + 60, 52, 19}, "刷新", [this] { requestReportsOverview(); });
    } else if (recent.empty()) {
        r.text({rec.x + 8, rec.y + 31, rec.w - 16, 20}, "暂无对局记录", Muted);
        r.text({rec.x + 8, rec.y + 51, rec.w - 16, 17}, "完成一场对局后在这里查看。", ShellDim);
    }
    if (overview.is_object() && boolean(overview, "ok", true)) {
        auto const rowH = (rec.h - 25.f) / 3.f;
        for (std::size_t i = 0; i < std::min<std::size_t>(recent.size(), 3); ++i) {
            auto const& match = recent[i];
            auto const matchKey = reportMatchId(match);
            auto const result = str(match, "result");
            auto const tint = shellResultColor(result);
            Rect b{rec.x + 1, rec.y + 25.f + static_cast<float>(i) * rowH, rec.w - 2, rowH};
            button(b, [this, matchKey] { openMatchReport(matchKey); }, !matchKey.empty(), [&] {
                if (auto const hot = r.hover(b)) r.fill(b, {Cyan.r, Cyan.g, Cyan.b, .11f * hot});
                r.fill({b.x, b.y + 5, 1.5f, b.h - 10}, tint);
                if (i != 0) r.fill({b.x, b.y, b.w, 1}, Line);
                auto const mode = str(match, "mode");
                auto const thumbW = std::min(compact ? 28.f : 56.f, b.w * .17f);
                auto const thumbH = std::min(b.h - 6.f, thumbW * .60f);
                float const left = 11.f + thumbW;
                drawMapCover(r, {b.x + 7.f, b.y + (b.h - thumbH) * .5f, thumbW, thumbH},
                             field(match, "presentation"), CoverFit::Thumbnail, true);
                auto const duration = integer(match, "durationSeconds", -1);
                auto const place = integer(match, "place", -1);
                auto const redScore = integer(match, "redScore", -1), blueScore = integer(match, "blueScore", -1);
                auto const seconds = duration < 0 ? std::string{} : std::format(" · {:02}:{:02}", duration / 60, duration % 60);
                auto const modeText = std::string(modeLabel(mode));
                bool const showRewards = b.w >= 205.f;
                auto const gains = b.x + b.w - (showRewards ? 62.f : 3.f);
                auto const split = gains - (showRewards ? 53.f : 39.f);
                auto const h = b.h * .5f;
                auto const mapWidth = split - b.x - left - 3;
                r.text({b.x + left, b.y + 1, mapWidth, h},
                       str(match, "mapName", str(match, "map", "未知地图")), White, 1.02f);
                r.text({b.x + left, b.y + h, mapWidth, h - 2}, modeText + (mapWidth >= 115.f ? seconds : ""), Muted,
                       .88f);
                r.text({split, b.y + 1, gains - split - 3, h}, shellResult(result), tint, .93f);
                auto const points = mode == "ffa" && place > 0 ? std::format("#{}", place)
                                  : mode != "ffa" && redScore >= 0 && blueScore >= 0 ? std::format("{}:{}", redScore, blueScore)
                                  : std::format("{}/{}", shellNumber(match, "kills"), shellNumber(match, "deaths"));
                r.text({split, b.y + h, gains - split - 3, h - 2}, points, White, .91f);
                if (!showRewards) return; // The linked report still carries the full rewards breakdown.
                auto const reason = str(match, "rewardReason");
                bool const noRewards = reason == "private" || reason == "practice" || reason == "aborted" ||
                                       field(match, "ranked") == false || field(match, "completed") == false;
                if (noRewards) {
                    Rect const badge{gains, b.y + 3, b.x + b.w - gains - 4, b.h - 6};
                    r.text(badge, compact ? "无奖励" : "不计奖励", Muted, .90f, Align::Center);
                    r.offerTooltip(badge, "练习、私密或中止的对局不计奖励");
                } else {
                    auto const& earnings = field(match, "earnings");
                    auto const gain = [&](std::string_view key, std::string_view currency, float gy, Color gainTint) {
                        auto const amount = integer<std::int64_t>(earnings, key, -1);
                        auto const amountText = amount < 0 ? "—" : "+" + formatAmount(amount);
                        r.icon({gains, gy + (h - 10) * .5f, 10, 10}, currencyIcon(currency), gainTint, "+", true);
                        r.money({gains + 13, gy, b.x + b.w - gains - 16, h - 1}, amountText, gainTint, .89f);
                    };
                    gain("killPoints", "kill_points", b.y + 1, Amber);
                    gain("arenaCoins", "arena_coins", b.y + h, Cyan);
                }
            });
        }
    }
    // A short, staggered reveal leaves the actual statistics and hit areas unchanged.
    auto const elapsed = std::chrono::duration<float,std::milli>(ClientClock::now() - frameFx.changed).count();
    float const metricsW = (svc.w - 16) / 3.f;
    for (int i = 0; i < 3; ++i) {
        constexpr std::array keys{"kd", "winRate", "headshotRate"};
        constexpr std::array labels{"击杀/死亡", "胜率", "爆头率"};
        auto const sx = svc.x + 8 + metricsW * i;
        r.text({sx, svc.y + 30, metricsW - 2, 22}, shellRatio(career, keys[i], i != 0), White, compact ? 1.1f : 1.35f);
        r.text({sx, svc.y + 53, metricsW - 2, 13}, labels[i], Muted, .89f);
    }
    auto const& trend = list(career, "trend");
    auto const count = std::min<std::size_t>(trend.size(), 7);
    auto const first = trend.size() - count;
    r.fill({svc.x + 8, svc.y + 70, svc.w - 16, 1}, Line);
    if (!count) {
        r.text({svc.x + 8, svc.y + 73, svc.w - 16, 19}, "近况 · 暂无可展示的完整记录", Muted, .90f);
    } else {
        auto const yLabel = svc.y + 72.f;
        auto const stride = (svc.w - 16.f) / static_cast<float>(count);
        r.text({svc.x + 8, yLabel, svc.w - 16, 13}, std::format("最近 {} 场   →", count), Muted, .88f);
        for (std::size_t i = 0; i < count; ++i) {
            auto const& item = trend[first + i];
            auto const result = item.is_string() ? item.get<std::string>() : str(item, "result");
            auto const tint = shellResultColor(result);
            Rect chip{svc.x + 8 + static_cast<float>(i) * stride, yLabel + 16, stride - 3, 17};
            r.fill(chip,{tint.r,tint.g,tint.b,.10f});
            auto const progress = style.motion == 2
                ? std::clamp((elapsed - 24.f * static_cast<float>(i)) / 140.f, 0.f, 1.f) : 1.f;
            r.fill({chip.x,chip.y+chip.h-1,chip.w*progress,1}, tint);
            r.text(chip, result == "win" ? "胜" : result == "loss" ? "负" : result == "draw" ? "平" : "—", tint,.90f,Align::Center);
            r.offerTooltip(chip, shellResult(result));
        }
    }
    if (svc.h >= 134.f) {
        auto const stats = std::format("击杀 {}  ·  死亡 {}  ·  助攻 {}", shellNumber(career, "kills"),
                                       shellNumber(career, "deaths"), shellNumber(career, "assists"));
        r.text({svc.x + 8, svc.y + svc.h - 22, svc.w - 16, 19}, stats, Muted, .90f);
    }
}

void ClientUiHost::Impl::drawPreferences(UiRenderer& r) {
    auto const w = std::min(r.width - 20, 388.f);
    constexpr float h = 306.f;
    auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
    r.drawPanel({x, y, w, h}, Cyan);
    constexpr std::array tabs{"常规","快捷键","音效与外观","战斗反馈","状态栏"};
    auto const tabWidth = (w-20)/tabs.size();
    for (size_t i=0; i<tabs.size(); ++i) {
        auto const page = static_cast<SettingsPage>(i);
        button(r,{x+10+i*tabWidth,y+4,tabWidth-2,20},tabs[i],[this,page]{selectSettings(page);},
               true,settingsPage==page ? Cyan : Muted);
        if (page==settingsPage) r.fill({x+10+i*tabWidth,y+24,tabWidth-2,1},Cyan);
    }
    auto const col = (w - 25.f) * .5f;
    auto const toggle = [&](float off, float top, std::string_view name, bool on, auto change) {
        button(r, {x + 10 + off, y + top, col, 21}, std::string(name) + (on ? "：开启" : "：关闭"),
               [this, change] { change(); storePreferences(); }, true, on ? Cyan : Muted);
    };
    auto const second = x+15+col;
    if (settingsPage == SettingsPage::Metrics) {
        toggle(0,30,"性能状态栏",prefs.showPing,[this]{ prefs.showPing = !prefs.showPing; });
        button(r,{second,y+30,col,21},prefs.pingRight ? "位置：右上" : "位置：左上",
               [this]{ prefs.pingRight = !prefs.pingRight; storePreferences(); });
        r.text({x+10,y+59,w-20,17},"显示指标",White,1.02f);
        toggle(0,80,"延迟 PING",prefs.latency,[this]{ prefs.latency = !prefs.latency; });
        toggle(col+5,80,"抖动 JIT",prefs.jitter,[this]{ prefs.jitter = !prefs.jitter; });
        toggle(0,107,"帧率 FPS",prefs.fps,[this]{ prefs.fps = !prefs.fps; });
        toggle(col+5,107,"服端 TPS",prefs.tps,[this]{ prefs.tps = !prefs.tps; });
        toggle(0,134,"每刻耗时 MSPT",prefs.mspt,[this]{ prefs.mspt = !prefs.mspt; });
        Rect const sample{x+10,y+167,w-20,69};
        r.drawCard(sample);
        r.text({sample.x+8,sample.y+3,sample.w-16,16},"布局示意",Muted,.85f);
        if (prefs.metricsVisible()) {
            int count = 0;
            std::array<std::string,2> lines;
            auto add = [&](bool enabled, std::string_view label) {
                if (!enabled) return;
                auto& line = lines[count++ / 3];
                if (!line.empty()) line += "   ";
                line += label;
            };
            add(prefs.latency,"49 ms");
            add(prefs.jitter,"JIT 5");
            add(prefs.fps,"FPS 107");
            add(prefs.tps,"TPS 20.00");
            add(prefs.mspt,"MSPT 4.30");
            for (int i=0; i<2; ++i)
                r.text({sample.x+8,sample.y+21+19*i,sample.w-16,18},lines[i],Cyan,.9f,
                       prefs.pingRight ? Align::Right : Align::Left);
        } else r.text(sample,prefs.showPing ? "未选择指标" : "状态栏已关闭",Muted,.9f,Align::Center);
        r.text({x+10,y+244,w-20,18},"关闭总开关会保留已选指标。",Muted,.9f);
        button(r,{x+10,y+278,col,21},"恢复状态栏默认",[this]{
            prefs.showPing = prefs.pingRight = true;
            prefs.latency = prefs.jitter = prefs.fps = prefs.tps = prefs.mspt = true;
            storePreferences();
        });
        button(r,{second,y+278,col,21},"完成",[this]{dismissPreferences();});
        return;
    }
    auto const keys = settingsPage == SettingsPage::Keys;
    auto const effects = settingsPage == SettingsPage::Effects;
    if (settingsPage == SettingsPage::Combat) {
        auto const& c = prefs.combat;
        auto const step = [this](int dir){combatAudio.step(dir);storePreferences();};
        button(r,{x+10,y+32,24,24},"‹",[step]{step(-1);});
        r.text({x+38,y+32,w-76,24},combatAudio.title,White,1.1f,Align::Center);
        button(r,{x+w-34,y+32,24,24},"›",[step]{step(1);});
        r.text({x+10,y+58,w-20,16},combatAudio.status,Muted,.87f,Align::Center);
        button(r,{x+10,y+79,col,21},"打开音效包目录",[this]{combatAudio.openFolder();});
        button(r,{second,y+79,col,21},"重新加载",[this]{combatAudio.reload();});
        toggle(0,110,"战斗音效",c.sound,[this]{prefs.combat.sound=!prefs.combat.sound;});
        auto const volume = [this](int delta) {
            prefs.combat.volume=std::clamp(prefs.combat.volume+delta,0,100);
            storePreferences();
        };
        button(r,{second,y+110,22,21},"−",[volume]{volume(-5);},c.volume>0);
        r.text({second+24,y+110,col-48,21},std::format("音量 {}%",c.volume),White,1,Align::Center);
        button(r,{second+col-22,y+110,22,21},"+",[volume]{volume(5);},c.volume<100);
        toggle(0,137,"命中音效",c.hits,[this]{prefs.combat.hits=!prefs.combat.hits;});
        toggle(col+5,137,"击杀音效",c.kills,[this]{prefs.combat.kills=!prefs.combat.kills;});
        toggle(0,164,"助攻音效",c.assists,[this]{prefs.combat.assists=!prefs.combat.assists;});
        toggle(col+5,164,"伤害数字",c.damage,[this]{prefs.combat.damage=!prefs.combat.damage;});
        toggle(0,191,"得分与文案",c.text,[this]{prefs.combat.text=!prefs.combat.text;});
        toggle(col+5,191,"击杀图标",c.icons,[this]{prefs.combat.icons=!prefs.combat.icons;});
        toggle(0,218,"连续击杀",c.chain,[this]{prefs.combat.chain=!prefs.combat.chain;});
        r.text({second,y+218,col,21},"动效跟随「音效与外观」",Muted,.84f,Align::Center);
        r.text({x+10,y+248,w-20,18},"本地文件夹或 ZIP  ·  修改文件后点击重新加载",Muted,.9f,Align::Center);
        button(r,{x+10,y+278,col,21},"恢复战斗默认",[this]{
            prefs.combat={};combatAudio.selected.clear();combatAudio.reload();storePreferences();
        });
        button(r,{second,y+278,col,21},"完成",[this]{dismissPreferences();});
        return;
    }
    if (keys) {
        constexpr std::array hints{"大厅中打开", "管理五套出战方案", "进入枪匠台改装", "按住查看，松开收起", "战斗中切换投掷物", "战斗或全局界面打开"};
        for (int i = 0; i < Shortcuts::Count; ++i) {
            auto const action = static_cast<Shortcuts::Action>(i);
            auto const active = listening == action;
            float const top = y + 24 + i * 31.f;
            Rect const row{x+10,top,w-20,29};
            r.drawCard(row,active);
            r.text({x+20,top+1,w-153,14},Shortcuts::labels[i],active ? Cyan : White,.98f);
            r.text({x+20,top+15,w-153,12},hints[i],Muted,.78f);
            button(r,{x+w-123,top+2,103,24},active ? "请按新键…" : shortcuts.name(action),
                   [this,action,active] {
                       bindingHint.clear();
                       listening = active ? Shortcuts::Count : action;
                   },true,active ? Amber : Cyan);
        }
         r.text({x+11,y+211,w-22,15},bindingHint.empty()
               ? (listening == Shortcuts::Count ? "点击键位后按新键，Esc 取消。" : "正在等待按键，Esc 取消。")
               : bindingHint, bindingHint.empty() ? Cyan : Amber);
         r.text({x+11,y+227,w-22,14},"支持字母、数字、F1–F12 和数字小键盘。",Muted,.82f);
         r.text({x+11,y+242,w-22,14},"保留 W A S D E Q T Z，Tab 仅用于计分板。",Muted,.82f);
         button(r,{x+10,y+261,col,21},"恢复默认键位",[this] {
            shortcuts = {};
            tab = false;
            selectSettings(SettingsPage::Keys);
            storePreferences();
        });
         button(r,{second,y+261,col,21},"完成",[this]{dismissPreferences();});
        return;
    }
    if (effects) {
        toggle(0,30,"界面音效",style.sound,[this]{style.sound = !style.sound;});
        toggle(col+5,30,"掠过音效",style.hover,[this]{style.hover = !style.hover;});
        auto const volume = [this](int delta){
            style.volume = std::clamp(style.volume+delta,0,100);
            storePreferences();
        };
        button(r,{x+10,y+57,22,21},"−",[volume]{volume(-5);},style.volume>0);
        r.text({x+34,y+57,col-48,21},std::format("音量 {}%",style.volume),White,1,Align::Center);
        button(r,{x+col-12,y+57,22,21},"+",[volume]{volume(5);},style.volume<100);
        button(r,{second,y+57,col,21},style.motion==2?"动效：完整":style.motion?"动效：精简":"动效：关闭",
               [this]{style.motion=(style.motion+2)%3;storePreferences();});
        toggle(0,87,"皮肤头像",style.avatar,[this]{style.avatar=!style.avatar;face={};avatarDue={};});
        toggle(col+5,87,"头部外层",style.outer,[this]{style.outer=!style.outer;face={};avatarDue={};});
        Rect const preview{x+10,y+125,w-20,135};
        r.drawCard(preview);
        Rect const portrait{preview.x+14,preview.y+22,91,91};
        r.fill(portrait, Back);
        if (!style.avatar || !face.draw(r,portrait)) shellAvatar(r,portrait);
        auto const left = preview.x+119;
        auto const width = preview.w-127;
        r.text({left,preview.y+31,width,21},face.side && style.avatar ? "当前皮肤" : "默认头像",White,1.14f);
        r.text({left,preview.y+59,width,18},"仅在本机显示",Muted,.90f);
        r.text({left,preview.y+79,width,18},"离服时清除头像缓存",Muted,.90f);
        button(r,{x+10,y+278,col,21},"恢复外观和音效",[this]{style={};avatarDue={};storePreferences();});
        button(r,{second,y+278,col,21},"完成",[this]{dismissPreferences();});
        return;
    }
    toggle(0, 30, "网络与性能", prefs.showPing, [this] { prefs.showPing = !prefs.showPing; });
    button(r, {x + 15 + col, y + 30, col, 21}, prefs.pingRight ? "状态栏位置：右上" : "状态栏位置：左上",
           [this] { prefs.pingRight = !prefs.pingRight; storePreferences(); });
    toggle(0, 56, "结算自动展开", reportsAutoOpen, [this] { reportsAutoOpen = !reportsAutoOpen; });
    toggle(col + 5, 56, "界面显示战况", prefs.overlayWithModal, [this] { prefs.overlayWithModal = !prefs.overlayWithModal; });
    toggle(0, 82, "布局预览", hudPreview, [this] { hudPreview = !hudPreview; });
    auto const right = x + 15 + col;
    r.fill({right, y + 82, col, 21}, Back);
    const auto tune = [this](float dx) { hudScale = std::clamp(hudScale + dx, .65f, 1.30f); storePreferences(); };
    button(r, {right, y + 82, 21, 21}, "−", [tune] { tune(-.05f); }, hudScale > .651f);
    r.text({right + 24, y + 82, col - 48, 21}, std::format("缩放 {}%", std::lround(hudScale * 100.f)), White, .92f, Align::Center);
    button(r, {right + col - 21, y + 82, 21, 21}, "+", [tune] { tune(.05f); }, hudScale < 1.299f);
    toggle(0, 108, "战术罗盘", prefs.compass, [this] { prefs.compass = !prefs.compass; });
    constexpr std::array layouts{"A  罗盘置顶", "B  比分优先", "C  两翼比分"};
    auto const stepLayout = [this](int step) {
        prefs.compassLayout = (prefs.compassLayout + step + 3) % 3;
        storePreferences();
    };
    button(r, {right, y+108, 21, 21}, "‹", [stepLayout]{ stepLayout(-1); }, prefs.compass);
    r.text({right+22, y+108, col-44, 21}, layouts[prefs.compassLayout], prefs.compass ? Cyan : Muted, .94f, Align::Center);
    button(r, {right+col-21, y+108, 21, 21}, "›", [stepLayout]{ stepLayout(1); }, prefs.compass);
    Rect preview{x+10, y+134, w-20, 44};
    r.drawCard(preview);
    if (hudPreview) {
        auto const mid = preview.x+preview.w*.5f;
        bool const split = prefs.compass && prefs.compassLayout == 2;
        bool const above = prefs.compass && prefs.compassLayout == 0;
        float const z = std::min({hudScale, 1.f, (preview.w-86.f)/200.f});
        float const wide = 52*z, pad = (split ? 48.f : 14.f)*z;
        float const top = preview.y+(above ? 15.f : 2.f);
        r.artwork({mid-pad-wide,top,wide,14},"score_teal.png");
        r.artwork({mid+pad,top,wide,14},"score_orange.png");
        r.text({mid-pad-wide,top,wide,14},"12",White,z,Align::Center);
        r.text({mid+pad,top,wide,14},"9",White,z,Align::Center);
        if (!split) r.text({mid-pad,top,2*pad,14},"50",White,z,Align::Center);
        r.text({mid-44,top+13,88,13},split ? "50  ·  06:42" : "06:42",Muted,.8f*z,Align::Center);
        if (prefs.compass)
            r.text({mid-55,preview.y+(split || above ? 2.f : 28.f),110,13},"北  |  025°  |  东北",Amber,.8f*z,Align::Center);
        if (prefs.metricsVisible()) {
            auto const px = prefs.pingRight ? preview.x+preview.w-39 : preview.x+3;
            r.text({px,preview.y+4,36,13},prefs.latency ? "32 ms" : prefs.jitter ? "JIT 5" : prefs.fps ? "FPS 107" : prefs.tps ? "TPS" : "MSPT",Green,.8f,Align::Center);
        }
        r.text({preview.x+4,preview.y+26,47,14},"示意",Muted,.8f);
    } else r.text(preview,"布局预览已关闭",Muted,.88f,Align::Center);
    r.fill({x + 10, y + 182, w - 20, 1}, Line);
    r.text({x + 10, y + 186, w - 20, 16}, "地图封面与隐私", White, 1.01f);
    button(r, {x + 10, y + 206, col, 21}, remoteCoversAllowed ? "加载外链：开启" : "加载外链：关闭", [this] {
        if (remoteCoversAllowed) allowRemoteCovers(false);
        else openCoverConsent();
    }, true, remoteCoversAllowed ? Cyan : Muted);
    button(r, {right, y + 206, col, 21}, httpCoversAllowed ? "明文 HTTP：开启" : "明文 HTTP：关闭", [this] {
        httpCoversAllowed = !httpCoversAllowed;
        remoteCoversDecided = true;
        coverPrivacyInvalid = false;
        applyCoverPreferences();
        storePreferences();
    }, remoteCoversAllowed, httpCoversAllowed ? Amber : Muted);
    r.text({x + 10, y + 228, w - 20, 15}, "HTTPS 默认开启。客户端直连图床，图床可见你的 IP。", Muted, .88f);
    r.text({x + 10, y + 243, w - 20, 15}, "可关闭外链，不影响本地封面；明文 HTTP 可能被篡改。", Muted, .88f);
    if (coverPrivacyInvalid)
        r.text({x + 11, y + 259, w - 22, 15}, "未能识别封面隐私设置，已关闭外链；请重新选择。", Amber, .88f);
    button(r, {x + 10, y + 278, col, 21}, "恢复默认", [this] {
        style = {};
        shortcuts = {};
        tab = false;
        avatarDue = {};
        prefs = HudPreferences{};
        combatAudio.selected.clear();
        combatAudio.reload();
        hudScale = 1.f;
        hudPreview = reportsAutoOpen = true;
        setCoverPreferences({});
        coverCacheMiB = bedrockops::covers::kDefaultDiskBudgetMiB; // The next enable applies the saved budget.
        applyCoverPreferences();
        storePreferences();
    });
    button(r, {right, y + 278, col, 21}, "完成", [this] { dismissPreferences(); });
}
