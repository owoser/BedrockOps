#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tacz/api/Macro.h"
#include "tacz/api/modifier/IAttachmentModifier.h"
#include "tacz/api/modifier/Modifier.h"

class Actor;
class ItemStackBase;

namespace tacz::api::modifier {

/// 配件属性管理器：管理全部配件修改器（含 17 个内置修改器与外部注册的自定义修改器），
/// 提供通用修改项求值工具函数，并负责为射手重建配件属性缓存（`AttachmentCacheProperty`）。
/// 所有静态方法双端可用，注册表操作是线程安全的。
/// 对应 Java：com.tacz.guns.resource.modifier.AttachmentPropertyManager
class AttachmentPropertyManager {
public:
    /// 注册（或按同 id 原位替换）配件修改器，以其 `getId()` 为键。
    /// 注册表初始化时已按 Java 顺序预置全部 17 个内置修改器；注册新 id 会追加到末尾，注销后重新注册也会追加到末尾。
    /// 空指针或空 id 会被忽略。
    TACZ_API static void registerModifier(std::shared_ptr<IAttachmentModifierBase> modifier);

    /// 注销指定 id 的修改器，返回是否确实移除了。
    TACZ_API static bool unregisterModifier(std::string_view id);

    /// 按 id 查找已注册的修改器（含内置与自定义），不存在时返回 `nullptr`。
    [[nodiscard]] TACZ_API static std::shared_ptr<IAttachmentModifierBase> getModifier(std::string_view id);

    /// 按注册顺序返回所有已注册修改器的 `(id, modifier)` 列表（对应 Java `AttachmentPropertyManager.getModifiers()`）。
    /// 默认包含 17 个内置修改器（与 Java 注册顺序完全一致），以及随后通过 `registerModifier` 添加的自定义修改器。
    [[nodiscard]] TACZ_API static std::vector<std::pair<std::string, std::shared_ptr<IAttachmentModifierBase>>> getModifiers();

    /// 按注册顺序返回所有已注册修改器的快照（等价于 `getModifiers()` 的值列表）。
    [[nodiscard]] TACZ_API static std::vector<std::shared_ptr<IAttachmentModifierBase>> getAllModifiers();

    /// 对一组 TaCZ 配件修改项求值（算术 + Lua `function` 脚本），公式见 `Modifier`。
    /// 列表为空时原样返回 `defaultValue`；结果不是有限数时也返回 `defaultValue`。
    /// 对应 Java `AttachmentPropertyManager.eval(List<Modifier>, double)`。
    [[nodiscard]] TACZ_API static double eval(std::vector<Modifier> const& modifiers, double defaultValue);

    /// 同上，只有一项修改项（对应 Java `AttachmentPropertyManager.eval(Modifier, double)`）。
    [[nodiscard]] TACZ_API static double eval(Modifier const& modifier, double defaultValue);

    /// 对应 Java `AttachmentPropertyManager.eval(List<Boolean>, boolean)`：
    /// `defaultValue == true` 时所有项为 true 才返回 true；`defaultValue == false` 时任一项为 true 即返回 true。
    [[nodiscard]] TACZ_API static bool eval(std::vector<bool> const& modified, bool defaultValue);

    /// 对应 Java `AttachmentPropertyManager.functionEval(double value, double defaultValue, String script)`：
    /// 执行配件修改器 Lua 脚本；脚本为空或执行失败/返回非有限数时返回 `value`。
    [[nodiscard]] TACZ_API static double functionEval(double value, double defaultValue, std::string_view script);

    /// 对应 Java `AttachmentPropertyManager.postChangeEvent`：为 `gun` 新建一份 `AttachmentCacheProperty`
    /// 并调用 `cache.eval(gun, gunData)`，发布 `AttachmentPropertyEvent`（监听器可直接修改缓存），
    /// 再运行枪械脚本的 `modify_cached_property` 钩子（返回值与 Java 一样被丢弃），最后存为该射手的 `IGunOperator` 缓存。
    /// `gun` 不是已知枪械（或枪包未加载）时什么都不做，射手保留旧缓存。
    /// 客户端上的本地玩家更新客户端缓存，其余实体（包括集成服务端里的 `ServerPlayer`）更新服务端缓存。
    TACZ_API static void postChangeEvent(Actor& shooter, ItemStackBase const& gun);
};

} // namespace tacz::api::modifier
