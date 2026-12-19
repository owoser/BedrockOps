// BO owns the presentation; TaCZ owns the game values and chart scale.
namespace {
constexpr Color gunChartTrack{.025f, .060f, .081f};
constexpr float gunStatsActionW = 48.f, gunStatsActionGap = 2.f;

Color gunStatTint(GunStatTrend trend) {
    return trend == GunStatTrend::Better ? Green : trend == GunStatTrend::Worse ? Red : Muted;
}

void drawGunBar(UiRenderer& r, Rect track, GunStatRow const& row) {
    if (!row.diagram) return;
    auto const [base, current] = *row.diagram;
    r.fill(track, gunChartTrack);
    r.fill({track.x, track.y, track.w * base, track.h}, White);
    if (row.changed && row.trend != GunStatTrend::Neutral)
        r.fill({track.x + track.w * std::min(base, current), track.y,
                track.w * std::abs(current - base), track.h}, gunStatTint(row.trend));
}

int gunReserveMultiplier(ClientSnapshot const& s, bool secondary) {
    auto const fallback = secondary ? 3 : 6;
    auto const value = integer(s.gunsmith, secondary ? "secondaryReserveMagazines" : "primaryReserveMagazines",
                               fallback);
    return value >= 1 && value <= 32 ? value : fallback;
}

} // namespace

void ClientUiHost::Impl::gunsmithProperties(UiRenderer& r, Rect a, std::string_view gunId,
                                             Attachments const& equipped, bool /*compact*/) {
    a.h -= 23.f; // Leave the existing Save action unobscured.
    drawGunStats(r, a, gunId, equipped, false);
}

