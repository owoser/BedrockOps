#include "integration/ClientTaczGateway.h"

#include "ll/api/data/VersionRequirement.h"
#include "ll/api/mod/Mod.h"
#include "ll/api/mod/ModManagerRegistry.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/registry/ItemRegistryManager.h"
#include "mc/world/item/registry/ItemRegistryRef.h"
#include "mc/world/level/Level.h"
#include "tacz/api/DefaultAssets.h"
#include "tacz/api/TimelessAPI.h"
#include "tacz/api/item/IGun.h"
#include "tacz/api/item/builder/GunItemBuilder.h"
#include "tacz/api/modifier/AttachmentCacheProperty.h"
#include "tacz/api/modifier/AttachmentPropertyManager.h"

#include <Windows.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <set>

namespace gamemod_tacz::client {
namespace {
namespace api = tacz::api;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using api::item::AttachmentType;
using Attachments = std::vector<std::pair<std::string, std::string>>;

auto installedTacz() {
    return ll::mod::ModManagerRegistry::getInstance().getMod("tacz");
}

bool supportedSdk(ll::mod::Mod const& mod) {
    static ll::data::VersionRequirement const supported{">=1.2.0-beta.3 <2.0.0"};
    auto const& version = mod.getManifest().version;
    return version && supported.matches(*version);
}

constexpr std::array slots{AttachmentType::SCOPE, AttachmentType::MUZZLE, AttachmentType::GRIP,
                           AttachmentType::STOCK, AttachmentType::EXTENDED_MAG, AttachmentType::LASER};

std::string_view slotName(std::string_view slot) {
    if (slot.starts_with("slot_")) slot.remove_prefix(5);
    auto const type = api::item::attachmentTypeFromName(slot);
    return api::item::attachmentTypeToName(type);
}

Json const& member(Json const& object, std::string_view key) {
    static Json const missing;
    auto const it = object.find(key);
    return it == object.end() ? missing : *it;
}
std::string_view text(Json const& value) {
    auto p = value.get_ptr<std::string const*>();
    return p ? std::string_view(*p) : std::string_view{};
}
Json readJson(fs::path const& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return {};
    auto const size = fs::file_size(path, ec);
    if (ec || size > 512 * 1024) return {};
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    auto data = Json::parse(
        input,
        [](int depth, Json::parse_event_t event, Json&) {
            if (depth > 48 &&
                (event == Json::parse_event_t::object_start || event == Json::parse_event_t::array_start)) {
                throw std::length_error("TaCZ gunpack JSON nesting limit");
            }
            return true;
        },
        false, true);
    return data.is_object() ? std::move(data) : Json{};
}

struct PackPresentation {
    std::string name;
    std::string category;
    fs::path texture;
};
struct PackCache {
    std::mutex mutex;
    bool scanned = false;
    std::vector<fs::path> packs;
    std::map<std::pair<std::string, std::string>, PackPresentation> presentation;
    std::map<fs::path, Json> languages;
    std::optional<std::vector<std::pair<fs::path, std::string>>> chartLanguages;
    std::map<std::string, std::string, std::less<>> chartTitles;
};
PackCache& cache() {
    static PackCache instance;
    return instance;
}

// Only read bounded files below actual local, extracted packs. Server IDs are
// never used as paths without validating both namespace and all path segments.
std::optional<std::pair<std::string, std::string>> splitId(std::string_view id, std::string_view defaultNs = "tacz") {
    if (id.empty() || id.size() > 256) return std::nullopt;
    auto const colon = id.find(':');
    auto const ns = colon == std::string_view::npos ? defaultNs : id.substr(0, colon);
    auto const path = colon == std::string_view::npos ? id : id.substr(colon + 1);
    auto validSegment = [](std::string_view value) {
        return !value.empty() && value != "." && value != ".." && value.back() != '.' &&
               std::ranges::all_of(value, [](char c) {
                   return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
               });
    };
    if (!validSegment(ns)) return std::nullopt;
    auto remaining = path;
    while (true) {
        auto const slash = remaining.find('/');
        if (!validSegment(remaining.substr(0, slash))) return std::nullopt;
        if (slash == std::string_view::npos) break;
        remaining.remove_prefix(slash + 1);
    }
    return std::pair{std::string(ns), std::string(path)};
}

void scanPacks(PackCache& storage) {
    if (storage.scanned) return;
    auto const root = ll::mod::getModsRoot() / "tacz" / "gunpacks";
    std::error_code ec;
    if (fs::is_directory(root, ec)) {
        storage.packs.push_back(root);
        std::vector<fs::path> children;
        for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code statError;
            if (it->is_directory(statError) && !it->is_symlink(statError)) children.push_back(it->path());
            if (children.size() >= 128) break;
        }
        std::ranges::sort(children);
        storage.packs.insert(storage.packs.end(), children.begin(), children.end());
    }
    storage.scanned = true;
}

fs::path packFile(fs::path const& pack, fs::path const& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || ec) return {};
    auto const root = fs::canonical(pack, ec);
    if (ec) return {};
    auto resolved = fs::canonical(file, ec);
    if (ec) return {};
    auto const relative = resolved.lexically_relative(root);
    if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") return {};
    return resolved;
}

