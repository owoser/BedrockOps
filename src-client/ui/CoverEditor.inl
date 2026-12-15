// Native OP-only map presentation editor. HTTPS validation and fetching are owned by the shared client cover cache.
namespace {
Json const& adminCoverTemplate(ClientSnapshot const& s, std::string_view id) {
    static Json const missing;
    auto const& items = list(s.admin, "templates");
    auto const it = std::ranges::find_if(items, [id](Json const& row) { return str(row, "id") == id; });
    return it == items.end() ? missing : *it;
}

constexpr auto missingPresentationRevision = std::numeric_limits<std::uint64_t>::max();
std::uint64_t coverPresentationRevision(Json const& row, std::string_view fieldName) {
    return integer<std::uint64_t>(row, fieldName, missingPresentationRevision);
}

std::string_view trimCoverInput(std::string_view text) {
    auto const first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

// The server is authoritative for path restrictions and may additionally refuse reserved filenames.
bool validCoverFilename(std::string_view name) {
    if (name.empty() || name.size() > 128 || name.starts_with('.') || name.ends_with('.') ||
        name.ends_with(' ') || name.find_first_of("/\\:*?<>|\"") != std::string_view::npos) return false;
    auto const dot = name.find_last_of('.');
    if (dot == std::string_view::npos) return false;
    auto const extension = lower(std::string(name.substr(dot)));
    return extension == ".png" || extension == ".jpg" || extension == ".jpeg";
}

bool adminHasCover(Json const& presentation) {
    return boolean(presentation, "coverDisabled") || str(field(presentation, "cover"), "source", "none") != "none";
}

std::size_t coverDescriptionSize(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](unsigned char c) { return (c & 0xc0) != 0x80; }));
}

std::uint64_t nextCoverPreviewRevision() {
    // Reserved process-local namespace. Repeated clicks on the same URL must issue fresh requests,
    // but old/fallback pixels never authorize saving a draft (only exact Ready does).
    constexpr auto previewBit = bedrockops::covers::kDraftRevisionBit;
    static std::atomic_uint64_t sequence{0};
    return previewBit | (sequence.fetch_add(1, std::memory_order_relaxed) & (previewBit - 1));
}
} // namespace

bool ClientUiHost::Impl::coverEditorAuthorized(ClientSnapshot const& s) const {
    return screen == Screen::AdminPanel && s.accepted && boolean(s.admin, "isOp") && !hasRoomMembership(s) &&
           !isInActiveMatch(s) && !isRespawnLocked(s) && !boolean(field(s.admin, "setup"), "active") &&
           !boolean(field(s.lobby, "buildProgress"), "active") && !buildRequested;
}

void ClientUiHost::Impl::resetAdminCoverEditor() {
    coverDraft = {};
    coverDescription.clear();
    coverUrl.clear();
}

void ClientUiHost::Impl::openAdminCoverEditor(std::string const& id) {
    auto const current = session.snapshot();
    if (!coverEditorAuthorized(*current) || !adminRequestId.empty() || !coverDraft.requestId.empty()) return;
    auto const& item = adminCoverTemplate(*current, id);
    auto const revision = coverPresentationRevision(item, "presentationRevision");
    if (id.empty() || revision == missingPresentationRevision) {
        notify("无法核对模板资料，请刷新后重试。");
        return;
    }
    auto const& templates = list(current->admin, "templates");
    auto const selected = std::ranges::find_if(templates, [&id](Json const& row) { return str(row, "id") == id; });
    auto const offset = selected == templates.end() ? 0 : static_cast<int>(selected - templates.begin());
    resetAdminCoverEditor();
    blur();
    closeDropdown();
    coverDraft.id = id;
    coverDraft.epoch = current->connectionEpoch;
    coverDraft.revision = revision;
    coverDraft.requestDeadline = ClientClock::now() + 12s;
    coverDraft.galleryOffset = offset;
    dialog = Dialog::CoverEditor;
}

void ClientUiHost::Impl::coverInputChanged(Input in) {
    if (dialog != Dialog::CoverEditor || in != Input::CoverUrl) return;
    coverDraft.previewRevision = 0;
    coverDraft.previewShown = false;
    coverDraft.previewInput.clear();
    coverDraft.previewUrl.clear();
    coverDraft.note.clear();
}

