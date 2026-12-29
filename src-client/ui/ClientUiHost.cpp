#include "ui/ClientUiHost.h"
#include "hud/ThrowableHudModel.h"

#include "AppearanceSettings.h"
#include "BotSettings.h"
#include "covers/CoverCache.h"
#include "integration/ClientTaczGateway.h"
#include "ui/BotAdminProtocol.h"
#include "ui/CoverPreferences.h"
#include "ui/CoverView.h"
#include "ui/Dropdown.h"
#include "ui/JsonView.h"
#include "ui/LoadoutPreview.h"
#include "ui/TextEdit.h"
#include "ui/TransientFeedback.h"
#include "ui/UiRenderer.h"
#include "ui/LocalFace.h"
#include "ui/MenuAudio.h"
#include "ui/CombatAudio.h"
#include "ui/Shortcuts.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/event/input/MouseInputEvent.h"
#include "ll/api/event/render/UIRenderEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/gui/screens/AbstractScreenSetupCleanupStrategy.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/screens/interfaces/ISceneStack.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/gui/screens/UIScene.h"
#include "mc/client/input/KeyboardManager.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/world/attribute/SharedAttributes.h"
#include "mc/world/attribute/AttributeInstance.h"
#include "mc/world/attribute/AttributeInstanceConstRef.h"
#include "mc/world/item/ItemStack.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <fstream>
#include <limits>
#include <functional>
#include <random>
#include <set>
#include <span>
#include <utility>

namespace gamemod_tacz::client {
namespace {
using namespace ui;
using namespace ui::data;
using namespace std::chrono_literals;
using Room = net::RoomActionType;
using Gun = net::GunsmithActionType;
using Eco = net::EconomyActionType;
using Screen = net::ScreenKind;
using Attachments = std::vector<std::pair<std::string, std::string>>;
bool roundDeployment(ClientSnapshot const&);
enum class Input {
    None, RoomCode, JoinPassword, CreatePassword, HostPassword, Search, CreateSearch, AdminSearch, AdminPrice,
    LoadoutName, CoverUrl, CoverDescription, TeamRed, TeamBlue, GuardColor
};
constexpr bool secretInput(Input in) {
    return in == Input::JoinPassword || in == Input::CreatePassword || in == Input::HostPassword;
}
constexpr TextEditPolicy inputPolicy(Input in) {
    switch (in) {
    case Input::RoomCode: return {6, 6, EditAlphabet::Digits};
    case Input::AdminPrice: return {19, 19, EditAlphabet::Digits};
    case Input::CoverUrl: return {bedrockops::covers::kMaxUrlBytes, bedrockops::covers::kMaxUrlBytes};
    case Input::CoverDescription: return {480, 120};
    case Input::TeamRed:
    case Input::GuardColor:
    case Input::TeamBlue: return {7, 7, EditAlphabet::HexColor};
    case Input::Search:
    case Input::AdminSearch:
    case Input::CreateSearch: return {120, 120};
    default: return {64, 64};
    }
}

#include "TextClipboard.inl"
enum class Dialog {
    None, Create, BuildProgress, Join, Purchase, Kick, ForceStart, Preferences, AdminConfirm, AdminProduct,
    RoomDetails, JoinCode, CoverEditor, GunStats
};
enum class InspectState { None, SavingOnly, Saving, Starting, Active };
enum class AdminTab { Overview, Templates, Armory, Kits, Rooms };
constexpr std::array<std::string_view, 5> adminTabLabels{
    "概览与大厅", "地图模板", "军械库", "预设套装", "房间与配置"};
constexpr std::array<std::string_view, 4> modes{"tdm", "dom", "snd", "ffa"};
constexpr std::array<std::string_view, 4> modeLabels{"团队死斗", "据点争夺", "爆破模式", "个人死斗"};
constexpr std::array<std::string_view, 6> slots{"scope", "muzzle", "grip", "stock", "extended_mag", "laser"};
constexpr std::array<std::string_view, 6> slotLabels{"瞄具", "枪口", "握把", "枪托", "弹匣", "激光"};
constexpr std::array<std::string_view, 9> categories{"primary", "secondary", "heavy", "throwable", "melee",
                                                     "tactical", "attachment", "preset", "supply"};
constexpr std::array<std::string_view, 9> categoryLabels{"主武器", "副武器", "重武器", "投掷物", "近战",
                                                         "战术", "配件", "预设", "补给"};
std::atomic<ClientUiHost*> textHost{};
std::atomic<bool> blockMouseGrab{false};

LL_TYPE_INSTANCE_HOOK(ClientTextCharHook, ll::memory::HookPriority::Normal, UIScene, &UIScene::$handleTextChar, void,
                      std::string const& utf8, FocusImpact impact) {
    auto* host = textHost.load();
    if (!host || !host->handleText(this, utf8)) origin(utf8, impact);
}

LL_TYPE_INSTANCE_HOOK(ClientGrabMouseHook, ll::memory::HookPriority::Normal, ClientInstance,
                      &ClientInstance::$grabMouse, void) {
    if (blockMouseGrab.load(std::memory_order_acquire)) return;
    origin();
}

std::string_view modeLabel(std::string_view mode) {
    if (mode == "td") mode = "tdm";
    auto const i = std::ranges::find(modes, mode);
    return i == modes.end() ? std::string_view{"未知模式"} : modeLabels[static_cast<std::size_t>(i - modes.begin())];
}
std::string formatAmount(std::int64_t amount) {
    // Format only UI text. Converting the signed value as-is also handles INT64_MIN safely.
    auto digits = std::to_string(amount);
    auto const sign = digits.front() == '-' ? 1u : 0u;
    for (auto split = digits.size(); split > sign + 3;) {
        split -= 3;
        digits.insert(split, 1, ',');
    }
    return digits;
}
constexpr std::array<std::string_view, 9> iconsByCategory{
    "weapon_rifle.png", "weapon_pistol.png", "weapon_lmg.png", "weapon_tactical_grenade.png", "weapon_melee.png",
    "weapon_tactical_grenade.png", "slot_scope.png", "hud_preset_kit.png", "ui_supply_crate.png"};

std::string_view categoryIcon(std::string_view category, std::string_view fallback) {
    auto const found = std::ranges::find(categories, category);
    return found == categories.end() ? fallback : iconsByCategory[static_cast<std::size_t>(found - categories.begin())];
}

std::string productEntity(Json const& item, Json const& gunsmith, std::string_view itemId) {
    auto entity = str(item, "taczEntityId");
    if (!entity.empty()) return entity;
    if (itemId.starts_with("tacz:")) return std::string(itemId);
    if (itemId.empty()) return {};
    auto const lookup = [&](std::string_view kind, std::string_view key) -> std::string {
        for (auto const& entry : list(gunsmith, kind)) {
            auto const id = str(entry, key);
            if (!id.empty() && (id == itemId || str(entry, "armoryId") == itemId || str(entry, "itemId") == itemId ||
                                str(entry, "id") == itemId)) return id;
        }
        return {};
    };
    if (str(item, "category") != "attachment") entity = lookup("weapons", "gunId");
    return entity.empty() ? lookup("attachments", "attachmentId") : entity;
}

void drawTaczPreview(UiRenderer& r, Rect box, std::string_view id, bool part, std::string_view fallback) {
    auto const& gateway = ClientTaczGateway::getInstance();
    auto const texture = part ? gateway.resolveAttachmentTexturePath(id) : gateway.resolveGunTexturePath(id);
    if (!part && r.colorGunImage(box, texture)) return;
    if (!r.imageFile(box, texture)) r.icon(box, fallback, Cyan, "+", true);
}

std::string throwableEntity(Json const& item, Json const& gunsmith, std::string_view id) {
    constexpr std::string_view prefix{"bedrock_throw:"};
    if (id.starts_with(prefix)) return std::string(id);
    auto entity = productEntity(item, gunsmith, id);
    if (entity.starts_with(prefix)) return entity;
    for (auto const& entry : list(gunsmith, "throwables")) {
        if (str(entry, "id") != id && str(entry, "itemId") != id) continue;
        entity = str(entry, "taczEntityId");
        if (entity.empty()) entity = str(entry, "itemId");
        if (entity.starts_with(prefix)) return entity;
    }
    return {};
}

void drawThrowablePreview(UiRenderer& r, Rect box, std::string_view entity) {
    if (entity.starts_with("bedrock_throw:") && r.artwork(box, entity)) return;
    r.icon(box, "weapon_tactical_grenade.png", White, "+", true);
}

void drawThrowablePreview(UiRenderer& r, Rect box, Json const& item, Json const& gunsmith, std::string_view id) {
    auto const entity = throwableEntity(item, gunsmith, id);
    drawThrowablePreview(r, box, entity);
}

std::string_view currencyLabel(std::string_view currency) {
    return currency == "arena_coins" ? "竞技币" : "击杀点";
}
std::string_view currencyIcon(std::string_view currency) {
    return currency == "arena_coins" ? "currency_coin.png" : "currency_killpoint.png";
}
Color teamColor(std::string_view team) {
    return team == "red" ? Red : team == "blue" ? Blue : Amber;
}
std::string_view teamLabel(std::string_view team) {
    return team == "red" ? "红队" : team == "blue" ? "蓝队" : "观战";
}
std::string lower(std::string value) {
    for (auto& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return value;
}
bool matches(std::string_view query, std::string name, std::string id = {}) {
    return query.empty() || lower(std::move(name)).find(query) != std::string::npos ||
           lower(std::move(id)).find(query) != std::string::npos;
}
std::string_view slotName(std::string_view name) {
    return name.starts_with("slot_") ? name.substr(5) : name;
}
constexpr std::array<std::string_view, 7> weaponTypes{"rifle", "smg", "sniper", "mg", "shotgun", "pistol", "rpg"};
constexpr int attachmentCategory = 8, otherWeaponCategory = 9;

int weaponCategory(Json const& entry, std::string_view entityId) {
    auto const category = str(entry, "category");
    if (category == "heavy" || category == "rpg") return 7;
    if (category == "attachment") return attachmentCategory;
    if (category == "melee" || category == "tactical") return otherWeaponCategory;
    auto type = str(entry, "weaponType");
    if (type.empty() && !entityId.empty()) type = ClientTaczGateway::getInstance().classifyWeaponType(entityId);
    auto const it = std::ranges::find(weaponTypes, type);
    return it == weaponTypes.end() ? otherWeaponCategory : 1 + static_cast<int>(it - weaponTypes.begin());
}

bool activeRoomState(std::string_view state) {
    return state == "countdown" || state == "in_game" || state == "ending";
}
bool isInActiveMatch(ClientSnapshot const& s) {
    if (!str(s.waiting, "roomId").empty() && activeRoomState(str(s.waiting, "roomState"))) return true;
    switch (s.hud.phase) {
    case net::HudPhase::Countdown:
    case net::HudPhase::InGame:
    case net::HudPhase::RoundEnd:
    case net::HudPhase::MatchEnd:
    case net::HudPhase::Spectating:
        return true;
    default:
        return false;
    }
}
bool hasRoomMembership(ClientSnapshot const& s) {
    return !str(s.waiting, "roomId").empty() || !s.hud.roomCode.empty();
}
bool isRespawnLocked(ClientSnapshot const& s) {
    return !str(s.waiting, "roomId").empty() && boolean(s.waiting, "canRespawnControl");
}
bool isMatchRestrictedScreen(Screen page) {
    return page == Screen::PlayerHub || page == Screen::RoomLobby || page == Screen::ArmoryShop ||
           page == Screen::SupplyCenter || page == Screen::AdminPanel;
}
bool hostMatchInProgress(ClientSnapshot const& s) {
    return isInActiveMatch(s) || activeRoomState(str(s.host, "roomState"));
}
std::string nonce() {
    static std::random_device os;
    static auto const seed = (static_cast<std::uint64_t>(os()) << 32) | os();
    static std::atomic<std::uint64_t> sequence{0};
    return std::format("{:016x}{:016x}", seed, ++sequence);
}
std::string title(Screen screen) {
    switch (screen) {
    case Screen::PlayerHub:
        return "玩家中心";
    case Screen::RoomLobby:
        return "房间大厅";
    case Screen::WaitingHub:
        return "等待区";
    case Screen::HostConsole:
        return "房主控制台";
    case Screen::Gunsmith:
        return "枪匠台";
    case Screen::ArmoryShop:
        return "装备商城";
    case Screen::SupplyCenter:
        return "物资中心";
    case Screen::LeaveConfirm:
        return "撤离信标";
    case Screen::AdminPanel:
        return "管理员终端";
    default:
        return "战术终端";
    }
}
bool gameScene(ClientInstance const& ci) {
    for (auto const& name : ci.getCurrentSceneStack()->getScreenNames()) {
        if (name != "hud_screen" && name != "hud_crosshair_screen" && name != "in_game_play_screen" &&
            name != "toast_screen" && name != "debug_screen" && name != "cubemap_background_screen")
            return false;
    }
    auto const name = ci.getTopScreenName();
    return name == "hud_screen" || name == "hud_crosshair_screen" || name == "toast_screen" || name == "debug_screen";
}
Attachments attachments(Json const& document, std::string_view key) {
    Attachments out;
    auto const& values = field(document, key);
    if (values.is_array()) {
        for (auto const& pair : values) {
            if (pair.is_array() && pair.size() == 2 && pair[0].is_string() && pair[1].is_string()) {
                auto name = slotName(pair[0].get_ref<std::string const&>());
                if (std::ranges::find(slots, name) != slots.end())
                    out.emplace_back(name, pair[1].get_ref<std::string const&>());
            }
        }
    } else if (values.is_object()) {
        for (auto const& [keyName, value] : values.items()) {
            if (value.is_string() && std::ranges::find(slots, slotName(keyName)) != slots.end()) {
                out.emplace_back(slotName(keyName), value.get_ref<std::string const&>());
            }
        }
    }
    return out;
}
} // namespace

struct ClientUiHost::Impl {
    struct Hit {
        Rect rect;
        std::function<void()> click;
        bool keepInput = false;
        std::function<void(Point)> clickText{};
        Cue sound = Cue::Tap;
    };
    ClientNetSession& session;
    FpsHudRenderer& hud;
    IconPaths icons;
    enum class SettingsPage { General, Keys, Effects, Combat, Metrics };
    SettingsPage settingsPage = SettingsPage::General;
    Shortcuts shortcuts;
    Shortcuts::Action listening = Shortcuts::Count;
    std::string bindingHint;
    void selectSettings(SettingsPage page) {
        settingsPage = page;
        listening = Shortcuts::Count;
        bindingHint.clear();
    }
    void captureShortcut(int code) {
        if (code == VK_ESCAPE) {
            listening = Shortcuts::Count;
            bindingHint.clear();
            return;
        }
        if (!foregroundInputWindow() || !viewportIsCurrent()) {
            selectSettings(SettingsPage::Keys);
            return;
        }
        if (!Shortcuts::allowed(code, listening) ||
            (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_SHIFT) & 0x8000) ||
            (GetKeyState(VK_MENU) & 0x8000) || (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) {
            bindingHint = "该键不可用，请按一个其他单键";
            return;
        }
        for (int i = 0; i < Shortcuts::Count; ++i) {
            if (i != listening && shortcuts.key[i] == code) {
                bindingHint = std::format("已用于{}，请换一个键", Shortcuts::labels[i]);
                cue(Cue::Error);
                return;
            }
        }
        shortcuts.key[listening] = code;
        selectSettings(SettingsPage::Keys);
        tab = false;
        cue(Cue::Confirm);
        storePreferences();
    }
    MenuAudio audio;
    CombatAudio combatAudio;
    LocalFace face;
    ClientClock::time_point avatarDue{}, hoverAt{}, healthDue{};
    bool lowHealthSeen = false;
    struct Recovery {
        ClientClock::time_point hold{}, sampled{}, nextProbe{};
        bool leaveSent = false, syncDown = false, manual = false;
        int probes = 0;
        std::int64_t match = 0;
    } recovery;