Json readPackPresentationFile(fs::path const& pack, fs::path const& file) {
    try {
        return readJson(packFile(pack, file));
    } catch (std::length_error const&) {
        return {}; // An oversized nesting tree cannot suppress other local assets.
    }
}

std::string presentationName(PackCache& storage, fs::path const& pack, std::string const& ns, std::string_view key,
                             bool literalFallback = true) {
    if (key.empty()) return {};
    for (auto const* language : {"zh_cn.json", "en_us.json"}) {
        auto const path = pack / "assets" / ns / "lang" / language;
        if (auto found = storage.languages.find(path); found != storage.languages.end()) {
            if (auto name = text(member(found->second, key)); !name.empty()) return std::string(name);
        } else {
            auto translations = readPackPresentationFile(pack, path);
            auto const name = std::string(text(member(translations, key)));
            if (storage.languages.size() < 256) storage.languages.emplace(path, std::move(translations));
            if (!name.empty()) return name;
        }
    }
    // Some packs put a literal title in the index instead of a locale key.
    if (literalFallback && key.find('.') == std::string_view::npos && !key.starts_with("item.tacz:")) return std::string(key);
    return {};
}

PackPresentation packPresentation(std::string_view kind, std::string_view id) {
    auto const parsed = splitId(id);
    if (!parsed) return {};
    auto& storage = cache();
    std::lock_guard lock(storage.mutex);
    scanPacks(storage);
    auto const& [ns, leaf] = *parsed;
    auto key = std::pair{std::string(kind), ns + ':' + leaf};
    if (auto found = storage.presentation.find(key); found != storage.presentation.end()) return found->second;
    PackPresentation result;
    for (auto const& pack : storage.packs) {
        auto const index = readPackPresentationFile(pack, pack / "data" / ns / "index" / kind / (leaf + ".json"));
        if (index.is_object()) {
            result.name = presentationName(storage, pack, ns, text(member(index, "name")));
            result.category = text(member(index, "type"));
        }
        auto displayId = splitId(text(member(index, "display")), ns);
        auto const readDisplay = [&](std::string const& displayNs, std::string const& displayPath) {
            return readPackPresentationFile(pack, pack / "assets" / displayNs / "display" / kind / (displayPath + ".json"));
        };
        auto display = displayId ? readDisplay(displayId->first, displayId->second) : Json{};
        if (!display.is_object()) {
            display = readDisplay(ns, leaf + "_display");
            displayId.reset();
        }
        auto const texture = [&](std::string_view field) -> fs::path {
            auto const ref = splitId(text(member(display, field)), displayId ? displayId->first : ns);
            if (!ref) return {};
            auto const png = ref->second.ends_with(".png") ? ref->second : ref->second + ".png";
            return packFile(pack, pack / "assets" / ref->first / "textures" / png);
        };
        result.texture = texture("slot");
        if (result.texture.empty() && kind == "guns") result.texture = texture("hud");
        if (index.is_object() || !result.texture.empty()) break;
    }
    if (storage.presentation.size() < 4096) storage.presentation.emplace(std::move(key), result);
    return result;
}

