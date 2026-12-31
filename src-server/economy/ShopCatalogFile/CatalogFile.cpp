#include "economy/ShopCatalogFile/CatalogFile.h"

#include "storage/JsonStorage.h"

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gamemod_tacz::economy::catalog_file {
namespace {

using nlohmann::json;
using std::filesystem::path;
static_assert(sizeof(char) == 1);
constexpr auto kMaxBytes = 2u * 1024u * 1024u;
constexpr int kLegacyVersion = 1;
constexpr int kDiskVersion = 2;
constexpr int kWireVersion = 1;
constexpr unsigned char kDefaultShop[] =
#include "BedrockOpsDefaultShop.inc"
    ;

[[noreturn]] void osError(std::string const& what, path const& file, DWORD code = ::GetLastError()) {
    throw std::system_error(static_cast<int>(code), std::system_category(), what + ": " + JsonStorage::pathToUtf8(file));
}

class File {
public:
    explicit File(HANDLE handle) noexcept : mHandle(handle) {}
    ~File() { if (valid()) ::CloseHandle(mHandle); }
    File(File const&) = delete;
    File& operator=(File const&) = delete;
    [[nodiscard]] HANDLE get() const noexcept { return mHandle; }
    [[nodiscard]] bool valid() const noexcept { return mHandle != INVALID_HANDLE_VALUE; }

private:
    HANDLE mHandle;
};

BY_HANDLE_FILE_INFORMATION regularFileInfo(File const& file, path const& name) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(file.get(), &info)) osError("无法检查商城文件", name);
    if (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw std::runtime_error("商城文件不能是目录、符号链接或重解析点：" + JsonStorage::pathToUtf8(name));
    }
    return info;
}

std::string readBytes(File const& file, path const& name) {
    auto const info = regularFileInfo(file, name);
    if (info.nFileSizeHigh || info.nFileSizeLow > kMaxBytes) throw std::runtime_error("商城目录超过 2 MiB");
    std::string result;
    result.reserve(info.nFileSizeLow);
    std::array<char, 4096> buffer{};
    DWORD read = 0;
    do {
        if (!::ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            osError("无法读取商城文件", name);
        }
        if (result.size() + read > kMaxBytes) throw std::runtime_error("商城目录超过 2 MiB");
        result.append(buffer.data(), read);
    } while (read);
    return result;
}

std::optional<std::string> readIfPresent(path const& name) {
    File const file(::CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file.valid()) {
        auto const code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return std::nullopt;
        osError("无法打开商城文件", name, code);
    }
    return readBytes(file, name);
}

// Exclusive among cooperating processes. Windows removes the lock even when the process exits abnormally.
// Do not create it when merely reading a complete catalog.
class WriteLock {
public:
    explicit WriteLock(path const& name)
    : mFile(::CreateFileW(name.c_str(), DELETE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr)) {
        if (!mFile.valid()) osError("无法取得商城写入锁（文件正在使用，请稍后重试）", name);
    }

private:
    File mFile;
};

path withSuffix(path name, std::wstring_view suffix) { name += suffix; return name; }

std::wstring uniqueSuffix() {
    static std::atomic_uint32_t counter{0};
    return std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64())
        + L"-" + std::to_wstring(counter.fetch_add(1, std::memory_order_relaxed));
}

