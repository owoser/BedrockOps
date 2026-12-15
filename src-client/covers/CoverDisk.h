#pragma once

#include "CoverCache.h"

namespace bedrockops::covers::detail {

struct Images {
    std::shared_ptr<CoverPixels const> thumbnail, preview;
    explicit operator bool() const noexcept { return thumbnail && preview; }
};

// Single-worker access only. No server-supplied string may be used as a path.
class CoverDisk {
public:
    explicit CoverDisk(std::filesystem::path root, int budgetMiB = kDefaultDiskBudgetMiB);
    ~CoverDisk();
    CoverDisk(CoverDisk const&) = delete;
    CoverDisk& operator=(CoverDisk const&) = delete;

    Images read(CoverSource source, std::string_view hash);
    Images write(CoverSource source, std::span<std::uint8_t const> bytes, std::string_view expectedHash,
                 std::function<bool()> const& cancelled);
    std::string lookup(RemoteUrl const& url, std::uint64_t revision, bool previous);
    void remember(RemoteUrl const& url, std::uint64_t revision, std::string_view hash);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace bedrockops::covers::detail