    // Independent of HUD visibility, mouse capture and the pause menu.
    void pollRecoveryKeys() {
        auto const now = ClientClock::now();
        std::unique_lock lock(mutex);
        if (!enabled) return;
        auto& state = recovery;
        if (now - state.sampled < 15ms) return;
        if (now - state.sampled > 300ms) state.hold = {};
        state.sampled = now;
        auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        bool const chord = down(VK_CONTROL) && down(VK_SHIFT) && foregroundInputWindow();
        bool const leave = chord && down(VK_F10) && !down(VK_F9);
        bool const sync = chord && down(VK_F9) && !down(VK_F10);
        if (!leave) { state.hold = {}; state.leaveSent = false; }
        if (!sync) state.syncDown = false;
        if (!leave && !sync) return;
        auto const snap = session.snapshot();
        if (!snap->accepted || !isInActiveMatch(*snap)) { state.hold = {}; return; }
        if (sync && !std::exchange(state.syncDown, true)) state.manual = true;
        if (!leave || state.leaveSent) return;
        if (state.hold == ClientClock::time_point{}) state.hold = now;
        if (now - state.hold < 2s) return;
        state.leaveSent = true;
        lock.unlock();
        if (auto ci = ll::service::bedrock::getClientInstance()) ci->requestLeaveGameAsync();
    }
    struct Style {
        bool sound = true, hover = true, avatar = true, outer = true;
        int volume = 65, motion = 2;
    } style;
    void cue(Cue id) {
        if (style.sound && style.volume > 0) audio.play(id, style.volume * .01f);
    }
    HudPreferences prefs;
    std::filesystem::path preferencesPath;
    int coverCacheMiB = bedrockops::covers::kDefaultDiskBudgetMiB;
    float hudScale = 1.f;
    bool hudPreview = true, focusRoomCode = false, wasSettlementVisible = false;
    bool remoteCoversDecided = false, remoteCoversAllowed = true, httpCoversAllowed = false;
    bool coverPrivacyInvalid = false, coverPrivacyNoticeShown = false;
    bool coverConsentOpen = false, offerCoverConsent = false, mapCoverOpen = false;
    bool mapCoverHistory = false, coverDrawAllowed = false, drawingDialog = false;
    Json mapCoverPresentation;
    std::string mapCoverTitle, mapCoverId;
    std::optional<net::MapPresentationScope> mapCoverScope;
    std::optional<std::uint64_t> mapCoverRevision;
    std::uint64_t mapCoverEpoch = 0;
    DropdownState dropdown;
    std::vector<DropdownAnchor> dropdownAnchors;
    std::string focusedDropdown;
    struct PageView { std::string search; int offset = 0; };
    std::array<PageView, static_cast<std::size_t>(Screen::AdminPanel) + 1> pageViews;
    ll::event::ListenerPtr renderListener, mouseListener, keyListener;
    std::unique_ptr<ll::memory::HookRegistrar<ClientTextCharHook>> textHook;
    std::unique_ptr<ll::memory::HookRegistrar<ClientGrabMouseHook>> grabMouseHook;
    std::recursive_mutex mutex;
    Screen screen = Screen::CloseAll, leaveBack = Screen::CloseAll;
    bool settingsContextValid = false, settingsContextInMatch = false, settingsContextRespawnLocked = false,
         settingsContextSpectating = false, settingsContextSettlement = false;
    std::uint64_t settingsContextEpoch = 0;
    Screen settingsContextScreen = Screen::CloseAll;
    std::string settingsContextRoomId, settingsContextHudRoom;
    Dialog dialog = Dialog::None;
    Input focused = Input::None;
    TextEdit edit;
    std::size_t editFirstVisible = 0;
    Screen inputScreen = Screen::CloseAll;
    Dialog inputDialog = Dialog::None;
    bool editSecret = false;
    bool enabled = false, visible = false, hasMouse = false, hasKeyboard = false, tab = false;
    bool pendingKeyboardRelease = false, doKeyboard = false;
    void const* inputScene = nullptr;
    std::array<bool, 256> suppressedKeys{};
    std::array<bool, 256> forwardedKeys{};
    std::array<bool, 8> suppressedMouse{};
    Rect keyboardRect{};
    Point viewportSize{}, viewWindowSize{};
    float viewportGuiScale = 1.f, panelScale = 1.f;
    ClientClock::time_point lastHudFrame{}, lastClosedAt{}, inputAt{}, statusAt{};
    std::uint64_t screenRevision = 0, gunRevision = 0, statusFeedbackSeq = 0, statusEpoch = 0;
    std::uint64_t hostRevision = 0, hostRequestRevision = 0, hostSubmitRevision = 0;
    std::uint64_t hostSubmitFeedbackSeq = 0, joinFeedbackSeq = 0;
    std::vector<Hit> targets;
    std::vector<std::pair<Input, Rect>> textFields;
    struct PopupScroll { Rect rect; int* offset; int* limit; };
    std::vector<PopupScroll> popupScroll;
    Rect mainListBounds{};
    AdminTab adminTab = AdminTab::Overview;
    std::string status, roomCode, password, search, createSearch, adminSearch, loadoutName, adminPrompt;
    Json context, hostDraft, hostReceived, loadout, buyItem, pendingAdmin;
    std::string selectedRoom, pendingJoinCode, joinError, selectedMember, selectedTemplate, shopHash, buyNonce;
    int mode = 0, listOffset = 0, listLimit = 0, shopCategory = 0, slot = 1, selectedPart = 0, gunsmithPane = 0;
    int copySourceSlot = 1, throwableSlot = 0, loadoutPicker = 0;
    bool teamPickerOpen = false, waitingCatalogRequested = false, waitingLoadoutPane = false, waitingPresets = false;
    std::string waitingRoomId, pendingTeamChoice, sentTeamChoice;
    std::uint64_t teamChoiceFeedbackSeq = 0;
    ClientClock::time_point teamChoiceDeadline{};
    Rect waitingRosterBounds{}, createMapBounds{};
    int createMapOffset = 0, createMapLimit = 0;
    int waitingRosterOffset = 0, waitingRosterLimit = 0, respawnCooldownPeak = 0;
    int savedWaitingRoster = 0, savedHostRoster = 0;
    bool wasRespawnLocked = false;
    bool privateRoom = false, secondary = false, supplies = false, gunsDirty = false, loadoutPage = false;
    Screen loadoutReturnScreen = Screen::PlayerHub;
    InspectState inspectState = InspectState::None;
    std::uint64_t inspectFeedbackSeq = 0;
    ClientClock::time_point inspectDeadline{};
    bool inspectAllowModify = false;
    std::string inspectGunName;
    bool hostDirty = false, hostMembers = false, hostSubmitting = false;
    bool joinSpectate = false, joinAwaitingReply = false;
    bool buildRequested = false, buildObserved = false, buildCancelling = false;
    std::uint64_t buildFeedbackSeq = 0, purchaseRequestSeq = 0;
    ClientClock::time_point buildRequestDeadline{}, purchaseDeadline{};
    std::string buildTemplateName, buildTemplateId;
    bool purchasePending = false;
    std::optional<std::uint64_t> walletRequestedEpoch;
    GunStatsPreview gunPreview;
    ClientClock::time_point gunPreviewRefresh{};
    std::uint64_t gunPreviewEpoch = 0;
    std::string gunPreviewId;
    Attachments gunPreviewParts;
    int gunPreviewReserveMultiplier = 0;

    Impl(ClientNetSession& n, FpsHudRenderer& h) : session(n), hud(h) {}

