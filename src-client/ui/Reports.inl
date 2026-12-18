namespace {
std::string reportMatchId(Json const& data) {
    auto const n = integer<std::int64_t>(data, "matchId");
    return n > 0 ? std::to_string(n) : std::string{};
}
std::int64_t reportParseId(std::string_view value) {
    if (value.empty()) return 0;
    std::int64_t n = 0;
    auto const [p, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
    return p == value.data() + value.size() && ec == std::errc{} && n > 0 ? n : 0;
}
std::string reportMap(Json const& v) {
    auto name = str(v, "mapName");
    return name.empty() ? "未知地图" : name;
}
std::string_view reportMode(std::string_view mode) { return mode.empty() ? "全部模式" : modeLabel(mode); }
std::string_view reportModeIcon(std::string_view mode) {
    if (mode == "dom") return "mode_dom.png";
    if (mode == "snd") return "mode_snd.png";
    if (mode == "ffa") return "mode_ffa.png";
    return "mode_td.png";
}
struct ReportResult {
    std::string_view label;
    Color color;
};
ReportResult reportResult(Json const& v, bool history = false) {
    auto const result = str(v, "result");
    if (history && result != "aborted" && boolean(v, "completed") && !boolean(v, "ranked", true))
        return {"练习", Muted};
    if (result == "win") return {"胜利", Cyan};
    if (result == "loss") return {"战败", Red};
    if (result == "draw") return {"平局", Amber};
    if (result == "aborted") return {"已中止", Amber};
    return {"未记录", Muted};
}
std::string reportTime(Json const& v, char const* key, bool full = false) {
    auto const timestamp = integer<std::int64_t>(v, key);
    if (timestamp <= 0) return "—";
    std::time_t const when = static_cast<std::time_t>(timestamp);
    std::tm local{};
    if (::localtime_s(&local, &when) != 0) return "—";
    if (full) return std::format("{:04}/{:02}/{:02} {:02}:{:02}", local.tm_year + 1900, local.tm_mon + 1,
                                 local.tm_mday, local.tm_hour, local.tm_min);
    return std::format("{:02}/{:02} {:02}:{:02}", local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min);
}
std::string reportDuration(Json const& v) {
    auto const seconds = integer<std::int64_t>(v, "durationSeconds", -1);
    return seconds < 0 ? std::string("—") : std::format("{:02}:{:02}", seconds / 60, seconds % 60);
}
std::string reportScore(Json const& v) {
    if (str(v, "mode") == "ffa") {
        auto const place = integer(v, "place", integer(field(v, "self"), "place"));
        auto const total = integer(v, "playerCount", static_cast<int>(list(v, "players").size()));
        if (place > 0) return total >= place ? std::format("第 {} / {} 名", place, total) : std::format("第 {} 名", place);
        return field(v, "soloScore").is_number_integer() ? std::format("最高 {} 分", count(v, "soloScore")) : "—";
    }
    if (!field(v, "blueScore").is_number_integer() || !field(v, "redScore").is_number_integer()) return "—";
    return std::format("{} : {}", count(v, "blueScore"), count(v, "redScore"));
}
std::string reportKda(Json const& v) {
    return std::format("{} / {} / {}", count(v, "kills"), count(v, "deaths"), count(v, "assists"));
}
std::string reportRatio(Json const& v) {
    auto const kills = integer<std::int64_t>(v, "kills"), deaths = integer<std::int64_t>(v, "deaths");
    auto const kd = field(v, "kd").is_number() ? static_cast<double>(real(v, "kd"))
                                              : static_cast<double>(kills) / static_cast<double>(std::max<std::int64_t>(1, deaths));
    return std::format("{:.2f}", kd);
}
std::string reportPercent(Json const& v, std::string_view key) {
    return field(v, key).is_number() ? std::format("{:.1f}%", 100.f * real(v, key)) : "—";
}
std::string reportReason(Json const& v) {
    auto const reason = str(v, "reason");
    auto const key = str(v, "reasonKey");
    if (key.find("forfeit") != std::string::npos) return "因队伍全员离场判定胜负";
    if (key.find("target_score") != std::string::npos || key.find("score_limit") != std::string::npos)
        return "达到目标分数";
    if (key.find("time_limit") != std::string::npos || key.find("time_expired") != std::string::npos) return "比赛时间结束";
    if (!reason.empty()) return reason;
    return str(v, "result") == "aborted" ? "比赛中止" : "未记录结束原因";
}
std::string_view reportTeam(std::string_view team) {
    if (team == "blue") return "蓝队";
    if (team == "red") return "红队";
    return "个人赛";
}
std::string_view reportCurrency(std::string_view currency) {
    return currency == "kill_points" ? "击杀点" : currency == "arena_coins" ? "竞技币" : "其他";
}
std::string reportAmount(Json const& v, std::string_view key) {
    return field(v, key).is_number_integer() ? formatAmount(integer<std::int64_t>(v, key)) : "—";
}
std::string reportSigned(Json const& v, std::string_view key) {
    if (!field(v, key).is_number_integer()) return "—";
    auto const amount = integer<std::int64_t>(v, key);
    return (amount >= 0 ? "+" : "") + formatAmount(amount);
}
std::string_view reportReceiptStatus(Json const& v) {
    auto const kind = str(v, "status");
    if (kind == "credited") return "已到账";
    if (kind == "ineligible") return "不计奖励";
    if (kind == "failed" || kind == "error") return "发放失败";
    return "无收益回执";
}
std::string_view reportReceiptReason(Json const& v) {
    auto const reason = str(v, "reason");
    if (reason == "private" || reason == "practice" || reason == "unranked") return "练习或私密对局不计奖励。";
    if (reason == "aborted") return "比赛中止，不发放奖励。";
    if (reason == "left" || reason == "departed") return "提前离场，不计完赛奖励。";
    if (reason == "daily_cap") return "已达当日竞技币上限。";
    if (reason == "no_effective_kills" || reason == "no_reward") return "无符合条件的奖励。";
    if (reason == "storage_failed" || reason == "reward_failed" || str(v, "status") == "failed")
        return "服务端未能确认奖励入账，请核对流水。";
    if (str(v, "status") == "ineligible") return "未达到本场奖励条件。";
    return "旧记录或服务端尚无可用回执。";
}
std::string reportRewardLine(Json const& v) {
    auto const currency = str(v, "currency");
    auto const kind = str(v, "kind");
    std::string label;
    if (kind == "kills") label = std::format("有效击杀 {} × {}", count(v, "count"), count(v, "rate"));
    else if (kind == "double_kill_points") label = "双倍击杀点加成";
    else if (kind == "finish") label = "完赛";
    else if (kind == "win") label = "胜利";
    else if (kind == "headshots") label = std::format("有效爆头 {} × {}", count(v, "count"), count(v, "rate"));
    else if (kind == "daily_cap") label = "超过当日额度 · 未发放";
    else label = "其他调整";
    return std::format("{} · {}", reportCurrency(currency), label);
}
std::string_view reportError(std::string_view reason) {
    if (reason == "timeout") return "服务端未响应，请重试。";
    if (reason == "rate_limited") return "查询太频繁，请稍后重试。";
    if (reason == "lobby_only") return "请回到全局大厅后查看。";
    if (reason == "not_found" || reason == "report_not_found") return "没有找到这场对局的个人报告。";
    return "暂时无法加载，请重试。";
}
constexpr float ReportBodyText = .95f;

float reportLine(UiRenderer const& r, float size = ReportBodyText) {
    return std::max(13.f, r.textLineHeight(size));
}

// For a two-line row, allocate two actual line boxes; both baselines stay readable.
std::pair<Rect, Rect> reportTwoLines(UiRenderer const& r, Rect a, float upperSize = 1.f) {
    auto const lowerH = reportLine(r);
    auto const upperH = std::max(0.f, std::min(reportLine(r, upperSize), a.h - lowerH));
    auto const top = a.y + std::max(0.f, (a.h - upperH - lowerH) * .5f);
    return {{a.x, top, a.w, upperH}, {a.x, top + upperH, a.w, lowerH}};
}

void reportPanel(UiRenderer& r, Rect a) {
    r.fill(a, Line);
    r.fill(a.inset(.6f), Panel);
}
void reportTitle(UiRenderer& r, Rect a, std::string_view label) {
    r.fill({a.x, a.y + a.h * .2f, 2.4f, a.h * .6f}, Cyan);
    r.text({a.x + 8, a.y, a.w - 8, a.h}, label, White, 1.24f);
}
void reportHeader(UiRenderer& r, Rect box, std::string_view title, std::string_view aside = {}, Color tint = White) {
    r.text({box.x + 7, box.y, box.w * .51f - 7, box.h}, title, tint);
    r.text({box.x + box.w * .51f, box.y, box.w * .49f - 7, box.h}, aside, Muted, ReportBodyText, Align::Right);
    r.fill({box.x + 1, box.y + box.h - .6f, box.w - 2, .6f}, Line);
}
void reportStats(UiRenderer& r, Rect box, std::initializer_list<std::pair<std::string_view, std::string>> values) {
    if (values.size() == 0 || box.w <= 0 || box.h <= 0) return;
    auto const w = box.w / static_cast<float>(values.size());
    auto x = box.x;
    auto const statSize = box.h >= reportLine(r, 1.24f) + reportLine(r) ? 1.24f : 1.f;
    for (auto const& [label, value] : values) {
        r.fill({x + 3, box.y + 2, 1, std::max(0.f, box.h - 4)}, Line);
        if (box.h >= reportLine(r, statSize) + reportLine(r)) {
            auto const [top, detail] = reportTwoLines(r, {x + 6, box.y, w - 8, box.h}, statSize);
            r.text(top, value, White, statSize);
            r.text(detail, label, Muted, ReportBodyText);
        } else {
            auto const labelW = (w - 8) * .58f;
            r.text({x + 6, box.y, labelW, box.h}, label, Muted, ReportBodyText);
            r.text({x + 6 + labelW, box.y, w - 8 - labelW, box.h}, value, White, ReportBodyText, Align::Right);
        }
        x += w;
    }
}
void reportTrend(UiRenderer& r, Rect box, Json const& career) {
    auto const& trend = list(career, "trend");
    auto const n = std::min<std::size_t>(10, trend.size());
    r.text({box.x + 7, box.y, std::min(62.f, box.w * .36f), box.h}, "近期走势", Muted, ReportBodyText);
    if (!n) {
        r.text({box.x + box.w * .38f, box.y, box.w * .60f, box.h}, "无计入战绩的对局", Muted, ReportBodyText);
        return;
    }
    auto const cellW = std::min(18.f, box.w * .62f / static_cast<float>(n));
    for (std::size_t i = 0; i < n; ++i) {
        auto const& match = trend[trend.size() - n + i];
        auto const result = reportResult(match);
        auto const mode = str(match, "result");
        auto const x = box.x + std::min(67.f, box.w * .38f) + static_cast<float>(i) * cellW;
        Rect const tile{x, box.y, cellW - 2, box.h};
        r.fill(tile, {result.color.r * .19f, result.color.g * .19f, result.color.b * .19f, 1});
        r.text(tile, mode == "win" ? "胜" : mode == "loss" ? "负" : mode == "draw" ? "平" : "–", result.color, ReportBodyText, Align::Center);
    }
}
} // namespace

void ClientUiHost::Impl::resetReports() {
    closeReports();
    reportRequests.clear();
    reportHistoryMode.clear(); reportHistoryResult.clear(); reportHistoryMap.clear();
    reportLedgerMatch.clear(); reportLedgerMatchLabel.clear(); reportLedgerCurrency.clear(); reportLedgerDirection.clear();
    reportBoardMode.clear(); reportBoardMetric = "kills";
    reportHistoryPage = reportLedgerPage = 1;
    reportHistoryPeriod = 0; reportHistoryFrom = 0;
    reportMaps = Json::array();
    reportsSeenSettlement = 0;
    reportsSettlementRoom.clear();
    reportsSettlementView = SettlementView::Hidden;
}

void ClientUiHost::Impl::closeReports() {
    reportsPage.reset();
    reportsBack.reset();
    reportImmediate = {};
    reportLedgerDetail = {};
    reportLedgerListOffset = 0;
    reportSendError.clear();
    reportsBoard = false;
}

Json const& ClientUiHost::Impl::reportsAnswer(ClientSnapshot const& s, std::string_view kind) const {
    static Json const empty;
    auto const id = reportRequests.find(kind);
    auto const it = s.playerCenter.find(kind);
    if (id == reportRequests.end() || it == s.playerCenter.end() || id->second != it->second.requestId ||
        !it->second.payload) return empty;
    return *it->second.payload;
}

Json const& ClientUiHost::Impl::reportsOverview(ClientSnapshot const& s) const { return reportsAnswer(s, "overview"); }

void ClientUiHost::Impl::requestReports(std::string_view kind, Json filters) {
    if (auto id = session.requestPlayerCenter(kind, std::move(filters))) {
        reportRequests.insert_or_assign(std::string(kind), std::move(*id));
        reportSendError.clear();
    } else {
        if (auto const it = reportRequests.find(kind); it != reportRequests.end()) reportRequests.erase(it);
        reportSendError = "请回到全局大厅后查看。";
    }
}

void ClientUiHost::Impl::requestReportsOverview() {
    auto const snap = session.snapshot();
    // A server screen revision can open the player center on the first frame of a new session.
    if (reportsEpoch != snap->connectionEpoch) { resetReports(); reportsEpoch = snap->connectionEpoch; }
    if (!snap->hud.roomCode.empty() || !str(snap->waiting, "roomId").empty()) return;
    auto const it = snap->playerCenter.find("overview");
    if (it != snap->playerCenter.end() && !it->second.payload) return;
    requestReports("overview");
}

void ClientUiHost::Impl::openReports(ReportPage page) {
    auto const s = session.snapshot();
    if (!s->accepted || isInActiveMatch(*s) || !s->hud.roomCode.empty() || !str(s->waiting, "roomId").empty()) return;
    if (screen != Screen::PlayerHub) setScreen(Screen::PlayerHub, false);
    reportsPage = page;
    if (page != ReportPage::Report) { reportsBack.reset(); reportImmediate = {}; }
    listOffset = listLimit = 0;
    requestReportsPage();
}

void ClientUiHost::Impl::openMatchReport(std::string matchId) {
    if (reportParseId(matchId) <= 0) return;
    auto const s = session.snapshot();
    if (!s->accepted || isInActiveMatch(*s) || !s->hud.roomCode.empty() || !str(s->waiting, "roomId").empty()) return;
    if (screen != Screen::PlayerHub) setScreen(Screen::PlayerHub, false);
    if (reportsPage != ReportPage::Report) reportsBack = reportsPage;
    reportsPage = ReportPage::Report;
    reportImmediate = {};
    reportId = std::move(matchId);
    reportsBoard = false;
    listOffset = listLimit = 0;
    requestReportsPage();
}

bool ClientUiHost::Impl::hasLastMatchReport() const {
    auto const s = session.snapshot();
    auto const& recent = list(reportsOverview(*s), "recent");
    return (!recent.empty() && !reportMatchId(recent.front()).empty()) ||
           (s->settlement.payload && s->settlement.returnedToLobby != ClientClock::time_point{});
}

void ClientUiHost::Impl::openLastMatchReport() {
    auto const s = session.snapshot();
    if (!s->accepted || isInActiveMatch(*s) || !s->hud.roomCode.empty() || !str(s->waiting, "roomId").empty()) return;
    auto const& recent = list(reportsOverview(*s), "recent");
    auto id = recent.empty() ? std::string{} : reportMatchId(recent.front());
    if (s->settlement.payload && s->settlement.returnedToLobby != ClientClock::time_point{}) {
        auto const& live = field(*s->settlement.payload, "report");
        auto const cachedId = reportMatchId(live);
        // The persisted overview owns normal ordering; a newer failed write may only exist in this session.
        if (!cachedId.empty() && (id.empty() || cachedId == id ||
            integer<std::int64_t>(live, "endedAt") > integer<std::int64_t>(recent.front(), "endedAt"))) {
            if (screen != Screen::PlayerHub) setScreen(Screen::PlayerHub, false);
            reportsBack = reportsPage;
            reportsPage = ReportPage::Report;
            reportId = cachedId;
            reportImmediate = live;
            reportsBoard = false;
            listOffset = listLimit = 0;
            return;
        }
    }
    if (!id.empty()) openMatchReport(std::move(id));
}

void ClientUiHost::Impl::requestReportsPage() {
    if (!reportsPage) return;
    reportLedgerDetail = {};
    reportLedgerListOffset = 0;
    listOffset = listLimit = 0;
    switch (*reportsPage) {
    case ReportPage::Career: requestReports("career"); break;
    case ReportPage::History: {
        Json filters{{"page", reportHistoryPage}};
        if (!reportHistoryMode.empty()) filters["mode"] = reportHistoryMode;
        if (!reportHistoryResult.empty()) filters["result"] = reportHistoryResult;
        if (!reportHistoryMap.empty()) filters["map"] = reportHistoryMap;
        if (reportHistoryFrom > 0) filters["from"] = reportHistoryFrom;
        requestReports("history", std::move(filters));
        break;
    }
    case ReportPage::Report:
        requestReports("report", {{"matchId", reportParseId(reportId)}});
        break;
    case ReportPage::Ledger: {
        Json filters{{"page", reportLedgerPage}};
        if (!reportLedgerCurrency.empty()) filters["currency"] = reportLedgerCurrency;
        if (!reportLedgerDirection.empty()) filters["direction"] = reportLedgerDirection;
        if (!reportLedgerMatch.empty()) filters["matchId"] = reportParseId(reportLedgerMatch);
        requestReports("ledger", std::move(filters));
        break;
    }
    case ReportPage::Leaderboard: {
        Json filters{{"metric", reportBoardMetric}};
        if (!reportBoardMode.empty()) filters["mode"] = reportBoardMode;
        requestReports("leaderboard", std::move(filters));
        break;
    }
    }
}

void ClientUiHost::Impl::syncReports(ClientSnapshot const& s) {
    if (reportsEpoch != s.connectionEpoch) { resetReports(); reportsEpoch = s.connectionEpoch; }
    if (!s.accepted) return;
    if (auto const& maps = field(reportsAnswer(s, "history"), "maps"); maps.is_array()) reportMaps = maps;
    if (!s.settlement.payload) { reportsSettlementView = SettlementView::Hidden; return; }
    auto const id = integer<std::int64_t>(*s.settlement.payload, "matchId");
    auto room = str(*s.settlement.payload, "roomCode");
    if (id != reportsSeenSettlement || room != reportsSettlementRoom) {
        reportsSeenSettlement = id;
        reportsSettlementRoom = std::move(room);
        reportsSettlementView = SettlementView::Summary;
        reportsBoard = false;
        tab = false;
        listOffset = listLimit = 0;
    }
    auto const returned = s.settlement.returnedToLobby != ClientClock::time_point{};
    if (!returned) return;
    auto const autoExpand = reportsSettlementView == SettlementView::Report ||
                           (reportsSettlementView == SettlementView::Summary && reportsAutoOpen);
    reportsSettlementView = SettlementView::Hidden; // exactly once, including skipped/replaced room states
    if (!autoExpand || isInActiveMatch(s) || !s.hud.roomCode.empty() || !str(s.waiting, "roomId").empty() ||
        (screen != Screen::CloseAll && screen != Screen::PlayerHub)) return;
    auto const showBoard = reportsBoard;
    setScreen(Screen::PlayerHub, true); // Refresh room list, real wallet and the player-center overview once.
    reportsPage = ReportPage::Report;
    reportImmediate = field(*s.settlement.payload, "report");
    reportId = reportMatchId(reportImmediate); // store ID may differ from the authenticated HUD correlation
    reportsBoard = showBoard;
}

bool ClientUiHost::Impl::settlementVisible() const {
    return reportsSettlementView == SettlementView::Summary || reportsSettlementView == SettlementView::Report;
}

bool ClientUiHost::Impl::dismissSettlement() {
    if (!settlementVisible()) return false;
    reportsSettlementView = SettlementView::Skipped;
    listOffset = listLimit = 0;
    tab = false;
    targets.clear();
    return true;
}

void ClientUiHost::Impl::drawReports(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    if (!reportsPage) return;
    auto const page = *reportsPage;
    std::string_view key;
    switch (page) {
    case ReportPage::Career: key = "career"; break;
    case ReportPage::History: key = "history"; break;
    case ReportPage::Report: key = "report"; break;
    case ReportPage::Ledger: key = "ledger"; break;
    case ReportPage::Leaderboard: key = "leaderboard"; break;
    }
    if (a.w < 90 || a.h < 65) return;
    auto const headerH = std::clamp(a.h * .07f, 16.f, 24.f);
    auto const shortcut = Rect{a.x + a.w - 80.f, a.y, 80, headerH};
    if (page == ReportPage::Ledger && reportLedgerDetail.is_object()) {
        button(r, shortcut, "‹ 返回流水", [this] { closeLedgerDetail(); });
        a.y += headerH + 3; a.h -= headerH + 3;
        drawLedgerDetail(r, a);
        return;
    }
    if (page == ReportPage::Report) {
        auto const source = reportsBack == ReportPage::History ? "对局记录" : reportsBack == ReportPage::Career ? "生涯战绩"
                          : reportsBack == ReportPage::Ledger ? "收支流水" : "行动总览";
        r.text({a.x + 2, a.y, a.w - shortcut.w - 6, headerH}, std::format("{}  ›  战后报告", source), Muted, ReportBodyText);
        button(r, shortcut, std::format("‹ 返回{}", source), [this] {
            if (reportsBack) openReports(*reportsBack); else closeReports();
        });
    }
    else if (page == ReportPage::History) button(r, shortcut, "收支流水 ›", [this] {
        reportLedgerMatch.clear(); reportLedgerMatchLabel.clear(); openReports(ReportPage::Ledger);
    });
    else button(r, shortcut, "对局记录 ›", [this] { openReports(ReportPage::History); });
    auto const& answer = reportsAnswer(s, key);
    if (page == ReportPage::Leaderboard && integer(answer, "minimumMatches") > 0) {
        r.text({a.x, a.y, std::max(0.f, a.w - shortcut.w - 6), headerH},
               std::format("至少完成 {} 场有效对局", integer(answer, "minimumMatches")), Muted, ReportBodyText);
    }
    a.y += headerH + 3; a.h -= headerH + 3;
    if (page == ReportPage::Report && reportImmediate.is_object() && reportMatchId(reportImmediate) == reportId) {
        drawMatchReport(r, a, reportImmediate, false);
        return;
    }
    if (!boolean(answer, "ok")) {
        auto const failed = answer.is_object() || !reportSendError.empty();
        auto const status = !reportSendError.empty() ? std::string_view(reportSendError)
                           : failed ? reportError(str(answer, "error")) : "正在读取服务端记录…";
        r.text({a.x, a.y, a.w, a.h * .82f}, status, failed ? Amber : Muted, ReportBodyText, Align::Center);
        if (failed) button(r, {a.x + a.w * .5f - 33, a.y + a.h * .58f, 66, 18}, "重新加载", [this] { requestReportsPage(); });
        return;
    }
    switch (page) {
    case ReportPage::Career: drawCareerReport(r, a, field(answer, "career")); break;
    case ReportPage::History: drawHistoryReport(r, a, answer); break;
    case ReportPage::Report: drawMatchReport(r, a, field(answer, "report"), false); break;
    case ReportPage::Ledger: drawLedgerReport(r, a, answer); break;
    case ReportPage::Leaderboard: drawLeaderboardReport(r, a, answer); break;
    }
}

void ClientUiHost::Impl::openReportsLedger(std::string_view currency) {
    reportLedgerCurrency = currency == "kill_points" || currency == "arena_coins" ? std::string(currency) : "";
    reportLedgerDirection.clear(); reportLedgerMatch.clear(); reportLedgerMatchLabel.clear(); reportLedgerPage = 1;
    openReports(ReportPage::Ledger);
}

void ClientUiHost::Impl::drawCareerReport(UiRenderer& r, Rect a, Json const& career) {
    auto const gap = std::clamp(a.w * .016f, 3.f, 10.f);
    auto const lineH = reportLine(r);
    auto const bar = std::max(19.f, lineH);
    auto const statH = reportLine(r, 1.24f) + lineH + 4.f;
    auto const trendH = lineH + 2.f;
    auto const overviewH = std::max(bar + statH + trendH + lineH + 2.f, std::min(a.h * .36f, 126.f));
    Rect const overview{a.x, a.y, a.w, overviewH};
    reportPanel(r, overview);
    reportHeader(r, {a.x, a.y, a.w, bar}, "个人数据", "仅统计符合规则的比赛");
    reportStats(r, {a.x + 4, a.y + bar, a.w - 8, statH}, {{"总场次", count(career, "matches")},
        {"胜率", reportPercent(career, "winRate")}, {"击杀死亡比", reportRatio(career)},
        {"爆头率", reportPercent(career, "headshotRate")}, {"最长连杀", count(career, "longestStreak")}});
    reportTrend(r, {a.x, a.y + bar + statH, a.w, trendH}, career);
    auto const line = std::format("击杀 {}   死亡 {}   助攻 {}   爆头 {}   胜/负/平 {}/{}/{}   全场最佳 {}",
        count(career, "kills"), count(career, "deaths"), count(career, "assists"), count(career, "headshots"),
        reportAmount(career, "wins"), reportAmount(career, "losses"), reportAmount(career, "draws"), reportAmount(career, "mvpCount"));
    r.text({a.x + 7, a.y + bar + statH + trendH, a.w - 14, overviewH - bar - statH - trendH}, line, Muted, ReportBodyText);
    auto const h = a.h - overviewH - gap;
    if (h < 30) return;
    auto const half = (a.w - gap) * .5f;
    Rect const modes{a.x, a.y + overviewH + gap, half, h};
    Rect const best{a.x + half + gap, modes.y, half, h};
    reportPanel(r, modes);
    reportPanel(r, best);
    auto const head = std::max(lineH, std::clamp(h * .19f, 16.f, 27.f));
    reportHeader(r, {modes.x, modes.y, modes.w, head}, "按模式查看");
    reportHeader(r, {best.x, best.y, best.w, head}, "个人最佳表现",
                 boolean(career, "bestTrackedOnly") ? "仅已记录的场次" : "");
    auto const step = std::min(39.f, (h - head - 2) / 4.f);
    auto const& byMode = field(career, "byMode");
    constexpr std::string_view modeKeys[]{"tdm", "dom", "snd", "ffa"};
    for (int i = 0; i < 4; ++i) {
        auto const mode = modeKeys[i];
        auto const& v = field(byMode, mode);
        Rect box{modes.x + 3, modes.y + head + i * step, modes.w - 6, step - 1};
        button(box, [this, mode] { reportHistoryMode = mode; reportHistoryResult.clear(); reportHistoryMap.clear();
            reportHistoryPeriod = 0; reportHistoryFrom = 0; reportHistoryPage = 1; openReports(ReportPage::History); }, true, [&] {
            r.drawCard(box, box.contains(r.mouse));
            auto const detail = box.w > 175.f ? std::format("{} 场 · {} 胜 · 击杀死亡比 {} ›", count(v, "matches"), count(v, "wins"), reportRatio(v))
                : std::format("{} 场 · {} 胜 ›", count(v, "matches"), count(v, "wins"));
            if (box.w < 186.f && box.h >= 2 * lineH) {
                auto const [first, second] = reportTwoLines(r, {box.x + 6, box.y, box.w - 12, box.h});
                r.text(first, reportMode(mode));
                r.text(second, detail, Muted, ReportBodyText);
            } else {
                auto const markW = box.w >= 158.f ? 18.f : 5.f;
                auto const split = std::max(54.f, box.w * .40f);
                if (markW > 5.f) r.icon({box.x + 2, box.y + 2, 14, box.h - 4}, reportModeIcon(mode), Cyan, {}, true);
                r.text({box.x + markW, box.y, split - markW - 2, box.h}, reportMode(mode));
                r.text({box.x + split, box.y, box.w - split - 5, box.h}, detail, Muted, ReportBodyText, Align::Right);
            }
        });
    }
    auto const& records = field(career, "best");
    constexpr std::pair<std::string_view, std::string_view> bestKeys[]{
        {"单局击杀", "kills"}, {"单局爆头", "headshots"}, {"最长连杀", "longestStreak"}};
    for (int i = 0; i < 3; ++i) {
        auto const& [label, key] = bestKeys[i];
        auto const& record = field(records, key);
        auto const id = reportMatchId(record);
        Rect box{best.x + 3, best.y + head + i * step, best.w - 6, step - 1};
        button(box, [this, id] { openMatchReport(id); }, !id.empty(), [&] {
            r.drawCard(box, !id.empty() && box.contains(r.mouse));
            r.text({box.x + 4, box.y, box.w * .41f, box.h}, label);
            r.text({box.x + box.w * .41f, box.y, box.w * .20f, box.h}, reportAmount(record, "value"), Amber, 1.10f, Align::Center);
            if (!id.empty()) r.text({box.x + box.w * .60f, box.y, box.w * .39f - 4, box.h}, reportMap(record) + " ›",
                                    Muted, ReportBodyText, Align::Right);
        });
    }
    // This fourth slot already aligns with the last mode row. It is a read-only summary, not a match link.
    auto const totalSeconds = integer<std::int64_t>(career, "durationSeconds", -1);
    auto const trackedSeconds = integer<std::int64_t>(career, "trackedDurationSeconds", -1);
    auto const seconds = totalSeconds >= 0 ? totalSeconds : trackedSeconds;
    auto const duration = seconds >= 0 ? std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
                                       : std::string("—");
    auto const kda = field(career, "kda").is_number() ? std::format("{:.2f}", real(career, "kda")) : "—";
    bool const partial = totalSeconds < 0 && trackedSeconds >= 0;
    Rect const summary{best.x + 3, best.y + head + 3 * step, best.w - 6, step - 1};
    auto const xMid = summary.x + summary.w * .44f;
    r.fill({summary.x, summary.y, summary.w, .6f}, Line);
    r.fill({xMid, summary.y + 2, .6f, std::max(0.f, summary.h - 4)}, Line);
    Rect const kdaBox{summary.x + 3, summary.y + 1, xMid - summary.x - 6, summary.h - 1};
    Rect const timeBox{xMid + 4, summary.y + 1, summary.x + summary.w - xMid - 7, summary.h - 1};
    auto const durationLabel = partial ? "已记录时长" : "累计对局时长";
    const auto drawSummary = [&](Rect box, std::string_view label, std::string const& value, Color valueColor) {
        if (box.h >= reportLine(r, 1.05f) + lineH) {
            auto const [first, second] = reportTwoLines(r, box, 1.05f);
            r.text(first, value, valueColor, 1.05f);
            r.text(second, label, Muted, ReportBodyText);
        } else {
            auto const labelW = box.w * .50f;
            r.text({box.x, box.y, labelW, box.h}, label, Muted, ReportBodyText);
            r.text({box.x + labelW, box.y, box.w - labelW, box.h}, value, valueColor, ReportBodyText, Align::Right);
        }
    };
    drawSummary(kdaBox, "击杀助攻死亡比", kda, Cyan);
    drawSummary(timeBox, timeBox.w < 79.f ? (partial ? "已记录" : "累计时长") : durationLabel, duration, White);
}

void ClientUiHost::Impl::drawHistoryReport(UiRenderer& r, Rect a, Json const& answer) {
    auto const bar = std::clamp(a.h * .08f, 13.f, 24.f);
    auto const gap = std::clamp(a.w * .016f, 2.f, 8.f);
    auto const filterW = (a.w - 4 * gap) / 5.f;
    auto const control = [&](int column) { return Rect{a.x + column * (filterW + gap), a.y, filterW, bar}; };
    using HistoryFilter = std::string Impl::*;
    using Option = std::pair<std::string, std::string>;
    auto const filter = [&](int column, std::string_view id, HistoryFilter selected, std::vector<Option> entries) {
        std::vector<DropdownOption> options;
        options.reserve(entries.size());
        auto summary = entries.front().second;
        for (auto const& [key, label] : entries) {
            bool const active = key == (this->*selected);
            if (active) summary = label;
            options.push_back({label, active});
        }
        drawDropdown(r, control(column), id, summary, std::move(options),
            [this, selected, entries = std::move(entries)](std::size_t i) {
                if (i >= entries.size() || (this->*selected) == entries[i].first) return;
                this->*selected = entries[i].first;
                reportHistoryPage = 1;
                requestReportsPage();
            });
    };
    std::vector<Option> modeOptions;
    for (auto const mode : {"", "tdm", "dom", "snd", "ffa"}) modeOptions.emplace_back(mode, reportMode(mode));
    filter(0, "reports.history.mode", &Impl::reportHistoryMode, std::move(modeOptions));
    filter(1, "reports.history.result", &Impl::reportHistoryResult, {{"", "全部结果"}, {"win", "胜利"},
        {"loss", "战败"}, {"draw", "平局"}, {"practice", "练习"}, {"aborted", "中止"}});
    std::vector<Option> mapOptions{{"", "全部地图"}};
    for (auto const& v : reportMaps) {
        auto key = str(v, "map");
        if (!key.empty()) mapOptions.emplace_back(std::move(key), reportMap(v));
    }
    if (!reportHistoryMap.empty() && std::ranges::none_of(mapOptions, [this](auto const& option) {
            return option.first == reportHistoryMap;
        })) mapOptions.emplace_back(reportHistoryMap, "已选历史地图");
    filter(2, "reports.history.map", &Impl::reportHistoryMap, std::move(mapOptions));

    static constexpr std::string_view periods[]{"全部时间", "近 24 小时", "近 7 天", "近 30 天"};
    std::vector<DropdownOption> periodOptions;
    for (int i = 0; auto const label : periods) periodOptions.push_back({std::string(label), i++ == reportHistoryPeriod});
    drawDropdown(r, control(3), "reports.history.period", periods[reportHistoryPeriod], std::move(periodOptions),
        [this](std::size_t i) {
            constexpr int days[]{0, 1, 7, 30};
            if (i >= std::size(days) || static_cast<int>(i) == reportHistoryPeriod) return;
            reportHistoryPeriod = static_cast<int>(i);
            reportHistoryFrom = i == 0 ? 0 : static_cast<std::int64_t>(std::time(nullptr)) - days[i] * 86400;
            reportHistoryPage = 1;
            requestReportsPage();
        });
    button(r, control(4), "重置筛选", [this] {
        reportHistoryMode.clear(); reportHistoryResult.clear(); reportHistoryMap.clear();
        reportHistoryPeriod = 0; reportHistoryFrom = 0; reportHistoryPage = 1; requestReportsPage();
    }, !reportHistoryMode.empty() || !reportHistoryResult.empty() || !reportHistoryMap.empty() || reportHistoryPeriod != 0);
    auto const page = integer(answer, "page", reportHistoryPage);
    auto const total = std::max<std::int64_t>(0, integer<std::int64_t>(answer, "total"));
    auto const pages = std::max<std::int64_t>(1, total / 10 + (total % 10 != 0));
    auto const tableY = a.y + bar + gap;
    Rect const table{a.x, tableY, a.w, std::max(0.f, a.h - (tableY - a.y) - bar - gap)};
    if (table.h < bar) return;
    reportPanel(r, table);
    reportHeader(r, {table.x, table.y, table.w, bar}, "最近对局 · " + formatAmount(total), "时间倒序 · 击杀 / 死亡 / 助攻");
    auto const& matches = list(answer, "items");
    auto body = Rect{table.x + 1, table.y + bar, table.w - 2, table.h - bar};
    if (matches.empty()) r.text(body, "没有符合条件的对局。", Muted, ReportBodyText, Align::Center);
    auto const step = std::max({34.f, 2.f * reportLine(r) + 7.f, std::min(48.f, body.h / 6.f)});
    rows(r, body, static_cast<int>(std::min<std::size_t>(matches.size(), 10)), step, [&](int i, Rect box) {
        auto const& v = matches[i];
        auto const id = reportMatchId(v);
        auto const result = reportResult(v, true);
        auto const top = box.h * .50f, lower = box.h - top;
        auto const split1 = box.w * .43f, split2 = box.w * .59f, split3 = box.w * .77f;
        button(box, [this, id] { openMatchReport(id); }, !id.empty(), [&] {
            r.drawCard(box, !id.empty() && box.contains(r.mouse));
            r.fill({box.x, box.y + 2, 1.5f, box.h - 4}, result.color);
            auto const thumbW = std::min(56.f, box.w * .15f);
            auto const thumbH = std::min(box.h - 6.f, thumbW * .64f);
            auto const x = thumbW + 10.f;
            Rect const thumb{box.x + 5.f, box.y + (box.h - thumbH) * .5f, thumbW, thumbH};
            drawMapCover(r, thumb, field(v, "presentation"), CoverFit::Thumbnail, true);
            r.text({box.x + x, box.y, split1 - x - 2.f, top}, reportMap(v));
            r.text({box.x + x, box.y + top, split1 - x - 1, lower},
                   std::format("{} · {}", reportMode(str(v, "mode")), reportDuration(v)), Muted, ReportBodyText);
            r.text({box.x + split1, box.y, split2 - split1 - 2, top}, result.label, result.color, ReportBodyText);
            r.text({box.x + split1, box.y + top, split2 - split1 - 2, lower}, reportScore(v), White, ReportBodyText);
            r.text({box.x + split2, box.y, split3 - split2 - 1, top}, reportKda(v), White, ReportBodyText);
            r.text({box.x + split2, box.y + top, split3 - split2 - 1, lower}, reportTime(v, "endedAt"), Muted, ReportBodyText);
            auto const& e = field(v, "earnings");
            r.money({box.x + split3, box.y, box.w - split3 - 5, top}, reportSigned(e, "killPoints") + " 击杀点", Amber, ReportBodyText, Align::Right);
            r.money({box.x + split3, box.y + top, box.w - split3 - 5, lower}, reportSigned(e, "arenaCoins") + " 竞技币 ›", Cyan, ReportBodyText, Align::Right);
        });
    });
    auto const bottom = table.y + table.h + gap;
    auto const btnW = std::min(67.f, a.w * .28f);
    button(r, {a.x, bottom, btnW, bar}, "‹ 上一页", [this, page] { reportHistoryPage = page - 1; requestReportsPage(); }, page > 1);
    r.text({a.x + btnW + 2, bottom, a.w - 2 * btnW - 4, bar},
           std::format("{} / {} 页", formatAmount(page), formatAmount(pages)), Muted, ReportBodyText, Align::Center);
    button(r, {a.x + a.w - btnW, bottom, btnW, bar}, "下一页 ›", [this, page] { reportHistoryPage = page + 1; requestReportsPage(); }, page < pages);
}

namespace {
bool reportPurchase(Json const& row) {
    auto const type = str(row, "txType");
    return type == "shop_buy" || type == "shop_purchase";
}

std::string_view reportLedgerLabel(Json const& row) {
    auto const type = str(row, "txType");
    if (type == "match_reward") return "对局结算";
    if (type == "currency_grant") return "货币发放";
    return reportPurchase(row) ? "商城购买" : "余额调整";
}

std::string reportPurchaseName(Json const& row) {
    auto const& snapshot = field(row, "purchaseSnapshot");
    auto name = snapshot.is_object() ? str(snapshot, "displayName") : str(row, "currentCatalogName");
    return name.empty() ? "历史商品" : name;
}

std::string_view reportPurchaseSource(Json const& row) {
    auto const& snapshot = field(row, "purchaseSnapshot");
    if (snapshot.is_object()) return boolean(snapshot, "permanent") ? "商城购买 · 永久解锁" : "商城购买 · 消耗物资";
    return str(row, "currentCatalogName").empty() ? "商城购买 · 旧记录" : "旧记录 · 当前目录名称";
}

std::string reportLedgerMoney(Json const& row, std::string_view key, std::string_view currency, bool signedValue = false) {
    if (!field(row, key).is_number_integer()) return "—";
    auto const value = integer<std::int64_t>(row, key);
    auto const amount = (signedValue && value > 0 ? "+" : "") + formatAmount(value);
    return std::format("{} {}", amount, reportCurrency(currency));
}

std::string reportLedgerUnits(Json const& row, std::string_view key, std::string_view unit) {
    auto const amount = reportAmount(row, key);
    return amount == "—" ? amount : std::format("{} {}", amount, unit);
}

void reportLedgerArtwork(UiRenderer& r, Rect box, Json const& row) {
    bool const purchase = reportPurchase(row);
    auto const& snapshot = field(row, "purchaseSnapshot");
    std::string_view fallback = purchase ? "ui_shop_tag.png" : "ui_dogtag.png";
    r.fill(box, Back);
    if (snapshot.is_object()) {
        // Only the immutable receipt's asset identity can select a TaCZ texture. No armory/catalog lookup here.
        auto const category = str(snapshot, "category"), kind = str(snapshot, "consumableKind");
        auto const entity = str(snapshot, "taczEntityId");
        auto const iconItem = str(snapshot, "iconItemId");
        if (kind == "double_kill_points") fallback = "hud_boost_card.png";
        else if (kind == "reserve_ammo_boost") fallback = "hud_ammo_supply.png";
        else if (iconItem == "minecraft:iron_chestplate" || iconItem == "minecraft:diamond_chestplate" ||
                 iconItem == "minecraft:netherite_chestplate") fallback = "hud_preset_kit.png";
        else if (iconItem == "minecraft:shield") fallback = "hud_spawn_shield.png";
        else if (iconItem == "minecraft:wooden_sword" || iconItem == "minecraft:stone_sword" ||
                 iconItem == "minecraft:iron_sword" || iconItem == "minecraft:golden_sword" ||
                 iconItem == "minecraft:diamond_sword" || iconItem == "minecraft:netherite_sword") fallback = "weapon_melee.png";
        else if (kind != "supply_voucher") fallback = categoryIcon(category, fallback);
        if (!entity.empty()) {
            auto const& gateway = ClientTaczGateway::getInstance();
            auto const texture = category == "attachment" ? gateway.resolveAttachmentTexturePath(entity)
                                                           : gateway.resolveGunTexturePath(entity);
            if (r.imageFile(box.inset(3.f), texture)) return;
        }
    } else if (!purchase) {
        auto const type = str(row, "txType"), currency = str(row, "currency");
        if (type == "match_reward") fallback = "ui_match.png";
        else if (currency == "kill_points" || currency == "arena_coins") fallback = currencyIcon(currency);
    }
    auto const side = std::max(1.f, std::min(box.w, box.h) * .70f);
    r.icon({box.x + (box.w - side) * .5f, box.y + (box.h - side) * .5f, side, side}, fallback,
           snapshot.is_object() ? Muted : purchase ? Amber : Cyan, "", true);
}
} // namespace

bool ClientUiHost::Impl::reportLedgerDetailIsPurchase() const { return reportPurchase(reportLedgerDetail); }

void ClientUiHost::Impl::openLedgerDetail(Json detail) {
    reportLedgerListOffset = listOffset;
    reportLedgerDetail = std::move(detail);
    listOffset = listLimit = 0;
}

void ClientUiHost::Impl::closeLedgerDetail() {
    reportLedgerDetail = {};
    listOffset = std::exchange(reportLedgerListOffset, 0);
    listLimit = 0;
}

void ClientUiHost::Impl::drawLedgerDetail(UiRenderer& r, Rect a) {
    auto const& row = reportLedgerDetail;
    bool const purchase = reportLedgerDetailIsPurchase();
    auto const& snapshot = field(row, "purchaseSnapshot");
    auto const currency = str(row, "currency");
    auto const accent = purchase || integer<std::int64_t>(row, "deltaAmount") < 0 ? Amber : Cyan;
    auto const width = std::min(a.w, 380.f);
    auto const rowH = std::max(reportLine(r) + 3.f, std::clamp(a.h * .075f, 17.f, 24.f));
    auto const heroH = std::min(std::max({58.f, 3.f * reportLine(r, 1.16f) + 8.f, std::min(84.f, a.h * .25f)}),
                                a.h - rowH - 16.f);
    if (heroH < 24.f) return;
    using Detail = std::pair<std::string_view, std::string>;
    std::vector<Detail> details;
    if (purchase) {
        details.emplace_back("购买数量", snapshot.is_object() ? reportLedgerUnits(snapshot, "purchaseQuantity", "份")
                                                           : reportLedgerUnits(row, "quantity", "份"));
        details.emplace_back("实发数量", reportLedgerUnits(snapshot, "grantedQuantity", "件"));
        details.emplace_back("成交单价", reportLedgerMoney(snapshot, "unitPrice", currency));
    }
    details.emplace_back("交易后余额", reportLedgerMoney(row, "balanceAfter", currency));
    details.emplace_back("交易时间", reportTime(row, "createdAt", true));
    auto const fieldsH = rowH * static_cast<float>(details.size());
    Rect const card{a.x + (a.w - width) * .5f, a.y + 4.f, width, std::min(a.h - 8.f, heroH + fieldsH + 8.f)};
    reportPanel(r, card);
    r.fill({card.x, card.y, card.w, 1.25f}, accent);
    auto const imageW = std::min(112.f, card.w * .34f);
    reportLedgerArtwork(r, {card.x + 8.f, card.y + 8.f, imageW, heroH - 16.f}, row);
    auto const x = card.x + imageW + 16.f, w = card.w - imageW - 24.f;
    auto const lineH = reportLine(r), bigLineH = reportLine(r, 1.16f);
    auto y = card.y + std::max(2.f, (heroH - lineH - 2.f * bigLineH) * .5f);
    r.text({x, y, w, lineH}, purchase ? reportPurchaseSource(row) : "历史交易记录", Muted, ReportBodyText);
    y += lineH;
    r.text({x, y, w, bigLineH}, purchase ? reportPurchaseName(row) : std::string(reportLedgerLabel(row)), White, 1.16f);
    y += bigLineH;
    auto const amount = reportLedgerMoney(row, "deltaAmount", currency, true);
    r.money({x, y, w, bigLineH}, purchase ? "总支出  " + amount : amount, accent, 1.16f);

    auto const line = [&](Rect box, Detail const& field) {
        auto const split = std::min(100.f, box.w * .40f);
        r.text({box.x, box.y, split, box.h}, field.first, Muted, ReportBodyText);
        r.money({box.x + split, box.y, box.w - split, box.h}, field.second, White, ReportBodyText, Align::Right);
        r.fill({box.x, box.y + box.h, box.w, .55f}, Line);
    };
    Rect const body{card.x + 8.f, card.y + heroH, card.w - 16.f, card.h - heroH - 7.f};
    if (body.h >= fieldsH) {
        for (std::size_t i = 0; i < details.size(); ++i)
            line({body.x, body.y + static_cast<float>(i) * rowH, body.w, rowH}, details[i]);
    } else {
        rows(r, body, static_cast<int>(details.size()), rowH, [&](int i, Rect box) { line(box, details[i]); });
    }
}

void ClientUiHost::Impl::drawLedgerReport(UiRenderer& r, Rect a, Json const& answer) {
    auto const bar = std::clamp(a.h * .08f, 13.f, 23.f);
    auto const gap = std::clamp(a.w * .016f, 2.f, 8.f);
    constexpr std::pair<std::string_view, std::string_view> currencies[]{{"", "全部货币"}, {"kill_points", "击杀点"}, {"arena_coins", "竞技币"}};
    constexpr std::pair<std::string_view, std::string_view> directions[]{{"", "全部"}, {"income", "收入"}, {"expense", "支出"}};
    auto const cell = (a.w - gap) / 6.f;
    for (int i = 0; i < 3; ++i) {
        auto const [unit, unitLabel] = currencies[i];
        auto const [direction, directionLabel] = directions[i];
        tabButton(r, {a.x + i * cell, a.y, cell - 2, bar}, unitLabel, reportLedgerCurrency == unit, [this, unit] {
            reportLedgerCurrency = unit; reportLedgerPage = 1; requestReportsPage();
        });
        tabButton(r, {a.x + gap + (i + 3) * cell, a.y, cell - 2, bar}, directionLabel, reportLedgerDirection == direction,
            [this, direction] { reportLedgerDirection = direction; reportLedgerPage = 1; requestReportsPage(); });
    }
    float y = a.y + bar + gap;
    if (!reportLedgerMatch.empty()) {
        auto const label = reportLedgerMatchLabel.empty() ? std::string("仅显示本局") : "仅显示本局 · " + reportLedgerMatchLabel;
        r.text({a.x + 3, y, a.w * .46f - 3, bar}, label, Cyan);
        button(r, {a.x + a.w * .46f, y, a.w * .19f, bar}, "返回战报", [this, id = reportLedgerMatch] { openMatchReport(id); });
        button(r, {a.x + a.w * .65f, y, a.w * .35f, bar}, "查看全部流水", [this] {
            reportLedgerMatch.clear(); reportLedgerMatchLabel.clear(); reportLedgerPage = 1; requestReportsPage();
        });
        y += bar + gap;
    }
    auto const total = std::max<std::int64_t>(0, integer<std::int64_t>(answer, "total"));
    Rect const table{a.x, y, a.w, a.h - (y - a.y) - bar - gap};
    if (table.h < bar) return;
    reportPanel(r, table);
    reportHeader(r, {table.x, table.y, table.w, bar}, "交易明细 · " + formatAmount(total));
    auto const body = Rect{table.x + 1, table.y + bar, table.w - 2, table.h - bar};
    auto const& items = list(answer, "items");
    if (items.empty()) r.text(body, "当前条件下没有交易。", Muted, ReportBodyText, Align::Center);
    auto const step = std::max({34.f, 2.f * reportLine(r) + 7.f, std::min(48.f, body.h / 6.f)});
    rows(r, body, static_cast<int>(std::min<std::size_t>(items.size(), 10)), step, [&](int i, Rect box) {
        auto const& v = items[i];
        auto const id = reportMatchId(v);
        auto const currency = str(v, "currency");
        auto const amount = integer<std::int64_t>(v, "deltaAmount");
        auto const purchase = reportPurchase(v);
        auto const& snapshot = field(v, "purchaseSnapshot");
        auto const quantity = snapshot.is_object() ? reportLedgerUnits(snapshot, "purchaseQuantity", "份")
                                                   : reportLedgerUnits(v, "quantity", "份");
        std::string const detail = purchase ? std::format("{} · {}", reportPurchaseSource(v), quantity)
            : !id.empty() ? "查看本场战报" : str(v, "reason") == "match_settlement" ? "旧记录 · 无可用战报" : "查看交易详情";
        button(box, [this, id, receipt = id.empty() || purchase ? v : Json{}]() mutable {
            if (receipt.is_object()) openLedgerDetail(std::move(receipt));
            else openMatchReport(id);
        }, true, [&] {
            r.drawCard(box, box.contains(r.mouse));
            auto const imageW = std::min({48.f, box.h * 1.30f, box.w * .16f});
            reportLedgerArtwork(r, {box.x + 5.f, box.y + 4.f, imageW, box.h - 8.f}, v);
            auto const split = box.w * .62f;
            auto const x = box.x + imageW + 11.f;
            auto const top = box.h * .50f;
            r.text({x, box.y, box.x + split - x - 3.f, top}, purchase ? reportPurchaseName(v) : std::string(reportLedgerLabel(v)));
            r.text({x, box.y + top, box.x + split - x - 3.f, box.h - top}, detail, Muted, ReportBodyText);
            r.money({box.x + split, box.y, box.w - split - 16.f, top}, reportLedgerMoney(v, "deltaAmount", currency, true),
                    amount > 0 ? Cyan : amount < 0 ? Amber : White, 1.08f, Align::Right);
            r.text({box.x + split, box.y + top, box.w - split - 16.f, box.h - top}, reportTime(v, "createdAt"), Muted, ReportBodyText, Align::Right);
            r.text({box.x + box.w - 13.f, box.y, 9.f, box.h}, "›", Muted, ReportBodyText, Align::Right);
        });
    });
    auto const page = integer(answer, "page", reportLedgerPage);
    auto const pages = std::max<std::int64_t>(1, total / 10 + (total % 10 != 0));
    auto const bottom = table.y + table.h + gap, btnW = std::min(67.f, a.w * .28f);
    button(r, {a.x, bottom, btnW, bar}, "‹ 上一页", [this, page] { reportLedgerPage = page - 1; requestReportsPage(); }, page > 1);
    r.text({a.x + btnW + 2, bottom, a.w - 2 * btnW - 4, bar},
           std::format("{} / {} 页", formatAmount(page), formatAmount(pages)), Muted, ReportBodyText, Align::Center);
    button(r, {a.x + a.w - btnW, bottom, btnW, bar}, "下一页 ›", [this, page] { reportLedgerPage = page + 1; requestReportsPage(); }, page < pages);
}

namespace {
constexpr std::string_view reportRankMetric(std::string_view metric) {
    if (metric == "wins") return "胜场数";
    if (metric == "kd") return "击杀死亡比";
    if (metric == "winRate") return "胜率";
    return "击杀数";
}

} // namespace

void ClientUiHost::Impl::drawLeaderboardReport(UiRenderer& r, Rect a, Json const& answer) {
    auto const bar = std::clamp(a.h * .08f, 13.f, 24.f);
    auto const gap = std::clamp(a.w * .015f, 2.f, 8.f);
    constexpr std::pair<std::string_view, std::string_view> keys[]{{"kills", "击杀榜"}, {"wins", "胜场榜"}, {"kd", "击杀死亡比"}, {"winRate", "胜率榜"}};
    constexpr std::string_view modes[]{"", "tdm", "dom", "snd", "ffa"};
    for (int i = 0; i < 4; ++i) {
        auto const [metric, label] = keys[i];
        tabButton(r, {a.x + a.w * i / 4, a.y, a.w / 4 - 2, bar}, label, reportBoardMetric == metric, [this, metric] {
            reportBoardMetric = metric; requestReportsPage();
        });
    }
    for (int i = 0; i < 5; ++i) {
        auto const mode = modes[i];
        tabButton(r, {a.x + a.w * i / 5, a.y + bar + 2, a.w / 5 - 2, bar}, reportMode(mode), reportBoardMode == mode, [this, mode] {
            reportBoardMode = mode; requestReportsPage();
        });
    }
    auto const offset = 2 * bar + gap + 2;
    auto const table = Rect{a.x, a.y + offset, a.w, a.h - offset};
    if (table.h < 2 * bar) return;
    reportPanel(r, table);
    auto const& items = list(answer, "items");
    auto const n = static_cast<int>(std::min<std::size_t>(items.size(), 100));
    auto const metric = str(answer, "metric", reportBoardMetric);
    Rect const body{table.x + 1, table.y + bar, table.w - 2, table.h - bar - 1};
    auto const step = std::max(reportLine(r, 1.08f) + 7.f, std::clamp(body.h / 8.f, 23.f, 38.f));
    auto const columns = [&](Rect box, std::string_view rank, std::string_view name, std::string_view played,
                             std::string_view score, Color rankTint, Color rowTint, float valueSize) {
        r.text({box.x + 7.f, box.y, box.w * .15f - 9.f, box.h}, rank, rankTint, ReportBodyText);
        r.text({box.x + box.w * .15f, box.y, box.w * .43f - 4.f, box.h}, name, rowTint, ReportBodyText);
        r.text({box.x + box.w * .58f, box.y, box.w * .20f, box.h}, played, rowTint, ReportBodyText, Align::Right);
        r.money({box.x + box.w * .78f + 4.f, box.y, box.w * .22f - 11.f, box.h}, score, rowTint, valueSize, Align::Right);
    };
    r.fill({table.x + 1.f, table.y + 1.f, table.w - 2.f, bar - 1.f}, Color{.10f, .19f, .24f});
    r.fill({body.x, body.y - .6f, body.w, .6f}, Line);
    // Reserve the same gutter as scrollRows so every header stays aligned during scroll/resize.
    auto const capacity = static_cast<int>(body.h / step);
    auto const headW = body.w - (capacity > 0 && n > capacity ? 14.f : 0.f);
    columns({body.x, table.y, headW, bar}, "名次", "玩家", "有效场次", reportRankMetric(metric), Muted, Muted, ReportBodyText);
    if (items.empty()) r.text(body, "暂无符合上榜条件的玩家。", Muted, ReportBodyText, Align::Center);
    rows(r, body, n, step, [&](int i, Rect box) {
        auto const& v = items[i];
        auto const rank = integer(v, "rank", i + 1);
        auto const self = boolean(v, "self");
        auto const tint = self ? Cyan : White;
        constexpr Color Silver{.80f, .87f, .92f}, Bronze{.87f, .62f, .44f};
        auto const rankTint = rank == 1 ? Amber : rank == 2 ? Silver : rank == 3 ? Bronze : Muted;
        r.fill(box, self ? Color{.09f, .22f, .25f} : Card);
        r.fill({box.x, box.y + box.h, box.w, .6f}, Line);
        if (self) r.fill({box.x, box.y, 1.5f, box.h}, Cyan);
        auto const val = metric == "winRate" ? reportPercent(v, "value") : metric == "kd" ?
            (field(v, "value").is_number() ? std::format("{:.2f}", real(v, "value")) : "—") : reportAmount(v, "value");
        auto const played = reportAmount(v, "matches");
        columns(box, formatAmount(rank), str(v, "name", "—") + (self ? " · 我" : ""),
                played == "—" ? played : played + " 场", val, rankTint, tint, 1.08f);
    });
}

namespace {
void reportScoreCard(UiRenderer& r, Rect box, Json const& v, float size) {
    auto const score = reportScore(v);
    if (str(v, "mode") != "ffa" && score != "—" && box.w >= 72.f) {
        auto const badge = std::min(box.h * .75f, box.w * .19f);
        r.icon({box.x + 1, box.y + (box.h - badge) * .5f, badge, badge}, "team_blue_crest.png", Blue, "蓝", true);
        r.icon({box.x + box.w - badge, box.y + (box.h - badge) * .5f, badge, badge}, "team_red_crest.png", Red, "红", true);
        r.text({box.x + badge + 1, box.y, box.w - 2 * badge - 1, box.h}, score, White, size, Align::Center);
    } else {
        r.text(box, score, White, size, Align::Center);
    }
}
Json const& reportPlayer(Json const& v) {
    return field(v, "self").is_object() ? field(v, "self") : v;
}
void reportBoardRow(UiRenderer& r, Rect box, Json const* player, int rank, bool ffa, bool heading = false) {
    auto const self = player && boolean(*player, "self");
    if (player) r.drawCard(box, self);
    auto const label = [&](float start, float end, Rect line, std::string_view text, Color tint, Align align = Align::Left) {
        r.text({box.x + start * box.w, line.y, (end - start) * box.w - 2, line.h}, text, tint,
               heading ? ReportBodyText : 1.f, align);
    };
    auto const k = box.w >= 224.f ? .55f : .49f;
    auto const q = (1.f - k) / 4.f;
    auto const tint = self ? Cyan : White;
    if (heading) {
        label(.02f, .10f, box, "#", Muted);
        label(.11f, k, box, "玩家", Muted);
        static constexpr std::string_view full[]{"击杀", "死亡", "助攻", "爆头"};
        static constexpr std::string_view compact[]{"杀", "亡", "助", "头"};
        for (int i = 0; i < 4; ++i)
            label(k + i * q, k + (i + 1) * q, box, box.w < 207.f ? compact[i] : full[i], Muted, Align::Center);
        return;
    }
    if (!player) return;
    if (ffa) rank = integer(*player, "place", rank);
    auto const [nameLine, flagsLine] = reportTwoLines(r, box);
    label(.02f, .10f, nameLine, std::to_string(rank), Muted);
    label(.11f, k, nameLine, str(*player, "name", "—"), tint);
    auto const mvp = boolean(*player, "mvp");
    auto const mark = box.x + std::max(14.f, box.w * .11f);
    auto const mvpBadgeW = std::max(30.f, reportLine(r) * 2.35f);
    if (mvp) r.text({mark, flagsLine.y, mvpBadgeW, flagsLine.h}, "全场最佳", Amber, ReportBodyText);
    std::string flags;
    if (boolean(*player, "bot")) flags += "机器人  ";
    if (boolean(*player, "left")) flags += "离场  ";
    if (self) flags += "我";
    auto const flagX = mark + (mvp ? mvpBadgeW + 5.f : 0.f);
    r.text({flagX, flagsLine.y, box.x + box.w - flagX - 5.f, flagsLine.h}, flags, self ? Cyan : Muted, ReportBodyText);
    static constexpr std::string_view metrics[]{"kills", "deaths", "assists", "headshots"};
    for (int i = 0; i < 4; ++i)
        label(k + i * q, k + (i + 1) * q, nameLine, count(*player, metrics[i]), tint, Align::Center);
}
} // namespace

void ClientUiHost::Impl::drawMatchReport(UiRenderer& r, Rect a, Json const& v, bool live) {
    if (!v.is_object()) {
        r.text(a, "没有可用的个人报告。", Muted, ReportBodyText, Align::Center);
        return;
    }
    auto const result = reportResult(v);
    auto const bar = std::clamp(a.h * .11f, 13.f, 29.f), gap = std::clamp(a.w * .014f, 3.f, 10.f);
    auto const freeForAll = str(v, "mode") == "ffa";
    auto const& self = reportPlayer(v);
    auto const& receipt = field(v, "receipt");
    auto const lineH = reportLine(r);
    auto const bannerH = std::max(3.f * lineH + 2.f, std::clamp(a.h * .20f, 26.f, 73.f));
    Rect const banner{a.x, a.y, a.w, bannerH};
    reportPanel(r, banner);
    if (r.artwork(banner.inset(1), "bo_hero_wide.png", true))
        r.fill(banner.inset(1), {.035f, .072f, .087f, .72f});
    r.fill({banner.x, banner.y, 2, banner.h}, result.color);
    r.text({banner.x + 8, banner.y, banner.w * .22f - 8, banner.h}, result.label, result.color, 1.74f);
    auto const scoreW = std::min(165.f, banner.w * .29f);
    reportScoreCard(r, {banner.x + banner.w * .36f - scoreW * .5f, banner.y, scoreW, banner.h}, v, 1.65f);
    auto const& presentation = field(v, "presentation");
    auto const coverW = std::min(112.f, banner.w * .23f);
    auto const coverH = std::min(banner.h - 8.f, coverW * .64f);
    Rect const cover{banner.x + banner.w - coverW - 5.f, banner.y + (bannerH - coverH) * .5f, coverW, coverH};
    auto const map = reportMap(v);
    if (drawMapCover(r, cover, presentation, CoverFit::Thumbnail, true)) {
        button(cover, [this, presentation, map] { openMapCover(presentation, map, true); }, true, [] {});
        r.offerTooltip(cover, "查看本局地图封面");
    }
    auto const infoX = banner.x + banner.w * .53f, infoW = std::max(0.f, cover.x - infoX - 6.f);
    auto const infoY = banner.y + (bannerH - 3.f * lineH) * .5f;
    r.text({infoX, infoY, infoW, lineH}, map, White, ReportBodyText, Align::Right);
    r.text({infoX, infoY + lineH, infoW, lineH},
        std::format("{} · {}", reportMode(str(v, "mode")), reportDuration(v)), Muted, ReportBodyText, Align::Right);
    r.text({infoX, infoY + 2.f * lineH, infoW, lineH}, reportTime(v, "endedAt"), Muted, ReportBodyText, Align::Right);
    auto const tabY = banner.y + banner.h + 3;
    auto const tw = std::min(74.f, a.w * .24f);
    tabButton(r, {a.x, tabY, tw, bar}, "个人结算", !reportsBoard, [this] { reportsBoard = false; listOffset = listLimit = 0; });
    tabButton(r, {a.x + tw + 2, tabY, tw, bar}, "全场战绩", reportsBoard, [this] { reportsBoard = true; listOffset = listLimit = 0; });
    r.text({a.x + 2 * tw + 6, tabY, a.w - 2 * tw - 7, bar}, reportReason(v), Muted, ReportBodyText, Align::Right);
    auto const start = tabY + bar + 3;
    auto const bottom = a.y + a.h - bar;
    auto const totalH = bottom - start - 3;
    if (totalH > 12 && reportsBoard) {
        auto const& players = list(v, "players");
        std::vector<Json const*> blue, red, mixed;
        for (auto const& row : players) {
            auto const team = str(row, "team");
            auto& group = freeForAll ? mixed : team == "blue" ? blue : team == "red" ? red : mixed;
            group.push_back(&row);
        }
        if (players.empty()) r.text({a.x, start, a.w, totalH}, "无全场逐人数据（旧记录可能仅有摘要）。", Muted, ReportBodyText, Align::Center);
        else if (!freeForAll && a.w >= 420.f && mixed.empty()) {
            auto const w = (a.w - gap) * .5f;
            Rect const l{a.x, start, w, totalH}, rt{a.x + w + gap, start, w, totalH};
            reportPanel(r, l); reportPanel(r, rt);
            reportHeader(r, {l.x, l.y, l.w, bar}, "蓝队", str(self, "team") == "blue" ? "我方" : "", Blue);
            reportHeader(r, {rt.x, rt.y, rt.w, bar}, "红队", str(self, "team") == "red" ? "我方" : "", Red);
            reportBoardRow(r, {l.x + 2, l.y + bar, l.w - 4, bar}, nullptr, 0, false, true);
            reportBoardRow(r, {rt.x + 2, rt.y + bar, rt.w - 4, bar}, nullptr, 0, false, true);
            auto const rankH = std::max(0.f, totalH - 2 * bar);
            auto const step = std::max(34.f, 2.f * lineH + 7.f);
            rows(r, {a.x + 2, start + 2 * bar, a.w - 4, rankH},
                 static_cast<int>(std::max(blue.size(), red.size())), step, [&](int i, Rect row) {
                auto const index = static_cast<std::size_t>(i);
                if (index < blue.size()) reportBoardRow(r, {row.x, row.y, l.w - 4, row.h}, blue[index], i + 1, false);
                if (index < red.size()) reportBoardRow(r, {rt.x + 2, row.y, std::min(rt.w - 4, row.x + row.w - rt.x - 2), row.h},
                                                      red[index], i + 1, false);
            });
        } else {
            reportPanel(r, {a.x, start, a.w, totalH});
            reportHeader(r, {a.x, start, a.w, bar}, freeForAll ? "个人排名" : "队伍排名", str(v, "mvpName"));
            reportBoardRow(r, {a.x + 3, start + bar, a.w - 6, bar}, nullptr, 0, freeForAll, true);
            struct BoardLine { Json const* player; std::string_view team; int rank; };
            std::vector<BoardLine> records;
            auto append = [&](auto const& group, std::string_view name) {
                if (group.empty()) return;
                if (!name.empty()) records.push_back({nullptr, name, 0});
                int rank = 0;
                for (auto const* p : group) records.push_back({p, {}, ++rank});
            };
            append(blue, "blue"); append(red, "red"); append(mixed, freeForAll ? "" : "none");
            auto const rankH = std::max(0.f, totalH - 2 * bar);
            rows(r, {a.x + 3, start + 2 * bar, a.w - 6, rankH}, static_cast<int>(records.size()),
                 std::max(34.f, 2.f * lineH + 7.f), [&](int i, Rect row) {
                auto const& v = records[i];
                if (v.player) reportBoardRow(r, row, v.player, v.rank, freeForAll);
                else r.text(row, reportTeam(v.team), v.team == "blue" ? Blue : v.team == "red" ? Red : Muted, ReportBodyText);
            });
        }
    } else if (totalH > 12) {
        auto const across = a.w >= 380.f || totalH < 220.f;
        auto const leftW = across ? a.w * .43f : a.w;
        auto const leftH = across ? totalH : std::max(6.f * lineH + 8.f, totalH * .40f);
        Rect const performance{a.x, start, leftW - (across ? gap * .5f : 0.f), leftH};
        Rect const rewards{across ? a.x + leftW + gap * .5f : a.x, across ? start : start + leftH + gap,
                            across ? a.w - leftW - gap * .5f : a.w, across ? totalH : totalH - leftH - gap};
        reportPanel(r, performance); reportPanel(r, rewards);
        const auto h = std::max(lineH, std::min(22.f, bar));
        auto const you = str(self, "name");
        reportHeader(r, {performance.x, performance.y, performance.w, h}, "个人表现",
                     you.empty() ? std::string(reportTeam(str(self, "team"))) : std::format("{} · {}", reportTeam(str(self, "team")), you));
        const auto statH = (performance.h - 2 * h) * .5f;
        reportStats(r, {performance.x + 2, performance.y + h, performance.w - 4, statH}, {
            {"击杀", reportAmount(self, "kills")}, {"死亡", reportAmount(self, "deaths")}, {"助攻", reportAmount(self, "assists")}});
        reportStats(r, {performance.x + 2, performance.y + h + statH, performance.w - 4, statH}, {
            {"击杀死亡比", field(self, "kills").is_number() ? reportRatio(self) : "—"},
            {"爆头", reportAmount(self, "headshots")}, {performance.w < 170.f ? "连杀" : "最长连杀", reportAmount(self, "longestStreak")}});
        auto const mvpY = performance.y + performance.h - h;
        auto const mvpW = performance.w >= 150.f ? 69.f : 37.f;
        r.fill({performance.x + 4, mvpY, performance.w - 8, .6f}, Line);
        r.text({performance.x + 6, mvpY, mvpW - 8, h}, "全场最佳", Amber, ReportBodyText);
        r.text({performance.x + mvpW, mvpY, performance.w - mvpW - 7, h}, str(v, "mvpName", "—"), White, 1.f, Align::Right);
        reportHeader(r, {rewards.x, rewards.y, rewards.w, h}, "本局收益", reportReceiptStatus(receipt));
        const auto moneyLineH = reportLine(r, 1.08f);
        const auto balanceH = std::max(36.f, moneyLineH + lineH + 6.f);
        auto const& before = field(receipt, "balancesBefore");
        auto const& after = field(receipt, "balancesAfter");
        for (int i = 0; i < 2; ++i) {
            auto const currency = i == 0 ? "kill_points" : "arena_coins";
            auto const key = i == 0 ? "killPoints" : "arenaCoins";
            auto const tint = i == 0 ? Amber : Cyan;
            auto const w = rewards.w * .5f;
            Rect const box{rewards.x + i * w + 3, rewards.y + h + 2, w - 6, balanceH - 3};
            r.fill(box, Back);
            auto const split = box.w * .50f;
            auto const title = reportCurrency(currency);
            r.text({box.x + 3, box.y + 2.f, split - 3.f, moneyLineH}, title, tint, ReportBodyText);
            r.money({box.x + split, box.y + 2.f, box.w - split - 3.f, moneyLineH}, reportSigned(receipt, key), tint, 1.08f, Align::Right);
            auto const prefix = box.w >= 110.f ? "余额 " : "";
            r.money({box.x + 3, box.y + 2.f + moneyLineH, box.w - 6, lineH},
                    std::format("{}{} → {}", prefix, reportAmount(before, currency), reportAmount(after, currency)), Muted, ReportBodyText);
        }
        Rect const lines{rewards.x + 4, rewards.y + h + balanceH + 2, rewards.w - 8, rewards.h - h - balanceH - 3};
        auto const& entries = list(receipt, "lines");
        if (entries.empty()) r.text(lines, reportReceiptReason(receipt), Muted, ReportBodyText, Align::Center);
        else if (lines.h >= lineH + 4.f) {
            auto const step = std::max(lineH + 4.f, 20.f);
            rows(r, lines, static_cast<int>(entries.size()), step, [&](int i, Rect box) {
                auto const& e = entries[i];
                auto const adjust = integer<std::int64_t>(e, "amount") < 0;
                r.fill({box.x, box.y + box.h, box.w, .4f}, Line);
                r.text({box.x + 2, box.y, box.w * .75f - 2, box.h}, reportRewardLine(e), adjust ? Amber : Muted, ReportBodyText);
                r.money({box.x + box.w * .75f, box.y, box.w * .25f - 3, box.h}, reportSigned(e, "amount"),
                        adjust ? Red : White, ReportBodyText, Align::Right);
            });
        }
    }
    auto const w = std::min(70.f, a.w * .24f);
    if (live) {
        button(r, {a.x, bottom, w, bar}, "‹ 结算总览", [this] {
            reportsSettlementView = SettlementView::Summary; reportsBoard = false; listOffset = listLimit = 0;
        });
        button(r, {a.x + a.w - w, bottom, w, bar}, "跳过", [this] { dismissSettlement(); });
        return;
    }
    auto previous = integer<std::int64_t>(v, "previousMatchId"), next = integer<std::int64_t>(v, "nextMatchId");
    auto const id = reportMatchId(v);
    button(r, {a.x, bottom, w, bar}, "‹ 上一场", [this, previous] { openMatchReport(std::to_string(previous)); }, previous > 0);
    button(r, {a.x + w + 2, bottom, w, bar}, "下一场 ›", [this, next] { openMatchReport(std::to_string(next)); }, next > 0);
    button(r, {a.x + a.w - w * 2 - 3, bottom, w, bar}, "本局流水", [this, id, map, time = reportTime(v, "endedAt")] {
        reportLedgerMatch = id;
        reportLedgerMatchLabel = std::format("{} · {}", map, time);
        reportLedgerCurrency.clear(); reportLedgerDirection.clear(); reportLedgerPage = 1;
        openReports(ReportPage::Ledger);
    }, !id.empty() && boolean(v, "persisted", true));
    button(r, {a.x + a.w - w, bottom, w, bar}, "回到总览", [this] { closeReports(); requestReportsOverview(); }, true, Amber);
}

void ClientUiHost::Impl::drawSettlement(UiRenderer& r, ClientSnapshot const& s) {
    if (!s.settlement.payload || !settlementVisible()) return;
    auto const& env = *s.settlement.payload;
    auto const& report = field(env, "report");
    auto const& self = reportPlayer(report);
    auto const& receipt = field(report, "receipt").is_object() ? field(report, "receipt") : field(env, "receipt");
    auto const result = reportResult(report);
    Rect const viewport{0, 0, r.width, r.height};
    r.fill(viewport, {.022f, .038f, .052f, .97f});
    if (r.artwork(viewport, r.width < r.height * 1.45f ? "bo_hero_compact.png" : "bo_hero_wide.png", true))
        r.fill(viewport, {.015f, .034f, .048f, .52f});
    drawSettingsButton(r, {r.width - 29.f, 6.f, 23.f, 21.f});
    if (reportsSettlementView == SettlementView::Report) {
        auto const margin = std::clamp(std::min(r.width, r.height) * .06f, 4.f, 35.f);
        auto const body = viewport.inset(margin);
        auto const head = std::clamp(body.h * .085f, 15.f, 38.f);
        reportTitle(r, {body.x, body.y, body.w, head}, "战后报告");
        drawMatchReport(r, {body.x, body.y + head, body.w, body.h - head}, report, true);
        return;
    }
    auto const w = std::min(r.width * .81f, 540.f);
    auto const h = std::min(r.height * .62f, 326.f);
    const auto left = (r.width - w) * .5f, top = (r.height - h) * .43f;
    const Rect card{left, top, w, h};
    r.fill(card, {.035f, .091f, .117f, .96f});
    r.fill({left, top, w, 1.25f}, result.color);
    r.fill({left, top + h - 1, w, 1}, result.color);
    auto const above = std::clamp(r.height * .053f, 8.f, 21.f);
    r.text({left, top - above, w, above}, std::format("{}   /   {}   /   {}", reportMap(report),
            reportMode(str(report, "mode")), reportDuration(report)), White, ReportBodyText, Align::Center);
    r.text({left, top + h * .10f, w, h * .25f}, result.label, result.color, 2.6f, Align::Center);
    r.text({left + w * .03f, top + h * .35f, w * .94f, h * .10f}, reportReason(report), White, ReportBodyText, Align::Center);
    auto const scoreW = std::min(w * .71f, 212.f);
    reportScoreCard(r, {left + (w - scoreW) * .5f, top + h * .45f, scoreW, h * .15f}, report, 1.88f);
    r.text({left + w * .03f, top + h * .60f, w * .94f, h * .10f},
           std::format("击杀 {}  ·  死亡 {}  ·  助攻 {}  ·  爆头 {}", reportAmount(self, "kills"), reportAmount(self, "deaths"),
                       reportAmount(self, "assists"), reportAmount(self, "headshots")), White, ReportBodyText, Align::Center);
    r.fill({left + w * .04f, top + h * .72f, w * .92f, .6f}, Line);
    r.fill({left + w * .50f, top + h * .76f, 1.f, h * .18f}, Line);
    for (int i = 0; i < 2; ++i) {
        auto const x = left + i * w * .5f;
        auto const tint = i == 0 ? Amber : Cyan;
        r.text({x, top + h * .75f, w * .5f, h * .10f}, i == 0 ? "击杀点" : "竞技币", White, ReportBodyText, Align::Center);
        r.text({x, top + h * .84f, w * .5f, h * .13f}, reportSigned(receipt, i == 0 ? "killPoints" : "arenaCoins"),
               tint, 1.42f, Align::Center);
    }
    auto const btnH = std::clamp(r.height * .069f, 10.f, 29.f), btnW = std::min(w * .44f, 106.f);
    auto const y = top + h + std::max(2.f, btnH * .27f), mid = r.width * .5f;
    button(r, {mid - btnW - 3, y, btnW, btnH}, "跳过结算", [this] { dismissSettlement(); });
    button(r, {mid + 3, y, btnW, btnH}, "查看战报 ›", [this] {
        reportsSettlementView = SettlementView::Report;
        listOffset = listLimit = 0;
        reportsBoard = false;
    }, report.is_object(), Amber);
    auto const leftSec = std::max<std::int64_t>(0, std::chrono::ceil<std::chrono::seconds>(s.settlement.endingUntil - ClientClock::now()).count());
    auto const clock = leftSec ? std::format("{} 秒后返回大厅{}", leftSec, reportsAutoOpen ? "并展开战报" : "") : "等待服务端返回大厅…";
    r.text({left, y + btnH + 2, w, btnH}, std::format("{} · {}", reportReceiptStatus(receipt), clock), Muted, ReportBodyText, Align::Center);
}
