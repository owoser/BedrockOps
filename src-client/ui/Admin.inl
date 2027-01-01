// Included after ClientUiHost::Impl, in the same namespace as ClientUiHost.cpp.
namespace {
constexpr std::array<std::string_view, 15> adminCategories{"全部分类", "步枪", "冲锋枪", "狙击枪", "机枪",
                                                           "霰弹枪",   "手枪", "重武器", "配件",   "近战",
                                                           "战术",     "投掷物", "套装", "补给",   "其他"};
constexpr std::array<std::string_view, 15> adminCategoryIcons{"ui_supply_crate.png",
                                                              "weapon_rifle.png",
                                                              "weapon_smg.png",
                                                              "weapon_sniper.png",
                                                              "weapon_lmg.png",
                                                              "weapon_shotgun.png",
                                                              "weapon_pistol.png",
                                                              "weapon_lmg.png",
                                                              "slot_scope.png",
                                                              "weapon_melee.png",
                                                              "weapon_tactical_grenade.png",
                                                              "weapon_tactical_grenade.png",
                                                              "hud_preset_kit.png",
                                                              "ui_supply_crate.png",
                                                              "ui_supply_crate.png"};

std::string_view adminRoomState(std::string_view state) {
    if (state == "waiting") return "候场";
    if (state == "preparing") return "准备中";
    if (state == "countdown") return "倒计时";
    if (state == "in_game") return "进行中";
    if (state == "ending") return "结算中";
    if (state == "maintenance") return "维护中";
    if (state == "unconfigured") return "未配置";
    return "状态未知";
}

int adminCategory(Json const& item) {
    auto const category = str(item, "category"), type = str(item, "targetType");
    if (category == "heavy" || type == "heavy") return 7;
    if (category == "throwable" || type == "throwable") return 11;
    if (category == "supply" || type == "supply") return 13;
    if (category == "preset" || type == "preset") return 12;
    if (category == "melee") return 9;
    if (category == "tactical") return 10;
    if (category == "attachment") return 8;
    auto const n = weaponCategory(item, str(item, "taczEntityId"));
    return n >= 1 && n <= 7 ? n : 14;
}

void drawAdminItemArt(UiRenderer& r, Rect box, Json const& item, Json const& gunsmith) {
    auto const category = static_cast<std::size_t>(adminCategory(item));
    auto const itemId = str(item, "itemId", str(item, "id"));
    if (adminCategory(item) == 11) {
        drawThrowablePreview(r, box.inset(1.5f), item, gunsmith, itemId);
        return;
    }
    auto const entity = productEntity(item, gunsmith, itemId);
    r.fill(box, Back);
    drawTaczPreview(r, box.inset(1.5f), entity, category == 8, adminCategoryIcons[category]);
}

std::string adminProductName(Json const& item) {
    auto const name = str(item, "displayName", str(item, "id"));
    auto const entity = str(item, "taczEntityId");
    if (entity.empty()) return name;
    return ClientTaczGateway::getInstance().resolveDisplayName(entity, name);
}

std::pair<std::string_view, Color> adminStockBadge(std::string_view state) {
    if (state == "listed") return {"已上架", Cyan};
    if (state == "delisted") return {"已下架", Amber};
    if (state == "archived") return {"已归档", Muted};
    if (state == "unlisted") return {"未建商品", Muted};
    return {"未知状态", Red};
}

std::pair<std::string, Color> adminProductPrice(Json const& item, bool full) {
    auto const price = integer<std::int64_t>(item, "price", -1);
    auto const currency = str(item, "currency");
    if (price < 0 || (currency != "kill_points" && currency != "arena_coins")) return {full ? "尚未定价" : "—", Muted};
    if (price == 0) return {full ? "免费 · " + std::string(currencyLabel(currency)) : "免费", Green};
    auto amount = formatAmount(price);
    if (full) amount += " " + std::string(currencyLabel(currency));
    return {std::move(amount), currency == "arena_coins" ? Cyan : Amber};
}

constexpr std::optional<std::int64_t> adminPriceValue(std::string_view text) {
    if (text.empty()) return {};
    std::int64_t result = 0;
    constexpr std::int64_t max = 9'999'999; // Same integer range as the server-side product editor.
    for (char const ch : text) {
        if (ch < '0' || ch > '9') return {};
        auto const digit = ch - '0';
        if (result > (max - digit) / 10) return {};
        result = result * 10 + digit;
    }
    return result;
}
static_assert(adminPriceValue("0") == 0 && adminPriceValue("9999999") == 9'999'999);
static_assert(!adminPriceValue("") && !adminPriceValue("-12") && !adminPriceValue("1.5") &&
              !adminPriceValue("10000000"));

Json adminForm(std::string_view form) {
    return {{"op", "open_form"}, {"form", form}};
}
} // namespace

void ClientUiHost::Impl::resetAdminPage() {
    resetAdminCoverEditor();
    roomRulesTemplate.clear();
    editingAppearance = false;
    appearanceRequest.clear();
    resetBotSettings();
    resetAfkSettings();
    editingReserve = false;
    reserveDraftPrimary = 6;
    reserveDraftSecondary = 3;
    reserveDraftThrowables = 2;
    reserveDraftHeavy = 1;
    reserveAllowThrowables = reserveAllowHeavy = true;
    reserveThrowableRespawn = reserveHeavyRespawn = true;
    reserveThrowableKill = reserveHeavyKill = false;
    reserveRequest.clear();
    reserveRevision = reserveEpoch = 0;
    adminSearch.clear();
    adminStockFilter = AdminStockFilter::All;
    adminStockPane = AdminStockPane::Catalog;
    adminSelectedProduct = {};
    adminArmoryCategory = adminDetailOffset = adminDetailLimit = 0;
    adminDetailBounds = {};
    adminTabOffsets.fill(0);
    adminProductDraft = {};
    adminConfirmNote.clear();
    adminPrice.clear();
    adminEditCurrency.clear();
    adminRequestId.clear();
    adminRequestDeadline = {};
}

bool ClientUiHost::Impl::scrollAdminDetails(Point p, int direction) {
    if (adminTab != AdminTab::Armory || !adminDetailBounds.contains(p)) return false;
    adminDetailOffset = std::clamp(adminDetailOffset + direction, 0, adminDetailLimit);
    return true;
}

ClientUiHost::Impl::AdminProductKey ClientUiHost::Impl::adminProductKey(Json const& item) {
    return {str(item, "targetType"), str(item, "id"), str(item, "skuId")};
}

Json const& ClientUiHost::Impl::findAdminProduct(Json const& admin, AdminProductKey const& key) {
    static Json const missing;
    if (!key.valid()) return missing;
    auto const& products = list(admin, "products");
    auto const found = std::ranges::find_if(products, [&](Json const& item) { return adminProductKey(item) == key; });
    return found == products.end() ? missing : *found;
}

Json ClientUiHost::Impl::adminProductAction(Json const& item, std::string const& revision, std::string_view op) {
    auto const key = adminProductKey(item);
    return {{"op", op}, {"targetType", key.type}, {"id", key.id}, {"skuId", key.sku}, {"revision", revision}};
}

bool ClientUiHost::Impl::canActOnAdminProduct(Json const& data, ClientSnapshot const& s) const {
    if (screen != Screen::AdminPanel || !s.accepted || !boolean(s.admin, "isOp") || !str(s.waiting, "roomId").empty() ||
        isInActiveMatch(s) || isRespawnLocked(s) || boolean(field(s.admin, "setup"), "active") ||
        !adminRequestId.empty())
        return false;
    auto const revision = str(data, "revision");
    if (revision.empty() || revision != str(s.admin, "revision")) return false;
    auto const key = adminProductKey(data);
    auto const& item = findAdminProduct(s.admin, key);
    if (!item.is_object()) return false;
    auto const op = str(data, "op"), state = str(item, "status");
    if (op == "product_archive") return state == "delisted" && boolean(item, "canArchive");
    if (op == "product_restore") return state == "archived";
    if (op == "product_list") return state == "delisted" && boolean(item, "canList");
    if (op == "product_delist") return state == "listed";
    if (op == "product_save") {
        return (state == "unlisted" && boolean(item, "backingEnabled")) || state == "delisted" || state == "listed";
    }
    if (op == "armory_set_category") {
        auto const category = str(item, "category"), target = str(data, "category");
        return key.type == "armory" && state != "archived" && boolean(item, "canSetCategory") &&
               ((category == "primary" && target == "secondary") || (category == "secondary" && target == "primary"));
    }
    return op == "open_form" && !key.sku.empty() && (state == "listed" || state == "delisted");
}

void ClientUiHost::Impl::submitAdminProduct(Json data) {
    if (!canActOnAdminProduct(data, *session.snapshot())) {
        notify("条目状态或权限已变化 · 请刷新后重新核对");
        return;
    }
    auto requestId = nonce();
    data["requestId"] = requestId;
    if (!session.sendRoomAction(Room::AdminCommand, std::move(data))) {
        notify("管理员请求未发出 · 会话未就绪");
        return;
    }
    adminRequestId = std::move(requestId);
    adminRequestDeadline = ClientClock::now() + 8s;
    notify("等待服务器确认…");
}