    void mouseOwnership(bool need) {
        blockMouseGrab.store(need, std::memory_order_release);
        auto ci = ll::service::bedrock::getClientInstance();
        if (need == hasMouse) {
            if (need && ci && ci->getMouseGrabbed()) ci->releaseMouse();
            return;
        }
        if (ci) {
            if (need)
                ci->releaseMouse();
            else if (gameScene(*ci))
                ci->grabMouse();
        }
        hasMouse = need;
    }
    void releaseKeyboard() {
        if (!std::exchange(pendingKeyboardRelease, false)) return;
        if (auto ci = ll::service::bedrock::getClientInstance()) {
            auto& k = ci->getKeyboardManager();
            k.disableKeyboard();
            k.releaseKeyboardOwnership();
        }
    }
    void blur() {
        pendingKeyboardRelease |= std::exchange(hasKeyboard, false);
        focused = Input::None;
        focusedDropdown.clear();
        edit = {};
        editFirstVisible = 0;
        editSecret = false;
        inputScene = nullptr;
        doKeyboard = false;
    }
    void startKeyboard(ClientInstance& ci) {
        if (hasKeyboard && ci.getKeyboardManager().getKeyboardClosedEvent()) {
            ci.getKeyboardManager().clearKeyboardClosedEvent();
            blur();
        }
        releaseKeyboard();
        if (!std::exchange(doKeyboard, false) || focused == Input::None) return;
        auto& k = ci.getKeyboardManager();
        k.tryClaimKeyboardOwnership();
        // Keep SDL/IME delivery single-line. The edit buffer enforces limits after selection replacement.
        auto const policy = inputPolicy(focused);
        hasKeyboard = k.tryEnableKeyboard({}, static_cast<int>(policy.maxScalars), false, false, false,
                                          Vec2{keyboardRect.x, keyboardRect.y}, keyboardRect.h);
        if (!hasKeyboard) k.releaseKeyboardOwnership();
    }
    std::string& inputValue(Input in) {
        switch (in) {
        case Input::RoomCode:
            return roomCode;
        case Input::Search:
            return search;
        case Input::CreateSearch:
            return createSearch;
        case Input::CoverUrl:
            return coverUrl;
        case Input::CoverDescription:
            return coverDescription;
        case Input::AdminSearch:
            return adminSearch;
        case Input::AdminPrice:
            return adminPrice;
        case Input::TeamRed:
            return teamRed;
        case Input::TeamBlue:
            return teamBlue;
        case Input::GuardColor:
            return appearanceDraft.nameTags.spawnProtectionColor;
        case Input::LoadoutName:
            return loadoutName;
        default:
            return password;
        }
    }
#include "TextEditing.inl"

    void notify(std::string s, ClientClock::time_point at = ClientClock::now()) {
        auto const snapshot = session.snapshot();
        status = std::move(s);
        statusAt = at;
        statusEpoch = snapshot->connectionEpoch;
        statusFeedbackSeq = std::max(snapshot->roomFeedbackSeq, snapshot->purchaseResultSeq);
    }
    bool drawTransientFeedback(UiRenderer& r, Rect b, ClientSnapshot const& s) const {
        auto const now = ClientClock::now();
        auto const local = !status.empty() && s.accepted && statusEpoch == s.connectionEpoch;
        auto const source = latestFeedback(local, statusFeedbackSeq, s.roomFeedbackSeq, s.purchaseResultSeq);
        auto color = Amber;
        std::string text;
        switch (source) {
        case FeedbackSource::Local:
            color.a = feedbackOpacity(now, statusAt);
            if (color.a > 0.f) text = status;
            break;
        case FeedbackSource::Room: {
            // Keep the existing page scope for the packet. A hidden newer event never resurrects an older one.
            auto const code = str(s.roomFeedback, "code");
            if (screen != Screen::Gunsmith && screen != Screen::RoomLobby && screen != Screen::WaitingHub &&
                screen != Screen::HostConsole && screen != Screen::AdminPanel &&
                !(screen == Screen::PlayerHub && (code == "build_failed" || code == "build_cancelled"))) return false;
            auto const ok = boolean(s.roomFeedback, "ok");
            color = ok ? Green : Red;
            color.a = feedbackOpacity(now, s.roomFeedbackReceived);
            if (color.a > 0.f) {
                text = str(s.roomFeedback, "message");
                if (text.empty() && screen == Screen::Gunsmith) text = ok ? "操作成功" : "操作失败";
            }
            break;
        }
        case FeedbackSource::Purchase:
            if (screen != Screen::Gunsmith && screen != Screen::ArmoryShop && screen != Screen::SupplyCenter)
                return false;
            color = boolean(s.purchaseResult, "ok") ? Green : Red;
            color.a = feedbackOpacity(now, s.purchaseResultReceived);
            if (color.a > 0.f) text = str(s.purchaseResult, "message", str(s.purchaseResult, "result"));
            break;
        case FeedbackSource::None: break;
        }
        if (text.empty()) return false;
        r.transientText(b, text, color, .90f);
        return true;
    }
    void guard(bool sent) {
        if (!sent) notify("请求未发出 · 会话未就绪");
    }
    void room(Room action, Json data = Json::object()) { guard(session.sendRoomAction(action, std::move(data))); }
    void gun(Gun action, Json data = Json::object()) { guard(session.sendGunsmithAction(action, std::move(data))); }
    void eco(Eco action, Json data = Json::object()) {
        if (action == Eco::RequestInventory) walletRequestedEpoch = session.snapshot()->connectionEpoch;
        guard(session.sendEconomyAction(action, std::move(data)));
    }
    void ensureRootWallet(ClientSnapshot const& s) {
        if (screen != Screen::AdminPanel && screen != Screen::RoomLobby && screen != Screen::Gunsmith) return;
        if (!s.accepted || hasRoomMembership(s) || isInActiveMatch(s) || isRespawnLocked(s) ||
            purchasePending || dialog == Dialog::Purchase || walletRequestedEpoch == s.connectionEpoch) return;
        auto const& wallet = field(s.inventory, "wallet");
        if (field(wallet, "killPoints").is_number_integer() && field(wallet, "arenaCoins").is_number_integer()) return;
        // One bootstrap attempt per accepted session. The inventory reply cannot acknowledge a purchase.
        walletRequestedEpoch = s.connectionEpoch;
        guard(session.sendEconomyAction(Eco::RequestInventory));
    }
    void adminCommand(Json data, bool closeOnSend = false) {
        if (!session.sendRoomAction(Room::AdminCommand, std::move(data)))
            notify("管理员请求未发出 · 会话未就绪");
        else if (closeOnSend)
            setScreen(Screen::CloseAll);
    }
    void askJoinPassword(std::string id, std::string code, bool spectate = false, std::string error = {}) {
        selectedRoom = std::move(id);
        pendingJoinCode = std::move(code);
        joinSpectate = spectate;
        joinError = std::move(error);
        joinAwaitingReply = false;
        blur();
        password.clear();
        dialog = Dialog::Join;
    }
    void sendJoin(std::string id, std::string code, std::string const& secret, bool spectate = false) {
        auto const before = session.snapshot()->roomFeedbackSeq;
        bool const sent = code.empty()
            ? session.sendRoomAction(Room::JoinById, {{"roomId", id}, {"password", secret}, {"spectate", spectate}})
            : session.sendRoomAction(Room::JoinByCode, {{"roomCode", code}, {"password", secret}, {"spectate", spectate}});
        if (!sent) {
            notify("加入请求未发出 · 会话未就绪");
            if (dialog == Dialog::Join) joinError = status;
            return;
        }
        dismissDialog();
        selectedRoom = std::move(id);
        pendingJoinCode = std::move(code);
        joinSpectate = spectate;
        joinFeedbackSeq = before;
        joinAwaitingReply = true;
    }
    void clearBuild() {
        buildRequested = buildObserved = buildCancelling = false;
        buildTemplateName.clear();
        buildTemplateId.clear();
        if (dialog == Dialog::BuildProgress) dismissDialog();
    }
    void syncBuild(ClientSnapshot const& s) {
        if (screen != Screen::PlayerHub && screen != Screen::RoomLobby) return;
        auto const& build = field(s.lobby, "buildProgress");
        bool const active = boolean(build, "active");
        auto const code = str(s.roomFeedback, "code");
        bool const newFeedback = s.roomFeedbackSeq > buildFeedbackSeq;
        if (buildCancelling) {
            if (newFeedback && code == "build_cancelled") {
                clearBuild();
                return;
            }
            if (newFeedback && !boolean(s.roomFeedback, "ok")) {
                buildCancelling = false;
                buildFeedbackSeq = s.roomFeedbackSeq;
                if (!active) {
                    clearBuild();
                    return;
                }
            } else if (!active && buildObserved) {
                clearBuild();
                return;
            } else {
                return;
            }
        }
        if (active) buildObserved = true;
        else if (buildRequested && !buildObserved && ClientClock::now() >= buildRequestDeadline) {
            clearBuild();
            notify("未收到建房确认 · 若服务端随后发布铺图进度，将自动显示");
            return;
        } else if (buildObserved || (buildRequested && newFeedback && code == "build_failed")) {
            clearBuild();
            return;
        }
        if ((active || buildRequested) && dialog != Dialog::BuildProgress) {
            dismissDialog();
            dialog = Dialog::BuildProgress;
        }
    }
    void cancelBuild() {
        auto const before = session.snapshot()->roomFeedbackSeq;
        if (!session.sendRoomAction(Room::CancelMatch)) {
            notify("取消请求未发出 · 请重试");
            return;
        }
        buildFeedbackSeq = before;
        buildCancelling = true;
        dismissDialog(); // The pending-cancel view blocks room actions until the server responds.
    }
    void clearPreview() {
        gunPreview = {};
        gunPropertyRows.clear();
        gunPropertyRowsDirty = true;
        gunPreviewRefresh = {};
        gunPreviewId.clear();
        gunPreviewParts.clear();
        gunPreviewReserveMultiplier = 0;
        gunsmithStatsOffset = gunsmithStatsLimit = 0;
        gunsmithStatsBounds = {};
        expandedStatsOffset = expandedStatsLimit = 0;
    }
    bool saveLoadout() {
        auto update = loadout;
        update["name"] = loadoutName.empty() ? "方案 " + std::to_string(slot) : loadoutName;
        if (session.sendGunsmithAction(Gun::SaveLoadout, std::move(update))) return true;
        notify("方案保存请求未发出");
        return false;
    }
    void startInspect(std::uint64_t before) {
        if (!session.sendGunsmithAction(Gun::StartInspect3D,
                                       {{"slotIndex", slot}, {"weaponSlot", secondary ? "secondary" : "primary"}})) {
            inspectState = InspectState::None;
            notify("无法开始检视 · 会话未就绪");
            return;
        }
        inspectFeedbackSeq = before;
        inspectDeadline = ClientClock::now() + 10s;
        inspectState = InspectState::Starting;
    }
    void requestLoadoutSave(bool thenInspect) {
        if (inspectState != InspectState::None) return;
        auto const before = session.snapshot()->roomFeedbackSeq;
        if (thenInspect && !gunsDirty) {
            startInspect(before);
        } else if (saveLoadout()) {
            inspectFeedbackSeq = before;
            inspectDeadline = ClientClock::now() + 10s;
            inspectState = thenInspect ? InspectState::Saving : InspectState::SavingOnly;
        }
    }
    void stopInspect(bool sendStop = true) {
        auto const previous = std::exchange(inspectState, InspectState::None);
        if (sendStop && (previous == InspectState::Active || previous == InspectState::Starting))
            (void)session.sendGunsmithAction(Gun::StopInspect3D);
        inspectGunName.clear();
        inspectAllowModify = false;
    }
    void syncInspect(ClientSnapshot const& s) {
        if (inspectState == InspectState::None) return;
        auto const code = s.roomFeedbackSeq > inspectFeedbackSeq ? str(s.roomFeedback, "code") : std::string{};
        bool const ok = boolean(s.roomFeedback, "ok");
        if ((inspectState == InspectState::Saving || inspectState == InspectState::SavingOnly) && code == "loadout_saved") {
            bool const thenInspect = std::exchange(inspectState, InspectState::None) == InspectState::Saving;
            if (ok) {
                gunsDirty = false;
                if (thenInspect) startInspect(s.roomFeedbackSeq);
            }
        } else if (inspectState == InspectState::Starting && code == "inspect_started") {
            inspectState = ok ? InspectState::Active : InspectState::None;
            if (!ok) return;
            inspectFeedbackSeq = s.roomFeedbackSeq;
            inspectAllowModify = boolean(s.roomFeedback, "allowModify");
            inspectGunName = ClientTaczGateway::getInstance().resolveDisplayName(
                str(s.roomFeedback, "gunId"), str(s.roomFeedback, "gunName"));
            // Do not call setScreen(CloseAll): that intentionally ends the server preview.
            dismissDialog();
            screen = Screen::CloseAll;
            visible = false;
            clearPreview();
            tab = false;
            lastClosedAt = ClientClock::now();
            releaseKeyboard();
            mouseOwnership(false);
        } else if (inspectState == InspectState::Active && code == "inspect_stopped" && ok) {
            stopInspect(false);
        } else if (inspectState != InspectState::Active && ClientClock::now() >= inspectDeadline) {
            stopInspect();
            notify("等待枪匠操作确认超时 · 请重试");
        }
    }
    void dismissDialog() {
        selectSettings(SettingsPage::General);
        if (dialog == Dialog::CoverEditor) resetAdminCoverEditor();
        dialog = Dialog::None;
        closeDropdown();
        clearCoverLayers();
        blur();
        if (screen != Screen::HostConsole) password.clear();
        buyItem = {};
        buyNonce.clear();
        selectedMember.clear();
        selectedRoom.clear();
        pendingJoinCode.clear();
        joinError.clear();
        joinAwaitingReply = false;
        pendingAdmin = {};
        adminPrompt.clear();
        adminConfirmNote.clear();
        adminProductDraft = {};
        adminPrice.clear();
        adminEditCurrency.clear();
        textFields.clear();
        dropdownAnchors.clear();
        popupScroll.clear();
        targets.clear();
    }
    void setScreen(Screen next, bool requests = true) {
        // Personal reports only exist in the global lobby. Reopen the room's own hub instead.
        if (next == Screen::PlayerHub && hasRoomMembership(*session.snapshot())) next = Screen::WaitingHub;
        if (next != Screen::Gunsmith || inspectState == InspectState::Active) stopInspect();
        if (screen == Screen::Gunsmith && next != screen) clearPreview();
        if (next != Screen::PlayerHub && next != Screen::RoomLobby) clearBuild();
        if (next == Screen::LeaveConfirm && screen != next) leaveBack = screen;
        if (next != screen) {
            if (screen == Screen::WaitingHub) savedWaitingRoster = waitingRosterOffset;
            else if (screen == Screen::HostConsole) savedHostRoster = waitingRosterOffset;
            if (next == Screen::WaitingHub || next == Screen::HostConsole) {
                waitingRosterOffset = next == Screen::WaitingHub ? savedWaitingRoster : savedHostRoster;
                waitingRosterLimit = 0;
            }
        }
        if (screen != Screen::CloseAll && !(screen == Screen::PlayerHub && reportsPage)) {
            auto& previous = pageViews[static_cast<std::size_t>(screen)];
            if (screen != Screen::AdminPanel) previous.search = search;
            previous.offset = listOffset;
        }
        closeReports();
        screen = next;
        dismissDialog();
        auto const& nextView = pageViews[static_cast<std::size_t>(next)];
        listOffset = nextView.offset;
        search = nextView.search;
        roomCode.clear();
        focusRoomCode = false;
        listLimit = 0;
        tab = false;
        if (next == Screen::CloseAll) {
            loadoutPage = false;
            visible = false;
            mouseOwnership(false);
            lastClosedAt = ClientClock::now();
            releaseKeyboard();
        }
        if (next == Screen::HostConsole) {
            hostDraft = {};
            hostReceived = {};
            hostMembers = false;
            hostDirty = false;
            hostSubmitting = false;
            hostRevision = 0;
            hostRequestRevision = requests ? session.snapshot()->hostRevision : 0;
        }
        if (next == Screen::Gunsmith) {
            gunRevision = 0;
            clearPreview();
        }
        if (!requests) return;
        switch (next) {
        case Screen::PlayerHub:
            room(Room::RequestList);
            eco(Eco::RequestInventory);
            requestReportsOverview();
            break;
        case Screen::RoomLobby:
        case Screen::HostConsole:
            room(Room::RequestList);
            break;
        case Screen::Gunsmith:
            gun(Gun::RequestSync);
            eco(Eco::RequestCatalog);
            break;
        case Screen::ArmoryShop:
            eco(Eco::RequestCatalog);
            eco(Eco::RequestInventory);
            break;
        case Screen::SupplyCenter:
            eco(Eco::RequestInventory);
            eco(Eco::RequestCatalog);
            break;
        case Screen::AdminPanel:
            adminCommand({{"op", "request_snapshot"}});
            break;
        default:
            break;
        }
    }
    struct MenuFrame {
        Rect over{};
        Point pointer{}, down{};
        ClientClock::time_point entered{}, pressed{}, changed{};
        int screenId = -1, reportId = -1, layerId = -1;
        int popup = 0;
        SettingsPage page = SettingsPage::General;
        bool settlement = false;
    } frameFx;
    uint64_t lastCueSeq = 0;

