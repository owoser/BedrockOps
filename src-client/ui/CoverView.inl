// Shared map covers, enlarged viewer, and an explicit client privacy choice.
namespace {
using bedrockops::covers::CoverRef;
using bedrockops::covers::CoverSource;

CoverRef viewCoverRef(Json const& presentation) {
    auto const& cover = field(presentation, "cover");
    auto const source = str(cover, "source");
    auto const kind = source == "remote" ? CoverSource::Remote : source == "local" ? CoverSource::Local
                                                                                   : CoverSource::None;
    return {kind, str(cover, "url"), integer<std::uint64_t>(cover, "revision"), str(cover, "sha256")};
}

void drawMapCoverPlaceholder(UiRenderer& r, Rect box, std::string_view reason) {
    r.fill(box, Panel);
    r.fill(box.inset(1), Color{.065f, .118f, .155f});
    for (int i = 0; i < 4; ++i) {
        auto const width = box.w * (.64f + static_cast<float>(i) * .12f);
        r.fill({box.x + (box.w - width) * .5f, box.y + box.h * (.24f + .09f * i), width,
                std::max(.45f, box.h * .018f)}, Color{.16f, .26f, .31f, .70f});
    }
    auto const iconSize = std::min({18.f, box.w * .26f, box.h * .55f});
    bool const verbose = box.w >= 88.f && box.h >= 40.f;
    auto const cy = box.y + box.h * (verbose ? .37f : .5f);
    r.icon({box.x + (box.w - iconSize) * .5f, cy - iconSize * .5f, iconSize, iconSize},
           "mode_dom.png", Muted, "", true);
    if (verbose)
        r.text({box.x + 4.f, cy + iconSize * .5f, box.w - 8.f, std::min(15.f, box.h * .29f)},
               reason, Muted, .83f, Align::Center);
    r.offerTooltip(box, reason);
}
} // namespace

Json ClientUiHost::Impl::mapPresentation(net::MapPresentationScope scope, std::string_view id,
                                         std::optional<std::uint64_t> revision) {
    if (!coverDrawAllowed || id.empty()) return {};
    auto presentation = session.mapPresentation(scope, id, revision);
    return presentation ? std::move(*presentation) : Json{};
}

bool ClientUiHost::Impl::drawMapCover(UiRenderer& r, Rect box, Json const& presentation, CoverFit fit, bool history) {
    using namespace bedrockops::covers;
    if (box.w <= 0 || box.h <= 0 || box.x >= r.width || box.y >= r.height || box.x + box.w <= 0 ||
        box.y + box.h <= 0) return false;
    auto const ref = viewCoverRef(presentation);
    bool const remote = ref.source == CoverSource::Remote;
    bool const blocked = remote && (!remoteCoversAllowed || (ref.url.starts_with("http://") && !httpCoversAllowed));
    bool loaded = false;
    std::string_view reason = "暂未配置封面";
    if (ref.source != CoverSource::None) {
        if (blocked) {
            reason = "外链封面未加载";
            // Historical rows may never prompt the user to contact the previous operator's host.
            if (coverDrawAllowed && !history && !remoteCoversDecided && !ref.url.empty()) offerCoverConsent = true;
        } else if (coverDrawAllowed) {
            auto& cache = coverCache();
            bool const small = fit == CoverFit::Thumbnail || (fit == CoverFit::Card && box.w <= 205.f && box.h <= 135.f);
            auto const size = small ? CoverSize::Thumbnail : CoverSize::Preview;
            auto const pixels = history ? cache.requestCached(ref, size) : cache.request(ref, size);
            if (pixels) {
                loaded = r.coverImage(box, pixels->pngPath,
                                      {static_cast<float>(pixels->width), static_cast<float>(pixels->height)},
                                      fit != CoverFit::Full, fit == CoverFit::Card && r.interaction.animate ? 1.f + .045f * r.hover(box) : 1.f);
            }
            if (history) reason = "没有此对局封面的本机缓存";
            else {
                auto const status = cache.status(ref);
                reason = status == CoverStatus::Hidden ? "封面来源不允许加载"
                         : status == CoverStatus::Failed ? "封面暂不可用" : "封面加载中…";
            }
        }
    }
    if (!loaded) drawMapCoverPlaceholder(r, box, reason);
    if (fit == CoverFit::Card) {
        auto const low = box.h * .64f;
        r.verticalShade({box.x, box.y + box.h - low, box.w, low}, Back, 0.f, .97f);
    }
    return loaded;
}

