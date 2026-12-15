#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "tacz/api/ResourceLocation.h"
#include "tacz/api/item/FireMode.h"
#include "tacz/api/item/attachment/AttachmentType.h"
#include "tacz/api/resource/AttachmentData.h"

namespace tacz::api::resource {

/// 枪机类型。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.Bolt
enum class Bolt : uint8_t {
    /// 开膛待击（无膛内子弹）。
    OPEN_BOLT     = 0,
    /// 闭膛待击（支持膛内留弹）。
    CLOSED_BOLT   = 1,
    /// 手动拉栓（支持膛内留弹，射击后需拉栓）。
    MANUAL_ACTION = 2,
};

/// 供弹方式。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.FeedType
enum class FeedType : uint8_t {
    /// 弹匣供弹。
    MAGAZINE  = 0,
    /// 单发装填。
    MANUAL    = 1,
    /// 燃料供弹。
    FUEL      = 2,
    /// 背包直读供弹。
    INVENTORY = 3,
};

/// 蓄力触发类型。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.ChargeData.ChargeType
enum class ChargeType : uint8_t {
    /// 按住蓄满自动开火。
    AUTO  = 0,
    /// 按住蓄力、松开且达阈值时开火。
    HOLD  = 1,
    /// 触发一次后延迟蓄满自动开火。
    DELAY = 2,
};

/// 扩散（不精准度）的姿态类型，作为 `GunData::inaccuracy` 与 `AttachmentCacheProperty::inaccuracy` 的键；
/// 枚举值与 Java 的 ordinal 顺序一致：`STAND` 站立、`MOVE` 移动、`SNEAK` 潜行、`LIE` 趴下、`AIM` 瞄准。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.InaccuracyType
enum class InaccuracyType : uint8_t { STAND = 0, MOVE = 1, SNEAK = 2, LIE = 3, AIM = 4 };

/// 返回 Java `InaccuracyType.getDefaultInaccuracy()` 定义的各姿态默认扩散表。
[[nodiscard]] inline std::map<InaccuracyType, float> defaultInaccuracyMap() {
    return {
        {InaccuracyType::STAND, 5.0f},
        {InaccuracyType::MOVE,  5.75f},
        {InaccuracyType::SNEAK, 3.5f},
        {InaccuracyType::LIE,   2.5f},
        {InaccuracyType::AIM,   0.15f},
    };
}

/// 伤害表中的一项：射程不超过 `distance`（格）时使用 `damage`。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.ExtraDamage.DistanceDamagePair
struct DistanceDamagePair {
    /// 距离上限（格）。
    float distance = 0.0f;
    /// 该距离段的伤害。
    float damage   = 0.0f;

    bool operator==(DistanceDamagePair const&) const = default;
};

/// 额外伤害数据（穿甲、爆头倍率与分段伤害衰减表）。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.ExtraDamage
struct ExtraDamage {
    /// 基础穿甲比例。
    float                           armorIgnore        = 0.0f;
    /// 基础爆头倍率。
    float                           headShotMultiplier = 1.0f;
    /// 分段距离伤害表；空表表示按 Java 规则无有效伤害段。
    std::vector<DistanceDamagePair> damageAdjust;

    bool operator==(ExtraDamage const&) const = default;
};

/// 子弹点燃数据。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.Ignite
struct Ignite {
    /// 是否点燃命中的实体。
    bool igniteEntity = false;
    /// 是否点燃命中的方块。
    bool igniteBlock  = false;

    bool operator==(Ignite const&) const = default;
};

/// 子弹爆炸数据。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.ExplosionData
struct ExplosionData {
    /// 是否爆炸。
    bool  explode      = false;
    /// 爆炸半径（格）。
    float radius       = 0.5f;
    /// 爆炸伤害。
    float damage       = 2.0f;
    /// 爆炸是否产生击退。
    bool  knockback    = false;
    /// 爆炸是否破坏方块。
    bool  destroyBlock = false;
    /// 子弹未命中时自动引爆的延迟（秒）。
    float delay        = 30.0f;