    // The final target stack contains only the top interactive layer. Use it for
    // hover audio, not the rectangles painted underneath a dialog or popover.
    void hoverCue(ClientClock::time_point now) {
        if (style.hover && now - hoverAt >= 110ms) {
            cue(Cue::Hover);
            hoverAt = now;
        }
    }
    void endFrame(UiRenderer& r, ClientSnapshot const& snap) {
        auto const now = ClientClock::now();
        auto& fx = frameFx;
        int const popup = coverConsentOpen ? 3 : mapCoverOpen ? 2 : !dropdown.id.empty() ? 1 : 0;
        auto const layer = static_cast<int>(dialog);
        auto const page = reportsPage ? static_cast<int>(*reportsPage) : -1;
        bool const changed = fx.screenId != static_cast<int>(screen) || fx.reportId != page ||
                             fx.layerId != layer || fx.popup != popup ||
                             fx.page != settingsPage || fx.settlement != settlementVisible();
        if (changed) {
            fx.screenId = static_cast<int>(screen);
            fx.reportId = page;
            fx.layerId = layer;
            fx.popup = popup;
            fx.page = settingsPage;
            fx.settlement = settlementVisible();
            fx.changed = now;
            fx.down = {};
            fx.over = {};
        }
        Rect hot{};
        if (dropdown.id.empty()) for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
            if (!it->rect.contains(r.mouse)) continue;
            if (!it->clickText) hot = it->rect;
            break;
        }
        if (hot.x != fx.over.x || hot.y != fx.over.y || hot.w != fx.over.w || hot.h != fx.over.h) {
            if (hot.w && !changed && (r.mouse.x != fx.pointer.x || r.mouse.y != fx.pointer.y))
                hoverCue(now);
            fx.entered = now;
            fx.over = hot;
        }
        fx.pointer = r.mouse;
        auto const seq = std::max(snap.roomFeedbackSeq,snap.purchaseResultSeq);
        if (seq != lastCueSeq) {
            lastCueSeq = seq;
            bool const purchase = snap.purchaseResultSeq > snap.roomFeedbackSeq;
            auto const when = purchase ? snap.purchaseResultReceived : snap.roomFeedbackReceived;
            if (!changed && seq && now-when < 350ms) {
                if (!boolean(purchase ? snap.purchaseResult : snap.roomFeedback,"ok")) cue(Cue::Error);
                else if (purchase) cue(Cue::Confirm);
            }
        }
        if (!style.motion) return;
        auto const duration = style.motion == 2 ? 170.f : 75.f;
        auto const remain = 1.f - std::chrono::duration<float,std::milli>(now-fx.changed).count()/duration;
        if (remain > 0) {
            r.flushText();
            r.fill({0,0,r.width,r.height},{Back.r,Back.g,Back.b,remain*remain*(style.motion==2?.56f:.18f)});
        }
    }

