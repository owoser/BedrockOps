#pragma once

#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "tacz/api/modifier/ParameterizedCachePair.h"
#include "tacz/api/resource/GunData.h"

namespace tacz::api {

/// 用于 `AttachmentCacheProperty` 的类型安全属性键。
/// 对应 Java：com.tacz.guns.api.GunProperty
template <typename T>
struct GunProperty {
    /// 该属性在缓存中的值类型。
    using ValueType = T;

    /// 属性键名（与配件 JSON 修改器 ID 一致）。
    std::string_view name;

    [[nodiscard]] constexpr std::string_view getName() const noexcept { return name; }
};

/// TaCZ 内置枪械配件缓存属性键集合，可直接传入 `AttachmentCacheProperty::getCache(key)` / `setCache(key, value)`。
/// 对应 Java：com.tacz.guns.api.GunProperties
struct GunProperties final {
    /// 瞄准（开镜）时间，秒（`float`）。
    static constexpr GunProperty<float>                                        ADS_TIME{"ads"};
    /// 已弃用别名，重定向至 `INACCURACY`。
    static constexpr GunProperty<std::map<resource::InaccuracyType, float>>    AIM_INACCURACY{"inaccuracy"};
    /// 子弹速度（`float`）。
    static constexpr GunProperty<float>                                        AMMO_SPEED{"ammo_speed"};
    /// 穿甲比例（`float`）。
    static constexpr GunProperty<float>                                        ARMOR_IGNORE{"armor_ignore"};
    /// 分段伤害表（`std::vector<resource::DistanceDamagePair>`）。
    static constexpr GunProperty<std::vector<resource::DistanceDamagePair>>    DAMAGE{"damage"};
    /// 有效射程（`float`）。
    static constexpr GunProperty<float>                                        EFFECTIVE_RANGE{"effective_range"};
    /// 爆炸数据（`resource::ExplosionData`）。
    static constexpr GunProperty<resource::ExplosionData>                      EXPLOSION{"explosion"};
    /// 移速修正（`resource::MoveSpeed`）。
    static constexpr GunProperty<resource::MoveSpeed>                          MOVE_SPEED{"movement_speed"};
    /// 爆头倍率（`float`）。
    static constexpr GunProperty<float>                                        HEADSHOT_MULTIPLIER{"head_shot"};
    /// 点燃数据（`resource::Ignite`）。
    static constexpr GunProperty<resource::Ignite>                             IGNITE{"ignite"};
    /// 各姿态扩散表（`std::map<resource::InaccuracyType, float>`）。
    static constexpr GunProperty<std::map<resource::InaccuracyType, float>>    INACCURACY{"inaccuracy"};
    /// 击退强度（`float`）。
    static constexpr GunProperty<float>                                        KNOCKBACK{"knockback"};
    /// 穿透数量（`int`）。
    static constexpr GunProperty<int>                                          PIERCE{"pierce"};
    /// 后坐推力数据（`std::optional<resource::GunRecoilPushData>`）。
    static constexpr GunProperty<std::optional<resource::GunRecoilPushData>>   RECOIL_PUSH{"recoil_push"};
    /// 镜头后坐参数化缓存（`modifier::ParameterizedCachePair<float, float>`）。
    static constexpr GunProperty<modifier::ParameterizedCachePair<float, float>> RECOIL{"recoil"};
    /// 射速，发/分钟（`int`）。
    static constexpr GunProperty<int>                                          ROUNDS_PER_MINUTE{"rpm"};
    /// 消音（`std::pair<int, bool>`：传播距离、是否使用消音枪声）。
    static constexpr GunProperty<std::pair<int, bool>>                         SILENCE{"silence"};
    /// 配件重量修正（`float`）。
    static constexpr GunProperty<float>                                        WEIGHT{"weight_modifier"};

    /// 仅限脚本运行时修改、不存在于配件缓存中的枪械属性名（文档/脚本键常量）。
    /// 对应 Java：com.tacz.guns.api.GunProperties.RuntimeOnly
    struct RuntimeOnly final {
        static constexpr std::string_view MAX_HEAT               = "max_heat";
        static constexpr std::string_view BULLET_AMOUNT          = "bullet_amount";
        static constexpr std::string_view BURST_COUNT            = "burst_count";
        static constexpr std::string_view BURST_SHOOT_INTERVAL   = "burst_shoot_interval";
        static constexpr std::string_view BULLET_LIFE            = "bullet_life";
        static constexpr std::string_view BULLET_GRAVITY         = "bullet_gravity";
        static constexpr std::string_view BULLET_FRICTION        = "bullet_friction";
        static constexpr std::string_view SOUND_DISTANCE         = "sound_distance";
        static constexpr std::string_view IGNITE_ENTITY          = "ignite_entity";
        static constexpr std::string_view IGNITE_ENTITY_TIME     = "ignite_entity_time";
        static constexpr std::string_view IGNITE_BLOCK           = "ignite_block";
        static constexpr std::string_view EXPLODE_ENABLED        = "explode_enabled";
        static constexpr std::string_view EXPLOSION_DAMAGE       = "explosion_damage";
        static constexpr std::string_view EXPLOSION_RADIUS       = "explosion_radius";
        static constexpr std::string_view EXPLOSION_KNOCKBACK    = "explosion_knockback";
        static constexpr std::string_view EXPLOSION_DESTROYS_BLOCK = "explosion_destroys_block";
        static constexpr std::string_view EXPLOSION_DELAY        = "explosion_delay";
    };
};

} // namespace tacz::api