    bool operator==(ExplosionData const&) const = default;
};

/// 子弹数据。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.BulletData
struct BulletData {
    /// 子弹寿命（秒）。
    float                        life                = 10.0f;
    /// 每次射击发射的弹丸数量（霰弹 > 1）。
    int                          bulletAmount        = 1;
    /// 基础伤害。
    float                        damage              = 5.0f;
    /// 额外伤害数据（穿甲/爆头/距离衰减）；未配置时为 `nullopt`。
    std::optional<ExtraDamage>   extraDamage;
    /// 子弹初速（枪包原值，实际格/秒需乘全局弹速系数）。
    float                        speed               = 5.0f;
    /// 重力加速度。
    float                        gravity             = 0.0f;
    /// 击退强度。
    float                        knockback           = 0.0f;
    /// 空气阻力系数。
    float                        friction            = 0.01f;
    /// 穿透数量。
    int                          pierce              = 1;
    /// 点燃配置。
    Ignite                       ignite;
    /// 点燃实体持续时间（秒）。
    int                          igniteEntityTime    = 2;
    /// 曳光弹间隔（-1 表示无曳光弹）。
    int                          tracerCountInterval = -1;
    /// 曳光弹宽度倍率。
    float                        tracerSize          = 1.0f;
    /// 爆炸配置；未配置时为 `nullopt`。
    std::optional<ExplosionData> explosion;
};

/// 换弹时间对（空仓 / 战术）。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunReloadTime
struct GunReloadTime {
    /// 空仓换弹时间（秒）。
    float empty    = 2.5f;
    /// 战术换弹时间（秒）。
    float tactical = 2.0f;

    bool operator==(GunReloadTime const&) const = default;
};

/// 枪械换弹配置。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunReloadData
struct GunReloadData {
    /// 供弹方式。
    FeedType      type     = FeedType::MAGAZINE;
    /// 是否无限弹药。
    bool          infinite = false;
    /// 上弹时间点（秒）。
    GunReloadTime feed;
    /// 换弹总冷却时间（秒）。
    GunReloadTime cooldown;
};

/// 点射（BURST）数据。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.BurstData
struct BurstData {
    /// 是否允许长按连续点射。
    bool   continuousShoot = false;
    /// 每次点射连发数。
    int    count           = 3;
    /// 点射射速（发/分钟）。
    int    bpm             = 200;
    /// 两次点射之间的最小间隔（秒）。
    double minInterval     = 1.0;
};

/// 镜头后坐曲线的单个关键帧。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunRecoilKeyFrame
struct GunRecoilKeyFrame {
    /// 关键帧时间（秒）。
    float                time  = 0.0f;
    /// 随机数上下界 `[min, max]`。
    std::array<float, 2> value{0.0f, 0.0f};

    bool operator==(GunRecoilKeyFrame const&) const = default;
};

/// 镜头后坐数据（俯仰 pitch 与偏航 yaw 关键帧序列）。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunRecoil
struct GunRecoil {
    /// 俯仰后坐关键帧（按时间升序）。
    std::vector<GunRecoilKeyFrame> pitch;
    /// 偏航后坐关键帧（按时间升序）。
    std::vector<GunRecoilKeyFrame> yaw;
};

/// 移动速度修正。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.MoveSpeed
struct MoveSpeed {
    /// 持枪时的基础移速修正。
    float baseMultiplier   = 0.0f;
    /// 瞄准时额外的移速修正。
    float aimMultiplier    = 0.0f;
    /// 换弹时额外的移速修正。
    float reloadMultiplier = 0.0f;

    /// 对应 Java `MoveSpeed.of(base, modifiers)`：累加所有修正并钳到 >= 0。
    [[nodiscard]] static MoveSpeed of(MoveSpeed const& base, std::vector<MoveSpeed> const& modifiers) {
        MoveSpeed result = base;
        for (auto const& m : modifiers) {
            result.baseMultiplier   += m.baseMultiplier;
            result.aimMultiplier    += m.aimMultiplier;
            result.reloadMultiplier += m.reloadMultiplier;
        }
        result.baseMultiplier   = std::max(0.0f, result.baseMultiplier);
        result.aimMultiplier    = std::max(0.0f, result.aimMultiplier);
        result.reloadMultiplier = std::max(0.0f, result.reloadMultiplier);
        return result;
    }

    bool operator==(MoveSpeed const&) const = default;
};

/// 按开火模式覆盖的数值增量。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunFireModeAdjustData
struct GunFireModeAdjustData {
    float damageAmount       = 0.0f;
    int   roundsPerMinute    = 0;
    float speed              = 0.0f;
    float knockback          = 0.0f;
    float armorIgnore        = 0.0f;
    float headShotMultiplier = 0.0f;
    float aimInaccuracy      = 0.0f;
    float otherInaccuracy    = 0.0f;

