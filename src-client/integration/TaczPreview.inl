// Included only inside ClientTaczGateway.cpp's private namespace.
namespace mods = api::modifier;
using Group = GunStatGroup;
using Trend = GunStatTrend;
using Cache = mods::AttachmentCacheProperty;
using Properties = api::GunProperties;
using GunData = api::resource::GunData;

constexpr std::size_t maxChartRows = 128;
constexpr std::size_t maxDamageRows = 24;

// TaCZ renders Minecraft style sequences in native charts. BO applies its own
// tint and must never pass styling, controls, malformed UTF-8 or bidi overrides
// through to the game font. Keep whole characters and bound all rendered text.
std::string plainChartText(std::string_view input) {
    constexpr std::size_t maxBytes = 192;
    std::string out;
    for (std::size_t i = 0; i < input.size() && i < maxBytes;) {
        auto const c = static_cast<unsigned char>(input[i]);
        if (input.substr(i).starts_with("§")) {
            i += 2;
            if (i < input.size() && std::string_view("0123456789abcdefklmnorABCDEFKLMNOR").contains(input[i])) ++i;
            continue;
        }
        auto const size = c < 0x80 ? 1u : c >= 0xc2 && c <= 0xdf ? 2u :
                          c >= 0xe0 && c <= 0xef ? 3u : c >= 0xf0 && c <= 0xf4 ? 4u : 0u;
        if (size == 0 || i + size > input.size()) return {};
        if (i + size > maxBytes) break;
        unsigned cp = size == 1 ? c : c & (0x7fu >> size);
        for (unsigned k = 1; k < size; ++k) {
            auto const next = static_cast<unsigned char>(input[i + k]);
            if ((next & 0xc0u) != 0x80u) return {};
            cp = (cp << 6) | (next & 0x3fu);
        }
        if ((size == 3 && cp < 0x800) || (size == 4 && cp < 0x10000) || cp > 0x10ffff ||
            (cp >= 0xd800 && cp <= 0xdfff)) return {};
        if (cp >= 0x20 && !(cp >= 0x7f && cp <= 0x9f) && cp != 0x061c && cp != 0x200e && cp != 0x200f &&
            !(cp >= 0x2028 && cp <= 0x202e) && !(cp >= 0x2066 && cp <= 0x2069) && cp != 0xfeff)
            out.append(input.substr(i, size));
        i += size;
    }
    auto const first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    return out.substr(first, out.find_last_not_of(' ') - first + 1);
}

std::string diagramTitle(std::string const& key) {
    // Match TaCZ's pack-language behavior for extension chart labels where an
    // extracted local dictionary is available. Do not use titleKey as a path.
    auto& storage = cache();
    std::lock_guard lock(storage.mutex);
    scanPacks(storage);
    if (auto const found = storage.chartTitles.find(key); found != storage.chartTitles.end()) return found->second;
    if (!storage.chartLanguages) {
        auto& sources = storage.chartLanguages.emplace();
        for (auto const& pack : storage.packs) {
            std::vector<fs::path> namespaces;
            std::error_code ec;
            std::size_t visited = 0;
            for (fs::directory_iterator i(pack / "assets", fs::directory_options::skip_permission_denied, ec), end;
                 !ec && i != end && ++visited <= 128 && namespaces.size() < 32; i.increment(ec)) {
                std::error_code statusError;
                if (i->is_directory(statusError) && !i->is_symlink(statusError)) namespaces.push_back(i->path().filename());
            }
            std::ranges::sort(namespaces);
            for (auto const& ns : namespaces) {
                if (sources.size() >= 128) break;
                auto const utf8 = ns.generic_u8string();
                std::string const name(utf8.begin(), utf8.end());
                if (auto const parsed = splitId(name); parsed && parsed->second == name && !name.contains('/'))
                    sources.emplace_back(pack, name);
            }
            if (sources.size() >= 128) break;
        }
    }
    auto title = key;
    for (auto const& [pack, ns] : *storage.chartLanguages) {
        auto name = plainChartText(presentationName(storage, pack, ns, key, false));
        if (!name.empty()) { title = std::move(name); break; }
    }
    if (storage.chartTitles.size() < 1024) storage.chartTitles.emplace(key, title);
    return title;
}