#include "TaczPreview.inl"

std::string_view iconForCategory(std::string_view category) {
    if (category == "smg") return "weapon_smg.png";
    if (category == "sniper" || category == "dmr") return "weapon_sniper.png";
    if (category == "shotgun") return "weapon_shotgun.png";
    if (category == "mg" || category == "lmg") return "weapon_lmg.png";
    if (category == "pistol") return "weapon_pistol.png";
    if (category == "rpg") return "kill_explosion.png";
    if (category == "melee" || category == "knife") return "weapon_melee.png";
    return "weapon_rifle.png";
}
} // namespace

ClientTaczGateway& ClientTaczGateway::getInstance() {
    static ClientTaczGateway instance;
    return instance;
}

bool ClientTaczGateway::supportsInstalledSdk() const {
    auto const mod = installedTacz();
    return mod && supportedSdk(*mod);
}

bool ClientTaczGateway::available() const {
    auto const mod = installedTacz();
    return mod && mod->isEnabled() && supportedSdk(*mod) && GetModuleHandleW(L"tacz.dll");
}

GunStatsPreview ClientTaczGateway::previewGunConfig(std::string_view gunId,
                                                  Attachments const& attachments, int reserveMultiplier) const {
    if (!available() || !splitId(gunId) || attachments.size() > slots.size()) return {};
    try {
        auto const id = api::ResourceLocation::parse(gunId);
        if (!id || api::DefaultAssets::isEmptyGunId(*id)) return {};
        auto const index = api::TimelessAPI::getCommonGunIndex(*id);
        if (!index || index->id != *id) return {};
        auto const ci = ll::service::bedrock::getClientInstance();
        auto const* player = ci ? ci->getLocalPlayer() : nullptr;
        if (!player) return {};
        auto registry = player->getLevel().getItemRegistry().mWeakRegistry.lock();
        if (!registry) return {};
        ItemRegistryManager::ScopedItemRegistry const scope{std::weak_ptr<ItemRegistry>{registry}};
        auto factory = api::item::builder::GunItemBuilder::create().setId(*id).build();
        if (factory.isNull() || !factory.mUserData || api::item::IGun::getGunId(factory) != *id) return {};

        // Factory includes the official default virtual OEM parts. A saved or
        // draft BO loadout declares ALL its slots, so omitted slots stay empty.
        std::map<AttachmentType, api::ResourceLocation> desired, virtualOem;
        auto draftBuilder = api::item::builder::GunItemBuilder::create().setId(*id)
                                .setFireMode(api::item::IGun::getFireMode(factory));
        for (auto const& [slot, attachmentId] : attachments) {
            auto const type = api::item::attachmentTypeFromName(slotName(slot));
            auto const part = api::ResourceLocation::parse(attachmentId);
            if (std::ranges::find(slots, type) == slots.end() || !splitId(attachmentId) || !part ||
                api::DefaultAssets::isEmptyAttachmentId(*part) || !desired.emplace(type, *part).second) return {};
            auto const attachment = api::TimelessAPI::getCommonAttachmentIndex(*part);
            if (!attachment || attachment->id != *part || attachment->type != type) return {};
            if (api::item::IGun::getAttachmentId(factory, type) == *part) virtualOem.emplace(type, *part);
            else draftBuilder.putAttachment(type, *part);
        }
        auto draft = draftBuilder.putAllVirtualAttachment(std::move(virtualOem)).forceBuild();
        if (draft.isNull() || !draft.mUserData || api::item::IGun::getGunId(draft) != *id) return {};
        for (auto const type : slots) {
            // Builder quietly skips an incompatible or missing part. Such a
            // stack is not the declared draft and must never yield a preview.
            auto const it = desired.find(type);
            auto const actual = api::item::IGun::getAttachmentId(draft, type);
            if (it == desired.end() ? actual.has_value() : actual != it->second) return {};
        }

        if (hasUnsafeExclusive(draft, index->getGunData()))
            return {.status = GunPreviewStatus::ExclusiveUnsupported};
        auto const evaluated = bakePreview(draft, *index);
        if (!evaluated) return {};
        auto const baseline = hasUnsafeExclusive(factory, index->getGunData()) ? std::nullopt : bakePreview(factory, *index);
        auto const registered = mods::AttachmentPropertyManager::getModifiers();
        GunStatsPreview out{.status = GunPreviewStatus::Ready};
        out.hasFactoryBaseline = baseline.has_value();
        switch (api::item::IGun::getFireMode(draft)) {
        case api::item::FireMode::AUTO: out.fireMode = "全自动"; break;
        case api::item::FireMode::BURST: out.fireMode = "多连发"; break;
        case api::item::FireMode::SEMI: out.fireMode = "半自动"; break;
        default: break;
        }
        auto const* baseCache = baseline ? &*baseline : nullptr;
        auto const covered = addDiagrams(out, *evaluated, baseCache, registered, index->getGunData(), draft, factory);
        addCacheRows(out, *evaluated, baseCache, registered, index->getGunData(), draft, factory, covered, reserveMultiplier);
        if (out.rows.empty()) return {};
        return out;
    } catch (std::exception const&) {
        return {};
    }
}

