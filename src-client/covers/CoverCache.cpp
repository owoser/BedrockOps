#include "CoverCache.h"
#include "CoverDisk.h"
#include "CoverDownload.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>

namespace bedrockops::covers {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
constexpr std::size_t kSlots = 128;
constexpr std::size_t kMaxResident = 24;
constexpr std::size_t kMaxLocalInFlight = 2;
constexpr auto kVisibility = 1s;
constexpr auto kRemoteSpacing = 250ms;

struct Key {
    CoverSource source{};
    std::string url;
    std::uint64_t revision{};
    std::string digest;
    auto operator<=>(Key const&) const = default;
};

std::optional<Key> makeKey(CoverRef const& ref, bool readOnly, bool remote, bool http) {
    if (ref.source != CoverSource::Local && ref.source != CoverSource::Remote) return {};
    if (ref.source == CoverSource::Remote && !remote) return {};
    if (readOnly || ref.source == CoverSource::Local) {
        if (!isSha256(ref.sha256)) return {};
        return Key{ref.source, {}, 0, ref.sha256};
    }
    if (!ref.revision || (!ref.sha256.empty() && !isSha256(ref.sha256))) return {};
    auto url = validateRemoteUrl(ref.url, http);
    if (!url) return {};
    return Key{ref.source, std::move(url->url), ref.revision, ref.sha256};
}

std::shared_ptr<CoverPixels const> image(detail::Images const& images, CoverSize size) {
    return size == CoverSize::Preview ? images.preview : images.thumbnail;
}
} // namespace

struct CoverCache::Impl {
    enum class Stage { Disk, Download, LocalReady, LocalWait, Decode, Finished };
    struct Record {
        Stage stage{Stage::Disk};
        Time visible{}, liveVisible{}, retryAt{};
        std::uint64_t serial{};
        bool pending{}, failed{}, localAllowed{};
        unsigned failures{};
        detail::Images fresh, fallback;
        std::vector<std::uint8_t> received;
    };

    mutable std::mutex mutex;
    std::condition_variable condition;
    std::map<Key, Record> records;
    std::shared_ptr<std::function<bool(std::string_view)> const> localRequester;
    std::filesystem::path root;
    int diskBudgetMiB{kDefaultDiskBudgetMiB};
    std::thread worker;
    std::atomic<bool> stop{};
    std::atomic<std::uint64_t> generation{}, remotePolicy{};
    std::uint64_t nextSerial{};
    bool active{}, workerFailed{}, remote{}, playerHttp{}, serverHttp{};
    Time nextRemote{};

    void resetRemoteLocked() {
        remotePolicy.fetch_add(1, std::memory_order_release);
        std::erase_if(records, [](auto const& row) { return row.first.source == CoverSource::Remote; });
        condition.notify_one();
    }

    bool visible(Record const& r, Time now) const noexcept { return now - r.visible <= kVisibility; }

    static void failed(Record& r, Time now) {
        r.pending = false;
        r.failed = true;
        r.stage = Stage::Finished;
        r.received.clear();
        r.failures = std::min(r.failures + 1, 6u);
        r.retryAt = now + std::chrono::seconds(1u << r.failures);
    }

