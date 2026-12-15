// Included by Admin.inl. Local toggles and steppers only edit a draft; the server applies it.
namespace {
constexpr std::string_view botLoadLabel(std::string_view load) {
    if (load == "normal") return "正常";
    if (load == "busy") return "繁忙";
    if (load == "critical") return "临界";
    return "—";
}
constexpr Color botLoadTint(std::string_view load) {
    if (load == "normal") return Green;
    if (load == "busy") return Amber;
    if (load == "critical") return Red;
    return Muted;
}
constexpr std::string_view botConnectivityState(std::string_view state) {
    if (state == "ready") return "就绪";
    if (state == "pending") return "等待中";
    if (state == "unsupported") return "不支持";
    if (state == "error") return "错误";
    return "未检查";
}
constexpr std::string_view botCacheState(std::string_view state) {
    if (state == "ready") return "就绪";
    if (state == "missing") return "缺失";
    if (state == "stale") return "过期";
    if (state == "building") return "构建中";
    if (state == "error") return "错误";
    return "未知";
}
constexpr Color botCacheTint(std::string_view state) {
    if (state == "ready") return Green;
    if (state == "stale" || state == "building") return Amber;
    if (state == "error") return Red;
    return Muted;
}
std::string botStatInt(Json const& source, std::string_view key) {
    auto const& value = field(source, key);
    if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    return "—";
}
std::string botStatNumber(Json const& source, std::string_view key, int digits) {
    auto const& value = field(source, key);
    if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    if (!value.is_number_float()) return "—";
    auto const number = value.get<double>();
    if (digits <= 0) return std::format("{:.0f}", number);
    if (digits == 1) return std::format("{:.1f}", number);
    return std::format("{:.2f}", number);
}
constexpr std::string_view botNavigationLabel(std::string_view action) {
    if (action == "inspect") return "检查";
    if (action == "rebuild") return "重建";
    if (action == "clear") return "清除";
    return "缓存操作";
}
} // namespace

void ClientUiHost::Impl::resetBotSettings() {
    editingBotSettings = false;
    botSettingsRuntimePane = false;
    botSettingsDraft = {};
    botSettingsRevision = 0;
    botSettingsEpoch = 0;
    botSettingsRequestId.clear();
    botNavigationRequestId.clear();
    botNavigationTemplateId.clear();
    botNavigationView = {};
    botNavigationDeadline = {};
}

void ClientUiHost::Impl::openBotSettings() {
    auto const s = session.snapshot();
    auto const revision = integer<std::uint64_t>(s->admin, "botSettingsRevision");
    auto config = BotSettings::read(field(s->admin, "botSettings"));
    if (!config || !revision || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !s->accepted ||
        !boolean(s->admin, "isOp") || boolean(field(s->admin, "setup"), "active") || !adminRequestId.empty() ||
        !botNavigationRequestId.empty() || !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) ||
        isRespawnLocked(*s)) {
        notify("请刷新管理员配置后重试");
        return;
    }
    blur();
    botSettingsDraft = std::move(*config);
    botSettingsRevision = revision;
    botSettingsEpoch = s->connectionEpoch;
    editingBotSettings = true;
    botSettingsRuntimePane = false;
    listOffset = 0;
}

void ClientUiHost::Impl::saveBotSettings() {
    auto const s = session.snapshot();
    if (!editingBotSettings || botSettingsRuntimePane || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms ||
        !s->accepted || s->connectionEpoch != botSettingsEpoch || !boolean(s->admin, "isOp") ||
        !adminRequestId.empty() || !botNavigationRequestId.empty() || boolean(field(s->admin, "setup"), "active") ||
        !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) || isRespawnLocked(*s) || !botSettingsRevision ||
        integer<std::uint64_t>(s->admin, "botSettingsRevision") != botSettingsRevision) {
        notify("配置或权限已变化，请重新读取");
        return;
    }
    if (!botSettingsDraft.valid()) {
        notify("AI 参数超出允许范围");
        return;
    }
    auto requestId = nonce();
    auto request = ui::botSettingsRequest(botSettingsDraft, botSettingsRevision, requestId);
    if (!request || !session.sendRoomAction(Room::AdminCommand, std::move(*request))) {
        notify("管理员请求未发出 · 会话未就绪");
        return;
    }
    blur();
    botSettingsRequestId = adminRequestId = std::move(requestId);
    adminRequestDeadline = ClientClock::now() + 8s;
    notify("等待服务器确认…");
}

