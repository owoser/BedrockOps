// Included after Play.inl: the creation dialog shares its map presentation primitives.
namespace {
std::array<bool, 4> playTemplateModes(Json const& item) {
    std::array<bool, 4> allowed{};
    for (auto const& entry : list(item, "modes")) {
        auto const* value = entry.get_ptr<std::string const*>();
        if (!value) continue;
        auto const code = *value == "td" ? std::string_view{"tdm"} : std::string_view{*value};
        auto const found = std::ranges::find(modes, code);
        if (found != modes.end()) allowed[static_cast<std::size_t>(found - modes.begin())] = true;
    }
    return allowed;
}

bool playTemplateAvailable(Json const& item) {
    return !str(item, "templateId").empty() && !boolean(item, "maintenance") &&
           std::ranges::any_of(playTemplateModes(item), std::identity{});
}
} // namespace

void ClientUiHost::Impl::drawCreateRoom(UiRenderer& r, ClientSnapshot const& s) {
    auto const& templates = list(s.rooms, "templates");
    auto current = std::ranges::find_if(templates, [this](Json const& item) {
        return str(item, "templateId") == selectedTemplate && playTemplateAvailable(item);
    });
    if (current == templates.end()) {
        current = std::ranges::find_if(templates, playTemplateAvailable);
        selectedTemplate = current == templates.end() ? std::string{} : str(*current, "templateId");
    }
    auto const allowed = current != templates.end() ? playTemplateModes(*current) : std::array<bool, 4>{};
    mode = std::clamp(mode, 0, static_cast<int>(modes.size()) - 1);
    if (!allowed[static_cast<std::size_t>(mode)]) {
        auto const first = std::ranges::find(allowed, true);
        if (first != allowed.end()) mode = static_cast<int>(first - allowed.begin());
    }
    bool const wide = r.width >= 479.f;
    auto const w = std::min(r.width - 20.f, wide ? 578.f : 441.f);
    auto const h = std::min(r.height - 20.f, wide ? 332.f : 352.f);
    constexpr float pad = 10.f, gap = 6.f, ruleH = 21.f;
    auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
    auto const left = x + pad, right = x + w - pad, top = y + 32.f, foot = y + h - 29.f;
    r.drawPanel({x, y, w, h}, Cyan);
    r.fill({x + 1.f, y + 1.f, w - 2.f, 25.f}, Card);
    playHeading(r, {left, y + 4.f, w - 2.f * pad - 24.f, 19.f}, "创建房间");
    button(r, {right - 21.f, y + 4.f, 21.f, 19.f}, "×", [this] { dismissDialog(); });

    auto const galleryW = wide ? (w - 2.f * pad - gap) * .34f : w - 2.f * pad;
    textBox(r, {left, top, galleryW, 19.f}, Input::CreateSearch, "搜索地图模板");
    auto const mapsY = top + 23.f;
    auto const galleryH = wide ? foot - mapsY - 8.f : 64.f;
    Rect const maps{left, mapsY, galleryW, galleryH};
    createMapBounds = maps;
    auto const q = lower(createSearch);
    std::vector<Json const*> visible;
    for (auto const& item : templates) {
        auto const id = str(item, "templateId");
        if (!id.empty() && matches(q, playMapName(item), id)) visible.push_back(&item);
    }
    if (visible.empty()) {
        auto const message = s.rooms.is_object() ? q.empty() ? "没有可用地图模板" : "未找到匹配的地图" : "正在同步地图目录…";
        r.text(maps, message, Muted, 1.f, Align::Center);
    }
    int const columns = wide ? 1 : 2;
    float const step = wide ? 45.f : 32.f;
    auto const total = static_cast<int>(visible.size());
    scrollRows(r, maps, (total + columns - 1) / columns, step, createMapOffset, createMapLimit,
               [&](int i, Rect row) {
        float const cellW = (row.w - static_cast<float>(columns - 1) * gap) / static_cast<float>(columns);
        for (int col = 0; col < columns && i * columns + col < total; ++col) {
            auto const& item = *visible[static_cast<std::size_t>(i * columns + col)];
            auto const id = str(item, "templateId"), name = playMapName(item);
            bool const ready = playTemplateAvailable(item), selected = id == selectedTemplate;
            Rect const cell{row.x + static_cast<float>(col) * (cellW + gap), row.y, cellW, row.h};
            button(cell, [this, id] { selectedTemplate = id; }, ready, [&] {
                r.drawCard(cell, selected || (ready && cell.contains(r.mouse)));
                if (selected) r.fill({cell.x, cell.y + 1.f, 2.f, cell.h - 2.f}, Cyan);
                auto const artW = std::min(cell.w * .43f, (cell.h - 8.f) * 1.65f);
                Rect const thumbnail{cell.x + 4.f, cell.y + 4.f, artW, cell.h - 8.f};
                auto const presentation = mapPresentation(MapScope::Template, id, playMapRevision(item));
                drawMapCover(r, thumbnail, presentation, CoverFit::Thumbnail);
                auto const textX = thumbnail.x + thumbnail.w + 5.f, textW = cell.x + cell.w - textX - 4.f;
                auto const choices = std::ranges::count(playTemplateModes(item), true);
                r.text({textX, cell.y + 2.f, textW, cell.h * .51f - 1.f}, name, ready ? White : Muted, 1.f);
                r.text({textX, cell.y + cell.h * .51f, textW, cell.h * .49f - 2.f},
                       ready ? std::format("{}–{} 人 · {} 种模式", integer(item, "minPlayers", 2), integer(item, "maxPlayers", 16), choices) :
                               boolean(item, "maintenance") ? "维护中" : "不可用", Muted, .87f);
            });
        }
    });

    auto const detailsX = wide ? left + galleryW + gap : left, detailsW = right - detailsX;
    auto const detailsY = wide ? top : mapsY + galleryH + gap;
    auto const rulesY = foot - (wide ? 82.f : 69.f);
    auto const imageH = std::clamp(rulesY - detailsY - (wide ? 36.f : 29.f), 46.f, 182.f);
    Rect const image{detailsX, detailsY, detailsW, imageH};
    auto const name = current != templates.end() ? playMapName(*current) : std::string{"请选择可用地图"};
    auto const revision = current != templates.end() ? playMapRevision(*current) : 0;
    auto const presentation = current != templates.end() ? mapPresentation(MapScope::Template, selectedTemplate, revision) : Json{};
    r.fill(image, Line);
    r.fill(image.inset(1.f), Back);
    // Keep the whole image in the enlargement overlay; the preview fills its banner without distortion.
    auto const coverReady = drawMapCover(r, image.inset(1.f), presentation, CoverFit::Card);
    auto const mapNameH = wide ? 25.f : 18.f;
    r.text({image.x + 8.f, image.y + image.h - mapNameH - 14.f, image.w - 16.f, mapNameH},
           name, White, wide ? 1.37f : 1.12f);
    if (current != templates.end())
        r.text({image.x + 8.f, image.y + image.h - 14.f, image.w - 16.f, 12.f},
               playMapFacts(*current, integer(*current, "maxPlayers", 16)), White, .88f);
    if (coverReady) {
        button(image, [this, presentation, name, id = selectedTemplate, revision] {
            openMapCover(presentation, name, false, MapScope::Template, id, revision);
        }, true, [&] {
            playCoverPill(r, {right - 61.f, image.y + 5.f, 56.f, 15.f}, "放大查看", image.contains(r.mouse) ? Cyan : White);
        });
    }
    auto const descY = image.y + image.h + 3.f;
    if (current != templates.end())
        playMapDescription(r, {detailsX, descY, detailsW, rulesY - descY - 3.f}, presentation);

    auto const modeW = (detailsW - 3.f * 3.f) / static_cast<float>(modes.size());
    for (std::size_t i = 0; i < modes.size(); ++i) {
        Rect const b{detailsX + static_cast<float>(i) * (modeW + 3.f), rulesY, modeW, ruleH};
        if (allowed[i]) tabButton(r, b, modeLabel(modes[i]), static_cast<int>(i) == mode, [this, i] { mode = static_cast<int>(i); });
        else r.drawButton(b, modeLabel(modes[i]), false);
    }
    auto const privacyW = std::min(83.f, detailsW * .35f);
    button(r, {detailsX, rulesY + ruleH + 4.f, privacyW, ruleH}, privateRoom ? "私密练习" : "公开房间",
           [this] { privateRoom = !privateRoom; }, true, privateRoom ? Amber : Cyan);
    textBox(r, {detailsX + privacyW + gap, rulesY + ruleH + 4.f, detailsW - privacyW - gap, ruleH},
            Input::CreatePassword, "房间密码（选填）", true);
    r.text({detailsX, rulesY + 49.f, detailsW, 14.f}, privateRoom ? "私密练习不计排位和经济奖励" :
                                                                  "设置密码后，使用房间码加入也须验证", Muted, .86f);
    r.fill({x + 1.f, foot - 5.f, w - 2.f, 1.f}, Line);
    if (coverReady) r.text({left, foot, w - 2.f * pad - 143.f, 20.f}, "可点击图片查看完整封面", Muted, .86f);
    button(r, {right - 128.f, foot, 53.f, 20.f}, "取消", [this] { dismissDialog(); });
    auto const ready = current != templates.end() && allowed[static_cast<std::size_t>(mode)] && playLobbyAllowed(s) &&
                       !buildRequested && !buildCancelling;
    Rect const submit{right - 70.f, foot, 70.f, 20.f};
    button(submit, [this] {
        auto const latest = session.snapshot();
        auto const& entries = list(latest->rooms, "templates");
        auto const selected = std::ranges::find_if(entries, [this](Json const& v) {
            return str(v, "templateId") == selectedTemplate;
        });
        if (!playLobbyAllowed(*latest) || buildRequested || buildCancelling || selected == entries.end() ||
            !playTemplateAvailable(*selected) || !playTemplateModes(*selected)[static_cast<std::size_t>(mode)]) return;
        if (!session.sendRoomAction(Room::CreateRoom, {{"templateId", selectedTemplate},
                                   {"mode", modes[static_cast<std::size_t>(mode)]},
                                   {"isPrivate", privateRoom}, {"password", password}})) {
            notify("创建请求未发出 · 会话未就绪");
            return;
        }
        buildFeedbackSeq = latest->roomFeedbackSeq;
        buildRequested = true;
        buildRequestDeadline = ClientClock::now() + 10s;
        auto const name = playMapName(*selected);
        auto const templateId = selectedTemplate;
        dismissDialog();
        buildTemplateId = templateId;
        buildTemplateName = name;
        dialog = Dialog::BuildProgress;
    }, ready, [&] { playPrimary(r, submit, "创建房间", ready); });
}