    // Called on the draw thread only for visible local covers, never under the cache lock.
    // The callback may be reentrant (e.g. a failed enqueue); no native thing enters the worker.
    std::shared_ptr<CoverPixels const> request(CoverRef const& ref, CoverSize size, bool diskOnly) {
        std::shared_ptr<std::function<bool(std::string_view)> const> send;
        std::string pendingHash;
        std::uint64_t serial{};
        std::shared_ptr<CoverPixels const> result;
        {
            std::unique_lock lock(mutex);
            if (!active) return {};
            auto key = makeKey(ref, diskOnly, remote, playerHttp && serverHttp);
            if (!key) return {};
            auto const now = Clock::now();
            auto it = records.find(*key);
            if (it == records.end()) {
                if (records.size() >= kSlots) {
                    auto oldest = records.end();
                    for (auto scan = records.begin(); scan != records.end(); ++scan) {
                        if (scan->second.pending || visible(scan->second, now)) continue;
                        if (oldest == records.end() || scan->second.visible < oldest->second.visible) oldest = scan;
                    }
                    if (oldest == records.end()) return {};
                    records.erase(oldest);
                }
                it = records.try_emplace(std::move(*key)).first;
                it->second.serial = ++nextSerial;
            }
            auto& r = it->second;
            r.visible = now;
            if (!diskOnly && ref.source == CoverSource::Local) {
                r.liveVisible = now;
                if (!r.localAllowed && r.stage == Stage::Finished && !r.fresh && !r.failures) r.stage = Stage::LocalReady;
                r.localAllowed = true;
                if (r.stage == Stage::LocalWait && now >= r.retryAt) failed(r, now);
                if (r.stage == Stage::LocalReady && localRequester) {
                    auto const waitCount = std::ranges::count_if(records, [](auto const& row) {
                        return row.second.stage == Stage::LocalWait || row.second.stage == Stage::Decode;
                    });
                    if (static_cast<std::size_t>(waitCount) < kMaxLocalInFlight) {
                        r.stage = Stage::LocalWait;
                        r.retryAt = now + 30s;
                        serial = r.serial;
                        pendingHash = it->first.digest;
                        send = localRequester;
                    }
                }
            }
            if (r.stage == Stage::Finished && r.failed && !diskOnly && !r.fresh && now >= r.retryAt) {
                r.stage = ref.source == CoverSource::Local ? Stage::LocalReady : Stage::Disk;
                r.failed = false;
            }
            result = image(r.fresh ? r.fresh : r.fallback, size);
            condition.notify_one();
        }
        if (send) {
            bool queued = false;
            try { queued = (*send)(pendingHash); } catch (...) {}
            if (!queued) {
                std::scoped_lock lock(mutex);
                auto it = records.find(Key{CoverSource::Local, {}, 0, pendingHash});
                if (it != records.end() && it->second.serial == serial && it->second.stage == Stage::LocalWait)
                    failed(it->second, Clock::now());
            }
        }
        return result;
    }

    void trim(Key const& keep) {
        std::size_t resident = std::ranges::count_if(records, [](auto const& row) { return row.second.fresh || row.second.fallback; });
        while (resident > kMaxResident) {
            auto oldest = records.end();
            for (auto it = records.begin(); it != records.end(); ++it) {
                if (it->first == keep || it->second.pending || (!it->second.fresh && !it->second.fallback)) continue;
                if (oldest == records.end() || it->second.visible < oldest->second.visible) oldest = it;
            }
            if (oldest == records.end()) break;
            auto& r = oldest->second;
            r.fallback = {};
            if (r.fresh) { r.fresh = {}; r.stage = Stage::Disk; }
            --resident;
        }
    }