bool presentable(double v) { return std::isfinite(v) && std::abs(v) <= 1e7; }
Trend compare(double delta, bool higherBetter) {
    return delta == 0.0 ? Trend::Neutral : (delta > 0.0) == higherBetter ? Trend::Better : Trend::Worse;
}

void addNumber(GunStatsPreview& out, Group group, std::string label, double v, std::string_view unit,
               int precision, bool higherBetter, std::optional<double> baseline = std::nullopt) {
    if (!presentable(v)) return;
    auto formatValue = [=](double value) {
        if (std::abs(value) < .5 / std::pow(10., precision)) value = 0.;
        return std::format("{:.{}f}{}", value, precision, unit);
    };
    GunStatRow row{group, std::move(label), formatValue(v)};
    if (baseline && presentable(*baseline)) {
        row.factoryValue = formatValue(*baseline);
        if (row.factoryValue != row.value) {
            auto const delta = v - *baseline;
            row.changed = true;
            row.trend = compare(delta, higherBetter);
            // A change crossing a display rounding boundary can be smaller
            // than one unit of the last digit. Do not claim a signed zero.
            if (std::abs(delta) >= .5 / std::pow(10., precision))
                row.difference = std::format("{:+.{}f}", delta, precision);
        }
    }
    out.rows.push_back(std::move(row));
}

void addChoice(GunStatsPreview& out, Group group, std::string label, std::string value,
               std::string_view baseline = {}) {
    GunStatRow row{group, std::move(label), std::move(value)};
    row.factoryValue = baseline;
    row.changed = !baseline.empty() && baseline != row.value;
    out.rows.push_back(std::move(row));
}

bool hasUnsafeExclusive(ItemStack const& stack, GunData const& data) {
    auto const& exclusive = data.getExclusiveAttachments();
    // beta.3's exclusive-attachment collector moves a local owning JSON
    // wrapper into a vector but leaves its self-pointer referencing the local.
    // Do not enter that path until upstream fixes it. Keep the actual draft
    // intact rather than silently evaluating it without an installed part.
    if (!exclusive.empty()) {
        for (auto const slot : slots) {
            auto const part = api::item::IGun::getAttachmentId(stack, slot);
            if (!part) continue;
            auto const found = exclusive.find(*part);
            if (found != exclusive.end() && (!found->second.rawJson.empty() ||
                found->second.weight != 0.f || found->second.extendedMagLevel != 0)) return true;
        }
    }
    return false;
}

// Check the same public SDK decoder used by the first line of eval(). Its
// void early return does not reset old fields. Never reuse an SDK cache and
// never convert its constructor defaults into a successfully evaluated row.
std::optional<Cache> bakePreview(ItemStack const& stack, api::CommonGunIndexView const& index) {
    if (stack.isNull() || !stack.mUserData || api::item::IGun::getGunId(stack) != index.id) return std::nullopt;
    Cache value;
    auto const unset = std::numeric_limits<float>::quiet_NaN();
    value.ads = value.ammoSpeed = value.armorIgnore = value.effectiveRange = value.headShot = unset;
    value.knockback = value.weight = unset;
    value.moveSpeed = {unset, unset, unset};
    value.rpm = value.pierce = value.silence.first = std::numeric_limits<int>::min();
    value.eval(stack, index.getGunData());
    if (std::isnan(value.ads) && std::isnan(value.ammoSpeed) && value.rpm == std::numeric_limits<int>::min() &&
        value.inaccuracy.empty() && value.damage.empty() && value.custom.empty()) return std::nullopt;
    return value;
}

using Modifiers = std::vector<std::pair<std::string, std::shared_ptr<mods::IAttachmentModifierBase>>>;

bool hasProperty(Cache const& value, Modifiers const& registered, std::string_view key) {
    // A replacement may supply another cache type under a built-in id. The
    // SDK puts type mismatches in custom instead of writing the built-in field.
    return !value.custom.contains(std::string(key)) &&
           std::ranges::any_of(registered, [key](auto const& p) { return p.second && p.first == key; });
}

