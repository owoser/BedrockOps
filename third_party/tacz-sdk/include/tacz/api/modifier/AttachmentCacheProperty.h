#pragma once

#include <any>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "tacz/api/GunProperties.h"
#include "tacz/api/Macro.h"
#include "tacz/api/modifier/ParameterizedCachePair.h"
#include "tacz/api/resource/GunData.h"

class ItemStackBase;

namespace tacz::api::modifier {

using resource::DistanceDamagePair;
using resource::ExplosionData;
using resource::GunRecoilPushData;
using resource::Ignite;
using resource::InaccuracyType;
using resource::MoveSpeed;

/// 配件属性缓存：枪械套用所有已装配件修改器后的属性集合。
/// 可通过 `AttachmentCacheProperty::eval(gunItem, gunData)` 无副作用地离线求值，
/// 或由 `AttachmentPropertyManager::postChangeEvent` 构建并存入射手的 `IGunOperator::getCacheProperty()`。
/// 内置的 17 项属性既可直接访问强类型字段，也可通过 Java 风格的 `getCache(GunProperties::XXX)` / `setCache(...)`
/// 或 `getCache<T>(id)` / `setCache<T>(id, value)` 统一读写；自定义修改器存入 `custom`。
/// 存储的是原始缓存值，与 Java 完全一样不做钳值：钳值（穿甲 0..1、爆头 >= 0、击退 >= 0、穿透 >= 1、射速 1..1200）
/// 由读取方负责。
/// 对应 Java：com.tacz.guns.resource.modifier.AttachmentCacheProperty
class AttachmentCacheProperty {
public:
    /// 瞄准（开镜）时间，秒。
    float                                     ads = 0.2f;            // "ads"
    /// 子弹速度（枪包原值，已含射击模式调整）。
    float                                     ammoSpeed = 0.0f;      // "ammo_speed"
    /// 穿甲比例，读取方钳到 0..1；已乘服务端同步配置的穿甲倍率。
    float                                     armorIgnore = 0.0f;    // "armor_ignore"
    /// 按距离分段的伤害表（已乘服务端同步配置的伤害倍率）。
    std::vector<DistanceDamagePair>           damage;                // "damage"
    /// 有效射程（格）。
    float                                     effectiveRange = 0.0f; // "effective_range"
    /// 爆炸数据；配件提供时覆盖或修改枪械自身的数据。
    ExplosionData                             explosion;             // "explosion"
    /// 爆头倍率，读取方钳到 >= 0；已乘服务端同步配置的爆头倍率。
    float                                     headShot = 0.0f;       // "head_shot"
    /// 点燃数据。
    Ignite                                    ignite;                // "ignite"
    /// 各姿态的扩散值，每个 `InaccuracyType` 都有一项。
    std::map<InaccuracyType, float>           inaccuracy;            // "inaccuracy"
    /// 子弹击退强度，读取方钳到 >= 0。
    float                                     knockback = 0.0f;      // "knockback"
    /// 穿透数量，读取方钳到 >= 1。
    int                                       pierce = 1;            // "pierce"
    /// 后坐推力；`nullopt` 表示枪械和配件都没有该数据（不推）。
    std::optional<GunRecoilPushData>          recoilPush;            // "recoil_push"
    /// 镜头后坐的参数化缓存（左为俯仰 pitch、右为偏航 yaw）。默认值为后坐关键帧首帧的最大幅度，
    /// 读取方对每个关键帧值调用 `eval` 求出修正后的后坐。
    ParameterizedCachePair<float, float>      recoil;                // "recoil" (pitch, yaw)
    /// 射速（发/分钟），读取方钳到 1..1200。
    int                                       rpm = 300;             // "rpm"
    /// 消音：first 为枪声传播距离（格），second 为是否使用消音枪声。
    std::pair<int, bool>                      silence{64, false};    // "silence" (distance, use silence sound)
    /// 配件重量修正（kg）。
    float                                     weight = 0.0f;         // "weight_modifier"
    /// 移速修正。
    MoveSpeed                                 moveSpeed;             // "movement_speed"
    /// 已注册的自定义修改器缓存，键为修改器 id，值的类型为该修改器的缓存类型 `K`。
    std::unordered_map<std::string, std::any> custom;

    /// 对应 Java `AttachmentCacheProperty.eval(ItemStack gunItem, GunData gunData)`：
    /// 无副作用地按 `AttachmentPropertyManager` 中已注册的全部修改器（17 个内置 + 自定义修改器）对 `gunItem` 与 `gunData` 求值并写入当前对象。
    /// 不发布 `AttachmentPropertyEvent`、不运行枪械 Lua 脚本、不修改任何射手的缓存。
    /// 倍率配置自动对齐 Java `SyncConfig`（客户端连服使用服务器同步倍率，单人/服务端使用服务端配置）。
    TACZ_API void eval(ItemStackBase const& gunItem, resource::GunData const& gunData);

