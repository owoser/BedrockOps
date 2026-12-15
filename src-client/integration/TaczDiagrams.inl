// SDK scales and deltas enter BO only here; included inside TaczPreview.inl.
struct DiagramLabel {
    std::string_view id, suffix, title, sdkUnit, zhUnit;
    int precision;
    double displayMultiplier = 1.;
};
constexpr std::array nativeLabels{
    DiagramLabel{Properties::ADS_TIME.name, "ads", "开镜时间", "s", " 秒", 2},
    DiagramLabel{Properties::AMMO_SPEED.name, "ammo_speed", "弹速", "m/s", " 米/秒", 0},
    DiagramLabel{Properties::ARMOR_IGNORE.name, "armor_ignore", "穿甲倍率", "%", "%", 1, 100.},
    DiagramLabel{Properties::DAMAGE.name, "damage", "伤害", "", "", 2},
    DiagramLabel{Properties::EFFECTIVE_RANGE.name, "effective_range", "优势射程", "m", " 米", 1},
    DiagramLabel{Properties::HEADSHOT_MULTIPLIER.name, "head_shot", "爆头倍率", "", "", 2},
    DiagramLabel{Properties::INACCURACY.name, "hipfire_inaccuracy", "腰际射击扩散", "", "", 2},
    DiagramLabel{Properties::INACCURACY.name, "sneak_inaccuracy", "潜行射击扩散", "", "", 2},
    DiagramLabel{Properties::INACCURACY.name, "lie_inaccuracy", "趴伏射击扩散", "", "", 2},
    DiagramLabel{Properties::INACCURACY.name, "aim_inaccuracy", "瞄准精度", "%", "%", 1, 100.},
    DiagramLabel{Properties::KNOCKBACK.name, "knockback", "击退", "", "", 2},
    DiagramLabel{Properties::PIERCE.name, "pierce", "穿透力", "", "", 0},
    DiagramLabel{Properties::RECOIL.name, "pitch", "垂直后坐力", "", "", 2},
    DiagramLabel{Properties::RECOIL.name, "yaw", "水平后坐力", "", "", 2},
    DiagramLabel{Properties::ROUNDS_PER_MINUTE.name, "rpm", "射速", "rpm", " 发/分", 0},
    DiagramLabel{Properties::WEIGHT.name, "weight", "重量", "kg", " 千克", 2},
};

bool chartValueAvailable(DiagramLabel const* known, Cache const& c, GunData const& data) {
    if (!known) return true;
    if (c.custom.contains(std::string(known->id))) return false;
    auto const key = known->suffix;
    if (key == "damage") return !c.damage.empty() && presentable(c.damage.front().damage);
    if (key == "effective_range") return presentable(c.effectiveRange);
    if (key == "pitch") return !data.recoil.pitch.empty();
    if (key == "yaw") return !data.recoil.yaw.empty();
    if (key == "ammo_speed") return presentable(c.ammoSpeed);
    if (key == "pierce") return c.pierce != std::numeric_limits<int>::min();
    if (key == "rpm") return c.rpm != std::numeric_limits<int>::min();
    if (known->id == Properties::INACCURACY.name) {
        using Type = api::resource::InaccuracyType;
        auto const pose = key == "hipfire_inaccuracy" ? Type::STAND : key == "sneak_inaccuracy" ? Type::SNEAK
                        : key == "lie_inaccuracy" ? Type::LIE : Type::AIM;
        auto const it = c.inaccuracy.find(pose);
        return it != c.inaccuracy.end() && presentable(it->second);
    }
    return true;
}

std::string chartValue(mods::DiagramsData const& row, DiagramLabel const* known) {
    // SDK defaultString is the formatted CURRENT value, minus its change suffix.
    auto value = plainChartText(row.defaultString);
    if (!known || value.empty()) return value;
    if (!value.ends_with(known->sdkUnit)) return {};
    auto numeric = std::string_view(value).substr(0, value.size() - known->sdkUnit.size());
    bool const multiplier = known->suffix == "head_shot" && numeric.starts_with('x');
    if (multiplier) numeric.remove_prefix(1);
    double parsed = 0.;
    auto const end = numeric.data() + numeric.size();
    auto const result = std::from_chars(numeric.data(), end, parsed, std::chars_format::fixed);
    if (result.ec != std::errc{} || result.ptr != end || !presentable(parsed)) return {};
    if (multiplier) value.replace(0, 1, "×");
    if (!known->sdkUnit.empty()) value.replace(value.size() - known->sdkUnit.size(), known->sdkUnit.size(), known->zhUnit);
    return value;
}

std::string chartDifference(mods::DiagramsData const& row, mods::DiagramsData const& factory,
                            DiagramLabel const* known, double delta) {
    // Retain the native display-unit conversion and rounding when it describes
    // this exact comparison. Otherwise use the SDK's signed, unrounded delta.
    if (factory.modifier == 0.) {
        auto const source = plainChartText(delta > 0. ? row.positivelyString : row.negativeString);
        auto const plain = plainChartText(row.defaultString);
        if (!plain.empty() && source.starts_with(plain)) {
            std::string_view tail{source};
            tail.remove_prefix(plain.size());
            while (tail.starts_with(' ')) tail.remove_prefix(1);
            if (tail.size() > 3 && tail.front() == '(' && tail.back() == ')') {
                tail.remove_prefix(1);
                tail.remove_suffix(1);
                if (tail.front() == (delta > 0. ? '+' : '-') && tail[1] >= '0' && tail[1] <= '9' &&
                    tail.find_first_of("()") == std::string_view::npos &&
                    tail.find_first_of("123456789") != std::string_view::npos) return std::string(tail);
            }
        }
    }
    auto const displayed = delta * (known ? known->displayMultiplier : 1.);
    if (!known || std::abs(displayed) < .5 / std::pow(10., known->precision)) return std::format("{:+.4g}", displayed);
    return std::format("{:+.{}f}", displayed, known->precision);
}

