#pragma once

#include <any>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "tacz/api/modifier/AttachmentCacheProperty.h"
#include "tacz/api/modifier/CacheValue.h"
#include "tacz/api/modifier/JsonProperty.h"
#include "tacz/api/resource/GunData.h"

class ItemStackBase;

namespace tacz::api::modifier {

/// 改装界面属性条数据。
/// 与 Java 不同：`modifier` 固定为 `double`（Java 为 `Number`）。改装界面按修改器注册顺序绘制这些属性条。
/// 对应 Java：com.tacz.guns.api.modifier.IAttachmentModifier.DiagramsData
struct DiagramsData {
    /// 默认枪械值百分比。
    double      defaultPercent  = 0.0;
    /// 修改值百分比。
    double      modifierPercent = 0.0;
    /// 修改值，用于与默认值做对比判断。
    double      modifier        = 0.0;
    /// 属性名称语言文件 key。
    std::string titleKey;
    /// 大于默认数值时显示的文本。
    std::string positivelyString;
    /// 小于默认数值时显示的文本。
    std::string negativeString;
    /// 等于默认数值时显示的文本。
    std::string defaultString;
    /// 为 true 时大于默认数值显示为绿色，否则显示为红色。
    bool        positivelyBetter = true;
};

/// 配件修改器的非模板基类，供 `AttachmentPropertyManager` 的注册表统一存储内置与自定义修改器
/// （基岩版特有，Java 用通配泛型 `IAttachmentModifier<?, ?>`）。不要直接继承它，请继承 `IAttachmentModifier<T, K>`。
class IAttachmentModifierBase {
public:
    virtual ~IAttachmentModifierBase() = default;

    /// 配件属性修改器的 id，同时也是从配件 Json 读取时识别的字段名，以及 `AttachmentCacheProperty` 的键。
    /// 为空的修改器不会被注册。
    [[nodiscard]] virtual std::string getId() const = 0;

    /// 可选字段，为了兼容旧版本 json 文件设立（对应 Java `getOptionalFields()`）。默认为空字符串。
    [[nodiscard]] virtual std::string getOptionalFields() const { return {}; }

    /// 可选字段列表（对应 Java `getOptionalFieldList()`）：默认在 `getOptionalFields()` 非空时返回单元素列表。
    /// 配件数据含有 `getId()` 或本列表中任一字段名时，都会交给该修改器的 `readJson` 读取。
    [[nodiscard]] virtual std::vector<std::string> getOptionalFieldList() const {
        auto field = getOptionalFields();
        if (field.empty()) return {};
        return {std::move(field)};
    }

    /// 类型擦除后的 `initCache` 步骤，由 `IAttachmentModifier<T, K>` 实现，不要自行重写。
    [[nodiscard]] virtual std::any initCacheErased(
        ItemStackBase const& /*gunItem*/, resource::GunData const& /*gunData*/
    ) const {
        return {};
    }

    /// 类型擦除后的 `readJson` + `eval` 步骤，由 `IAttachmentModifier<T, K>` 实现，不要自行重写。
    virtual void evalErased(std::vector<std::string> const& /*attachmentJsons*/, std::any& /*cache*/) const {}

    /// 获取改装界面的配置属性条数据（对应 Java `getPropertyDiagramsData(ItemStack, GunData, AttachmentCacheProperty)`）。
    [[nodiscard]] virtual std::vector<DiagramsData> getPropertyDiagramsData(
        ItemStackBase const& /*gunItem*/,
        resource::GunData const& /*gunData*/,
        AttachmentCacheProperty const& /*cacheProperty*/
    ) const {
        return {};
    }

    /// 声明在改装界面为此修改器预留的属性条数（对应 Java `getDiagramsDataSize()`）。
    [[nodiscard]] virtual int getDiagramsDataSize() const { return 0; }
};

/// 配件属性修改器。继承它并通过 `AttachmentPropertyManager::registerModifier` 注册，即可让配件 Json 中的字段
/// 参与配件属性缓存的计算；结果可通过 `AttachmentCacheProperty::getCache<K>(getId())` 读取。
/// 模板参数 `T` 是 Json 读取后处理的数据类型，`K` 是配件缓存属性值的类型。
/// 对应 Java：com.tacz.guns.api.modifier.IAttachmentModifier
template <typename T, typename K>
class IAttachmentModifier : public IAttachmentModifierBase {
public:
    /// Json 读取后的数据类型 `T`。
    using PropertyType = T;
    /// 缓存值类型 `K`。
    using CacheType    = K;

    /// 从 Json 读取数据。`json` 是单个配件的完整数据对象，返回读取后经过处理的 `JsonProperty<T>`；
    /// 返回 `nullptr` 表示该配件不提供值（会被跳过）。
    [[nodiscard]] virtual std::shared_ptr<JsonProperty<T>> readJson(std::string_view json) const = 0;

    /// 初始化缓存，用于填入枪械的默认数据（对应 Java `initCache(ItemStack gunItem, GunData gunData)`）。
    [[nodiscard]] virtual CacheValue<K> initCache(
        ItemStackBase const& gunItem, resource::GunData const& gunData
    ) const = 0;

    /// 计算：将各个配件的数据值 `modifiedValues` 与缓存的枪械默认数值 `cache` 求值，结果直接写回 `cache`。
    /// `modifiedValues` 至少有一个元素（没有配件提供数据时不会调用）。
    virtual void eval(std::vector<T> const& modifiedValues, CacheValue<K>& cache) const = 0;

    /// 类型擦除的 `initCache`，见 `IAttachmentModifierBase`。
    [[nodiscard]] std::any initCacheErased(
        ItemStackBase const& gunItem, resource::GunData const& gunData
    ) const final {
        return std::any(initCache(gunItem, gunData).getValue());
    }

    /// 类型擦除的读取 + `eval`：`readJson` 返回空的配件被跳过；没有任何值或 `cache` 不是 `K` 时保持 `cache` 不变。
    void evalErased(std::vector<std::string> const& attachmentJsons, std::any& cache) const final {
        std::vector<T> values;
        for (auto const& json : attachmentJsons) {
            if (auto property = readJson(json)) {
                property->initComponents();
                values.push_back(property->getValue());
            }
        }
        auto* current = std::any_cast<K>(&cache);
        if (values.empty() || !current) return;
        CacheValue<K> value(*current);
        eval(values, value);
        cache = std::any(value.getValue());
    }
};

} // namespace tacz::api::modifier
