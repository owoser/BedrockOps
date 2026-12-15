#pragma once

#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "tacz/api/ResourceLocation.h"

namespace tacz::api::resource {

/// 配件近战附加的药水效果数据。
/// 对应 Java：com.tacz.guns.resource.pojo.data.attachment.EffectData
struct AttachmentMeleeEffectData {
    /// 效果 ID（如 `minecraft:slowness`）。
    ResourceLocation id;
    /// 持续时间，单位为秒。
    int              time          = 0;
    /// 效果等级（0 表示 I 级）。
    int              amplifier     = 0;
    /// 是否隐藏粒子效果。
    bool             hideParticles = false;

    bool operator==(AttachmentMeleeEffectData const&) const = default;
};

/// 配件近战数据（刺刀、枪口近战等）。
/// 对应 Java：com.tacz.guns.resource.pojo.data.attachment.MeleeData
struct AttachmentMeleeData {
    /// 近战判定距离（格）。
    float                                  distance   = 1.0f;
    /// 近战判定角度（度）。
    float                                  rangeAngle = 30.0f;
    /// 近战冷却时间（秒）。
    float                                  cooldown   = 0.0f;
    /// 近战伤害。
    float                                  damage     = 0.0f;
    /// 近战击退强度。
    float                                  knockback  = 0.0f;
    /// 近战前摇时间（秒）。
    float                                  prep       = 0.1f;
    /// 命中附加的药水效果列表。
    std::vector<AttachmentMeleeEffectData> effects;

    bool operator==(AttachmentMeleeData const&) const = default;
};

/// 配件数据（来自枪包 `data/<ns>/data/attachments/*.json` 或枪械 `exclusive_attachments` 覆盖项）。
/// `rawJson` 保留配件数据对象的完整 JSON 文本，供 `AttachmentCacheProperty::eval` 及各 `IAttachmentModifier::readJson` 解析修改器字段。
/// 对应 Java：com.tacz.guns.resource.pojo.data.attachment.AttachmentData
struct AttachmentData {
    /// 配件重量（kg）。
    float                               weight           = 0.0f;
    /// 扩容弹匣等级（0 表示非扩容，1..3 对应一级至三级扩容）。
    int                                 extendedMagLevel = 0;
    /// 枪口火光倍率（renew 粒子模式）；`nullopt` 表示未配置。
    std::optional<float>                flashHider;
    /// 枪口烟雾倍率（renew 粒子模式）；`nullopt` 表示未配置。
    std::optional<float>                smokeHider;
    /// 枪口烟雾扩散速度倍率；`nullopt` 表示未配置。
    std::optional<float>                smokeSpeedScale;
    /// 枪口烟雾粒子数量倍率；`nullopt` 表示未配置。
    std::optional<float>                smokeCountScale;
    /// 每路烟雾的圆锥半角（度）；`nullopt` 表示未配置。
    std::optional<float>                smokeSpreadAngle;
    /// 枪烟发射方向随机散布量；`nullopt` 表示未配置。
    std::optional<float>                smokeSpread;
    /// 配件近战数据；无近战能力时为 `nullopt`。
    std::optional<AttachmentMeleeData>  meleeData;
    /// 配件数据对象的原始 JSON 文本（用于修改器字段求值，含内置和自定义修改器）。
    std::string                         rawJson;

    [[nodiscard]] float getWeight() const noexcept { return weight; }
    [[nodiscard]] int   getExtendedMagLevel() const noexcept { return extendedMagLevel; }

    [[nodiscard]] bool  hasFlashHider() const noexcept { return flashHider && std::isfinite(*flashHider) && *flashHider >= 0.0f; }
    [[nodiscard]] float getFlashHider() const noexcept { return hasFlashHider() ? *flashHider : 1.0f; }

    [[nodiscard]] bool  hasSmokeHider() const noexcept { return smokeHider && std::isfinite(*smokeHider) && *smokeHider >= 0.0f; }
    [[nodiscard]] float getSmokeHider() const noexcept { return hasSmokeHider() ? *smokeHider : 1.0f; }

    [[nodiscard]] bool  hasSmokeSpeedScale() const noexcept {
        return smokeSpeedScale && std::isfinite(*smokeSpeedScale) && *smokeSpeedScale >= 0.0f;
    }
    [[nodiscard]] float getSmokeSpeedScale() const noexcept { return hasSmokeSpeedScale() ? *smokeSpeedScale : 1.0f; }

    [[nodiscard]] bool  hasSmokeCountScale() const noexcept {
        return smokeCountScale && std::isfinite(*smokeCountScale) && *smokeCountScale >= 0.0f;
    }
    [[nodiscard]] float getSmokeCountScale() const noexcept { return hasSmokeCountScale() ? *smokeCountScale : 1.0f; }

    [[nodiscard]] AttachmentMeleeData const* getMeleeData() const noexcept {
        return meleeData ? &*meleeData : nullptr;
    }
};

} // namespace tacz::api::resource