void ClientUiHost::Impl::requestBotNavigation(std::string_view action, std::string const& templateId) {
    auto const s = session.snapshot();
    auto const revision = integer<std::uint64_t>(s->admin, "botSettingsRevision");
    auto requestId = nonce();
    auto request = ui::botNavigationRequest(action, templateId, revision, requestId);
    if (!editingBotSettings || !botSettingsRuntimePane || screen != Screen::AdminPanel || adminTab != AdminTab::Rooms ||
        !s->accepted || s->connectionEpoch != botSettingsEpoch || !boolean(s->admin, "isOp") || !revision ||
        !adminRequestId.empty() || !botNavigationRequestId.empty() || boolean(field(s->admin, "setup"), "active") ||
        !str(s->waiting, "roomId").empty() || isInActiveMatch(*s) || isRespawnLocked(*s) || !request) {
        notify("当前无法执行缓存操作，请刷新后重试");
        return;
    }
    if (!session.sendRoomAction(Room::AdminCommand, std::move(*request))) {
        notify("管理员请求未发出 · 会话未就绪");
        return;
    }
    adminRequestId = botNavigationRequestId = std::move(requestId);
    adminRequestDeadline = botNavigationDeadline = ClientClock::now() + 8s;
    notify("等待服务器确认…");
}