    void loop() {
        std::unique_ptr<detail::CoverDisk> disk;
        std::uint64_t diskGeneration{};
        for (;;) {
            Key key;
            Stage action{};
            std::filesystem::path currentRoot;
            int currentBudgetMiB{};
            std::vector<std::uint8_t> local;
            std::uint64_t run{}, policy{}, serial{};
            {
                std::unique_lock lock(mutex);
                auto eligible = [&](auto const& row, Time now) {
                    if (row.second.pending || !visible(row.second, now)) return false;
                    auto const stage = row.second.stage;
                    return stage == Stage::Disk || (stage == Stage::Decode && now - row.second.liveVisible <= kVisibility)
                        || (stage == Stage::Download && now >= nextRemote);
                };
                condition.wait_for(lock, 100ms, [&] {
                    return stop.load() || (active && std::ranges::any_of(records, [&](auto const& row) { return eligible(row, Clock::now()); }));
                });
                if (stop.load()) return;
                auto const now = Clock::now();
                if (!active) { lock.unlock(); disk.reset(); continue; }
                for (auto& [_, entry] : records) {
                    if (entry.stage == Stage::LocalWait && (now >= entry.retryAt || now - entry.liveVisible > kVisibility)) {
                        failed(entry, now);
                    } else if (entry.stage == Stage::Decode && !entry.pending && now - entry.liveVisible > kVisibility) {
                        entry.received.clear();
                        entry.stage = Stage::Disk;
                    }
                }
                auto selected = records.end();
                for (auto it = records.begin(); it != records.end(); ++it) {
                    if (!eligible(*it, now)) continue;
                    // Prioritize completed local bytes; otherwise process the oldest visible registration first.
                    if (selected == records.end() || (selected->second.stage != Stage::Decode && it->second.stage == Stage::Decode)
                        || ((selected->second.stage == Stage::Decode) == (it->second.stage == Stage::Decode)
                            && it->second.serial < selected->second.serial)) selected = it;
                }
                if (selected == records.end()) continue;
                key = selected->first;
                auto& r = selected->second;
                serial = r.serial;
                action = r.stage;
                r.pending = true;
                if (action == Stage::Decode) local = std::move(r.received);
                if (action == Stage::Download) nextRemote = now + kRemoteSpacing;
                run = generation.load();
                policy = remotePolicy.load();
                currentRoot = root;
                currentBudgetMiB = diskBudgetMiB;
            }
            auto const cancelled = [&] {
                if (stop.load() || generation.load() != run || (key.source == CoverSource::Remote && remotePolicy.load() != policy)) return true;
                std::scoped_lock lock(mutex);
                auto it = records.find(key);
                auto const now = Clock::now();
                return it == records.end() || it->second.serial != serial || !visible(it->second, now)
                    || (action == Stage::Decode && now - it->second.liveVisible > kVisibility);
            };
            detail::Images exact, previous;
            bool wasCancelled = false;
            try {
                if (!cancelled()) {
                    if (!disk || diskGeneration != run) {
                        disk.reset();
                        disk = std::make_unique<detail::CoverDisk>(currentRoot, currentBudgetMiB);
                        diskGeneration = run;
                    }
                    if (!key.url.empty()) {
                        auto url = validateRemoteUrl(key.url, true); // Independent reparse of the normalized queued URL.
                        if (url && !cancelled()) {
                            auto const draft = (key.revision & kDraftRevisionBit) != 0;
                            if (action == Stage::Disk) {
                                if (!draft) {
                                    auto indexed = disk->lookup(*url, key.revision, false);
                                    if (isSha256(indexed) && (key.digest.empty() || key.digest == indexed)) exact = disk->read(key.source, indexed);
                                    if (!exact && !key.digest.empty()) {
                                        // An exact expected content hash can reuse an existing verified remote blob,
                                        // regardless of which URL/revision first supplied those bytes. Drafts always fetch.
                                        exact = disk->read(key.source, key.digest);
                                        if (exact && !cancelled()) disk->remember(*url, key.revision, key.digest);
                                    }
                                    // An OP preview must prove the new bytes before they can be saved.
                                    // Fallback pixels are for published covers only, never for a draft.
                                    if (!exact) previous = disk->read(key.source, disk->lookup(*url, key.revision, true));
                                }
                            } else if (action == Stage::Download) {
                                auto bytes = detail::downloadCover(*url, cancelled);
                                if (!bytes.empty() && !cancelled()) exact = disk->write(key.source, bytes, key.digest, cancelled);
                                if (!draft && exact && !cancelled()) disk->remember(*url, key.revision, exact.thumbnail->sha256);
                            }
                        }
                    } else if (action == Stage::Decode) {
                        exact = disk->write(CoverSource::Local, local, key.digest, cancelled);
                    } else {
                        exact = disk->read(key.source, key.digest);
                    }
                }
                wasCancelled = cancelled();
            } catch (...) { wasCancelled = cancelled(); }
            {
                std::scoped_lock lock(mutex);
                if (generation.load() != run || (key.source == CoverSource::Remote && remotePolicy.load() != policy)) continue;
                auto it = records.find(key);
                if (it == records.end() || it->second.serial != serial) continue;
                auto& r = it->second;
                r.pending = false;
                if (wasCancelled) {
                    r.stage = action == Stage::Decode ? Stage::Disk : action;
                    continue;
                }
                if (exact) {
                    // Wake an existing history miss by source and digest only when actual validated bytes arrive.
                    // A history lookup never schedules an HTTP fetch or a local game-server transfer.
                    if (!key.url.empty()) {
                        auto cached = records.find(Key{key.source, {}, 0, exact.thumbnail->sha256});
                        if (cached != records.end()) {
                            cached->second.fresh = exact;
                            cached->second.failed = false;
                            cached->second.stage = Stage::Finished;
                        }
                    }
                    r.fresh = std::move(exact);
                    r.fallback = {};
                    r.failed = false;
                    r.failures = 0;
                    r.stage = Stage::Finished;
                    trim(key);
                } else if (action == Stage::Disk && !key.url.empty()) {
                    if (previous) r.fallback = std::move(previous);
                    r.stage = Stage::Download;
                    trim(key);
                } else if (action == Stage::Disk && key.source == CoverSource::Local && r.localAllowed) {
                    r.stage = Stage::LocalReady;
                } else if (action == Stage::Disk) {
                    // Cache-only miss: never authorizes a fallback request, local or remote.
                    r.stage = Stage::Finished;
                } else {
                    failed(r, Clock::now());
                }
            }
        }
    }
};

CoverCache::CoverCache() : m(std::make_unique<Impl>()) {}
CoverCache::~CoverCache() { shutdown(); }