void ClientUiHost::Impl::openMapCover(Json const& presentation, std::string_view title, bool history,
                                     std::optional<net::MapPresentationScope> scope, std::string_view id,
                                     std::optional<std::uint64_t> revision) {
    if (viewCoverRef(presentation).source == CoverSource::None) return;
    closeDropdown();
    blur();
    targets.clear();
    mapCoverOpen = true;
    mapCoverPresentation = presentation;
    mapCoverHistory = history;
    mapCoverTitle = title;
    mapCoverScope = scope;
    mapCoverId = id;
    mapCoverRevision = revision;
    mapCoverEpoch = session.snapshot()->connectionEpoch;
}

void ClientUiHost::Impl::validateMapCover(ClientSnapshot const& s) {
    if (!mapCoverOpen) return;
    bool valid = s.accepted && s.connectionEpoch == mapCoverEpoch;
    if (valid && !mapCoverHistory && mapCoverScope && !mapCoverId.empty()) {
        using Scope = net::MapPresentationScope;
        auto const sameRevision = [&](Json const& value) {
            auto const& revision = field(value, "presentationRevision");
            return value.is_object() && (!mapCoverRevision || (revision.is_number_integer() &&
                   integer<std::uint64_t>(value, "presentationRevision") == *mapCoverRevision));
        };
        auto const matches = [&](Json const& values, std::string_view key) {
            return std::ranges::any_of(values, [&](Json const& entry) {
                return str(entry, key) == mapCoverId && sameRevision(entry);
            });
        };
        switch (*mapCoverScope) {
        case Scope::Admin:
            valid = screen == Screen::AdminPanel && boolean(s.admin, "isOp") &&
                    matches(list(s.admin, "templates"), "id");
            break;
        case Scope::Template:
            valid = matches(list(s.rooms, "templates"), "templateId") ||
                    matches(list(s.lobby, "templates"), "templateId");
            break;
        case Scope::Room: {
            auto const& build = field(s.lobby, "buildProgress");
            valid = (dialog == Dialog::BuildProgress && boolean(build, "active") &&
                     str(build, "roomCode") == mapCoverId && sameRevision(build)) ||
                    (str(s.waiting, "roomCode") == mapCoverId && sameRevision(s.waiting)) ||
                    matches(list(s.rooms, "rooms"), "roomCode");
            break;
        }
        }
    }
    if (!valid) {
        clearCoverLayers();
        targets.clear();
    }
}

void ClientUiHost::Impl::setCoverPreferences(CoverPreferences values) {
    remoteCoversDecided = values.decided;
    remoteCoversAllowed = values.https;
    httpCoversAllowed = values.http;
    coverPrivacyInvalid = values.invalid;
}

void ClientUiHost::Impl::applyCoverPreferences() {
    auto& cache = bedrockops::covers::coverCache();
    cache.setPlayerHttpAllowed(remoteCoversAllowed && httpCoversAllowed);
    cache.setPlayerRemoteAllowed(remoteCoversAllowed);
}

void ClientUiHost::Impl::allowRemoteCovers(bool allowed) {
    remoteCoversDecided = true;
    remoteCoversAllowed = allowed;
    coverPrivacyInvalid = false;
    coverConsentOpen = false;
    applyCoverPreferences();
    storePreferences();
}

void ClientUiHost::Impl::openCoverConsent() {
    closeDropdown();
    blur();
    targets.clear();
    coverConsentOpen = true;
}