void ClientUiHost::Impl::confirmAdminAction() {
    auto data = pendingAdmin;
    dismissDialog();
    if (!data.is_object()) return;
    if (field(data, "targetType").is_string()) {
        submitAdminProduct(std::move(data));
    } else {
        auto const latest = session.snapshot();
        if (screen == Screen::AdminPanel && latest->accepted && boolean(latest->admin, "isOp") &&
            !isInActiveMatch(*latest) && !isRespawnLocked(*latest)) {
            adminCommand(std::move(data));
        } else {
            notify("管理员权限或房间状态已变化");
        }
    }
}

void ClientUiHost::Impl::drawAdminProduct(UiRenderer& r, ClientSnapshot const& s) {
    auto const& item = findAdminProduct(s.admin, adminProductKey(adminProductDraft));
    auto const isNew = str(adminProductDraft, "skuId").empty();
    auto const canEdit = canActOnAdminProduct(adminProductDraft, s);
    auto const parsed = adminPriceValue(adminPrice);
    auto const canSave = canEdit && parsed.has_value();
    float const w = std::min(320.f, r.width - 12.f), h = 153.f;
    if (w < 145.f || r.height < h + 8.f) {
        r.text({4, (r.height - 18.f) * .5f, r.width - 8.f, 18.f}, "请扩大窗口或按 Esc 返回", Amber, .84f,
               Align::Center);
        return;
    }
    Rect const b{(r.width - w) * .5f, (r.height - h) * .5f, w, h};
    auto const inner = [&](float y, float height) { return Rect{b.x + 9.f, b.y + y, b.w - 18.f, height}; };
    r.drawPanel(b, Cyan);
    r.text(inner(6, 18), isNew ? "设置商品" : "编辑商品", White, 1.10f);
    auto const identity = str(adminProductDraft, isNew ? "id" : "skuId");
    r.text(inner(25, 14), adminProductName(item) + " · " + identity, Muted, .84f);
    r.offerTooltip(inner(25, 14), identity);
    drawDropdown(r, inner(44, 17), "admin-product-currency", currencyLabel(adminEditCurrency),
                 {{"击杀点", adminEditCurrency == "kill_points"}, {"竞技币", adminEditCurrency == "arena_coins"}},
                 [this](std::size_t i) { adminEditCurrency = i == 0 ? "kill_points" : "arena_coins"; }, false, canEdit);
    if (canEdit)
        textBox(r, inner(68, 19), Input::AdminPrice, "售价 0–9999999，0 为免费");
    else
        r.drawTextInput(inner(68, 19), adminPrice, "原售价", false, false);
    r.text(inner(92, 14),
           !canEdit                         ? "条目、版本或权限已变更，请返回核对。"
           : !parsed && !adminPrice.empty() ? "请输入 0–9999999 的整数。"
           : isNew                          ? "首次保存不售卖；核对后可单独上架。"
                                            : "本次只编辑售价和币种，不改变上架状态。",
           !canEdit || (!parsed && !adminPrice.empty()) ? Amber : Muted, .80f);
    r.text(inner(108, 13), isNew ? "新商品保存后归入「未上架」。" : "高级设置可在详情打开原有管理表单。", Muted, .80f);
    auto const foot = inner(126, 20);
    auto const half = (foot.w - 4.f) * .5f;
    button(r, {foot.x, foot.y, half, foot.h}, "取消", [this] { dismissDialog(); });
    button(
        r, {foot.x + half + 4.f, foot.y, half, foot.h}, isNew ? "保存为下架" : "保存修改",
        [this] {
            auto const price = adminPriceValue(adminPrice);
            if (!price || (adminEditCurrency != "kill_points" && adminEditCurrency != "arena_coins")) return;
            auto data = adminProductDraft;
            data["currency"] = adminEditCurrency;
            data["price"] = *price;
            dismissDialog();
            submitAdminProduct(std::move(data));
        },
        canSave, Amber);
}

void ClientUiHost::Impl::adminProductDetails(UiRenderer& r, Rect a, Json const& item, std::string const& revision,
                                             bool mutationsEnabled) {
    r.drawPanel(a, Cyan);
    auto const key = adminProductKey(item);
    if (!key.valid()) {
        r.text(a.inset(8.f), "选中条目查看售价、状态及操作。", Muted, .86f, Align::Center);
        return;
    }

    auto const state = str(item, "status"), category = str(item, "category");
    auto const [statusLabel, statusTint] = adminStockBadge(state);
    auto const [price, priceTint] = adminProductPrice(item, true);
    auto const attachment = str(item, "attachmentSlot");
    auto const categoryIndex = static_cast<std::size_t>(adminCategory(item));
    auto const name = adminProductName(item);
    auto const itemId = str(item, "itemId", key.id), entity = str(item, "taczEntityId");
    bool const primary = category == "primary", secondarySlot = category == "secondary";
    bool const listed = state == "listed", newProduct = state == "unlisted", delisted = state == "delisted";
    bool const archived = state == "archived", onSaleOrOff = listed || delisted;
    bool const permanent = boolean(item, "permanent", key.type != "supply");
    bool const backingEnabled = boolean(item, "backingEnabled");
    bool const switchable =
        key.type == "armory" && (primary || secondarySlot) && !archived && boolean(item, "canSetCategory");
    auto const slotLabel = [&]() -> std::string_view {
        if (primary) return "主武器";
        if (secondarySlot) return "副武器";
        auto const slot = std::ranges::find(slots, slotName(attachment));
        if (slot != slots.end()) return slotLabels[static_cast<std::size_t>(slot - slots.begin())];
        return permanent ? "永久权益" : "消耗品";
    };
    constexpr float pad = 6.f;
    auto const inner = [&](float y, float height) { return Rect{a.x + pad, a.y + y, a.w - 2 * pad, height}; };
    bool const showArt = a.h >= 225.f;
    if (!showArt) drawAdminItemArt(r, {a.x + pad, a.y + 5.f, 19.f, 13.f}, item, session.snapshot()->gunsmith);
    Rect const nameRect{a.x + pad + (showArt ? 0.f : 23.f), a.y + 4.f, a.w - (showArt ? 61.f : 84.f), 17.f};
    r.text(nameRect, name, White, 1.10f);
    r.offerTooltip(nameRect, name);
    r.drawBadge({a.x + a.w - 53.f, a.y + 6.f, 47.f, 13.f}, statusLabel, statusTint);
    auto const detailIdentity = key.sku.empty() ? "未创建商品 · " + key.id : key.sku;
    r.text(inner(21.f, 14.f), detailIdentity, Muted, .83f);
    r.offerTooltip(inner(21.f, 14.f), detailIdentity);
    float detailsY = 40.f;
    if (showArt) {
        auto const artH = a.h >= 275.f ? 47.f : 34.f;
        auto const art = inner(detailsY, artH);
        drawAdminItemArt(r, art, item, session.snapshot()->gunsmith);
        detailsY += artH + 4.f;
    }
    auto const confirm = [&](Rect b, std::string_view label, std::string_view op, std::string_view consequence,
                             bool enabled, Color tint) {
        auto payload = adminProductAction(item, revision, op);
        button(
            r, b, label,
            [this, data = std::move(payload), name, target = key.sku.empty() ? key.id : key.sku,
             verb = std::string(label), note = std::string(consequence)] {
                if (!canActOnAdminProduct(data, *session.snapshot())) {
                    notify("条目状态或权限已变化 · 请刷新后重新核对");
                    return;
                }
                adminPrompt = verb + "「" + name + "」 · " + target;
                adminConfirmNote = note;
                pendingAdmin = data;
                dialog = Dialog::AdminConfirm;
            },
            mutationsEnabled && enabled, tint);
    };
    auto const drawField = [&](Rect b, std::string_view label, std::string_view value, Color tint = White,
                               bool monetary = false) {
        r.fill({b.x, b.y + b.h, b.w, .45f}, Line);
        auto const labelW = std::min(56.f, b.w * .35f);
        r.text({b.x + 2.f, b.y, labelW - 3.f, b.h}, label, Muted, .86f);
        Rect const valueBox{b.x + labelW, b.y, b.w - labelW - 2.f, b.h};
        if (monetary)
            r.money(valueBox, value, tint, .88f, Align::Right);
        else
            r.text(valueBox, value, tint, .88f, Align::Right);
    };
    auto const drawEdit = [&](Rect b) {
        auto payload = adminProductAction(item, revision, "product_save");
        auto currency = str(item, "currency");
        if (currency != "kill_points" && currency != "arena_coins") currency = "kill_points";
        button(
            r, b, newProduct ? "设置商品" : "编辑商品",
            [this, payload = std::move(payload), currency = std::move(currency),
             price = newProduct ? std::string{} : count(item, "price")] {
                if (!canActOnAdminProduct(payload, *session.snapshot())) {
                    notify("条目状态或权限已变化 · 请刷新后重新核对");
                    return;
                }
                adminProductDraft = payload;
                adminEditCurrency = currency;
                adminPrice = price;
                dialog = Dialog::AdminProduct;
            },
            mutationsEnabled && ((newProduct && backingEnabled) || onSaleOrOff), newProduct ? Amber : Cyan);
    };
    enum class DetailRow { Category, Identity, Price, Slot, Manage, Archive, Advanced, Hint, Benefit };
    std::vector<DetailRow> details{DetailRow::Category, DetailRow::Identity, DetailRow::Price};
    if (switchable) details.push_back(DetailRow::Slot);
    details.push_back(DetailRow::Manage);
    if (!archived) details.push_back(DetailRow::Archive);
    if (onSaleOrOff) details.push_back(DetailRow::Advanced);
    details.push_back(DetailRow::Hint);
    details.push_back(DetailRow::Benefit);
    auto const area = inner(detailsY, a.h - detailsY - 4.f);
    adminDetailBounds = a;
    float const step = area.h >= static_cast<float>(details.size()) * 19.f ? 19.f : 18.f;
    scrollRows(
        r, area, static_cast<int>(details.size()), step, adminDetailOffset, adminDetailLimit, [&](int i, Rect b) {
            switch (details[static_cast<std::size_t>(i)]) {
            case DetailRow::Category:
                drawField(b, "分类", std::format("{} · {}", adminCategories[categoryIndex], slotLabel()));
                break;
            case DetailRow::Identity: {
                auto const identity = entity.empty() || entity == itemId ? itemId : itemId + " / " + entity;
                drawField(b, "物品 ID", identity);
                r.offerTooltip(b, identity);
                break;
            }
            case DetailRow::Price:
                drawField(b, "商品售价", price, priceTint, true);
                break;
            case DetailRow::Slot: {
                auto data = adminProductAction(item, revision, "armory_set_category");
                data["category"] = primary ? "secondary" : "primary";
                drawDropdown(r, b, "admin-product-slot", primary ? "武器槽位：主武器" : "武器槽位：副武器",
                             {{"主武器", primary}, {"副武器", secondarySlot}},
                             [this, data = std::move(data), primary](std::size_t i) {
                                 if ((i == 0) != primary) submitAdminProduct(data);
                             }, false, mutationsEnabled);
                break;
            }
            case DetailRow::Manage: {
                if (archived) {
                    confirm(b, "恢复到军械库", "product_restore", "恢复后仍为下架", true, Cyan);
                } else if (onSaleOrOff) {
                    auto const half = (b.w - 3.f) * .5f;
                    drawEdit({b.x, b.y, half, b.h});
                    confirm({b.x + half + 3.f, b.y, half, b.h}, listed ? "下架商品" : "重新上架",
                            listed ? "product_delist" : "product_list", listed ? "停止新增购买" : "允许玩家购买",
                            listed || boolean(item, "canList"), listed ? Amber : Green);
                } else {
                    drawEdit(b);
                }
                break;
            }
            case DetailRow::Archive:
                confirm(b,
                        listed       ? "移除 · 请先下架"
                        : newProduct ? "移除 · 请先存为下架"
                                     : "移除并归档",
                        "product_archive", "隐藏来源及关联 SKU；可恢复", delisted && boolean(item, "canArchive"), Red);
                break;
            case DetailRow::Advanced: {
                auto const half = (b.w - 3.f) * .5f;
                auto const open = [&](Rect box, std::string_view label, std::string_view form) {
                    auto data = adminProductAction(item, revision, "open_form");
                    data["form"] = form;
                    button(
                        r, box, label,
                        [this, data = std::move(data)] {
                            // The server closes the terminal only once the native form can open.
                            if (canActOnAdminProduct(data, *session.snapshot()))
                                adminCommand(data);
                            else
                                notify("条目状态或权限已变化 · 请刷新后重新核对");
                        },
                        mutationsEnabled);
                };
                open({b.x, b.y, half, b.h}, "定价表单", "edit_shop");
                open({b.x + half + 3.f, b.y, half, b.h}, "高级设置", "edit_product_details");
                break;
            }
            case DetailRow::Hint:
                r.text(b,
                       archived     ? "恢复不会自动开卖。"
                       : listed     ? "下架后停止新购买。"
                       : newProduct ? (backingEnabled ? "首次可先保存为下架。" : "来源未启用或不可创建商品。")
                       : !boolean(item, "canArchive") ? "须先下架全部关联商品。"
                       : !boolean(item, "canList")    ? "来源未启用或不可上架。"
                                                      : "归档隐藏条目，随时可恢复。",
                       Muted, .80f);
                break;
            case DetailRow::Benefit:
                r.text(b, "已购权益和历史记录不受影响。", Muted, .80f);
                break;
            }
        });
}

