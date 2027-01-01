#include "ui/CombatSounds.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

namespace fs = std::filesystem;
using gamemod_tacz::client::ui::CombatPack;
using gamemod_tacz::client::ui::CombatSounds;
using gamemod_tacz::client::ui::discoverCombatPacks;

void check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

std::atomic<unsigned long long> tempSerial{};

class TempTree {
    fs::path root_;

public:
    TempTree() {
        std::error_code ec;
        auto const base = fs::temp_directory_path(ec);
        check(!ec, "temporary directory is available");
        auto const stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        for (unsigned attempt = 0; attempt < 128; ++attempt) {
            auto const serial = tempSerial.fetch_add(1, std::memory_order_relaxed);
            auto const candidate = base / ("bo_combat_sounds_" + std::to_string(stamp) + "_"
                                           + std::to_string(serial) + "_" + std::to_string(attempt));
            if (fs::create_directory(candidate, ec)) {
                root_ = candidate;
                return;
            }
            if (ec && ec != std::errc::file_exists) break;
            ec.clear();
        }
        throw std::runtime_error("unable to create temporary combat sound test directory");
    }

    ~TempTree() noexcept {
        if (root_.empty()) return;
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    TempTree(TempTree const&) = delete;
    TempTree& operator=(TempTree const&) = delete;

    [[nodiscard]] fs::path const& path() const noexcept { return root_; }
};

void writeText(fs::path const& path, std::string_view text) {
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    check(stream.is_open(), "test file can be opened for writing");
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    check(stream.good(), "test file content is written");
}

std::string readText(fs::path const& path) {
    std::ifstream stream(path, std::ios::binary);
    check(stream.is_open(), "test file can be opened for reading");
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void copyFile(fs::path const& from, fs::path const& to) {
    check(fs::is_regular_file(from), "source test resource exists");
    if (!to.parent_path().empty()) fs::create_directories(to.parent_path());
    fs::copy_file(from, to, fs::copy_options::overwrite_existing);
}

void copyTree(fs::path const& from, fs::path const& to) {
    check(fs::is_directory(from), "source test directory exists");
    fs::create_directories(to);
    for (auto const& entry : fs::recursive_directory_iterator(from)) {
        auto const relative = entry.path().lexically_relative(from);
        auto const target = to / relative;
        if (entry.is_directory()) {
            fs::create_directories(target);
        } else if (entry.is_regular_file()) {
            copyFile(entry.path(), target);
        }
    }
}

std::string builtinFileName(int index) {
    return std::string("BO-WZ") + std::to_string(index) + ".zip";
}

fs::path prepareModRoot(fs::path const& tempRoot, fs::path const& repoRoot) {
    auto const source = repoRoot / "resources/client/sounds";
    check(fs::is_directory(source / "combat"), "bundled C1 combat sounds exist");
    check(fs::is_directory(source / "packs"), "bundled WZ combat packs directory exists");
    for (int i = 1; i <= 3; ++i) {
        check(fs::is_regular_file(source / "packs" / builtinFileName(i)),
              "bundled WZ1 through WZ3 archives exist");
    }

    auto const modRoot = tempRoot / "mod";
    copyTree(source / "combat", modRoot / "resources/client/sounds/combat");
    copyTree(source / "packs", modRoot / "resources/client/sounds/packs");
    return modRoot;
}

void checkFiveUsableClips(CombatSounds const& bank, std::string_view label) {
    constexpr std::size_t maxSamples = 3u * 44100u;
    for (int slot = 0; slot < CombatSounds::Count; ++slot) {
        check(!bank.pcm[static_cast<std::size_t>(slot)].empty(), label);
        check(bank.pcm[static_cast<std::size_t>(slot)].size() <= maxSamples, label);
    }
}

} // namespace

void testCombatSoundsBuiltinC1AndWZ1To3(std::filesystem::path const& repoRoot) {
    TempTree temp;
    auto const modRoot = prepareModRoot(temp.path(), repoRoot);
    auto const soundsRoot = modRoot / "resources/client/sounds";

    std::string selected = CombatPack::defaultId;
    check(selected == "@builtin:WZ3", "default combat pack id is WZ3");
    auto const packs = discoverCombatPacks(modRoot, selected);

    check(selected == CombatPack::defaultId, "discovery preserves the default WZ3 selection");
    check(packs.size() == 4, "discovery reports C1 plus WZ1 through WZ3");

    struct ExpectedPack {
        std::string_view id;
        std::string_view file;
        std::string_view title;
    };
    std::array<ExpectedPack, 3> const expectedWz{{
        {"@builtin:WZ1", "BO-WZ1.zip", "战区 1 · 经典"},
        {"@builtin:WZ2", "BO-WZ2.zip", "战区 2 · 重击"},
        {"@builtin:WZ3", "BO-WZ3.zip", "战区 3 · 混搭"},
    }};

    check(packs.front().id.empty() && packs.front().builtin, "C1 is the first bundled pack");
    check(packs.front().path == soundsRoot / "combat", "C1 points at the bundled combat directory");
    CombatSounds c1;
    check(c1.load(packs.front().path, true) == CombatSounds::Count, "C1 loads all five clips");
    checkFiveUsableClips(c1, "C1 clips are decoded and bounded");

    for (std::size_t i = 0; i < expectedWz.size(); ++i) {
        auto const& expected = expectedWz[i];
        auto const& pack = packs[i + 1];
        check(pack.id == expected.id, "bundled WZ pack ids are ordered WZ1 through WZ3");
        check(pack.builtin, "bundled WZ packs are marked as built in");
        check(pack.path == soundsRoot / "packs" / std::string(expected.file),
              "bundled WZ pack path matches its archive");

        CombatSounds bank;
        check(bank.load(pack.path) == CombatSounds::Count, "bundled WZ pack loads all five clips");
        check(bank.title == expected.title, "bundled WZ manifest title is loaded");
        checkFiveUsableClips(bank, "bundled WZ clips are decoded and bounded");
    }
}

void testCombatSoundsDiscoverDedupAndReload(std::filesystem::path const& repoRoot) {
    TempTree temp;
    auto const modRoot = prepareModRoot(temp.path(), repoRoot);
    auto const soundsRoot = modRoot / "resources/client/sounds";
    auto const localRoot = modRoot / "soundpacks";
    fs::create_directories(localRoot);

    std::string selected = CombatPack::defaultId;
    auto const baseline = discoverCombatPacks(modRoot, selected);
    check(baseline.size() == 4, "baseline discovery finds only bundled packs");

    // A byte-identical local copy of a bundled archive is skipped and the stored
    // selection is redirected to the bundled pack id.
    copyFile(soundsRoot / "packs/BO-WZ2.zip", localRoot / "BO-WZ2.zip");
    selected = "BO-WZ2.zip";
    auto const deduplicated = discoverCombatPacks(modRoot, selected);
    check(deduplicated.size() == 4, "identical local archive is deduplicated");
    check(selected == "@builtin:WZ2", "deduplicated selection points to the bundled pack");
    check(std::all_of(deduplicated.begin(), deduplicated.end(),
                      [](CombatPack const& pack) { return pack.builtin; }),
          "deduplicated list contains only bundled packs");

    // A same-named archive with different bytes must remain selectable, and
    // local pack folders are still discovered and sorted by id.
    auto const customRoot = localRoot / "Custom";
    fs::create_directories(customRoot / "sounds");
    copyFile(soundsRoot / "combat/hit.wav", customRoot / "sounds/hit.wav");
    writeText(customRoot / "pack.json",
              R"({"format":1,"name":"自定义测试包甲","author":"测试作者","sounds":{"hit":"sounds/hit.wav"}})");
    copyFile(soundsRoot / "packs/BO-WZ1.zip", localRoot / "BO-WZ2.zip");

    selected = "BO-WZ2.zip";
    auto const merged = discoverCombatPacks(modRoot, selected);
    check(merged.size() == 6, "different same-name archive and local directory are both listed");
    check(selected == "BO-WZ2.zip", "different same-name archive remains selected");
    check(merged[4].id == "BO-WZ2.zip" && !merged[4].builtin && merged[4].path == localRoot / "BO-WZ2.zip",
          "same-name different archive is exposed as a local pack");
    check(merged[5].id == "Custom" && !merged[5].builtin && merged[5].path == customRoot,
          "local pack directory is exposed after bundled packs");

    CombatSounds c1;
    check(c1.load(soundsRoot / "combat", true) == CombatSounds::Count, "baseline C1 bank loads");
    auto const c1Pcm = c1.pcm;

    // Reloading a locally edited pack in place must update its PCM and metadata.
    CombatSounds reloaded;
    check(reloaded.load(customRoot) == 1, "partial local pack loads its configured hit clip");
    check(reloaded.title == "自定义测试包甲" && reloaded.author == "测试作者",
          "first local pack metadata is loaded");
    auto const firstHitPcm = reloaded.pcm[CombatSounds::Hit];
    check(!firstHitPcm.empty(), "first local hit clip is decoded");

    copyFile(soundsRoot / "combat/kill.wav", customRoot / "sounds/hit.wav");
    writeText(customRoot / "pack.json",
              R"({"format":1,"name":"自定义测试包乙","author":"测试作者","sounds":{"hit":"sounds/hit.wav"}})");
    check(reloaded.load(customRoot) == 1, "edited local pack reloads successfully");
    check(reloaded.title == "自定义测试包乙", "edited local pack metadata is reloaded");
    check(reloaded.pcm[CombatSounds::Hit] == c1Pcm[CombatSounds::Kill],
          "reloaded hit clip decodes the new file bytes");
    check(reloaded.pcm[CombatSounds::Hit] != firstHitPcm, "reloaded PCM differs from the original file");
    for (int slot = CombatSounds::Kill; slot < CombatSounds::Count; ++slot) {
        check(reloaded.pcm[static_cast<std::size_t>(slot)].empty(),
              "partial pack load does not synthesize clips it did not provide");
    }

    // The real client loads C1 first and overlays a selected partial pack on the
    // same bank, so missing pack entries continue to use the C1 clips.
    CombatSounds fallback;
    check(fallback.load(soundsRoot / "combat", true) == CombatSounds::Count, "fallback bank starts with C1");
    auto const fallbackC1 = fallback.pcm;
    check(fallback.load(customRoot) == 1, "partial local pack overlays C1");
    check(fallback.pcm[CombatSounds::Hit] == c1Pcm[CombatSounds::Kill],
          "provided slot uses the local clip");
    for (int slot = CombatSounds::Kill; slot < CombatSounds::Count; ++slot) {
        check(fallback.pcm[static_cast<std::size_t>(slot)] == fallbackC1[static_cast<std::size_t>(slot)],
              "missing local slots keep their C1 PCM");
    }

    // Discovery is rerun on reload. Removing local entries must restore exactly
    // the four bundled packs without stale entries.
    fs::remove(localRoot / "BO-WZ2.zip");
    fs::remove_all(customRoot);
    selected = CombatPack::defaultId;
    auto const reloadedDiscovery = discoverCombatPacks(modRoot, selected);
    check(reloadedDiscovery.size() == 4, "reload discovery drops removed local packs");
    check(std::all_of(reloadedDiscovery.begin(), reloadedDiscovery.end(),
                      [](CombatPack const& pack) { return pack.builtin; }),
          "reload discovery keeps exactly the bundled packs");
}

void testCombatSoundsExportExampleAndPcmRoundTrip(std::filesystem::path const& repoRoot) {
    TempTree temp;
    auto const modRoot = prepareModRoot(temp.path(), repoRoot);
    auto const soundsRoot = modRoot / "resources/client/sounds";
    auto const exportRoot = modRoot / "soundpacks";
    fs::create_directories(exportRoot);

    CombatSounds source;
    check(source.load(soundsRoot / "packs/BO-WZ3.zip") == CombatSounds::Count,
          "WZ3 source bank loads before export");
    auto const expectedPcm = source.pcm;

    // An existing numbered directory and its sentinel files must never be reused
    // or overwritten by a later export.
    auto const occupied = exportRoot / "BO-Example-01";
    writeText(occupied / "pack.json", "do-not-overwrite-manifest");
    writeText(occupied / "sounds/hit.wav", "do-not-overwrite-clip");

    auto const exportedName = source.exportExample(exportRoot);
    check(exportedName == "BO-Example-02", "export chooses the next free numbered directory");
    check(readText(occupied / "pack.json") == "do-not-overwrite-manifest",
          "existing example manifest is preserved");
    check(readText(occupied / "sounds/hit.wav") == "do-not-overwrite-clip",
          "existing example clip is preserved");

    auto const exportedRoot = exportRoot / exportedName;
    auto const manifestText = readText(exportedRoot / "pack.json");
    auto const manifest = nlohmann::json::parse(manifestText);
    check(manifest.is_object(), "exported manifest is a JSON object");
    check(manifest.value("format", 0) == 1, "exported manifest has format 1");
    check(manifest.value("name", std::string{}) == "我的音效包 02",
          "export uses the generated safe teaching-pack name");
    check(manifest.value("name", std::string{}) != source.title,
          "export ignores the loaded pack name");
    check(manifest.contains("sounds") && manifest.at("sounds").is_object()
              && manifest.at("sounds").size() == std::size_t{5},
          "exported manifest contains all five event clips");

    std::array<std::string_view, 5> const keys{"hit", "kill", "headshot", "assist", "longshot"};
    for (auto const key : keys) {
        auto const value = manifest.at("sounds").value(std::string(key), std::string{});
        check(value == "sounds/" + std::string(key) + ".wav",
              "exported manifest uses canonical clip paths");
        check(fs::is_regular_file(exportedRoot / value), "exported manifest clip exists on disk");
    }

    // Reading the exported pack back must reproduce every decoded PCM sample
    // exactly, not merely a non-empty or matching-length buffer.
    CombatSounds roundTrip;
    check(roundTrip.load(exportedRoot) == CombatSounds::Count, "exported teaching pack reloads five clips");
    check(roundTrip.title == "我的音效包 02", "exported teaching pack title reloads");
    for (int slot = 0; slot < CombatSounds::Count; ++slot) {
        auto const index = static_cast<std::size_t>(slot);
        check(roundTrip.pcm[index] == expectedPcm[index],
              "exported WAV PCM matches the original decoded PCM exactly");
    }

    auto const secondManifest = readText(exportedRoot / "pack.json");
    auto const secondHit = readText(exportedRoot / "sounds/hit.wav");
    auto const secondExport = source.exportExample(exportRoot);
    check(secondExport == "BO-Example-03", "a later export takes another numbered directory");
    check(readText(exportedRoot / "pack.json") == secondManifest,
          "a later export does not overwrite an earlier exported manifest");
    check(readText(exportedRoot / "sounds/hit.wav") == secondHit,
          "a later export does not overwrite an earlier exported clip");

    CombatSounds empty;
    check(empty.exportExample(exportRoot).empty(), "export rejects a bank without usable clips");
    check(!fs::exists(exportRoot / "BO-Example-04"), "failed export does not allocate a directory");
}