void ClientUiHost::Impl::startAdminCoverPreview() {
    using namespace bedrockops::covers;
    auto const s = session.snapshot();
    if (dialog != Dialog::CoverEditor || !coverEditorAuthorized(*s) || s->connectionEpoch != coverDraft.epoch ||
        coverDraft.mode != CoverDraftMode::Remote || !coverDraft.loaded || coverDraft.stale ||
        !coverDraft.requestId.empty() || coverDraft.awaitingSnapshot ||
        coverPresentationRevision(adminCoverTemplate(*s, coverDraft.id), "presentationRevision") != coverDraft.revision)
        return;
    auto const input = trimCoverInput(coverUrl);
    auto const parsed = validateRemoteUrl(input, boolean(s->admin, "allowHttpMapCovers"));
    coverDraft.note.clear();
    if (!parsed) {
        coverDraft.note = "请输入公开的 PNG 或 JPEG 直链，不含参数、片段或登录信息。";
        coverDraft.noteTint = Amber;
        return;
    }
    if (!remoteCoversAllowed) {
        openCoverConsent();
        return;
    }
    if (!parsed->https && !httpCoversAllowed) {
        coverDraft.note = "明文 HTTP 需要在客户端设置中单独允许。";
        coverDraft.noteTint = Amber;
        return;
    }
    blur();
    coverDraft.previewUrl = parsed->url;
    coverDraft.previewInput = coverUrl;
    coverDraft.previewShown = false;
    coverDraft.previewRevision = nextCoverPreviewRevision();
    coverDraft.previewDeadline = ClientClock::now() + 20s;
    (void)coverCache().request({CoverSource::Remote, coverDraft.previewUrl, coverDraft.previewRevision, {}},
                               CoverSize::Preview);
}

void ClientUiHost::Impl::submitAdminCover() {
    using namespace bedrockops::covers;
    auto const s = session.snapshot();
    auto& draft = coverDraft;
    if (dialog != Dialog::CoverEditor || !coverEditorAuthorized(*s) || s->connectionEpoch != draft.epoch ||
        !draft.loaded || draft.stale || draft.awaitingSnapshot || !draft.requestId.empty() ||
        !adminRequestId.empty() ||
        coverPresentationRevision(adminCoverTemplate(*s, draft.id), "presentationRevision") != draft.revision) return;
    if (coverDescriptionSize(coverDescription) > 120 || coverDescription.size() > 480) return;
    Json data{{"op", "set_template_presentation"}, {"id", draft.id}, {"expectedRevision", draft.revision},
              {"description", coverDescription}, {"coverAction", "keep"}};
    if (draft.mode == CoverDraftMode::Remove && adminHasCover(draft.original)) {
        data["coverAction"] = "remove";
    } else if (draft.mode == CoverDraftMode::Local && !trimCoverInput(coverUrl).empty()) {
        auto const filename = trimCoverInput(coverUrl);
        if (!boolean(s->admin, "allowLocalCoverImport") || !validCoverFilename(filename)) return;
        data["coverAction"] = "local";
        data["filename"] = filename;
    } else if (draft.mode == CoverDraftMode::Remote && (draft.previewRevision || coverUrl != draft.originalUrl)) {
        auto const ref = CoverRef{CoverSource::Remote, draft.previewUrl, draft.previewRevision, {}};
        if (!remoteCoversAllowed || !draft.previewRevision || !draft.previewShown || coverUrl != draft.previewInput ||
            (ref.url.starts_with("http://") && (!httpCoversAllowed || !boolean(s->admin, "allowHttpMapCovers"))) ||
            coverCache().status(ref) != CoverStatus::Ready) return;
        auto const preview = coverCache().request(ref, CoverSize::Preview);
        if (!preview || !isSha256(preview->sha256)) return;
        data["coverAction"] = "remote";
        data["url"] = ref.url;
        data["sha256"] = preview->sha256; // Identity only; the image is never sent to the game server.
    }
    if (data["coverAction"] == "keep" && coverDescription == draft.originalDescription) return;
    auto requestId = nonce();
    data["requestId"] = requestId;
    blur();
    if (!session.sendRoomAction(Room::AdminCommand, std::move(data))) {
        draft.note = "未能发出保存请求，原资料未改动。";
        draft.noteTint = Red;
        return;
    }
    draft.requestId = std::move(requestId);
    draft.requestDeadline = ClientClock::now() + 35s; // Independent-server local validation may take up to 30 seconds.
    draft.note = "已提交，等待服务器确认…";
    draft.noteTint = Amber;
}