void ClientUiHost::Impl::clearCoverLayers() {
    coverConsentOpen = offerCoverConsent = mapCoverOpen = mapCoverHistory = coverDrawAllowed = false;
    mapCoverPresentation = {};
    mapCoverTitle.clear();
    mapCoverId.clear();
    mapCoverScope.reset();
    mapCoverRevision.reset();
    mapCoverEpoch = 0;
}

bool ClientUiHost::Impl::closeTopCoverLayer() {
    if (coverConsentOpen) {
        coverConsentOpen = false;
    } else if (mapCoverOpen) {
        clearCoverLayers();
    } else return false;
    targets.clear();
    return true;
}

void ClientUiHost::Impl::drawCoverConsentEntry(UiRenderer& r) {
    if (!offerCoverConsent || !dropdown.id.empty()) return;
    constexpr float w = 109.f, h = 16.f;
    button(r, {r.width - w - 9.f, r.height - h - 2.f, w, h}, "加载外部封面", [this] { openCoverConsent(); },
           true, Amber);
}

void ClientUiHost::Impl::drawCoverLayer(UiRenderer& r) {
    r.flushText();
    r.clearTooltip();
    targets.clear();
    textFields.clear();
    dropdownAnchors.clear();
    r.fill({0, 0, r.width, r.height}, {0, 0, 0, .72f});
    if (coverConsentOpen) {
        auto const w = std::min(r.width - 18.f, 326.f);
        constexpr float h = 125.f;
        auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
        r.drawPanel({x, y, w, h}, Amber);
        r.text({x + 10, y + 5, w - 20, 23}, "是否加载外部地图封面？", White, 1.1f);
        r.text({x + 10, y + 30, w - 20, 17}, "客户端直接连接第三方图床，图床可见你的 IP。", White, .94f);
        r.text({x + 10, y + 48, w - 20, 17}, "图片只在本机缓存，不经游戏服转发。", Muted, .94f);
        r.text({x + 10, y + 66, w - 20, 17}, "拒绝仍可正常游戏，本地封面不受影响。", Muted, .94f);
        auto const cell = (w - 26.f) * .5f;
        button(r, {x + 10, y + 92, cell, 22}, "不加载", [this] { allowRemoteCovers(false); }, true, Muted);
        button(r, {x + 16 + cell, y + 92, cell, 22}, "允许加载", [this] { allowRemoteCovers(true); }, true, Amber);
        return;
    }
    if (!mapCoverOpen) return;
    auto const w = std::min(r.width - 22.f, 860.f), h = std::min(r.height - 24.f, w * .60f + 67.f);
    auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
    r.drawPanel({x, y, w, h}, Cyan);
    r.text({x + 10.f, y + 4.f, w - 45.f, 22.f}, mapCoverTitle.empty() ? "地图封面" : mapCoverTitle, White, 1.12f);
    button(r, {x + w - 31.f, y + 4.f, 24.f, 21.f}, "×", [this] { (void)closeTopCoverLayer(); });
    coverDrawAllowed = true;
    (void)drawMapCover(r, {x + 8.f, y + 28.f, w - 16.f, h - 58.f}, mapCoverPresentation, CoverFit::Full,
                       mapCoverHistory);
    r.text({x + 9.f, y + h - 24.f, w - 86.f, 19.f}, str(mapCoverPresentation, "description"), Muted, .94f);
    button(r, {x + w - 72.f, y + h - 25.f, 63.f, 20.f}, "返回", [this] { (void)closeTopCoverLayer(); });
    drawCoverConsentEntry(r);
}

void ClientUiHost::Impl::finishPopupLayers(UiRenderer& r) {
    r.mouse = r.pointer;
    if (focused != Input::None && (!editingInput() ||
        std::ranges::find(textFields, focused, &std::pair<Input, Rect>::first) == textFields.end())) blur();
    if (mapCoverOpen || coverConsentOpen) {
        closeDropdown();
        drawCoverLayer(r);
    } else {
        drawDropdownLayer(r);
        drawCoverConsentEntry(r);
    }
    r.drawTooltip();
}