    void resetState() {
        frameFx = {};
        lastCueSeq = 0;
        face = {};
        avatarDue = healthDue = {};
        recovery = {};
        lowHealthSeen = false;
        settingsContextValid = false;
        suppressedKeys.fill(false);
        forwardedKeys.fill(false);
        suppressedMouse.fill(false);
        waitingRosterBounds = mainListBounds = {};
        textFields.clear();
        setScreen(Screen::CloseAll, false);
        context = {};
        tab = false;
        wasSettlementVisible = false;
        status.clear();
        statusAt = {};
        statusEpoch = statusFeedbackSeq = 0;
        lastHudFrame = {};
        viewportSize = viewWindowSize = {};
        screenRevision = 0;
        pageViews = {};
        adminSearch.clear();
        adminTab = AdminTab::Overview;
        resetAdminPage();
        resetPlayView();
        resetReports();
        resetWaitingRoom();
        savedWaitingRoster = savedHostRoster = 0;
        purchasePending = false;
        walletRequestedEpoch.reset();
        gunRevision = 0;
        loadoutPage = false;
        gunsDirty = false;
        hostDraft = {};
        hostReceived = {};
        loadout = {};
        selectedRoom.clear();
        selectedTemplate.clear();
        shopHash.clear();
        password.clear();
        loadoutName.clear();
        mode = 0;
        shopCategory = 0;
        slot = 1;
        selectedPart = 0;
        gunsmithPane = 0;
        privateRoom = false;
        secondary = false;
        supplies = false;
        clearPreview();
        createMapOffset = createMapLimit = 0;
        createSearch.clear();
        createMapBounds = {};
        hud.reset();
    }
    bool viewportIsCurrent() const {
        auto const current = cursorWindowExtent();
        if (current.x != viewWindowSize.x || current.y != viewWindowSize.y) return false;
        auto const ci = ll::service::bedrock::getClientInstance();
        return !ci || !std::isfinite(ci->getGuiScale()) || std::max(1.f, ci->getGuiScale()) == viewportGuiScale;
    }
    bool modalInput() const {
        if (!enabled || lastHudFrame == ClientClock::time_point{} ||
            ClientClock::now() - lastHudFrame >= 250ms) return false;
        if (dialog == Dialog::Preferences) return true;
        return visible && lastHudFrame >= lastClosedAt;
    }
    void mouse(ll::event::input::MouseInputEvent& event) {
        std::lock_guard lock(mutex);
        int const action = event.actionButtonId(), value = event.buttonData();
        bool const buttonEvent = action >= 1 && action < static_cast<int>(suppressedMouse.size());
        auto const index = static_cast<std::size_t>(action);
        if (buttonEvent && value == 0) {
            // A hotbar press can reach the game before its screen packet arrives.
            // Only swallow the release of a press we actually swallowed.
            if (std::exchange(suppressedMouse[index], false)) event.cancel();
            return;
        }
        if (!modalInput()) return;
        event.cancel();
        if (buttonEvent && value == 1) suppressedMouse[index] = true;
        if (tab && !settlementVisible() && isInActiveMatch(*session.snapshot())) return;
        if ((action < 1 || action > 4 || value != 1) && (action != 4 || value == 0)) return;
        if (!viewportIsCurrent()) {
            targets.clear(); // No stale hit target may fire across a live window resize.
            closeDropdown();
            dropdownAnchors.clear();
            popupScroll.clear();
            return;
        }
        auto p = cursorPoint(viewportGuiScale, viewportSize.x, viewportSize.y);
        p.x /= panelScale;
        p.y /= panelScale;
        if (p.x < 0.f || p.y < 0.f || p.x >= viewportSize.x / panelScale || p.y >= viewportSize.y / panelScale) {
            if (action != 4 && value == 1) closeDropdown();
            return;
        }
        if (dropdownMouse(p, action, value)) return;
        if (coverConsentOpen || mapCoverOpen) {
            if (action != 1 || value != 1) return;
            for (auto i = targets.rbegin(); i != targets.rend(); ++i) if (i->rect.contains(p)) {
                auto invoke = i->click;
                targets.clear();
                invoke();
                return;
            }
            return;
        }
        if (action != 1 && action != 4) return;
        if (action == 4) {
            int const delta = value < 0 ? 1 : -1;
            if (dialog != Dialog::None && !settlementVisible()) {
                for (auto i = popupScroll.rbegin(); i != popupScroll.rend(); ++i) if (i->rect.contains(p)) {
                    *i->offset = std::clamp(*i->offset + delta, 0, *i->limit);
                    targets.clear();
                    return;
                }
                if (dialog == Dialog::Create && createMapBounds.contains(p)) {
                    createMapOffset = std::clamp(createMapOffset + delta, 0, createMapLimit);
                    targets.clear();
                }
                return;
            }
            if (!settlementVisible() && screen == Screen::AdminPanel && scrollAdminDetails(p, delta)) {
                targets.clear();
                return;
            }
            bool const rightPane = !settlementVisible() && waitingRosterBounds.contains(p);
            bool const roster = rightPane && (screen == Screen::WaitingHub || screen == Screen::HostConsole);
            bool const stats = !settlementVisible() && screen == Screen::Gunsmith && gunsmithStatsBounds.contains(p);
            if (!roster && !stats && !mainListBounds.contains(p)) return;
            auto& offset = roster ? waitingRosterOffset : stats ? gunsmithStatsOffset : listOffset;
            offset = std::clamp(offset + delta, 0, roster ? waitingRosterLimit : stats ? gunsmithStatsLimit : listLimit);
            targets.clear();
            return;
        }
        for (auto i = targets.rbegin(); i != targets.rend(); ++i)
            if (i->rect.contains(p)) {
                auto invoke = i->click;
                auto place = i->clickText;
                if (!place) {
                    frameFx.down = p;
                    frameFx.pressed = ClientClock::now();
                    cue(i->sound);
                }
                if (!i->keepInput) blur();
                targets.clear();
                if (place) place(p);
                else invoke();
                return;
            }
        blur();
    }
    void key(ll::event::input::KeyInputEvent& event) {
        std::lock_guard lock(mutex);
        auto const code = event.keyCode();
        auto const down = event.isDown();
        auto const index = static_cast<std::size_t>(code);
        bool* held = index < suppressedKeys.size() ? &suppressedKeys[index] : nullptr;
        if (!down) {
            if (held && std::exchange(*held, false)) event.cancel();
            if (held) forwardedKeys[index] = false;
            if (code == shortcuts.key[Shortcuts::Scores]) tab = false;
            return;
        }
        if (modalInput()) {
            // Native text arrives through UIScene, not the world-binding key stream.
            event.cancel();
            // A repeat cannot claim ownership of a key already pressed in the world.
            bool const forwarded = held && forwardedKeys[index];
            bool const repeat = held && !forwarded && std::exchange(*held, true);
            if (forwarded) return;
            if ((!dropdown.id.empty() || !dropdownAnchors.empty()) && !viewportIsCurrent()) {
                closeDropdown();
                dropdownAnchors.clear();
                return;
            }
            if (dialog == Dialog::Preferences && settingsPage == SettingsPage::Keys &&
                listening != Shortcuts::Count && dropdown.id.empty() && !coverConsentOpen && !mapCoverOpen) {
                if (!repeat) captureShortcut(code);
                return;
            }
            if (dropdownKey(code, repeat)) return;
            if (coverConsentOpen || mapCoverOpen) {
                if (code == VK_ESCAPE && !repeat) (void)closeTopCoverLayer();
                return;
            }
            if (focused != Input::None) {
                if (!editingInput() || !foregroundInputWindow() || !viewportIsCurrent()) { blur(); return; }
                if (editKey(code, repeat)) return;
            }
            if (repeat && (focused == Input::None || hasKeyboard || code < 0x20 || code > 0xFE ||
                           code == VK_TAB || code == VK_ESCAPE || code == VK_RETURN)) return;
            if (dialog == Dialog::Preferences && code == shortcuts.key[Shortcuts::Settings] &&
                listening == Shortcuts::Count) {
                cue(Cue::Back);
                dismissPreferences();
                return;
            }
            if (code == VK_ESCAPE) {
                if (dialog == Dialog::CoverEditor && (!coverDraft.requestId.empty() || coverDraft.awaitingSnapshot)) return;
                if (dialog == Dialog::Preferences) {
                    cue(Cue::Back);
                    dismissPreferences();
                    return;
                }
                if (!settlementVisible() && dialog == Dialog::None && screen == Screen::PlayerHub &&
                    reportsPage == ReportPage::Ledger && reportLedgerDetail.is_object()) {
                    closeLedgerDetail();
                    return;
                }
                cue(Cue::Back);
                if (!dismissSettlement()) closeModal();
            } else if (dialog == Dialog::None && code == shortcuts.key[Shortcuts::Settings] &&
                       focused == Input::None && focusedDropdown.empty()) {
                openPreferences();
            } else if (settlementVisible()) {
                return;
            } else if (code == shortcuts.key[Shortcuts::Scores] && dialog == Dialog::None && focused == Input::None &&
                       focusedDropdown.empty() && isInActiveMatch(*session.snapshot())) {
                tab = true;
            } else if (code == shortcuts.key[Shortcuts::Throwable] && dialog == Dialog::None && focused == Input::None &&
                       focusedDropdown.empty() && isInActiveMatch(*session.snapshot()) &&
                       boolean(session.snapshot()->host, "allowThrowables", true) &&
                       boolean(session.snapshot()->host, "throwablesAvailable", true)) {
                room(Room::SwitchThrowable);
            } else if (code == shortcuts.key[Shortcuts::Loadout] && dialog == Dialog::None && focused == Input::None &&
                       (!isInActiveMatch(*session.snapshot()) || isRespawnLocked(*session.snapshot()) ||
                        roundDeployment(*session.snapshot()))) {
                loadoutReturnScreen = screen;
                loadoutPage = true;
                gun(Gun::RequestSync);
            } else if (code == VK_TAB && (!textFields.empty() || !dropdownAnchors.empty())) {
                cycleModalFocus((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            } else if (code == shortcuts.key[Shortcuts::Workshop] && focused == Input::None && dialog == Dialog::None &&
                       (screen == Screen::WaitingHub || screen == Screen::HostConsole)) {
                auto const snap = session.snapshot();
                if (isRespawnLocked(*snap)) openWaitingGunsmith(*snap);
            } else if (code == VK_RETURN && focused != Input::None)
                blur();
            else if (focused != Input::None && !hasKeyboard) {
                if (code >= 0x20 && code <= 0xFE) {
                    BYTE keys[256]{};
                    wchar_t native[8]{};
                    char utf8[32]{};
                    if (GetKeyboardState(keys)) {
                        auto const n =
                            ToUnicode(static_cast<UINT>(code),
                                      MapVirtualKeyW(static_cast<UINT>(code), MAPVK_VK_TO_VSC), keys, native, 8, 4);
                        if (n > 0) {
                            auto const bytes = WideCharToMultiByte(CP_UTF8, 0, native, n, utf8, 32, nullptr, nullptr);
                            if (bytes > 0) {
                                // Only used if the SDK refuses to open its keyboard.
                                insertInput({utf8, static_cast<std::size_t>(bytes)});
                            }
                        }
                    }
                }
            }
            return;
        }
        if (held && *held) {
            event.cancel();
            return;
        }
        bool const shortcut = std::ranges::find(shortcuts.key, code) != shortcuts.key.end();
        bool const inspecting = inspectState == InspectState::Active && !visible;
        if ((shortcut || (inspecting && code == VK_ESCAPE)) && !(held && forwardedKeys[index]) && enabled &&
            ClientClock::now() - lastHudFrame < 250ms) {
            auto const snap = session.snapshot();
            auto ci = inspecting ? ll::service::bedrock::getClientInstance() : nullptr;
            // TaCZ must receive both halves of Z and ESC while its own scene is open.
            if (snap->accepted && (!inspecting || (ci && ci->getMouseGrabbed() && gameScene(*ci)))) {
                if (code == shortcuts.key[Shortcuts::Throwable] &&
                    (!isInActiveMatch(*snap) || !field(snap->hud.objective, "throwables").is_object())) {
                    if (held) forwardedKeys[index] = true;
                    return;
                }
                event.cancel();
                if (held) *held = true;
                bool const inMatch = isInActiveMatch(*snap), deployLocked = isRespawnLocked(*snap);
                if (code == shortcuts.key[Shortcuts::Settings]) {
                    openPreferences();
                } else if (code == shortcuts.key[Shortcuts::Scores]) {
                    tab = true;
                } else if (code == shortcuts.key[Shortcuts::Throwable] && inMatch &&
                           boolean(snap->host, "allowThrowables", true) &&
                           boolean(snap->host, "throwablesAvailable", true)) {
                    room(Room::SwitchThrowable);
                } else if (code == shortcuts.key[Shortcuts::Loadout] && (!inMatch || deployLocked || roundDeployment(*snap))) {
                    if (screen == Screen::CloseAll) setScreen(hasRoomMembership(*snap) ? Screen::WaitingHub : Screen::PlayerHub, false);
                    loadoutReturnScreen = screen;
                    loadoutPage = true;
                    gun(Gun::RequestSync);
                } else if (code == shortcuts.key[Shortcuts::Workshop] && (!inMatch || deployLocked)) {
                    if (deployLocked && !inspecting) openWaitingGunsmith(*snap);
                    else setScreen(Screen::Gunsmith);
                } else if (code == shortcuts.key[Shortcuts::Hub] && !inMatch && !deployLocked) {
                    setScreen(Screen::PlayerHub);
                } else if (code == VK_ESCAPE) {
                    stopInspect();
                    if (deployLocked) setScreen(Screen::WaitingHub, false);
                }
                return;
            }
        }
        if (held) forwardedKeys[index] = true;
    }
    template <class F, class Draw>
    void button(Rect b, F&& click, bool can, Draw&& draw, Cue sound = Cue::Tap) {
        draw();
        if (can) targets.push_back({b, std::forward<F>(click), false, {}, sound});
    }
    template <class F>
    void button(UiRenderer& r, Rect b, std::string_view label, F&& click, bool can = true, Color tint = Cyan) {
        auto sound = label == "返回" || label == "取消" || label == "×" ? Cue::Back :
                     label == "确认" || label == "准备" || label == "完成" ? Cue::Confirm : Cue::Tap;
        button(b, std::forward<F>(click), can, [&] { r.drawButton(b, label, can, tint); }, sound);
    }
    template <class F> void tabButton(UiRenderer& r, Rect b, std::string_view label, bool active, F&& click) {
        r.drawTab(b, label, active);
        targets.push_back({b, std::forward<F>(click), false});
    }
    void textBox(UiRenderer& r, Rect b, Input input, std::string_view hint, bool secret = false) {
        auto const inputRect = Rect{b.x * panelScale, b.y * panelScale, b.w * panelScale, b.h * panelScale};
        if (input == Input::RoomCode && std::exchange(focusRoomCode, false)) focus(input, inputRect);
        bool const active = focused == input && editingInput() && drawingDialog == (dialog != Dialog::None);
        auto const hidden = secret || secretInput(input);
        if (active) { keyboardRect = inputRect; editSecret = hidden; }
        textFields.emplace_back(input, inputRect);
        auto const& value = inputValue(input);
        auto const cursor = (std::chrono::duration_cast<std::chrono::milliseconds>(ClientClock::now() - inputAt)
                                 .count() / 500) % 2 == 0;
        TextInputView const view{edit.caret, edit.anchor, editFirstVisible, cursor};
        auto layout = r.drawEditableInput(b, value, hint, hidden, active ? &view : nullptr);
        if (active) editFirstVisible = layout.first;
        targets.push_back({b, {}, true, [this, input, inputRect, hidden, layout = std::move(layout)](Point p) {
            bool const extend = focused == input && (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            focus(input, inputRect);
            editSecret = hidden;
            editFirstVisible = layout.first;
            edit.place(inputValue(input), layout.at(p.x), extend);
        }});
    }
    template <class F>
    void scrollRows(UiRenderer& r, Rect a, int count, float step, int& offset, int& limit, F&& row) {
        if (&offset == &listOffset) mainListBounds = a;
        // All scrollRows offsets already have to outlive the frame (scroll-button callbacks borrow them).
        if (drawingDialog) popupScroll.push_back({a, &offset, &limit});
        int const capacity = std::max(0, static_cast<int>(a.h / step));
        limit = capacity > 0 ? std::max(0, count - capacity) : 0;
        offset = std::clamp(offset, 0, limit);
        int const end = std::min(count, offset + capacity);
        for (int i = offset; i < end; ++i)
            row(i, Rect{a.x, a.y + static_cast<float>(i - offset) * step, a.w - (limit ? 14.f : 0.f), step - 3});
        if (limit) {
            auto const x = a.x + a.w - 12;
            auto const h = std::min(13.f, a.h * .5f);
            button(r, {x, a.y, 12, h}, "^", [&offset] { offset = std::max(0, offset - 1); }, offset > 0);
            button(r, {x, a.y + a.h - h, 12, h}, "v", [&offset, &limit] { offset = std::min(limit, offset + 1); },
                   offset < limit);
        }
    }
    template <class F> void rows(UiRenderer& r, Rect a, int count, float step, F&& row) {
        scrollRows(r, a, count, step, listOffset, listLimit, std::forward<F>(row));
    }
    void playerHub(UiRenderer&, Rect, ClientSnapshot const&);
    void drawLoadoutPage(UiRenderer&, Rect, ClientSnapshot const&);
    void roomLobby(UiRenderer&, Rect, ClientSnapshot const&);
    void resetWaitingRoom();
    void syncWaitingRoom(ClientSnapshot const&);
    [[nodiscard]] bool showTeamPicker(ClientSnapshot const&) const;
    void closeModal();
    void openWaitingGunsmith(ClientSnapshot const&);
    bool selectWaitingLoadout(Json);
    void waiting(UiRenderer&, Rect, ClientSnapshot const&);
    void teamPicker(UiRenderer&, Rect, ClientSnapshot const&);
    void briefing(UiRenderer&, Rect, ClientSnapshot const&);
    void deployment(UiRenderer&, Rect, ClientSnapshot const&, bool manual);
    void drawRoster(UiRenderer&, Rect, ClientSnapshot const&);
    void drawWaitingLoadout(UiRenderer&, Rect, ClientSnapshot const&, bool deploy);
    void hostConsole(UiRenderer&, Rect, ClientSnapshot const&);
    void leave(UiRenderer&, Rect);
    void gunsmith(UiRenderer&, Rect, ClientSnapshot const&);
    void gunsmithProperties(UiRenderer&, Rect, std::string_view gunId, Attachments const&, bool compact);
    void shop(UiRenderer&, Rect, ClientSnapshot const&);
    void supply(UiRenderer&, Rect, ClientSnapshot const&);
    void adminPanel(UiRenderer&, Rect, ClientSnapshot const&);
    void drawDialog(UiRenderer&, ClientSnapshot const&);
    void openPurchase(Json item, std::string hash) {
        if (purchasePending) {
            notify("仍在等待上一笔交易回执");
            return;
        }
        buyItem = std::move(item);
        shopHash = std::move(hash);
        buyNonce = nonce();
        dialog = Dialog::Purchase;
    }
    void render(ll::event::render::AfterUIRenderEvent&);
    void loadPreferences(std::filesystem::path const& modDir);
    void storePreferences();
    void drawPreferences(UiRenderer&);
    [[nodiscard]] bool settingsContextMatches(ClientSnapshot const&) const;
    void rememberSettingsContext(ClientSnapshot const&);
    void openPreferences();
    void dismissPreferences();
    void clearTransientSettingsInput();
    void drawSettingsButton(UiRenderer&, Rect);
    void drawCreateRoom(UiRenderer&, ClientSnapshot const&);
    void drawRoomDetails(UiRenderer&, ClientSnapshot const&);
    void drawJoinCode(UiRenderer&, ClientSnapshot const&);
    void drawRoomLobbyActions(UiRenderer&, Rect, ClientSnapshot const&);
    void drawCoverEditor(UiRenderer&, ClientSnapshot const&);
    bool drawDropdown(UiRenderer&, Rect, std::string_view id, std::string_view summary,
                      std::vector<DropdownOption>, std::function<void(std::size_t)>, bool multi = false, bool enabled = true);
    void drawDropdownLayer(UiRenderer&);
    void closeDropdown();
    void moveDropdown(int);
    void chooseDropdown(int);
    bool dropdownMouse(Point, int action, int value);
    bool dropdownKey(int code, bool repeat);
    void cycleModalFocus(bool reverse);
    Json mapPresentation(net::MapPresentationScope, std::string_view id,
                         std::optional<std::uint64_t> revision = std::nullopt);
    bool drawMapCover(UiRenderer&, Rect, Json const&, CoverFit, bool history = false);
    void openMapCover(Json const&, std::string_view title, bool history = false,
                      std::optional<net::MapPresentationScope> scope = std::nullopt, std::string_view id = {},
                      std::optional<std::uint64_t> revision = std::nullopt);
    void validateMapCover(ClientSnapshot const&);
    void setCoverPreferences(CoverPreferences values);
    void applyCoverPreferences();
    void allowRemoteCovers(bool allowed);
    void openCoverConsent();
    void clearCoverLayers();
    bool closeTopCoverLayer();
    void drawCoverLayer(UiRenderer&);
    void drawCoverConsentEntry(UiRenderer&);
    void finishPopupLayers(UiRenderer&);
    [[nodiscard]] Rect drawShell(UiRenderer&, ClientSnapshot const&, bool inMatch, bool deployLocked);

#include "AdminState.inl"
#include "ReportsState.inl"
#include "PlayState.inl"
#include "StatsState.inl"
};

#include "Play.inl"
#include "GunPropertiesView.inl"
#include "Admin.inl"
#include "Reports.inl"
#include "Shell.inl"
#include "CreateRoom.inl"
#include "CoverEditor.inl"
#include "Dropdown.inl"
#include "CoverView.inl"

void ClientUiHost::Impl::drawDialog(UiRenderer& r, ClientSnapshot const& s) {
    struct DrawingDialog {
        bool& active;
        ~DrawingDialog() { active = false; }
    } drawingScope{drawingDialog};
    drawingDialog = true;
    if (dropdown.id.empty() && !mapCoverOpen && !coverConsentOpen) r.mouse = r.pointer;
    popupScroll.clear();
    targets.clear();
    textFields.clear();
    dropdownAnchors.clear();
    dropdown.submitted = false;
    offerCoverConsent = false;
    coverDrawAllowed = !mapCoverOpen && !coverConsentOpen;
    mainListBounds = {};
    listLimit = 0;
    r.clearTooltip();
    r.fill({0, 0, r.width, r.height}, {0, 0, 0, .63f});
    if (dialog == Dialog::AdminProduct) {
        drawAdminProduct(r, s);
        return;
    }
    if (dialog == Dialog::Preferences) {
        drawPreferences(r);
        return;
    }
    if (dialog == Dialog::Create) {
        drawCreateRoom(r, s);
        return;
    }
    if (dialog == Dialog::JoinCode) {
        drawJoinCode(r, s);
        return;
    }
    if (dialog == Dialog::RoomDetails) {
        drawRoomDetails(r, s);
        return;
    }
    if (dialog == Dialog::CoverEditor) {
        if (screen == Screen::AdminPanel && boolean(s.admin, "isOp") && !hasRoomMembership(s) && !isInActiveMatch(s))
            drawCoverEditor(r, s);
        else dismissDialog();
        return;
    }
    if (dialog == Dialog::GunStats) {
        if (screen == Screen::Gunsmith) drawExpandedGunStats(r, s);
        else dismissDialog();
        return;
    }
    if (dialog == Dialog::BuildProgress) {
        auto const& build = field(s.lobby, "buildProgress");
        bool const active = boolean(build, "active");
        auto const code = active ? str(build, "roomCode") : std::string{};
        auto const name = active ? str(build, "templateName", str(build, "templateId")) : buildTemplateName;
        auto const stage = active ? str(build, "stage") : std::string{};
        auto const stageLabel = stage == "placing"    ? "正在铺设地图方块…"
                                : stage == "queued"   ? "正在排队等待铺图…"
                                : stage == "decoding" ? "正在读取地图结构…"
                                                       : "正在等待服务端确认建房…";
        auto const percent = active ? std::clamp(integer(build, "progressPercent"), 0, 100) : 0;
        auto const templateId = active ? str(build, "templateId", buildTemplateId) : buildTemplateId;
        auto const revision = integer<std::uint64_t>(build, "presentationRevision");
        auto const advertised = field(build, "presentationRevision").is_number_unsigned() ? std::optional{revision}
                                                                                           : std::nullopt;
        auto const presentation = code.empty() ? mapPresentation(net::MapPresentationScope::Template, templateId)
                                                : mapPresentation(net::MapPresentationScope::Room, code, advertised);
        auto const w = std::min(r.width - 18.f, 400.f);
        auto const imageHeight = std::min(148.f, w * .39f);
        auto const h = imageHeight + 98.f;
        constexpr float pad = 9.f;
        auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
        r.drawPanel({x, y, w, h}, Cyan);
        r.text({x + pad, y + 4, w - 2 * pad, 19}, "正在构建作战地图", White, 1.1f);
        Rect const cover{x + pad, y + 26, w - 2 * pad, imageHeight};
        auto const imageReady = drawMapCover(r, cover, presentation, CoverFit::Card);
        r.text({cover.x + 7, cover.y + cover.h - 24, cover.w - 14, 21},
               code.empty() ? name : "房间号 " + code + "  ·  " + name, White, 1.04f);
        if (imageReady) {
            targets.push_back({cover, [this, presentation, name, code, templateId, advertised] {
                openMapCover(presentation, name, false,
                             code.empty() ? net::MapPresentationScope::Template : net::MapPresentationScope::Room,
                             code.empty() ? templateId : code, advertised);
            }, true});
            r.offerTooltip(cover, "放大查看地图封面");
        }
        auto const statusY = cover.y + cover.h + 4.f;
        r.text({x + pad, statusY, w - 2 * pad - 89.f, 18}, stageLabel, White);
        r.text({x + w - pad - 85.f, statusY, 85.f, 18},
               std::format("{}%  ·  {} / {}", percent, active ? integer(build, "doneTiles") : 0,
                           active ? integer(build, "totalTiles") : 0), Cyan, .90f, Align::Right);
        r.drawProgressBar({x + pad, statusY + 23.f, w - 2 * pad, 7}, static_cast<float>(percent) / 100.f, Green);
        button(r, {x + pad, y + h - 26.f, w - 2 * pad, 19}, "取消建房", [this] { cancelBuild(); }, true, Amber);
        return;
    }
    float const w = std::min(r.width - 20.f, 340.f), h = dialog == Dialog::Purchase ? 166.f : 108.f;
    auto const x = (r.width - w) * .5f, y = (r.height - h) * .5f;
    r.drawPanel({x, y, w, h}, Amber);
    auto label = dialog == Dialog::Join       ? "解锁房间"
                 : dialog == Dialog::Purchase   ? "购买确认"
                 : dialog == Dialog::Kick       ? "踢出确认"
                 : dialog == Dialog::ForceStart ? "强制开始确认"
                                                 : "管理员操作确认";
    r.text({x + 10, y + 6, w - 20, 18}, label, Amber, 1.05f);
    auto const foot = y + h - 27;
    button(r, {x + 10, foot, w * .5f - 14, 20}, "取消", [this] { dismissDialog(); });
    if (dialog == Dialog::Join) {
        r.text({x + 10, y + 26, w - 20, 16}, joinError.empty() ? "该战局需要密码" : joinError,
               joinError.empty() ? Muted : Red, .86f);
        textBox(r, {x + 10, y + 45, w - 20, 18}, Input::JoinPassword, "输入房间密码", true);
        button(
            r, {x + w * .5f + 4, foot, w * .5f - 14, 20}, joinSpectate ? "观战" : "加入",
            [this] { sendJoin(selectedRoom, pendingJoinCode, password, joinSpectate); },
            (!selectedRoom.empty() || !pendingJoinCode.empty()) && !password.empty(), Amber);
    } else if (dialog == Dialog::Purchase) {
        auto const price = integer<std::int64_t>(buyItem, "price", -1);
        auto const currency = str(buyItem, "currency");
        auto const id = str(buyItem, "itemId");
        auto const entity = productEntity(buyItem, s.gunsmith, id);
        auto const name = ClientTaczGateway::getInstance().resolveDisplayName(
            entity.empty() ? id : entity, str(buyItem, "displayName"));
        auto const& wallet = field(s.inventory, "wallet");
        auto const& balances = field(reportsOverview(s), "balances");
        auto const key = currency == "arena_coins" ? "arenaCoins" : "killPoints";
        bool const knownCurrency = currency == "arena_coins" || currency == "kill_points";
        auto const balance = knownCurrency ? integer<std::int64_t>(wallet, key,
                                      integer<std::int64_t>(balances, currency, integer<std::int64_t>(balances, key, -1))) : -1;
        bool const insufficient = price >= 0 && balance >= 0 && balance < price;
        auto const category = str(buyItem, "category");
        Rect const thumb{x + 10, y + 28, 63, 30};
        r.drawCard(thumb);
        if (category == "throwable") drawThrowablePreview(r, thumb.inset(3), buyItem, s.gunsmith, id);
        else drawTaczPreview(r, thumb.inset(3), entity.empty() ? id : entity, category == "attachment",
                             categoryIcon(category, "ui_supply_crate.png"));
        r.text({x + 80, y + 28, w - 90, 30}, name + "   ×1", White, 1.05f);
        r.icon({x + 10, y + 63, 15, 15}, currencyIcon(currency), Amber, "+", true);
        r.money({x + 30, y + 59, w - 40, 21},
                price >= 0 && knownCurrency ? std::format("价格  {} {}", formatAmount(price), currencyLabel(currency))
                                            : "报价不可用", Amber);
        r.fill({x + 10, y + 84, w - 20, 36}, Back);
        auto const after = price >= 0 && !insufficient && balance >= 0 ? formatAmount(balance - price) : "—";
        auto const funds = balance >= 0 ? formatAmount(balance) : "待同步";
        r.money({x + 16, y + 84, w - 31, 18}, "当前余额  " + funds, insufficient ? Red : White);
        r.money({x + 16, y + 102, w - 31, 16},
                insufficient ? std::format("{}不足，还差 {}", currencyLabel(currency), formatAmount(price - balance))
                             : "预计余额  " + after, insufficient ? Red : Muted, .92f);
        button(
            r, {x + w * .5f + 4, foot, w * .5f - 14, 20}, purchasePending ? "等待确认…" : "确认购买",
            [this, price, currency] {
                auto const latest = session.snapshot();
                if (isInActiveMatch(*latest) || shopHash != latest->shopCatalogHash) {
                    dismissDialog();
                    notify("报价或当前状态已变化 · 请刷新后再确认");
                    return;
                }
                if (session.sendEconomyAction(Eco::Purchase, {{"txNonce", buyNonce},
                                                              {"skuId", str(buyItem, "skuId")},
                                                              {"quantity", 1},
                                                              {"expectedCurrency", currency},
                                                              {"expectedUnitPrice", price},
                                                              {"shopCatalogHash", shopHash}})) {
                    purchasePending = true;
                    purchaseRequestSeq = latest->purchaseResultSeq;
                    purchaseDeadline = ClientClock::now() + 8s;
                } else {
                    notify("购买请求未发出 · 可再次确认");
                }
            },
            !purchasePending && price >= 0 && knownCurrency && !insufficient && !shopHash.empty() &&
                !str(buyItem, "skuId").empty(), Amber);
    } else if (dialog == Dialog::Kick || dialog == Dialog::ForceStart) {
        bool const kick = dialog == Dialog::Kick;
        r.text({x + 10, y + 32, w - 20, 28}, kick ? "确认将该干员移出等待区？" : "将跳过未就绪检查并尝试开始战局。",
               White, .88f);
        button(
            r, {x + w * .5f + 4, foot, w * .5f - 14, 20}, "确认",
            [this, kick] {
                if (kick)
                    room(Room::KickPlayer, {{"uuid", selectedMember}});
                else if (!hostMatchInProgress(*session.snapshot()))
                    room(Room::ForceStart);
                dismissDialog();
            },
            !kick || !selectedMember.empty(), Red);
    } else if (dialog == Dialog::AdminConfirm) {
        r.text({x + 10, y + 29, w - 20, 26}, adminPrompt, White, .86f);
        button(
            r, {x + w * .5f + 4, foot, w * .5f - 14, 20}, "确认",
            [this] { confirmAdminAction(); },
            pendingAdmin.is_object() && boolean(s.admin, "isOp"), Red);
        r.text({x + 10, y + 55, w - 20, 13}, adminConfirmNote, Muted, .84f);
    }
}

void ClientUiHost::Impl::render(ll::event::render::AfterUIRenderEvent& event) {
    pollRecoveryKeys();
    if (event.screenView().getScreenName() != "hud_screen") return;
    auto ci = ll::service::bedrock::getClientInstance();
    if (!ci) return;
    std::lock_guard lock(mutex);
    if (!enabled) return;
    if (!gameScene(*ci)) {
        visible = false;
        lastHudFrame = {};
        if (dialog == Dialog::Preferences) {
            dismissPreferences();
            clearTransientSettingsInput();
        }
        targets.clear();
        closeDropdown();
        clearCoverLayers();
        tab = false;
        blur();
        releaseKeyboard();
        mouseOwnership(false);
        return;
    }
    auto const size = event.screenView().mSize.get();
    auto const font = ci->getFontHandle().mDefaultFont;
    if (!font || !std::isfinite(size.x) || !std::isfinite(size.y) || size.x < 60 || size.y < 60) {
        visible = false;
        if (dialog == Dialog::Preferences) {
            dismissPreferences();
            clearTransientSettingsInput();
        }
        targets.clear();
        closeDropdown();
        clearCoverLayers();
        blur();
        releaseKeyboard();
        mouseOwnership(false);
        return;
    }
    lastHudFrame = ClientClock::now();
    auto const window = cursorWindowExtent();
    auto const rawScale = ci->getGuiScale();
    auto const scale = std::isfinite(rawScale) ? std::max(1.f, rawScale) : 1.f;
    if (viewportSize.x != size.x || viewportSize.y != size.y || viewportGuiScale != scale ||
        (window.x > 0 && viewWindowSize.x > 0 && (window.x != viewWindowSize.x || window.y != viewWindowSize.y))) {
        blur(); // Re-focus against the new input rectangle, never the pre-resize anchor.
        closeDropdown();
    }
    viewportSize = {size.x, size.y};
    viewWindowSize = window;
    viewportGuiScale = scale;
    auto const snapshot = session.snapshot();
    auto const& s = *snapshot;
    bool const settingsWasOpen = dialog == Dialog::Preferences;
    if (!s.accepted || statusEpoch != s.connectionEpoch) {
        status.clear();
        statusAt = {};
        statusFeedbackSeq = 0;
        statusEpoch = s.connectionEpoch;
    }
    bool const inMatch = isInActiveMatch(s), deployLocked = isRespawnLocked(s);
    if (s.accepted) {
        if (str(s.waiting, "roomId") != waitingRoomId) {
            savedWaitingRoster = savedHostRoster = 0;
            pageViews[static_cast<std::size_t>(Screen::WaitingHub)].offset = 0;
            pageViews[static_cast<std::size_t>(Screen::HostConsole)].offset = 0;
        }
        syncWaitingRoom(s);
    }
    // Consuming a revision once prevents a locally dismissed server screen from reopening.
    if (screenRevision != s.screenRevision) {
        screenRevision = s.screenRevision;
        context = s.context;
        if (s.screen <= Screen::AdminPanel) {
            // The server owns forced screen transitions and restores the held slot itself.
            stopInspect(false);
            auto next = s.screen;
            if ((inMatch || deployLocked) && isMatchRestrictedScreen(next))
                next = deployLocked ? Screen::WaitingHub : Screen::CloseAll;
            if (inMatch && !deployLocked && next == Screen::Gunsmith) next = Screen::CloseAll;
            setScreen(next, s.accepted);
            if (next == Screen::WaitingHub && !inMatch && str(s.waiting, "mode") != "ffa" &&
                str(context, "initialView") == "team_select" &&
                str(context, "roomId", waitingRoomId) == waitingRoomId && sentTeamChoice.empty()) {
                teamPickerOpen = true;
                pendingTeamChoice.clear();
            }
        }
    }
    if (s.accepted) {
        syncBuild(s);
        syncInspect(s);
        if (purchasePending) {
            if (s.purchaseResultSeq > purchaseRequestSeq) {
                purchasePending = false;
                if (dialog == Dialog::Purchase) dismissDialog();
            } else if (ClientClock::now() >= purchaseDeadline) {
                purchasePending = false;
                notify(dialog == Dialog::Purchase ? "购买回执超时 · 可重试同一笔交易"
                                                  : "购买回执超时 · 请先核对余额与流水");
            }
        }
        if (inspectState != InspectState::Active) {
            if ((inMatch || deployLocked) && isMatchRestrictedScreen(screen)) {
                setScreen(deployLocked ? Screen::WaitingHub : Screen::CloseAll, false);
            } else if (deployLocked && !wasRespawnLocked && screen == Screen::CloseAll) {
                setScreen(Screen::WaitingHub, false);
            } else if (inMatch && !deployLocked && (screen == Screen::Gunsmith ||
                       (wasRespawnLocked && screen == Screen::WaitingHub && !roundDeployment(s)))) {
                setScreen(Screen::CloseAll, false);
            }
        } else if (inMatch && !deployLocked) {
            stopInspect();
        }
        if ((dialog == Dialog::ForceStart && hostMatchInProgress(s)) || (dialog == Dialog::Purchase && inMatch))
            dismissDialog();
        if (!deployLocked) respawnCooldownPeak = 0;
        wasRespawnLocked = deployLocked;
    }
    if (s.accepted) {
        syncReports(s);
        if (!settlementVisible()) ensureRootWallet(s);
    }
    if (s.connectionEpoch != gunPreviewEpoch || !s.accepted) {
        gunPreviewEpoch = s.connectionEpoch;
        clearPreview();
    }
    bool const settlement = s.accepted && settlementVisible();
    bool const connectionReset = settingsContextValid &&
                                 (!s.accepted || s.connectionEpoch != settingsContextEpoch);
    bool const matchesContext = settingsContextMatches(s);
    bool const contextChanged = settingsContextValid && !matchesContext;
    bool const hadSettings = settingsWasOpen || dialog == Dialog::Preferences;
    bool const settingsClosedDuringSync = settingsWasOpen && dialog != Dialog::Preferences;
    if (contextChanged || (hadSettings && !matchesContext) || settingsClosedDuringSync) {
        if (dialog == Dialog::Preferences) dismissPreferences();
        if (hadSettings || connectionReset || !s.accepted) clearTransientSettingsInput();
    }
    rememberSettingsContext(s);
    if (settlement && !wasSettlementVisible) {
        dismissDialog();
        tab = false;
    } else if (!settlement && wasSettlementVisible) {
        clearCoverLayers();
        closeDropdown();
    }
    wasSettlementVisible = settlement;
    validateMapCover(s);
    visible = s.accepted && (screen != Screen::CloseAll || settlement || dialog == Dialog::Preferences);
    mouseOwnership(visible);
    if (!visible || !foregroundInputWindow()) {
        closeDropdown();
        clearCoverLayers();
        blur();
        listening = Shortcuts::Count;
        bindingHint.clear();
    }
    releaseKeyboard();
    auto const gui = viewportGuiScale;
    combatAudio.consume(s,prefs.combat);
    bool const scoreboardOverModal = !settlement && visible && inMatch && tab && s.hudActive &&
                                    s.hud.phase >= net::HudPhase::Countdown;
    if (!settlement) {
        // Clamp scaling both ways: keep the in-game overlay clear of the middle at high GUI scales.
        auto const hudLogical = std::min({hudScale, size.x / 375.f, size.y / 225.f});
        UiRenderer frame(event.uiRenderContext(), *font, icons, size.x, size.y, gui, {}, hudLogical);
        if (!visible && inspectState == InspectState::Active && (!inMatch || !tab))
            hud.drawInspect(frame, inspectGunName, inspectAllowModify, shortcuts.name(Shortcuts::Workshop));
        else {
            auto framePrefs = prefs;
            framePrefs.motion = style.motion;
            if (framePrefs.compass && s.hud.phase >= net::HudPhase::Countdown) {
                auto const* player = ci->getLocalPlayer();
                if (player && std::isfinite(player->getRotation().y))
                    framePrefs.heading = std::fmod(std::fmod(player->getRotation().y + 180.f, 360.f) + 360.f, 360.f);
                else framePrefs.compass = false;
            }
            // Fullscreen companion pages are opaque. Any opt-in HUD summary is painted
            // in the shell header, not behind the controls. The scoreboard shortcut still shows full scores.
            framePrefs.overlayWithModal = false;
            auto const& throwableHud = data::field(s.hud.objective, "throwables");
            auto const activeId = data::str(throwableHud, "activeId");
            auto const otherId = data::str(throwableHud, "otherId");
            auto const counts = hud::throwableHudCounts(activeId, data::integer(throwableHud, "count"),
                                                        otherId, data::integer(throwableHud, "otherCount"));
            bool const deploying = roundDeployment(s);
            bool const needsHeldThrowable = !visible && !tab && s.accepted && s.hudActive &&
                !s.hud.spectator && s.hud.phase == net::HudPhase::InGame && counts.current > 0 &&
                !activeId.empty() && !deployLocked && !deploying;
            auto const* localPlayer = needsHeldThrowable ? ci->getLocalPlayer() : nullptr;
            std::string heldItemId;
            if (localPlayer) {
                auto const& heldItem = localPlayer->getSelectedItem();
                if (!heldItem.isNull()) heldItemId = heldItem.getTypeName();
            }
            hud.draw(frame, s, framePrefs, visible && !scoreboardOverModal, tab,
                     shortcuts.name(Shortcuts::Throwable), heldItemId, deployLocked, deploying);
        }
    }
    targets.clear();
    textFields.clear();
    dropdownAnchors.clear();
    dropdown.submitted = false;
    offerCoverConsent = false;
    coverDrawAllowed = dialog == Dialog::None && !mapCoverOpen && !coverConsentOpen;
    mainListBounds = {};
    waitingRosterBounds = {};
    gunsmithStatsBounds = {};
    if (!visible || scoreboardOverModal) {
        frameFx = {};
        blur();
        releaseKeyboard();
        return;
    }
    // Derive a single transform for all native layout, font sizing and hit testing.
    // The fit limits are page-space minima, not centered panel maxima.
    panelScale = std::min({std::max(1.f, 1.6f / gui), size.x / 330.f, size.y / 380.f});
    UiRenderer r(event.uiRenderContext(), *font, icons, size.x, size.y, gui,
                 cursorPoint(gui, viewportSize.x, viewportSize.y), panelScale, TextPolicy::Menu);
    auto const age = [](auto t) {
        return std::chrono::duration<float,std::milli>(ClientClock::now()-t).count();
    };
    r.interaction = {frameFx.over.w ? frameFx.pointer : Point{}, frameFx.down,
                     age(frameFx.entered), style.motion ? std::max(0.f,1.f-age(frameFx.pressed)/96.f) : 0.f,
                     style.motion == 2};
    listLimit = 0;
    if (!dropdown.id.empty() || mapCoverOpen || coverConsentOpen || (!settlement && dialog != Dialog::None))
        r.mouse = {};
    if (settlement) {
        drawSettlement(r, s);
        if (dialog == Dialog::Preferences) {
            r.flushText();
            drawDialog(r, s);
        }
        finishPopupLayers(r);
        endFrame(r,s);
        return;
    }
    if (dialog == Dialog::Preferences && screen == Screen::CloseAll) {
        r.flushText();
        drawDialog(r, s);
        finishPopupLayers(r);
        endFrame(r,s);
        return;
    }
    if (coverPrivacyInvalid && !coverPrivacyNoticeShown && dialog == Dialog::None) {
        coverPrivacyNoticeShown = true;
        notify("未能识别封面隐私设置，已关闭外链 · 请在设置中重新选择");
    }
    auto const a = drawShell(r, s, inMatch, deployLocked);
    bool const waitingScreen = screen == Screen::WaitingHub;
    if (dialog == Dialog::BuildProgress) {
        r.flushText();
        drawDialog(r, s);
        finishPopupLayers(r);
        endFrame(r,s);
        return;
    }
    if (buildCancelling) {
        targets.clear();
        textFields.clear();
        r.text(a, "正在等待服务端取消建房…", Amber, 1.f, Align::Center);
        return;
    }
    if (loadoutPage) {
        drawLoadoutPage(r, a, s);
    } else switch (screen) {
    case Screen::PlayerHub:
        if (reportsPage) drawReports(r, a, s);
        else playerHub(r, a, s);
        break;
    case Screen::RoomLobby:
        roomLobby(r, a, s);
        break;
    case Screen::WaitingHub:
        waiting(r, a, s);
        break;
    case Screen::HostConsole:
        hostConsole(r, a, s);
        break;
    case Screen::LeaveConfirm:
        leave(r, a);
        break;
    case Screen::Gunsmith:
        gunsmith(r, a, s);
        break;
    case Screen::ArmoryShop:
        shop(r, a, s);
        break;
    case Screen::SupplyCenter:
        supply(r, a, s);
        break;
    case Screen::AdminPanel:
        adminPanel(r, a, s);
        break;
    default:
        break;
    }
    if (dialog != Dialog::None) {
        r.flushText();
        drawDialog(r, s);
    }
    if (!mapCoverOpen && !coverConsentOpen && dropdown.id.empty()) {
        auto const hint = inMatch || deployLocked
            ? std::format("{}{} 战绩板", deployLocked && waitingScreen ? "选择出战方案后立即复活  ·  " : "",
                          shortcuts.name(Shortcuts::Scores))
            : showTeamPicker(s) && waitingScreen ? std::string("先选阵营，再确认  ·  ESC 关闭")
             : std::format("{} 玩家中心    {} 战备    {} 枪匠台    {} 切换投掷物    ESC 关闭",
                           shortcuts.name(Shortcuts::Hub), shortcuts.name(Shortcuts::Loadout),
                           shortcuts.name(Shortcuts::Workshop), shortcuts.name(Shortcuts::Throwable));
        r.fill({a.x, r.height - 16, a.w, 1}, Line);
        auto const footerWidth = offerCoverConsent ? a.w - 115.f : a.w;
        Rect const footer{a.x, r.height - 15, footerWidth, 14};
        auto const showsPurchase = screen == Screen::Gunsmith || screen == Screen::ArmoryShop ||
                                   screen == Screen::SupplyCenter;
        if (purchasePending && showsPurchase) r.text(footer, "正在等待服务端确认交易…", Amber, .90f);
        else if (joinAwaitingReply && screen == Screen::RoomLobby) r.text(footer, "正在等待房间准入确认…", Amber, .90f);
        else if (!drawTransientFeedback(r, footer, s) && dialog == Dialog::None) r.text(footer, hint, Muted, .90f);
    }
    finishPopupLayers(r);
    endFrame(r,s);
    startKeyboard(*ci);
}

ClientUiHost::ClientUiHost(ClientNetSession& session, FpsHudRenderer& hud)
    : m(std::make_unique<Impl>(session, hud)) {}
ClientUiHost::~ClientUiHost() = default;
bool ClientUiHost::enable(std::filesystem::path const& modDir) {
    std::lock_guard lock(m->mutex);
    if (m->enabled) return true;
    m->icons.load(modDir);
    m->audio.load(modDir);
    m->loadPreferences(modDir);
    m->combatAudio.load(modDir);
    // Apply the persisted disk budget before ClientEntry starts the cover cache session.
    bedrockops::covers::coverCache().setDiskBudgetMiB(m->coverCacheMiB);
    m->applyCoverPreferences();
    auto& bus = ll::event::EventBus::getInstance();
    m->renderListener = bus.emplaceListener<ll::event::render::AfterUIRenderEvent>([this](auto& e) { m->render(e); });
    m->mouseListener = bus.emplaceListener<ll::event::input::MouseInputEvent>(
        [this](auto& e) { m->mouse(e); }, ll::event::EventPriority::High
    );
    m->keyListener = bus.emplaceListener<ll::event::input::KeyInputEvent>(
        [this](auto& e) { m->key(e); }, ll::event::EventPriority::High
    );
    m->textHook = std::make_unique<ll::memory::HookRegistrar<ClientTextCharHook>>();
    m->grabMouseHook = std::make_unique<ll::memory::HookRegistrar<ClientGrabMouseHook>>();
    textHost.store(this);
    m->enabled = true;
    return true;
}
void ClientUiHost::disable() {
    {
        std::lock_guard lock(m->mutex);
        if (!std::exchange(m->enabled, false)) return;
        textHost.store(nullptr);
        blockMouseGrab.store(false, std::memory_order_release);
        m->resetState();
        m->audio.close();
        m->combatAudio.close();
        m->icons.clear();
        m->preferencesPath.clear();
        m->suppressedKeys.fill(false);
        m->forwardedKeys.fill(false);
    }
    m->grabMouseHook.reset();
    m->textHook.reset();
    auto& bus = ll::event::EventBus::getInstance();
    for (auto* listener : {&m->renderListener, &m->mouseListener, &m->keyListener})
        if (*listener) {
            bus.removeListener(*listener);
            listener->reset();
        }
}
void ClientUiHost::tickAvatar() {
    m->pollRecoveryKeys();
    std::lock_guard lock(m->mutex);
    auto const now = ClientClock::now();
    if (!m->enabled) return;
    auto ci = ll::service::bedrock::getClientInstance();
    auto* player = ci ? ci->getLocalPlayer() : nullptr;
    if (m->style.avatar && now >= m->avatarDue) {
        m->avatarDue = now + 1s;
        m->face.sample(player, m->style.outer);
    }
    // Level ticks continue independently of HUD rendering and avatar settings.
    auto const s = m->session.snapshot();
    if (!player || !s->accepted || s->hud.spectator || s->hud.phase != net::HudPhase::InGame) {
        m->lowHealthSeen = false;
        m->recovery.nextProbe = {};
        m->recovery.manual = false;
        return;
    }
    auto const health = player->getAttribute(SharedAttributes::HEALTH());
    AttributeInstance const* hp = health.mPtr;
    if (!hp) return;
    float const value = hp->mCurrentValue;
    bool const dead = value <= 0.f || !player->isAlive();
    bool const low = value > 0.f && value <= 1.f;
    if (!low) m->lowHealthSeen = false;
    auto const match = integer<std::int64_t>(s->hud.objective, "matchId", 0);
    if (match <= 0) return;
    auto& state = m->recovery;
    if (match != state.match) {
        state.match = match;
        state.nextProbe = {};
        m->healthDue = {};
        m->lowHealthSeen = false;
    }
    // Positive HP may arrive while the native death overlay still hides the deployment UI.
    bool const missing = isRespawnLocked(*s) && !m->modalInput() && m->dialog == Dialog::None;
    if (!missing) state.nextProbe = {};
    else if (state.nextProbe == ClientClock::time_point{}) {
        state.nextProbe = now + 3s;
        state.probes = 0;
    }
    bool const probe = missing && state.probes < 2 && now >= state.nextProbe;
    if (now < m->healthDue || !(state.manual || probe || dead || (low && !m->lowHealthSeen))) return;
    m->healthDue = now + 2500ms;
    if (m->session.sendRoomAction(Room::RequestHealthSync,
        {{"matchId", match}, {"dead", dead}, {"restore", state.manual || probe}})) {
        m->lowHealthSeen = low;
        state.manual = false;
        if (probe) { ++state.probes; state.nextProbe = now + 5s; }
    }
}
void ClientUiHost::reset() {
    std::lock_guard lock(m->mutex);
    m->resetState();
}
bool ClientUiHost::handleText(void const* scene, std::string const& utf8) {
    return m->textInput(scene, utf8);
}
} // namespace gamemod_tacz::client
