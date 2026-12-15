#pragma once

#include "covers/CoverValidation.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace bedrockops::covers {

// A UI-only revision bit: always fetch fresh, never write a URL/revision index.
inline constexpr std::uint64_t kDraftRevisionBit = std::uint64_t{1} << 63;

inline constexpr int kMinDiskBudgetMiB = 32;
inline constexpr int kDefaultDiskBudgetMiB = 128;
inline constexpr int kMaxDiskBudgetMiB = 512;

enum class CoverSize { Thumbnail, Preview };
enum class CoverStatus { Hidden, Pending, Ready, Failed };
struct CoverPixels {
    std::uint32_t width{}, height{};
    std::string sha256; // The validated source blob, not the generated PNG.
    std::filesystem::path pngPath;
};

class CoverCache {
public:
    CoverCache();
    ~CoverCache();
    CoverCache(CoverCache const&) = delete;
    CoverCache& operator=(CoverCache const&) = delete;

    // Start and end hand off a new generation without waiting for I/O. Only shutdown joins
    // the worker; use it at module disable/unload, not on each level exit or render.
    void beginSession(std::filesystem::path cacheRoot);
    void endSession();
    void shutdown();

    // Never enabled by a game server. These are local user preferences and default false.
    void setPlayerRemoteAllowed(bool allowed);
    void setPlayerHttpAllowed(bool allowed);
    void setServerHttpAllowed(bool allowed);
    // Local preference, clamped to 32–512 MiB. Applied when the worker next opens the disk cache.
    void setDiskBudgetMiB(int budgetMiB);
    // Callback must be nonblocking: enqueue an authenticated request for the current session.
    void setLocalRequester(std::function<bool(std::string_view sha256)> request);
    void submitLocal(std::string_view sha256, std::vector<std::uint8_t> bytes);
    void failLocal(std::string_view sha256);
    bool isLocalVisible(std::string_view sha256) const;

    // Paint only visible cards. Never performs file/network IO or image decoding. Holding the
    // shared result keeps the validated PNG path alive; don't cache native texture objects here.
    std::shared_ptr<CoverPixels const> request(CoverRef const& ref, CoverSize size);
    // For history: source + digest, no network request of either kind, even on a miss.
    std::shared_ptr<CoverPixels const> requestCached(CoverRef const& ref, CoverSize size);
    // Ready means this exact requested revision passed verification, not an older fallback.
    CoverStatus status(CoverRef const& ref) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

CoverCache& coverCache();

} // namespace bedrockops::covers
