#include "CoverDisk.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <charconv>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

namespace bedrockops::covers::detail {
namespace {
using Microsoft::WRL::ComPtr;
constexpr std::uint64_t kBytesPerMiB = 1024ull * 1024;
constexpr std::size_t kMaxFiles = 4096;

struct Handle {
    HANDLE value{INVALID_HANDLE_VALUE};
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle() = default;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { close(); value = std::exchange(other.value, INVALID_HANDLE_VALUE); }
        return *this;
    }
    ~Handle() { close(); }
    void close() noexcept { if (*this) CloseHandle(std::exchange(value, INVALID_HANDLE_VALUE)); }
    explicit operator bool() const noexcept { return value != INVALID_HANDLE_VALUE; }
};

bool regularFile(Handle const& handle) {
    BY_HANDLE_FILE_INFORMATION info{};
    return handle && GetFileType(handle.value) == FILE_TYPE_DISK && GetFileInformationByHandle(handle.value, &info)
        && (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0
        && info.nNumberOfLinks == 1;
}

std::string urlHash(RemoteUrl const& url) {
    return sha256(std::span(reinterpret_cast<std::uint8_t const*>(url.url.data()), url.url.size())).value_or("");
}

std::string prefixFor(CoverSource source, std::string_view hash) {
    return std::string(source == CoverSource::Local ? "l-" : "r-").append(hash);
}

std::string digestName(std::string_view prefix, std::string_view suffix) {
    return std::string(prefix).append(suffix);
}

class Wic {
public:
    Wic() : mCom(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {
        if (SUCCEEDED(mCom) || mCom == RPC_E_CHANGED_MODE)
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mFactory));
    }
    ~Wic() { mFactory.Reset(); if (SUCCEEDED(mCom)) CoUninitialize(); }

    std::vector<std::uint8_t> scale(std::span<std::uint8_t const> bytes, ImageInfo const& info, UINT wLimit, UINT hLimit) {
        if (!mFactory) return {};
        ComPtr<IWICStream> input;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> inputFrame;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;
        ComPtr<IStream> output;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        UINT width = info.width, height = info.height;
        if (!width || !height || std::uint64_t(width) * height > kMaxImagePixels) return {};
        if (std::uint64_t(width) * hLimit > std::uint64_t(height) * wLimit) {
            if (width > wLimit) { height = std::max(1u, static_cast<UINT>(std::uint64_t(height) * wLimit / width)); width = wLimit; }
        } else if (height > hLimit) {
            width = std::max(1u, static_cast<UINT>(std::uint64_t(width) * hLimit / height)); height = hLimit;
        }
        auto pixels = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(mFactory->CreateStream(&input))
            || FAILED(input->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))
            || FAILED(CoCreateInstance(info.format == ImageFormat::Png ? CLSID_WICPngDecoder : CLSID_WICJpegDecoder, nullptr,
                                       CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder)))
            || FAILED(decoder->Initialize(input.Get(), WICDecodeMetadataCacheOnDemand)) || FAILED(decoder->GetFrame(0, &inputFrame))
            || FAILED(mFactory->CreateBitmapScaler(&scaler))
            || FAILED(scaler->Initialize(inputFrame.Get(), width, height, WICBitmapInterpolationModeFant))
            || FAILED(mFactory->CreateFormatConverter(&converter))
            || FAILED(converter->Initialize(scaler.Get(), pixels, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))
            || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &output))
            || FAILED(mFactory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
            || FAILED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(&frame, nullptr))
            || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(width, height)) || FAILED(frame->SetPixelFormat(&pixels))
            || !IsEqualGUID(pixels, GUID_WICPixelFormat32bppBGRA)
            || FAILED(frame->WriteSource(converter.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
        STATSTG stats{};
        LARGE_INTEGER zero{};
        if (FAILED(output->Stat(&stats, STATFLAG_NONAME)) || stats.cbSize.QuadPart == 0 || stats.cbSize.QuadPart > kMaxImageBytes
            || FAILED(output->Seek(zero, STREAM_SEEK_SET, nullptr))) return {};
        std::vector<std::uint8_t> bytesOut(static_cast<std::size_t>(stats.cbSize.QuadPart));
        ULONG n{};
        if (FAILED(output->Read(bytesOut.data(), static_cast<ULONG>(bytesOut.size()), &n)) || n != bytesOut.size()) return {};
        return bytesOut;
    }
private:
    HRESULT mCom;
    ComPtr<IWICImagingFactory> mFactory;
};