    /// 按字符串键以类型 `T` 读取缓存（同时支持 17 项内置属性键与自定义修改器键）；不存在或类型不匹配时返回 `nullptr`。
    /// 对应 Java `AttachmentCacheProperty.getCache(String id)`。
    template <class T>
    [[nodiscard]] T const* getCache(std::string_view id) const {
        if constexpr (std::is_same_v<T, float>) {
            if (id == GunProperties::ADS_TIME.name) return &ads;
            if (id == GunProperties::AMMO_SPEED.name) return &ammoSpeed;
            if (id == GunProperties::ARMOR_IGNORE.name) return &armorIgnore;
            if (id == GunProperties::EFFECTIVE_RANGE.name) return &effectiveRange;
            if (id == GunProperties::HEADSHOT_MULTIPLIER.name) return &headShot;
            if (id == GunProperties::KNOCKBACK.name) return &knockback;
            if (id == GunProperties::WEIGHT.name) return &weight;
        } else if constexpr (std::is_same_v<T, int>) {
            if (id == GunProperties::PIERCE.name) return &pierce;
            if (id == GunProperties::ROUNDS_PER_MINUTE.name) return &rpm;
        } else if constexpr (std::is_same_v<T, std::vector<DistanceDamagePair>>) {
            if (id == GunProperties::DAMAGE.name) return &damage;
        } else if constexpr (std::is_same_v<T, ExplosionData>) {
            if (id == GunProperties::EXPLOSION.name) return &explosion;
        } else if constexpr (std::is_same_v<T, Ignite>) {
            if (id == GunProperties::IGNITE.name) return &ignite;
        } else if constexpr (std::is_same_v<T, std::map<InaccuracyType, float>>) {
            if (id == GunProperties::INACCURACY.name) return &inaccuracy;
        } else if constexpr (std::is_same_v<T, std::optional<GunRecoilPushData>>) {
            if (id == GunProperties::RECOIL_PUSH.name) return &recoilPush;
        } else if constexpr (std::is_same_v<T, ParameterizedCachePair<float, float>>) {
            if (id == GunProperties::RECOIL.name) return &recoil;
        } else if constexpr (std::is_same_v<T, std::pair<int, bool>>) {
            if (id == GunProperties::SILENCE.name) return &silence;
        } else if constexpr (std::is_same_v<T, MoveSpeed>) {
            if (id == GunProperties::MOVE_SPEED.name) return &moveSpeed;
        }
        return getCustomCache<T>(id);
    }

    /// 同上，可修改的版本。
    template <class T>
    [[nodiscard]] T* getCache(std::string_view id) {
        return const_cast<T*>(static_cast<AttachmentCacheProperty const*>(this)->getCache<T>(id));
    }

    /// 按强类型 `GunProperty<T>` 读取缓存（对应 Java `AttachmentCacheProperty.getCache(GunProperty<T>)`）。
    /// 对 17 项 `GunProperties::*` 始终命中对应字段；对未写入或类型不匹配的自定义键抛出 `std::out_of_range`。
    template <class T>
    [[nodiscard]] T const& getCache(GunProperty<T> const& key) const {
        if (auto const* ptr = getCache<T>(key.name)) return *ptr;
        throw std::out_of_range("AttachmentCacheProperty: missing or mismatched key");
    }

    /// 同上，可修改的版本。
    template <class T>
    [[nodiscard]] T& getCache(GunProperty<T> const& key) {
        if (auto* ptr = getCache<T>(key.name)) return *ptr;
        throw std::out_of_range("AttachmentCacheProperty: missing or mismatched key");
    }

    /// 按字符串键写入缓存（匹配内置键且类型一致时写入对应字段，否则写入 `custom`）。
    template <class T>
    void setCache(std::string_view id, T value) {
        if constexpr (std::is_same_v<T, float>) {
            if (id == GunProperties::ADS_TIME.name) { ads = value; return; }
            if (id == GunProperties::AMMO_SPEED.name) { ammoSpeed = value; return; }
            if (id == GunProperties::ARMOR_IGNORE.name) { armorIgnore = value; return; }
            if (id == GunProperties::EFFECTIVE_RANGE.name) { effectiveRange = value; return; }
            if (id == GunProperties::HEADSHOT_MULTIPLIER.name) { headShot = value; return; }
            if (id == GunProperties::KNOCKBACK.name) { knockback = value; return; }
            if (id == GunProperties::WEIGHT.name) { weight = value; return; }
        } else if constexpr (std::is_same_v<T, int>) {
            if (id == GunProperties::PIERCE.name) { pierce = value; return; }
            if (id == GunProperties::ROUNDS_PER_MINUTE.name) { rpm = value; return; }
        } else if constexpr (std::is_same_v<T, std::vector<DistanceDamagePair>>) {
            if (id == GunProperties::DAMAGE.name) { damage = std::move(value); return; }
        } else if constexpr (std::is_same_v<T, ExplosionData>) {
            if (id == GunProperties::EXPLOSION.name) { explosion = std::move(value); return; }
        } else if constexpr (std::is_same_v<T, Ignite>) {
            if (id == GunProperties::IGNITE.name) { ignite = value; return; }
        } else if constexpr (std::is_same_v<T, std::map<InaccuracyType, float>>) {
            if (id == GunProperties::INACCURACY.name) { inaccuracy = std::move(value); return; }
        } else if constexpr (std::is_same_v<T, std::optional<GunRecoilPushData>>) {
            if (id == GunProperties::RECOIL_PUSH.name) { recoilPush = std::move(value); return; }
        } else if constexpr (std::is_same_v<T, ParameterizedCachePair<float, float>>) {
            if (id == GunProperties::RECOIL.name) { recoil = std::move(value); return; }
        } else if constexpr (std::is_same_v<T, std::pair<int, bool>>) {
            if (id == GunProperties::SILENCE.name) { silence = std::move(value); return; }
        } else if constexpr (std::is_same_v<T, MoveSpeed>) {
            if (id == GunProperties::MOVE_SPEED.name) { moveSpeed = std::move(value); return; }
        }
        custom[std::string(id)] = std::move(value);
    }