    bool operator==(GunFireModeAdjustData const&) const = default;
};

/// 枪械过热配置。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunHeatData
struct GunHeatData {
    float   max                     = 100.0f;
    float   perShot                 = 3.0f;
    float   coolingMultiplier       = 1.0f;
    float   inventoryCoolingPerTick = 0.0f;
    int64_t coolingDelay            = 1000; // ms
    int64_t overHeatTime            = 3000; // ms
    float   minInaccuracy           = 1.0f;
    float   maxInaccuracy           = 1.0f;
    float   minRpmMod               = 1.0f;
    float   maxRpmMod               = 1.0f;
};

/// 枪声传播倍率。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.FireSound
struct FireSound {
    float fireMultiplier    = 1.0f;
    float silenceMultiplier = 1.0f;
};

/// 后坐推力（开火时把射手往后推）数据，保存原始字段，未钳值。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunRecoilPushData
struct GunRecoilPushData {
    /// 站在地面时的推力强度。
    double                groundStrength       = 0.0;
    /// 在空中时的推力强度。
    double                airStrength          = 0.0;
    /// 潜行时的推力强度；`nullopt` 表示沿用 `groundStrength`。
    std::optional<double> sneakStrength;
    /// 趴下时的推力强度；`nullopt` 表示沿用 `groundStrength`。
    std::optional<double> crawlStrength;
    /// 是否按弹丸数量放大推力（霰弹类）。
    bool                  perProjectile        = false;
    /// `perProjectile` 为 true 时每发弹丸的倍率。
    double                projectileMultiplier = 1.0;

    bool operator==(GunRecoilPushData const&) const = default;
};

/// 枪械默认近战数据（枪托砸击 / 推击）。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunDefaultMeleeData
struct GunDefaultMeleeData {
    float       distance      = 1.0f;
    float       rangeAngle    = 30.0f;
    float       cooldown      = 0.0f;
    float       damage        = 0.0f;
    float       knockback     = 0.2f;
    float       prep          = 0.1f;
    std::string animationType = "melee_push";
};

/// 枪械近战数据。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunMeleeData
struct GunMeleeData {
    float                              distance = 1.0f;
    float                              cooldown = 1.0f;
    std::optional<GunDefaultMeleeData> defaultMelee;
};

/// 蓄力数据（按 20Hz tick 计）。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.ChargeData
struct ChargeData {
    ChargeType type                 = ChargeType::AUTO;
    float      increasePerTick      = 0.2f;
    float      decreasePerTick      = 0.5f;
    float      decreaseOnFire       = 0.0f;
    float      maxCharge            = 1.0f;
    float      fireThreshold        = 0.6f;
    bool       chargeDuringCooldown = true;
};

/// 枪械自带内置配件配置。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.BuiltInAttachment
struct BuiltInAttachment {
    std::vector<ResourceLocation>   attachments;
    std::optional<ResourceLocation> defaultAttachment;
    std::optional<ResourceLocation> displayAttachment;
    bool                            showIcon = true;
};

/// 枪械完整只读数据（来自枪包 `data/<ns>/data/guns/*.json`）。
/// 通过 `TimelessAPI::getCommonGunIndex(gunId)->getGunData()` 获取，可直接传入 `AttachmentCacheProperty::eval(gunItem, gunData)`。
/// 对应 Java：com.tacz.guns.resource.pojo.data.gun.GunData
struct GunData {
    ResourceLocation                                        ammoId;
    int                                                     ammoAmount            = 30;
    std::optional<std::vector<int>>                         extendedMagAmmoAmount;
    bool                                                    canCrawl              = true;
    bool                                                    canSlide              = true;
    Bolt                                                    bolt                  = Bolt::OPEN_BOLT;
    int                                                     roundsPerMinute       = 300;
    std::optional<GunRecoilPushData>                        recoilPushData;
    BulletData                                              bulletData;
    float                                                   drawTime              = 0.4f;
    float                                                   putAwayTime           = 0.4f;
    float                                                   sprintTime            = 0.2f;
    float                                                   aimTime               = 0.2f;
    bool                                                    forceAimExitOnReload  = false;
    bool                                                    forceAimExitOnBolt    = false;
    float                                                   boltActionTime        = 0.0f;
    float                                                   boltFeedTime          = -1.0f;
    FireSound                                               fireSound;
    GunReloadData                                           reloadData;
    std::vector<item::FireMode>                             fireModeSet;
    std::map<item::FireMode, GunFireModeAdjustData>         fireModeAdjust;
    BurstData                                               burstData;
    float                                                   crawlRecoilMultiplier = 0.5f;
    GunRecoil                                               recoil;
    float                                                   hurtBobTweakMultiplier = 0.05f;
    std::map<InaccuracyType, float>                         inaccuracy            = defaultInaccuracyMap();
    MoveSpeed                                               moveSpeed;
    GunMeleeData                                            meleeData;
    std::optional<GunHeatData>                              heatData;
    std::vector<item::AttachmentType>                       allowAttachments;
    std::map<ResourceLocation, AttachmentData>              exclusiveAttachments;
    float                                                   weight                = 0.0f;
    std::map<item::AttachmentType, BuiltInAttachment>       builtInAttachments;
    std::optional<ResourceLocation>                         script;
    bool                                                    allowAmmoUnload       = false;
    std::map<item::FireMode, ChargeData>                    chargeData;