void addCacheRows(GunStatsPreview& out, Cache const& c, Cache const* b, Modifiers const& registered,
                  GunData const& data, ItemStack const& current, ItemStack const& factory,
                  std::set<std::string_view> const& covered, int reserveMultiplier) {
    auto const lacksChart = [&](std::string_view key) { return !covered.contains(key); };
    auto const has = [&](std::string_view key) { return hasProperty(c, registered, key); };
    auto const baseHas = [&](std::string_view key) { return b && hasProperty(*b, registered, key); };
    auto const field = [&](auto key, Group group, std::string label, std::string_view unit, int precision,
                           bool higher, auto convert) {
        if (!has(key.name)) return;
        addNumber(out, group, std::move(label), convert(c.getCache(key)), unit, precision, higher,
                  baseHas(key.name) ? std::optional<double>{convert(b->getCache(key))} : std::nullopt);
    };
    auto const identity = [](double v) { return v; };
    auto const nonnegative = [](double v) { return std::isfinite(v) && v >= 0. ? v : std::numeric_limits<double>::quiet_NaN(); };
    auto const ratio = [](double v) { return std::isfinite(v) ? std::clamp(v, 0., 1.) * 100. : v; };
    auto const floorZero = [](double v) { return std::isfinite(v) ? std::max(v, 0.) : v; };
    auto const excludeUnset = [](int v, int low, int high) -> double {
        return v == std::numeric_limits<int>::min() ? std::numeric_limits<double>::quiet_NaN() : std::clamp(v, low, high);
    };
    auto const count = [&](int v) { return excludeUnset(v, 1, std::numeric_limits<int>::max()); };
    auto const range = [&](double v) {
        // Upstream uses float(INT_MAX) when no finite range is specified.
        return v < static_cast<float>(std::numeric_limits<int>::max()) ? nonnegative(v) :
                                                                       std::numeric_limits<double>::quiet_NaN();
    };
    if (has(Properties::DAMAGE.name)) {
        std::set<float> seen;
        bool first = true;
        for (auto const& row : c.damage) {
            if (!std::isfinite(row.distance) || row.distance < 0.f || !presentable(row.damage) || row.damage < 0.f ||
                !seen.insert(row.distance).second) continue;
            auto const label = row.distance == static_cast<float>(std::numeric_limits<int>::max())
                ? (first ? "伤害" : "其余距离伤害")
                : presentable(row.distance) ? std::format("伤害 ≤ {:.1f} 格", row.distance) : std::string{};
            if (label.empty()) continue;
            std::optional<double> base;
            if (baseHas(Properties::DAMAGE.name)) {
                auto const it = std::ranges::find(b->damage, row.distance, &api::resource::DistanceDamagePair::distance);
                if (it != b->damage.end() && it->damage >= 0.f) base = it->damage;
            }
            if (!first || lacksChart("damage")) addNumber(out, Group::Ballistics, label, row.damage, "", 2, true, base);
            first = false;
            if (seen.size() >= maxDamageRows) {
                if (c.damage.size() > maxDamageRows) addChoice(out, Group::Ballistics, "伤害分段", "还有更多分段未显示");
                break;
            }
        }
    }
    if (lacksChart("effective_range")) field(Properties::EFFECTIVE_RANGE, Group::Ballistics, "优势射程", " 米", 1, true, range);
    if (lacksChart("armor_ignore")) field(Properties::ARMOR_IGNORE, Group::Ballistics, "穿甲倍率", "%", 1, true, ratio);
    if (lacksChart("head_shot")) field(Properties::HEADSHOT_MULTIPLIER, Group::Ballistics, "爆头倍率", " 倍", 2, true, floorZero);
    if (lacksChart("knockback")) field(Properties::KNOCKBACK, Group::Ballistics, "击退", "", 2, true, floorZero);
    if (lacksChart("pierce")) field(Properties::PIERCE, Group::Ballistics, "穿透力", "", 0, true, count);

    if (lacksChart("rpm"))
        field(Properties::ROUNDS_PER_MINUTE, Group::Handling, "射速", " 发/分", 0, true,
              [&](int v) { return excludeUnset(v, 1, 1200); });
    auto const capacity = api::item::IGun::getMaxAmmoCount(current);
    auto const factoryCapacity = b ? api::item::IGun::getMaxAmmoCount(factory) : 0;
    if (data.reloadData.type == api::resource::FeedType::INVENTORY)
        addChoice(out, Group::Handling, "供弹方式", "背包直读");
    else if (capacity > 0) {
        addNumber(out, Group::Handling, "弹匣容量", capacity, " 发", 0, true,
                  factoryCapacity > 0 ? std::optional<double>{factoryCapacity} : std::nullopt);
        auto reserve = [reserveMultiplier](int rounds) {
            return std::min<double>(static_cast<double>(rounds) * reserveMultiplier, std::numeric_limits<int>::max());
        };
        addNumber(out, Group::Handling, "初始备弹", reserve(capacity), " 发", 0, true,
                  factoryCapacity > 0 ? std::optional<double>{reserve(factoryCapacity)} : std::nullopt);
    }
    if (lacksChart("ads")) field(Properties::ADS_TIME, Group::Handling, "开镜时间", " 秒", 2, false, nonnegative);
    addNumber(out, Group::Handling, "跑射延迟", nonnegative(data.sprintTime), " 秒", 2, false);
    if (lacksChart("weight")) field(Properties::WEIGHT, Group::Handling, "重量", " 千克", 2, false, identity);
    if (has(Properties::SILENCE.name) && c.silence.first >= 0) {
        auto const hasBase = baseHas(Properties::SILENCE.name) && b->silence.first >= 0;
        addNumber(out, Group::Handling, "声音传播", c.silence.first, " 格", 0, false,
                  hasBase ? std::optional<double>{b->silence.first} : std::nullopt);
        addChoice(out, Group::Handling, "消音音效", c.silence.second ? "开启" : "关闭",
                  hasBase ? (b->silence.second ? "开启" : "关闭") : "");
    }

    if (has(Properties::RECOIL.name)) {
        auto const calc = [](auto const& p) -> double { return p.eval(p.getDefaultValue()); };
        auto const hasBase = baseHas(Properties::RECOIL.name);
        if (lacksChart("pitch") && !data.recoil.pitch.empty())
            addNumber(out, Group::Recoil, "俯仰（首帧）", nonnegative(calc(c.recoil.left())), "", 2, false,
                      hasBase ? std::optional<double>{nonnegative(calc(b->recoil.left()))} : std::nullopt);
        if (lacksChart("yaw") && !data.recoil.yaw.empty())
            addNumber(out, Group::Recoil, "偏航（首帧）", nonnegative(calc(c.recoil.right())), "", 2, false,
                      hasBase ? std::optional<double>{nonnegative(calc(b->recoil.right()))} : std::nullopt);
    }
    if (has(Properties::INACCURACY.name)) {
        using Type = api::resource::InaccuracyType;
        constexpr std::array poses{std::pair{Type::STAND, "站立"}, std::pair{Type::MOVE, "移动"},
            std::pair{Type::SNEAK, "潜行"}, std::pair{Type::LIE, "趴下"}, std::pair{Type::AIM, "瞄准"}};
        for (auto const& [pose, title] : poses) {
            auto const key = pose == Type::STAND ? "hipfire_inaccuracy" : pose == Type::SNEAK ? "sneak_inaccuracy"
                            : pose == Type::LIE ? "lie_inaccuracy" : pose == Type::AIM ? "aim_inaccuracy" : "";
            if (!lacksChart(key)) continue;
            auto const it = c.inaccuracy.find(pose);
            if (it == c.inaccuracy.end()) continue;
            std::optional<double> base;
            if (baseHas(Properties::INACCURACY.name)) {
                auto const old = b->inaccuracy.find(pose);
                if (old != b->inaccuracy.end()) base = nonnegative(old->second);
            }
            addNumber(out, Group::Spread, title, nonnegative(it->second), "°", 2, false, base);
        }
    }
    // These are additive components from TaCZ, not the player's measured
    // speed; the native movement system also applies other situational terms.
    auto const move = [&](std::string label, float api::resource::MoveSpeed::*value) {
        if (has(Properties::MOVE_SPEED.name))
            addNumber(out, Group::Movement, std::move(label), c.moveSpeed.*value * 100., "%", 1, true,
                      baseHas(Properties::MOVE_SPEED.name) ? std::optional<double>{b->moveSpeed.*value * 100.} : std::nullopt);
    };
    move("持枪", &api::resource::MoveSpeed::baseMultiplier);
    move("瞄准额外", &api::resource::MoveSpeed::aimMultiplier);
    move("换弹额外", &api::resource::MoveSpeed::reloadMultiplier);

    if (has(Properties::EXPLOSION.name) && c.explosion.explode) {
        auto const hasBase = baseHas(Properties::EXPLOSION.name) && b->explosion.explode;
        addNumber(out, Group::Effects, "爆炸半径", nonnegative(c.explosion.radius), " 格", 2, true,
                  hasBase ? std::optional<double>{nonnegative(b->explosion.radius)} : std::nullopt);
        addNumber(out, Group::Effects, "爆炸伤害", nonnegative(c.explosion.damage), "", 2, true,
                  hasBase ? std::optional<double>{nonnegative(b->explosion.damage)} : std::nullopt);
        addNumber(out, Group::Effects, "未命中引爆延迟", nonnegative(c.explosion.delay), " 秒", 2, false,
                  hasBase ? std::optional<double>{nonnegative(b->explosion.delay)} : std::nullopt);
    } else if (has(Properties::EXPLOSION.name) && baseHas(Properties::EXPLOSION.name) && b->explosion.explode) {
        addChoice(out, Group::Effects, "爆炸", "关闭", "开启");
    }
    if (has(Properties::IGNITE.name)) {
        auto const effect = [&](bool api::resource::Ignite::*member, std::string label) {
            auto const had = baseHas(Properties::IGNITE.name) && b->ignite.*member;
            if (c.ignite.*member || had)
                addChoice(out, Group::Effects, std::move(label), c.ignite.*member ? "是" : "否",
                          baseHas(Properties::IGNITE.name) ? (had ? "是" : "否") : "");
        };
        effect(&api::resource::Ignite::igniteEntity, "点燃实体");
        effect(&api::resource::Ignite::igniteBlock, "点燃方块");
    }
    if (has(Properties::RECOIL_PUSH.name) && c.recoilPush) {
        auto const* bp = baseHas(Properties::RECOIL_PUSH.name) && b->recoilPush ? &*b->recoilPush : nullptr;
        auto const push = [&](std::string label, double v, double bv) {
            addNumber(out, Group::Effects, std::move(label), nonnegative(v), "", 2, false,
                      bp ? std::optional<double>{nonnegative(bv)} : std::nullopt);
        };
        auto const& p = *c.recoilPush;
        push("后推 · 地面", p.groundStrength, bp ? bp->groundStrength : 0.);
        push("后推 · 空中", p.airStrength, bp ? bp->airStrength : 0.);
        if (p.sneakStrength || (bp && bp->sneakStrength))
            push("后推 · 潜行", p.sneakStrength.value_or(p.groundStrength), bp ? bp->sneakStrength.value_or(bp->groundStrength) : 0.);
        if (p.crawlStrength || (bp && bp->crawlStrength))
            push("后推 · 趴下", p.crawlStrength.value_or(p.groundStrength), bp ? bp->crawlStrength.value_or(bp->groundStrength) : 0.);
        if (p.perProjectile)
            addNumber(out, Group::Effects, "后推 · 每弹丸", nonnegative(p.projectileMultiplier), "×", 2, false,
                      bp && bp->perProjectile ? std::optional<double>{nonnegative(bp->projectileMultiplier)} : std::nullopt);
    }
}

#include "TaczDiagrams.inl"