void ClientUiHost::Impl::drawCoverEditor(UiRenderer& r, ClientSnapshot const& s) {
    using namespace bedrockops::covers;
    auto& draft = coverDraft;
    if (draft.id.empty() || draft.epoch != s.connectionEpoch || !coverEditorAuthorized(s)) {
        dismissDialog();
        if (mapCoverOpen) (void)closeTopCoverLayer();
        notify("管理员权限或操作场景已变化。");
        return;
    }

    auto const now = ClientClock::now();
    if (!draft.requestId.empty()) {
        auto const ackSnapshot = str(s.admin, "requestId") == draft.requestId;
        auto const ackFeedback = str(s.roomFeedback, "code") == "admin:" + draft.requestId;
        if (ackSnapshot || ackFeedback) {
            auto const& receipt = ackSnapshot ? s.admin : s.roomFeedback;
            auto const ok = boolean(receipt, "ok");
            auto const reply = str(receipt, "message");
            draft.requestId.clear();
            if (ok) {
                draft.awaitingSnapshot = true;
                draft.requestDeadline = now + 8s;
                draft.previewRevision = 0;
                draft.note = "保存成功，正在同步模板封面。";
                draft.noteTint = Green;
                session.invalidateMapPresentation();
            } else {
                draft.note = reply.empty() ? "保存失败，原资料未改动。" : "保存失败 · " + reply;
                draft.noteTint = Red;
            }
        } else if (now >= draft.requestDeadline) {
            draft.requestId.clear();
            draft.stale = true;
            draft.note = "未收到回执；请重新读取服务器资料，不要重复提交。";
            draft.noteTint = Red;
            adminCommand({{"op", "request_snapshot"}});
        }
    }

    auto const& item = adminCoverTemplate(s, draft.id);
    auto const rowRevision = coverPresentationRevision(item, "presentationRevision");
    if (draft.awaitingSnapshot && now >= draft.requestDeadline) {
        draft.awaitingSnapshot = false;
        draft.stale = true;
        draft.note = "保存已确认；尚未同步，新打开时请核对最新资料。";
        draft.noteTint = Amber;
        adminCommand({{"op", "request_snapshot"}});
    } else if (draft.requestId.empty() && !draft.awaitingSnapshot && rowRevision != draft.revision) {
        if (!draft.stale) draft.note = "模板资料已变更，请重新读取后再编辑。";
        draft.stale = true;
        draft.noteTint = Amber;
    }
    if ((!draft.loaded || draft.awaitingSnapshot) && !draft.stale && rowRevision != missingPresentationRevision) {
        auto current = mapPresentation(net::MapPresentationScope::Admin, draft.id, rowRevision);
        if (coverPresentationRevision(current, "revision") == rowRevision &&
            (!draft.awaitingSnapshot || rowRevision != draft.revision)) {
            auto const saved = draft.awaitingSnapshot;
            draft.loaded = true;
            draft.awaitingSnapshot = false;
            draft.revision = rowRevision;
            draft.original = std::move(current);
            draft.originalDescription = str(draft.original, "description");
            draft.originalUrl = str(field(draft.original, "cover"), "url");
            coverDescription = draft.originalDescription;
            coverUrl = draft.originalUrl;
            draft.mode = CoverDraftMode::Remote;
            draft.previewRevision = 0;
            if (saved) draft.note = "已保存 · 原地图与房间规则未更改。";
        }
    }
    if (!draft.loaded && !draft.stale && now >= draft.requestDeadline) {
        draft.stale = true;
        draft.note = "未能读取封面资料，请重试。";
        draft.noteTint = Amber;
    }
    auto const name = str(item, "displayName", draft.id);
    bool const hasCover = adminHasCover(draft.original);
    bool const pending = !draft.requestId.empty() || draft.awaitingSnapshot;
    bool const editable = draft.loaded && !draft.stale && !pending && adminRequestId.empty();
    bool const localAllowed = boolean(s.admin, "allowLocalCoverImport");
    bool const remote = draft.mode == CoverDraftMode::Remote;
    bool const local = draft.mode == CoverDraftMode::Local;
    bool const removing = draft.mode == CoverDraftMode::Remove;
    bool const edited = draft.loaded && (coverDescription != draft.originalDescription ||
        (remote ? coverUrl != draft.originalUrl || draft.previewRevision != 0 : local ? !coverUrl.empty() : true));
    auto const ref = CoverRef{CoverSource::Remote, draft.previewUrl, draft.previewRevision, {}};
    bool const previewCurrent = editable && remote && coverUrl == draft.previewInput && ref.revision != 0 &&
                                remoteCoversAllowed && (!ref.url.starts_with("http://") ||
                                    (httpCoversAllowed && boolean(s.admin, "allowHttpMapCovers")));
    auto const previewStatus = previewCurrent ? coverCache().status(ref) : CoverStatus::Hidden;
    auto const timedOut = previewCurrent && now >= draft.previewDeadline && previewStatus != CoverStatus::Ready;
    if (previewCurrent && coverDrawAllowed && !timedOut && previewStatus != CoverStatus::Ready &&
        previewStatus != CoverStatus::Failed) (void)coverCache().request(ref, CoverSize::Preview);
    if (timedOut) {
        // A completion after the deadline is no longer tied to a live draft action.
        draft.previewRevision = 0;
        draft.note = "预览超时，原封面未变；可重新预览。";
        draft.noteTint = Amber;
        draft.previewShown = false; // A description-only save cannot apply this URL.
    }
    bool const previewReady = previewCurrent && !timedOut && previewStatus == CoverStatus::Ready;
    bool const canPreview = editable && remote && !trimCoverInput(coverUrl).empty() &&
                            (!previewCurrent || timedOut || previewStatus == CoverStatus::Ready ||
                             previewStatus == CoverStatus::Failed);

    auto const w = std::min(r.width - 12.f, 504.f);
    auto const h = std::min(r.height - 8.f, 306.f);
    if (w < 185.f || h < 162.f) {
        r.text({6, (r.height - 20.f) * .5f, r.width - 12.f, 20}, "请扩大窗口或按退出键返回", Amber, .90f, Align::Center);
        return;
    }
    Rect const panel{(r.width - w) * .5f, (r.height - h) * .5f, w, h};
    constexpr float pad = 7.f, gap = 6.f;
    bool const wide = w >= 362.f;
    auto const galleryW = wide ? std::clamp(w * .30f, 101.f, 146.f) : 0.f;
    auto const top = panel.y + 27.f;
    auto const left = panel.x + pad + (wide ? galleryW + gap : 0.f);
    auto const formW = panel.x + panel.w - pad - left;
    auto const footerY = panel.y + h - 24.f;
    r.drawPanel(panel, Cyan);
    r.fill({panel.x + pad, panel.y + 5.f, 2.f, 15.f}, Cyan);
    r.text({panel.x + pad + 6.f, panel.y + 3.f, panel.w - 46.f, 19.f}, "地图模板 · 配置封面", White, 1.11f);
    button(r, {panel.x + panel.w - 27.f, panel.y + 4.f, 19.f, 16.f}, "×", [this] { dismissDialog(); }, !pending);

    auto const& templates = list(s.admin, "templates");
    auto const chooseTemplate = [this, edited](std::string const& id) {
        if (id == coverDraft.id) return;
        if (edited) {
            coverDraft.note = "有未保存的修改；请先保存，或取消后重新选择模板。";
            coverDraft.noteTint = Amber;
        } else {
            openAdminCoverEditor(id);
        }
    };
    if (wide) {
        Rect const gallery{panel.x + pad, top, galleryW, footerY - top - 6.f};
        r.fill(gallery, Back);
        scrollRows(r, gallery.inset(2.f), static_cast<int>(templates.size()), 34.f, draft.galleryOffset,
                   draft.galleryLimit, [&](int index, Rect row) {
            auto const& t = templates[static_cast<std::size_t>(index)];
            auto const id = str(t, "id");
            auto const presentation = mapPresentation(net::MapPresentationScope::Admin, id,
                                                     coverPresentationRevision(t, "presentationRevision"));
            auto const selected = id == draft.id;
            r.drawCard(row, selected);
            auto const thumb = Rect{row.x + 3.f, row.y + 4.f, 40.f, row.h - 8.f};
            (void)drawMapCover(r, thumb, presentation, CoverFit::Thumbnail);
            r.text({row.x + 47.f, row.y + 2.f, row.w - 50.f, 14.f}, str(t, "displayName", id), White, .87f);
            r.text({row.x + 47.f, row.y + 16.f, row.w - 50.f, 12.f},
                   !presentation.is_object() ? "正在同步" : adminHasCover(presentation) ? "已配置封面" : "未配置封面",
                   selected ? Cyan : Muted, .78f);
            if (!pending) targets.push_back({row, [chooseTemplate, id] { chooseTemplate(id); }, false});
        });
    }

    float artY = top;
    if (!wide) {
        r.text({left, top - 2.f, formW, 13.f}, name, Cyan, .92f);
        artY += 12.f;
    }
    auto const artH = std::min(139.f, std::max(26.f, footerY - artY - 90.f));
    Rect const art{left, artY, formW, artH};
    Json shown = removing ? Json{} : draft.original;
    if (previewReady && coverDrawAllowed) {
        Json preview{{"description", coverDescription},
                     {"cover", {{"source", "remote"}, {"url", ref.url}, {"revision", ref.revision}, {"sha256", ""}}}};
        draft.previewShown = drawMapCover(r, art, preview, CoverFit::Card);
        if (draft.previewShown) shown = std::move(preview);
    }
    auto const ready = previewReady && draft.previewShown;
    if (!ready || !coverDrawAllowed) (void)drawMapCover(r, art, shown, CoverFit::Card);
    auto const filename = trimCoverInput(coverUrl);
    bool const canSave = editable && edited && coverDescriptionSize(coverDescription) <= 120 &&
        (removing || (local ? coverUrl.empty() || (localAllowed && validCoverFilename(filename))
                            : (coverUrl == draft.originalUrl && !draft.previewRevision) || ready));
    if (wide || art.h >= 48.f) {
        r.text({art.x + 5.f, art.y + art.h - 17.f, art.w - 88.f, 15.f}, name, White, 1.08f);
    }
    if (str(field(shown, "cover"), "source", "none") != "none") {
        button(r, {art.x + art.w - 64.f, art.y + 3.f, 61.f, 15.f}, "放大查看",
               [this, shown = std::move(shown), name, id = draft.id, revision = draft.revision] {
                   openMapCover(shown, name, false, net::MapPresentationScope::Admin, id, revision);
               }, !pending && !draft.stale);
    }
    auto const setMode = [this](CoverDraftMode mode) {
        if (coverDraft.mode == mode) return;
        blur();
        coverDraft.mode = mode;
        coverInputChanged(Input::CoverUrl);
        coverUrl = mode == CoverDraftMode::Remote ? coverDraft.originalUrl : std::string{};
    };
    auto y = art.y + art.h + 4.f;
    auto const optionW = std::min({formW * .55f, formW - 82.f, 133.f});
    auto const source = remote ? "图片直链" : local ? "服务器本地图片" : "待移除封面";
    if (localAllowed || !remote) {
        drawDropdown(r, {left, y, optionW, 15.f}, "admin-cover-source", source,
                     {{"图片直链", remote}, {"服务器本地图片", local, localAllowed}},
                     [setMode](std::size_t i) { setMode(i == 0 ? CoverDraftMode::Remote : CoverDraftMode::Local); },
                     false, editable);
    } else {
        r.text({left, y, optionW, 15.f}, source, White, .86f);
    }
    if (hasCover || draft.previewRevision || removing) {
        button(r, {left + formW - 78.f, y, 78.f, 15.f}, removing ? "保留原封面" : "移除封面",
               [setMode, removing] { setMode(removing ? CoverDraftMode::Remote : CoverDraftMode::Remove); },
               editable, removing ? Cyan : Red);
    } else if (localAllowed) {
        r.offerTooltip({left, y, optionW, 15.f}, "独立服务器可从 data/map_covers/ 导入本地图片。");
    }
    y += 17.f;
    if (!removing) {
        constexpr float previewW = 53.f, pasteW = 35.f, spacing = 3.f;
        auto const actionW = remote ? previewW + pasteW + 2 * spacing : 0.f;
        auto const input = Rect{left, y, formW - actionW, 17.f};
        auto const placeholder = remote ? "https://…（PNG 或 JPEG）" : "data/map_covers/ 内的图片文件名";
        if (editable) textBox(r, input, Input::CoverUrl, placeholder);
        else r.drawTextInput(input, coverUrl, placeholder, false, false);
        if (remote) {
            Rect const paste{input.x + input.w + spacing, y, pasteW, 17.f};
            r.drawButton(paste, "粘贴", editable);
            if (editable) targets.push_back({paste, [this, input] {
                auto const latest = session.snapshot();
                if (!coverEditorAuthorized(*latest) || coverDraft.epoch != latest->connectionEpoch ||
                    coverDraft.mode != CoverDraftMode::Remote || !coverDraft.loaded || coverDraft.stale ||
                    coverDraft.awaitingSnapshot || !coverDraft.requestId.empty() || !adminRequestId.empty() ||
                    coverPresentationRevision(adminCoverTemplate(*latest, coverDraft.id), "presentationRevision") !=
                        coverDraft.revision) return;
                auto const replace = focused != Input::CoverUrl;
                focus(Input::CoverUrl, {input.x * panelScale, input.y * panelScale,
                                        input.w * panelScale, input.h * panelScale});
                if (replace) edit.selectAll(coverUrl);
                pasteInput();
            }, true});
            r.offerTooltip(paste, "粘贴到光标或替换选区 · 可用 Ctrl+V");
            auto const reloading = !draft.originalUrl.empty() && trimCoverInput(coverUrl) == draft.originalUrl;
            Rect const preview{left + formW - previewW, y, previewW, 17.f};
            button(r, preview, reloading ? "重新拉取" : "预览", [this] { startAdminCoverPreview(); }, canPreview, Cyan);
            r.offerTooltip(preview, "客户端直连图床，可见你的 IP；预览校验后才能保存，不上传图片。推荐 16∶9 横图。");
        }
    } else {
        r.text({left, y, formW, 17.f}, "确认保存后显示默认占位图，地图简介可以保留。", Amber, .84f);
    }
    y += 20.f;
    auto const description = Rect{left, y, formW - 50.f, 17.f};
    if (editable) textBox(r, description, Input::CoverDescription, "地图简介（选填）");
    else r.drawTextInput(description, coverDescription, "地图简介（选填）", false, false);
    r.text({left + formW - 48.f, y, 48.f, 17.f}, std::format("{}/120", coverDescriptionSize(coverDescription)),
           Muted, .82f, Align::Right);

    std::string_view message = draft.note;
    Color tint = draft.noteTint;
    if (message.empty()) {
        if (!draft.loaded) message = "正在读取该模板的封面资料…";
        else if (boolean(draft.original, "coverDisabled") && !previewCurrent && !local && !removing)
            message = "原封面被服务器设置停用，可替换或移除。";
        else if (ready) { message = "图片已通过预览校验，请确认保存。"; tint = Green; }
        else if (previewReady) { message = "图片已校验，等待在此窗口显示。"; tint = Amber; }
        else if (previewCurrent && previewStatus == CoverStatus::Failed) {
            message = "无法载入或验证图片，原封面未变。";
            tint = Red;
        } else if (previewCurrent && !timedOut) { message = "管理员客户端正在直连图床预览…"; tint = Cyan; }
        else if (local) message = "仅独立服务器导入；校验失败不会替换原封面。";
        else message = "外链由客户端直连图床，图片不经过游戏服。";
    }
    auto const messageBox = Rect{left, y + 18.f, formW, 13.f};
    r.text(messageBox, message, tint, .82f);
    r.offerTooltip(messageBox, message);

    r.fill({panel.x + pad, footerY - 2.f, panel.w - 2.f * pad, .6f}, Line);
    auto const saveW = 82.f;
    auto const saveX = panel.x + w - pad - saveW;
    button(r, {saveX - 53.f, footerY + 1.f, 49.f, 18.f}, pending ? "关闭" : "取消",
           [this] { dismissDialog(); }, !pending);
    if (draft.stale) {
        button(r, {saveX, footerY + 1.f, saveW, 18.f}, "重新读取", [this] {
            auto const id = coverDraft.id;
            if (coverPresentationRevision(adminCoverTemplate(*session.snapshot(), id), "presentationRevision") ==
                missingPresentationRevision) { dismissDialog(); return; }
            session.invalidateMapPresentation();
            openAdminCoverEditor(id);
        }, true, Amber);
    } else {
        auto const saveLabel = pending ? "等待服务器" : removing ? "确认移除" : local && !coverUrl.empty()
                                                               ? "确认导入" : "确认保存";
        button(r, {saveX, footerY + 1.f, saveW, 18.f}, saveLabel,
               [this] { submitAdminCover(); }, canSave, Amber);
    }
}