void ClientUiHost::Impl::adminCatalog(UiRenderer& r, Rect a, ClientSnapshot const& s, bool mutationsEnabled) {
    auto const& products = field(s.admin, "products");
    auto const revision = str(s.admin, "revision"), productsError = str(s.admin, "productsError");
    if (!productsError.empty() || !products.is_array() || revision.empty()) {
        r.drawPanel({a.x, a.y, a.w, 74.f}, Amber);
        r.text({a.x + 5.f, a.y + 5.f, a.w - 10.f, 18.f},
               productsError.empty() ? "尚未取得新版商品目录，请刷新。" : productsError, Amber, .88f, Align::Center);
        auto const w = std::min(a.w - 12.f, 210.f), x = a.x + (a.w - w) * .5f;
        if (!productsError.empty()) {
            r.text({a.x + 5.f, a.y + 25.f, a.w - 10.f, 13.f}, "目录未载入，避免对不完整结果执行操作。", Muted, .83f,
                   Align::Center);
            button(
                r, {x, a.y + 43.f, w * .48f, 20.f}, "打开管理表单", [this] { adminCommand(adminForm("hub")); }, true,
                Amber);
            button(r, {x + w * .52f, a.y + 43.f, w * .48f, 20.f}, "刷新目录",
                   [this] { adminCommand({{"op", "request_snapshot"}}); });
        } else {
            button(r, {x, a.y + 43.f, w, 20.f}, "刷新目录", [this] { adminCommand({{"op", "request_snapshot"}}); });
        }
        return;
    }
    auto const resetSelection = [this] {
        listOffset = 0;
        adminSelectedProduct = {};
        adminDetailOffset = 0;
    };
    auto const resetFilters = [this, resetSelection] {
        adminArmoryCategory = 0;
        adminStockFilter = AdminStockFilter::All;
        adminSearch.clear();
        resetSelection();
    };
    auto const hasFilters =
        adminArmoryCategory != 0 || adminStockFilter != AdminStockFilter::All || !adminSearch.empty();
    bool const wide = a.w >= 412.f && a.h >= 100.f;
    constexpr float gap = 4.f;
    if (wide && adminStockPane == AdminStockPane::CompactDetail) adminStockPane = AdminStockPane::Catalog;
    auto const category = adminCategories[static_cast<std::size_t>(adminArmoryCategory)];
    if (adminStockPane == AdminStockPane::Tools) {
        r.drawPanel(a, Amber);
        r.text({a.x + 6.f, a.y + 3.f, a.w - 71.f, 18.f}, "入库与目录工具", White, 1.05f);
        button(r, {a.x + a.w - 61.f, a.y + 3.f, 55.f, 17.f}, "返回列表",
               [this] { adminStockPane = AdminStockPane::Catalog; });
        struct Tool {
            std::string_view label, form;
        };
        constexpr Tool tools[]{{"手持入库", "add_armory"},
                               {"箱子导入", "import_chest"},
                               {"新增补给", "create_supply"},
                               {"刷新目录", ""}};
        auto const stride = (a.w - 12.f + gap) * .5f;
        for (std::size_t i = 0; i < std::size(tools); ++i) {
            button(
                r,
                {a.x + 6.f + static_cast<float>(i % 2) * stride, a.y + 27.f + 23.f * static_cast<float>(i / 2),
                 stride - gap, 19.f},
                tools[i].label,
                [this, form = tools[i].form] {
                    auto const latest = session.snapshot();
                    if (!latest->accepted || !boolean(latest->admin, "isOp") ||
                        !str(latest->waiting, "roomId").empty()) {
                        notify("管理员权限或房间状态已变化");
                        return;
                    }
                    if (form.empty()) {
                        adminCommand({{"op", "request_snapshot"}});
                    } else if (form == "create_supply") {
                        if (boolean(field(latest->admin, "setup"), "active")) {
                            notify("请先结束选点会话");
                            return;
                        }
                        auto data = adminForm(form);
                        data["revision"] = str(latest->admin, "revision");
                        adminCommand(std::move(data));
                    } else {
                        adminCommand(adminForm(form));
                    }
                },
                tools[i].form.empty() || mutationsEnabled, tools[i].form.empty() ? Cyan : Amber);
        }
        if (a.h >= 92.f)
            r.text({a.x + 6.f, a.y + 74.f, a.w - 12.f, 14.f},
                   "入库不会自动售卖。选择条目后可定价；预设套装请在套装页创建。", Muted, .84f);
        return;
    }
    auto const query = lower(adminSearch);
    auto const start = query.find_first_not_of(" \t");
    auto const end = query.find_last_not_of(" \t");
    auto const q = start == std::string::npos ? std::string{} : query.substr(start, end - start + 1);
    std::array<int, 4> counts{};
    std::vector<Json const*> visibleProducts;
    for (auto const& row : products) {
        auto const key = adminProductKey(row);
        auto const state = str(row, "status");
        if (!key.valid() || (adminArmoryCategory != 0 && adminArmoryCategory != adminCategory(row))) continue;
        if (!q.empty() && !matches(q, adminProductName(row), key.id) &&
            !matches(q, key.sku, str(row, "taczEntityId")) && !matches(q, str(row, "displayName"), str(row, "itemId")))
            continue;
        auto const filter = state == "archived" ? AdminStockFilter::Archived
                            : state == "listed" ? AdminStockFilter::Listed
                                                : AdminStockFilter::Unlisted;
        ++counts[static_cast<std::size_t>(filter)];
        if (filter != AdminStockFilter::Archived) ++counts[0];
        if (filter == adminStockFilter ||
            (adminStockFilter == AdminStockFilter::All && filter != AdminStockFilter::Archived))
            visibleProducts.push_back(&row);
    }
    auto const& selected = findAdminProduct(s.admin, adminSelectedProduct);
    auto const* shown = selected.is_object() ? &selected : nullptr;
    if (!shown && adminSelectedProduct.valid() && adminSelectedProduct.sku.empty()) {
        // Creating a draft replaces the no-SKU row. Keep focus on that source only if its successor is unique.
        for (auto const& row : products) {
            auto const key = adminProductKey(row);
            if (key.type != adminSelectedProduct.type || key.id != adminSelectedProduct.id) continue;
            if (shown) {
                shown = nullptr;
                break;
            }
            shown = &row;
        }
        if (shown) adminSelectedProduct = adminProductKey(*shown);
    }
    if (adminStockPane == AdminStockPane::CompactDetail) {
        r.text({a.x, a.y, a.w - 76.f, 18.f}, "商品详情", Cyan, .86f);
        button(r, {a.x + a.w - 72.f, a.y, 72.f, 18.f}, "返回列表", [this] {
            adminStockPane = AdminStockPane::Catalog;
            adminDetailOffset = 0;
        });
        if (shown)
            adminProductDetails(r, {a.x, a.y + 21.f, a.w, a.h - 21.f}, *shown, revision, mutationsEnabled);
        else
            r.text({a.x, a.y + 24.f, a.w, 18.f}, "该来源不再唯一或已不存在，请返回重新选择。", Amber);
        return;
    }
    // No action pane for an item outside the current filter. A later click is bound to the complete row identity.
    if (shown && std::ranges::find(visibleProducts, shown) == visibleProducts.end()) shown = nullptr;
    if (!shown) {
        auto const key = visibleProducts.empty() ? AdminProductKey{} : adminProductKey(*visibleProducts.front());
        if (key != adminSelectedProduct) adminDetailOffset = 0;
        adminSelectedProduct = key;
        if (!visibleProducts.empty()) shown = visibleProducts.front();
    }
    float const barH = a.h >= 115.f ? 18.f : 16.f;
    float const catW = std::min(112.f, a.w * .24f), resetW = a.w >= 290.f ? 60.f : 42.f, toolW = 43.f;
    std::vector<DropdownOption> categoryOptions;
    categoryOptions.reserve(adminCategories.size());
    for (std::size_t i = 0; i < adminCategories.size(); ++i)
        categoryOptions.push_back({std::string(adminCategories[i]), i == static_cast<std::size_t>(adminArmoryCategory)});
    drawDropdown(r, {a.x, a.y, catW, barH}, "admin-armory-category", category, std::move(categoryOptions),
                 [this, resetSelection](std::size_t i) {
                     if (adminArmoryCategory != static_cast<int>(i)) resetSelection();
                     adminArmoryCategory = static_cast<int>(i);
                 });
    textBox(r, {a.x + catW + gap, a.y, a.w - catW - resetW - toolW - 3.f * gap, barH}, Input::AdminSearch,
            "搜索名称、ID 或商品编号");
    button(r, {a.x + a.w - resetW - toolW - gap, a.y, resetW, barH}, a.w >= 290.f ? "重置筛选" : "重置", resetFilters,
           hasFilters);
    button(
        r, {a.x + a.w - toolW, a.y, toolW, barH}, "＋工具", [this] { adminStockPane = AdminStockPane::Tools; }, true,
        Amber);
    a.y += barH + 3.f;
    a.h -= barH + 3.f;
    constexpr std::array<std::string_view, 4> labels{"全部", "已上架", "未上架", "已归档"};
    auto const statusStride = (a.w + gap) / static_cast<float>(labels.size());
    for (std::size_t i = 0; i < labels.size(); ++i) {
        auto const filter = static_cast<AdminStockFilter>(i);
        tabButton(r, {a.x + static_cast<float>(i) * statusStride, a.y, statusStride - gap, barH - 2.f},
                  std::format("{} {}", labels[i], counts[i]), adminStockFilter == filter,
                  [this, filter, resetSelection] {
                      if (adminStockFilter != filter) resetSelection();
                      adminStockFilter = filter;
                  });
    }
    a.y += barH + 1.f;
    a.h -= barH + 1.f;
    Rect table = a;
    if (wide) table.w = a.w - std::clamp(a.w * .37f, 165.f, 278.f) - 7.f;
    r.fill(table, Panel);
    r.fill({table.x, table.y, table.w, .7f}, Line);
    constexpr float priceW = 64.f, badgeW = 47.f;
    auto const showPrice = table.w >= 193.f;
    auto const label = std::format("物品名称 / 编号 · {} 项", visibleProducts.size());
    auto const reserved = badgeW + (showPrice ? priceW : 0.f);
    r.text({table.x + 4.f, table.y, table.w - reserved - 14.f, 16.f}, label, Muted, .83f);
    if (showPrice)
        r.text({table.x + table.w - reserved - 15.f, table.y, priceW, 16.f}, "商品售价", Muted, .83f, Align::Right);
    r.text({table.x + table.w - badgeW - 15.f, table.y, badgeW, 16.f}, "状态", Muted, .83f, Align::Center);
    auto const body = Rect{table.x + 2.f, table.y + 17.f, table.w - 4.f, table.h - 19.f};
    if (visibleProducts.empty()) {
        r.text(body, hasFilters ? "暂无匹配结果 · 可重置筛选" : "暂无军械与商品 · 可从工具入库", Muted, .86f,
               Align::Center);
    } else {
        auto const step = body.h >= 105.f ? 32.f : body.h >= 25.f ? 25.f : 16.f;
        rows(r, body, static_cast<int>(visibleProducts.size()), step, [&](int i, Rect b) {
            auto const& item = *visibleProducts[static_cast<std::size_t>(i)];
            auto const key = adminProductKey(item);
            auto const categoryIndex = static_cast<std::size_t>(adminCategory(item));
            auto const [badge, tint] = adminStockBadge(str(item, "status"));
            auto const code = key.sku.empty() ? key.id : key.sku;
            auto const chosen = wide && adminSelectedProduct == key;
            r.drawCard(b, chosen);
            if (chosen) r.fill({b.x, b.y, 2.f, b.h}, Cyan);
            auto const thumbW = std::clamp(b.w * .18f, 22.f, b.h >= 20.f ? 53.f : 29.f);
            drawAdminItemArt(r, {b.x + 3.f, b.y + 2.f, thumbW, b.h - 4.f}, item, s.gunsmith);
            float const iconW = thumbW + 8.f;
            float const nameW = b.w - iconW - reserved - 6.f;
            r.text({b.x + iconW, b.y, nameW, b.h >= 20.f ? b.h * .52f : b.h}, adminProductName(item), White, .92f);
            if (b.h >= 20.f) {
                Rect const codeRect{b.x + iconW, b.y + b.h * .49f, nameW, b.h * .51f};
                r.text(codeRect, std::format("{} · {}", adminCategories[categoryIndex], code), Muted, .80f);
                r.offerTooltip(codeRect, code);
            }
            r.drawBadge({b.x + b.w - badgeW - 3.f, b.y + (b.h - 12.f) * .5f, badgeW, 12.f}, badge, tint);
            if (showPrice) {
                auto const [amount, priceTint] = adminProductPrice(item, false);
                auto const currency = str(item, "currency");
                auto const x = b.x + b.w - badgeW - priceW - 6.f;
                if (!currency.empty() && amount != "—" && amount != "免费")
                    r.icon({x + 3.f, b.y + (b.h - 8.f) * .5f, 8.f, 8.f}, currencyIcon(currency), priceTint, "+", true);
                r.money({x + 12.f, b.y, priceW - 14.f, b.h}, amount, priceTint, .89f, Align::Right);
                r.offerTooltip({x, b.y, priceW, b.h}, adminProductPrice(item, true).first);
            }
            targets.push_back({b,
                               [this, key, wide] {
                                   adminSelectedProduct = key;
                                   adminDetailOffset = 0;
                                   if (!wide) adminStockPane = AdminStockPane::CompactDetail;
                               },
                               false});
        });
    }
    if (wide) {
        static Json const empty;
        adminProductDetails(r, {a.x + table.w + 7.f, a.y, a.w - table.w - 7.f, a.h}, shown ? *shown : empty, revision,
                            mutationsEnabled);
    }
}