    /// 对应 Java `GunData.getRoundsPerMinute(FireMode)`：含开火模式增量，<= 0 时回落 300。
    [[nodiscard]] int getRoundsPerMinute(item::FireMode mode) const noexcept {
        int rpm = roundsPerMinute;
        if (auto const* adj = getFireModeAdjustData(mode)) rpm += adj->roundsPerMinute;
        return rpm <= 0 ? 300 : rpm;
    }

    /// 对应 Java `GunData.getFireModeAdjustData(FireMode)`；该模式无覆盖时返回 `nullptr`。
    [[nodiscard]] GunFireModeAdjustData const* getFireModeAdjustData(item::FireMode mode) const noexcept {
        auto it = fireModeAdjust.find(mode);
        return it == fireModeAdjust.end() ? nullptr : &it->second;
    }

    /// 对应 Java `GunData.getInaccuracy(InaccuracyType, float)`：加上 `addend` 后钳到 >= 0。
    [[nodiscard]] float getInaccuracy(InaccuracyType type, float addend = 0.0f) const noexcept {
        float base = 0.0f;
        if (auto it = inaccuracy.find(type); it != inaccuracy.end()) {
            base = it->second;
        } else {
            auto defaults = defaultInaccuracyMap();
            if (auto def = defaults.find(type); def != defaults.end()) base = def->second;
        }
        return std::max(base + addend, 0.0f);
    }

    /// 对应 Java `GunData.getChargeData(FireMode)`；无蓄力配置时返回 `nullptr`。
    [[nodiscard]] ChargeData const* getChargeData(item::FireMode mode) const noexcept {
        auto it = chargeData.find(mode);
        return it == chargeData.end() ? nullptr : &it->second;
    }

    [[nodiscard]] bool                              hasHeatData() const noexcept { return heatData.has_value(); }
    [[nodiscard]] BulletData const&                 getBulletData() const noexcept { return bulletData; }
    [[nodiscard]] GunRecoil const&                  getRecoil() const noexcept { return recoil; }
    [[nodiscard]] MoveSpeed const&                  getMoveSpeed() const noexcept { return moveSpeed; }
    [[nodiscard]] GunReloadData const&              getReloadData() const noexcept { return reloadData; }
    [[nodiscard]] BurstData const&                  getBurstData() const noexcept { return burstData; }
    [[nodiscard]] float                             getWeight() const noexcept { return weight; }
    [[nodiscard]] float                             getAimTime() const noexcept { return aimTime; }
    [[nodiscard]] float                             getSprintTime() const noexcept { return sprintTime; }
    [[nodiscard]] GunRecoilPushData const*          getRecoilPushData() const noexcept { return recoilPushData ? &*recoilPushData : nullptr; }
    [[nodiscard]] std::map<ResourceLocation, AttachmentData> const& getExclusiveAttachments() const noexcept { return exclusiveAttachments; }
    [[nodiscard]] std::map<item::AttachmentType, BuiltInAttachment> const& getBuiltInAttachments() const noexcept { return builtInAttachments; }
    [[nodiscard]] std::vector<item::AttachmentType> const& getAllowAttachments() const noexcept { return allowAttachments; }
};

} // namespace tacz::api::resource
