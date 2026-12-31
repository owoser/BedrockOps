#include "arena/MapCoverStore.h"

#include "covers/CoverValidation.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <utility>

namespace gamemod_tacz::map_covers {
namespace {
namespace fs = std::filesystem;
namespace validation = bedrockops::covers;
constexpr std::wstring_view kInbox = L"map_covers";
constexpr std::wstring_view kObjects = L"map_cover_objects";

class Handle {
public:
    explicit Handle(HANDLE value) noexcept : mValue(value) {}
    ~Handle() { if (*this) ::CloseHandle(mValue); }
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    Handle(Handle&& other) noexcept : mValue(std::exchange(other.mValue, INVALID_HANDLE_VALUE)) {}
    explicit operator bool() const noexcept { return mValue != INVALID_HANDLE_VALUE; }
    [[nodiscard]] HANDLE get() const noexcept { return mValue; }
private:
    HANDLE mValue;
};

bool plain(Handle const& handle, bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    return handle && ::GetFileType(handle.get()) == FILE_TYPE_DISK && ::GetFileInformationByHandle(handle.get(), &info)
        && !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))
        && ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory
        && (directory || info.nNumberOfLinks == 1);
}

// Hold every path component without FILE_SHARE_DELETE. Don't canonicalize by following
// links: walk the original absolute path, refusing any reparse point (including junctions).
class HeldDirectory {
public:
    bool open(fs::path const& root, std::wstring_view child, bool createChild) {
        auto const base = fs::absolute(root).lexically_normal();
        auto prefix = base.root_path();
        auto const drive = base.root_name().native();
        if (drive.size() != 2 || drive[1] != L':' || !base.has_root_directory() || !hold(prefix)) return false;
        for (auto const& component : base.relative_path()) {
            if (component.empty()) continue;
            prefix /= component;
            if (!hold(prefix)) return false;
        }
        prefix /= child;
        if (createChild && !::CreateDirectoryW(prefix.c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS) return false;
        if (!hold(prefix)) return false;
        path = std::move(prefix);
        return true;
    }
    fs::path path;
private:
    bool hold(fs::path const& prefix) {
        Handle handle(::CreateFileW(prefix.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!plain(handle, true)) return false;
        mParents.push_back(std::move(handle));
        return true;
    }
    std::vector<Handle> mParents;
};

std::optional<std::vector<std::uint8_t>> readBytes(fs::path const& path) {
    Handle file(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    LARGE_INTEGER length{};
    if (!plain(file, false) || !::GetFileSizeEx(file.get(), &length) || length.QuadPart <= 0
        || static_cast<unsigned long long>(length.QuadPart) > validation::kMaxImageBytes) return std::nullopt;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length.QuadPart));
    DWORD read = 0;
    if (!::ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) || read != bytes.size()) {
        return std::nullopt;
    }
    return bytes;
}

std::optional<std::vector<std::uint8_t>> readObject(fs::path const& path, std::string_view digest) {
    auto bytes = readBytes(path);
    if (!bytes || bytes->size() < 8) return std::nullopt;
    constexpr std::uint8_t pngMagic[]{0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    if (std::memcmp(bytes->data(), pngMagic, sizeof(pngMagic)) != 0
        && !((*bytes)[0] == 0xFF && (*bytes)[1] == 0xD8 && (*bytes)[2] == 0xFF)) return std::nullopt;
    auto const actual = validation::sha256(*bytes);
    if (!actual || *actual != digest) return std::nullopt;
    return bytes;
}

bool publish(fs::path const& finalPath, std::span<const std::uint8_t> bytes, std::string const& digest) {
    static std::atomic_uint32_t sequence = 0;
    auto tmp = finalPath;
    tmp += L"." + std::to_wstring(::GetCurrentProcessId()) + L"." + std::to_wstring(++sequence) + L".tmp";
    // Rename the still-exclusive handle, not a closed path that could be swapped for a reparse point.
    auto const& name = finalPath.native();
    auto const nameBytes = name.size() * sizeof(wchar_t);
    if (nameBytes >= 32767 * sizeof(wchar_t)) return false;
    // Reserve the Win32 path terminator in addition to the counted, non-NUL name.
    auto const infoBytes = offsetof(FILE_RENAME_INFO, FileName) + nameBytes + sizeof(wchar_t);
    auto const buffer = std::make_unique<std::byte[]>(infoBytes);
    auto* rename = ::new (buffer.get()) FILE_RENAME_INFO{};
    rename->FileNameLength = static_cast<DWORD>(nameBytes);
    std::memcpy(rename->FileName, name.data(), nameBytes);
    Handle file(::CreateFileW(tmp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return false;
    DWORD count = 0;
    bool const written = ::WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)
        && count == bytes.size() && ::FlushFileBuffers(file.get());
    if (written && ::SetFileInformationByHandle(file.get(), FileRenameInfo, rename, static_cast<DWORD>(infoBytes))) return true;
    FILE_DISPOSITION_INFO discard{TRUE};
    ::SetFileInformationByHandle(file.get(), FileDispositionInfo, &discard, sizeof(discard));
    // Published digests are immutable; accept a preexisting object only if its bytes match.
    return written && readObject(finalPath, digest).has_value();
}

bool safeDigest(std::string_view digest) {
    return digest.size() == 64 && std::ranges::all_of(digest, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
} // namespace

bool validImportFilename(std::string_view filename) {
    if (filename.empty() || filename.size() > 128) return false;
    auto const dot = filename.find('.');
    if (dot == 0 || dot == std::string_view::npos) return false;
    auto const stem = filename.substr(0, dot);
    if (!std::ranges::all_of(stem, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    })) return false;
    std::string lower(stem);
    for (auto& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    if (lower == "con" || lower == "nul" || lower == "prn" || lower == "aux"
        || (lower.size() == 4 && (lower.starts_with("com") || lower.starts_with("lpt"))
            && lower.back() >= '0' && lower.back() <= '9')) return false;
    std::string ext(filename.substr(dot));
    for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg";
}

std::optional<std::string> importFile(fs::path const& dataDir, std::string_view filename) {
    try {
        if (!validImportFilename(filename)) return std::nullopt;
        HeldDirectory inbox;
        if (!inbox.open(dataDir, kInbox, false)) return std::nullopt;
        auto const bytes = readBytes(inbox.path / filename);
        if (!bytes) return std::nullopt;
        auto const info = validation::validateImage(*bytes);
        if (!info || !safeDigest(info->sha256)) return std::nullopt;
        auto const dot = filename.find('.');
        auto const ext = filename.substr(dot + 1);
        bool const namedPng = ext[0] == 'p' || ext[0] == 'P';
        if (namedPng != (info->format == validation::ImageFormat::Png)) return std::nullopt;
        HeldDirectory objects;
        if (!objects.open(dataDir, kObjects, true) || !publish(objects.path / info->sha256, *bytes, info->sha256)) return std::nullopt;
        return info->sha256;
    } catch (...) { return std::nullopt; }
}

std::optional<std::vector<std::uint8_t>> readImported(fs::path const& dataDir, std::string_view digest) {
    try {
        HeldDirectory objects;
        if (!safeDigest(digest) || !objects.open(dataDir, kObjects, false)) return std::nullopt;
        return readObject(objects.path / digest, digest);
    } catch (...) { return std::nullopt; }
}

} // namespace gamemod_tacz::map_covers