#include "AdminAppearance.inl"
#include "AdminBot.inl"
#include "AdminReserve.inl"
#include "AdminAfk.inl"

void ClientUiHost::Impl::adminPanel(UiRenderer& r, Rect a, ClientSnapshot const& s) {
    adminDetailBounds = {};
    adminDetailLimit = 0;
    // The navigation receipt travels inside the correlated snapshot; feedback may arrive a frame earlier.
    if (!botNavigationRequestId.empty() && str(s.admin, "requestId") == botNavigationRequestId) {
        if (auto const& navigation = field(s.admin, "botNavigation"); navigation.is_object())
            botNavigationView = navigation;
        botNavigationRequestId.clear();
    }
    if (!adminRequestId.empty()) {
        auto const ackCode = str(s.roomFeedback, "code");
        auto const ackSnapshot = str(s.admin, "requestId") == adminRequestId;
        auto const ackFeedback = ackCode == "admin:" + adminRequestId;
        if (ackFeedback || ackSnapshot) {
            auto const& receipt = ackSnapshot ? s.admin : s.roomFeedback;
            auto const ok = boolean(receipt, "ok");
            if (appearanceRequest == adminRequestId) {
                appearanceRequest.clear();
                if (ok && editingAppearance) {
                    editingAppearance = false;
                    listOffset = 0;
                    blur();
                }
            }
            if (botSettingsRequestId == adminRequestId) {
                botSettingsRequestId.clear();
                if (ok && editingBotSettings) {
                    editingBotSettings = false;
                    botSettingsRuntimePane = false;
                    listOffset = 0;
                    blur();
                }
            }
            if (reserveRequest == adminRequestId) {
                reserveRequest.clear();
                if (ok && editingReserve) {
                    editingReserve = false;
                    listOffset = 0;
                    blur();
                }
            }
            if (afkSettingsRequestId == adminRequestId) {
                afkSettingsRequestId.clear();
                if (ok && editingAfkSettings) {
                    editingAfkSettings = false;
                    listOffset = 0;
                    blur();
                }
            }
            adminRequestId.clear();
            auto const message = str(receipt, "message");
            notify(std::string(ok ? "成功 · " : "失败 · ") + (message.empty() ? "管理员操作" : message),
                   ackFeedback ? s.roomFeedbackReceived : ClientClock::now());
        } else if (ClientClock::now() >= adminRequestDeadline) {
            if (appearanceRequest == adminRequestId) {
                appearanceRequest.clear();
                appearanceRevision = 0; // A timeout is not proof that the server did not apply the edit.
            }
            if (botSettingsRequestId == adminRequestId) {
                botSettingsRequestId.clear();
                botSettingsRevision = 0; // A timeout is not proof that the server did not apply the edit.
            }
            if (botNavigationRequestId == adminRequestId) botNavigationRequestId.clear();
            if (reserveRequest == adminRequestId) {
                reserveRequest.clear();
                reserveRevision = 0;
            }
            if (afkSettingsRequestId == adminRequestId) {
                afkSettingsRequestId.clear();
                afkSettingsRevision = 0; // A timeout is not proof that the server did not apply the edit.
            }
            adminRequestId.clear();
            notify("未收到确认 · 请刷新核对结果，不要重复提交");
            adminCommand({{"op", "request_snapshot"}});
        }
    } else if (!botNavigationRequestId.empty() && ClientClock::now() >= botNavigationDeadline) {
        botNavigationRequestId.clear();
        notify("未收到缓存操作结果 · 请刷新核对，不要重复提交");
        adminCommand({{"op", "request_snapshot"}});
    }
    auto const refresh = [this] { adminCommand({{"op", "request_snapshot"}}); };
    if (editingAppearance && (!s.accepted || !boolean(s.admin, "isOp") || s.connectionEpoch != appearanceEpoch ||
                              !str(s.waiting, "roomId").empty() || boolean(field(s.admin, "setup"), "active"))) {
        editingAppearance = false;
        blur();
    }
    if (editingBotSettings && (!s.accepted || !boolean(s.admin, "isOp") || s.connectionEpoch != botSettingsEpoch ||
                               !str(s.waiting, "roomId").empty() || boolean(field(s.admin, "setup"), "active"))) {
        editingBotSettings = false;
        botSettingsRuntimePane = false;
        blur();
    }
    if (editingReserve && (!s.accepted || !boolean(s.admin, "isOp") || s.connectionEpoch != reserveEpoch ||
                           !str(s.waiting, "roomId").empty() || boolean(field(s.admin, "setup"), "active"))) {
        editingReserve = false;
        blur();
    }
    if (editingAfkSettings && (!s.accepted || !boolean(s.admin, "isOp") || s.connectionEpoch != afkSettingsEpoch ||
                               !str(s.waiting, "roomId").empty() || boolean(field(s.admin, "setup"), "active"))) {
        editingAfkSettings = false;
        blur();
    }
    if (!boolean(s.admin, "isOp")) {
        r.text({a.x, a.y + 5.f, a.w, 20.f}, s.admin.is_object() ? "仅限服务器管理员" : "正在等待管理员快照",
               Amber, .88f, Align::Center);
        button(r, {a.x + (a.w - 80.f) * .5f, a.y + 29.f, 80.f, 20.f}, "刷新", refresh);
        return;
    }
    bool const allowed = s.accepted && str(s.waiting, "roomId").empty() && !isInActiveMatch(s) && !isRespawnLocked(s) &&
                         adminRequestId.empty();
    auto const section = static_cast<std::size_t>(adminTab);
    auto const columns = a.w >= 261.f ? static_cast<int>(adminTabLabels.size()) : 3;
    auto const nTabs = static_cast<int>(adminTabLabels.size());
    auto const tabRows = (nTabs + columns - 1) / columns;
    auto const tabW = a.w / static_cast<float>(columns);
    for (int i = 0; i < nTabs; ++i) {
        auto const target = static_cast<AdminTab>(i);
        tabButton(r,
                  {a.x + static_cast<float>(i % columns) * tabW, a.y + static_cast<float>(i / columns) * 18.f,
                   tabW - 2.f, 17.f},
                  adminTabLabels[static_cast<std::size_t>(i)], adminTab == target, [this, target] {
                      if (adminTab == target) return;
                      roomRulesTemplate.clear();
                      blur();
                      adminTabOffsets[static_cast<std::size_t>(adminTab)] =
                          (editingAppearance || editingBotSettings || editingReserve || editingAfkSettings) ? 0 : listOffset;
                      editingAppearance = false;
                      editingBotSettings = false;
                      editingReserve = false;
                      editingAfkSettings = false;
                      botSettingsRuntimePane = false;
                      adminTab = target;
                      listOffset = adminTabOffsets[static_cast<std::size_t>(adminTab)];
                      adminDetailBounds = {};
                  });
    }
    auto const tabsHeight = static_cast<float>(tabRows) * 18.f + 3.f;
    a.y += tabsHeight;
    a.h -= tabsHeight;
    if (a.h >= 128.f) {
        r.fill({a.x, a.y + 4.f, 2.f, 13.f}, Cyan);
        r.text({a.x + 6.f, a.y, a.w - 104.f, 21.f},
               editingAfkSettings ? "挂机管理"
               : editingReserve   ? "备弹倍率"
               : editingBotSettings ? "AI 与性能"
               : editingAppearance ? "名牌与队服"
                                    : adminTabLabels[section],
               White, 1.10f);
        r.text({a.x + a.w - 100.f, a.y, 100.f, 21.f}, adminRequestId.empty() ? "管理员终端" : "等待服务器确认…",
               Amber, .86f, Align::Right);
        a.y += 24.f;
        a.h -= 24.f;
    }
    if (adminTab == AdminTab::Templates && !roomRulesTemplate.empty()) {
        auto const& maps = list(s.admin, "templates");
        auto const it = std::ranges::find_if(maps, [&](auto const& m) { return str(m, "id") == roomRulesTemplate; });
        if (it == maps.end() || field(*it, "roomRules") != originalRules) {
            roomRulesTemplate.clear();
            notify("地图规则已更新，请重新打开");
            return;
        }
        auto const& defaults = field(s.admin, "config");
        auto const& taczDefaults = field(defaults, "tacz");
        auto const& options = list(*it, "modes");
        bool const team = std::ranges::any_of(options, [](Json const& m) { return m != "ffa"; });
        auto effective = [&](char const* k) {
            int v = integer(draftRules, k);
            return v ? v : integer(defaults, k);
        };
        auto const limit = effective("maxPlayers");
        auto const throwableCap = std::clamp(integer(taczDefaults, "throwableCount", 2), 0, 8);
        auto const heavyCap = std::clamp(integer(taczDefaults, "heavyReserveMagazines", 1), 0, 8);
        auto const throwableMode = integer(draftRules, "throwablesMode", -1);
        auto const heavyMode = integer(draftRules, "heavyWeaponsMode", -1);
        auto const throwableRuleCount = integer(draftRules, "throwableCount", -1);
        auto const heavyRuleCount = integer(draftRules, "heavyReserveMagazines", -1);
        bool const valid = effective("minPlayers") <= limit && (!team || limit % 2 == 0) &&
                           throwableMode >= -1 && throwableMode <= 1 && heavyMode >= -1 && heavyMode <= 1 &&
                           (throwableMode != 1 || boolean(taczDefaults, "allowThrowables", true)) &&
                           (heavyMode != 1 || boolean(taczDefaults, "allowHeavyWeapons", true)) &&
                           (throwableRuleCount == -1 || (throwableRuleCount >= 0 && throwableRuleCount <= throwableCap)) &&
                           (heavyRuleCount == -1 || (heavyRuleCount >= 0 && heavyRuleCount <= heavyCap));
        auto const modeText = [](int value) { return value < 0 ? "继承" : value == 0 ? "禁用" : "允许"; };
        rows(r, a, 11, 24.f, [&](int i, Rect b) {
            auto const x = b.x, y = b.y, w = b.w;
            if (i == 0) {
                r.text(b, "房间规则  /  " + str(*it, "displayName") + "  ·  仅新房间生效", White, .91f);
            } else if (i <= 4) {
                struct Rule { char const *key, *label; int lo, hi, step; };
                Rule const rules[]{{"minPlayers","最低开局人数",2,64,1}, {"maxPlayers","参战上限",2,64,team ? 2 : 1},
                                   {"targetScore","目标分",1,10000,1}, {"matchDurationSec","时长（秒）",30,3600,30}};
                auto const rule = rules[i-1];
                auto const value = effective(rule.key);
                auto const custom = integer(draftRules, rule.key) != 0;
                r.text({x,y,w-141,18}, rule.label, White, .85f);
                button(r,{x+w-140,y,49,18},custom ? "自定义" : "继承", [this,rule,value,custom] {
                    draftRules[rule.key] = custom ? 0 : value;
                },allowed,custom ? Amber : Cyan);
                button(r,{x+w-87,y,19,18},"−",[this,rule,value] {
                    draftRules[rule.key] = std::max(rule.lo,value-rule.step);
                },allowed && value>rule.lo);
                r.text({x+w-67,y,47,18},std::to_string(value),custom ? White : Muted,.88f,Align::Center);
                button(r,{x+w-19,y,19,18},"+",[this,rule,value] {
                    draftRules[rule.key] = std::min(rule.hi,value+rule.step);
                },allowed && value<rule.hi);
            } else if (i == 5) {
                auto const hint = team ? std::format("每队上限 {} 人",limit/2) : std::format("个人死斗 · {} 人",limit);
                r.text(b,valid ? hint + "  ·  AI 占参战名额" : "请核对人数、规则模式与补给上限",valid ? Cyan : Amber,.84f);
            } else if (i == 6 || i == 7) {
                bool const throwable = i == 6;
                auto const key = throwable ? "throwablesMode" : "heavyWeaponsMode";
                auto const label = throwable ? "投掷物规则" : "重武器规则";
                auto const capKey = throwable ? "allowThrowables" : "allowHeavyWeapons";
                auto const value = integer(draftRules, key, -1);
                bool const serverAllows = boolean(taczDefaults, capKey, true);
                int const next = value < 0 ? (serverAllows ? 1 : 0) : value == 1 ? 0 : -1;
                r.text({x,y,w-125,18}, label, White, .84f);
                button(r,{x+w-122,y,120,18},modeText(value),[this,key,next]{draftRules[key]=next;},
                       allowed && (next != 1 || serverAllows),value == 0 ? Amber : Cyan);
            } else if (i == 8 || i == 9) {
                bool const throwable = i == 8;
                auto const key = throwable ? "throwableCount" : "heavyReserveMagazines";
                auto const label = throwable ? "每投掷位数量" : "重武器备弹弹匣";
                int const cap = throwable ? throwableCap : heavyCap;
                int const raw = integer(draftRules, key, -1);
                int const value = raw < 0 ? cap : std::min(raw, cap);
                r.text({x,y,w-91,18}, label, White, .84f);
                button(r,{x+w-88,y,20,18},"−",[this,key,value]{draftRules[key]=std::max(0,value-1);},allowed && value>0);
                r.text({x+w-66,y,44,18},raw < 0 ? std::format("继承 · {}",cap) : std::to_string(value),
                       raw < 0 ? Muted : Cyan,.81f,Align::Center);
                button(r,{x+w-20,y,20,18},"+",[this,key,value]{draftRules[key]=std::min(8,value+1);},allowed && value<cap);
                button(r,{x+w-140,y,49,18},raw < 0 ? "继承" : "自定义",[this,key,raw,value]{
                    draftRules[key]=raw < 0 ? value : -1;
                },allowed,raw < 0 ? Cyan : Amber);
            } else {
                float const width = w/3.f;
                button(r,{x,y,width-3,18},"返回",[this]{roomRulesTemplate.clear(); listOffset=0;});
                button(r,{x+width,y,width-3,18},"全部继承",[this]{
                    for (auto it=draftRules.begin(); it!=draftRules.end(); ++it) {
                        auto const key=it.key();
                        it.value() = key == "throwablesMode" || key == "heavyWeaponsMode" ||
                                     key == "throwableCount" || key == "heavyReserveMagazines" ? -1 : 0;
                    }
                },allowed);
                button(r,{x+2*width,y,width-3,18},"保存规则",[this]{
                    adminCommand({{"op","template_room_rules"},{"id",roomRulesTemplate},
                                  {"expected",originalRules},{"rules",draftRules}});
                    roomRulesTemplate.clear();
                    listOffset=0;
                },allowed && valid && draftRules!=originalRules,Amber);
            }
        });
        return;
    }
    if (adminTab == AdminTab::Armory) {
        adminCatalog(r, a, s, allowed && !boolean(field(s.admin, "setup"), "active"));
        return;
    }

    struct Action {
        std::string_view label;
        Json payload;
        Color tint = Cyan;
        bool close = false;
        bool enabled = true;
        bool monetary = false;
    };
    auto const action = [&](Rect b, Action const& cmd) {
        auto const can = cmd.enabled && allowed;
        button(
            r, b, cmd.monetary ? std::string_view{} : cmd.label,
            [this, data = cmd.payload, close = cmd.close] {
                auto const latest = session.snapshot();
                if (screen == Screen::AdminPanel && latest->accepted && boolean(latest->admin, "isOp") &&
                    !isInActiveMatch(*latest) && !isRespawnLocked(*latest))
                    adminCommand(data, close);
                else
                    notify("管理员权限或房间状态已变化");
            },
            can, cmd.tint);
        if (cmd.monetary) {
            auto const pad = std::min(3.f, b.w * .1f);
            r.money({b.x + pad, b.y, b.w - 2 * pad, b.h}, cmd.label, can ? cmd.tint : Muted, .88f, Align::Center);
        }
    };
    auto const actionRow = [&](Rect b, std::span<Action const> cmds) {
        auto const stride = (b.w + 4.f) / static_cast<float>(cmds.size());
        for (std::size_t i = 0; i < cmds.size(); ++i)
            action({b.x + static_cast<float>(i) * stride, b.y, stride - 4.f, b.h}, cmds[i]);
    };
    auto const confirm = [&](Rect b, std::string_view label, std::string prompt, Json data, bool enabled) {
        button(
            r, b, label,
            [this, prompt = std::move(prompt), data = std::move(data)] {
                adminPrompt = prompt;
                adminConfirmNote.clear();
                pendingAdmin = data;
                dialog = Dialog::AdminConfirm;
            },
            enabled && allowed, Red);
    };
    auto const onOff = [](bool enabled) { return enabled ? "开" : "关"; };
    auto const dimensions = [](Json const& item) {
        return std::format("{}×{}×{}", integer(item, "sizeX"), integer(item, "sizeY"), integer(item, "sizeZ"));
    };
    Action const refreshButton{"刷新", {{"op", "request_snapshot"}}};
    if (adminTab == AdminTab::Overview) {
        auto const& lobby = field(s.admin, "lobby");
        auto const& setup = field(s.admin, "setup");
        bool const settingUp = boolean(setup, "active"), lobbySetup = boolean(setup, "lobby");
        auto const corner = [&](std::string_view key) {
            auto const& p = field(setup, key);
            if (!p.is_object()) return p.is_null() ? std::string("未锁定") : std::string("已锁定");
            return std::format("{:.0f},{:.0f},{:.0f}", real(p, "x"), real(p, "y"), real(p, "z"));
        };
        auto const setupAction = [](std::string_view verb) -> Json {
            return {{"op", "setup_action"}, {"action", verb}};
        };
        auto const hasMode = [&](std::string_view mode) {
            auto const& enabledModes = list(setup, "modes");
            return std::ranges::any_of(enabledModes, [mode](Json const& item) {
                auto const* value = item.get_ptr<std::string const*>();
                return value && *value == mode;
            });
        };
        bool const teams = hasMode("tdm") || hasMode("td") || hasMode("dom") || hasMode("snd");
        bool const ffa = hasMode("ffa"), dom = hasMode("dom"), snd = hasMode("snd");
        // Put the container policy directly above Save in the same scrollable
        // template draft. A lobby selection does not capture any containers.
        rows(r, a, settingUp ? (lobbySetup ? 10 : 14) : 4, 22.f, [&](int i, Rect b) {
            if (!lobbySetup && settingUp && i == 9) {
                auto const include = boolean(setup, "includeContainerItems", true);
                auto const id = str(setup, "id");
                button(r, b, include ? "保留容器物品：开" : "保留容器物品：关", [this, id] {
                    auto const latest = session.snapshot();
                    auto const& draft = field(latest->admin, "setup");
                    if (screen != Screen::AdminPanel || !latest->accepted || !boolean(latest->admin, "isOp") ||
                        !str(latest->waiting, "roomId").empty() || isInActiveMatch(*latest) || isRespawnLocked(*latest) ||
                        !adminRequestId.empty() || !boolean(draft, "active") || boolean(draft, "lobby") ||
                        id.empty() || str(draft, "id") != id) {
                        notify("管理员权限或模板草稿已变化");
                        return;
                    }
                    auto requestId = nonce();
                    if (!session.sendRoomAction(Room::AdminCommand,
                            {{"op", "setup_action"}, {"action", "containerItems"},
                             {"value", !boolean(draft, "includeContainerItems", true)}, {"requestId", requestId}})) {
                        notify("管理员请求未发出 · 会话未就绪");
                        return;
                    }
                    adminRequestId = std::move(requestId);
                    adminRequestDeadline = ClientClock::now() + 8s;
                    notify("等待服务器确认…");
                }, allowed && !id.empty(), include ? Green : Amber);
                r.offerTooltip(b, "开启：模板保存容器及其中物品。关闭：保留容器方块，铺设后内部为空。");
                return;
            }
            if (!lobbySetup && settingUp && i > 9) --i;
            switch (i) {
            case 0:
                r.drawPanel(b, Amber);
                r.text(b.inset(3.f),
                       !boolean(lobby, "configured")
                           ? "全局大厅尚未设置"
                           : std::format("大厅位置 {:.1f}, {:.1f}, {:.1f} · 维度 {}", real(lobby, "x"),
                                         real(lobby, "y"), real(lobby, "z"), integer(lobby, "dim")),
                       White, .86f);
                break;
            case 1:
                r.drawCard(b);
                r.text(b.inset(3.f),
                       std::format("大厅保护：{} · 半径 {:.1f} · {}", onOff(boolean(lobby, "protectLobby")),
                                   real(lobby, "protectRadius"),
                                   boolean(lobby, "hasBounds") ? "已框选保护盒" : "未框选保护盒"),
                       Muted, .84f);
                break;
            case 2: {
                Action const cmds[]{{"设为当前位置", {{"op", "set_lobby"}}},
                                    {"框选大厅保护盒", {{"op", "edit_lobby"}}, Amber}};
                actionRow(b, cmds);
                break;
            }
            case 3: {
                Action const cmds[]{{"重载全部配置", {{"op", "reload_all"}}, Amber},
                                    {"打开表单管理总控", adminForm("hub"), Cyan, true}};
                actionRow(b, cmds);
                break;
            }
            case 4:
                r.drawPanel(b, Amber);
                r.text(b.inset(3.f),
                       lobbySetup ? "正在框选全局大厅"
                                  : "正在布置模板 · " + str(setup, "displayName", str(setup, "id")),
                       Amber, .90f);
                break;
            case 5:
                r.text({b.x + 3.f, b.y, b.w * .5f - 5.f, b.h}, "A: " + corner("cornerA"), White, .83f);
                r.text({b.x + b.w * .5f, b.y, b.w * .5f - 3.f, b.h}, "B: " + corner("cornerB"), White, .83f);
                break;
            case 6:
                r.text(b,
                       std::format("{} · 集结{} / 红{} 蓝{} 中立{} 目标{}",
                                   boolean(setup, "boundsReady") ? dimensions(setup) : "等待框选",
                                   boolean(setup, "hasGather") ? 1 : 0, integer(setup, "redCount"),
                                   integer(setup, "blueCount"), integer(setup, "ffaCount"),
                                   integer(setup, "objectiveCount")),
                       Muted, .84f);
                break;
            case 7: {
                Action const cmds[]{{"锁角点 A", setupAction("corner_a")},
                                    {"锁角点 B", setupAction("corner_b")},
                                    {"设集结", setupAction("gather")}};
                actionRow(b, cmds);
                break;
            }
            case 8: {
                Action const cmds[]{{"加红点", setupAction("red"), Red, false, !lobbySetup && teams},
                                    {"加蓝点", setupAction("blue"), Blue, false, !lobbySetup && teams},
                                    {"撤销", setupAction("undo"), Amber}};
                actionRow(b, cmds);
                break;
            }
            case 9: {
                Action const cmds[]{{"保存", setupAction("save"), Green}, {"取消", setupAction("cancel"), Red}};
                actionRow(b, cmds);
                break;
            }
            case 10: {
                Action const cmds[]{{"加中立出生", setupAction("neutral"), Cyan, false, ffa},
                                    {"加爆破 A", setupAction("bomb_a"), Cyan, false, snd},
                                    {"加爆破 B", setupAction("bomb_b"), Cyan, false, snd}};
                actionRow(b, cmds);
                break;
            }
            case 11: {
                Action const cmds[]{{"加占领 A", setupAction("capture_a"), Cyan, false, dom},
                                    {"加占领 B", setupAction("capture_b"), Cyan, false, dom},
                                    {"加占领 C", setupAction("capture_c"), Cyan, false, dom}};
                actionRow(b, cmds);
                break;
            }
            case 12:
                r.text(b, "各模式所需点位和维度由服务器校验。", Muted, .83f);
                break;
            default:
                break;
            }
        });
        return;
    }

    auto const toolbar = [&](std::span<Action const> cmds) {
        constexpr float h = 18.f;
        actionRow({a.x, a.y, a.w, h}, cmds);
        a.y += h + 3.f;
        a.h -= h + 3.f;
    };
    bool const templatesPage = adminTab == AdminTab::Templates, rooms = adminTab == AdminTab::Rooms;
    Action const templateToolbar[]{{"＋ 新建模板（表单）", adminForm("create_template"), Amber, true}, refreshButton};
    bool const deferTemplateToolbar = templatesPage && a.h < 78.f;
    if (templatesPage) {
        if (!deferTemplateToolbar) toolbar(templateToolbar);
    } else if (rooms) {
        if (editingAppearance) {
            drawAppearance(r, a, s, allowed);
            return;
        }
        if (editingBotSettings) {
            drawBotSettings(r, a, s, allowed);
            return;
        }
        if (editingReserve) {
            drawReserve(r, a, s, allowed);
            return;
        }
        if (editingAfkSettings) {
            drawAfkSettings(r, a, s, allowed);
            return;
        }
        int const entryCols = a.w >= 560.f ? 4 : 2;
        int const entryRows = (4 + entryCols - 1) / entryCols;
        float const entryW = (a.w - 3.f * static_cast<float>(entryCols - 1)) / static_cast<float>(entryCols);
        bool const narrowEntry = entryCols == 2;
        bool const setupActive = boolean(field(s.admin, "setup"), "active");
        auto const entryAt = [&](int n) {
            auto const row = n / entryCols;
            auto const col = n % entryCols;
            return Rect{a.x + static_cast<float>(col) * (entryW + 3.f), a.y + static_cast<float>(row) * 21.f,
                        entryW, 18.f};
        };
        button(r, entryAt(0), narrowEntry ? "名牌队服" : "名牌与队服",
               [this] { openAppearance(); },
               allowed && !setupActive && integer<std::uint64_t>(s.admin, "appearanceRevision") != 0);
        button(r, entryAt(1), "AI 与性能",
               [this] { openBotSettings(); },
               allowed && !setupActive && integer<std::uint64_t>(s.admin, "botSettingsRevision") != 0 &&
                   botNavigationRequestId.empty());
        button(r, entryAt(2), narrowEntry ? "武器补给" : "武器与投掷物补给", [this] { openReserve(); },
               allowed && !setupActive && integer<std::uint64_t>(adminReserveConfig(s), "reserveRevision") != 0);
        button(r, entryAt(3), "挂机管理", [this] { openAfkSettings(); },
               allowed && !setupActive && integer<std::uint64_t>(s.admin, "afkSettingsRevision") != 0 &&
                   botNavigationRequestId.empty());
        auto const entryHeight = static_cast<float>(entryRows) * 21.f;
        a.y += entryHeight;
        a.h -= entryHeight;
        bool const narrow = a.w < 318.f;
        constexpr int testGrant = 500;
        auto const amount = formatAmount(testGrant);
        auto const killPointsLabel = narrow ? amount + "击杀点" : "＋" + amount + " 击杀点";
        auto const arenaCoinsLabel = narrow ? amount + "竞技币" : "＋" + amount + " 竞技币";
        Action const cmds[]{{narrow ? "编辑配置" : "编辑插件配置", adminForm("edit_config"), Amber, true},
                            {killPointsLabel,
                             {{"op", "grant_test_currency"}, {"killPoints", testGrant}, {"arenaCoins", 0}},
                             Cyan, false, true, true},
                            {arenaCoinsLabel,
                             {{"op", "grant_test_currency"}, {"killPoints", 0}, {"arenaCoins", testGrant}},
                             Cyan, false, true, true},
                            refreshButton};
        if (narrow && a.h >= 102.f) {
            toolbar(std::span{cmds}.first<2>());
            toolbar(std::span{cmds}.last<2>());
        } else
            toolbar(cmds);
    } else {
        Action const cmds[]{{"＋ 创建套装（表单）", adminForm("create_kit"), Amber, true}, refreshButton};
        toolbar(cmds);
    }

    auto const& entries = list(s.admin, templatesPage ? "templates" : rooms ? "rooms" : "kits");
    bool const compact = a.w < 430.f;
    bool const stacked = compact || (templatesPage && a.w < 680.f);
    auto const actionColumns = templatesPage && a.w < 390.f ? 3 : templatesPage ? 7 : rooms ? 2 : 1;
    auto const step = templatesPage ? (actionColumns == 3 ? 91.f : stacked ? 61.f : 50.f) : stacked ? 48.f : 44.f;
    auto const configRows = rooms ? (compact ? 2 : 1) : 0;
    auto const headerRows = configRows + (deferTemplateToolbar ? 1 : 0);
    if (entries.empty() && headerRows == 0) r.text({a.x, a.y, a.w, 19.f}, "暂无条目", Muted, .86f, Align::Center);
    rows(r, a, static_cast<int>(entries.size()) + headerRows, step, [&](int i, Rect b) {
        if (deferTemplateToolbar && i == 0) {
            actionRow({b.x, b.y, b.w, 20.f}, templateToolbar);
            return;
        }
        r.drawCard(b, b.contains(r.mouse));
        auto const textLine = [&](float y, float w, std::string_view label, Color tint = Muted) {
            r.text({b.x + 5.f, b.y + y, w, 13.f}, label, tint);
        };
        if (i < configRows) {
            auto const& c = field(s.admin, "config");
            auto const toggles =
                std::format("友伤 {} · 补位 {} · 平衡 {}", onOff(boolean(c, "friendlyFire")),
                            onOff(boolean(c, "allowJoinInProgress")), onOff(boolean(c, "enforceTeamBalance")));
            auto const [primaryMags, secondaryMags] = adminReserveValues(adminReserveConfig(s));
            auto const protection =
                std::format("禁炸 {} · 禁碎 {} · 备弹 {}/{}", onOff(boolean(c, "blockExplosiveTerrainDamage")),
                            onOff(boolean(c, "blockBulletGlassBreak")), primaryMags, secondaryMags);
            auto const& tacz = field(c, "tacz");
            auto const tactical = std::format("投掷物 {} · 重武器 {} · 每位 {} 枚", onOff(boolean(tacz,"allowThrowables",true)),
                                              onOff(boolean(tacz,"allowHeavyWeapons",true)), integer(tacz,"throwableCount",2));
            if (compact && i == 1) {
                textLine(1.f, b.w - 10.f, toggles);
                textLine(14.f, b.w - 10.f, protection + " · " + tactical);
            } else {
                textLine(1.f, b.w - 10.f,
                         std::format("配置 · {} · 人数 {}–{} · 目标 {}", str(c, "language", "—"),
                                     integer(c, "minPlayers"), integer(c, "maxPlayers"), integer(c, "targetScore")),
                         Amber);
                textLine(14.f, b.w - 10.f,
                         std::format("倒数 {}s · 局长 {}s · 重生 {}s · 保护 {:g}s", integer(c, "countdownSec"),
                                     integer(c, "matchDurationSec"), integer(c, "respawnDelaySec"),
                                     real(c, "spawnProtectionSec")));
                if (!compact) textLine(27.f, b.w - 10.f, toggles + " · " + protection + " · " + tactical);
            }
            return;
        }
        auto const& item = entries[static_cast<std::size_t>(i - headerRows)];
        auto const id = str(item, rooms ? "roomId" : "id");
        auto const name = str(item, rooms ? "roomName" : "displayName", id);
        auto const valid = !id.empty();
        auto const buttons = templatesPage ? 7 : rooms ? 2 : 1;
        auto const actionW = templatesPage ? 62.f : 64.f;
        auto const at = [&](int n) {
            if (stacked) {
                auto const stride = (b.w - 4.f) / static_cast<float>(actionColumns);
                return Rect{b.x + 3.f + static_cast<float>(n % actionColumns) * stride,
                            b.y + (templatesPage ? 38.f : 27.f) + 15.f * static_cast<float>(n / actionColumns),
                            stride - 2.f, templatesPage ? 14.f : 13.f};
            }
            return Rect{b.x + b.w - static_cast<float>(buttons - n) * (actionW + 4.f), b.y + 11.f, actionW, 17.f};
        };
        auto const label = [&](std::string detail, Color tint = Muted) {
            auto const w = b.w - 10.f - (stacked ? 0.f : static_cast<float>(buttons) * (actionW + 4.f));
            textLine(1.f, w, name + " / " + id, White);
            textLine(14.f, w, detail, tint);
        };
        if (templatesPage) {
            std::string mapModes;
            for (auto const& value : list(item, "modes")) {
                if (auto const* code = value.get_ptr<std::string const*>()) {
                    if (!mapModes.empty()) mapModes += "、";
                    mapModes += modeLabel(*code);
                }
            }
            bool const inUse = boolean(item, "inUse"), maintenance = boolean(item, "maintenance");
            auto const contents = std::format("容器物品：{}", onOff(boolean(item, "includeContainerItems", true)));
            auto const revision = integer<std::uint64_t>(item, "presentationRevision");
            auto const presentation = mapPresentation(net::MapPresentationScope::Admin, id, revision);
            Rect const thumb{b.x + 4.f, b.y + 3.f, 52.f, 30.f};
            (void)drawMapCover(r, thumb, presentation, CoverFit::Thumbnail);
            auto const hasCover = str(field(presentation, "cover"), "source", "none") != "none";
            if (hasCover) {
                targets.push_back({thumb, [this, presentation, name, id, revision] {
                    openMapCover(presentation, name, false, net::MapPresentationScope::Admin, id, revision);
                }, false});
                r.offerTooltip(thumb, "放大查看封面");
            }
            auto const w = b.w - 65.f - (stacked ? 0.f : static_cast<float>(buttons) * (actionW + 4.f));
            auto const textX = b.x + 61.f;
            r.text({textX, b.y + 1.f, w, 12.f}, name == id ? name : name + " · " + id, White, .94f);
            auto const detail = std::format("{} · {} · {} 人{}{}", contents, dimensions(item), integer(item, "maxPlayers"),
                                            maintenance ? " · 维护中" : "", inUse ? " · 使用中" : "");
            r.text({textX, b.y + 13.f, w, 11.f}, detail, maintenance ? Amber : Muted, .80f);
            auto const description = str(presentation, "description");
            auto const tags = mapModes.empty() ? "未配置模式" : mapModes;
            Rect const hint{textX, b.y + 24.f, w, 11.f};
            r.text(hint, description.empty() ? tags : tags + " · " + description, Muted, .80f);
            r.offerTooltip(hint, description.empty() ? tags : tags + " · " + description);
            action(at(0), {"编辑地图", {{"op", "template_edit"}, {"id", id}}, Cyan, true, valid && !inUse});
            action(at(1), {std::string("维护:") + onOff(maintenance),
                           {{"op", "template_maintenance"}, {"id", id}, {"maintenance", !maintenance}},
                           maintenance ? Amber : Cyan,
                           false,
                           valid});
            auto const rule = [&](int n, std::string_view title, std::string_view key) {
                auto const value = boolean(item, key);
                action(at(n), {std::format("{}:{}", title, onOff(value)),
                               {{"op", "template_rule"}, {"id", id}, {"key", key}, {"value", !value}},
                               value ? Amber : Cyan,
                               false,
                               valid});
            };
            rule(2, "爆炸", "allowExplosionDestroy");
            rule(3, "碎玻璃", "allowGlassBreak");
            button(r, at(6), "房间规则", [this,id,rules=field(item,"roomRules")] {
                roomRulesTemplate=id;
                originalRules=draftRules=rules;
                listOffset=0;
                blur();
            }, valid && allowed && field(item,"roomRules").is_object(), Cyan);
            confirm(at(4), "删除", "确认删除 " + id + "？", {{"op", "template_delete"}, {"id", id}}, valid && !inUse);
            button(r, at(5), "配置封面", [this, id] { openAdminCoverEditor(id); },
                   valid && coverEditorAuthorized(s) && adminRequestId.empty(), Amber);
        } else if (rooms) {
            label(std::format("#{} · {} · 玩家 {}/{} · {} {} · 观战 {} · {} · {} · {}", str(item, "roomCode", "—"),
                              boolean(item, "isPrivate") ? "私密" : "公开", integer(item, "playerCount"),
                              integer(item, "maxPlayers"), boolean(item, "plannedBots") ? "预计 Bot" : "Bot",
                              integer(item, "botCount"), integer(item, "spectatorCount"),
                              modeLabel(str(item, "mode")), adminRoomState(str(item, "state")),
                              str(item, "templateId")));
            action(at(0), {"强开", {{"op", "room_force"}, {"roomId", id}, {"action", "start"}}, Amber, false, valid});
            confirm(at(1), "强停", "确认强制停止 " + name + "？",
                    {{"op", "room_force"}, {"roomId", id}, {"action", "stop"}}, valid);
        } else {
            bool const archived = boolean(item, "archived");
            label(std::format("{} · {} 件 · {}", boolean(item, "isDefault") ? "默认套装" : "自定义预设",
                              integer(item, "itemCount"),
                              archived                   ? "已归档"
                              : boolean(item, "enabled") ? "启用"
                                                         : "停用"));
            button(
                r, at(0), "管理商品",
                [this, id] {
                    auto const latest = session.snapshot();
                    auto const& products = list(latest->admin, "products");
                    auto const found = std::ranges::find_if(products, [&](Json const& row) {
                        auto const key = adminProductKey(row);
                        return key.type == "preset" && key.id == id;
                    });
                    if (!boolean(latest->admin, "isOp") || found == products.end()) {
                        notify("套装目录已变化 · 请刷新");
                        return;
                    }
                    adminTabOffsets[static_cast<std::size_t>(adminTab)] = listOffset;
                    adminTab = AdminTab::Armory;
                    listOffset = adminDetailOffset = 0;
                    adminArmoryCategory = adminCategory(*found);
                    adminSearch = id;
                    adminSelectedProduct = adminProductKey(*found);
                    adminStockFilter =
                        str(*found, "status") == "archived" ? AdminStockFilter::Archived : AdminStockFilter::All;
                    adminStockPane = AdminStockPane::Catalog;
                },
                valid);
        }
    });
}