void ClientUiHost::Impl::drawGunStats(UiRenderer& r, Rect a, std::string_view gunId, Attachments const& equipped,
                                     bool expanded) {
    auto const snapshot = session.snapshot();
    auto const multiplier = gunReserveMultiplier(*snapshot, secondary);
    if (gunPreviewId != gunId || gunPreviewParts != equipped || gunPreviewReserveMultiplier != multiplier) {
        clearPreview();
        gunPreviewId = gunId;
        gunPreviewParts = equipped;
        gunPreviewReserveMultiplier = multiplier;
    }
    if (!gunId.empty() && ClientClock::now() >= gunPreviewRefresh) {
        // The public SDK has no configuration generation. Retry only while a
        // stats view is visible; a failure replaces the old projection.
        gunPreview = ClientTaczGateway::getInstance().previewGunConfig(gunId, equipped, multiplier);
        gunPropertyRowsDirty = true;
        gunPreviewRefresh = ClientClock::now() + (gunPreview.status == GunPreviewStatus::Unavailable ? 1s : 5s);
    }

    auto const right = a.x + a.w;
    Rect const filterRect{right - gunStatsActionW, a.y, gunStatsActionW, 16.f};
    Rect const zoomRect{filterRect.x - gunStatsActionGap - gunStatsActionW, a.y, gunStatsActionW, 16.f};
    bool const ready = !gunId.empty() && gunPreview.status == GunPreviewStatus::Ready;
    if (zoomRect.x - a.x >= 51.f) playHeading(r, {a.x, a.y, zoomRect.x - a.x - 3.f, 16.f}, "性能对比", Amber);
    button(r, zoomRect, expanded ? "返回" : "放大图表", [this, expanded] {
        dismissDialog();
        if (!expanded) {
            expandedStatsOffset = gunsmithStatsOffset;
            dialog = Dialog::GunStats;
        }
    }, expanded || ready);
    button(r, filterRect, statsOnlyChanges ? "查看全部" : "仅看变化", [this] {
        statsOnlyChanges = !statsOnlyChanges;
        gunPropertyRowsDirty = true;
        gunsmithStatsOffset = expandedStatsOffset = 0;
    }, (ready && gunPreview.hasFactoryBaseline) || statsOnlyChanges, statsOnlyChanges ? Cyan : Muted);
    r.offerTooltip(filterRect, statsOnlyChanges ? "恢复全部游戏属性" : "只显示与原厂不同的项目");

    Rect const sourceRect{a.x, a.y + 17.f, a.w, 12.f};
    r.text(sourceRect, ready ? "TaCZ 静态预览" : "TaCZ 静态预览 · 不可用", ready ? Cyan : Muted, .92f);
    r.offerTooltip(sourceRect, "使用已同步的 TaCZ 配置静态求值；不是持枪实测，也不会写入背包或方案。");
    Rect const area{a.x, a.y + 43.f, a.w, a.h - 61.f};
    auto& offset = expanded ? expandedStatsOffset : gunsmithStatsOffset;
    auto& limit = expanded ? expandedStatsLimit : gunsmithStatsLimit;
    if (!ready) {
        bool const exclusive = gunPreview.status == GunPreviewStatus::ExclusiveUnsupported;
        playEmpty(r, area, gunId.empty() ? "选择装备后查看属性" : exclusive ? "当前专属配置暂不支持静态预览" : "暂无性能预览",
                  gunId.empty() ? "先为当前槽位选择装备" : exclusive ? "更换为其他配置可查看预览" : "等待 TaCZ 就绪或检查当前配装");
        offset = limit = 0;
        return;
    }
    Rect const legend{a.x, a.y + 30.f, a.w, 11.f};
    if (gunPreview.hasFactoryBaseline) {
        constexpr std::array keys{std::pair{White, "原厂"}, std::pair{Green, "改善"}, std::pair{Red, "降低"}};
        for (std::size_t i = 0; i < keys.size(); ++i) {
            auto const& [tint, label] = keys[i];
            auto const x = legend.x + 29.f * static_cast<float>(i);
            r.fill({x, legend.y + 4.f, 3.5f, 3.5f}, tint);
            r.text({x + 6.f, legend.y, 23.f, legend.h}, label, Muted, .86f);
        }
        r.offerTooltip(legend, "以原厂配置为基准，红绿方向取自 TaCZ；右列是当前值，括号内是变化量。");
    } else {
        r.text(legend, "当前方案 · 无原厂对照", Muted, .88f);
        r.offerTooltip(legend, "原厂配置不可安全求值；不显示对照条或变化量。");
    }
    r.fill({a.x, a.y + 41.f, a.w, .6f}, Line);

    using Group = GunStatGroup;
    using Kind = GunPropertyLine;
    constexpr std::array groups{
        std::pair{Group::Handling, "操控与供弹"}, std::pair{Group::Ballistics, "伤害与弹道"},
        std::pair{Group::Recoil, "镜头后坐"}, std::pair{Group::Spread, "姿态扩散"},
        std::pair{Group::Movement, "移动修正"}, std::pair{Group::Effects, "附加效果"},
        std::pair{Group::Diagrams, "其他属性"},
    };
    // No comparison means there is nothing meaningful to filter.
    auto const included = [this](GunStatRow const& row) { return !statsOnlyChanges || !gunPreview.hasFactoryBaseline || row.changed; };
    if (std::exchange(gunPropertyRowsDirty, false)) {
        gunPropertyRows.clear();
        auto const& values = gunPreview.rows;
        gunPropertyRows.reserve(values.size() + groups.size() + 1);
        for (std::size_t i = 0; i < values.size(); ++i)
            if (values[i].diagram && included(values[i])) gunPropertyRows.push_back({Kind::Data, {}, i});
        if (statsSupplementExpanded) {
            for (auto const& [group, title] : groups) {
                bool header = false;
                for (std::size_t i = 0; i < values.size(); ++i) {
                    auto const& v = values[i];
                    if (v.diagram || v.group != group || !included(v)) continue;
                    if (!std::exchange(header, true)) gunPropertyRows.push_back({Kind::Group, title});
                    gunPropertyRows.push_back({Kind::Data, {}, i});
                }
            }
            if (gunPreview.diagramsOmitted && !statsOnlyChanges)
                gunPropertyRows.push_back({Kind::Notice, "部分图表缺少可用数据"});
        }
    }
    Rect const supplement{a.x, a.y + a.h - 15.f, a.w, 15.f};
    auto const hasSupplement = std::ranges::any_of(gunPreview.rows, [&](auto const& row) { return !row.diagram && included(row); }) ||
                               (gunPreview.diagramsOmitted && !statsOnlyChanges);
    if (hasSupplement) {
        r.drawCard(supplement, statsSupplementExpanded);
        r.text({supplement.x + 4.f, supplement.y, supplement.w - 18.f, supplement.h}, "补充信息", Amber, .92f);
        r.text({supplement.x + supplement.w - 14.f, supplement.y, 12.f, supplement.h}, statsSupplementExpanded ? "−" : "+",
               Amber, .92f, Align::Center);
        r.offerTooltip(supplement, statsSupplementExpanded ? "折叠补充信息" : "展开没有可靠比例的项目（只显示数据）");
        targets.push_back({supplement, [this, expanded] {
            statsSupplementExpanded = !statsSupplementExpanded;
            gunPropertyRowsDirty = true;
            auto& pos = expanded ? expandedStatsOffset : gunsmithStatsOffset;
            pos = statsSupplementExpanded ? static_cast<int>(gunPropertyRows.size()) : 0;
        }});
    }
    if (gunPropertyRows.empty()) {
        if (statsOnlyChanges && gunPreview.hasFactoryBaseline)
            r.text(area, hasSupplement ? "展开补充信息查看变动" : "与原厂相比，没有可显示的变化", Muted, .95f, Align::Center);
        else
            r.text(area, "暂无可对照图表 · 可查看补充信息", Muted, .95f, Align::Center);
        offset = limit = 0;
        return;
    }
    if (!expanded) gunsmithStatsBounds = area;
    // Below this width, even the widest embedded three-column panel would
    // leave very little room between the name and numeric columns. Give the
    // track its own line instead of squeezing it into the remaining pixels.
    auto const stacked = a.w < 224.f;
    auto const step = stacked ? 20.f : expanded ? 16.f : 14.f;
    scrollRows(r, area, static_cast<int>(gunPropertyRows.size()), step, offset, limit, [&](int index, Rect box) {
        auto const& line = gunPropertyRows[static_cast<std::size_t>(index)];
        if (line.kind != Kind::Data) {
            if (line.kind == Kind::Group) r.fill(box, Card);
            r.text({box.x + 3.f, box.y, box.w - 6.f, box.h}, line.title, line.kind == Kind::Group ? Amber : Muted, .88f);
            return;
        }
        auto const& row = gunPreview.rows[line.dataIndex];
        if (box.contains(r.mouse)) r.fill(box, Card);
        auto const changed = !row.difference.empty();
        auto const labelW = std::clamp(box.w * .27f, 70.f, 112.f);
        // Keep one scale per pane, independent of the current row's delta.
        auto const valueW = std::clamp(box.w * .34f, 78.f, 118.f);
        auto const barH = expanded ? 4.f : 3.5f;
        auto const barX = box.x + labelW + 4.f;
        if (stacked)
            drawGunBar(r, {box.x, box.y + 13.f, box.w, 4.f}, row);
        else
            drawGunBar(r, {barX, box.y + (box.h - barH) * .5f, box.w - labelW - valueW - 8.f, barH}, row);

        auto const numbersW = stacked ? box.w * (changed ? .54f : .40f)
                            : row.diagram ? valueW : box.w - labelW - 4.f;
        auto const numbersX = box.x + box.w - numbersW;
        auto const textH = stacked ? 12.f : box.h;
        auto const textScale = expanded ? 1.f : .87f;
        r.text({box.x, box.y, stacked ? box.w - numbersW - 4.f : labelW, textH}, row.label, White, textScale);
        auto const deltaW = changed ? std::clamp(numbersW * .43f, 25.f, 48.f) : 0.f;
        // Unchanged rows reserve no space for a delta. In a stacked row the
        // value is right-aligned so additional name space stays on the left.
        r.text({numbersX, box.y, numbersW - deltaW, textH}, row.value, White, textScale,
               stacked ? Align::Right : Align::Left);
        if (changed)
            r.text({box.x + box.w - deltaW + 1.f, box.y, deltaW - 1.f, textH}, "(" + row.difference + ")",
                   gunStatTint(row.trend), .85f, Align::Right);
        if (box.contains(r.mouse)) {
            auto tooltip = row.label + " · 当前 " + row.value;
            if (!row.factoryValue.empty()) tooltip += " · 原厂 " + row.factoryValue;
            if (changed) tooltip += " · 差值 " + row.difference;
            if (!row.diagram) tooltip += " · 无对照条";
            if (!row.source.empty()) tooltip += " · 来源 " + row.source;
            r.offerTooltip(box, tooltip);
        }
    });
}

