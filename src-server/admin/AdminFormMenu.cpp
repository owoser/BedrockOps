#include "admin/AdminFormMenu.h"
#include "admin/ProductAdmin.h"

#include "armory/ArmoryManager.h"
#include "armory/TaczNbtCodec.h"
#include "core/Config.h"
#include "core/I18n.h"
#include "economy/EconomyService.h"
#include "items/FunctionalItems.h"
#include "net/ServerNetGateway.h"
#include "room/RoomManager.h"
#include "setup/SetupSession.h"

#include "ll/api/form/CustomForm.h"
#include "ll/api/form/SimpleForm.h"
#include "ll/api/service/Bedrock.h"
#include "mc/platform/UUID.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/Level.h"
#include "mc/world/phys/HitResult.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fmt/format.h>
#include <iterator>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gamemod_tacz {

bool isOpPlayer(Player const& player) {
    return player.isOperator() || player.getCommandPermissionLevel() >= CommandPermissionLevel::GameDirectors;
}

namespace {
using json = nlohmann::json;
using ll::form::CustomForm;
using ll::form::CustomFormResult;
using ll::form::SimpleForm;
using Results = CustomFormResult::value_type;
using Button = std::pair<std::string, std::function<void(Player&)>>;

AdminFormMenu::Callbacks callbacks;
std::uint64_t nextTicket = 0;
using Clock = std::chrono::steady_clock;
struct Ticket { std::uint64_t id; Clock::time_point expires; };
std::unordered_map<std::string, Ticket> tickets;

RoomManager& rooms() { return RoomManager::getInstance(); }
ArmoryManager& armory() { return ArmoryManager::getInstance(); }
SetupSessionManager& setup() { return SetupSessionManager::getInstance(); }


std::pair<std::string, std::uint64_t> issue(Player const& player) {
    auto const uuid = player.getUuid().asString();
    auto const ticket = ++nextTicket;
    tickets[uuid] = {ticket, Clock::now() + std::chrono::minutes(5)};
    return {uuid, ticket};
}

Player* consume(std::string const& uuid, std::uint64_t ticket, Player const& sender) {
    if (sender.getUuid().asString() != uuid) return nullptr;
    auto const it = tickets.find(uuid);
    if (it == tickets.end() || it->second.id != ticket) return nullptr;
    bool const expired = Clock::now() >= it->second.expires;
    tickets.erase(it);
    if (expired) return nullptr;
    auto level = ll::service::getLevel();
    auto* player = level ? level->getPlayer(mce::UUID::fromString(uuid)) : nullptr;
    return player && player == &sender && isOpPlayer(*player) && AdminFormMenu::canOpen(*player) ? player : nullptr;
}

void menu(Player& player, std::string const& title, std::string const& content, std::vector<Button> buttons) {
    auto [uuid, ticket] = issue(player);
    SimpleForm form(title, content);
    for (auto const& button : buttons) form.appendButton(button.first);
    form.sendTo(player, [uuid = std::move(uuid), ticket, buttons = std::move(buttons)](Player& sender, int index, ll::form::FormCancelReason cancelled) {
        auto* op = consume(uuid, ticket, sender);
        if (!op || cancelled || index < 0 || static_cast<std::size_t>(index) >= buttons.size()) return;
        try { buttons[static_cast<std::size_t>(index)].second(*op); }
        catch (std::exception const& e) { op->sendMessage(std::string("管理操作失败：") + e.what()); }
    });
}

template <class Submit>
void custom(Player& player, CustomForm& form, Submit submit) {
    auto [uuid, ticket] = issue(player);
    form.sendTo(player, [uuid = std::move(uuid), ticket, submit = std::move(submit)](
        Player& sender, CustomFormResult const& values, ll::form::FormCancelReason cancelled
    ) {
        auto* op = consume(uuid, ticket, sender);
        if (!op || cancelled || !values) return;
        try { submit(*op, *values); }
        catch (std::exception const& e) { op->sendMessage(std::string("表单输入无效：") + e.what()); }
    });
}

bool command(Player& player, json const& payload) {
    return AdminFormMenu::canOpen(player) && callbacks.execute && callbacks.execute(player, payload);
}

bool saved(Player& player, bool ok, std::string message, bool catalog = false, bool roomList = false) {
    return command(player, {{"op", "form_saved"}, {"ok", ok}, {"message", std::move(message)},
                            {"catalogChanged", catalog}, {"roomsChanged", roomList}});
}

std::string text(Results const& values, char const* name, std::size_t limit = 256) {
    auto const& s = std::get<std::string>(values.at(name));
    if (s.size() > limit || s.find('\0') != std::string::npos) throw std::runtime_error(std::string("字段过长或非法：") + name);
    return s;
}

bool toggle(Results const& values, char const* name) {
    // LeviLamina CustomFormElementResult stores its boolean as uint64.
    return std::get<uint64>(values.at(name)) != 0;
}

template <class Number>
Number number(Results const& values, char const* name, Number minimum, Number maximum) {
    auto const s = text(values, name, 32);
    Number out{};
    auto const [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    if (ec != std::errc{} || end != s.data() + s.size() || !std::isfinite(static_cast<double>(out)) || out < minimum || out > maximum) {
        throw std::runtime_error(std::string("数值不合法或超出范围：") + name);
    }
    return out;
}

std::size_t option(std::vector<std::string> const& choices, std::string_view selected) {
    auto const it = std::ranges::find(choices, selected);
    return it == choices.end() ? 0 : static_cast<std::size_t>(it - choices.begin());
}

std::vector<std::string> const categories{"auto", "primary", "secondary", "melee", "tactical", "attachment"};
std::vector<std::string> const supplyKinds{"double_kill_points", "reserve_ammo_boost", "supply_voucher", "tactical_pack"};
std::vector<std::string> const tiers{"自动", "scope", "muzzle", "stock", "grip", "extended_mag", "laser"};
std::vector<std::string> const currencies{"kill_points", "arena_coins"};

bool availableForCapture(Player& player) {
    if (!setup().isInSetup(player.getUuid().asString())) return true;
    player.sendMessage("请先结束当前选点会话，再采集背包、物品或箱子");
    return false;
}

BlockLocation chest(Player const& player) {
    auto const hit = player.traceRay(5.5f, false, true);
    if (hit.mType != HitResultType::Tile) throw std::runtime_error("请在打开表单前近距离对准目标箱子");
    return {playerLocation(player).dimension, hit.mBlock.x, hit.mBlock.y, hit.mBlock.z};
}

void confirm(Player& player, std::string const& content, std::function<void(Player&)> execute) {
    menu(player, "确认管理员操作", content, {{"确认", std::move(execute)}, {"取消", [](Player&) {}}});
}

void setupMenu(Player& player);
void lobbyMenu(Player& player);
void templateMenu(Player& player);
void armoryMenu(Player& player);
void kitMenu(Player& player);
void roomMenu(Player& player);

void createTemplate(Player& player) {
    CustomForm form("新建地图模板");
    form.appendInput("id", "模板 ID", "arena_id")
        .appendInput("displayName", "显示名称")
        .appendToggle("tdm", "团队死斗", true)
        .appendToggle("dom", "据点争夺")
        .appendToggle("snd", "爆破")
        .appendToggle("ffa", "个人死斗");
    custom(player, form, [](Player& op, Results const& values) {
        std::vector<std::string> modes;
        for (auto const* mode : {"tdm", "dom", "snd", "ffa"}) if (toggle(values, mode)) modes.emplace_back(mode);
        std::string error;
        bool const ok = setup().startTemplate(op, text(values, "id", 64), text(values, "displayName", 128), std::move(modes), error);
        if (saved(op, ok, ok ? "已进入选点模式：可用热栏工具选点，或在 /bo admin form 打开选点操控" : error)) setupMenu(op);
    });
}

std::string cornerText(json const& corner) {
    if (corner.is_null()) return "未设置";
    return fmt::format("({}, {}, {}) / 维度 {}", corner.at("x").get<int>(), corner.at("y").get<int>(),
        corner.at("z").get<int>(), corner.at("dim").get<int>());
}

void setupMenu(Player& player) {
    auto const state = setup().activeSessionSnapshot(player.getUuid().asString());
    if (!state.value("active", false)) {
        menu(player, "选点操控", "当前没有编辑会话", {{"返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); }}});
        return;
    }
    auto content = fmt::format("{}\n角点 A：{}\n角点 B：{}\n{}×{}×{}\n集结：{}｜红队：{}｜蓝队：{}｜中立：{}｜目标：{}",
        state.at("displayName").get<std::string>(), cornerText(state.at("cornerA")), cornerText(state.at("cornerB")),
        state.at("sizeX").get<int>(), state.at("sizeY").get<int>(), state.at("sizeZ").get<int>(),
        state.at("hasGather").get<bool>() ? "已设置" : "未设置", state.at("redCount").get<int>(), state.at("blueCount").get<int>(),
        state.at("ffaCount").get<int>(), state.at("objectiveCount").get<int>());
    std::vector<Button> buttons;
    auto action = [&](std::string label, std::string key) {
        buttons.emplace_back(std::move(label), [key = std::move(key)](Player& p) {
            if (command(p, {{"op", "setup_action"}, {"action", key}}) && key != "save" && key != "cancel") setupMenu(p);
        });
    };
    action("锁定角点 A（准星）", "corner_a");
    action("锁定角点 B（准星）", "corner_b");
    action("将脚下设为集结 / 大厅出生点", "gather");
    if (!state.value("lobby", false)) {
        bool const include = state.value("includeContainerItems", true);
        content += include ? "\n保存时保留容器物品：是" : "\n保存时保留容器物品：否";
        if (!state.value("loading", false)) {
            buttons.emplace_back(include ? "不保存容器物品" : "保留容器物品", [include](Player& p) {
                if (command(p, {{"op", "setup_action"}, {"action", "containerItems"}, {"value", !include}})) setupMenu(p);
            });
        }
        action("新增红队出生点", "red");
        action("新增蓝队出生点", "blue");
        auto const modes = state.value("modes", std::vector<std::string>{});
        if (std::ranges::find(modes, "dom") != modes.end()) {
            action("设置据点 A", "capture_a");
            action("设置据点 B", "capture_b");
            action("设置据点 C", "capture_c");
        }
        if (std::ranges::find(modes, "snd") != modes.end()) {
            action("设置包点 A", "bomb_a");
            action("设置包点 B", "bomb_b");
        }
        if (std::ranges::find(modes, "ffa") != modes.end()) action("新增中立出生点", "neutral");
    }
    action("撤销", "undo");
    action("保存选点", "save");
    buttons.emplace_back("取消选点", [](Player& p) {
        confirm(p, "放弃当前未保存的选点？", [](Player& op) { (void)command(op, {{"op", "setup_action"}, {"action", "cancel"}}); });
    });
    buttons.emplace_back("返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); });
    menu(player, "选点操控", content, std::move(buttons));
}

void lobbyMenu(Player& player) {
    auto const& cfg = ConfigManager::getInstance().get();
    auto const& spawn = cfg.globalLobby.spawn;
    menu(player, "大厅管理", cfg.globalLobby.configured
        ? fmt::format("出生点 ({:.1f}, {:.1f}, {:.1f}) / 维度 {}\n保护：{}", spawn.x, spawn.y, spawn.z, spawn.dimension,
                      cfg.lobbyBounds.enabled ? "保护盒" : "半径 / 未启用保护") : "尚未配置大厅", {
        {"将当前位置设为大厅出生点", [](Player& p) { (void)command(p, {{"op", "set_lobby"}}); }},
        {"进入大厅边界选点", [](Player& p) { if (command(p, {{"op", "edit_lobby"}})) setupMenu(p); }},
        {"查看 / 操控当前选点", &setupMenu},
        {"返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); }},
    });
}

void templatePresentationForm(Player& player, std::string const& id) {
    if (setup().isInSetup(player.getUuid().asString())) { player.sendMessage("请先退出选点会话"); return; }
    auto const presentation = rooms().templates().getPresentation(id);
    if (!presentation) { player.sendMessage("地图模板不存在"); return; }
    auto const& current = presentation->cover;
    auto const allowHttp = ConfigManager::getInstance().get().allowHttpMapCovers;
    CustomForm form("地图封面与简介");
    form.appendInput("description", "地图简介（最多 120 字；清空可移除简介）", {}, presentation->description)
        .appendDropdown("action", "封面操作", {"保留封面（仅改简介）", "替换 / 刷新外链", "导入服务器本地图", "移除封面"})
        .appendInput("url", allowHttp ? "公开图片直链（HTTPS / HTTP，不得含口令、密钥或私有链接）"
                                      : "公开 HTTPS 图片直链（不得含口令、密钥或私有链接）", {}, current.url)
        .appendInput("filename", "服务器 data/map_covers/ 中的文件名（仅 PNG/JPEG；不填路径）", "arena.png");
    custom(player, form, [id, revision = presentation->revision](Player& op, Results const& values) {
        auto const action = std::get<uint64>(values.at("action"));
        auto description = text(values, "description", 4 * kMaxMapDescriptionCharacters);
        if (!validMapDescription(description) || action > 3) throw std::runtime_error("简介或封面操作无效");
        constexpr std::string_view codes[]{"keep", "remote", "local", "remove"};
        json request{{"op", "set_template_presentation"}, {"id", id}, {"expectedRevision", revision},
                     {"description", description}, {"coverAction", codes[action]}};
        std::string summary = "地图：" + id + "\n简介：" + (description.empty() ? "（移除）" : description);
        if (action == 1) {
            auto url = text(values, "url", 2048);
            summary += "\n外链：" + url + "\n此 URL 将下发玩家，图片由玩家客户端直连图床。原版表单仅复核文字；可用原生终端做图片预览。";
            request["url"] = std::move(url);
        } else if (action == 2) {
            auto filename = text(values, "filename", 128);
            summary += "\n导入服务器 data/map_covers/：" + filename;
            request["filename"] = std::move(filename);
        } else if (action == 3) summary += "\n移除现有封面";
        else summary += "\n保留现有封面";
        confirm(op, summary, [request = std::move(request)](Player& confirmed) { (void)command(confirmed, request); });
    });
}

void templateDetails(Player& player, std::string const& id) {
    auto const item = rooms().templates().getTemplate(id);
    if (!item) { player.sendMessage("地图模板不存在"); return; }
    auto rule = [id](std::string key, bool value) -> std::function<void(Player&)> {
        return [id, key = std::move(key), value](Player& p) {
            if (command(p, {{"op", "template_rule"}, {"id", id}, {"key", key}, {"value", value}})) templateDetails(p, id);
        };
    };
    auto const& cover = item->presentation.cover;
    auto const source = cover.source == MapCoverSource::Remote ? "公开外链" : cover.source == MapCoverSource::Local ? "服务器本地" : "无";
    menu(player, "模板：" + item->displayName, fmt::format("{} · {}×{}×{} · 上限 {} 人\n容器物品：{}{}\n简介：{}\n封面：{}（修订 {}）", id, item->sizeX,
        item->sizeY, item->sizeZ, RoomManager::effectiveRules(*item).maxPlayers, item->includeContainerItems ? "保留" : "不保存",
        rooms().templateInUse(id) ? "\n模板被槽位占用，结构不可替换" : "",
        item->presentation.description.empty() ? "无" : item->presentation.description, source, cover.revision), {
        {"房间规则", [id, rules=item->roomRules](Player& p) {
            CustomForm form("房间规则 · 0 继承全局，仅新房间生效");
            form.appendInput("minPlayers", "最低开局人数（2–64）", {}, std::to_string(rules.minPlayers))
                .appendInput("maxPlayers", "参战上限（2–64，团队须为偶数）", {}, std::to_string(rules.maxPlayers))
                .appendInput("targetScore", "目标分（1–10000）", {}, std::to_string(rules.targetScore))
                .appendInput("matchDurationSec", "时长（30–3600 秒）", {}, std::to_string(rules.matchDurationSec));
            custom(p, form, [id, rules](Player& op, Results const& values) {
                TemplateRoomRules draft{number(values,"minPlayers",0,64), number(values,"maxPlayers",0,64),
                    number(values,"targetScore",0,10000), number(values,"matchDurationSec",0,3600)};
                if (command(op, {{"op","template_room_rules"},{"id",id},{"expected",rules},{"rules",draft}}))
                    templateDetails(op,id);
            });
        }},
        {"编辑封面与简介", [id](Player& p) { templatePresentationForm(p, id); }},
        {"打开原生终端预览图片", [](Player& p) { (void)AdminFormMenu::openNativePanel(p); }},
        {item->allowExplosionDestroy ? "禁用爆炸破坏上限" : "允许爆炸破坏上限", rule("allowExplosionDestroy", !item->allowExplosionDestroy)},
        {item->allowGlassBreak ? "禁用碎玻璃上限" : "允许碎玻璃上限", rule("allowGlassBreak", !item->allowGlassBreak)},
        {"编辑此模板（铺放到编辑区）", [id](Player& p) {
            (void)command(p, {{"op", "template_edit"}, {"id", id}});
        }},
        {item->maintenance ? "退出维护模式" : "进入维护模式", [id, maintenance = !item->maintenance](Player& p) {
            if (command(p, {{"op", "template_maintenance"}, {"id", id}, {"maintenance", maintenance}})) templateDetails(p, id);
        }},
        {"删除模板", [id](Player& p) { confirm(p, "删除地图模板 " + id + "？", [id](Player& op) {
            if (command(op, {{"op", "template_delete"}, {"id", id}})) templateMenu(op);
        }); }},
        {"返回模板管理", &templateMenu},
    });
}

void templateMenu(Player& player) {
    std::vector<Button> buttons{{"创建地图模板", &createTemplate}, {"查看 / 操控当前选点", &setupMenu}};
    for (auto const& item : rooms().templates().listTemplates()) {
        buttons.emplace_back(item.displayName + " / " + item.id, [id = item.id](Player& p) { templateDetails(p, id); });
    }
    buttons.emplace_back("返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); });
    menu(player, "模板与选点管理", "选择模板，或创建并开始录制 SGPK 地图。", std::move(buttons));
}

void heldArmoryForm(Player& player) {
    CustomForm form("手持物品入库");
    form.appendDropdown("category", "分类（auto：手枪→副武器，RPG→重武器，投掷物自动识别，其他枪→主武器，配件自动分槽）", categories)
        .appendInput("id", "军械库 ID")
        .appendInput("name", "显示名称（留空自动识别）")
        .appendToggle("bare", "作为裸枪（移除原有配件）")
        .appendToggle("allowModify", "允许改装", true)
        .appendDropdown("slot", "配件槽位", tiers)
        .appendInput("ammoId", "默认弹药 ID（留空自动识别）")
        .appendInput("requiredKills", "旧版解锁击杀点（不影响商城上架）", {}, "0");
    custom(player, form, [](Player& op, Results const& values) {
        if (!availableForCapture(op)) return;
        auto const id = text(values, "id", 128);
        auto const name = text(values, "name", 128);
        auto const category = text(values, "category");
        auto cat = parseArmoryCategory(category);
        auto const slotName = text(values, "slot");
        auto slot = parseAttachmentSlot(slotName);
        auto const kills = number(values, "requiredKills", 0, 1'000'000);
        auto const ammo = text(values, "ammoId");
        bool const bare = toggle(values, "bare");
        auto const& held = op.getSelectedItem();
        if (id.empty() || armory().findItem(id) || (category != "auto" && !cat) || held.isNull() || isFunctionalItem(held)) {
            (void)saved(op, false, "请手持有效物品，并填写未占用的军械库 ID 和有效分类");
            return;
        }
        std::string error;
        if (category == "auto") {
            std::optional<AttachmentSlot> detectedSlot;
            if (!armory().resolveAutoCategory(held, cat, detectedSlot, error)) {
                (void)saved(op, false, std::move(error));
                return;
            }
            if (slotName != tiers.front() && (!slot || slot != detectedSlot)) {
                (void)saved(op, false, "选定的配件槽位与自动识别结果不一致");
                return;
            }
            slot = detectedSlot;
        }
        bool const weapon = *cat == ArmoryCategory::Primary || *cat == ArmoryCategory::Secondary;
        if ((!weapon && (kills != 0 || bare || !ammo.empty())) || (slotName != tiers.front() && (!slot || *cat != ArmoryCategory::Attachment))) {
            (void)saved(op, false, "解锁价、裸枪和弹药仅适用于武器，配件槽位仅适用于配件");
            return;
        }
        if (!armory().addItemFromStack(held, *cat, id, name, bare, weapon && toggle(values, "allowModify"), slot, ammo, error)) {
            (void)saved(op, false, std::move(error));
            return;
        }
        if (kills != 0 && !armory().setWeaponUnlockPrice(id, kills, error)) {
            (void)saved(op, false, "已入库，但设置解锁价失败：" + error, true);
            return;
        }
        (void)saved(op, true, "已入库（不会自动上架）：" + id, true);
    });
}

void importChestForm(Player& player) {
    CustomForm form("准星箱子批量导入");
    form.appendDropdown("category", "分类（auto：手枪→副武器，RPG→重武器，投掷物自动识别，其他枪→主武器，配件自动分槽）", categories).appendDropdown("slot", "默认配件槽位", tiers);
    custom(player, form, [](Player& op, Results const& values) {
        if (!availableForCapture(op)) return;
        auto const category = text(values, "category");
        auto const cat = parseArmoryCategory(category);
        bool const automatic = category == "auto";
        auto const slotName = text(values, "slot");
        auto const slot = parseAttachmentSlot(slotName);
        if ((!automatic && !cat) || (slotName != tiers.front() && (!slot || (!automatic && cat != ArmoryCategory::Attachment)))) {
            (void)saved(op, false, "请选择有效分类；仅配件支持指定槽位");
            return;
        }
        std::vector<std::string> ids;
        std::string error;
        auto const count = armory().importChestToArmory(op.getLevel(), chest(op), cat, slot, ids, error);
        bool const ok = error.empty() && count > 0;
        if (error.empty()) error = ok ? "已导入 " + std::to_string(count) + " 件物品" : "箱子内没有可导入的物品";
        (void)saved(op, ok, std::move(error), count > 0);
    });
}

json productAction(std::string_view op, products::Target const& target, std::string_view revision) {
    return {{"op", op}, {"targetType", target.type}, {"id", target.id}, {"skuId", target.skuId}, {"revision", revision}};
}

void priceFields(CustomForm& form, economy::ShopItem const& item) {
    form.appendDropdown("currency", "币种", currencies, option(currencies, economy::toString(item.currency)))
        .appendInput("price", "售价", {}, std::to_string(item.price));
}

void detailFields(CustomForm& form, economy::ShopItem const& item) {
    form.appendInput("displayName", "商品名称", {}, item.displayName)
        .appendInput("description", "描述（可留空）", {}, item.description)
        .appendInput("prerequisiteItemId", "前置物品 ID（可留空）", {}, item.prerequisiteItemId)
        .appendInput("originalPrice", "比较价格（0 = 不展示）", {}, std::to_string(item.originalPrice))
        .appendInput("limitPerPlayer", "每位玩家限购（0 = 不限）", {}, std::to_string(item.limitPerPlayer));
}

void readPrice(Results const& values, json& payload) {
    payload["currency"] = text(values, "currency");
    payload["price"] = number<std::int64_t>(values, "price", 0, 9'999'999);
}

void readDetails(Results const& values, json& payload) {
    payload["displayName"] = text(values, "displayName", 256);
    payload["description"] = text(values, "description", 2048);
    payload["prerequisiteItemId"] = text(values, "prerequisiteItemId");
    payload["originalPrice"] = number<std::int64_t>(values, "originalPrice", 0, INT64_MAX);
    payload["limitPerPlayer"] = number<std::int64_t>(values, "limitPerPlayer", 0, INT64_MAX);
}

bool editProductForm(Player& player, products::CatalogView const& stock, products::Row const& row, bool advanced) {
    if (!availableForCapture(player) || stock.groups.at(row.key).archived) return false;
    auto const* sku = stock.sku(row);
    if (!sku && !row.backingEnabled) return false;
    economy::ShopItem initial;
    if (sku) {
        initial = *sku;
    }
    initial.displayName = row.name;
    CustomForm form(advanced ? "编辑商品详情" : sku ? "编辑商品" : "保存为下架商品");
    priceFields(form, initial);
    if (advanced) detailFields(form, initial);
    custom(player, form, [action = productAction("product_save", row.target, stock.fingerprint), advanced](Player& op, Results const& values) {
        auto payload = action;
        readPrice(values, payload);
        if (advanced) readDetails(values, payload);
        (void)command(op, payload);
    });
    return true;
}

void supplyForm(Player& player) {
    if (!availableForCapture(player)) return;
    CustomForm form("新增补给商品（保存为下架）");
    form.appendInput("skuId", "商品编号（不可重用）")
        .appendInput("itemId", "补给物品 ID（不可重用）")
        .appendDropdown("consumableKind", "已支持的补给效果", supplyKinds)
        .appendInput("grantQuantity", "每次购买发放数量", {}, "1")
        .appendInput("durationMatches", "持续对局数", {}, "1");
    economy::ShopItem initial;
    priceFields(form, initial);
    detailFields(form, initial);
    custom(player, form, [revision = products::view().fingerprint](Player& op, Results const& values) {
        auto payload = productAction("product_create_supply", {"supply", text(values, "itemId", 128), text(values, "skuId", 128)}, revision);
        payload["consumableKind"] = text(values, "consumableKind");
        payload["grantQuantity"] = number<std::int64_t>(values, "grantQuantity", 1, 999);
        payload["durationMatches"] = number<int>(values, "durationMatches", 1, 999);
        readPrice(values, payload);
        readDetails(values, payload);
        (void)command(op, payload);
    });
}

void productDetails(Player& player, products::Target const& target, std::string const& revision) {
    auto const stock = products::view();
    auto const* row = stock.find(target);
    if (stock.fingerprint != revision || !row) {
        player.sendMessage("商品状态已变，请刷新管理表单");
        armoryMenu(player);
        return;
    }
    auto const* sku = stock.sku(*row);
    auto const& group = stock.groups.at(row->key);
    std::vector<Button> actions;
    auto confirmAction = [&](std::string label, std::string_view op, std::string question) {
        actions.emplace_back(std::move(label), [action = productAction(op, target, revision), question = std::move(question)](Player& p) {
            confirm(p, question, [action](Player& op) { (void)command(op, action); armoryMenu(op); });
        });
    };
    if (!group.archived && (sku || row->backingEnabled)) {
        auto edit = [target, revision](Player& op, bool advanced) {
            auto const active = products::view();
            auto const* selected = active.find(target);
            if (active.fingerprint != revision || !selected || !editProductForm(op, active, *selected, advanced)) {
                op.sendMessage("商品状态已变化或不可编辑，请刷新");
            }
        };
        actions.emplace_back(sku ? "编辑商品" : "保存为下架商品", [edit](Player& p) { edit(p, false); });
        actions.emplace_back("编辑商品详情", [edit](Player& p) { edit(p, true); });
        if (row->target.type == "armory" && row->backingEnabled && (row->category == "primary" || row->category == "secondary")) {
            auto const category = row->category == "primary" ? "secondary" : "primary";
            actions.emplace_back(row->category == "primary" ? "切换为副武器" : "切换为主武器", [target, revision, category](Player& p) {
                auto action = productAction("armory_set_category", target, revision);
                action["category"] = category;
                if (command(p, action)) armoryMenu(p);
            });
        }
    }
    if (sku && sku->enabled) confirmAction("下架商品", "product_delist", "下架停止新购买，但保留已购权益。确认？");
    if (stock.canList(*row)) confirmAction("上架商品", "product_list", "确认以当前币种和售价上架？");
    if (group.canArchive()) confirmAction("移除并归档", "product_archive", "确认归档全部关联商品？已有权益与引用不会移除。");
    if (group.archived) confirmAction("恢复为下架商品", "product_restore", "确认恢复？恢复后仍不可购买。");
    actions.emplace_back("返回军械库", &armoryMenu);
    menu(player, row->name, fmt::format("物品 ID: {} / 商品编号: {} / {}", sku ? sku->itemId : target.id,
         target.skuId.empty() ? "未建" : target.skuId, stock.status(*row)), std::move(actions));
}

void armoryMenu(Player& player) {
    if (!availableForCapture(player)) return;
    std::vector<Button> buttons{{"手持物品入库", &heldArmoryForm}, {"准星箱子批量导入", &importChestForm}, {"新增补给商品", &supplyForm}};
    auto const stock = products::view();
    for (auto const& row : stock.rows) {
        auto const status = stock.status(row);
        auto const label = status == "listed" ? "已上架" : status == "delisted" ? "已下架" : status == "archived" ? "已归档" : "未建商品";
        buttons.emplace_back(fmt::format("{} / {} [{}]", row.name, row.target.skuId.empty() ? row.target.id : row.target.skuId, label),
            [target = row.target, revision = stock.fingerprint](Player& p) { productDetails(p, target, revision); });
    }
    buttons.emplace_back("返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); });
    menu(player, "军械库与商品管理", "入库不等于上架；价格、上下架、归档与恢复统一在这里管理。", std::move(buttons));
}

void createKitForm(Player& player) {
    CustomForm form("创建预设套装");
    form.appendDropdown("source", "采集来源", {"hand", "inv", "chest"}, 1)
        .appendInput("id", "套装 ID")
        .appendInput("name", "显示名称")
        .appendToggle("isDefault", "设为默认套装");
    custom(player, form, [](Player& op, Results const& values) {
        if (!availableForCapture(op)) return;
        auto const source = text(values, "source");
        auto const id = text(values, "id", 128);
        auto const name = text(values, "name", 128);
        bool const isDefault = toggle(values, "isDefault");
        if (id.empty() || name.empty() || armory().findKit(id)) {
            (void)saved(op, false, "请填写未占用的套装 ID 和非空显示名称");
            return;
        }
        std::string error;
        bool ok = false;
        if (source == "hand") ok = armory().createOrUpdateKitFromHand(op, id, name, isDefault, error);
        else if (source == "inv") ok = armory().createOrUpdateKitFromInventory(op, id, name, isDefault, error);
        else if (source == "chest") ok = armory().createOrUpdateKitFromChest(op.getLevel(), chest(op), id, name, isDefault, error);
        else error = "无效的套装采集来源";
        (void)saved(op, ok, ok ? "已创建套装：" + id : error, ok);
    });
}

void kitMenu(Player& player) {
    std::vector<Button> buttons{{"录入预设套装", &createKitForm}};
    auto const stock = products::view();
    for (auto const& row : stock.rows) if (row.target.type == "preset") {
        buttons.emplace_back(row.name + " / " + row.target.id, [target = row.target, revision = stock.fingerprint](Player& op) {
            productDetails(op, target, revision);
        });
    }
    buttons.emplace_back("返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); });
    menu(player, "预设套装管理", "可从手持、背包和箱子录入套装；商品操作沿用统一军械库。", std::move(buttons));
}

void configForm(Player& player) {
    auto const& cfg = ConfigManager::getInstance().get();
    auto const& d = cfg.defaults;
    auto const& t = cfg.tacz;
    auto const oldLanguage = cfg.language;
    auto const oldDefaults = d;
    auto const oldTacz = t;
    CustomForm form("编辑插件配置");
    form.appendDropdown("language", "默认语言", {"zh_CN", "en_US"}, cfg.language == "en_US" ? 1 : 0)
        .appendInput("maxPlayers", "默认最大人数（≤64 的偶数）", {}, std::to_string(d.maxPlayers))
        .appendInput("minPlayers", "默认最小人数", {}, std::to_string(d.minPlayers))
        .appendInput("countdownSec", "开局倒计时（秒）", {}, std::to_string(d.countdownSec))
        .appendInput("targetScore", "目标分", {}, std::to_string(d.targetScore))
        .appendInput("matchDurationSec", "对局时长（秒）", {}, std::to_string(d.matchDurationSec))
        .appendInput("respawnDelaySec", "复活延迟（秒）", {}, std::to_string(d.respawnDelaySec))
        .appendToggle("spawnProtection", "默认出生保护（新房间）", d.spawnProtectionSec > 0)
        .appendInput("spawnProtectionSec", "保护时长（0.5–30 秒，关闭时忽略）", {}, fmt::format("{}", d.spawnProtectionSec > 0 ? d.spawnProtectionSec : 2.5f))
        .appendToggle("friendlyFire", "友伤", d.friendlyFire)
        .appendToggle("allowJoinInProgress", "允许中途加入", d.allowJoinInProgress)
        .appendToggle("enforceTeamBalance", "强制队伍平衡", d.enforceTeamBalance)
        .appendToggle("blockExplosiveTerrainDamage", "默认阻止爆炸地形破坏", t.blockExplosiveTerrainDamage)
        .appendToggle("blockBulletGlassBreak", "默认阻止弹道碎玻璃", t.blockBulletGlassBreak)
        .appendInput("primaryReserveMagazines", "主武器备弹倍率（1–32）", {}, std::to_string(t.primaryReserveMagazines))
        .appendInput("secondaryReserveMagazines", "副武器备弹倍率（1–32）", {}, std::to_string(t.secondaryReserveMagazines));
    custom(player, form, [oldLanguage, oldDefaults, oldTacz](Player& op, Results const& values) {
        auto& manager = ConfigManager::getInstance();
        auto const previous = manager.get();
        if (previous.language != oldLanguage || previous.defaults != oldDefaults || previous.tacz != oldTacz) {
            (void)saved(op, false, "配置已被修改，请重新打开表单");
            return;
        }
        auto candidate = previous;
        candidate.language = text(values, "language");
        if (candidate.language != "zh_CN" && candidate.language != "en_US") throw std::runtime_error("未知默认语言");
        auto& defaults = candidate.defaults;
        defaults.maxPlayers = number(values, "maxPlayers", 2, 64);
        defaults.minPlayers = number(values, "minPlayers", 2, 64);
        defaults.countdownSec = number(values, "countdownSec", 3, 300);
        defaults.targetScore = number(values, "targetScore", 1, 1'000'000);
        defaults.matchDurationSec = number(values, "matchDurationSec", 1, 86'400);
        defaults.respawnDelaySec = number(values, "respawnDelaySec", 0, 300);
        defaults.spawnProtectionSec = toggle(values, "spawnProtection")
            ? number(values, "spawnProtectionSec", 0.5f, std::max(30.0f, oldDefaults.spawnProtectionSec)) : 0.0f;
        if (defaults.spawnProtectionSec > 30 && defaults.spawnProtectionSec != oldDefaults.spawnProtectionSec)
            throw std::runtime_error("保护时长不能超过 30 秒");
        defaults.friendlyFire = toggle(values, "friendlyFire");
        defaults.allowJoinInProgress = toggle(values, "allowJoinInProgress");
        defaults.enforceTeamBalance = toggle(values, "enforceTeamBalance");
        candidate.tacz.blockExplosiveTerrainDamage = toggle(values, "blockExplosiveTerrainDamage");
        candidate.tacz.blockBulletGlassBreak = toggle(values, "blockBulletGlassBreak");
        candidate.tacz.primaryReserveMagazines = number(values, "primaryReserveMagazines", 1, 32);
        candidate.tacz.secondaryReserveMagazines = number(values, "secondaryReserveMagazines", 1, 32);
        std::string error;
        if (!validateRoomParams(GameModeType::TeamDeathmatch, defaults.maxPlayers, defaults.minPlayers,
            defaults.countdownSec, defaults.waitTimeoutSec, error)) {
            (void)saved(op, false, std::move(error));
            return;
        }
        manager.mutableConfig() = std::move(candidate);
        if (!manager.save(&error)) {
            manager.mutableConfig() = previous;
            (void)saved(op, false, std::move(error));
            return;
        }
        i18n::setDefaultLocale(manager.get().language);
        (void)saved(op, true, "已保存插件配置；房间默认规则用于之后创建的房间", false, true);
    });
}

void grantForm(Player& player) {
    CustomForm form("发放测试货币");
    form.appendInput("target", "在线玩家准确名称或 UUID（留空发给自己）")
        .appendInput("killPoints", "击杀点", {}, "0")
        .appendInput("arenaCoins", "竞技币", {}, "0");
    custom(player, form, [](Player& op, Results const& values) {
        auto const target = text(values, "target");
        auto const points = number<std::int64_t>(values, "killPoints", 0, 1'000'000'000);
        auto const coins = number<std::int64_t>(values, "arenaCoins", 0, 1'000'000'000);
        auto uuid = target.empty() ? op.getUuid().asString() : std::string{};
        if (!target.empty()) op.getLevel().forEachPlayer(std::function<bool(Player&)>{[&](Player& candidate) {
            if (!candidate.isSimulatedPlayer() && (candidate.getRealName() == target || candidate.getUuid().asString() == target)) {
                uuid = candidate.getUuid().asString();
            }
            return uuid.empty();
        }});
        if (uuid.empty()) {
            (void)saved(op, false, "找不到在线目标玩家");
            return;
        }
        (void)command(op, {{"op", "grant_test_currency"}, {"targetUuid", uuid}, {"killPoints", points}, {"arenaCoins", coins}});
    });
}

void roomDetails(Player& player, std::string const& id) {
    auto const* room = rooms().findRoom(id);
    if (!room) { player.sendMessage("该房间已关闭"); return; }
    auto action = [id](std::string key, std::string question) -> std::function<void(Player&)> {
        return [id, key = std::move(key), question = std::move(question)](Player& p) {
            confirm(p, question, [id, key](Player& op) {
                if (command(op, {{"op", "room_force"}, {"roomId", id}, {"action", key}})) roomMenu(op);
            });
        };
    };
    auto const counts = room->population();
    menu(player, "房间：" + room->config().displayName, fmt::format("{} · {} / {}\n玩家 {}/{} · {} {} · 观战 {}",
        room->hostConfig().roomCode, toModeCode(room->config().mode), toString(room->state()), counts.humans,
        room->config().maxPlayers, counts.plannedBots ? "预计 Bot" : "Bot", counts.bots, counts.spectators), {
        {"强制开始", action("start", "强制开始该房间？")},
        {"强制结束", action("stop", "提前结束该房间的对局？")},
        {"返回房间列表", &roomMenu},
    });
}

void roomMenu(Player& player) {
    std::vector<Button> buttons;
    for (auto const& slot : rooms().slots().snapshot()) {
        auto const* room = slot.roomId.empty() ? nullptr : rooms().findRoom(slot.roomId);
        if (!room) continue;
        auto const& host = room->hostConfig();
        buttons.emplace_back(host.roomCode + " / " + room->config().displayName + (host.isPrivate ? "（私密）" : ""),
            [id = slot.roomId](Player& p) { roomDetails(p, id); });
    }
    auto const content = buttons.empty() ? "当前没有活跃房间。" : "这里包括公开和私密房间。";
    buttons.emplace_back("返回总控", [](Player& p) { (void)AdminFormMenu::openAdminFormHub(p); });
    menu(player, "活跃房间干预", content, std::move(buttons));
}

void hub(Player& player) {
    menu(player, "基岩行动 管理总控", "仅当前 OP 可查看和提交操作。", {
        {"大厅管理", &lobbyMenu},
        {"模板与选点管理", &templateMenu},
        {"军械库与商品管理", &armoryMenu},
        {"预设套装管理", &kitMenu},
        {"插件配置编辑", &configForm},
        {"活跃房间干预", &roomMenu},
        {"测试货币发放", &grantForm},
        {"热重载配置", [](Player& p) { confirm(p, "重新加载配置、军械库、套装与商城？", [](Player& op) {
            (void)command(op, {{"op", "reload_all"}});
        }); }},
    });
}

} // namespace

void AdminFormMenu::bind(Callbacks value) {
    clear();
    callbacks = std::move(value);
}

void AdminFormMenu::clear() {
    callbacks = {};
    tickets.clear();
}

void AdminFormMenu::onPlayerDisconnect(Player const& player) {
    tickets.erase(player.getUuid().asString());
}

bool AdminFormMenu::canOpen(Player const& player) {
    return isOpPlayer(player) && callbacks.canOpen && callbacks.canOpen(player);
}

bool AdminFormMenu::openNativePanel(Player& player) {
    if (!canOpen(player) || !callbacks.openNative) return false;
    tickets.erase(player.getUuid().asString());
    callbacks.openNative(player);
    return true;
}

bool AdminFormMenu::openAdminFormHub(Player& player) {
    return openForm(player, "hub", json::object());
}

bool AdminFormMenu::openForm(Player& player, std::string_view name, json const& prefill) {
    if (!canOpen(player)) return false;
    auto closeNative = [&] { (void)net::ServerNetGateway::getInstance().sendOpenScreen(player, net::ScreenKind::CloseAll); };
    if (name == "edit_shop" || name == "edit_product_details") {
        if (!availableForCapture(player)) return false;
        auto const stock = products::view();
        auto const sku = prefill.value("skuId", std::string{});
        auto const type = prefill.value("targetType", std::string{});
        auto const id = prefill.value("id", std::string{});
        auto const* row = type.empty() && id.empty() ? stock.findSku(sku) : stock.find({type, id, sku});
        if (!row || stock.groups.at(row->key).archived || (!stock.sku(*row) && !row->backingEnabled)) return false;
        closeNative();
        return editProductForm(player, stock, *row, name == "edit_product_details");
    }
    if (name == "create_supply") {
        if (!availableForCapture(player)) return false;
        closeNative();
        supplyForm(player);
        return true;
    }
    struct FormRoute { std::string_view name; void (*open)(Player&); };
    static constexpr FormRoute forms[]{{"hub", &hub}, {"create_template", &createTemplate}, {"add_armory", &heldArmoryForm},
        {"import_chest", &importChestForm}, {"create_kit", &createKitForm}, {"edit_config", &configForm}, {"grant_currency", &grantForm}};
    auto const route = std::ranges::find(forms, name, &FormRoute::name);
    if (route == std::end(forms)) return false;
    closeNative();
    route->open(player);
    return true;
}

} // namespace gamemod_tacz