struct File {
    std::string name, group;
    std::uint64_t size{}, time{};
};

bool knownFile(std::string_view name) {
    if (name.starts_with("r-") || name.starts_with("l-"))
        return name.size() > 66 && isSha256(name.substr(2, 64))
            && (name.substr(66) == ".t.png" || name.substr(66) == ".p.png" || name.substr(66) == ".txt");
    if (name.starts_with("u-")) {
        if (name.size() <= 67 || !isSha256(name.substr(2, 64)) || name[66] != '-') return false;
        auto const suffix = name.substr(67);
        return suffix == "last" || (suffix.size() <= 20 && std::ranges::all_of(suffix, [](char c) { return c >= '0' && c <= '9'; }));
    }
    return false;
}
} // namespace

struct CoverDisk::Impl {
    std::uint64_t const budgetBytes;
    std::filesystem::path root;
    std::vector<Handle> pathPins;
    Handle lockFile;
    std::map<std::string, std::pair<std::weak_ptr<CoverPixels const>, std::weak_ptr<CoverPixels const>>> borrowed;

    Impl(std::filesystem::path requested, int budgetMiB)
    : budgetBytes(static_cast<std::uint64_t>(std::clamp(budgetMiB, kMinDiskBudgetMiB, kMaxDiskBudgetMiB)) * kBytesPerMiB) {
        // Reject UNC/device roots and any junction or symlink in the whole route. Keep every
        // directory open without FILE_SHARE_DELETE, so an ancestor cannot be swapped between opens.
        std::error_code error;
        if (requested.empty()) return;
        auto path = std::filesystem::absolute(requested, error).lexically_normal();
        auto const drive = path.root_name().native();
        if (error || drive.size() != 2 || drive[1] != L':' || !path.has_root_directory() || path.relative_path().empty()
            || GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED) return;
        auto pin = [&](std::filesystem::path const& component) {
            Handle h(CreateFileW(component.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            if (!h || !GetFileInformationByHandle(h.value, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
            pathPins.push_back(std::move(h));
            return true;
        };
        auto parent = path.root_path();
        if (!pin(parent)) return;
        for (auto const& component : path.relative_path()) {
            if (component.empty() || component == L"." || component == L".." || component.native().find(L':') != std::wstring::npos) return;
            parent /= component;
            if (!CreateDirectoryW(parent.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return;
            if (!pin(parent)) return;
        }
        lockFile = Handle(CreateFileW((parent / L"lock.bin").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                      FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!regularFile(lockFile)) { lockFile.close(); return; }
        root = std::move(parent);
        if (!prune(0, {})) root.clear();
    }

    std::vector<std::uint8_t> read(std::string const& name, std::size_t cap) const {
        if (root.empty() || !knownFile(name)) return {};
        Handle h(CreateFileW((root / name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        LARGE_INTEGER size{};
        if (!regularFile(h) || !GetFileSizeEx(h.value, &size) || size.QuadPart <= 0 || static_cast<std::uint64_t>(size.QuadPart) > cap) return {};
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
        DWORD got{};
        if (!ReadFile(h.value, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) || got != bytes.size()) return {};
        return bytes;
    }

    bool atomic(std::string const& name, std::span<std::uint8_t const> bytes) const {
        if (root.empty() || !knownFile(name) || bytes.empty()) return false;
        std::uint64_t random{};
        if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&random), sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return false;
        auto const temp = root / ("tmp-" + std::to_string(random));
        auto const target = root / name;
        auto const& destination = target.native();
        auto const nameBytes = destination.size() * sizeof(wchar_t);
        // Win32 also expects a terminated path; FileNameLength excludes that terminator.
        if (destination.size() >= 32767) return false;
        auto const renameBytes = std::max(sizeof(FILE_RENAME_INFO), offsetof(FILE_RENAME_INFO, FileName) + nameBytes + sizeof(wchar_t));
        auto storage = std::make_unique<std::byte[]>(renameBytes);
        auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.get());
        rename->ReplaceIfExists = TRUE;
        rename->FileNameLength = static_cast<DWORD>(nameBytes);
        std::ranges::copy(destination, rename->FileName);
        Handle h(CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!h) return false;
        DWORD written{};
        if (WriteFile(h.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)
            && written == bytes.size() && FlushFileBuffers(h.value)
            && SetFileInformationByHandle(h.value, FileRenameInfo, rename, static_cast<DWORD>(renameBytes))) return true;
        FILE_DISPOSITION_INFO cleanup{TRUE};
        SetFileInformationByHandle(h.value, FileDispositionInfo, &cleanup, sizeof(cleanup));
        return false;
    }

    void touch(std::string const& name) const {
        if (root.empty() || !knownFile(name)) return;
        Handle h(CreateFileW((root / name).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!regularFile(h)) return;
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        SetFileTime(h.value, nullptr, nullptr, &now);
    }

    bool prune(std::uint64_t reserve, std::string_view keep) {
        if (root.empty() || reserve > budgetBytes) return false;
        std::vector<File> files;
        std::uint64_t total{};
        WIN32_FIND_DATAW item{};
        HANDLE enumeration = FindFirstFileW((root / L"*").c_str(), &item);
        if (enumeration == INVALID_HANDLE_VALUE) return false;
        bool ok = true;
        std::size_t count{};
        do {
            if (++count > kMaxFiles * 2) { ok = false; break; }
            std::wstring_view wide(item.cFileName);
            if (wide == L"." || wide == L".." || wide == L"lock.bin") continue;
            if (item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            if (wide.starts_with(L"tmp-") && wide.size() <= 24
                && std::ranges::all_of(wide.substr(4), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
                DeleteFileW((root / wide).c_str());
                continue;
            }
            if (std::ranges::any_of(wide, [](wchar_t c) { return c >= 128; })) continue;
            std::string name(wide.begin(), wide.end());
            if (!knownFile(name)) continue;
            auto const size = (std::uint64_t(item.nFileSizeHigh) << 32) | item.nFileSizeLow;
            auto const time = (std::uint64_t(item.ftLastWriteTime.dwHighDateTime) << 32) | item.ftLastWriteTime.dwLowDateTime;
            if (size > UINT64_MAX - total) { ok = false; break; }
            total += size;
            auto group = name[0] == 'u' ? name : name.substr(0, 66);
            files.push_back({std::move(name), std::move(group), size, time});
        } while (FindNextFileW(enumeration, &item));
        if (ok && GetLastError() != ERROR_NO_MORE_FILES) ok = false;
        FindClose(enumeration);
        if (!ok) return false;
        std::erase_if(borrowed, [](auto const& row) { return row.second.first.expired() && row.second.second.expired(); });
        // All variants of a digest retire together. Either live shared pointer pins the pair.
        std::map<std::string, std::uint64_t> newest;
        for (auto const& file : files) newest[file.group] = std::max(newest[file.group], file.time);
        std::ranges::sort(files, [&](File const& a, File const& b) {
            auto x = newest.at(a.group), y = newest.at(b.group);
            return x == y ? a.group < b.group : x < y;
        });
        std::size_t remaining = files.size();
        for (std::size_t first = 0; first < files.size();) {
            if (total <= budgetBytes - reserve && remaining < kMaxFiles - 4) return true;
            std::size_t last = first + 1;
            while (last < files.size() && files[first].group == files[last].group) ++last;
            auto const& group = files[first].group;
            if (group != keep && !borrowed.contains(group)) {
                for (auto i = first; i != last; ++i) {
                    if (DeleteFileW((root / files[i].name).c_str())) { total -= files[i].size; --remaining; }
                }
            }
            first = last;
        }
        return total <= budgetBytes - reserve && remaining < kMaxFiles - 4;
    }
};

CoverDisk::CoverDisk(std::filesystem::path root, int budgetMiB) : m(std::make_unique<Impl>(std::move(root), budgetMiB)) {}
CoverDisk::~CoverDisk() = default;

Images CoverDisk::read(CoverSource source, std::string_view hash) {
    if (m->root.empty() || !isSha256(hash) || (source != CoverSource::Local && source != CoverSource::Remote)) return {};
    auto const prefix = prefixFor(source, hash);
    if (auto it = m->borrowed.find(prefix); it != m->borrowed.end()) {
        auto thumbnail = it->second.first.lock(), preview = it->second.second.lock();
        if (thumbnail && preview) {
            m->touch(digestName(prefix, ".txt"));
            return {std::move(thumbnail), std::move(preview)};
        }
    }
    auto const manifest = m->read(digestName(prefix, ".txt"), 128);
    if (manifest.size() != 128) return {};
    std::string_view digests(reinterpret_cast<char const*>(manifest.data()), manifest.size());
    using PinnedImage = std::pair<CoverPixels, Handle>;
    auto valid = [&](std::string_view suffix, std::string_view expected, UINT maxWidth, UINT maxHeight) -> std::optional<PinnedImage> {
        auto const name = digestName(prefix, suffix);
        auto const bytes = m->read(name, kMaxImageBytes);
        auto const info = validateImage(bytes);
        if (!info || info->format != ImageFormat::Png || info->sha256 != expected || info->width > maxWidth || info->height > maxHeight) return {};
        auto const path = m->root / name;
        // Deny writers and replacement for the exact file we just validated for as long as a frame borrows it.
        Handle h(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!regularFile(h)) return {};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(h.value, &size) || size.QuadPart != static_cast<LONGLONG>(bytes.size())) return {};
        std::vector<std::uint8_t> check(bytes.size());
        DWORD got{};
        if (!ReadFile(h.value, check.data(), static_cast<DWORD>(check.size()), &got, nullptr) || got != check.size() || check != bytes) return {};
        return PinnedImage{{info->width, info->height, std::string(hash), path}, std::move(h)};
    };
    // One lease owns both files even if the renderer keeps only one size.
    auto thumbnail = valid(".t.png", digests.substr(0, 64), 480, 270);
    auto preview = valid(".p.png", digests.substr(64), 1280, 720);
    if (!thumbnail || !preview) return {};
    m->touch(digestName(prefix, ".txt"));
    auto owner = std::make_shared<std::pair<PinnedImage, PinnedImage>>(std::move(*thumbnail), std::move(*preview));
    auto t = std::shared_ptr<CoverPixels const>(owner, &owner->first.first);
    auto p = std::shared_ptr<CoverPixels const>(owner, &owner->second.first);
    m->borrowed[prefix] = {t, p};
    return {std::move(t), std::move(p)};
}

Images CoverDisk::write(CoverSource source, std::span<std::uint8_t const> bytes, std::string_view expectedHash,
                        std::function<bool()> const& cancelled) {
    if (m->root.empty() || cancelled()) return {};
    auto const info = validateImage(bytes);
    if (!info || (!expectedHash.empty() && expectedHash != info->sha256) || cancelled()) return {};
    if (auto old = read(source, info->sha256)) return old;
    auto const prefix = prefixFor(source, info->sha256);
    Wic wic;
    auto const thumbnail = wic.scale(bytes, *info, 480, 270);
    if (thumbnail.empty() || cancelled()) return {};
    auto const preview = wic.scale(bytes, *info, 1280, 720);
    if (preview.empty() || cancelled()) return {};
    auto tHash = sha256(thumbnail), pHash = sha256(preview);
    if (!tHash || !pHash || cancelled()) return {};
    auto const digests = *tHash + *pHash;
    if (!m->prune(thumbnail.size() + preview.size() + digests.size() + 128, prefix) || cancelled()
        || !m->atomic(digestName(prefix, ".t.png"), thumbnail) || cancelled()
        || !m->atomic(digestName(prefix, ".p.png"), preview) || cancelled()
        || !m->atomic(digestName(prefix, ".txt"), std::span(reinterpret_cast<std::uint8_t const*>(digests.data()), digests.size()))) return {};
    return read(source, info->sha256);
}

std::string CoverDisk::lookup(RemoteUrl const& url, std::uint64_t revision, bool previous) {
    auto const hash = urlHash(url);
    if (hash.empty()) return {};
    auto const name = "u-" + hash + '-' + (previous ? std::string("last") : std::to_string(revision));
    auto const value = m->read(name, 64);
    if (value.size() != 64) return {};
    std::string result(value.begin(), value.end());
    if (!isSha256(result)) return {};
    m->touch(name);
    return result;
}

void CoverDisk::remember(RemoteUrl const& url, std::uint64_t revision, std::string_view digest) {
    if (!isSha256(digest)) return;
    auto const hash = urlHash(url);
    if (hash.empty()) return;
    auto const stem = "u-" + hash + '-';
    auto const bytes = std::span(reinterpret_cast<std::uint8_t const*>(digest.data()), digest.size());
    if (!m->prune(128, {})) return;
    if (!m->atomic(stem + std::to_string(revision), bytes)) return;
    // A temporary administrator preview must not displace the active map's last known good artwork.
    if ((revision & kDraftRevisionBit) == 0) m->atomic(stem + "last", bytes);
}

} // namespace bedrockops::covers::detail