    /// 按强类型 `GunProperty<T>` 写入缓存（对应 Java `AttachmentCacheProperty.setCache(GunProperty<T>, T)`）。
    template <class T>
    void setCache(GunProperty<T> const& key, T value) {
        setCache<T>(key.name, std::move(value));
    }

    /// 以 `std::any` 形式写入任意内置或自定义键（供 `eval` 统一调度使用）。
    void setAnyCache(std::string_view id, std::any value) {
        if (id == GunProperties::ADS_TIME.name) {
            if (auto* v = std::any_cast<float>(&value)) { ads = *v; return; }
        } else if (id == GunProperties::AMMO_SPEED.name) {
            if (auto* v = std::any_cast<float>(&value)) { ammoSpeed = *v; return; }
        } else if (id == GunProperties::ARMOR_IGNORE.name) {
            if (auto* v = std::any_cast<float>(&value)) { armorIgnore = *v; return; }
        } else if (id == GunProperties::DAMAGE.name) {
            if (auto* v = std::any_cast<std::vector<DistanceDamagePair>>(&value)) { damage = std::move(*v); return; }
        } else if (id == GunProperties::EFFECTIVE_RANGE.name) {
            if (auto* v = std::any_cast<float>(&value)) { effectiveRange = *v; return; }
        } else if (id == GunProperties::EXPLOSION.name) {
            if (auto* v = std::any_cast<ExplosionData>(&value)) { explosion = std::move(*v); return; }
        } else if (id == GunProperties::HEADSHOT_MULTIPLIER.name) {
            if (auto* v = std::any_cast<float>(&value)) { headShot = *v; return; }
        } else if (id == GunProperties::IGNITE.name) {
            if (auto* v = std::any_cast<Ignite>(&value)) { ignite = *v; return; }
        } else if (id == GunProperties::INACCURACY.name) {
            if (auto* v = std::any_cast<std::map<InaccuracyType, float>>(&value)) { inaccuracy = std::move(*v); return; }
        } else if (id == GunProperties::KNOCKBACK.name) {
            if (auto* v = std::any_cast<float>(&value)) { knockback = *v; return; }
        } else if (id == GunProperties::PIERCE.name) {
            if (auto* v = std::any_cast<int>(&value)) { pierce = *v; return; }
        } else if (id == GunProperties::RECOIL_PUSH.name) {
            if (auto* v = std::any_cast<std::optional<GunRecoilPushData>>(&value)) { recoilPush = std::move(*v); return; }
        } else if (id == GunProperties::RECOIL.name) {
            if (auto* v = std::any_cast<ParameterizedCachePair<float, float>>(&value)) { recoil = std::move(*v); return; }
        } else if (id == GunProperties::ROUNDS_PER_MINUTE.name) {
            if (auto* v = std::any_cast<int>(&value)) { rpm = *v; return; }
        } else if (id == GunProperties::SILENCE.name) {
            if (auto* v = std::any_cast<std::pair<int, bool>>(&value)) { silence = std::move(*v); return; }
        } else if (id == GunProperties::WEIGHT.name) {
            if (auto* v = std::any_cast<float>(&value)) { weight = *v; return; }
        } else if (id == GunProperties::MOVE_SPEED.name) {
            if (auto* v = std::any_cast<MoveSpeed>(&value)) { moveSpeed = std::move(*v); return; }
        }
        custom[std::string(id)] = std::move(value);
    }

    /// 以类型 `T` 读取自定义修改器的缓存；不存在或类型不是 `T` 时返回 `nullptr`。
    template <class T>
    [[nodiscard]] T const* getCustomCache(std::string_view id) const {
        auto it = custom.find(std::string(id));
        return it == custom.end() ? nullptr : std::any_cast<T>(&it->second);
    }

    /// 同上，可修改的版本。
    template <class T>
    [[nodiscard]] T* getCustomCache(std::string_view id) {
        auto it = custom.find(std::string(id));
        return it == custom.end() ? nullptr : std::any_cast<T>(&it->second);
    }

    /// 写入（或替换）自定义修改器的缓存。
    template <class T>
    void setCustomCache(std::string_view id, T value) {
        custom[std::string(id)] = std::move(value);
    }
};

} // namespace tacz::api::modifier