// The staged bytes stay on the same volume and are retained by handle. Failing operations
// never delete or truncate the target; we only discard the temporary object we created.
class StagedFile {
public:
    explicit StagedFile(path name)
    : mName(std::move(name)),
      mFile(::CreateFileW(mName.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (!mFile.valid()) osError("无法创建商城同目录临时文件", mName);
    }

    ~StagedFile() {
        if (mPublished) return;
        FILE_DISPOSITION_INFO info{TRUE};
        (void)::SetFileInformationByHandle(mFile.get(), FileDispositionInfo, &info, sizeof(info));
    }

    void writeAndVerify(std::string_view bytes) const {
        if (bytes.size() > kMaxBytes) throw std::runtime_error("商城目录超过 2 MiB");
        auto const length = static_cast<DWORD>(bytes.size());
        DWORD written = 0;
        if (!::WriteFile(mFile.get(), bytes.data(), length, &written, nullptr) || written != length) {
            osError("无法写入商城临时文件", mName);
        }
        if (!::FlushFileBuffers(mFile.get())) osError("无法落盘商城临时文件", mName);
        if (!::SetFilePointerEx(mFile.get(), LARGE_INTEGER{}, nullptr, FILE_BEGIN)) osError("无法回读商城临时文件", mName);
        if (readBytes(mFile, mName) != bytes) throw std::runtime_error("商城同目录临时文件写入校验失败");
    }

    void publish(path const& destination, bool replace) {
        auto const absolute = std::filesystem::absolute(destination).native();
        auto const nameBytes = absolute.size() * sizeof(wchar_t);
        // FILE_RENAME_INFO has a flexible trailing path. Allocate aligned space and zero all flags/padding.
        auto const capacity = offsetof(FILE_RENAME_INFO, FileName) + nameBytes + sizeof(wchar_t);
        auto const words = (capacity + sizeof(FILE_RENAME_INFO) - 1) / sizeof(FILE_RENAME_INFO);
        std::vector<FILE_RENAME_INFO> storage(words);
        auto& info = storage.front();
        if (replace) info.Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        info.FileNameLength = static_cast<DWORD>(nameBytes);
        std::memcpy(reinterpret_cast<char*>(storage.data()) + offsetof(FILE_RENAME_INFO, FileName), absolute.data(), nameBytes);
        if (!::SetFileInformationByHandle(mFile.get(), replace ? FileRenameInfoEx : FileRenameInfo, &info,
                                           static_cast<DWORD>(capacity))) {
            osError(replace ? "无法原子替换商城目录" : "无法在不覆盖已有文件的情况下发布商城文件", destination);
        }
        mPublished = true;
    }

private:
    path mName;
    File mFile;
    bool mPublished = false;
};

std::string computeCatalogHash(ShopCatalog const& catalog) {
    // Stable wire hash for stale quotes only; no disk extensions or supplied digest enter it.
    json payload = catalog;
    payload.erase("catalogHash");
    std::uint64_t hash = 14695981039346656037ULL;
    for (char const byte : payload.dump()) {
        hash ^= static_cast<unsigned char>(byte);
        hash *= 1099511628211ULL;
    }
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result(16, '0');
    for (auto it = result.rbegin(); it != result.rend(); ++it, hash >>= 4) *it = digits[hash & 0xf];
    return result;
}

json parseStrict(std::string const& bytes) {
    if (bytes.size() > kMaxBytes) throw std::runtime_error("商城目录超过 2 MiB");
    std::vector<std::unordered_set<std::string>> objectKeys;
    return json::parse(bytes, [&](int depth, json::parse_event_t event, json& value) {
        if (depth > 64) throw std::runtime_error("商城 JSON 嵌套过深");
        switch (event) {
        case json::parse_event_t::object_start: objectKeys.emplace_back(); break;
        case json::parse_event_t::object_end: objectKeys.pop_back(); break;
        case json::parse_event_t::key:
            if (!objectKeys.back().insert(value.get_ref<std::string const&>()).second) {
                throw std::runtime_error("商城 JSON 中存在重复的对象键：" + value.get<std::string>());
            }
            break;
        default: break;
        }
        return true;
    });
}

// Only normalize missing presentation fields. A v1 row historically implied
// archived=false when absent; v2 requires the lifecycle flag to be explicit.
// Never infer sale, entitlement, eligibility, or quantity fields.
bool fillMissingFields(json& doc, bool legacy) {
    bool changed = false;
    for (auto& item : doc.at("items")) {
        if (!item.is_object()) throw std::runtime_error("商城商品必须是 JSON 对象");
        auto fill = [&](char const* key, json fallback) {
            if (item.contains(key)) return;
            item[key] = std::move(fallback);
            changed = true;
        };
        if (legacy) fill("archived", false);
        fill("tags", json::array());
        fill("caliber", "");
        fill("description", "");
    }
    return changed;
}

// Explicit v1 -> v2 edge. A complete v1 document requires no upgrade: preserve
// its exact bytes and schemaVersion, including when items is intentionally empty.
bool migrateV1ToV2(json& doc) {
    if (!fillMissingFields(doc, true)) return false;
    doc["schemaVersion"] = kDiskVersion;
    return true;
}

Document decode(std::string bytes) {
    auto doc = parseStrict(bytes);
    if (!doc.is_object() || !doc.at("items").is_array()) throw std::runtime_error("商城根对象必须含 items 数组");
    int version = 0;
    detail::readInteger(doc.at("schemaVersion"), version);
    bool changed = false;
    switch (version) {
    case kLegacyVersion: changed = migrateV1ToV2(doc); break;
    case kDiskVersion: changed = fillMissingFields(doc, false); break;
    default: throw std::runtime_error("不支持的商城 schemaVersion：" + std::to_string(version));
    }

    ShopCatalog model;
    model.schemaVersion = kWireVersion;
    auto const& rows = doc.at("items");
    model.items.reserve(rows.size());
    for (auto const& item : rows) {
        if (!item.is_object() || !item.at("archived").is_boolean() || !item.at("tags").is_array()) {
            throw std::runtime_error("商城商品的 archived 必须为布尔值，tags 必须为数组");
        }
        model.items.push_back(item.get<ShopItem>());
    }
    validate(model);
    model.catalogHash = computeCatalogHash(model);
    return {std::move(model), std::move(doc), std::move(bytes), changed};
}

Document encode(json const& doc, ShopCatalog const& expected) {
    auto result = decode(doc.dump(2) + '\n');
    // Use the reparsed typed projection and raw bytes as the next preimage only after commit.
    if (result.needsUpgrade || result.catalog.schemaVersion != expected.schemaVersion || result.catalog.items != expected.items) {
        throw std::runtime_error("商城候选文件的往返校验失败");
    }
    return result;
}

bool hasUpgradeBackup(path const& name) {
    if (!std::filesystem::exists(name.parent_path())) return false;
    auto const prefix = name.filename().native() + L".pre-upgrade-";
    for (auto const& entry : std::filesystem::directory_iterator(name.parent_path())) {
        auto const base = entry.path().filename().native();
        // File name checks are case insensitive even when the content is unreadable.
        if (base.size() >= prefix.size()
            && ::CompareStringOrdinal(base.data(), static_cast<int>(prefix.size()), prefix.data(),
                                      static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL) return true;
    }
    return false;
}

void requireUnchanged(File const& original, path const& name, std::string_view preimage) {
    auto const initialInfo = regularFileInfo(original, name);
    File const current(::CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!current.valid()) osError("商城配置前像已变化，未覆盖", name);
    auto const now = regularFileInfo(current, name);
    if (initialInfo.dwVolumeSerialNumber != now.dwVolumeSerialNumber || initialInfo.nFileIndexHigh != now.nFileIndexHigh
        || initialInfo.nFileIndexLow != now.nFileIndexLow || readBytes(current, name) != preimage) {
        throw std::runtime_error("商城配置前像已变化，未覆盖；请重新加载并重试");
    }
}

void replaceChecked(path const& name, std::string_view preimage, std::string_view bytes, bool backup) {
    WriteLock const lock(withSuffix(name, L".r10.lock"));
    // Leave read sharing on and deny in-place writers until the atomic replacement completes.
    // ShareDelete is necessary for the rename; recheck file identity and raw bytes just before it.
    File const original(::CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!original.valid()) osError("无法保护商城配置前像，未覆盖", name);
    if (readBytes(original, name) != preimage) throw std::runtime_error("商城配置前像已变化，未覆盖；请重新加载并重试");

    auto const token = uniqueSuffix();
    StagedFile replacement(withSuffix(name, L".pending-" + token));
    replacement.writeAndVerify(bytes);
    if (backup) {
        StagedFile snapshot(withSuffix(name, L".backup-pending-" + token));
        snapshot.writeAndVerify(preimage);
        snapshot.publish(withSuffix(name, L".pre-upgrade-" + token + L".bak"), false);
    }
    requireUnchanged(original, name, preimage);
    replacement.publish(name, true);
}

} // namespace

void validate(ShopCatalog const& catalog) {
    if (catalog.schemaVersion != kWireVersion) throw std::runtime_error("不支持的商城目录投影版本");
    std::unordered_set<std::string_view> skuIds;
    for (auto const& item : catalog.items) {
        if (!detail::validShopItem(item) || item.displayName.empty() || !skuIds.insert(item.skuId).second) {
            throw std::runtime_error("商城商品无效或 SKU 重复：" + item.skuId);
        }
    }
}

Document load(path const& name) {
    auto bytes = readIfPresent(name);
    if (!bytes) throw std::runtime_error("商城配置缺失，请从备份恢复：" + JsonStorage::pathToUtf8(name));
    return decode(std::move(*bytes));
}

void commitUpgrade(path const& name, Document& document) {
    if (!document.needsUpgrade) return;
    auto normalized = encode(document.json, document.catalog);
    replaceChecked(name, document.preimage, normalized.preimage, true);
    document = std::move(normalized);
}

void prepare(path const& name, bool priorInstallationEvidence) {
    if (auto bytes = readIfPresent(name)) {
        auto document = decode(std::move(*bytes));
        commitUpgrade(name, document);
        return;
    }
    if (priorInstallationEvidence || hasUpgradeBackup(name)) {
        throw std::runtime_error("检测到旧服持久化数据但商城配置缺失，请从该服务器的备份恢复；不会使用出厂模板");
    }
    auto factory = decode(std::string(reinterpret_cast<char const*>(kDefaultShop), sizeof(kDefaultShop)));
    factory.json["schemaVersion"] = kDiskVersion;
    factory.json.erase("catalogHash");
    auto const seed = encode(factory.json, factory.catalog);
    if (!name.parent_path().empty()) std::filesystem::create_directories(name.parent_path());
    WriteLock const lock(withSuffix(name, L".r10.lock"));
    // If somebody supplied a file after the initial probe, do not overwrite it.
    StagedFile output(withSuffix(name, L".pending-" + uniqueSuffix()));
    output.writeAndVerify(seed.preimage);
    output.publish(name, false);
}

Document save(path const& name, Document const& current, ShopCatalog const& next) {
    validate(next);
    if (current.catalog.items == next.items) {
        auto const bytes = readIfPresent(name);
        if (!bytes || *bytes != current.preimage) throw std::runtime_error("商城配置前像已变化，请重新加载并重试");
        return current;
    }

    auto doc = current.json;
    auto const& oldRows = current.json.at("items");
    std::unordered_map<std::string_view, json const*> bySku;
    bySku.reserve(oldRows.size());
    for (auto const& row : oldRows) bySku.emplace(row.at("skuId").get_ref<std::string const&>(), &row);
    auto rows = json::array();
    for (auto const& item : next.items) {
        auto const iter = bySku.find(item.skuId);
        json overlay = iter == bySku.end() ? json::object() : *iter->second;
        json const known = item;
        for (auto const& field : known.items()) overlay[field.key()] = field.value();
        rows.push_back(std::move(overlay));
    }
    doc["items"] = std::move(rows);
    // A hand-edited digest was never authoritative, but keep it as-is alongside other disk data.
    auto saved = encode(doc, next);
    replaceChecked(name, current.preimage, saved.preimage, false);
    return saved;
}

} // namespace gamemod_tacz::economy::catalog_file