struct ChartCandidate {
    mods::DiagramsData const* data = nullptr;
    bool ambiguous = false;
};
using ChartIndex = std::map<std::string, ChartCandidate, std::less<>>;

// Index without sorting the rendering order. Repeats within one modifier are
// comparable only when the actual returned rows are identical.
ChartIndex chartIndex(std::vector<mods::DiagramsData> const& values, std::size_t count) {
    ChartIndex result;
    for (std::size_t i = 0; i < count; ++i) {
        auto const& d = values[i];
        auto const key = plainChartText(d.titleKey);
        if (key.empty()) continue;
        auto const [it, added] = result.try_emplace(key, ChartCandidate{&d});
        if (!added) {
            auto const& first = *it->second.data;
            it->second.ambiguous |= first.defaultPercent != d.defaultPercent || first.modifierPercent != d.modifierPercent ||
                first.modifier != d.modifier || first.positivelyBetter != d.positivelyBetter ||
                first.defaultString != d.defaultString || first.positivelyString != d.positivelyString ||
                first.negativeString != d.negativeString || first.titleKey != d.titleKey;
        }
    }
    return result;
}

bool hasChartNumbers(mods::DiagramsData const& d) {
    return std::isfinite(d.defaultPercent) && std::isfinite(d.modifierPercent) && presentable(d.modifier);
}

double chartPosition(mods::DiagramsData const& chart) {
    auto const base = std::clamp(chart.defaultPercent, 0., 1.);
    return std::clamp(base + (chart.modifier != 0. ? chart.modifierPercent : 0.), 0., 1.);
}

std::set<std::string_view> addDiagrams(GunStatsPreview& out, Cache const& evaluated, Cache const* baseline,
                                      Modifiers const& registered, GunData const& data,
                                      ItemStack const& current, ItemStack const& factory) {
    // The built-ins measure from bare gun data; comparing two SDK projections
    // preserves the factory stack's actual OEM parts with no guessed scale.
    // Fixed native lines (capacity/sprint) aren't returned by these callbacks.
    constexpr std::string_view prefix = "gui.tacz.gun_refit.property_diagrams.";
    std::set<std::string_view> covered;
    std::size_t inspected = 0, callbacks = 0;
    for (auto const& [id, modifier] : registered) {
        if (!modifier) continue;
        if (++callbacks > maxChartRows || inspected >= maxChartRows) { out.diagramsOmitted = true; break; }
        try {
            auto const rows = modifier->getPropertyDiagramsData(current, data, evaluated);
            if (rows.empty()) continue;
            auto const count = std::min(rows.size(), maxChartRows - inspected);
            inspected += count;
            out.diagramsOmitted |= count != rows.size();
            auto const byKey = chartIndex(rows, count);
            std::vector<mods::DiagramsData> factoryRows;
            if (baseline) {
                try { factoryRows = modifier->getPropertyDiagramsData(factory, data, *baseline); }
                catch (...) { out.diagramsOmitted = true; }
            }
            // Truncation cannot establish uniqueness of a comparison key.
            auto const baseByKey = factoryRows.size() <= maxChartRows ? chartIndex(factoryRows, factoryRows.size()) : ChartIndex{};
            for (std::size_t i = 0; i < count; ++i) {
                auto const& d = rows[i];
                auto const key = plainChartText(d.titleKey);
                auto const unique = byKey.find(key);
                if (unique == byKey.end()) { out.diagramsOmitted = true; continue; }
                if (unique->second.data != &d) continue;
                auto const suffix = key.starts_with(prefix) ? std::string_view(key).substr(prefix.size()) : std::string_view{};
                auto const label = std::ranges::find_if(nativeLabels, [&](auto const& n) { return n.id == id && n.suffix == suffix; });
                auto const* known = label != nativeLabels.end() ? &*label : nullptr;
                auto value = chartValue(d, known);
                if (value.empty() || !chartValueAvailable(known, evaluated, data)) { out.diagramsOmitted = true; continue; }
                if (unique->second.ambiguous || count != rows.size()) { out.diagramsOmitted = true; continue; }
                GunStatRow row{Group::Diagrams, known ? std::string(known->title) : diagramTitle(key), std::move(value)};
                if (!known) row.source = plainChartText(id);
                auto const base = baseByKey.find(key);
                if (baseline && base != baseByKey.end() && !base->second.ambiguous &&
                    chartValueAvailable(known, *baseline, data)) {
                    auto const& b = *base->second.data;
                    row.factoryValue = chartValue(b, known);
                    if (!row.factoryValue.empty() && hasChartNumbers(d) && hasChartNumbers(b) &&
                        d.defaultPercent == b.defaultPercent && d.positivelyBetter == b.positivelyBetter) {
                        auto const delta = d.modifier - b.modifier;
                        row.changed = delta != 0.;
                        row.trend = compare(delta, d.positivelyBetter);
                        if (row.changed) row.difference = chartDifference(d, b, known, delta);
                        auto const from = static_cast<float>(chartPosition(b));
                        row.diagram = std::pair{from, row.changed ? static_cast<float>(chartPosition(d)) : from};
                    } else {
                        row.changed = !row.factoryValue.empty() && row.value != row.factoryValue;
                    }
                }
                if (known) covered.insert(known->suffix);
                out.rows.push_back(std::move(row));
            }
        } catch (...) {
            // One custom callback or optional language asset must not hide other rows.
            out.diagramsOmitted = true;
        }
    }
    return covered;
}