void ClientUiHost::Impl::drawBotSettings(UiRenderer& r, Rect a, ClientSnapshot const& s, bool allowed) {
    auto const revision = integer<std::uint64_t>(s.admin, "botSettingsRevision");
    auto const stale = !botSettingsRevision || botSettingsRevision != revision;
    auto const editable = allowed && !stale && botNavigationRequestId.empty();
    auto const third = (a.w + 3.f) / 3.f;
    button(r, {a.x, a.y, third - 3.f, 18.f}, "返回",
           [this] {
               blur();
               editingBotSettings = false;
               botSettingsRuntimePane = false;
               listOffset = 0;
           });
    button(r, {a.x + third, a.y, third - 3.f, 18.f}, stale ? "重新读取" : "撤销修改",
           [this] { openBotSettings(); }, allowed, Amber);
    button(r, {a.x + third * 2, a.y, third - 3.f, 18.f}, allowed ? "保存并应用" : "等待确认…",
           [this] { saveBotSettings(); }, editable && !botSettingsRuntimePane && botSettingsDraft.valid(), Green);
    a.y += 21.f;
    a.h -= 21.f;
    auto const half = (a.w - 3.f) * .5f;
    tabButton(r, {a.x, a.y, half, 18.f}, "AI 配置", !botSettingsRuntimePane, [this] {
        botSettingsRuntimePane = false;
        listOffset = 0;
    });
    tabButton(r, {a.x + half + 3.f, a.y, half, 18.f}, "运行与缓存", botSettingsRuntimePane, [this] {
        botSettingsRuntimePane = true;
        listOffset = 0;
    });
    a.y += 21.f;
    a.h -= 21.f;
    if (!botSettingsRuntimePane) {
        auto const warning = !allowed                    ? "正在等待服务器确认…"
                             : stale                     ? "配置已变化 · 请重新读取"
                             : !botSettingsDraft.valid() ? "AI 参数超出允许范围"
                                                         : "保存后全服生效 · 服务器复验 OP、场景与配置修订";
        if (a.h >= 40.f) {
            r.text({a.x, a.y, a.w, 14.f}, warning, stale || !allowed || !botSettingsDraft.valid() ? Amber : Muted, .84f);
            a.y += 16.f;
            a.h -= 16.f;
        }
        auto& draft = botSettingsDraft;
        rows(r, a, 7, 23.f, [&](int i, Rect row) {
            auto const split = (row.w + 4.f) * .5f;
            Rect left{row.x, row.y, split - 4.f, row.h}, right{row.x + split, row.y, split - 4.f, row.h};
            auto const toggle = [&](Rect b, std::string_view label, bool& value) {
                button(r, b, std::format("{}：{}", label, value ? "开" : "关"), [flag = &value] { *flag = !*flag; },
                       editable, value ? Cyan : Muted);
            };
            auto const stepper = [&](Rect b, std::string_view label, int& value, int low, int high,
                                     std::string_view suffix) {
                auto const width = std::min(30.f, b.w * .18f);
                button(r, {b.x, b.y, width, b.h}, "−", [&value, low] { value = std::max(low, value - 1); },
                       editable && value > low);
                r.text({b.x + width, b.y, b.w - 2 * width, b.h},
                       std::format("{} {}{}", label, value, suffix), editable ? White : Muted, .90f, Align::Center);
                button(r, {b.x + b.w - width, b.y, width, b.h}, "+", [&value, high] { value = std::min(high, value + 1); },
                       editable && value < high);
            };
            switch (i) {
            case 0:
                toggle(left, "启用 AI", draft.enabled);
                toggle(right, "允许房主 Bot", draft.allowHostBots);
                break;
            case 1:
                toggle(left, "精简进退服消息", draft.hideAnnouncements);
                toggle(right, "精简控制台日志", draft.compactConsole);
                break;
            case 2:
                toggle(left, "启用导航", draft.navigation);
                toggle(right, "卡住恢复", draft.stuckRecovery);
                break;
            case 3:
                toggle(left, "自适应负载", draft.adaptiveLoad);
                r.text(right, draft.adaptiveLoad ? "超预算时限制新增任务" : "超预算不限制新增", Muted, .80f);
                break;
            case 4:
                stepper(left, "每房 Bot", draft.maxPerRoom, BotSettings::kMinPerRoom, BotSettings::kMaxPerRoomLimit, "");
                stepper(right, "全服 Bot", draft.maxGlobal, BotSettings::kMinGlobal, BotSettings::kMaxGlobalLimit, "");
                break;
            case 5:
                stepper(row, "每刻调度预算", draft.budgetMs, BotSettings::kMinBudgetMs, BotSettings::kMaxBudgetMs, " ms");
                break;
            case 6:
                r.text(row, "开关与数值仅改草稿；超预算时由服务器限制新增与调度。", Muted, .82f);
                break;
            }
        });
        return;
    }

    auto const& stats = field(s.admin, "botStats");
    auto const& load = field(stats, "load");
    auto const loadText = load.is_string() ? std::string(botLoadLabel(load.get_ref<std::string const&>())) : "—";
    auto const loadColor = load.is_string() ? botLoadTint(load.get_ref<std::string const&>()) : Muted;
    auto const& templates = list(s.admin, "templates");
    std::vector<DropdownOption> options;
    std::vector<std::string> optionIds;
    options.push_back({"全部模板", botNavigationTemplateId.empty(), true});
    optionIds.emplace_back();
    bool selectedTemplateExists = botNavigationTemplateId.empty();
    std::string selectedLabel = "全部模板";
    for (auto const& row : templates) {
        auto const id = str(row, "id");
        if (id.empty()) continue;
        auto const name = str(row, "displayName", id);
        auto const label = name == id ? id : name + " · " + id;
        auto const checked = id == botNavigationTemplateId;
        if (checked) {
            selectedTemplateExists = true;
            selectedLabel = label;
        }
        options.push_back({label, checked, true});
        optionIds.push_back(id);
    }
    if (!selectedTemplateExists) {
        botNavigationTemplateId.clear();
        options.front().checked = true;
        for (std::size_t i = 1; i < options.size(); ++i) options[i].checked = false;
        selectedLabel = "全部模板";
    }
    bool const specific = !botNavigationTemplateId.empty();
    bool const busy = !adminRequestId.empty() || !botNavigationRequestId.empty();
    bool const canOperate = allowed && !busy && revision != 0;
    auto const& navigation = botNavigationView;
    auto const& connectivity = field(navigation, "connectivity");
    auto const reportTemplate = str(navigation, "templateId");
    auto const connectivityTemplate = str(connectivity, "templateId");
    bool const connectivityCurrent =
        specific && connectivity.is_object() &&
        (connectivityTemplate.empty() ? reportTemplate.empty() || reportTemplate == botNavigationTemplateId
                                     : connectivityTemplate == botNavigationTemplateId);
    Json const* cacheEntry = nullptr;
    for (auto const& entry : list(navigation, "entries")) {
        auto const entryTemplate = str(entry, "templateId");
        if (entryTemplate == botNavigationTemplateId ||
            (entryTemplate.empty() && (reportTemplate.empty() || reportTemplate == botNavigationTemplateId))) {
            cacheEntry = &entry;
            break;
        }
    }
    auto const& notes = list(connectivity, "notes");
    std::string noteText;
    for (auto const& note : notes) {
        if (auto const* text = note.get_ptr<std::string const*>(); text && !text->empty()) {
            if (!noteText.empty()) noteText += "；";
            noteText += *text;
        }
    }
    auto const isInt = [](Json const& value) {
        return value.is_number_integer() || value.is_number_unsigned();
    };
    auto const appendInt = [&](std::string& text, Json const& source, std::string_view key, std::string_view label,
                               std::string_view suffix = {}) {
        if (!isInt(field(source, key))) return;
        text += std::string(" · ") + std::string(label) + " " + botStatInt(source, key) + std::string(suffix);
    };

    rows(r, a, 15, 22.f, [&](int i, Rect row) {
        switch (i) {
        case 0: {
            auto const note = stale ? "配置已变化；运行数据仍为最新快照，保存前请重新读取配置。"
                                    : "运行数据来自服务器快照；仅手动刷新与缓存操作会请求更新。";
            r.text(row, note, stale ? Amber : Muted, .83f);
            break;
        }
        case 1:
            r.text(row, std::format("Bot 当前 {} · 含 Bot 房间 {} · 待处理路径 {}", botStatInt(stats, "activeBots"),
                                    botStatInt(stats, "roomsWithBots"), botStatInt(stats, "pendingPaths")),
                   White, .86f);
            break;
        case 2:
            r.text(row, std::format("TPS {} · 创建峰值 {} · 已回收 {}", botStatNumber(stats, "tps", 2),
                                    botStatInt(stats, "createdPeak"), botStatInt(stats, "recycled")),
                   White, .86f);
            break;
        case 3:
            r.text(row, std::format("整服更新 {} ms (P95 {}) · BO 调度 {} ms (P95 {})",
                                    botStatNumber(stats, "serverMspt", 2), botStatNumber(stats, "serverMsptP95", 2),
                                    botStatNumber(stats, "schedulerMspt", 2), botStatNumber(stats, "schedulerMsptP95", 2)),
                   White, .86f);
            break;
        case 4:
            r.text(row, std::format("路径等待 {} ms (峰值 {}) · 内存 {} MB · 区块 {}",
                                    botStatNumber(stats, "pathWaitMs", 1), botStatNumber(stats, "pathWaitPeakMs", 1),
                                    botStatNumber(stats, "memoryMB", 1), botStatInt(stats, "loadedChunks")),
                   White, .86f);
            break;
        case 5: {
            auto const width = std::min(96.f, row.w * .32f);
            button(r, {row.x, row.y, width, row.h}, "刷新数据",
                   [this] {
                       if (screen != Screen::AdminPanel || adminTab != AdminTab::Rooms || !editingBotSettings ||
                           !botSettingsRuntimePane || !adminRequestId.empty() || !botNavigationRequestId.empty()) {
                           notify("当前无法刷新管理员数据");
                           return;
                       }
                       auto const latest = session.snapshot();
                       if (!latest->accepted || !boolean(latest->admin, "isOp") || boolean(field(latest->admin, "setup"), "active") ||
                           !str(latest->waiting, "roomId").empty() || isInActiveMatch(*latest) || isRespawnLocked(*latest)) {
                           notify("管理员权限或房间状态已变化");
                           return;
                       }
                       adminCommand({{"op", "request_snapshot"}});
                   },
                   allowed && !busy);
            r.text({row.x + width + 6.f, row.y, row.w - width - 6.f, row.h},
                   std::format("负载 {}", loadText), loadColor, .84f, Align::Right);
            break;
        }
        case 6:
            drawDropdown(
                r, row, "admin-bot-template", selectedLabel, std::move(options),
                [this, ids = std::move(optionIds)](std::size_t i) {
                    if (i < ids.size()) botNavigationTemplateId = ids[i];
                },
                false, !busy);
            break;
        case 7: {
            auto const split = (row.w + 4.f) * .5f;
            button(r, {row.x, row.y, split - 4.f, row.h}, "检查连通性",
                   [this] { requestBotNavigation("inspect", botNavigationTemplateId); }, canOperate && specific);
            button(r, {row.x + split, row.y, split - 4.f, row.h}, "检查缓存",
                   [this] { requestBotNavigation("inspect", botNavigationTemplateId); }, canOperate, Cyan);
            break;
        }
        case 8: {
            auto const split = (row.w + 4.f) * .5f;
            button(r, {row.x, row.y, split - 4.f, row.h}, "重建缓存",
                   [this] { requestBotNavigation("rebuild", botNavigationTemplateId); }, canOperate && specific, Amber);
            button(r, {row.x + split, row.y, split - 4.f, row.h}, "清除缓存",
                   [this] { requestBotNavigation("clear", botNavigationTemplateId); }, canOperate && specific, Red);
            break;
        }
        case 9: {
            std::string text = "连通性：";
            if (!connectivityCurrent) {
                text += "尚未检查当前模板";
            } else {
                text += botConnectivityState(str(connectivity, "state"));
                bool const hasSpawns = isInt(field(connectivity, "spawns"));
                bool const hasReachable = isInt(field(connectivity, "reachableSpawns"));
                if (hasSpawns && hasReachable)
                    text += " · 出生点 " + botStatInt(connectivity, "reachableSpawns") + "/" +
                            botStatInt(connectivity, "spawns");
                else if (hasSpawns)
                    text += " · 出生点 " + botStatInt(connectivity, "spawns");
                else if (hasReachable)
                    text += " · 可达出生点 " + botStatInt(connectivity, "reachableSpawns");
                appendInt(text, connectivity, "regions", "区域");
                if (isInt(field(connectivity, "spawnGoalPairs")) && isInt(field(connectivity, "reachablePairs")))
                    text += " · 连通对 " + botStatInt(connectivity, "reachablePairs") + "/" +
                            botStatInt(connectivity, "spawnGoalPairs");
                if (auto const& objective = field(connectivity, "objectiveReachable"); objective.is_boolean())
                    text += std::string(" · 目标可达 ") + (objective.get<bool>() ? "是" : "否");
                if (field(connectivity, "largestRegionPercent").is_number())
                    text += " · 最大区域 " + botStatNumber(connectivity, "largestRegionPercent", 1) + "%";
            }
            r.text(row, text, connectivityCurrent ? White : Muted, .84f);
            r.offerTooltip(row, text);
            break;
        }
        case 10: {
            auto const text =
                connectivityCurrent ? (noteText.empty() ? std::string("无附加说明") : noteText)
                                    : std::string("选择具体模板后检查连通性。");
            r.text(row, text, Muted, .82f);
            r.offerTooltip(row, text);
            break;
        }
        case 11: {
            std::string text;
            auto tint = Muted;
            if (cacheEntry) {
                auto const state = str(*cacheEntry, "state");
                text = "缓存：" + std::string(botCacheState(state));
                tint = botCacheTint(state);
                appendInt(text, *cacheEntry, "nodes", "节点");
                appendInt(text, *cacheEntry, "edges", "边");
                appendInt(text, *cacheEntry, "regions", "区域");
                if (auto const version = str(*cacheEntry, "structureVersion"); !version.empty())
                    text += " · 版本 " + version;
            } else if (!specific) {
                text = "缓存总览";
                appendInt(text, navigation, "totalEntries", "条目");
                appendInt(text, navigation, "totalBytes", "总大小");
                if (text == "缓存总览" && !list(navigation, "entries").empty())
                    text += std::format(" · 条目 {}", list(navigation, "entries").size());
                if (text == "缓存总览") text += "：尚未取得检查结果";
            } else {
                text = "缓存：尚无当前模板结果";
            }
            r.text(row, text, tint, .84f);
            r.offerTooltip(row, text);
            break;
        }
        case 12: {
            std::string text;
            if (cacheEntry) {
                text = "缓存详情";
                appendInt(text, *cacheEntry, "bytes", "大小", " 字节");
                appendInt(text, *cacheEntry, "ageSec", "已生成", " 秒");
                if (auto const lastError = str(*cacheEntry, "lastError"); !lastError.empty())
                    text += " · 错误 " + lastError;
                if (text == "缓存详情") text += "：服务端未提供大小或年龄";
            } else if (!specific) {
                text = "命中统计";
                appendInt(text, navigation, "hitCount", "命中");
                appendInt(text, navigation, "missCount", "未命中");
                appendInt(text, navigation, "queuedBuilds", "构建队列");
                if (text == "命中统计") text += "：未提供";
            } else {
                text = "可点“检查缓存”重新读取该模板缓存状态。";
            }
            r.text(row, text, Muted, .82f);
            r.offerTooltip(row, text);
            break;
        }
        case 13: {
            std::string report;
            if (navigation.is_object()) {
                report = "最近操作：" + std::string(botNavigationLabel(str(navigation, "action")));
                auto const templateId = str(navigation, "templateId");
                report += templateId.empty() ? " · 全部模板" : " · 模板 " + templateId;
                appendInt(report, navigation, "totalEntries", "条目");
                appendInt(report, navigation, "totalBytes", "总大小");
                appendInt(report, navigation, "hitCount", "命中");
                appendInt(report, navigation, "missCount", "未命中");
                appendInt(report, navigation, "queuedBuilds", "队列");
            } else {
                report = "尚未执行缓存检查或管理操作。";
            }
            r.text(row, report, Muted, .82f);
            r.offerTooltip(row, report);
            break;
        }
        case 14:
            r.text(row, "重建与清除仅针对所选模板；操作经服务器复验权限、场景与配置修订。", Muted, .82f);
            break;
        }
    });
}