void CoverCache::beginSession(std::filesystem::path cacheRoot) {
    std::scoped_lock lock(m->mutex);
    m->generation.fetch_add(1, std::memory_order_release);
    m->records.clear();
    m->serverHttp = false;
    m->root = std::move(cacheRoot);
    m->active = !m->root.empty();
    if (m->active && m->workerFailed && m->worker.joinable()) { m->active = false; return; }
    if (m->active && !m->worker.joinable()) {
        m->stop.store(false);
        m->workerFailed = false;
        try {
            m->worker = std::thread([state = m.get()] {
                try { state->loop(); }
                catch (...) {
                    std::scoped_lock lock(state->mutex);
                    state->workerFailed = true;
                    state->active = false;
                    state->records.clear();
                }
            });
        } catch (...) { m->active = false; }
    }
    m->condition.notify_one();
}

void CoverCache::endSession() {
    std::scoped_lock lock(m->mutex);
    m->generation.fetch_add(1, std::memory_order_release);
    m->active = false;
    m->serverHttp = false;
    m->records.clear();
    m->condition.notify_one();
}

void CoverCache::shutdown() {
    endSession();
    m->stop.store(true);
    m->condition.notify_one();
    if (m->worker.joinable()) m->worker.join();
}

void CoverCache::setPlayerRemoteAllowed(bool allowed) {
    std::scoped_lock lock(m->mutex);
    if (std::exchange(m->remote, allowed) != allowed) m->resetRemoteLocked();
}
void CoverCache::setPlayerHttpAllowed(bool allowed) {
    std::scoped_lock lock(m->mutex);
    if (std::exchange(m->playerHttp, allowed) != allowed) m->resetRemoteLocked();
}
void CoverCache::setServerHttpAllowed(bool allowed) {
    std::scoped_lock lock(m->mutex);
    if (std::exchange(m->serverHttp, allowed) != allowed) m->resetRemoteLocked();
}
void CoverCache::setDiskBudgetMiB(int budgetMiB) {
    std::scoped_lock lock(m->mutex);
    m->diskBudgetMiB = std::clamp(budgetMiB, kMinDiskBudgetMiB, kMaxDiskBudgetMiB);
}
void CoverCache::setLocalRequester(std::function<bool(std::string_view)> requester) {
    std::scoped_lock lock(m->mutex);
    if (requester) m->localRequester = std::make_shared<std::function<bool(std::string_view)> const>(std::move(requester));
    else m->localRequester.reset();
}
void CoverCache::submitLocal(std::string_view sha, std::vector<std::uint8_t> bytes) {
    if (!isSha256(sha)) return;
    std::scoped_lock lock(m->mutex);
    auto it = m->records.find(Key{CoverSource::Local, {}, 0, std::string(sha)});
    if (!m->active || it == m->records.end() || it->second.stage != Impl::Stage::LocalWait) return;
    auto const now = Clock::now();
    if (bytes.empty() || bytes.size() > kMaxImageBytes || now - it->second.liveVisible > kVisibility || now >= it->second.retryAt) {
        Impl::failed(it->second, now);
        return;
    }
    it->second.received = std::move(bytes);
    it->second.stage = Impl::Stage::Decode;
    m->condition.notify_one();
}
void CoverCache::failLocal(std::string_view sha) {
    if (!isSha256(sha)) return;
    std::scoped_lock lock(m->mutex);
    auto it = m->records.find(Key{CoverSource::Local, {}, 0, std::string(sha)});
    if (it != m->records.end() && it->second.stage == Impl::Stage::LocalWait) Impl::failed(it->second, Clock::now());
}
bool CoverCache::isLocalVisible(std::string_view sha) const {
    if (!isSha256(sha)) return false;
    std::scoped_lock lock(m->mutex);
    auto it = m->records.find(Key{CoverSource::Local, {}, 0, std::string(sha)});
    return m->active && it != m->records.end() && it->second.localAllowed && Clock::now() - it->second.liveVisible <= kVisibility;
}

std::shared_ptr<CoverPixels const> CoverCache::request(CoverRef const& ref, CoverSize size) { return m->request(ref, size, false); }
std::shared_ptr<CoverPixels const> CoverCache::requestCached(CoverRef const& ref, CoverSize size) { return m->request(ref, size, true); }
CoverStatus CoverCache::status(CoverRef const& ref) const {
    std::scoped_lock lock(m->mutex);
    if (!m->active) return CoverStatus::Hidden;
    auto key = makeKey(ref, false, m->remote, m->playerHttp && m->serverHttp);
    if (!key) return CoverStatus::Hidden;
    auto const it = m->records.find(*key);
    if (it == m->records.end()) return CoverStatus::Pending;
    if (it->second.fresh) return CoverStatus::Ready;
    return it->second.failed ? CoverStatus::Failed : CoverStatus::Pending;
}

CoverCache& coverCache() { static CoverCache cache; return cache; }

} // namespace bedrockops::covers