void ClientUiHost::Impl::drawExpandedGunStats(UiRenderer& r, ClientSnapshot const& s) {
    if (screen != Screen::Gunsmith || inspectState != InspectState::None) { dismissDialog(); return; }
    auto const w = std::min(r.width - 20.f, 700.f), h = std::min(r.height - 20.f, 500.f);
    Rect const panel{(r.width - w) * .5f, (r.height - h) * .5f, w, h};
    r.drawPanel(panel, Amber);
    auto chart = panel.inset(10.f);
    auto const gunId = str(loadout, secondary ? "secondaryGunId" : "primaryGunId");
    auto const equipped = attachments(loadout, secondary ? "secondaryAttachments" : "primaryAttachments");
    bool const sidebar = chart.w >= 345.f;
    Rect details = chart;
    if (sidebar) {
        details.w = std::clamp(chart.w * .27f, 94.f, 164.f);
        details.h = std::min(230.f, chart.h);
        chart.x += details.w + 11.f;
        chart.w -= details.w + 11.f;
    }
    drawGunStats(r, chart, gunId, equipped, true);
    if (!sidebar) return;
    r.drawCard(details);
    auto const content = details.inset(7.f);
    r.text({content.x, content.y, content.w, 14.f}, "当前方案", Muted, .93f);
    if (gunId.empty()) return;
    auto& gateway = ClientTaczGateway::getInstance();
    auto const& weapons = list(s.gunsmith, "weapons");
    auto const found = std::ranges::find_if(weapons, [&](auto const& weapon) { return str(weapon, "gunId") == gunId; });
    auto const fallback = found != weapons.end() ? str(*found, "displayName") : std::string{};
    auto const imageH = content.w * .72f;
    Rect const preview{content.x, content.y + 19.f, content.w, imageH};
    r.fill(preview, Back);
    drawTaczPreview(r, preview.inset(4.f), gunId, false, gateway.classifyWeaponIcon(gunId));
    auto const nameY = preview.y + preview.h + 4.f;
    r.text({content.x, nameY, content.w, 17.f}, gateway.resolveDisplayName(gunId, fallback), White, 1.05f);
    r.text({content.x, nameY + 18.f, content.w, 12.f},
           std::format("方案 {} · {}", slot, secondary ? "副武器" : "主武器"), Muted, .9f);
    r.fill({content.x, nameY + 34.f, content.w, .7f}, Line);
    if (!gunPreview.fireMode.empty())
        r.text({content.x, nameY + 38.f, content.w, 13.f}, "开火模式 · " + gunPreview.fireMode, White, .91f);
    r.text({content.x, nameY + 56.f, content.w, 13.f}, gunPreview.hasFactoryBaseline ? "显示基准 · 原厂配置" : "无原厂对照",
           Muted, .9f);
}