std::string ClientTaczGateway::classifyWeaponType(std::string_view gunId) const {
    try {
        auto category = packPresentation("guns", gunId).category;
        for (auto& c : category)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        constexpr std::array<std::string_view, 7> types{"rifle", "smg", "sniper", "mg", "shotgun", "pistol", "rpg"};
        return std::ranges::find(types, category) != types.end() ? category : std::string{};
    } catch (std::exception const&) {
        return {};
    }
}

std::string_view ClientTaczGateway::classifyWeaponIcon(std::string_view gunId) const {
    if (gunId.empty()) return "weapon_melee.png";
    // CommonGunIndexView now copies full GunData. Do not copy it per icon/frame;
    // presentation is optional and already uses a bounded local index cache.
    if (auto const type = classifyWeaponType(gunId); !type.empty()) return iconForCategory(type);
    if (gunId.find("rpg") != std::string_view::npos || gunId.find("m320") != std::string_view::npos ||
        gunId.find("grenade_launcher") != std::string_view::npos)
        return "kill_explosion.png";
    if (gunId.find("knife") != std::string_view::npos || gunId.find("melee") != std::string_view::npos ||
        gunId.ends_with("_sword"))
        return "weapon_melee.png";
    return "weapon_rifle.png";
}

std::string ClientTaczGateway::resolveDisplayName(std::string_view entityId, std::string_view fallbackName) const {
    auto const rawItemLabel = [](std::string_view name) { return name.starts_with("item.tacz:"); };
    if (!fallbackName.empty() && !rawItemLabel(fallbackName)) return std::string(fallbackName);
    try {
        for (auto const* kind : {"guns", "attachments"}) {
            auto name = packPresentation(kind, entityId).name;
            if (!name.empty() && !rawItemLabel(name)) return name;
        }
    } catch (std::exception const&) { /* Missing or malformed optional pack. */ }
    auto const id = splitId(entityId);
    if (!id) return "未知物品";
    auto const slash = id->second.find_last_of('/');
    auto name = slash == std::string::npos ? id->second : id->second.substr(slash + 1);
    bool upper = true;
    for (auto& ch : name) {
        if (ch == '_' || ch == '-') {
            ch = ' ';
            upper = true;
        } else {
            if (upper && ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
            upper = false;
        }
    }
    return name;
}

fs::path ClientTaczGateway::resolveGunTexturePath(std::string_view gunId) const {
    try { return packPresentation("guns", gunId).texture; }
    catch (std::exception const&) { return {}; }
}

fs::path ClientTaczGateway::resolveAttachmentTexturePath(std::string_view attachmentId) const {
    try { return packPresentation("attachments", attachmentId).texture; }
    catch (std::exception const&) { return {}; }
}

void ClientTaczGateway::clearPackCache() {
    auto& p = cache();
    std::lock_guard lock(p.mutex);
    p.scanned = false;
    p.packs.clear();
    p.presentation.clear();
    p.languages.clear();
    p.chartLanguages.reset();
    p.chartTitles.clear();
}

} // namespace gamemod_tacz::client
