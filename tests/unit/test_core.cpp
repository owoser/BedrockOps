#include "ui/CoverPreferences.h"
#include "ui/TextEdit.h"
#include "ui/TransientFeedback.h"
#include "ui/BotAdminProtocol.h"
#include "ui/AfkAdminProtocol.h"
#include "ui/WeaponPicker.h"
#include "bot/BotPolicy.h"
#include "armory/LoadoutPreviewRules.h"
#include "combat/ShotAttribution.h"
#include "bot/navigation/NavCore.h"
#include "bot/notice/BotNotices.h"
#include "arena/ContainerCodec.h"
#include "arena/DirtyBlockTracker.h"
#include "arena/MapCoverStore.h"
#include "arena/SgpkTemplateCodec.h"
#include "arena/SlotPool.h"
#include "armory/ArmoryManager.h"
#include "armory/LoadoutTypes.h"
#include "armory/PackJson.h"
#include "armory/ProductRules.h"
#include "armory/TaczPackCatalog.h"
#include "armory/ThrowableDefaults.h"
#include "armory/WeaponRules.h"
#include "armory/WhitelistAuditor.h"
#include "core/Base64.h"
#include "core/Config.h"
#include "core/I18n.h"
#include "core/Types.h"
#include "covers/CoverValidation.h"
#include "economy/EconomyService.h"
#include "economy/ShopCatalogFile/CatalogFile.h"
#include "items/FunctionalItems.h"
#include "mode/ObjectiveRules.h"
#include "mode/SpawnSelector.h"
#include "nametags/NameTagRules.h"
#include "net/MapPresentationProtocol.h"
#include "net/ProtocolSchemas.h"
#include "net/ServerTickStats.h"
#include "room/RoomTypes.h"
#include "room/TeamUniformPolicy.h"
#include "storage/JsonStorage.h"
#include "storage/SqliteDb.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <optional>
#include <set>
#include <sqlite3.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_set>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

void testThrowStockAllocationAndReconciliation();
void testThrowContractTablesPermissionsAndDeathFlags();
void testThrowContractReleaseOrdering();
void testBotFlashStrongHoldAndRecovery();
void testBotFlashWeakDelayDoesNotAccumulate();
void testBotFlashDurationAndReset();
void testBotFlashQueryFailure();
void testBotAimViewConeAndAngles();
void testBotAimTurnRateAndShortestArc();
void testBotAimFireToleranceAndScatter();
void testSpectateFlightPolicy();
void testCombatSoundsBuiltinC1AndWZ1To3(std::filesystem::path const&);
void testCombatSoundsDiscoverDedupAndReload(std::filesystem::path const&);
void testCombatSoundsExportExampleAndPcmRoundTrip(std::filesystem::path const&);
void testRoomPopulationByPhase();
void testRoomForfeitPreservesAiMatchesAndStopsWithoutHumans();
void testRoomAfkWarningKickAndResetPolicy();

// DirtyBlockTracker treats states as opaque identities; no Bedrock Block is linked in L0.
class Block {};

namespace {

using namespace gamemod_tacz;

struct TestFailure final : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template <typename T>
std::string formatValue(T const& val) {
    if constexpr (std::is_same_v<T, bool>) {
        return val ? "true" : "false";
    } else if constexpr (std::is_same_v<T, std::string>) {
        return "\"" + val + "\"";
    } else if constexpr (std::is_same_v<T, std::string_view>) {
        return "\"" + std::string(val) + "\"";
    } else if constexpr (std::is_convertible_v<T, char const*>) {
        char const* ptr = val;
        return ptr ? (std::string("\"") + ptr + "\"") : std::string("nullptr");
    } else if constexpr (std::is_arithmetic_v<T>) {
        std::ostringstream oss;
        oss << val;
        return oss.str();
    } else if constexpr (std::is_enum_v<T>) {
        std::ostringstream oss;
        oss << static_cast<long long>(val);
        return oss.str();
    } else {
        return "<value>";
    }
}

void failAt(char const* file, int line, std::string const& msg) {
    std::ostringstream oss;
    oss << file << ":" << line << ": " << msg;
    throw TestFailure(oss.str());
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            failAt(__FILE__, __LINE__, std::string("CHECK failed: ") + #cond);           \
        }                                                                                \
    } while (false)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        auto const& actualVal_   = (actual);                                             \
        auto const& expectedVal_ = (expected);                                           \
        if (!(actualVal_ == expectedVal_)) {                                             \
            failAt(                                                                      \
                __FILE__,                                                                \
                __LINE__,                                                                \
                std::string("CHECK_EQ failed: ") + #actual + " == " + #expected          \
                    + " (actual=" + formatValue(actualVal_)                              \
                    + ", expected=" + formatValue(expectedVal_) + ")"                    \
            );                                                                           \
        }                                                                                \
    } while (false)

#define CHECK_NE(actual, expected)                                                       \
    do {                                                                                 \
        auto const& actualVal_   = (actual);                                             \
        auto const& expectedVal_ = (expected);                                           \
        if (actualVal_ == expectedVal_) {                                                \
            failAt(                                                                      \
                __FILE__,                                                                \
                __LINE__,                                                                \
                std::string("CHECK_NE failed: ") + #actual + " != " + #expected          \
                    + " (both=" + formatValue(actualVal_) + ")"                          \
            );                                                                           \
        }                                                                                \
    } while (false)

#define CHECK_NEAR(actual, expected, eps)                                                \
    do {                                                                                 \
        double const actualVal_   = static_cast<double>(actual);                         \
        double const expectedVal_ = static_cast<double>(expected);                       \
        double const epsVal_      = static_cast<double>(eps);                            \
        if (!(std::fabs(actualVal_ - expectedVal_) <= epsVal_)) {                        \
            failAt(                                                                      \
                __FILE__,                                                                \
                __LINE__,                                                                \
                std::string("CHECK_NEAR failed: ") + #actual + " ~= " + #expected        \
                    + " (actual=" + formatValue(actualVal_)                              \
                    + ", expected=" + formatValue(expectedVal_)                          \
                    + ", eps=" + formatValue(epsVal_) + ")"                              \
            );                                                                           \
        }                                                                                \
    } while (false)

#define CHECK_MSG(cond, msg)                                                              \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            failAt(__FILE__, __LINE__, std::string("CHECK failed: ") + #cond + ": " + (msg)); \
        }                                                                                \
    } while (false)

std::filesystem::path gScratchDir;
std::filesystem::path gRepoRoot;

class TempDirGuard {
public:
    explicit TempDirGuard(std::string_view tag) {
        static uint64_t sCounter = 0;
        std::string const dirName = std::string(tag) + "_" + std::to_string(++sCounter);
        mPath = gScratchDir / JsonStorage::utf8ToPath(dirName);
        std::error_code ec;
        if (!std::filesystem::create_directory(mPath, ec)) {
            throw TestFailure("Failed to create fresh temp dir: " + ec.message());
        }
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(mPath, ec);
    }

    TempDirGuard(TempDirGuard const&)            = delete;
    TempDirGuard& operator=(TempDirGuard const&) = delete;

    [[nodiscard]] std::filesystem::path const& path() const noexcept { return mPath; }

private:
    std::filesystem::path mPath;
};

// ============================================================================
// 1. Base64 Tests
// ============================================================================

void testBase64EmptyAndAscii() {
    CHECK_EQ(base64Encode(""), std::string(""));
    auto decEmpty = base64Decode("");
    CHECK(decEmpty.has_value());
    CHECK_EQ(*decEmpty, std::string(""));

    std::vector<uint8_t> const emptyBytes{};
    CHECK_EQ(base64EncodeBytes(emptyBytes), std::string(""));
    auto decEmptyBytes = base64DecodeBytes("");
    CHECK(decEmptyBytes.has_value());
    CHECK(decEmptyBytes->empty());

    // RFC 4648 Section 10 test vectors
    struct VectorCase {
        std::string_view plain;
        std::string_view encoded;
    };
    constexpr VectorCase kVectors[] = {
        {"f",      "Zg=="    },
        {"fo",     "Zm8="    },
        {"foo",    "Zm9v"    },
        {"foob",   "Zm9vYg=="},
        {"fooba",  "Zm9vYmE="},
        {"foobar", "Zm9vYmFy"},
    };
    for (auto const& tc : kVectors) {
        std::string const enc = base64Encode(tc.plain);
        CHECK_EQ(enc, std::string(tc.encoded));
        auto const dec = base64Decode(enc);
        CHECK(dec.has_value());
        CHECK_EQ(*dec, std::string(tc.plain));
    }

    // UTF-8 Chinese text roundtrip
    std::string const utf8Text = "攻坚训练场 / 靶场 - BedrockOps 100%";
    std::string const encUtf8  = base64Encode(utf8Text);
    CHECK(!encUtf8.empty());
    auto const decUtf8 = base64Decode(encUtf8);
    CHECK(decUtf8.has_value());
    CHECK_EQ(*decUtf8, utf8Text);
}

void testBase64BinaryWithNulsAllBytes() {
    // All 256 byte values 0x00..0xFF
    std::vector<uint8_t> allBytes(256);
    for (size_t i = 0; i < 256; ++i) {
        allBytes[i] = static_cast<uint8_t>(i);
    }

    std::string const encBytes = base64EncodeBytes(allBytes);
    CHECK_EQ(encBytes.size() % 4u, size_t{0});
    auto const decBytes = base64DecodeBytes(encBytes);
    CHECK(decBytes.has_value());
    CHECK(*decBytes == allBytes);

    // Same payload through std::string_view overload (embedded NULs preserved)
    std::string const rawStr(reinterpret_cast<char const*>(allBytes.data()), allBytes.size());
    std::string const encStr = base64Encode(rawStr);
    CHECK_EQ(encStr, encBytes);
    auto const decStr = base64Decode(encStr);
    CHECK(decStr.has_value());
    CHECK_EQ(decStr->size(), size_t{256});
    CHECK(*decStr == rawStr);

    // Explicitly verify padding lengths (len % 3 == 0, 1, 2) with leading/middle/trailing NULs
    std::vector<std::vector<uint8_t>> const nulCases = {
        {0x00},
        {0x00, 0x00},
        {0x00, 0x00, 0x00},
        {0x00, 0xFF, 0x00, 0x01},
        {0xDE, 0x00, 0xAD, 0x00, 0xBE},
        {0x00, 0x01, 0x02, 0x00, 0xFE, 0xFF},
    };
    for (auto const& payload : nulCases) {
        std::string const enc = base64EncodeBytes(payload);
        auto const        dec = base64DecodeBytes(enc);
        CHECK(dec.has_value());
        CHECK(*dec == payload);
    }
}

void testBase64WhitespaceAndInvalidRejection() {
    // Whitespace tolerance: spaces, tabs, CR, LF
    auto const decWs = base64Decode("  \t Zm9v\r\n  YmFy \t\n ");
    CHECK(decWs.has_value());
    CHECK_EQ(*decWs, std::string("foobar"));

    auto const decOnlyWs = base64DecodeBytes(" \t\r\n   ");
    CHECK(decOnlyWs.has_value());
    CHECK(decOnlyWs->empty());

    // Multi-line chunked binary roundtrip
    std::vector<uint8_t> bin{0x00, 0x10, 0x20, 0x30, 0x40, 0x00, 0xFF, 0xFE};
    std::string const    enc = base64EncodeBytes(bin);
    std::string          wrapped;
    for (size_t i = 0; i < enc.size(); ++i) {
        wrapped.push_back(enc[i]);
        if ((i + 1) % 3 == 0) {
            wrapped += "\r\n\t ";
        }
    }
    auto const decWrapped = base64DecodeBytes(wrapped);
    CHECK(decWrapped.has_value());
    CHECK(*decWrapped == bin);

    // Invalid lengths (not multiple of 4 after whitespace removal)
    CHECK(!base64DecodeBytes("A").has_value());
    CHECK(!base64DecodeBytes("AB").has_value());
    CHECK(!base64DecodeBytes("ABC").has_value());
    CHECK(!base64DecodeBytes("Zm9vY").has_value());
    CHECK(!base64Decode("Zg=").has_value());

    // Invalid characters (non-alphabet, URL-safe '-'/'_', UTF-8 bytes)
    CHECK(!base64DecodeBytes("!!!!").has_value());
    CHECK(!base64DecodeBytes("Zm9*YmFy").has_value());
    CHECK(!base64DecodeBytes("Zm9-YmFy").has_value());
    CHECK(!base64DecodeBytes("Zm9_YmFy").has_value());
    CHECK(!base64DecodeBytes("SGVsbG8$").has_value());

    // Invalid / misplaced padding
    CHECK(!base64DecodeBytes("=AAA").has_value());
    CHECK(!base64DecodeBytes("A=AA").has_value());
    CHECK(!base64DecodeBytes("AA=A").has_value());
    CHECK(!base64DecodeBytes("A===").has_value());
    CHECK(!base64DecodeBytes("====").has_value());
    CHECK(!base64DecodeBytes("Zg==Zg==").has_value());
    CHECK(!base64DecodeBytes("Zm8=AAAA").has_value());

    // Non-zero canonical padding bits
    CHECK(!base64DecodeBytes("AB==").has_value()); // v1 = 1 -> (v1 & 0x0F) != 0
    CHECK(!base64DecodeBytes("AAB=").has_value()); // v2 = 1 -> (v2 & 0x03) != 0
}

// ============================================================================
// 2. Types & ArenaBounds Tests
// ============================================================================

void testLocationDistanceAndArenaBounds() {
    Location const a{0, 0.0f, 64.0f, 0.0f, 0.0f, 0.0f};
    Location const b{0, 3.0f, 64.0f, 4.0f, 90.0f, 0.0f};
    Location const c{0, 1.0f, 66.0f, 2.0f, 0.0f, 0.0f};
    Location const otherDim{1, 0.0f, 64.0f, 0.0f, 0.0f, 0.0f};

    CHECK_NEAR(a.distanceTo(a), 0.0f, 1e-6f);
    CHECK_NEAR(a.distanceSqTo(b), 25.0f, 1e-5f);
    CHECK_NEAR(a.distanceTo(b), 5.0f, 1e-5f);
    CHECK_NEAR(a.distanceSqTo(c), 9.0f, 1e-5f);
    CHECK_NEAR(a.distanceTo(c), 3.0f, 1e-5f);

    float const crossDistSq = a.distanceSqTo(otherDim);
    float const crossDist   = a.distanceTo(otherDim);
    CHECK(std::isinf(crossDistSq) && crossDistSq > 0.0f);
    CHECK(std::isinf(crossDist) && crossDist > 0.0f);

    // Disabled ArenaBounds allows everything
    ArenaBounds disabled{};
    disabled.enabled   = false;
    disabled.dimension = 1;
    disabled.minX      = 0.0f;
    disabled.maxX      = 10.0f;
    CHECK(disabled.contains(0, -9999.0f, 500.0f, 9999.0f));
    CHECK(disabled.contains(Location{2, 1000.0f, -200.0f, 1000.0f, 0.0f, 0.0f}));

    // Enabled ArenaBounds with inverted corners
    ArenaBounds bounds{};
    bounds.enabled   = true;
    bounds.dimension = 1;
    bounds.minX      = 50.0f;
    bounds.maxX      = -10.0f;
    bounds.minY      = 120.0f;
    bounds.maxY      = 10.0f;
    bounds.minZ      = 30.0f;
    bounds.maxZ      = -20.0f;

    // contains() handles unnormalized bounds
    CHECK(bounds.contains(1, 0.0f, 65.0f, 0.0f));
    CHECK(!bounds.contains(0, 0.0f, 65.0f, 0.0f)); // wrong dimension

    bounds.normalize();
    CHECK_NEAR(bounds.minX, -10.0f, 1e-6f);
    CHECK_NEAR(bounds.maxX, 50.0f, 1e-6f);
    CHECK_NEAR(bounds.minY, 10.0f, 1e-6f);
    CHECK_NEAR(bounds.maxY, 120.0f, 1e-6f);
    CHECK_NEAR(bounds.minZ, -20.0f, 1e-6f);
    CHECK_NEAR(bounds.maxZ, 30.0f, 1e-6f);

    // Exact boundary inclusion and outside exclusion
    CHECK(bounds.contains(Location{1, -10.0f, 10.0f, -20.0f, 0.0f, 0.0f}));
    CHECK(bounds.contains(Location{1, 50.0f, 120.0f, 30.0f, 45.0f, -10.0f}));
    CHECK(!bounds.contains(Location{1, -10.01f, 65.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!bounds.contains(Location{1, 50.01f, 65.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!bounds.contains(Location{1, 0.0f, 9.99f, 0.0f, 0.0f, 0.0f}));
    CHECK(!bounds.contains(Location{1, 0.0f, 120.01f, 0.0f, 0.0f, 0.0f}));
    CHECK(!bounds.contains(Location{1, 0.0f, 65.0f, -20.01f, 0.0f, 0.0f}));
    CHECK(!bounds.contains(Location{1, 0.0f, 65.0f, 30.01f, 0.0f, 0.0f}));
    CHECK(!bounds.contains(Location{2, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f}));
}

void testTypesJsonRoundtrip() {
    Location const loc{1, 100.5f, 65.25f, -20.5f, 135.0f, -12.5f};
    nlohmann::json const jLoc = loc;
    Location const       locBack = jLoc.get<Location>();
    CHECK(locBack == loc);

    BlockLocation const blk{2, -12, 70, 345};
    nlohmann::json const jBlk = blk;
    CHECK(jBlk.get<BlockLocation>() == blk);

    ArenaBounds bounds{};
    bounds.enabled             = true;
    bounds.dimension           = 1;
    bounds.minX                = -40.5f;
    bounds.minY                = 50.0f;
    bounds.minZ                = -60.25f;
    bounds.maxX                = 40.5f;
    bounds.maxY                = 110.0f;
    bounds.maxZ                = 60.25f;
    bounds.outOfBoundsGraceSec = 8;
    nlohmann::json const jBounds = bounds;
    CHECK(jBounds.get<ArenaBounds>() == bounds);

    // Defensive legacy key fallback ("outOfBoundsGraceS") and partial JSON
    nlohmann::json const jLegacyBounds = {
        {"enabled",           true},
        {"dimension",         1   },
        {"outOfBoundsGraceS", 9   },
    };
    ArenaBounds const parsedLegacy = jLegacyBounds.get<ArenaBounds>();
    CHECK(parsedLegacy.enabled);
    CHECK_EQ(parsedLegacy.dimension, 1);
    CHECK_EQ(parsedLegacy.outOfBoundsGraceSec, 9);

    GlobalLobbyConfig lobby{};
    lobby.configured       = true;
    lobby.spawn            = loc;
    lobby.protectLobby     = false;
    lobby.healOnReturn     = true;
    lobby.giveLobbyCompass = true;
    nlohmann::json const jLobby = lobby;
    CHECK(jLobby.get<GlobalLobbyConfig>() == lobby);

    // UiStylePreference & EffectiveUiMode JSON roundtrip
    nlohmann::json const jPref = UiStylePreference::Chest;
    CHECK_EQ(jPref.get<std::string>(), std::string("chest"));
    CHECK_EQ(jPref.get<UiStylePreference>(), UiStylePreference::Chest);

    nlohmann::json const jMode = EffectiveUiMode::Form;
    CHECK_EQ(jMode.get<std::string>(), std::string("form"));
    CHECK_EQ(jMode.get<EffectiveUiMode>(), EffectiveUiMode::Form);
}

// ============================================================================
// 3. RoomTypes Validation Tests
// ============================================================================

void testRoomProtocolHostConfigAndAction() {
    CHECK_EQ(displayedCombatHealth(0.5f), 1.f);
    CHECK_EQ(displayedCombatHealth(0.01f), 1.f);
    CHECK_EQ(displayedCombatHealth(0.f), 0.f);
    CHECK_EQ(displayedCombatHealth(1.f), 1.f);
    CHECK_EQ(displayedCombatHealth(1.5f), 1.5f);
    CHECK_EQ(displayedCombatHealth(20.f), 20.f);
    using net::HostConfigDto;
    using net::RoomActionType;
    CHECK_EQ(static_cast<std::uint8_t>(RoomActionType::AdminCommand), std::uint8_t{14});
    CHECK_EQ(static_cast<std::uint8_t>(RoomActionType::RespawnNow), std::uint8_t{15});
    CHECK(net::isValidRoomAction(static_cast<std::uint8_t>(RoomActionType::RespawnNow)));
    CHECK(net::isValidRoomAction(19));
    CHECK(net::isValidRoomAction(20));
    CHECK(!net::isValidRoomAction(21));
    CHECK(!net::isValidRoomAction(255));

    nlohmann::json const legacy{{"roomId", "r1"}, {"mode", "dom"}};
    auto cfg = legacy.get<HostConfigDto>();
    CHECK_EQ(cfg.roomState, "waiting");
    CHECK_EQ(cfg.mode, "dom");
    CHECK(cfg.allowThrowables);
    CHECK(cfg.allowHeavyWeapons);
    CHECK(cfg.throwablesAvailable);
    CHECK(cfg.heavyWeaponsAvailable);
    cfg.allowThrowables = false;
    cfg.allowHeavyWeapons = false;
    cfg.throwablesAvailable = false;
    cfg.heavyWeaponsAvailable = true;
    auto const hostRoundtrip = nlohmann::json(cfg).get<HostConfigDto>();
    CHECK(!hostRoundtrip.allowThrowables);
    CHECK(!hostRoundtrip.allowHeavyWeapons);
    CHECK(!hostRoundtrip.throwablesAvailable);
    CHECK(hostRoundtrip.heavyWeaponsAvailable);
    for (auto const state : {RoomState::Waiting, RoomState::Preparing, RoomState::Countdown, RoomState::InGame, RoomState::Ending}) {
        cfg.roomState = toString(state);
        nlohmann::json const snapshot = cfg;
        CHECK_EQ(snapshot.at("roomState").get<std::string>(), std::string(toString(state)));
        CHECK_EQ(snapshot.get<HostConfigDto>().roomState, cfg.roomState);
    }
}

void testHostSpawnProtectionProtocolAndLegacyConfig() {
    using net::HostConfigDto;
    static_assert(std::is_same_v<decltype(HostConfigDto{}.spawnProtectionSec), double>);
    CHECK_EQ(HostConfigDto{}.spawnProtectionSec, 2.5);
    nlohmann::json const legacy{{"roomId", "legacy"}, {"mode", "tdm"}, {"targetScore", 45}};
    auto const old = legacy.get<HostConfigDto>();
    CHECK_EQ(old.spawnProtectionSec, 2.5);
    CHECK_EQ(old.targetScore, 45);
    for (double const seconds : {0.0, 0.5, 1.25, 2.5, 30.0}) {
        auto input = legacy;
        input["spawnProtectionSec"] = seconds;
        auto const parsed = input.get<HostConfigDto>();
        CHECK_EQ(parsed.spawnProtectionSec, seconds);
        nlohmann::json const snapshot = parsed;
        CHECK_EQ(snapshot.at("spawnProtectionSec").get<double>(), seconds);
        CHECK_EQ(snapshot.get<HostConfigDto>().spawnProtectionSec, seconds);
    }
    auto integerInput = legacy;
    integerInput["spawnProtectionSec"] = 3;
    CHECK_EQ(integerInput.get<HostConfigDto>().spawnProtectionSec, 3.0);

    CHECK_EQ(nlohmann::json::object().get<DefaultsConfig>().spawnProtectionSec, 2.5f);
    CHECK_EQ(nlohmann::json::object().get<MatchRules>().spawnProtectionSec, 2.5f);
    for (float const seconds : {0.0f, 0.5f, 2.5f, 30.0f}) {
        nlohmann::json const saved{{"spawnProtectionSec", seconds}};
        auto const defaults = saved.get<DefaultsConfig>();
        auto const rules = saved.get<MatchRules>();
        CHECK_EQ(defaults.spawnProtectionSec, seconds);
        CHECK_EQ(rules.spawnProtectionSec, seconds);
        CHECK_EQ(nlohmann::json(defaults).at("spawnProtectionSec").get<float>(), seconds);
        CHECK_EQ(nlohmann::json(rules).at("spawnProtectionSec").get<float>(), seconds);
    }
}

void testRoomPlayerSpawnProtectionBoundaries() {
    RoomPlayer player;
    CHECK(!player.spawnProtected(0));
    player.alive = true;
    CHECK(!player.spawnProtected(0));
    player.spawnProtectUntilTick = 100;
    CHECK(player.spawnProtected(0));
    CHECK(player.spawnProtected(99));
    CHECK(!player.spawnProtected(100));
    CHECK(!player.spawnProtected(101));
    player.alive = false;
    CHECK(!player.spawnProtected(0));
    CHECK(!player.spawnProtected(99));
    CHECK(!player.spawnProtected(100));
    player.alive = true;
    player.spawnProtectUntilTick = 0;
    CHECK(!player.spawnProtected(0));
    CHECK(!player.spawnProtected(99));
}

void testPlayerCenterProtocolDiscriminators() {
    using net::RoomActionType;
    using net::RoomSyncKind;
    CHECK_EQ(static_cast<std::uint8_t>(RoomActionType::QueryPlayerCenter), std::uint8_t{16});
    CHECK_EQ(static_cast<std::uint8_t>(RoomSyncKind::PlayerCenter), std::uint8_t{6});
    CHECK_EQ(static_cast<std::uint8_t>(RoomSyncKind::AdminSnapshot), std::uint8_t{5});
    for (std::uint8_t kind = 0; kind <= 16; ++kind) CHECK(net::isValidRoomAction(kind));
    CHECK(net::isValidRoomAction(19));
    CHECK(net::isValidRoomAction(20));
    CHECK(!net::isValidRoomAction(21));
}

void testServerTickStatsConversionAndBounds() {
    net::TickWindow window;
    CHECK_EQ(window.sample(20, 500), net::kTickStatsUnavailable);
    CHECK_EQ(window.sample(40, 1500), 2000);
    CHECK_EQ(window.sample(60, 3000), 1333);
    CHECK_EQ(window.sample(80, 3000), net::kTickStatsUnavailable);
    CHECK_EQ(window.sample(0, 4000), net::kTickStatsUnavailable);
    CHECK_EQ(window.sample(40, 6000), 2000);
    CHECK_EQ(net::gameSampleMspt100(0.00432, 20), 432);
    CHECK_EQ(net::gameSampleMspt100(0.070, 13), 7000);
    CHECK_EQ(net::gameSampleMspt100(0.012, 0), net::kTickStatsUnavailable);
    CHECK_EQ(net::tps100FromRealtimeTickMs(75.0), 1333);
    CHECK_EQ(net::mspt100FromGameTickMs(0.0), net::kTickStatsUnavailable);
    CHECK_EQ(net::mspt100FromGameTickMs(0.004), 0);
    CHECK_EQ(net::mspt100FromGameTickMs(0.005), 1);
    CHECK_EQ(net::mspt100FromGameTickMs(49.997), 5000);
    CHECK_EQ(net::tps100FromRealtimeTickMs(50.004), 2000);
    CHECK_EQ(net::tps100FromRealtimeTickMs(0.1), net::kMaxTps100);
    CHECK_EQ(net::mspt100FromGameTickMs(70000.0), net::kMaxMspt100);
    CHECK_EQ(net::tps100FromRealtimeTickMs(0.0), net::kTickStatsUnavailable);
    CHECK_EQ(net::tps100FromRealtimeTickMs(-1.0), net::kTickStatsUnavailable);
    CHECK_EQ(net::mspt100FromGameTickMs(-0.01), net::kTickStatsUnavailable);
    CHECK_EQ(
        net::tps100FromRealtimeTickMs(std::numeric_limits<double>::quiet_NaN()),
        net::kTickStatsUnavailable
    );
    CHECK_EQ(
        net::mspt100FromGameTickMs(std::numeric_limits<double>::infinity()),
        net::kTickStatsUnavailable
    );
}

void testServerTickStatsRefreshAndCapabilityGate() {
    net::ServerTickStats const latest{1875, 345};
    auto const enabled = net::tickStatsForCapability(true, latest);
    CHECK_EQ(enabled.tps100, 1875);
    CHECK_EQ(enabled.mspt100, 345);
    auto const legacy = net::tickStatsForCapability(false, latest);
    CHECK_EQ(legacy.tps100, net::kTickStatsUnavailable);
    CHECK_EQ(legacy.mspt100, net::kTickStatsUnavailable);
    CHECK(net::tickStatsRefreshDue(0));
    CHECK(!net::tickStatsRefreshDue(1));
    CHECK(!net::tickStatsRefreshDue(19));
    CHECK(net::tickStatsRefreshDue(20));
    CHECK(net::tickStatsRefreshDue(40));
}

void testWeaponRulesReserveBonusAndPickupSlot() {
    constexpr int intMax = std::numeric_limits<int>::max();
    constexpr int intMin = std::numeric_limits<int>::min();

    CHECK_EQ(weapon::reserveLimit(1, 1), 1);
    CHECK_EQ(weapon::reserveLimit(30, 6), 180);
    CHECK_EQ(weapon::reserveLimit(1, 32), 32);
    CHECK_EQ(weapon::reserveLimit(12345, 32), 395040);
    CHECK_EQ(weapon::reserveLimit(intMax / 2, 2), intMax - 1);
    CHECK_EQ(weapon::reserveLimit(0, 6), 0);
    CHECK_EQ(weapon::reserveLimit(-1, 6), 0);
    CHECK_EQ(weapon::reserveLimit(intMin, 32), 0);
    CHECK_EQ(weapon::reserveLimit(30, 0), 0);
    CHECK_EQ(weapon::reserveLimit(30, -1), 0);
    CHECK_EQ(weapon::reserveLimit(30, 33), 0);
    CHECK_EQ(weapon::reserveLimit(30, intMin), 0);
    CHECK_EQ(weapon::reserveLimit(intMax, 2), intMax);
    CHECK_EQ(weapon::reserveLimit(intMax / 2 + 1, 2), intMax);
    CHECK_EQ(weapon::reserveLimit(intMax, 32), intMax);

    CHECK_EQ(weapon::bonusRounds(0, 30, 10), 10);
    CHECK_EQ(weapon::bonusRounds(25, 30, 10), 5);
    CHECK_EQ(weapon::bonusRounds(29, 30, 100), 1);
    CHECK_EQ(weapon::bonusRounds(0, 30, 100), 30);
    CHECK_EQ(weapon::bonusRounds(0, intMax, intMax), intMax);
    CHECK_EQ(weapon::bonusRounds(1, intMax, intMax), intMax - 1);
    CHECK_EQ(weapon::bonusRounds(-1, 30, 10), 0);
    CHECK_EQ(weapon::bonusRounds(intMin, 30, 10), 0);
    CHECK_EQ(weapon::bonusRounds(30, 30, 10), 0);
    CHECK_EQ(weapon::bonusRounds(31, 30, 10), 0);
    CHECK_EQ(weapon::bonusRounds(0, 0, 10), 0);
    CHECK_EQ(weapon::bonusRounds(0, -1, 10), 0);
    CHECK_EQ(weapon::bonusRounds(0, 30, 0), 0);
    CHECK_EQ(weapon::bonusRounds(0, 30, -1), 0);

    CHECK_EQ(weapon::pickupSlot(true, true, false), 0);
    CHECK_EQ(weapon::pickupSlot(true, true, true), 1);
    CHECK_EQ(weapon::pickupSlot(true, false, false), 0);
    CHECK_EQ(weapon::pickupSlot(true, false, true), -1);
    CHECK_EQ(weapon::pickupSlot(false, true, false), -1);
    CHECK_EQ(weapon::pickupSlot(false, true, true), 1);
    CHECK_EQ(weapon::pickupSlot(false, false, false), -1);
    CHECK_EQ(weapon::pickupSlot(false, false, true), -1);
}

void testManualRespawnEligibilityAndCooldown() {
    RoomPlayer player;
    CHECK(!canUseManualRespawn(RoomState::InGame, GameModeType::TeamDeathmatch, &player));
    player.respawnAtTick = 160;
    using Action = NativeRespawn::Action;
    auto& recovery = player.nativeRespawn;
    CHECK(recovery.poll(900, true) == Action::Wait);
    recovery.begin(10);
    recovery.begin(40);
    CHECK(!canUseManualRespawn(RoomState::InGame, GameModeType::FreeForAll, &player));
    CHECK(recovery.poll(69, true) == Action::Wait);
    CHECK(recovery.poll(70, false) == Action::Check);
    CHECK(recovery.poll(71, false) == Action::Wait);
    CHECK(recovery.poll(110, false) == Action::Sync);
    CHECK(recovery.poll(210, false) == Action::Timeout);
    CHECK(recovery.poll(211, false) == Action::Wait);
    CHECK(recovery.poll(212, true) == Action::Restore);
    recovery = {};
    recovery.begin(300);
    recovery.observed(305);
    CHECK(recovery.poll(305, true) == Action::Wait);
    CHECK(recovery.poll(306, false) == Action::Wait);
    CHECK(recovery.poll(307, true) == Action::Restore);
    recovery = {};
    recovery.observed(320);
    CHECK(recovery.poll(600, true) == Action::Wait);
    for (auto const mode : {GameModeType::TeamDeathmatch, GameModeType::Domination, GameModeType::FreeForAll}) {
        CHECK(canUseManualRespawn(RoomState::InGame, mode, &player));
    }
    CHECK(!canUseManualRespawn(RoomState::InGame, GameModeType::SearchAndDestroy, &player));
    CHECK(!canUseManualRespawn(RoomState::InGame, GameModeType::TeamDeathmatch, nullptr));
    CHECK(!canUseManualRespawn(RoomState::Countdown, GameModeType::TeamDeathmatch, &player));
    CHECK(!canUseManualRespawn(RoomState::Ending, GameModeType::TeamDeathmatch, &player));
    player.alive = true;
    CHECK(!canUseManualRespawn(RoomState::InGame, GameModeType::TeamDeathmatch, &player));
    player.alive = false;
    player.isBot = true;
    CHECK(!canUseManualRespawn(RoomState::InGame, GameModeType::TeamDeathmatch, &player));

    CHECK_EQ(MatchRules{}.respawnDelaySec, 3);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 100), 3);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 119), 3);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 120), 2);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 140), 1);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 159), 1);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 160), 0);
    CHECK_EQ(respawnCooldownSeconds(player.respawnAtTick, 161), 0);
}

void testOemTemplateGunIdentity() {
    using WhitelistAuditor::matchesTemplateGunIdentity;
    CHECK(matchesTemplateGunIdentity("tacz:m4a1", "tacz:m4a1", "tacz:m4a1"));
    CHECK(!matchesTemplateGunIdentity("tacz:m4a1", "tacz:ak47", "tacz:ak47"));
    CHECK(!matchesTemplateGunIdentity("tacz:m4a1", "tacz:m4a1", "tacz:ak47"));
    CHECK(!matchesTemplateGunIdentity("tacz:m4a1", "tacz:ak47", "tacz:m4a1"));
    CHECK(!matchesTemplateGunIdentity({}, {}, {}));
}

void testCombatShotAttributionRequiresExactRoomAndLife() {
    using combat::ShotProvenance;
    using combat::matchesShotProvenance;
    using combat::killGunId;
    using combat::ownedKillGunId;
    ShotProvenance shot{"attacker-a", "room-a", 7, 11, 900, 1000};
    CHECK(matchesShotProvenance(shot, "attacker-a", "room-a", 7, 11, 900, 1020, 12000));
    CHECK(matchesShotProvenance(shot, "attacker-a", "room-a", 7, 11, 900, 13000, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-a", "room-a", 7, 11, 900, 13001, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-a", "room-b", 7, 11, 900, 1020, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-a", "room-a", 8, 11, 900, 1020, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-a", "room-a", 7, 12, 900, 1020, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-a", "room-a", 7, 11, 901, 1020, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-a", "room-a", 7, 11, 900, 999, 12000));
    CHECK(!matchesShotProvenance(shot, "attacker-b", "room-a", 7, 11, 900, 1020, 12000));
    CHECK_EQ(killGunId("", "tacz:rpg7"), std::string_view{"tacz:rpg7"});
    CHECK_EQ(killGunId("tacz:m320", "tacz:rpg7"), std::string_view{"tacz:m320"});
    std::string hitGun = "tacz:m320";
    std::string shotGun = "tacz:rpg7";
    auto ownedDirect = ownedKillGunId(hitGun, shotGun);
    auto ownedFallback = ownedKillGunId({}, shotGun);
    hitGun.clear();
    shotGun.clear();
    CHECK_EQ(ownedDirect, std::string{"tacz:m320"});
    CHECK_EQ(ownedFallback, std::string{"tacz:rpg7"});
}

void testCombatImmunityPreservesNativeContactAndOtherTargets() {
    using combat::classifyVerifiedDirectHit;
    using combat::combatTargetPolicy;
    using enum combat::TargetPolicy;
    using enum combat::DirectHitDecision;
    auto const teammate = combatTargetPolicy(false, true, true, false, false);
    auto const protectedEnemy = combatTargetPolicy(true, true, false, false, false);
    CHECK(teammate == Immune);
    CHECK(protectedEnemy == Immune);
    for (float base : {0.f, 8.f}) {
        CHECK(classifyVerifiedDirectHit(teammate, base, 2) == SuppressDamage);
        CHECK(classifyVerifiedDirectHit(protectedEnemy, base, 2) == SuppressDamage);
        CHECK(classifyVerifiedDirectHit(Deny, base, 2) == Cancel);
    }
    // Splash checks each target anew, including the shooter. FFA ignores team labels.
    CHECK(combatTargetPolicy(false, true, false, false, false) == Allow);
    CHECK(combatTargetPolicy(false, true, true, true, false) == Allow);
    CHECK(combatTargetPolicy(false, false, true, false, false) == Allow);
    auto const friendlyFire = combatTargetPolicy(false, true, true, false, true);
    CHECK(friendlyFire == Allow);
    CHECK(classifyVerifiedDirectHit(friendlyFire, 8, 2) == RecordHit);
    CHECK(combatTargetPolicy(true, true, true, false, true) == Immune);
    CHECK(combatTargetPolicy(true, false, false, false, true) == Immune);
}

void testCombatDirectHitUsesOnlyLiveDamageAfterVerification() {
    using enum combat::DirectHitDecision;
    auto const decide = [](float base, float multiplier) {
        return combat::classifyVerifiedDirectHit(combat::TargetPolicy::Allow, base, multiplier);
    };
    CHECK(decide(0, 1) == Continue);
    CHECK(decide(0, 2) == Continue);
    CHECK(decide(8, 0) == Continue);
    CHECK(decide(20, 1) == RecordHit);
    CHECK(decide(10, 2) == RecordHit);
    CHECK(decide(0.001f, 1) == RecordHit);
    using Float = std::numeric_limits<float>;
    for (float invalid : {-1.f, Float::quiet_NaN(), Float::infinity(), -Float::infinity()}) {
        CHECK(decide(invalid, 1) == Cancel);
        CHECK(decide(invalid, 0) == Cancel);
        CHECK(decide(0, invalid) == Cancel);
        CHECK(decide(1, invalid) == Cancel);
    }
    CHECK(decide(-1, -1) == Cancel);
    CHECK(decide(Float::max(), 2) == Cancel);
    CHECK(combat::classifyVerifiedDirectHit(combat::TargetPolicy::Immune, Float::quiet_NaN(), 1) == Cancel);
}

void testCombatDirectContactRequiresExactIdentityUntilPost() {
    combat::ContactIdentity const pre{10, 11, 12, 13, 14, 15, 16};
    // Normal and armor-piercing stages share the same exact observation.
    auto const direct = pre;
    CHECK(pre == direct);
    auto changed = direct;
    ++changed.membership;
    CHECK(pre != changed);
    changed = direct;
    ++changed.spawned;
    CHECK(pre != changed);
    changed = direct;
    ++changed.bulletRuntime;
    CHECK(pre != changed);
    CHECK(pre.matchesPost(10, 11, 14, true, 12, 13));
    CHECK(pre.matchesPost(10, 11, 14, false, 0, 0)); // Removed after explosion.
    CHECK(!pre.matchesPost(11, 11, 14, false, 0, 0));
    CHECK(!pre.matchesPost(10, 21, 14, false, 0, 0));
    CHECK(!pre.matchesPost(10, 11, 24, false, 0, 0));
    CHECK(!pre.matchesPost(10, 11, 14, true, 22, 13));
    CHECK(!pre.matchesPost(10, 11, 14, true, 12, 23));
}

void testCombatExplosionContinuationBindsExactChildAndTick() {
    combat::ExplosionContinuation splash;
    combat::ExplosionIdentity const id{101, 5, -14, 77, -19, 83, 0, 1};
    CHECK(id.matchesSource(true, -19, -14, 0, 0));
    CHECK(id.matchesSource(true, -14, -19, 0, 0));
    CHECK(!id.matchesSource(false, -19, -14, 0, 0)); // Ordinary hit, even on this bullet.
    CHECK(!id.matchesSource(true, -19, -1, 0, 0));
    CHECK(!id.matchesSource(true, -1, -14, 0, 0));
    CHECK(!id.matchesSource(true, -19, -19, 0, 0));
    CHECK(!id.matchesSource(true, -19, -14, 1, 0));
    CHECK(!id.matchesSource(true, -19, -14, 0, 1));
    CHECK(!splash.permits(id, false, false)); // No permission from death alone.
    splash.afterSelfKill(id);
    CHECK(splash.permits(id, false, false));
    CHECK(!splash.permits(id, true, false));
    CHECK(!splash.permits(id, false, true));
    auto const rejectChange = [&](auto field) {
        auto other = id;
        ++(other.*field);
        CHECK(!splash.permits(other, false, false));
    };
    using Identity = combat::ExplosionIdentity;
    rejectChange(&Identity::tick);
    rejectChange(&Identity::serial);
    rejectChange(&Identity::bullet);
    rejectChange(&Identity::bulletRuntime);
    rejectChange(&Identity::shooter);
    rejectChange(&Identity::shooterRuntime);
    rejectChange(&Identity::dimension);
    rejectChange(&Identity::team);
    CHECK(splash.permits(id, false, false)); // Multiple victims in the same loop.
    splash.clear();
    CHECK(!splash.permits(id, false, false)); // Same tick after the native component.
}

void testCombatExplosionShooterFirstAndEnemyFirst() {
    combat::ExplosionIdentity const id{101, 5, -14, 77, -19, 83, 0, 1};
    combat::ShotProvenance const shot{"shooter", "room", 9, 3, 80, 100};
    for (bool shooterFirst : {false, true}) {
        combat::ExplosionContinuation splash;
        if (shooterFirst) splash.afterSelfKill(id);
        auto const allowed = [&](std::string_view room, std::uint64_t epoch, std::uint64_t member,
                                 std::uint64_t life, bool sameTeam, bool protectedTarget, bool friendlyFire) {
            return combat::matchesShotProvenance(shot, "shooter", room, epoch, member, life, id.tick, 12000)
                && (!shooterFirst || splash.permits(id, false, false))
                && combat::combatTargetPolicy(protectedTarget, true, sameTeam, false, friendlyFire) == combat::TargetPolicy::Allow;
        };
        CHECK(allowed("room", 9, 3, 80, false, false, false));
        CHECK(!allowed("room", 9, 3, 80, true, false, false));
        CHECK(allowed("room", 9, 3, 80, true, false, true));
        CHECK(!allowed("room", 9, 3, 80, false, true, true));
        CHECK(!allowed("other", 9, 3, 80, false, false, false));
        CHECK(!allowed("room", 10, 3, 80, false, false, false));
        CHECK(!allowed("room", 9, 4, 80, false, false, false));
        CHECK(!allowed("room", 9, 3, 101, false, false, false));
        if (!shooterFirst) splash.afterSelfKill(id);
        splash.clear();
        CHECK(!splash.permits(id, false, false));
    }
}

void testCombatExplosionDoesNotRestartStreak() {
    PlayerMatchStats scored{};
    scored.kills = 3;
    scored.deaths = 1;
    scored.streak = scored.maxStreak = 1;
    for (auto credit : {DamageCredit::Live, DamageCredit::VerifiedThrow}) {
        auto normal = scored;
        preserveEndedStreak(normal, 0, credit);
        CHECK(normal == scored);
    }
    preserveEndedStreak(scored, 0, DamageCredit::SameExplosion);
    CHECK_EQ(scored.kills, 3);
    CHECK_EQ(scored.deaths, 1);
    CHECK_EQ(scored.streak, 0);
    CHECK_EQ(scored.maxStreak, 0);
    scored.maxStreak = 5;
    scored.streak = 1;
    preserveEndedStreak(scored, 5, DamageCredit::SameExplosion);
    CHECK_EQ(scored.maxStreak, 5);
    CHECK_EQ(scored.streak, 0);
}

void testPresetPreviewResolvesFirstHeavyGunWithoutArmoryRow() {
    using armory_preview::isHeavyPresetGun;
    using armory_preview::selectFirstHeavyPresetGun;
    CHECK(isHeavyPresetGun(false, "rpg", "custom:launcher"));
    CHECK(isHeavyPresetGun(false, "rocket_launcher", "custom:launcher"));
    CHECK(isHeavyPresetGun(false, "", "tacz:rpg7"));
    CHECK(isHeavyPresetGun(false, "", "tacz:m320"));
    CHECK(isHeavyPresetGun(true, "", "custom:launcher"));
    CHECK(!isHeavyPresetGun(false, "rifle", "tacz:m4a1"));
    std::string selected;
    CHECK(selectFirstHeavyPresetGun(selected, "tacz:rpg7"));
    CHECK_EQ(selected, std::string{"tacz:rpg7"});
    CHECK(!selectFirstHeavyPresetGun(selected, "tacz:m320"));
    CHECK_EQ(selected, std::string{"tacz:rpg7"});
}

void testTaCZPackGunType() {
    TaczPackCatalog::Gun gun;
    CHECK(gun.gunType.empty());
    CHECK(!gun.isPistol);
    gun.setIndexedType(" \tRIFLE\r\n");
    CHECK_EQ(gun.gunType, "rifle");
    CHECK(!gun.isPistol);
    gun.setIndexedType(" PiStOl ");
    CHECK_EQ(gun.gunType, "pistol");
    CHECK(gun.isPistol);
    gun.setIndexedType("RPG");
    CHECK_EQ(gun.gunType, "rpg");
    CHECK(!gun.isPistol);
    gun.setIndexedType(" \t\r\n\v\f");
    CHECK(gun.gunType.empty());
}

void testFactoryOemDisplayNameDeduplicatesPrefix() {
    using TaczPackCatalog::factoryOemDisplayName;
    auto const zh = [](std::string const& name) { return "原厂" + name; };
    auto const en = [](std::string const& name) { return "Factory " + name; };
    CHECK_EQ(factoryOemDisplayName("战术枪托", zh), "原厂战术枪托");
    CHECK_EQ(factoryOemDisplayName("原厂战术枪托", zh), "原厂战术枪托");
    CHECK_EQ(factoryOemDisplayName("战术枪托（原厂）", zh), "战术枪托（原厂）");
    CHECK_EQ(factoryOemDisplayName("Tactical Stock", en), "Factory Tactical Stock");
    CHECK_EQ(factoryOemDisplayName("fAcToRy Tactical Stock", en), "fAcToRy Tactical Stock");
}

void testArmoryAccessRequiresListingOrOwnership() {
    using namespace armory_access;
    using economy::ShopCategory;
    ArmoryItem scope;
    scope.id = "optics_acog";
    scope.category = ArmoryCategory::Attachment;
    scope.attachmentSlot = AttachmentSlot::Scope;
    scope.taczEntityId = "tacz:scope_acog_ta31";
    economy::ShopCatalog shop;
    std::unordered_set<std::string> owned;
    auto const resolveEntityId = [](std::string_view id) -> std::string_view {
        return id == "scope_acog" ? "tacz:scope_acog_ta31" : std::string_view{};
    };
    auto const noLegacyUnlock = [](std::string_view) { return false; };
    auto const access = [&] { return unlocked(scope, shop, owned, resolveEntityId, noLegacyUnlock); };
    auto const listed = [&] { return resolveProduct(shop, scope, resolveEntityId) != nullptr; };
    CHECK(!access());
    CHECK(!listed());

    auto& product = shop.items.emplace_back();
    product.skuId = "shop_scope_acog";
    product.category = ShopCategory::Attachment;
    product.itemId = "scope_acog";
    product.price = 25;
    product.enabled = false;
    CHECK(!access()); // Unowned, delisted.
    CHECK(!listed());
    owned.insert("scope_acog");
    CHECK(access()); // Historical itemId is neither this armory ID nor this canonical TaCZ ID.
    CHECK(!listed());
    shop.items.front().category = ShopCategory::Tactical;
    CHECK(!access());
    shop.items.front().category = ShopCategory::Attachment;
    shop.items.front().permanent = false;
    CHECK(!access());
    shop.items.front().permanent = true;
    owned.clear();

    product.enabled = true;
    CHECK(listed());
    CHECK(!access()); // On sale, visible but unowned and locked.
    product.price = 0;
    CHECK(access());
    product.enabled = false;
    CHECK(!access()); // Being able to use a free listing did not make it a permanent purchase.
    product.enabled = true;
    product.prerequisiteItemId = "starter";
    CHECK(listed());
    CHECK(!access());
    owned.insert("starter");
    CHECK(!access()); // The prerequisite alone is not a purchase of this item.
    shop.items.clear();
    owned.insert(scope.id);
    CHECK(access());
    owned.erase(scope.id);
    owned.insert(scope.taczEntityId);
    CHECK(access());
    scope.enabled = false;
    CHECK(!access());

    ArmoryItem gun;
    gun.id = "legacy-rifle";
    gun.taczEntityId = "tacz:rifle";
    auto const legacyUnlock = [](std::string_view id) { return id == "legacy-rifle"; };
    CHECK(!unlocked(gun, shop, owned, resolveEntityId, legacyUnlock)); // No implicit zero-kill entitlement.
    gun.requiredKills = 15;
    CHECK(!unlocked(gun, shop, owned, resolveEntityId, noLegacyUnlock));
    CHECK(unlocked(gun, shop, owned, resolveEntityId, legacyUnlock));
}

void testEmptyTeamForfeitJsonDefaultAndOverride() {
    using nlohmann::json;
    CHECK_EQ(MatchRules{}.emptyTeamForfeitSec, 0);
    CHECK_EQ(json::object().get<MatchRules>().emptyTeamForfeitSec, 0);
    auto const configured = json{{"emptyTeamForfeitSec", 15}}.get<MatchRules>();
    CHECK_EQ(configured.emptyTeamForfeitSec, 15);
    CHECK_EQ(json(configured).get<MatchRules>().emptyTeamForfeitSec, 15);
}

void testRoomParamsValidation() {
    std::string err;

    // td with odd maxPlayers=3 MUST FAIL
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 3, 2, 10, 120, err));
    CHECK(!err.empty());

    // Other team modes with odd maxPlayers MUST FAIL
    CHECK(!validateRoomParams(GameModeType::Domination, 5, 2, 10, 120, err));
    CHECK(!err.empty());
    CHECK(!validateRoomParams(GameModeType::SearchAndDestroy, 7, 2, 10, 120, err));
    CHECK(!err.empty());

    // td with maxPlayers=16, minPlayers=2, countdown=10, timeout=120 MUST PASS
    CHECK(validateRoomParams(GameModeType::TeamDeathmatch, 16, 2, 10, 120, err));
    CHECK(err.empty());

    // minPlayers > maxPlayers MUST FAIL
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 4, 6, 10, 120, err));
    CHECK(!err.empty());
    CHECK(!validateRoomParams(GameModeType::FreeForAll, 5, 6, 10, 120, err));
    CHECK(!err.empty());

    // minPlayers < 2 or maxPlayers < 2 MUST FAIL
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 4, 1, 10, 120, err));
    CHECK(!validateRoomParams(GameModeType::FreeForAll, 1, 1, 10, 120, err));

    // ffa with odd maxPlayers=5 MUST PASS
    CHECK(validateRoomParams(GameModeType::FreeForAll, 5, 2, 10, 120, err));
    CHECK(err.empty());
    CHECK(validateRoomParams(GameModeType::FreeForAll, 3, 3, 10, 120, err));
    CHECK(err.empty());

    // Out-of-range countdown MUST FAIL (valid: 3..300)
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 2, 120, err));
    CHECK(!err.empty());
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 301, 120, err));
    CHECK(!err.empty());
    CHECK(validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 3, 120, err));
    CHECK(validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 300, 120, err));

    // Out-of-range timeout MUST FAIL (valid: 10..1800)
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 10, 9, err));
    CHECK(!err.empty());
    CHECK(!validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 10, 1801, err));
    CHECK(!err.empty());
    CHECK(validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 10, 10, err));
    CHECK(validateRoomParams(GameModeType::TeamDeathmatch, 8, 2, 10, 1800, err));
}

void testRoomPointsValidation() {
    auto makeFourSpawns = [](int dim, float baseX) {
        return std::vector<Location>{
            Location{dim, baseX + 0.0f, 65.0f, 0.0f,  0.0f, 0.0f},
            Location{dim, baseX + 4.0f, 65.0f, 0.0f,  0.0f, 0.0f},
            Location{dim, baseX + 0.0f, 65.0f, 4.0f,  0.0f, 0.0f},
            Location{dim, baseX + 4.0f, 65.0f, 4.0f,  0.0f, 0.0f},
        };
    };

    std::string              err;
    std::vector<std::string> warnings;

    // 1) Missing gatherPoint MUST FAIL
    {
        RoomConfig room{};
        room.id                              = "no_gather";
        room.mode                            = GameModeType::TeamDeathmatch;
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());
    }

    // 2) Missing red spawns MUST FAIL
    {
        RoomConfig room{};
        room.id                               = "no_red";
        room.mode                             = GameModeType::TeamDeathmatch;
        room.gatherPoint                      = Location{0, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f};
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());
    }

    // 3) Missing blue spawns MUST FAIL
    {
        RoomConfig room{};
        room.id                              = "no_blue";
        room.mode                            = GameModeType::TeamDeathmatch;
        room.gatherPoint                     = Location{0, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn] = makeFourSpawns(1, -20.0f);
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());
    }

    // 4) Cross-dimension gather(dim 0) + red/blue spawns(dim 1) + bounds(dim 1) MUST PASS with 0 warnings
    {
        RoomConfig room{};
        room.id                               = "cross_dim_ok";
        room.mode                             = GameModeType::TeamDeathmatch;
        room.gatherPoint                      = Location{0, 0.5f, 65.0f, 0.5f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        room.bounds.enabled                   = true;
        room.bounds.dimension                 = 1;
        room.bounds.minX                      = -50.0f;
        room.bounds.maxX                      = 50.0f;
        room.bounds.minY                      = 50.0f;
        room.bounds.maxY                      = 100.0f;
        room.bounds.minZ                      = -50.0f;
        room.bounds.maxZ                      = 50.0f;
        CHECK(validateRoomPoints(room, err, warnings));
        CHECK(err.empty());
        CHECK(warnings.empty());
    }

    // 5) Bounds dim mismatch with spawns MUST FAIL
    {
        RoomConfig room{};
        room.id                               = "bounds_dim_mismatch";
        room.mode                             = GameModeType::TeamDeathmatch;
        room.gatherPoint                      = Location{0, 0.5f, 65.0f, 0.5f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        room.bounds.enabled                   = true;
        room.bounds.dimension                 = 0; // mismatches spawns in dim 1
        room.bounds.minX                      = -50.0f;
        room.bounds.maxX                      = 50.0f;
        room.bounds.minY                      = 50.0f;
        room.bounds.maxY                      = 100.0f;
        room.bounds.minZ                      = -50.0f;
        room.bounds.maxZ                      = 50.0f;
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());
    }

    // 6) Red vs Blue spawn dim mismatch (even without bounds) MUST FAIL
    {
        RoomConfig room{};
        room.id                               = "spawn_dim_mismatch";
        room.mode                             = GameModeType::TeamDeathmatch;
        room.gatherPoint                      = Location{0, 0.5f, 65.0f, 0.5f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(2, 20.0f);
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());
    }

    // 7) <4 spawns per team emits advisory warnings WITHOUT failing
    {
        RoomConfig room{};
        room.id          = "few_spawns_warn";
        room.mode        = GameModeType::TeamDeathmatch;
        room.gatherPoint = Location{0, 0.5f, 65.0f, 0.5f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn] = {
            Location{1, -10.0f, 65.0f, 0.0f, 0.0f, 0.0f},
            Location{1, -14.0f, 65.0f, 0.0f, 0.0f, 0.0f},
        };
        room.rolePoints[PointRole::BlueSpawn] = {
            Location{1, 10.0f, 65.0f, 0.0f, 180.0f, 0.0f},
        };
        CHECK(validateRoomPoints(room, err, warnings));
        CHECK(err.empty());
        CHECK_EQ(warnings.size(), size_t{2});
    }

    // 8) FFA missing neutral_spawn fails; <4 neutral spawns passes with warning
    {
        RoomConfig room{};
        room.id          = "ffa_room";
        room.mode        = GameModeType::FreeForAll;
        room.gatherPoint = Location{0, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f};
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());

        room.rolePoints[PointRole::NeutralSpawn] = {
            Location{1, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f},
            Location{1, 15.0f, 65.0f, 0.0f, 0.0f, 0.0f},
        };
        CHECK(validateRoomPoints(room, err, warnings));
        CHECK(err.empty());
        CHECK_EQ(warnings.size(), size_t{1});
    }

    // 9) Spawn outside bounds produces advisory warning without failing
    {
        RoomConfig room{};
        room.id                               = "oob_spawn_warn";
        room.mode                             = GameModeType::TeamDeathmatch;
        room.gatherPoint                      = Location{0, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        room.bounds.enabled                   = true;
        room.bounds.dimension                 = 1;
        room.bounds.minX                      = -25.0f;
        room.bounds.maxX                      = 10.0f; // blue spawns at x=20..24 are outside
        room.bounds.minY                      = 50.0f;
        room.bounds.maxY                      = 100.0f;
        room.bounds.minZ                      = -25.0f;
        room.bounds.maxZ                      = 25.0f;
        CHECK(validateRoomPoints(room, err, warnings));
        CHECK(err.empty());
        CHECK(!warnings.empty());
    }

    // 10) Domination requires capture_a; missing capture_b/c emits advisory warning only
    {
        RoomConfig room{};
        room.id                               = "dom_room";
        room.mode                             = GameModeType::Domination;
        room.gatherPoint                      = Location{0, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());

        room.rolePoints[PointRole::CaptureA] = {Location{1, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f}};
        CHECK(validateRoomPoints(room, err, warnings));
        CHECK(err.empty());
        CHECK_EQ(warnings.size(), size_t{1});
    }

    // 11) SearchAndDestroy requires bomb_site_a; missing bomb_site_b emits advisory warning only
    {
        RoomConfig room{};
        room.id                               = "snd_room";
        room.mode                             = GameModeType::SearchAndDestroy;
        room.gatherPoint                      = Location{0, 0.0f, 65.0f, 0.0f, 0.0f, 0.0f};
        room.rolePoints[PointRole::RedSpawn]  = makeFourSpawns(1, -20.0f);
        room.rolePoints[PointRole::BlueSpawn] = makeFourSpawns(1, 20.0f);
        CHECK(!validateRoomPoints(room, err, warnings));
        CHECK(!err.empty());

        room.rolePoints[PointRole::BombSiteA] = {Location{1, 5.0f, 65.0f, 5.0f, 0.0f, 0.0f}};
        CHECK(validateRoomPoints(room, err, warnings));
        CHECK(err.empty());
        CHECK_EQ(warnings.size(), size_t{1});
    }
}

// ============================================================================
// 4. SpawnSelector Tests
// ============================================================================

void testSpawnSelectorFarthestFromEnemy() {
    SpawnSelector selector;

    std::vector<Location> const spawns = {
        Location{0, 5.0f,  64.0f, 0.0f, 0.0f, 0.0f}, // dist 5 from origin
        Location{0, 15.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 15
        Location{0, 40.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 40 (farthest)
        Location{0, 22.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 22
    };
    std::vector<Location> const enemies = {
        Location{0, 0.0f, 64.0f, 0.0f, 0.0f, 0.0f},
    };

    auto const idx = selector.selectBestIndex(spawns, enemies, 100);
    CHECK(idx.has_value());
    CHECK_EQ(*idx, size_t{2});

    // Multi-enemy: maximize minimum distance to nearest enemy (EnemyPosition overload)
    selector.reset();
    std::vector<EnemyPosition> const multiEnemies = {
        EnemyPosition{Location{0, 0.0f,  64.0f, 0.0f, 0.0f, 0.0f}},
        EnemyPosition{Location{0, 39.0f, 64.0f, 0.0f, 0.0f, 0.0f}}, // camps spawn 2!
    };
    // Distances to nearest enemy:
    // spawn 0 (x=5): min(5, 34) = 5
    // spawn 1 (x=15): min(15, 24) = 15
    // spawn 2 (x=40): min(40, 1) = 1 (and tooClosePenalty!)
    // spawn 3 (x=22): min(22, 17) = 17  <-- best!
    auto const idxMulti = selector.selectBestIndex(spawns, multiEnemies, 200);
    CHECK(idxMulti.has_value());
    CHECK_EQ(*idxMulti, size_t{3});
}

void testSpawnSelectorRecentReuseRotation() {
    SpawnSelector       selector;
    SpawnSelectorConfig cfg{};
    cfg.recentReuseWindowTicks = 100;
    cfg.recentReusePenalty     = 12.0f;
    cfg.minSafeDistance        = 8.0f;
    cfg.tooClosePenalty        = 25.0f;

    // 4 safe spawns with slight distance spread (< recentReusePenalty) so reuse penalty forces rotation
    std::vector<Location> const spawns = {
        Location{0, 30.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 30
        Location{0, 28.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 28
        Location{0, 26.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 26
        Location{0, 24.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dist 24
    };
    std::vector<Location> const enemies = {
        Location{0, 0.0f, 64.0f, 0.0f, 0.0f, 0.0f},
    };

    auto const s0 = selector.selectBestIndex(spawns, enemies, 100, cfg);
    auto const s1 = selector.selectBestIndex(spawns, enemies, 105, cfg);
    auto const s2 = selector.selectBestIndex(spawns, enemies, 110, cfg);
    auto const s3 = selector.selectBestIndex(spawns, enemies, 115, cfg);

    CHECK(s0.has_value() && s1.has_value() && s2.has_value() && s3.has_value());
    CHECK_EQ(*s0, size_t{0});
    CHECK_EQ(*s1, size_t{1});
    CHECK_EQ(*s2, size_t{2});
    CHECK_EQ(*s3, size_t{3});

    auto const last0 = selector.getLastUsedTick(0);
    CHECK(last0.has_value());
    CHECK_EQ(*last0, uint64_t{100});

    // After reuse window fully expires (tick 250, elapsed >= 100 for all), farthest spawn 0 wins again
    auto const sExpired = selector.selectBestIndex(spawns, enemies, 250, cfg);
    CHECK(sExpired.has_value());
    CHECK_EQ(*sExpired, size_t{0});

    // reset() clears usage history
    selector.reset();
    CHECK(!selector.getLastUsedTick(0).has_value());

    // No-enemy equal-score spawns also rotate 0 -> 1 -> 2 -> 3 instead of spamming index 0
    std::vector<Location> const noEnemies{};
    auto const n0 = selector.selectBestIndex(spawns, noEnemies, 300, cfg);
    auto const n1 = selector.selectBestIndex(spawns, noEnemies, 305, cfg);
    auto const n2 = selector.selectBestIndex(spawns, noEnemies, 310, cfg);
    auto const n3 = selector.selectBestIndex(spawns, noEnemies, 315, cfg);
    CHECK(n0.has_value() && n1.has_value() && n2.has_value() && n3.has_value());
    CHECK_EQ(*n0, size_t{0});
    CHECK_EQ(*n1, size_t{1});
    CHECK_EQ(*n2, size_t{2});
    CHECK_EQ(*n3, size_t{3});
}

void testSpawnSelectorTooClosePenalty() {
    SpawnSelector       selector;
    SpawnSelectorConfig cfg{};
    cfg.recentReuseWindowTicks = 100;
    cfg.recentReusePenalty     = 12.0f;
    cfg.minSafeDistance        = 8.0f;
    cfg.tooClosePenalty        = 25.0f;

    std::vector<Location> const enemies = {
        Location{0, 0.0f, 64.0f, 0.0f, 0.0f, 0.0f},
    };

    Location const unsafeSpawn{0, 5.0f, 64.0f, 0.0f, 0.0f, 0.0f}; // dist 5 < 8
    Location const edgeSafeSpawn{0, 8.0f, 64.0f, 0.0f, 0.0f, 0.0f}; // dist 8 >= 8

    float const unsafeScore = selector.scoreCandidate(0, unsafeSpawn, enemies, 100, cfg);
    float const safeScore   = selector.scoreCandidate(1, edgeSafeSpawn, enemies, 100, cfg);

    CHECK_NEAR(unsafeScore, 5.0f - 25.0f, 1e-4f);
    CHECK_NEAR(safeScore, 8.0f, 1e-4f);

    // Even if safe spawn (dist 10) was just used (penalty ~11.88 -> score -1.88),
    // it MUST still beat an unused too-close spawn (dist 6 -> 6 - 25 = -19.0).
    std::vector<Location> const candidates = {
        Location{0, 10.0f, 64.0f, 0.0f, 0.0f, 0.0f},
        Location{0, 6.0f,  64.0f, 0.0f, 0.0f, 0.0f},
    };
    auto const first  = selector.selectBestIndex(candidates, enemies, 100, cfg);
    auto const second = selector.selectBestIndex(candidates, enemies, 101, cfg);
    CHECK(first.has_value() && second.has_value());
    CHECK_EQ(*first, size_t{0});
    CHECK_EQ(*second, size_t{0});
}

void testSpawnSelectorIgnoresOtherDimensions() {
    SpawnSelector selector;

    std::vector<Location> const spawns = {
        Location{0, 0.0f,  64.0f, 0.0f, 0.0f, 0.0f},
        Location{0, 50.0f, 64.0f, 0.0f, 0.0f, 0.0f},
    };

    // Enemy only in dimension 1 right on top of spawn 0 -> ignored
    std::vector<Location> const otherDimOnly = {
        Location{1, 0.0f, 64.0f, 0.0f, 0.0f, 0.0f},
    };
    float const score0 = selector.scoreCandidate(0, spawns[0], otherDimOnly, 100);
    float const score1 = selector.scoreCandidate(1, spawns[1], otherDimOnly, 100);
    CHECK_NEAR(score0, 1000.0f, 1e-4f);
    CHECK_NEAR(score1, 1000.0f, 1e-4f);

    // Mixed dimensions: dim 1 enemy sits at spawn 0, dim 0 enemy sits near spawn 1 -> must pick spawn 0
    std::vector<Location> const mixedEnemies = {
        Location{1, 0.0f,  64.0f, 0.0f, 0.0f, 0.0f}, // ignored (dim 1)
        Location{0, 48.0f, 64.0f, 0.0f, 0.0f, 0.0f}, // dim 0, dist 2 from spawn 1, dist 48 from spawn 0
    };
    auto const best = selector.selectBestIndex(spawns, mixedEnemies, 100);
    CHECK(best.has_value());
    CHECK_EQ(*best, size_t{0});
}

void testSpawnSelectorExposure() {
    SpawnSelector selector;
    std::vector<Location> const spawns{
        {0, 20.0f, 80.0f, 0.0f, 0.0f, 0.0f},
        {0, 10.0f, 80.0f, 0.0f, 0.0f, 0.0f},
    };
    std::vector<Location> const enemies{{0, 0.0f, 80.0f, 0.0f, 0.0f, 0.0f}};
    std::array const sight{SpawnExposure::Exposed, SpawnExposure::Unconfirmed};
    CHECK_NEAR(selector.scoreCandidate(0, spawns[0], enemies, 100, {}, sight[0]), 0.0f, 1e-4f);
    auto const selected = selector.selectBestIndex(spawns, enemies, 100, {}, sight);
    CHECK(selected && *selected == 1);
    auto const lastUsed = selector.getLastUsedTick(1);
    CHECK(lastUsed && *lastUsed == 100);
    selector.reset();
    auto const unsampled = selector.selectBestIndex(spawns, enemies, 100, {}, std::span(sight).first(1));
    CHECK(unsampled && *unsampled == 0);
    std::vector<Location> const remote{{1, 0.0f, 80.0f, 0.0f, 0.0f, 0.0f}};
    CHECK_NEAR(selector.scoreCandidate(1, spawns[1], remote, 100, {}, SpawnExposure::Exposed), 1000.0f, 1e-4f);
}

void testSpawnSelectorSingleSpawnAndEmptyFallback() {
    SpawnSelector selector;

    std::vector<Location> const emptySpawns{};
    std::vector<Location> const enemies = {Location{0, 10.0f, 64.0f, 10.0f, 0.0f, 0.0f}};
    CHECK(!selector.selectBestIndex(emptySpawns, enemies, 10).has_value());

    // Single spawn with enemy literally standing on it across consecutive ticks
    std::vector<Location> const singleSpawn = {Location{0, 10.0f, 64.0f, 10.0f, 0.0f, 0.0f}};
    for (uint64_t tick = 10; tick <= 13; ++tick) {
        auto const picked = selector.selectBestIndex(singleSpawn, enemies, tick);
        CHECK(picked.has_value());
        CHECK_EQ(*picked, size_t{0});
    }
}

// ============================================================================
// 5. ConfigManager Tests
// ============================================================================

void testAppearancePersistence() {
    TempDirGuard tmp("appearance");
    auto const path = tmp.path() / "config.json";
    nlohmann::json original{{"extension", {1, 2}}, {"nameTags", {{"vendor", 13}}},
                            {"mapCovers", {{"allowHttp", true}, {"extra", "keep"}}}};
    CHECK(JsonStorage::writeJsonAtomic(path, original));
    ConfigManager mgr;
    std::string error;
    CHECK(mgr.load(path, &error));
    CHECK_EQ(mgr.get().nameTags.enemyVisibleSeconds, 2.0);
    CHECK(mgr.get().nameTags.spawnProtectionVisuals);
    CHECK_EQ(mgr.get().nameTags.spawnProtectionColor, "#67FFFF");
    CHECK_EQ(mgr.get().teamAppearance.armorStyle, "full_leather");
    CHECK(JsonStorage::readJsonFile(path) == original);
    auto const rev = mgr.appearanceRevision();
    AppearanceSettings settings;
    settings.nameTags.enemyVisibleSeconds = 3.5;
    settings.nameTags.spawnProtectionVisuals = false;
    settings.nameTags.spawnProtectionColor = "#fF4050";
    settings.teamAppearance.redColor = "#ab0011";
    settings.teamAppearance.applyToBots = false;
    CHECK(mgr.setAppearance(rev, settings, error));
    CHECK(!mgr.setAppearance(rev, {}, error));
    auto const changed = JsonStorage::readJsonFile(path).value();
    CHECK_EQ(changed.at("extension"), original.at("extension"));
    CHECK_EQ(changed.at("mapCovers"), original.at("mapCovers"));
    CHECK_EQ(changed.at("nameTags").at("vendor"), 13);
    CHECK_EQ(changed.at("nameTags").at("spawnProtectionVisuals"), false);
    CHECK_EQ(changed.at("nameTags").at("spawnProtectionColor"), "#fF4050");
    CHECK(!changed.contains("globalLobby"));
    CHECK(mgr.reload());
    CHECK(mgr.get().nameTags == settings.nameTags && mgr.get().teamAppearance == settings.teamAppearance);
    CHECK(!mgr.get().nameTags.spawnProtectionVisuals);
    CHECK(mgr.save());
    CHECK(JsonStorage::readJsonFile(path).value().at("mapCovers") == original.at("mapCovers"));
    auto const current = mgr.appearanceRevision();
    CHECK(JsonStorage::writeJsonAtomic(path, original));
    CHECK(!mgr.setAppearance(current, {}, error));
    CHECK(JsonStorage::readJsonFile(path) == original);
    original["nameTags"]["enabled"] = 1;
    CHECK(JsonStorage::writeJsonAtomic(path, original));
    CHECK(!mgr.reload(&error));
    CHECK_EQ(mgr.appearanceRevision(), current);
    CHECK_EQ(mgr.get().nameTags.enemyVisibleSeconds, 3.5);
}

void testAppearanceValidation() {
    nlohmann::json packet{{"nameTags", NameTagConfig{}}, {"teamAppearance", TeamAppearanceConfig{}}};
    CHECK(AppearanceSettings::read(packet));
    auto const rejects = [&](char const* group, char const* key, nlohmann::json value) {
        auto copy = packet;
        copy[group][key] = std::move(value);
        CHECK(!AppearanceSettings::read(copy));
    };
    rejects("nameTags", "enemyVisibleSeconds", 0.0);
    rejects("nameTags", "enemyVisibleSeconds", 10.01);
    rejects("nameTags", "enemyVisibleSeconds", "2");
    rejects("nameTags", "enemyThroughWalls", true);
    rejects("nameTags", "revealOnSight", 1);
    rejects("nameTags", "spawnProtectionVisuals", 1);
    auto legacy = packet;
    rejects("nameTags", "spawnProtectionColor", "#FF005G");
    rejects("nameTags", "spawnProtectionColor", "#FF0055AA");
    rejects("nameTags", "spawnProtectionColor", 0);
    legacy.at("nameTags").erase("spawnProtectionColor");
    CHECK(!AppearanceSettings::read(legacy));
    auto const oldColor = AppearanceSettings::read(legacy, true);
    CHECK(oldColor && oldColor->nameTags.spawnProtectionColor == "#67FFFF");
    legacy.at("nameTags").erase("spawnProtectionVisuals");
    CHECK(!AppearanceSettings::read(legacy));
    auto const oldDisk = AppearanceSettings::read(legacy, true);
    CHECK(oldDisk.has_value());
    CHECK(oldDisk->nameTags.spawnProtectionVisuals);
    rejects("teamAppearance", "redColor", "#2266ee");
    rejects("teamAppearance", "blueColor", "#11ZZ00");
    rejects("teamAppearance", "armorStyle", "diamond");
    packet.at("nameTags").erase("showBotNameTags");
    CHECK(!AppearanceSettings::read(packet));
}

void testConfigManagerDefaultsInvariantsAndPersistence() {
    TempDirGuard tmp("config");
    auto const   cfgPath = tmp.path() / "nested" / "config.json";
    CHECK(!std::filesystem::exists(cfgPath));

    ConfigManager mgr;
    std::string   err;
    CHECK(mgr.load(cfgPath, &err));
    CHECK(err.empty());
    CHECK(std::filesystem::exists(cfgPath));
    CHECK_EQ(mgr.get().schemaVersion, 1);
    CHECK_EQ(mgr.get().ui.chestOpenDelayTicks, 7);
    CHECK(!mgr.get().globalLobby.configured);
    CHECK(!mgr.get().tacz.provideSpareAmmoInBoxes);
    CHECK_EQ(mgr.get().tacz.defaultAmmoBoxLevel, 1);
    CHECK_EQ(mgr.get().tacz.primaryReserveMagazines, 6);
    CHECK_EQ(mgr.get().tacz.secondaryReserveMagazines, 3);

    // Enforce chestOpenDelayTicks >= 7 (and maxCustomSlotsPerPlayer in [1, 5]) on load
    {
        nlohmann::json tampered = mgr.get();
        tampered["ui"]["chestOpenDelayTicks"]        = 2;
        tampered["loadout"]["maxCustomSlotsPerPlayer"] = 99;
        tampered["tacz"]["provideSpareAmmoInBoxes"]    = true;
        tampered["tacz"]["defaultAmmoBoxLevel"]        = 99;
        CHECK(JsonStorage::writeJsonAtomic(cfgPath, tampered, &err));

        ConfigManager clampedMgr;
        CHECK(clampedMgr.load(cfgPath, &err));
        CHECK_EQ(clampedMgr.get().ui.chestOpenDelayTicks, 7);
        CHECK_EQ(clampedMgr.get().loadout.maxCustomSlotsPerPlayer, 5);
        CHECK(clampedMgr.get().tacz.provideSpareAmmoInBoxes);
        CHECK_EQ(clampedMgr.get().tacz.defaultAmmoBoxLevel, 2);
    }

    // Also test negative value clamped to 7 and higher value (>7) preserved
    {
        nlohmann::json jNeg = PluginConfig{};
        jNeg["ui"]["chestOpenDelayTicks"] = -5;
        CHECK(JsonStorage::writeJsonAtomic(cfgPath, jNeg, &err));
        ConfigManager negMgr;
        CHECK(negMgr.load(cfgPath, &err));
        CHECK_EQ(negMgr.get().ui.chestOpenDelayTicks, 7);

        nlohmann::json jHigh = PluginConfig{};
        jHigh["ui"]["chestOpenDelayTicks"] = 12;
        CHECK(JsonStorage::writeJsonAtomic(cfgPath, jHigh, &err));
        ConfigManager highMgr;
        CHECK(highMgr.load(cfgPath, &err));
        CHECK_EQ(highMgr.get().ui.chestOpenDelayTicks, 12);
    }

    // Persist setGlobalLobby and verify identical reload
    Location const expectedLobby{1, 100.5f, 65.0f, -20.5f, 90.0f, 0.0f};
    CHECK(mgr.setGlobalLobby(expectedLobby, &err));
    CHECK(err.empty());
    CHECK(mgr.get().globalLobby.configured);
    CHECK(mgr.get().globalLobby.spawn == expectedLobby);

    PluginConfig const snapshotBeforeReload = mgr.get();
    CHECK(mgr.reload(&err));
    CHECK(err.empty());
    CHECK(mgr.get() == snapshotBeforeReload);
    CHECK(mgr.get().globalLobby.configured);
    CHECK(mgr.get().globalLobby.spawn == expectedLobby);

    ConfigManager freshMgr;
    CHECK(freshMgr.load(cfgPath, &err));
    CHECK(err.empty());
    CHECK(freshMgr.get() == snapshotBeforeReload);
    CHECK(freshMgr.get().globalLobby.spawn == expectedLobby);
}

void testTaczReserveConfigDefaultsAndSerialization() {
    TaczConfig const defaults;
    CHECK_EQ(defaults.primaryReserveMagazines, 6);
    CHECK_EQ(defaults.secondaryReserveMagazines, 3);

    nlohmann::json const encodedDefaults = defaults;
    CHECK_EQ(encodedDefaults.at("primaryReserveMagazines").get<int>(), 6);
    CHECK_EQ(encodedDefaults.at("secondaryReserveMagazines").get<int>(), 3);

    TaczConfig custom;
    custom.primaryReserveMagazines = 8;
    custom.secondaryReserveMagazines = 2;
    nlohmann::json const encodedCustom = custom;
    auto const decodedCustom = encodedCustom.get<TaczConfig>();
    CHECK_EQ(decodedCustom.primaryReserveMagazines, 8);
    CHECK_EQ(decodedCustom.secondaryReserveMagazines, 2);
    CHECK(decodedCustom == custom);

    nlohmann::json const legacy{{"provideSpareAmmoInBoxes", true}};
    auto const legacyLoaded = legacy.get<TaczConfig>();
    CHECK(legacyLoaded.provideSpareAmmoInBoxes);
    CHECK_EQ(legacyLoaded.primaryReserveMagazines, 6);
    CHECK_EQ(legacyLoaded.secondaryReserveMagazines, 3);
}

void testReserveConfigCasPersistenceAndPreservation() {
    TempDirGuard tmp("reserve_config_cas");
    auto const path = tmp.path() / "config.json";
    nlohmann::json const original{
        {"extension", {{"vendor", 1}}},
        {"nameTags", {{"vendor", 13}}},
        {"mapCovers", {{"allowHttp", true}, {"extra", "keep"}}},
        {"tacz", {{"provideSpareAmmoInBoxes", true}, {"vendor", {{"keep", 7}}}}}
    };
    CHECK(JsonStorage::writeJsonAtomic(path, original));

    ConfigManager mgr;
    std::string error;
    CHECK(mgr.load(path, &error));
    CHECK(error.empty());
    CHECK(mgr.get().tacz.provideSpareAmmoInBoxes);
    CHECK_EQ(mgr.get().tacz.primaryReserveMagazines, 6);
    CHECK_EQ(mgr.get().tacz.secondaryReserveMagazines, 3);
    auto const initialRevision = mgr.reserveRevision();
    CHECK(initialRevision > 0);
    CHECK(JsonStorage::readJsonFile(path) == original);

    CHECK(!mgr.setReserve(0, 8, 2, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.reserveRevision(), initialRevision);
    error.clear();
    CHECK(!mgr.setReserve(initialRevision, 0, 2, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.reserveRevision(), initialRevision);
    error.clear();
    CHECK(!mgr.setReserve(initialRevision, 33, 2, error));
    CHECK(!error.empty());
    error.clear();
    CHECK(!mgr.setReserve(initialRevision, 8, 0, error));
    CHECK(!error.empty());
    error.clear();
    CHECK(!mgr.setReserve(initialRevision, 8, 33, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.reserveRevision(), initialRevision);
    CHECK(JsonStorage::readJsonFile(path) == original);

    CHECK(mgr.setReserve(initialRevision, 8, 2, error));
    CHECK(error.empty());
    CHECK_EQ(mgr.get().tacz.primaryReserveMagazines, 8);
    CHECK_EQ(mgr.get().tacz.secondaryReserveMagazines, 2);
    CHECK_EQ(mgr.reserveRevision(), initialRevision + 1);
    auto const changed = JsonStorage::readJsonFile(path).value();
    CHECK_EQ(changed.at("tacz").at("primaryReserveMagazines").get<int>(), 8);
    CHECK_EQ(changed.at("tacz").at("secondaryReserveMagazines").get<int>(), 2);
    CHECK_EQ(changed.at("extension"), original.at("extension"));
    CHECK_EQ(changed.at("nameTags"), original.at("nameTags"));
    CHECK_EQ(changed.at("mapCovers"), original.at("mapCovers"));
    CHECK(changed.at("tacz").at("provideSpareAmmoInBoxes").get<bool>());
    CHECK_EQ(changed.at("tacz").at("vendor").at("keep").get<int>(), 7);
    CHECK(!changed.contains("globalLobby"));
    CHECK(!changed.contains("ui"));

    auto const afterSave = mgr.reserveRevision();
    error.clear();
    CHECK(!mgr.setReserve(initialRevision, 7, 3, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.reserveRevision(), afterSave);
    CHECK(JsonStorage::readJsonFile(path).value() == changed);

    // An unrelated in-memory edit is not flushed by a reserve-only patch.
    mgr.mutableConfig().ui.chestOpenDelayTicks = 9;
    CHECK(mgr.setReserve(afterSave, 10, 4, error));
    CHECK(error.empty());
    CHECK_EQ(mgr.get().ui.chestOpenDelayTicks, 9);
    CHECK_EQ(mgr.get().tacz.primaryReserveMagazines, 10);
    CHECK_EQ(mgr.get().tacz.secondaryReserveMagazines, 4);
    auto const patched = JsonStorage::readJsonFile(path).value();
    CHECK_EQ(patched.at("tacz").at("primaryReserveMagazines").get<int>(), 10);
    CHECK_EQ(patched.at("tacz").at("secondaryReserveMagazines").get<int>(), 4);
    CHECK(!patched.contains("ui"));

    // A concurrent disk change is detected before writing and remains untouched.
    auto external = patched;
    external["tacz"]["provideSpareAmmoInBoxes"] = false;
    external["externalOnly"] = {{"changed", true}};
    CHECK(JsonStorage::writeJsonAtomic(path, external));
    auto const latest = mgr.reserveRevision();
    error.clear();
    CHECK(!mgr.setReserve(latest, 11, 5, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.reserveRevision(), latest);
    CHECK_EQ(mgr.get().tacz.primaryReserveMagazines, 10);
    CHECK_EQ(mgr.get().tacz.secondaryReserveMagazines, 4);
    CHECK(JsonStorage::readJsonFile(path).value() == external);

    // Reload advances the revision, makes the old token stale, and a later
    // reserve-only patch still preserves unknown disk fields.
    error.clear();
    CHECK(mgr.reload(&error));
    CHECK(error.empty());
    CHECK(mgr.reserveRevision() > latest);
    CHECK(!mgr.get().tacz.provideSpareAmmoInBoxes);
    auto const reloadedRevision = mgr.reserveRevision();
    error.clear();
    CHECK(!mgr.setReserve(latest, 12, 6, error));
    CHECK(!error.empty());
    CHECK_EQ(mgr.reserveRevision(), reloadedRevision);
    CHECK(mgr.setReserve(reloadedRevision, 12, 6, error));
    CHECK(error.empty());
    auto const finalDocument = JsonStorage::readJsonFile(path).value();
    CHECK_EQ(finalDocument.at("tacz").at("primaryReserveMagazines").get<int>(), 12);
    CHECK_EQ(finalDocument.at("tacz").at("secondaryReserveMagazines").get<int>(), 6);
    CHECK(!finalDocument.at("tacz").at("provideSpareAmmoInBoxes").get<bool>());
    CHECK_EQ(finalDocument.at("externalOnly"), external.at("externalOnly"));
    CHECK_EQ(finalDocument.at("tacz").at("vendor"), original.at("tacz").at("vendor"));
    CHECK_EQ(finalDocument.at("mapCovers"), original.at("mapCovers"));
    CHECK(!finalDocument.contains("globalLobby"));
    CHECK(!finalDocument.contains("ui"));
    auto const version = mgr.reserveRevision();
    nlohmann::json equipment = mgr.get().tacz;
    equipment["allowThrowables"] = false;
    equipment["allowHeavyWeapons"] = false;
    equipment["throwableCount"] = 9u;
    equipment["heavyReserveMagazines"] = 2u;
    CHECK(!mgr.setReserve(version, 6, 3, error, equipment));
    equipment["throwableCount"] = 4u;
    CHECK(mgr.setReserve(version, 6, 3, error, equipment));
    CHECK(!mgr.get().tacz.allowThrowables && !mgr.get().tacz.allowHeavyWeapons);
    CHECK_EQ(mgr.get().tacz.throwableCount, 4);
    CHECK_EQ(mgr.get().tacz.heavyReserveMagazines, 2);
    auto const savedEquipment = JsonStorage::readJsonFile(path).value();
    CHECK_EQ(savedEquipment.at("tacz").at("vendor"), original.at("tacz").at("vendor"));
    CHECK(!savedEquipment.at("tacz").at("allowThrowables").get<bool>());
}

// ============================================================================
// 6. JsonStorage Tests
// ============================================================================

void testJsonStorageRoomsUtf8AtomicAndDelete() {
    TempDirGuard tmp("json_rooms");
    auto const   roomsDir = tmp.path() / "rooms";

    RoomConfig r1{};
    r1.id             = "攻坚训练场";
    r1.displayName    = "攻坚训练场";
    r1.mode           = GameModeType::TeamDeathmatch;
    r1.maxPlayers     = 16;
    r1.minPlayers     = 2;
    r1.countdownSec   = 10;
    r1.waitTimeoutSec = 120;
    r1.gatherPoint    = Location{0, 10.5f, 65.0f, -15.5f, 90.0f, 0.0f};
    r1.rolePoints[PointRole::RedSpawn] = {
        Location{1, -20.0f, 64.0f, 0.0f, 90.0f, 0.0f},
        Location{1, -24.0f, 64.0f, 4.0f, 90.0f, 0.0f},
    };
    r1.rolePoints[PointRole::BlueSpawn] = {
        Location{1, 20.0f, 64.0f, 0.0f, -90.0f, 0.0f},
        Location{1, 24.0f, 64.0f, -4.0f, -90.0f, 0.0f},
    };
    r1.bounds.enabled   = true;
    r1.bounds.dimension = 1;
    r1.bounds.minX      = -40.0f;
    r1.bounds.maxX      = 40.0f;
    r1.bounds.minY      = 50.0f;
    r1.bounds.maxY      = 100.0f;
    r1.bounds.minZ      = -40.0f;
    r1.bounds.maxZ      = 40.0f;
    r1.rules.targetScore = 40;

    RoomConfig r2{};
    r2.id             = "靶场";
    r2.displayName    = "靶场";
    r2.mode           = GameModeType::FreeForAll;
    r2.maxPlayers     = 5;
    r2.minPlayers     = 2;
    r2.countdownSec   = 5;
    r2.waitTimeoutSec = 60;
    r2.gatherPoint    = Location{0, 0.0f, 70.0f, 0.0f, 0.0f, 0.0f};
    r2.rolePoints[PointRole::NeutralSpawn] = {
        Location{0, 5.0f, 70.0f, 5.0f, 0.0f, 0.0f},
        Location{0, -5.0f, 70.0f, -5.0f, 180.0f, 0.0f},
    };

    std::string err;
    CHECK(JsonStorage::saveRoom(roomsDir, r1, &err));
    CHECK(err.empty());
    CHECK(JsonStorage::saveRoom(roomsDir, r2, &err));
    CHECK(err.empty());

    // Confirm no lingering .tmp files remain after atomic rename
    for (auto const& entry : std::filesystem::directory_iterator(roomsDir)) {
        CHECK_NE(JsonStorage::pathToUtf8(entry.path().extension()), std::string(".tmp"));
    }

    std::vector<std::string> loadErrors;
    auto const               loaded = JsonStorage::loadAllRooms(roomsDir, &loadErrors);
    CHECK(loadErrors.empty());
    CHECK_EQ(loaded.size(), size_t{2});

    auto findById = [&](std::string_view id) -> RoomConfig const* {
        for (auto const& r : loaded) {
            if (r.id == id) {
                return &r;
            }
        }
        return nullptr;
    };

    auto const* p1 = findById("攻坚训练场");
    auto const* p2 = findById("靶场");
    CHECK(p1 != nullptr);
    CHECK(p2 != nullptr);
    CHECK_EQ(p1->displayName, std::string("攻坚训练场"));
    CHECK_EQ(p1->mode, GameModeType::TeamDeathmatch);
    CHECK_EQ(p1->maxPlayers, 16);
    CHECK(p1->gatherPoint.has_value() && *p1->gatherPoint == *r1.gatherPoint);
    CHECK(p1->getRolePoints(PointRole::RedSpawn) == r1.getRolePoints(PointRole::RedSpawn));
    CHECK(p1->getRolePoints(PointRole::BlueSpawn) == r1.getRolePoints(PointRole::BlueSpawn));
    CHECK(p1->bounds == r1.bounds);
    CHECK(p1->rules == r1.rules);

    CHECK_EQ(p2->displayName, std::string("靶场"));
    CHECK_EQ(p2->mode, GameModeType::FreeForAll);
    CHECK_EQ(p2->maxPlayers, 5);
    CHECK(p2->getRolePoints(PointRole::NeutralSpawn) == r2.getRolePoints(PointRole::NeutralSpawn));

    // Overwrite existing room atomically and verify update
    r1.rules.targetScore = 75;
    r1.maxPlayers        = 12;
    CHECK(JsonStorage::saveRoom(roomsDir, r1, &err));
    auto const reloadedAfterUpdate = JsonStorage::loadAllRooms(roomsDir, &loadErrors);
    CHECK(loadErrors.empty());
    bool foundUpdated = false;
    for (auto const& r : reloadedAfterUpdate) {
        if (r.id == "攻坚训练场") {
            CHECK_EQ(r.rules.targetScore, 75);
            CHECK_EQ(r.maxPlayers, 12);
            foundUpdated = true;
        }
    }
    CHECK(foundUpdated);

    // Delete room file
    CHECK(JsonStorage::deleteRoomFile(roomsDir, "靶场", &err));
    CHECK(!std::filesystem::exists(JsonStorage::getRoomFilePath(roomsDir, "靶场")));
    auto const afterDelete = JsonStorage::loadAllRooms(roomsDir, &loadErrors);
    CHECK(loadErrors.empty());
    CHECK_EQ(afterDelete.size(), size_t{1});
    CHECK_EQ(afterDelete[0].id, std::string("攻坚训练场"));

    // Deleting missing room fails cleanly with error
    CHECK(!JsonStorage::deleteRoomFile(roomsDir, "靶场", &err));
    CHECK(!err.empty());

    // Filename sanitization sanity
    CHECK_EQ(JsonStorage::sanitizeFilename("攻坚训练场"), std::string("攻坚训练场"));
    CHECK_EQ(JsonStorage::sanitizeFilename("CON"), std::string("_CON"));
    CHECK_EQ(JsonStorage::sanitizeFilename("a/b:c*d?"), std::string("a_b_c_d_"));
}

void testJsonStorageArmoryAndKitsRoundtrip() {
    TempDirGuard tmp("json_armory_kits");
    auto const   armoryPath = tmp.path() / "armory.json";
    auto const   kitsPath   = tmp.path() / "kits.json";

    ArmoryData armory{};
    armory.schemaVersion = 1;

    ArmoryItem gun{};
    gun.id                   = "ak47_bare";
    gun.category             = ArmoryCategory::Primary;
    gun.displayName          = "AK-47 裸枪";
    gun.subCategory          = "突击步枪";
    gun.iconItemId           = "tacz:modern_kinetic_gun";
    gun.lore                 = {"高伤害步枪", "支持自定义配件"};
    gun.isBareGun            = true;
    gun.allowModify          = true;
    gun.taczEntityId         = "tacz:ak47";
    gun.defaultAmmoId        = "tacz:762x39";
    gun.defaultAmmoStacks    = 4;
    gun.allowedAttachmentIds = {"scope_reddot", "muzzle_silencer"};
    gun.rawItemNbtB64        = base64Encode(std::string_view("\x0A\x00\x01\xFF", 4));
    gun.enabled              = true;

    ArmoryItem scope{};
    scope.id             = "scope_reddot";
    scope.category       = ArmoryCategory::Attachment;
    scope.displayName    = "红点瞄具";
    scope.subCategory    = "光学瞄具";
    scope.iconItemId     = "tacz:attachment";
    scope.attachmentSlot = AttachmentSlot::Scope;
    scope.taczEntityId   = "tacz:sight_sro_dot";
    scope.rawItemNbtB64  = base64Encode("scope-nbt-payload");
    scope.enabled        = true;

    armory.items = {gun, scope};

    std::string err;
    CHECK(JsonStorage::saveArmory(armoryPath, armory, &err));
    CHECK(err.empty());
    ArmoryData const loadedArmory = JsonStorage::loadArmory(armoryPath, &err);
    CHECK(err.empty());
    CHECK(loadedArmory == armory);

    KitsData kits{};
    kits.schemaVersion = 1;

    PresetKit assault{};
    assault.id                 = "kit_assault";
    assault.displayName        = "突击兵套装";
    assault.description        = "均衡中近距离火力";
    assault.iconItemId         = "minecraft:iron_chestplate";
    assault.isDefault          = true;
    assault.allowCustomizeBase = true;
    assault.previewChestLoc    = BlockLocation{0, 12, 65, -8};
    assault.items              = {
        KitSlotItem{0, gun.rawItemNbtB64, "ak47_bare"},
        KitSlotItem{1, base64Encode("pistol-nbt"), "deagle"},
        KitSlotItem{2, base64Encode("knife-nbt"), "tactical_knife"},
    };
    assault.enabled = true;

    PresetKit sniper{};
    sniper.id                 = "kit_sniper";
    sniper.displayName        = "狙击手套装";
    sniper.description        = "远程精确打击";
    sniper.isDefault          = false;
    sniper.allowCustomizeBase = false;
    sniper.items              = {KitSlotItem{0, base64Encode("sniper-nbt"), "m95_bare"}};
    sniper.enabled            = true;

    kits.kits = {assault, sniper};

    CHECK(JsonStorage::saveKits(kitsPath, kits, &err));
    CHECK(err.empty());
    KitsData const loadedKits = JsonStorage::loadKits(kitsPath, &err);
    CHECK(err.empty());
    CHECK(loadedKits == kits);
}

// ============================================================================
// 7. SqliteDb Tests (WAL + all 5 tables)
// ============================================================================

std::string queryJournalModeDirect(std::filesystem::path const& dbPath) {
    sqlite3* rawDb = nullptr;
    std::string const utf8Path = JsonStorage::pathToUtf8(dbPath);
    if (sqlite3_open_v2(utf8Path.c_str(), &rawDb, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || rawDb == nullptr) {
        if (rawDb != nullptr) {
            sqlite3_close(rawDb);
        }
        return {};
    }

    std::string mode;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(rawDb, "PRAGMA journal_mode;", -1, &stmt, nullptr) == SQLITE_OK && stmt != nullptr) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            unsigned char const* txt = sqlite3_column_text(stmt, 0);
            if (txt != nullptr) {
                mode = reinterpret_cast<char const*>(txt);
            }
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(rawDb);
    return mode;
}

void testSqliteDbAllFiveTablesAndWal() {
    TempDirGuard tmp("sqlite");
    auto const   dbPath = tmp.path() / "data" / "gamemod.db";

    SqliteDb    db;
    std::string err;
    CHECK(db.open(dbPath, &err));
    CHECK(err.empty());
    CHECK(db.isOpen());

    // Verify WAL mode is genuinely active
    CHECK_EQ(detail::toAsciiLower(queryJournalModeDirect(dbPath)), std::string("wal"));

    // ---- Table 1: player_preferences ----
    CHECK(!db.getPreference("uuid-alice").has_value());

    PlayerPreferenceRecord pref{};
    pref.uuid              = "uuid-alice";
    pref.lastName          = "爱丽丝";
    pref.uiStylePref       = UiStylePreference::Chest;
    pref.lastBuildPlatform = 7;
    pref.lastLoadoutRef    = "custom:1";
    pref.updatedAt         = 1700000100;
    CHECK(db.upsertPreference(pref));

    auto loadedPref = db.getPreference("uuid-alice");
    CHECK(loadedPref.has_value());
    CHECK(*loadedPref == pref);

    // Update via upsert
    pref.lastName       = "爱丽丝_改名";
    pref.uiStylePref    = UiStylePreference::Form;
    pref.lastLoadoutRef = "preset:kit_assault";
    pref.updatedAt      = 1700000200;
    CHECK(db.upsertPreference(pref));
    loadedPref = db.getPreference("uuid-alice");
    CHECK(loadedPref.has_value());
    CHECK(*loadedPref == pref);

    // ---- Table 2: player_loadouts (5 slots, FromBareGun + FromPresetClone) ----
    {
        PlayerCustomLoadout invalidLow{};
        invalidLow.uuid      = "uuid-alice";
        invalidLow.slotIndex = 0;
        CHECK(!db.upsertLoadout(invalidLow));

        PlayerCustomLoadout invalidHigh{};
        invalidHigh.uuid      = "uuid-alice";
        invalidHigh.slotIndex = 6;
        CHECK(!db.upsertLoadout(invalidHigh));
        CHECK(!db.getLoadout("uuid-alice", 0).has_value());
        CHECK(!db.getLoadout("uuid-alice", 6).has_value());
    }

    std::vector<PlayerCustomLoadout> expectedLoadouts;
    for (int slot = 1; slot <= 5; ++slot) {
        PlayerCustomLoadout lo{};
        lo.uuid           = "uuid-alice";
        lo.slotIndex      = slot;
        lo.name           = "配装槽位" + std::to_string(slot);
        lo.source         = (slot <= 3) ? LoadoutSourceType::FromBareGun : LoadoutSourceType::FromPresetClone;
        lo.baseKitId      = (slot <= 3) ? "" : "kit_assault";
        lo.meleeArmoryId  = "tactical_knife";
        lo.tacticalArmoryIds = {"frag_grenade", "flashbang"};
        lo.updatedAtEpoch = 1700001000 + slot;

        CustomizedWeaponSpec primary{};
        primary.baseArmoryId = "ak47_bare";
        primary.gunId        = "tacz:ak47";
        primary.fireMode     = (slot % 2 == 0) ? "SEMI" : "AUTO";
        primary.attachments[static_cast<size_t>(AttachmentSlot::Scope)]       = "tacz:sight_sro_dot";
        primary.attachments[static_cast<size_t>(AttachmentSlot::Muzzle)]      = "tacz:muzzle_silencer_knight_qd";
        primary.attachments[static_cast<size_t>(AttachmentSlot::ExtendedMag)] = "tacz:extended_mag_3";
        primary.bakedItemNbtB64 = base64Encode("baked-primary-" + std::to_string(slot));
        lo.primary              = primary;

        if (slot != 5) {
            CustomizedWeaponSpec secondary{};
            secondary.baseArmoryId    = "deagle_bare";
            secondary.gunId           = "tacz:deagle";
            secondary.fireMode        = "SEMI";
            secondary.attachments[static_cast<size_t>(AttachmentSlot::Laser)] = "tacz:laser_compact";
            secondary.bakedItemNbtB64 = base64Encode("baked-secondary-" + std::to_string(slot));
            lo.secondary              = secondary;
        }

        CHECK(db.upsertLoadout(lo));
        auto const got = db.getLoadout("uuid-alice", slot);
        CHECK(got.has_value());
        CHECK(*got == lo);
        expectedLoadouts.push_back(lo);
    }

    auto const all5 = db.getAllLoadouts("uuid-alice");
    CHECK_EQ(all5.size(), size_t{5});
    for (size_t i = 0; i < 5; ++i) {
        CHECK(all5[i] == expectedLoadouts[i]);
    }

    // Update slot 3 in place
    expectedLoadouts[2].name      = "狙击改枪方案";
    expectedLoadouts[2].source    = LoadoutSourceType::FromPresetClone;
    expectedLoadouts[2].baseKitId = "kit_sniper";
    CHECK(db.upsertLoadout(expectedLoadouts[2]));
    auto const gotSlot3 = db.getLoadout("uuid-alice", 3);
    CHECK(gotSlot3.has_value());
    CHECK(*gotSlot3 == expectedLoadouts[2]);

    // Delete slot 2
    CHECK(db.deleteLoadout("uuid-alice", 2));
    CHECK(!db.deleteLoadout("uuid-alice", 2)); // second delete returns false
    CHECK(!db.getLoadout("uuid-alice", 2).has_value());
    auto const afterDelLoadouts = db.getAllLoadouts("uuid-alice");
    CHECK_EQ(afterDelLoadouts.size(), size_t{4});
    CHECK_EQ(afterDelLoadouts[0].slotIndex, 1);
    CHECK_EQ(afterDelLoadouts[1].slotIndex, 3);
    CHECK_EQ(afterDelLoadouts[2].slotIndex, 4);
    CHECK_EQ(afterDelLoadouts[3].slotIndex, 5);

    // ---- Table 3: player_snapshots (with binary NUL blobs) ----
    CHECK(!db.hasActiveSnapshot("uuid-alice"));
    CHECK(!db.getActiveSnapshot("uuid-alice").has_value());

    std::vector<uint8_t> invBlob(260);
    invBlob[0] = 0x00;
    invBlob[1] = 0x00;
    for (size_t i = 0; i < 256; ++i) {
        invBlob[2 + i] = static_cast<uint8_t>(i);
    }
    invBlob[258] = 0x00;
    invBlob[259] = 0xFF;

    PlayerSnapshotRecord snap{};
    snap.uuid         = "uuid-alice";
    snap.xuid         = "42";
    snap.playerName   = "爱丽丝";
    snap.contextType  = "room";
    snap.roomId       = "攻坚训练场";
    snap.state        = "ACTIVE";
    snap.inventoryNbt = invBlob;
    snap.armorNbt     = {0x00, 0x0A, 0x00, 0xBB, 0x00};
    snap.offhandNbt   = {0x00};
    snap.health       = 17.5f;
    snap.food         = 18;
    snap.xpLevel      = 42;
    snap.gamemode     = 0;
    snap.origin       = Location{1, 12.5f, 64.0f, -33.25f, 180.0f, -15.5f};
    snap.createdAt    = 1700002000;

    CHECK(db.saveActiveSnapshot(snap));
    CHECK(db.hasActiveSnapshot("uuid-alice"));

    auto const loadedSnap = db.getActiveSnapshot("uuid-alice");
    CHECK(loadedSnap.has_value());
    CHECK(*loadedSnap == snap);
    CHECK_EQ(loadedSnap->inventoryNbt.size(), size_t{260});
    CHECK_EQ(loadedSnap->armorNbt.size(), size_t{5});
    CHECK_EQ(loadedSnap->offhandNbt.size(), size_t{1});

    CHECK(db.markSnapshotRestoredAndDelete("uuid-alice"));
    CHECK(!db.hasActiveSnapshot("uuid-alice"));
    CHECK(!db.getActiveSnapshot("uuid-alice").has_value());

    // ---- Table 4: player_stats (accumulation + best_streak + leaderboard) ----
    CHECK(!db.getPlayerStats("uuid-alice").has_value());

    PlayerMatchStats m1{};
    m1.kills     = 10;
    m1.deaths    = 4;
    m1.assists   = 3;
    m1.headshots = 2;
    m1.maxStreak = 5;
    m1.streak    = 2;
    CHECK(db.recordMatchPlayerStats("uuid-alice", "爱丽丝", true, m1));

    PlayerMatchStats m2{};
    m2.kills     = 7;
    m2.deaths    = 6;
    m2.assists   = 1;
    m2.headshots = 4;
    m2.maxStreak = 3;
    m2.streak    = 8; // higher active streak -> best_streak becomes 8
    CHECK(db.recordMatchPlayerStats("uuid-alice", "爱丽丝", false, m2));

    PlayerMatchStats m3{};
    m3.kills     = 5;
    m3.deaths    = 2;
    m3.assists   = 2;
    m3.headshots = 1;
    m3.maxStreak = 4;
    m3.streak    = 1; // lower -> best_streak must remain 8
    CHECK(db.recordMatchPlayerStats("uuid-alice", "爱丽丝_新名", true, m3));

    auto const aliceStats = db.getPlayerStats("uuid-alice");
    CHECK(aliceStats.has_value());
    CHECK_EQ(aliceStats->lastName, std::string("爱丽丝_新名"));
    CHECK_EQ(aliceStats->matchesPlayed, 3);
    CHECK_EQ(aliceStats->wins, 2);
    CHECK_EQ(aliceStats->kills, 22);
    CHECK_EQ(aliceStats->deaths, 12);
    CHECK_EQ(aliceStats->assists, 6);
    CHECK_EQ(aliceStats->headshots, 7);
    CHECK_EQ(aliceStats->bestStreak, 8);

    // Additional players to verify leaderboard ordering: kills DESC, wins DESC, deaths ASC
    CHECK(db.recordMatchPlayerStats("uuid-bob", "Bob", true, PlayerMatchStats{30, 5, 2, 10, 0, 9, 0.0f}));
    CHECK(db.recordMatchPlayerStats("uuid-carol", "Carol", true, PlayerMatchStats{22, 8, 1, 5, 0, 6, 0.0f}));
    CHECK(db.recordMatchPlayerStats("uuid-carol", "Carol", true, PlayerMatchStats{0, 0, 0, 0, 0, 0, 0.0f}));
    CHECK(db.recordMatchPlayerStats("uuid-carol", "Carol", true, PlayerMatchStats{0, 0, 0, 0, 0, 0, 0.0f}));
    CHECK(db.recordMatchPlayerStats("uuid-dave", "Dave", true, PlayerMatchStats{22, 5, 0, 3, 0, 4, 0.0f}));
    CHECK(db.recordMatchPlayerStats("uuid-dave", "Dave", true, PlayerMatchStats{0, 0, 0, 0, 0, 0, 0.0f}));

    auto const top3 = db.getTopKillLeaders(3);
    CHECK_EQ(top3.size(), size_t{3});
    CHECK_EQ(top3[0].uuid, std::string("uuid-bob"));   // 30 kills
    CHECK_EQ(top3[1].uuid, std::string("uuid-carol")); // 22 kills, 3 wins
    CHECK_EQ(top3[2].uuid, std::string("uuid-dave"));  // 22 kills, 2 wins, 5 deaths

    auto const top10 = db.getTopKillLeaders(10);
    CHECK_EQ(top10.size(), size_t{4});
    CHECK_EQ(top10[3].uuid, std::string("uuid-alice")); // 22 kills, 2 wins, 12 deaths

    // ---- Table 5: match_history ----
    MatchHistoryRecord h1{};
    h1.roomId      = "攻坚训练场";
    h1.mode        = "td";
    h1.winnerTeam  = "red";
    h1.redScore    = 50;
    h1.blueScore   = 42;
    h1.mvpUuid     = "uuid-bob";
    h1.mvpName     = "Bob";
    h1.durationSec = 320;
    h1.finishedAt  = 1700010000;

    MatchHistoryRecord h2{};
    h2.roomId      = "靶场";
    h2.mode        = "ffa";
    h2.winnerTeam  = "none";
    h2.redScore    = 25;
    h2.blueScore   = 0;
    h2.mvpUuid     = "uuid-alice";
    h2.mvpName     = "爱丽丝";
    h2.durationSec = 240;
    h2.finishedAt  = 1700020000;

    MatchHistoryRecord h3{};
    h3.roomId      = "攻坚训练场";
    h3.mode        = "td";
    h3.winnerTeam  = "blue";
    h3.redScore    = 38;
    h3.blueScore   = 50;
    h3.mvpUuid     = "uuid-carol";
    h3.mvpName     = "Carol";
    h3.durationSec = 410;
    h3.finishedAt  = 1700020000; // same finishedAt as h2 -> higher match_id sorts first

    int64_t id1 = 0;
    int64_t id2 = 0;
    int64_t id3 = 0;
    CHECK(db.insertMatchHistory(h1, &id1));
    CHECK(db.insertMatchHistory(h2, &id2));
    CHECK(db.insertMatchHistory(h3, &id3));
    CHECK(id1 > 0 && id2 > id1 && id3 > id2);
    h1.matchId = id1;
    h2.matchId = id2;
    h3.matchId = id3;

    auto const recent2 = db.getRecentMatches(2);
    CHECK_EQ(recent2.size(), size_t{2});
    CHECK(recent2[0] == h3);
    CHECK(recent2[1] == h2);

    auto const recentAll = db.getRecentMatches(10);
    CHECK_EQ(recentAll.size(), size_t{3});
    CHECK(recentAll[0] == h3);
    CHECK(recentAll[1] == h2);
    CHECK(recentAll[2] == h1);

    // Close and reopen DB to confirm durability
    db.close();
    CHECK(!db.isOpen());

    SqliteDb db2;
    CHECK(db2.open(dbPath, &err));
    CHECK(err.empty());
    CHECK(db2.getPreference("uuid-alice").has_value());
    CHECK_EQ(db2.getAllLoadouts("uuid-alice").size(), size_t{4});
    CHECK(db2.getPlayerStats("uuid-alice").has_value());
    CHECK_EQ(db2.getPlayerStats("uuid-alice")->kills, 22);
    CHECK_EQ(db2.getRecentMatches(10).size(), size_t{3});
    db2.close();
}

void testObjectiveCaptureAndContest() {
    Location const site{1, 1.0f, 64.0f, 2.0f, 0.0f, 0.0f};
    Location const anotherDimension{0, 1.0f, 64.0f, 2.0f, 0.0f, 0.0f};
    DominationSettings settings;
    settings.zones[0] = ObjectiveZone{site, 4.0};
    settings.targetScore = 2;
    settings.matchDurationTicks = 100;
    settings.captureTicks = 4;
    settings.scoreIntervalTicks = 4;
    DominationRules rules;
    rules.start(settings, 100);
    std::array roster{
        ModeParticipant{"red", TeamId::Red, true, site},
        ModeParticipant{"blue", TeamId::Blue, true, site},
    };
    rules.tick(104, roster);
    CHECK(rules.objectives()[0].contested);
    CHECK_EQ(rules.scores().red, 0);
    roster[1].location = anotherDimension;
    rules.tick(108, roster);
    CHECK(!rules.objectives()[0].contested);
    CHECK_EQ(rules.objectives()[0].owner, TeamId::Red);
    CHECK_EQ(rules.scores().red, 1);
    rules.tick(108, roster);
    CHECK_EQ(rules.scores().red, 1);
    rules.tick(180, roster);
    CHECK_EQ(rules.scores().red, 2);
    CHECK(rules.outcome());
    CHECK_EQ(rules.outcome()->winner, TeamId::Red);
    CHECK_EQ(rules.outcome()->reason, ModeEndReason::TargetScore);
    settings.matchDurationTicks = 0;
    rules.start(settings, 100);
    rules.tick(100, roster);
    CHECK(rules.outcome() && rules.outcome()->isDraw());
}

void testBombClockRoundAndDefuse() {
    Location const site{1, 1.0f, 64.0f, 2.0f, 0.0f, 0.0f};
    Location const outside{1, 20.0f, 64.0f, 2.0f, 0.0f, 0.0f};
    SearchAndDestroySettings settings;
    settings.sites[0] = ObjectiveZone{site, 3.0};
    settings.roundDurationTicks = 40;
    settings.bombDurationTicks = 5;
    settings.plantTicks = 3;
    settings.defuseTicks = 2;
    settings.targetRoundWins = 1;
    std::array roster{
        ModeParticipant{"red", TeamId::Red, true, site},
        ModeParticipant{"blue", TeamId::Blue, true, outside},
        ModeParticipant{"late", TeamId::Red, true, outside},
    };
    auto const opening = std::span(roster).first(2);
    SearchAndDestroyRules rules;
    rules.start(settings, 100, opening);
    CHECK(!rules.canParticipate("late"));
    CHECK(rules.interact("red", 102, roster));
    rules.tick(120, roster);
    CHECK_EQ(rules.round().reason, ModeEndReason::BombDetonated);
    CHECK(rules.outcome());
    CHECK_EQ(rules.outcome()->winner, TeamId::Red);
    settings.targetRoundWins = 2;
    rules.start(settings, 100, opening);
    CHECK(rules.interact("red", 102, opening));
    rules.tick(105, opening);
    CHECK_EQ(rules.round().phase, SearchRoundPhase::BombPlanted);
    roster[0].location = outside;
    roster[1].location = site;
    CHECK(rules.interact("blue", 106, opening));
    rules.tick(108, opening);
    CHECK_EQ(rules.round().reason, ModeEndReason::BombDefused);
    CHECK_EQ(rules.scores().blue, 1);
    CHECK(rules.beginNextRound(122, roster));
    CHECK_EQ(rules.round().attackers, TeamId::Blue);
    CHECK(rules.canParticipate("late"));
    roster[0].alive = false;
    rules.tick(123, roster);
    roster[0].alive = true;
    rules.tick(124, roster);
    CHECK(!rules.canParticipate("red"));
    CHECK(!rules.outcome());
}

void testSoloScoreAndTimeTie() {
    FreeForAllRules rules;
    rules.start({.targetScore = 2, .matchDurationTicks = 10}, 100);
    rules.onKill("A", "A", 101);
    rules.onKill("A", "B", 102);
    rules.onKill("B", "A", 103);
    CHECK_EQ(rules.leaderScore(), 1);
    CHECK(!rules.outcome());
    rules.onKill("B", "A", 110);
    CHECK(rules.outcome() && rules.outcome()->isDraw());
    CHECK_EQ(rules.outcome()->reason, ModeEndReason::TimeExpired);
    CHECK_EQ(rules.score("B"), 1);
    rules.start({.targetScore = 1, .matchDurationTicks = 10}, 200);
    rules.onKill("A", "B", 201);
    CHECK(rules.outcome());
    CHECK_EQ(rules.outcome()->winnerUuid, std::string("A"));
    CHECK_EQ(rules.outcome()->winner, TeamId::None);
}

void testWeaponUnlockBalances() {
    TempDirGuard temp("sqlite-weapon-unlocks");
    auto const dbPath = temp.path() / "unlocks.db";
    SqliteDb writer, reader;
    CHECK(writer.open(dbPath));
    CHECK(reader.open(dbPath));
    CHECK_EQ(reader.getWeaponPoints("player"), std::optional<int64_t>{0});
    CHECK_EQ(reader.unlockWeapon("player", "weapon-1", 1), WeaponUnlockResult::InsufficientPoints);
    CHECK_EQ(writer.unlockWeapon("player", "weapon-1", 0), WeaponUnlockResult::Error);
    PlayerMatchStats result;
    result.kills = 4;
    CHECK(writer.recordMatchPlayerStats("player", "Player", true, result));
    CHECK_EQ(reader.getWeaponPoints("player"), std::optional<int64_t>{4});
    CHECK_EQ(reader.unlockWeapon("player", "weapon-1", 3), WeaponUnlockResult::Unlocked);
    CHECK_EQ(writer.unlockWeapon("player", "weapon-1", 3), WeaponUnlockResult::AlreadyOwned);
    CHECK_EQ(writer.unlockWeapon("player", "weapon-2", 2), WeaponUnlockResult::InsufficientPoints);
    CHECK_EQ(writer.unlockWeapon("player", "weapon-2", 1), WeaponUnlockResult::Unlocked);
    CHECK_EQ(writer.getWeaponPoints("player"), std::optional<int64_t>{0});
    CHECK_EQ(writer.getPlayerStats("player")->kills, 4);
    CHECK(!reader.hasWeaponUnlock("other", "weapon-1"));
    reader.close();
    CHECK(reader.open(dbPath));
    CHECK(reader.hasWeaponUnlock("player", "weapon-1"));
    CHECK(reader.hasWeaponUnlock("player", "weapon-2"));
    CHECK_EQ(reader.getWeaponPoints("player"), std::optional<int64_t>{0});

    ArmoryItem item;
    item.requiredKills = 123;
    nlohmann::json priced = item;
    CHECK_EQ(priced.get<ArmoryItem>().requiredKills, 123);
    priced.erase("requiredKills");
    CHECK_EQ(priced.get<ArmoryItem>().requiredKills, 0);
    priced["requiredKills"] = -1;
    bool rejected = false;
    try { (void)priced.get<ArmoryItem>(); } catch (std::invalid_argument const&) { rejected = true; }
    CHECK(rejected);
}

void testSqliteLegacyMatchMigration() {
    TempDirGuard temp("sqlite-legacy");
    auto const dbPath = temp.path() / "legacy.db";
    sqlite3* legacy = nullptr;
    CHECK_EQ(sqlite3_open(JsonStorage::pathToUtf8(dbPath).c_str(), &legacy), SQLITE_OK);
    int const rc = sqlite3_exec(legacy, R"SQL(
        CREATE TABLE match_history (match_id INTEGER PRIMARY KEY AUTOINCREMENT, room_id TEXT NOT NULL,
            mode TEXT NOT NULL, winner_team TEXT NOT NULL, red_score INTEGER NOT NULL, blue_score INTEGER NOT NULL,
            mvp_uuid TEXT NOT NULL DEFAULT '', mvp_name TEXT NOT NULL DEFAULT '', duration_sec INTEGER NOT NULL,
            finished_at INTEGER NOT NULL);
        INSERT INTO match_history (room_id, mode, winner_team, red_score, blue_score, duration_sec, finished_at)
            VALUES ('old', 'td', 'red', 50, 42, 40, 500);
    )SQL", nullptr, nullptr, nullptr);
    sqlite3_close(legacy);
    CHECK_EQ(rc, SQLITE_OK);
    SqliteDb db;
    std::string err;
    CHECK(db.open(dbPath, &err));
    auto old = db.getRecentMatches(1);
    CHECK_EQ(old.size(), size_t{1});
    CHECK_EQ(old[0].redScore, 50);
    CHECK(old[0].winnerUuid.empty());
    CHECK_EQ(old[0].soloScore, 0);
    // A legacy aggregate is still shown, but an anonymous global match cannot
    // retroactively become a personal match or a per-mode result.
    PlayerMatchStats oldStats{};
    oldStats.kills = 7;
    CHECK(db.recordMatchPlayerStats("legacy-user", "Legacy player", true, oldStats));
    auto const request = [](std::string_view kind) { return nlohmann::json{{"kind", kind}, {"requestId", "legacy"}}; };
    auto const career = db.queryPlayerCenter("legacy-user", request("career")).at("career");
    CHECK_EQ(career.at("matches"), 1);
    CHECK_EQ(career.at("kills"), 7);
    CHECK_EQ(career.at("trackedMatches"), 0);
    auto const history = db.queryPlayerCenter("legacy-user", request("history"));
    CHECK_EQ(history.at("ok"), true);
    CHECK_EQ(history.at("total"), 0);
    auto legacyReport = request("report");
    legacyReport["matchId"] = old[0].matchId;
    CHECK_EQ(db.queryPlayerCenter("legacy-user", legacyReport).at("error").get<std::string>(), "not_found");
    MatchHistoryRecord solo;
    solo.roomId = "new";
    solo.mode = "ffa";
    solo.winnerTeam = "none";
    solo.winnerUuid = "winner";
    solo.soloScore = 12;
    solo.finishedAt = 501;
    CHECK(db.insertMatchHistory(solo));
    db.close();
    CHECK(db.open(dbPath, &err));
    auto recent = db.getRecentMatches(2);
    CHECK_EQ(recent.size(), size_t{2});
    CHECK_EQ(recent[0].winnerUuid, solo.winnerUuid);
    CHECK_EQ(recent[0].soloScore, solo.soloScore);
}

void testTaCZPackJsonIdenticalDuplicate() {
    using gamemod_tacz::pack_detail::PackJsonReader;
    auto const doc = PackJsonReader::parse(R"JSON({
        "can_slide": false,
        "children": [{ "data": [0, false] }, { "data": [1, true] }],
        /* The bundled M95 repeats can_slide unchanged. */ "can_slide": false,
        "nested": {"items": [1, {"value": "a"}]}, "nested": {"items": [1, {"value": "a"}]}
    })JSON");
    CHECK(doc.has_value());
    CHECK_EQ(doc->at("can_slide"), false);
    CHECK_EQ(doc->at("children").size(), size_t{2});
    CHECK_EQ(doc->at("nested").at("items")[size_t{1}].at("value"), "a");
    CHECK(!PackJsonReader::parse(R"({"can_slide":false, "can_slide":true})"));
    CHECK(!PackJsonReader::parse(R"({"v":{"items":[1]}, "v":{"items":[1.0]}})"));
    CHECK(!PackJsonReader::parse(R"({"data":[{"x":1, "\u0078":2}]})"));
    CHECK(!PackJsonReader::parse(R"({"v":1,})"));
    CHECK(!PackJsonReader::parse(std::string(129, '[') + "null" + std::string(129, ']')));
}

// ============================================================================
// 8. Arena template codec, slot pool, and dirty block tracking (P2)
// ============================================================================

sgpk::StructureInput makeSgpkFixture(int x, int y, int z) {
    sgpk::StructureInput input{};
    input.name = "arena-fixture";
    // Nonzero and unaligned on every axis; plan coordinates must still be template-relative.
    input.min[0] = -23;
    input.min[1] = 71;
    input.min[2] = 101;
    input.size[0] = x;
    input.size[1] = y;
    input.size[2] = z;
    input.palette = {{"minecraft:air", {}}, {"minecraft:stone", {}}, {"minecraft:chest", {}},
                     {"minecraft:water", {{"liquid_depth", "0", 3}}}, {"air", {}},
                     {"minecraft:blue_shulker_box", {}}, {"custom:chest", {}}};
    input.grid.assign(static_cast<std::size_t>(input.volume()), -1);
    return input;
}

void testSgpkZyxNonCubicAndMacroTilePlan() {
    TempDirGuard temp("sgpk-plan");
    auto const path = temp.path() / "arena.sgpk";
    auto input = makeSgpkFixture(5, 7, 9);
    CHECK_EQ(zyxIndex(0, 0, 1, 7, 9), std::size_t{1});
    CHECK_EQ(zyxIndex(0, 1, 0, 7, 9), std::size_t{9});
    CHECK_EQ(zyxIndex(1, 0, 0, 7, 9), std::size_t{63});
    CHECK_EQ(zyxIndex(2, 3, 4, 7, 9), std::size_t{157});
    CHECK_EQ(zyxIndex(4, 6, 8, 7, 9), std::size_t{314});
    // Seed literal indices, independent of the helper under test.
    input.grid[157] = 2;
    input.grid[314] = 1;
    input.grid[4] = 0;
    input.grid[5] = 4;
    input.liquids = {{52, 3}}; // (0,5,7)
    std::vector<std::uint8_t> const nbt{0x0A, 0x00, 0x01, 0xFF, 0x00};
    input.blockEntities = {{157, nbt}};
    std::string err;
    CHECK_MSG(saveTemplateSgpk(path, input, &err), err);
    auto const small = loadAndCompileBuildPlan(path, &err);
    CHECK_MSG(small != nullptr, err);
    CHECK_EQ(small->sizeX, 5);
    CHECK_EQ(small->sizeY, 7);
    CHECK_EQ(small->sizeZ, 9);
    CHECK_EQ(small->totalNonAirBlocks, std::size_t{2});
    CHECK_EQ(small->macroTiles.size(), std::size_t{1});
    auto const& tile = small->macroTiles.front();
    CHECK_EQ(tile.blocks.size(), std::size_t{2});
    CHECK_EQ(small->palette.at(tile.blocks[0].paletteId).name, "minecraft:chest");
    CHECK_EQ(tile.blocks[1].dx, 4);
    CHECK_EQ(tile.blocks[1].dy, 6);
    CHECK_EQ(tile.blocks[1].dz, 8);
    CHECK((small->containerRelPositions == std::vector<TemplateBlockPos>{{2, 3, 4}}));
    CHECK_EQ(tile.liquids.size(), std::size_t{1});
    CHECK_EQ(tile.liquids[0].dx, 0);
    CHECK_EQ(tile.liquids[0].dy, 5);
    CHECK_EQ(tile.liquids[0].dz, 7);
    CHECK_EQ(small->palette.at(tile.liquids[0].paletteId).name, "minecraft:water");
    CHECK_EQ(small->palette.at(tile.liquids[0].paletteId).states.at(0).value, "0");
    CHECK_EQ(tile.blockEntities.size(), std::size_t{1});
    CHECK_EQ(tile.blockEntities[0].dx, 2);
    CHECK_EQ(tile.blockEntities[0].dy, 3);
    CHECK_EQ(tile.blockEntities[0].dz, 4);
    CHECK_EQ(tile.blockEntities[0].nbt, nbt);

    input = makeSgpkFixture(65, 66, 67);
    auto const cell = [](int x, int y, int z) { return zyxIndex(x, y, z, 66, 67); };
    input.grid[cell(63, 63, 63)] = 2;  // (tx,tz,ty)=(0,0,0)
    input.grid[cell(63, 64, 63)] = 6;  // (0,0,1), custom:chest is not vanilla
    input.grid[cell(63, 63, 64)] = 5;  // (0,1,0)
    input.grid[cell(64, 64, 64)] = 4;  // (1,1,1), explicit air alone must not emit a tile
    input.liquids = {{static_cast<std::uint32_t>(cell(64, 0, 0)), 3}}; // (1,0,0), liquid only
    input.blockEntities = {{cell(0, 65, 66), nbt}}; // (0,1,1), NBT only
    CHECK_MSG(saveTemplateSgpk(path, input, &err), err);
    auto const large = loadAndCompileBuildPlan(path, &err);
    CHECK_MSG(large != nullptr, err);
    CHECK_EQ(large->totalNonAirBlocks, std::size_t{3});
    std::array const expectedTiles{MacroTileCoord{0, 0, 0}, MacroTileCoord{0, 0, 1}, MacroTileCoord{0, 1, 0},
                                   MacroTileCoord{0, 1, 1}, MacroTileCoord{1, 0, 0}};
    CHECK_EQ(large->macroTiles.size(), expectedTiles.size());
    for (std::size_t i = 0; i < expectedTiles.size(); ++i) {
        CHECK_EQ(large->macroTiles[i].coord, expectedTiles[i]);
    }
    CHECK((large->containerRelPositions == std::vector<TemplateBlockPos>{{63, 63, 63}, {63, 63, 64}}));
    CHECK_EQ(large->macroTiles[1].blocks.at(0).dy, 64);
    CHECK_EQ(large->macroTiles[2].blocks.at(0).dz, 64);
    CHECK(large->macroTiles[3].blocks.empty());
    CHECK_EQ(large->macroTiles[3].blockEntities.size(), std::size_t{1});
    CHECK_EQ(large->macroTiles[3].blockEntities[0].dy, 65);
    CHECK_EQ(large->macroTiles[3].blockEntities[0].dz, 66);
    CHECK_EQ(large->macroTiles[3].blockEntities[0].nbt, nbt);
    CHECK(large->macroTiles[4].blocks.empty());
    CHECK_EQ(large->macroTiles[4].liquids.size(), std::size_t{1});
    CHECK_EQ(large->macroTiles[4].liquids[0].dx, 64);
}

void testSgpkCorruptionAndMultipleStructuresRejected() {
    TempDirGuard temp("sgpk-reject");
    auto const path = temp.path() / "arena.sgpk";
    auto input = makeSgpkFixture(5, 7, 9);
    input.grid[157] = 1;
    std::string err;
    CHECK_MSG(saveTemplateSgpk(path, input, &err), err);
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - 1);
    CHECK(!loadAndCompileBuildPlan(path, &err));
    CHECK(!err.empty());

    CHECK_MSG(saveTemplateSgpk(path, input, &err), err);
    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        CHECK(file.put('X').flush().good());
    }
    CHECK(!loadAndCompileBuildPlan(path, &err));
    CHECK(!err.empty());

    auto second = input;
    second.name = "another-arena";
    std::array const structures{input, second};
    auto const writeError = sgpk::writeSgpk(path, structures);
    CHECK_MSG(writeError.ok(), writeError.message);
    CHECK(!loadAndCompileBuildPlan(path, &err));
    CHECK(err.contains("exactly one structure"));
}

constexpr std::uint32_t kFixtureEditionVersion = 0x01230405u; // Opaque native-version fixture, not a runtime guess.

sgpk::StructureInput makeSgpkContainerFixture() {
    auto input = makeSgpkFixture(5, 7, 9);
    input.editionVersion = kFixtureEditionVersion;
    input.grid[157] = 2; // (2,3,4) filled chest
    input.grid[163] = 2; // (2,4,1) explicitly empty chest
    input.blockEntities = {{157, {10, 0, 0, 0}}, {163, {10, 0, 0, 0}}};
    input.liquids = {{52, 3}};
    // Item data is opaque to the build plan, but its compound wire is validated.
    input.containers = {{157, {{0, "minecraft:apple", 3, 0xFFFFu, {}},
                               {26, "minecraft:paper", 2, 0, {10, 0, 0, 1, 1, 0, 'X', 7, 0}}}},
                        {163, {}}};
    return input;
}

void writeSgpkFixture(std::filesystem::path const& path, sgpk::StructureInput const& input,
                      sgpk::ContentMask mask = sgpk::ContentMask::All) {
    auto const result = sgpk::writeSgpk(path, std::span<sgpk::StructureInput const>(&input, 1), {.mask = mask});
    CHECK_MSG(result.ok(), result.message);
}

void testSgpkStructuredItemsAndOptionalSections() {
    using sgpk::ContentMask;
    TempDirGuard temp("sgpk14-items");
    auto const path = temp.path() / "arena.sgpk";
    auto input = makeSgpkContainerFixture();
    input.sourcePack = "caller-cannot-stamp-bo-source";
    std::string err;
    CHECK_MSG(saveTemplateSgpk(path, input, true, &err), err);
    {
        std::array<char, 8> version{};
        std::ifstream file(path, std::ios::binary);
        CHECK(file.read(version.data(), static_cast<std::streamsize>(version.size())).good());
        CHECK_EQ(std::string_view(version.data(), 4), "SGPK");
        CHECK_EQ(version[4], 1);
        CHECK_EQ(version[5], 0);
        CHECK_EQ(version[6], 2);
        CHECK_EQ(version[7], 0);
    }
    auto const plan = loadAndCompileBuildPlan(path, true, &err);
    CHECK_MSG(plan != nullptr, err);
    CHECK_EQ(plan->edition, sgpk::Edition::Bedrock);
    CHECK_EQ(plan->editionVersion, kFixtureEditionVersion);
    CHECK_EQ(plan->sourcePack, "BedrockOps");
    CHECK_EQ(plan->contentMask, ContentMask::Default);
    CHECK(plan->includeContainerItems);
    CHECK((plan->containerRelPositions == std::vector<TemplateBlockPos>{{2, 3, 4}, {2, 4, 1}}));
    auto const& tile = plan->macroTiles.at(0);
    CHECK_EQ(tile.liquids.size(), std::size_t{1});
    CHECK_EQ(tile.blockEntities.size(), std::size_t{2});
    CHECK_EQ(tile.blockEntities.front().nbt, input.blockEntities.front().nbt);
    CHECK_EQ(tile.containers.size(), std::size_t{2});
    auto const filled = std::ranges::find_if(tile.containers, [](auto const& value) { return !value.items.empty(); });
    CHECK(filled != tile.containers.end());
    CHECK((TemplateBlockPos{filled->dx, filled->dy, filled->dz} == TemplateBlockPos{2, 3, 4}));
    CHECK_EQ(filled->items.size(), std::size_t{2});
    auto const& item = filled->items.at(1);
    CHECK_EQ(item.slot, 26u);
    CHECK_EQ(item.id, "minecraft:paper");
    CHECK_EQ(item.count, 2u);
    CHECK_EQ(item.damage, 0u);
    CHECK_EQ(item.data, input.containers.front().items.at(1).data);
    CHECK(filled->items.front().data.empty());
    CHECK_EQ(filled->items.front().damage, 0xFFFFu);
    auto const empty = std::ranges::find_if(tile.containers, [](auto const& value) { return value.items.empty(); });
    CHECK(empty != tile.containers.end());
    CHECK((TemplateBlockPos{empty->dx, empty->dy, empty->dz} == TemplateBlockPos{2, 4, 1}));

    sgpk::Reader reader;
    auto const readerError = reader.open(path, {.mask = ContentMask::Blocks});
    CHECK_MSG(readerError.ok(), readerError.message);
    CHECK_EQ(reader.contentMask(), ContentMask::Blocks);
    CHECK_EQ(reader.liquidCount(0), std::size_t{1}); // liquid is part of Blocks
    CHECK_EQ(reader.blockEntityCount(0), std::size_t{0});
    CHECK_EQ(reader.containerCount(0), std::size_t{0});
    CHECK_EQ(reader.sourcePack(0), "BedrockOps");
    auto const ignored = loadAndCompileBuildPlan(path, false, &err);
    CHECK_MSG(ignored != nullptr, err);
    CHECK(!ignored->includeContainerItems);
    CHECK_EQ(ignored->contentMask, ContentMask::Blocks | ContentMask::BlockEntities);
    CHECK(ignored->macroTiles.at(0).containers.empty());
    CHECK_EQ(ignored->containerRelPositions, plan->containerRelPositions);

    writeSgpkFixture(path, input, ContentMask::Blocks);
    auto const blocksOnly = loadAndCompileBuildPlan(path, true, &err);
    CHECK_MSG(blocksOnly != nullptr, err);
    CHECK_EQ(blocksOnly->contentMask, ContentMask::Blocks);
    CHECK_EQ(blocksOnly->totalNonAirBlocks, std::size_t{2});
    CHECK_EQ(blocksOnly->macroTiles.at(0).liquids.size(), std::size_t{1});
    CHECK(blocksOnly->macroTiles.at(0).blockEntities.empty());
    CHECK(blocksOnly->macroTiles.at(0).containers.empty());

    input.containers = {{163, {}}};
    writeSgpkFixture(path, input);
    auto const emptyOnly = loadAndCompileBuildPlan(path, true, &err);
    CHECK_MSG(emptyOnly != nullptr, err);
    CHECK(sgpk::hasContent(emptyOnly->contentMask, ContentMask::Items));
    CHECK_EQ(emptyOnly->macroTiles.at(0).containers.size(), std::size_t{1});
    CHECK(emptyOnly->macroTiles.at(0).containers.front().items.empty());
    CHECK(!emptyOnly->macroTiles.at(0).blockEntities.empty());
    input.containers.clear();
    writeSgpkFixture(path, input);
    auto const noData = loadAndCompileBuildPlan(path, true, &err);
    CHECK_MSG(noData != nullptr, err);
    CHECK(!sgpk::hasContent(noData->contentMask, ContentMask::Items));
    CHECK(noData->macroTiles.at(0).containers.empty());
    CHECK_EQ(noData->containerRelPositions, emptyOnly->containerRelPositions);
}

void testSgpkItemPolicyAndUnmarkedLegacy() {
    using sgpk::ContentMask;
    TempDirGuard temp("sgpk14-legacy");
    auto const path = temp.path() / "arena.sgpk";
    // Synthetic SGPK 1.1, independent of the current writer. Both header and
    // manifest use 1.1. One 7x4x5 RLE chunk holds stone at (0,0,0) and glass
    // at (3,2,1). Only the manifest, palette and block pack are present.
    auto const frozen = base64DecodeBytes(
        "U0dQSwEAAQBAAAAAAAAAAA4BAAAAAAAAAwAAAAAAAAC4AAAAAAAAABwAAAAAAAAA0DaGkwAAAAAA"
        "AAAAAAAAAAEAAAAAAAAAuAAAAAAAAAAcAAAAAAAAADQAAAAAAAAAIqp5PwAAAAACAAAAAAAAANQA"
        "AAAAAAAAKQAAAAAAAABBAAAAAAAAAPBv+noAAAAABAAAAAAAAAD9AAAAAAAAABEAAAAAAAAAEQAA"
        "AAAAAAC+9H8oAAAAAGNkYARCFobSvMwSBiTADsQsQMwKxEwwQUYIBgBjZgACQV6G3My81OSixLQS"
        "q8TMIqCQMD+SUHFJfl4qumB6TmJxMQMDAGNiZ2FlZmBgZGJk9AeS1gwA");
    CHECK(frozen.has_value());
    CHECK_EQ(frozen->size(), std::size_t{270});
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        CHECK(file.write(reinterpret_cast<char const*>(frozen->data()), static_cast<std::streamsize>(frozen->size())).good());
    }
    std::string err;
    auto const old = loadAndCompileBuildPlan(path, &err);
    CHECK_MSG(old != nullptr, err);
    CHECK_EQ(old->edition, sgpk::Edition::Unknown);
    CHECK_EQ(old->editionVersion, 0u);
    CHECK(old->sourcePack.empty());
    CHECK_EQ(old->sizeX, 7);
    CHECK_EQ(old->sizeY, 4);
    CHECK_EQ(old->sizeZ, 5);
    CHECK_EQ(old->contentMask, ContentMask::Blocks);
    auto const& tile = old->macroTiles.at(0);
    CHECK_EQ(tile.blocks.size(), std::size_t{2});
    auto const origin = std::ranges::find_if(tile.blocks, [](auto const& b) { return b.dx == 0 && b.dy == 0 && b.dz == 0; });
    CHECK(origin != tile.blocks.end());
    CHECK_EQ(old->palette.at(origin->paletteId).name, "minecraft:stone");
    auto const marker = std::ranges::find_if(tile.blocks, [](auto const& b) { return b.dx == 3 && b.dy == 2 && b.dz == 1; });
    CHECK(marker != tile.blocks.end());
    CHECK_EQ(old->palette.at(marker->paletteId).name, "minecraft:glass");

    // Unmarked BE-only container: the codec carries opaque native data; it
    // does not infer an Items section or mistake disabled for legacy fallback.
    auto input = makeSgpkContainerFixture();
    input.editionVersion = 0;
    input.containers.clear();
    input.blockEntities.front().nbt = {10, 0, 0, 9, 5, 0, 'I', 't', 'e', 'm', 's', 10, 1, 0, 0, 0,
        1, 4, 0, 'S', 'l', 'o', 't', 0, 1, 5, 0, 'C', 'o', 'u', 'n', 't', 3,
        8, 4, 0, 'N', 'a', 'm', 'e', 15, 0, 'm', 'i', 'n', 'e', 'c', 'r', 'a', 'f', 't', ':', 'a', 'p', 'p', 'l', 'e', 0, 0};
    writeSgpkFixture(path, input);
    TemplatePlanCache cache{2};
    auto const legacy = cache.getOrLoad("fixture", path, true, &err);
    CHECK_MSG(legacy != nullptr, err);
    auto const disabled = cache.getOrLoad("fixture", path, false, &err);
    CHECK_MSG(disabled != nullptr, err);
    CHECK_NE(legacy, disabled);
    auto const policy = [](auto const& plan) {
        return arena_container::embeddedItemsPolicy(plan.includeContainerItems, sgpk::hasContent(plan.contentMask, ContentMask::Items));
    };
    CHECK_EQ(policy(*legacy), arena_container::EmbeddedItemsPolicy::Legacy);
    CHECK_EQ(policy(*disabled), arena_container::EmbeddedItemsPolicy::Omit);
    CHECK_EQ(legacy->edition, sgpk::Edition::Unknown);
    CHECK_EQ(legacy->contentMask, ContentMask::Blocks | ContentMask::BlockEntities);
    CHECK_EQ(disabled->contentMask, legacy->contentMask);
    CHECK_EQ(legacy->macroTiles.at(0).blockEntities.at(0).nbt, input.blockEntities.front().nbt);
    CHECK_EQ(disabled->containerRelPositions, legacy->containerRelPositions);

    input = makeSgpkContainerFixture();
    CHECK_MSG(saveTemplateSgpk(path, input, false, &err), err);
    auto const off = loadAndCompileBuildPlan(path, false, &err);
    CHECK_MSG(off != nullptr, err);
    CHECK_EQ(policy(*off), arena_container::EmbeddedItemsPolicy::Omit);
    CHECK_EQ(off->contentMask, ContentMask::Blocks | ContentMask::BlockEntities);
    CHECK(off->macroTiles.at(0).containers.empty());
    CHECK_EQ(off->containerRelPositions, legacy->containerRelPositions);
}

void testEmbeddedContainerItemsRestorePolicy() {
    using namespace arena_container;
    using Policy = EmbeddedItemsPolicy;
    struct Case {
        bool includeItems, hasItemsSection;
        Policy policy;
        bool keepPhysical, keepDecorative;
    };
    std::array const matrix{
        Case{true, false, Policy::Legacy, true, true},
        Case{true, true, Policy::Structured, false, true},
        Case{false, false, Policy::Omit, false, false},
        Case{false, true, Policy::Omit, false, false},
    };
    for (auto const& entry : matrix) {
        auto const actual = embeddedItemsPolicy(entry.includeItems, entry.hasItemsSection);
        CHECK_EQ(actual, entry.policy);
        CHECK_EQ(keepEmbeddedItems(actual, true), entry.keepPhysical); // a real slotted inventory
        CHECK_EQ(keepEmbeddedItems(actual, false), entry.keepDecorative); // e.g. lectern or item frame
    }
}

void testTemplateContainerSavePreferenceMetadata() {
    nlohmann::json const old{
        {"id", "legacy"}, {"displayName", "Legacy"}, {"sizeX", 4}, {"sizeY", 5}, {"sizeZ", 6},
        {"supportedModes", {"ffa"}}, {"maxPlayers", 4}, {"gatherRel", TemplatePoint{1, 1, 1}},
        {"ffaSpawnsRel", {TemplatePoint{2, 1, 2}}},
    };
    CHECK(old.get<ArenaTemplateMeta>().includeContainerItems);
    auto document = old;
    document["includeContainerItems"] = false;
    auto const disabled = document.get<ArenaTemplateMeta>();
    CHECK(!disabled.includeContainerItems);
    nlohmann::json const written = disabled;
    CHECK_EQ(written.at("includeContainerItems"), false);
    for (auto const& value : nlohmann::json::array({0, "false", nullptr, nlohmann::json::array()})) {
        bool rejected = false;
        document["includeContainerItems"] = value;
        try {
            static_cast<void>(document.get<ArenaTemplateMeta>());
        } catch (nlohmann::json::type_error const&) {
            rejected = true;
        }
        CHECK(rejected);
    }
}

void testLegacyTemplateSpawnPitchNormalization() {
    nlohmann::json legacy = {
        {"id", "legacy_rotation"}, {"displayName", "Legacy Rotation"},
        {"sizeX", 8}, {"sizeY", 8}, {"sizeZ", 8},
        {"supportedModes", {"td", "ffa"}}, {"maxPlayers", 4},
        {"gatherRel", {{"x", 1}, {"y", 1}, {"z", 1}, {"yaw", 11.0}, {"pitch", 20.0}}},
        {"redSpawnsRel", {{{"x", 2}, {"y", 1}, {"z", 1}, {"yaw", -45.0}, {"pitch", -30.0}},
                          {{"x", 3}, {"y", 1}, {"z", 1}, {"yaw", 75.0}}}},
        {"blueSpawnsRel", {{{"x", 1}, {"y", 1}, {"z", 2}, {"yaw", 130.0}, {"pitch", 45.0}}}},
        {"ffaSpawnsRel", {{{"x", 1}, {"y", 1}, {"z", 3}, {"yaw", -170.0}, {"pitch", 89.0}}}},
    };
    auto const meta = legacy.get<ArenaTemplateMeta>();
    CHECK_EQ(meta.gatherRel.yaw, 11.0f);
    CHECK_EQ(meta.gatherRel.pitch, 0.0f);
    CHECK_EQ(meta.redSpawnsRel.size(), std::size_t{2});
    CHECK_EQ(meta.redSpawnsRel[0].yaw, -45.0f);
    CHECK_EQ(meta.redSpawnsRel[0].pitch, 0.0f);
    CHECK_EQ(meta.redSpawnsRel[1].yaw, 75.0f);
    CHECK_EQ(meta.redSpawnsRel[1].pitch, 0.0f);
    CHECK_EQ(meta.blueSpawnsRel.at(0).yaw, 130.0f);
    CHECK_EQ(meta.blueSpawnsRel.at(0).pitch, 0.0f);
    CHECK_EQ(meta.ffaSpawnsRel.at(0).yaw, -170.0f);
    CHECK_EQ(meta.ffaSpawnsRel.at(0).pitch, 0.0f);
    auto const restored = nlohmann::json(meta).get<ArenaTemplateMeta>();
    CHECK(restored == meta);
}

void testTemplateRoomRulesValidationAndModeParity() {
    TemplateRoomRules const inherited{};
    CHECK(inherited.valid(true));
    CHECK(inherited.valid(false));

    for (int minPlayers : {2, 3, 16, 64}) {
        TemplateRoomRules rules{};
        rules.minPlayers = minPlayers;
        CHECK(rules.valid(true));
        CHECK(rules.valid(false));
    }
    for (int invalidMin : {-5, -1, 1, 65, std::numeric_limits<int>::max()}) {
        TemplateRoomRules rules{};
        rules.minPlayers = invalidMin;
        CHECK(!rules.valid(true));
        CHECK(!rules.valid(false));
    }

    for (int maxPlayers : {2, 4, 16, 64}) {
        TemplateRoomRules rules{};
        rules.maxPlayers = maxPlayers;
        CHECK(rules.valid(true));
        CHECK(rules.valid(false));
    }
    for (int oddMax : {3, 5, 63}) {
        TemplateRoomRules rules{};
        rules.maxPlayers = oddMax;
        CHECK(!rules.valid(true));
        CHECK(rules.valid(false));
    }
    for (int invalidMax : {-2, -1, 1, 65}) {
        TemplateRoomRules rules{};
        rules.maxPlayers = invalidMax;
        CHECK(!rules.valid(true));
        CHECK(!rules.valid(false));
    }

    CHECK((TemplateRoomRules{3, 16, 0, 0}.valid(true)));
    CHECK((TemplateRoomRules{8, 8, 0, 0}.valid(true)));
    CHECK((TemplateRoomRules{8, 10, 0, 0}.valid(true)));
    CHECK(!(TemplateRoomRules{10, 8, 0, 0}.valid(true)));
    CHECK(!(TemplateRoomRules{10, 8, 0, 0}.valid(false)));
    CHECK((TemplateRoomRules{0, 0, 1, 30}.valid(true)));
    CHECK((TemplateRoomRules{0, 0, 10000, 3600}.valid(true)));

    for (int invalidScore : {-1, -100, 10001}) {
        TemplateRoomRules rules{};
        rules.targetScore = invalidScore;
        CHECK(!rules.valid(true));
        CHECK(!rules.valid(false));
    }
    for (int invalidDuration : {-1, -100, 29, 3601}) {
        TemplateRoomRules rules{};
        rules.matchDurationSec = invalidDuration;
        CHECK(!rules.valid(true));
        CHECK(!rules.valid(false));
    }
}

void testTemplateRoomRulesInheritanceAndResolvedSnapshot() {
    TemplateRoomRules const defaults{8, 16, 50, 600};
    auto expectResolved = [&](TemplateRoomRules const& partial, TemplateRoomRules const& expected) {
        CHECK(partial.resolve(defaults) == expected);
    };

    expectResolved({}, {8, 16, 50, 600});
    expectResolved({4, 0, 0, 0}, {4, 16, 50, 600});
    expectResolved({0, 20, 0, 0}, {8, 20, 50, 600});
    expectResolved({0, 0, 75, 0}, {8, 16, 75, 600});
    expectResolved({0, 0, 0, 900}, {8, 16, 50, 900});
    expectResolved({4, 12, 75, 900}, {4, 12, 75, 900});

    TemplateRoomRules mutableTemplate{4, 0, 75, 0};
    TemplateRoomRules mutableDefaults{8, 16, 50, 600};
    auto const pinned = mutableTemplate.resolve(mutableDefaults);
    mutableTemplate = {10, 20, 200, 1200};
    mutableDefaults = {12, 32, 100, 1800};
    CHECK((pinned == TemplateRoomRules{4, 16, 75, 600}));
    CHECK((mutableTemplate.resolve(mutableDefaults) == TemplateRoomRules{10, 20, 200, 1200}));

    auto const invalidAfterResolve = TemplateRoomRules{10, 0, 0, 0}.resolve({8, 8, 50, 600});
    CHECK((invalidAfterResolve == TemplateRoomRules{10, 8, 50, 600}));
    CHECK(!invalidAfterResolve.valid(true));
}

void testTemplateRoomRulesMetadataValidationAndJsonRoundtrip() {
    auto makeMeta = []() {
        ArenaTemplateMeta meta;
        meta.id              = "rules_map";
        meta.displayName     = "Rules Map";
        meta.sizeX           = 4;
        meta.sizeY           = 4;
        meta.sizeZ           = 4;
        meta.maxPlayers      = 16;
        meta.supportedModes  = {"td"};
        meta.gatherRel       = TemplatePoint{1, 1, 1};
        meta.redSpawnsRel    = {{1, 1, 1}};
        meta.blueSpawnsRel   = {{2, 1, 1}};
        return meta;
    };

    auto meta = makeMeta();
    std::string err;
    CHECK(meta.validate(&err));
    CHECK(err.empty());

    meta.roomRules.maxPlayers = 5;
    CHECK(!meta.validate(&err));
    CHECK(!err.empty());

    meta.supportedModes = {"td", "ffa"};
    meta.ffaSpawnsRel   = {{1, 1, 1}};
    CHECK(!meta.validate(&err));
    CHECK(!err.empty());

    meta.supportedModes = {"ffa"};
    CHECK(meta.validate(&err));
    CHECK(err.empty());

    meta = makeMeta();
    meta.roomRules.targetScore = 10001;
    CHECK(!meta.validate(&err));
    CHECK(!err.empty());

    meta = makeMeta();
    meta.roomRules.matchDurationSec = 29;
    CHECK(!meta.validate(&err));
    CHECK(!err.empty());

    meta = makeMeta();
    nlohmann::json legacy = meta;
    legacy.erase("roomRules");
    auto const legacyMeta = legacy.get<ArenaTemplateMeta>();
    CHECK(legacyMeta.roomRules == TemplateRoomRules{});
    auto const legacyWritten = nlohmann::json(legacyMeta);
    CHECK(legacyWritten.contains("roomRules"));
    CHECK(legacyWritten.at("roomRules").is_object());
    CHECK_EQ(legacyWritten.at("roomRules").size(), std::size_t{8});
    for (auto key : {"throwablesMode", "heavyWeaponsMode", "throwableCount", "heavyReserveMagazines"})
        CHECK_EQ(legacyWritten.at("roomRules").at(key).get<int>(), -1);
    for (auto const* key : {"minPlayers", "maxPlayers", "targetScore", "matchDurationSec"}) {
        CHECK_EQ(legacyWritten.at("roomRules").at(key).get<int>(), 0);
    }
    CHECK(legacyWritten.get<ArenaTemplateMeta>() == legacyMeta);

    meta.roomRules = {4, 8, 75, 600};
    nlohmann::json document = meta;
    CHECK_EQ(document.at("roomRules").size(), std::size_t{8});
    CHECK_EQ(document.at("roomRules").at("minPlayers").get<int>(), 4);
    CHECK_EQ(document.at("roomRules").at("maxPlayers").get<int>(), 8);
    CHECK_EQ(document.at("roomRules").at("targetScore").get<int>(), 75);
    CHECK_EQ(document.at("roomRules").at("matchDurationSec").get<int>(), 600);
    CHECK(document.get<ArenaTemplateMeta>() == meta);

    document["roomRules"]["maxPlayers"] = 5;
    bool rejected = false;
    try {
        static_cast<void>(document.get<ArenaTemplateMeta>());
    } catch (std::exception const&) {
        rejected = true;
    }
    CHECK(rejected);
}

void testTemplateRoomRulesRequiredHumansWithBots() {
    CHECK_EQ(requiredHumans(2, 0), std::size_t{2});
    CHECK_EQ(requiredHumans(2, 1), std::size_t{1});
    CHECK_EQ(requiredHumans(2, 2), std::size_t{1});
    CHECK_EQ(requiredHumans(2, 20), std::size_t{1});

    CHECK_EQ(requiredHumans(8, 0), std::size_t{8});
    CHECK_EQ(requiredHumans(8, 3), std::size_t{5});
    CHECK_EQ(requiredHumans(8, 7), std::size_t{1});
    CHECK_EQ(requiredHumans(8, 8), std::size_t{1});
    CHECK_EQ(requiredHumans(8, 100), std::size_t{1});

    for (int minimum : {-10, -1, 0, 1}) {
        CHECK_EQ(requiredHumans(minimum, 0), std::size_t{2});
        CHECK_EQ(requiredHumans(minimum, 1), std::size_t{1});
        CHECK_EQ(requiredHumans(minimum, 50), std::size_t{1});
    }

    auto const pinned = TemplateRoomRules{0, 0, 0, 0}.resolve({10, 16, 50, 600});
    CHECK_EQ(requiredHumans(pinned.minPlayers, 4), std::size_t{6});
    CHECK_EQ(requiredHumans(pinned.minPlayers, 9), std::size_t{1});
    CHECK_EQ(requiredHumans(pinned.minPlayers, 10), std::size_t{1});

    constexpr auto const minimumAllowed = requiredHumans(6, 2);
    static_assert(minimumAllowed == 4);
}

void testSgpkEditionProvenanceAndStructuredValidation() {
    TempDirGuard temp("sgpk14-invalid");
    auto const path = temp.path() / "arena.sgpk";
    auto input = makeSgpkContainerFixture();
    input.edition = sgpk::Edition::Bedrock;
    input.sourcePack = "other-bedrock-writer";
    std::string err;
    writeSgpkFixture(path, input);
    auto const external = loadAndCompileBuildPlan(path, &err);
    CHECK_MSG(external != nullptr, err);
    CHECK_EQ(external->edition, sgpk::Edition::Bedrock);
    CHECK_EQ(external->editionVersion, kFixtureEditionVersion);
    CHECK_EQ(external->sourcePack, "other-bedrock-writer");
    input.edition = sgpk::Edition::Java;
    writeSgpkFixture(path, input);
    CHECK(!loadAndCompileBuildPlan(path, true, &err));
    CHECK(!err.empty());
    CHECK(!loadAndCompileBuildPlan(path, false, &err)); // opt-out cannot change the file's dialect
    CHECK(!err.empty());

    input = makeSgpkContainerFixture();
    auto const assertRejected = [&](sgpk::StructureInput const& malformed, std::string_view which) {
        writeSgpkFixture(path, malformed); // construct through upstream's byte writer, not BO's validator
        CHECK_MSG(!loadAndCompileBuildPlan(path, true, &err), std::string(which));
        CHECK(!err.empty());
        CHECK_MSG(!saveTemplateSgpk(path, malformed, true, &err), std::string(which));
        CHECK(!err.empty());
    };
    auto bad = input;
    bad.containers.push_back(bad.containers.front());
    assertRejected(bad, "duplicate container coordinate");
    bad = input;
    bad.containers[0].items[1].slot = bad.containers[0].items[0].slot;
    assertRejected(bad, "duplicate slot in one container");
    bad = input;
    bad.containers[0].items[0].slot = 0xFFFFu;
    assertRejected(bad, "absent native slot sentinel");
    bad = input;
    bad.containers[0].items[0].count = 0;
    assertRejected(bad, "zero-count stack");
    bad.containers[0].items[0].count = 256;
    assertRejected(bad, "count exceeds native byte range");
    bad = input;
    bad.containers[0].items[0].id = "minecraft:bad space";
    assertRejected(bad, "invalid item identifier");
    bad = input;
    bad.containers[0].items[0].data = {10, 0, 0, 8, 1};
    assertRejected(bad, "truncated native item data");
}

void testSgpkPlanCacheEvictionAndInvalidation() {
    TempDirGuard temp("sgpk-cache");
    auto const onePath = temp.path() / "one.sgpk";
    auto const twoPath = temp.path() / "two.sgpk";
    auto input = makeSgpkFixture(5, 7, 9);
    input.grid[157] = 1;
    std::string err;
    CHECK_MSG(saveTemplateSgpk(onePath, input, &err), err);
    CHECK_MSG(saveTemplateSgpk(twoPath, input, &err), err);

    TemplatePlanCache cache{1};
    auto const one = cache.getOrLoad("one", onePath, &err);
    CHECK_MSG(one != nullptr, err);
    CHECK_EQ(cache.getOrLoad("one", onePath), one);
    CHECK(cache.getOrLoad("two", twoPath));
    CHECK_EQ(cache.size(), std::size_t{1});
    auto const reloaded = cache.getOrLoad("one", onePath, &err);
    CHECK_MSG(reloaded != nullptr, err);
    CHECK_NE(reloaded, one);
    std::filesystem::resize_file(onePath, sgpk::kHeaderSize - 1);
    CHECK(!cache.getOrLoad("one", onePath, &err));
    CHECK(!err.empty());
    CHECK_EQ(cache.size(), std::size_t{0});
    CHECK_EQ(one->totalNonAirBlocks, std::size_t{1});
}

void testSlotPoolClearanceLobbyExclusionTtlAndLedger() {
    TempDirGuard temp("slot-layout");
    auto const path = temp.path() / "ledger.json";
    ArenaPoolConfig config{};
    config.maxSlots = 4;
    config.slotSpacing = 1; // floors cannot be bypassed by a smaller configuration
    config.lobbyMinDistance = 1;
    config.originOffsetX = 3100;
    config.originOffsetZ = 0;
    ArenaBounds lobby{};
    lobby.enabled = true;
    lobby.minX = -100;
    lobby.maxX = 100;
    lobby.minZ = -100;
    lobby.maxZ = 100;
    auto tooNear = config;
    tooNear.originOffsetX = 3099; // 2999 from the protected edge, though >3000 from spawn
    SlotPool rejected{tooNear, temp.path() / "rejected.json", {}, lobby};
    std::string err;
    CHECK(!rejected.initialize(&err));
    CHECK(!err.empty());
    CHECK(!std::filesystem::exists(temp.path() / "rejected.json"));

    SlotPool pool{config, path, {}, lobby};
    auto const initial = pool.initialize(&err);
    CHECK_MSG(initial && initial->empty(), err);
    CHECK_EQ(pool.config().slotSpacing, 600);
    CHECK_EQ(pool.config().lobbyMinDistance, 3000);
    CHECK_EQ(pool.config().cachedReuseTtl, std::chrono::seconds{240});
    auto const layout = pool.snapshot();
    CHECK_EQ(layout.size(), std::size_t{4});
    for (std::size_t i = 0; i < layout.size(); ++i) {
        auto const& slot = layout[i];
        auto const span = config.maxTemplateSpan;
        CHECK(slot.originX - lobby.maxX >= 3000.0f); // entire grid lies east of the lobby
        for (std::size_t j = 0; j < i; ++j) {
            int const xGap = std::max(0, std::abs(slot.originX - layout[j].originX) - span);
            int const zGap = std::max(0, std::abs(slot.originZ - layout[j].originZ) - span);
            CHECK(std::hypot(xGap, zGap) >= 600.0);
        }
    }
    CHECK_EQ(layout[1].originX - layout[0].originX - config.maxTemplateSpan, 600);

    auto a = pool.allocate("map-a", "room-a", 512, 8, 512, 100, &err);
    CHECK_MSG(a.has_value(), err);
    CHECK_EQ(a->slot.state, SlotState::Building);
    CHECK(!a->reused);
    CHECK(pool.activate(a->slot.slotId, "room-a"));
    CHECK(pool.finishRoom(a->slot.slotId, "room-a", 200, true));
    CHECK(!RoomCodeAllocator::server().findRoom(a->roomCode));
    auto const cached = SlotLedger{path}.loadNonEmpty(&err);
    CHECK_MSG(cached && cached->size() == 1, err);
    CHECK_EQ(cached->front().state, SlotState::IdleCached);
    CHECK_EQ(cached->front().idleSinceMs, std::int64_t{200});
    CHECK(pool.expiredCached(240'199).empty());
    auto b = pool.allocate("map-b", "room-b", 512, 8, 512, 240'199, &err);
    CHECK_MSG(b.has_value(), err);
    CHECK(!b->reused);
    CHECK_NE(b->slot.slotId, a->slot.slotId);
    auto reused = pool.allocate("map-a", "room-a", 512, 8, 512, 240'199, &err);
    CHECK_MSG(reused.has_value(), err);
    CHECK(reused->reused);
    CHECK_EQ(reused->slot.slotId, a->slot.slotId);
    CHECK_EQ(reused->slot.state, SlotState::Active);
    auto const& codes = RoomCodeAllocator::server();
    CHECK(reused->roomCode >= 100000 && reused->roomCode <= 999999);
    CHECK(b->roomCode >= 100000 && b->roomCode <= 999999);
    CHECK_NE(reused->roomCode, b->roomCode);
    CHECK_EQ(codes.findRoom(reused->roomCode), std::optional<std::string>{"room-a"});
    CHECK_EQ(codes.codeFor("room-b"), std::optional<int>{b->roomCode});
    CHECK(!pool.allocate("map-a", "room-a", 512, 8, 512, 240'199));
    CHECK(pool.finishRoom(reused->slot.slotId, "room-a", 240'200, true));
    CHECK(!codes.findRoom(reused->roomCode));
    CHECK(!codes.codeFor("room-a"));
    CHECK(pool.expiredCached(480'199).empty());
    auto const expired = pool.expiredCached(480'200);
    CHECK_EQ(expired.size(), std::size_t{1});
    CHECK_EQ(expired.front().slotId, a->slot.slotId);
    CHECK_EQ(expired.front().idleSinceMs, std::int64_t{240'200});
    auto cold = pool.allocate("map-a", "room-after-expiry", 512, 8, 512, 480'200, &err);
    CHECK_MSG(cold.has_value(), err);
    CHECK(!cold->reused);
    CHECK_EQ(cold->slot.state, SlotState::Building);
    CHECK_NE(cold->slot.slotId, a->slot.slotId);
    CHECK(pool.beginCleaning(a->slot.slotId));
    CHECK(pool.completeCleaning(a->slot.slotId));
    auto const cleaned = pool.snapshot();
    CHECK_EQ(cleaned.at(static_cast<std::size_t>(a->slot.slotId)).state, SlotState::Empty);
}

void testSlotPoolRetiresOnlyMatchingIdleCaches() {
    TempDirGuard temp("slot-retire-template");
    auto const path = temp.path() / "ledger.json";
    ArenaPoolConfig config{};
    config.maxSlots = 5;
    SlotPool pool{config, path};
    std::string err;
    CHECK_MSG(pool.initialize(&err).has_value(), err);
    auto const empty = pool.snapshot();
    auto const allocate = [&](std::string_view templateId, std::string_view roomId) {
        auto const allocation = pool.allocate(templateId, roomId, 8, 8, 8, 100, &err, false);
        CHECK_MSG(allocation.has_value(), err);
        return allocation->slot.slotId;
    };
    auto const cache = [&](std::string_view templateId, std::string_view roomId) {
        auto const id = allocate(templateId, roomId);
        CHECK_MSG(pool.activate(id, roomId, &err), err);
        CHECK_MSG(pool.finishRoom(id, roomId, 200, true, &err), err);
        return id;
    };
    auto const retiredA = cache("target", "old-target-a");
    auto const retiredB = cache("target", "old-target-b");
    auto const other = cache("other", "old-other");
    auto const active = allocate("target", "live-target");
    CHECK_MSG(pool.activate(active, "live-target", &err), err);
    auto const building = allocate("target", "building-target");
    ArenaSlot const edit{.slotId = SlotPool::kEditSlotId, .originX = 1000, .originY = 64,
        .state = SlotState::Building, .templateId = "target", .roomId = "edit-target", .sizeX = 8, .sizeY = 8, .sizeZ = 8};
    CHECK_MSG(pool.reserveEdit(edit, &err), err);

    auto const before = pool.snapshot();
    auto const find = [](std::vector<ArenaSlot> const& slots, int id) -> ArenaSlot const& {
        auto const it = std::ranges::find(slots, id, &ArenaSlot::slotId);
        CHECK(it != slots.end());
        return *it;
    };
    // Force the atomic ledger write to fail without touching the existing ledger payload.
    auto const obstructedWrite = temp.path() / "ledger.json.tmp";
    CHECK(std::filesystem::create_directory(obstructedWrite));
    CHECK(!pool.beginCleaningCachedForTemplate("target", &err));
    CHECK(!err.empty());
    CHECK_EQ(pool.snapshot(), before);
    auto const persistedBefore = SlotLedger{path}.loadNonEmpty(&err);
    CHECK_MSG(persistedBefore.has_value(), err);
    CHECK_EQ(*persistedBefore, before);
    CHECK(std::filesystem::remove(obstructedWrite));

    auto const retired = pool.beginCleaningCachedForTemplate("TARGET", &err);
    CHECK_MSG(retired && retired->size() == 2, err);
    auto const after = pool.snapshot();
    auto const persisted = SlotLedger{path}.loadNonEmpty(&err);
    CHECK_MSG(persisted.has_value(), err);
    CHECK_EQ(*persisted, after);
    for (int id : {retiredA, retiredB}) {
        CHECK_EQ(find(*retired, id).state, SlotState::Cleaning);
        CHECK_EQ(find(*retired, id).idleSinceMs, std::int64_t{0});
        CHECK_EQ(find(after, id), find(*retired, id));
        CHECK_MSG(pool.completeCleaning(id, &err), err);
    }
    CHECK_EQ(find(after, other).state, SlotState::IdleCached);
    CHECK_EQ(find(after, active).state, SlotState::Active);
    CHECK_EQ(find(after, building).state, SlotState::Building);
    CHECK_EQ(find(after, SlotPool::kEditSlotId), edit);
    for (int id : {other, active, building}) CHECK_EQ(find(after, id), find(before, id));
    auto const cleaned = pool.snapshot();
    for (int id : {retiredA, retiredB}) CHECK_EQ(find(cleaned, id), find(empty, id));
    auto const noCaches = pool.beginCleaningCachedForTemplate("target", &err);
    CHECK_MSG(noCaches && noCaches->empty(), err);
}

void testSlotLedgerRestartLocksAllRecoverySlots() {
    TempDirGuard temp("slot-restart");
    auto const path = temp.path() / "ledger.json";
    ArenaPoolConfig cfg{};
    cfg.maxSlots = 3;
    ArenaSlot active;
    ArenaSlot cached;
    std::string err;
    {
        SlotPool first{cfg, path};
        CHECK_MSG(first.initialize(&err).has_value(), err);
        auto const a = first.allocate("map", "restart-active", 45, 11, 50, 100);
        auto const b = first.allocate("map", "restart-cached", 45, 11, 50, 100);
        CHECK(a && b);
        CHECK(first.activate(a->slot.slotId, "restart-active"));
        CHECK(first.activate(b->slot.slotId, "restart-cached"));
        CHECK(first.finishRoom(b->slot.slotId, "restart-cached", 200, true));
        auto const slots = first.snapshot();
        active = slots[0];
        cached = slots[1];
        CHECK_EQ(active.state, SlotState::Active);
        CHECK_EQ(cached.state, SlotState::IdleCached);
        auto const persisted = SlotLedger{path}.loadNonEmpty(&err);
        CHECK_MSG(persisted.has_value(), err);
        CHECK((*persisted == std::vector<ArenaSlot>{active, cached}));
    }
    CHECK(!RoomCodeAllocator::server().codeFor("restart-active"));
    cfg.originOffsetX += 2000;
    SlotPool restarted{cfg, path};
    auto const recovery = restarted.initialize(&err);
    CHECK_MSG(recovery.has_value(), err);
    CHECK_EQ(recovery->size(), std::size_t{2});
    for (auto prior : {active, cached}) {
        prior.state = SlotState::DirtyRecovery;
        prior.dirty = true;
        prior.roomId.clear();
        prior.idleSinceMs = 0;
        CHECK_EQ(recovery->at(static_cast<std::size_t>(prior.slotId)), prior);
    }
    CHECK(!restarted.allocate("map", "locked", 45, 11, 50, 300));
    CHECK(!restarted.completeCleaning(active.slotId));
    CHECK(restarted.beginCleaning(active.slotId));
    CHECK(restarted.completeCleaning(active.slotId));
    CHECK(!restarted.allocate("map", "still-locked", 45, 11, 50, 301));
    CHECK(restarted.beginCleaning(cached.slotId));
    CHECK(restarted.completeCleaning(cached.slotId));
    auto const cleanLedger = SlotLedger{path}.loadNonEmpty(&err);
    CHECK_MSG(cleanLedger && cleanLedger->empty(), err);
    auto const fresh = restarted.allocate("map", "unlocked", 45, 11, 50, 302, &err);
    CHECK_MSG(fresh.has_value(), err);
    CHECK_EQ(fresh->slot.originX, active.originX + 2000);
    CHECK_EQ(fresh->slot.state, SlotState::Building);

    auto const editLedger = temp.path() / "edit-ledger.json";
    ArenaSlot const editSlot{.slotId = SlotPool::kEditSlotId, .originX = 1000, .originY = 64,
        .state = SlotState::Building, .templateId = "map", .roomId = "edit-lease", .sizeX = 4, .sizeY = 4, .sizeZ = 4};
    {
        SlotPool preflight{cfg, editLedger};
        CHECK_MSG(preflight.initialize(&err).has_value(), err);
        CHECK_MSG(preflight.reserveEdit(editSlot, &err), err);
        CHECK(!preflight.reserveEdit(editSlot));
    }
    {
        SlotPool preflightRestart{cfg, editLedger};
        auto const none = preflightRestart.initialize(&err);
        CHECK_MSG(none && none->empty(), err); // Crash before the first world write must not erase pre-existing terrain.
        CHECK_MSG(preflightRestart.reserveEdit(editSlot, &err), err);
        CHECK_MSG(preflightRestart.markEditWritable(editSlot.slotId, &err), err);
        CHECK(!preflightRestart.forgetUnwrittenEdit(editSlot.slotId));
    }
    {
        SlotPool writeRestart{cfg, editLedger};
        auto const recoverEdit = writeRestart.initialize(&err);
        CHECK_MSG(recoverEdit && recoverEdit->size() == 1, err);
        CHECK_EQ(recoverEdit->front().slotId, SlotPool::kEditSlotId);
        CHECK_EQ(recoverEdit->front().state, SlotState::DirtyRecovery);
        CHECK(!writeRestart.allocate("map", "blocked-by-edit-recovery", 8, 8, 8, 400));
        CHECK(writeRestart.beginCleaning(SlotPool::kEditSlotId));
        CHECK(writeRestart.completeCleaning(SlotPool::kEditSlotId));
        CHECK(writeRestart.allocate("map", "edit-cleared", 8, 8, 8, 401).has_value());
    }
}

void testDirtyBlockTrackerDedupRestoreAndThreshold() {
    using Result = DirtyBlockRecordResult;
    using Entity = BlockEntitySnapshotState;
    Block const original{}, replacement{}, water{};
    DirtyBlockTracker tracker{3};
    DirtyBlockSnapshot const high{{1, -2, 70, 5}, {0, 1, 2}, &original, &water, Entity::Present, {0x0A, 0x00}};
    DirtyBlockSnapshot const low{{0, 3, 70, 1}, {1, 2, 0}, &original, nullptr, Entity::Absent, {}};
    DirtyBlockSnapshot const next{{0, 3, 70, 2}, {1, 2, 1}, &original, std::nullopt, Entity::Uncaptured, {}};
    auto changed = high;
    changed.originalBlock = &replacement;
    changed.originalLiquid = nullptr;
    changed.blockEntityNbt = {0x01};
    CHECK_EQ(tracker.record("one", high), Result::Recorded);
    CHECK_EQ(tracker.record("one", next), Result::Recorded);
    CHECK_EQ(tracker.record("one", low), Result::Recorded);
    CHECK_EQ(tracker.record("one", changed), Result::AlreadyRecorded); // duplicates do not consume the limit
    CHECK_EQ(tracker.record("two", changed), Result::Recorded);

    auto plan = tracker.restorePlan("one");
    CHECK(!plan.fullRebuildRequired);
    CHECK_EQ(plan.blocks.size(), std::size_t{3});
    CHECK_EQ(plan.blocks[0].worldPos, low.worldPos);
    CHECK_EQ(plan.blocks[1].worldPos, next.worldPos);
    CHECK_EQ(plan.blocks[2].worldPos, high.worldPos);
    CHECK_EQ(plan.blocks[2].templatePos, high.templatePos);
    CHECK_EQ(plan.blocks[2].originalBlock, &original);
    CHECK_EQ(plan.blocks[2].originalLiquid, std::optional<Block const*>{&water});
    CHECK_EQ(plan.blocks[2].blockEntityState, Entity::Present);
    CHECK_EQ(plan.blocks[2].blockEntityNbt, high.blockEntityNbt);
    CHECK_EQ(plan.blocks[0].originalLiquid, std::optional<Block const*>{nullptr});
    CHECK(!plan.blocks[1].originalLiquid.has_value());
    CHECK_EQ(tracker.restorePlan("one").blocks.size(), std::size_t{3}); // read is non-destructive

    changed.worldPos.dimension = 0; // same XYZ, different dimension still counts as a distinct coordinate
    CHECK_EQ(tracker.record("one", changed), Result::FullRebuildRequired);
    plan = tracker.restorePlan("one");
    CHECK(plan.fullRebuildRequired);
    CHECK(plan.blocks.empty());
    CHECK_EQ(tracker.record("one", high), Result::FullRebuildRequired);
    auto const other = tracker.restorePlan("two");
    CHECK(!other.fullRebuildRequired);
    CHECK_EQ(other.blocks.size(), std::size_t{1});
    CHECK_EQ(other.blocks[0].originalBlock, &replacement);
    tracker.clearRoom("one");
    CHECK(!tracker.restorePlan("one").fullRebuildRequired);
    CHECK_EQ(tracker.record("one", high), Result::Recorded);
    CHECK_EQ(tracker.restorePlan("two").blocks.size(), std::size_t{1});
}

// ============================================================================
// 9. Bilingual resources and functional items (P3)
// ============================================================================

void testI18nBilingualLoadFormatAndFallback() {
    std::filesystem::path const langDir{gRepoRoot / "resources/lang"};
    CHECK(std::filesystem::is_regular_file(langDir / "zh_CN.json"));
    CHECK(std::filesystem::is_regular_file(langDir / "en_US.json"));
    CHECK(i18n::init(langDir, "zh_CN"));
    CHECK_EQ(i18n::tr("ui.leave_confirm.title"), "确认撤离？");
    CHECK_EQ(i18n::tr("ui.leave_confirm.title", "zh_CN"), "确认撤离？");
    CHECK_EQ(i18n::tr("ui.leave_confirm.title", "en_US"), "Confirm Extraction?");
    CHECK_EQ(i18n::tr("ui.leave_confirm.title", "EN-gb"), "Confirm Extraction?");
    CHECK_EQ(i18n::trf("room.build.progress", "靶场", 42), "正在生成地图 靶场（42%）。");
    CHECK_EQ(i18n::trfLocale("room.build.progress", "en_US", "Range", 42), "Building map Range (42%).");
    CHECK_EQ(i18n::trfLocale("room.build.progress", "en_US", "Range"), "Building map {0} ({1}%).");
    CHECK_EQ(i18n::tr("unit.missing.key", "en_US"), "unit.missing.key");
    CHECK_EQ(i18n::trfLocale("unit.missing.{0}", "en_US", 42), "unit.missing.{0}");
    i18n::setDefaultLocale("en_US");
    CHECK_EQ(i18n::tr("ui.leave_confirm.title", "fr_FR"), "Confirm Extraction?");
    i18n::setDefaultLocale("zh_CN");
}

void testI18nMissingTranslationFallsBackToDefaultCatalog() {
    TempDirGuard temp("i18n-fallback");
    auto const zh = temp.path() / "zh_CN.json";
    auto const en = temp.path() / "en_US.json";
    CHECK(JsonStorage::writeJsonAtomic(zh, {{"greeting", "你好 {0}"}, {"bad_format", "Broken {"}}));
    CHECK(JsonStorage::writeJsonAtomic(en, {{"english_only", "English only"}}));
    CHECK(i18n::init(temp.path(), "zh_CN"));
    CHECK_EQ(i18n::trfLocale("greeting", "en_US", "队员"), "你好 队员");
    CHECK_EQ(i18n::trfLocale("bad_format", "en_US", 42), "Broken {");
    auto const owned = i18n::tr("greeting", "zh_CN");
    CHECK(JsonStorage::writeJsonAtomic(zh, {{"greeting", "欢迎 {0}"}}));
    CHECK(i18n::init(temp.path(), "zh_CN"));
    CHECK_EQ(i18n::trfLocale("greeting", "en_US", "队员"), "欢迎 队员");
    CHECK_EQ(owned, "你好 {0}");
    CHECK(i18n::init(gRepoRoot / "resources/lang", "zh_CN"));
}

void testRespawnWaitingHotbarLayout() {
    using Kind = FunctionalItemKind;
    std::array<std::optional<Kind>, 9> hostSlots{}, memberSlots{};
    for (auto id = 0; id <= static_cast<int>(Kind::SetupSave); ++id) {
        auto const& spec = specOf(static_cast<Kind>(id));
        if (!spec.respawnWaitingSlot) continue;
        auto const slot = *spec.respawnWaitingSlot;
        CHECK(slot >= 0 && static_cast<std::size_t>(slot) < hostSlots.size());
        auto const index = static_cast<std::size_t>(slot);
        CHECK(!hostSlots[index].has_value());
        CHECK(!spec.opOnly);
        hostSlots[index] = spec.kind;
        if (!spec.hostOnly) memberSlots[index] = spec.kind;
    }
    auto const none = std::nullopt;
    CHECK_EQ(hostSlots, (std::array<std::optional<Kind>, 9>{
        none, none, none, none, none, Kind::LoadoutSelector, none, Kind::HostConsole, Kind::LeaveRoom}));
    CHECK_EQ(memberSlots, (std::array<std::optional<Kind>, 9>{
        none, none, none, none, none, Kind::LoadoutSelector, none, none, Kind::LeaveRoom}));
    CHECK(!specOf(Kind::TeamSelector).respawnWaitingSlot);
    CHECK(!specOf(Kind::ReadyToggle).respawnWaitingSlot);
}

void testFunctionalItemsMetadataAndLeaveConfirm() {
    using Kind = FunctionalItemKind;
    using Action = LeaveConfirmAction;
    using Phase = LeaveConfirmPhase;
    struct Expected {
        Kind kind;
        std::string_view shortId;
        std::array<int, 4> slots; // lobby, waiting, in game, setup; -1 means absent
        bool opOnly;
        bool hostOnly;
        bool confirm;
    };
    constexpr Expected expected[] = {
        {Kind::LobbyHub,         "lobby_hub",        { 5, -1, -1, -1}, false, false, false},
        {Kind::GunsmithKit,      "gunsmith_kit",     { 6, -1, -1, -1}, false, false, false},
        {Kind::ArmoryShop,       "armory_shop",      { 7, -1, -1, -1}, false, false, false},
        {Kind::AdminPanel,       "admin_panel",      { 8, -1, -1, -1}, true,  false, false},
        {Kind::TeamSelector,     "team_selector",    {-1,  4, -1, -1}, false, false, false},
        {Kind::LoadoutSelector,  "loadout_selector", {-1,  5, -1, -1}, false, false, false},
        {Kind::ReadyToggle,      "ready_toggle",     {-1,  6, -1, -1}, false, false, false},
        {Kind::HostConsole,      "host_console",     {-1,  7,  7, -1}, false, true,  false},
        {Kind::LeaveRoom,        "leave_room",       {-1,  8,  8, -1}, false, false, true },
        {Kind::WandBounds,       "wand_bounds",      {-1, -1, -1,  0}, true,  false, false},
        {Kind::MarkerGather,     "marker_gather",    {-1, -1, -1,  1}, true,  false, false},
        {Kind::MarkerRed,        "marker_red",       {-1, -1, -1,  2}, true,  false, false},
        {Kind::MarkerBlue,       "marker_blue",      {-1, -1, -1,  3}, true,  false, false},
        {Kind::MarkerObjective,  "marker_objective", {-1, -1, -1,  4}, true,  false, false},
        {Kind::SetupUndo,        "setup_undo",       {-1, -1, -1,  7}, true,  false, false},
        {Kind::SetupSave,        "setup_save",       {-1, -1, -1,  8}, true,  false, false},
    };
    CHECK(i18n::init(gRepoRoot / "resources/lang", "zh_CN"));
    // Compare the server definitions with the actual behavior and resource packs.
    auto const packs = gRepoRoot / "resources/packs";
    auto const itemDir = packs / "bedrockops_bp/items";
    auto const readLabels = [&](std::string const& locale) {
        std::ifstream input(packs / "bedrockops_rp/texts" / (locale + ".lang"));
        CHECK(input.good());
        std::map<std::string, std::string> labels;
        for (std::string line; std::getline(input, line);) {
            if (line.empty() || line.starts_with("##")) continue;
            auto const pos = line.find('=');
            CHECK(pos != std::string::npos);
            CHECK(labels.emplace(line.substr(0, pos), line.substr(pos + 1)).second);
        }
        return labels;
    };
    auto const zh = readLabels("zh_CN");
    auto const en = readLabels("en_US");
    std::size_t itemCount = 0;
    for (auto const& file : std::filesystem::directory_iterator(itemDir)) {
        if (file.is_regular_file() && file.path().extension() == ".json") ++itemCount;
    }
    CHECK_EQ(itemCount, std::size(expected));
    for (auto const& row : expected) {
        auto const& spec = specOf(row.kind);
        auto const shortId = std::string(row.shortId);
        CHECK_EQ(spec.kind, row.kind);
        CHECK_EQ(spec.itemId, "bedrockops:" + shortId);
        CHECK_EQ(spec.hintKey, "ui.item_hint." + shortId);
        CHECK(isFunctionalItemId(spec.itemId));
        CHECK(!isFunctionalItemId(row.shortId));
        CHECK(!spec.labelZh.empty() && !spec.labelEn.empty());
        CHECK_NE(spec.labelZh, spec.labelEn);
        CHECK_NE(i18n::tr(spec.hintKey, "zh_CN"), spec.hintKey);
        CHECK_NE(i18n::tr(spec.hintKey, "en_US"), spec.hintKey);
        auto const file = JsonStorage::readJsonFile(itemDir / (shortId + ".json"));
        CHECK(file.has_value());
        auto const& item = file->at("minecraft:item");
        CHECK_EQ(item.at("description").at("identifier").get_ref<std::string const&>(), spec.itemId);
        auto const& key = item.at("components").at("minecraft:display_name").at("value").get_ref<std::string const&>();
        CHECK_EQ(key, "item." + std::string(spec.itemId) + ".name");
        CHECK_EQ(zh.at(key), spec.labelZh);
        CHECK_EQ(en.at(key), spec.labelEn);
        std::array const slots{spec.lobbySlot, spec.waitingSlot, spec.inGameSlot, spec.setupSlot};
        for (std::size_t i = 0; i < slots.size(); ++i) CHECK_EQ(slots[i].value_or(-1), row.slots[i]);
        CHECK_EQ(spec.opOnly, row.opOnly);
        CHECK_EQ(spec.hostOnly, row.hostOnly);
        CHECK_EQ(spec.confirmOnUse, row.confirm);
        CHECK_EQ(requiresLeaveConfirmation(row.kind), row.confirm);
    }
    CHECK(!isFunctionalItemId("bedrockops:unknown"));
    CHECK(!isFunctionalItemId("gamemod:lobby_hub"));
    CHECK(!isFunctionalItemId("minecraft:paper"));
    auto const invalid = static_cast<Kind>(std::size(expected));
    CHECK(!requiresLeaveConfirmation(invalid));
    bool threw = false;
    try { (void)specOf(invalid); } catch (std::out_of_range const&) { threw = true; }
    CHECK(threw);

    LeaveConfirmTracker tracker;
    auto const first = tracker.onUse("alice", "room", Phase::Waiting, 10);
    CHECK_EQ(first.action, Action::Prompt);
    CHECK(first.promptId != 0);
    CHECK_EQ(tracker.onUse("alice", "room", Phase::Waiting, 10).action, Action::Ignored);
    auto const second = tracker.onUse("alice", "room", Phase::Waiting, 11);
    CHECK_EQ(second.action, Action::Confirmed);
    CHECK_EQ(second.promptId, first.promptId);
    CHECK(!tracker.onClientResponse("alice", "room", Phase::Waiting, 12, first.promptId, true));
}

void testLeaveConfirmClientResponseAndTimeout() {
    using Action = LeaveConfirmAction;
    using Phase = LeaveConfirmPhase;
    LeaveConfirmTracker tracker;
    auto const first = tracker.onUse("alice", "room", Phase::InGame, 10);
    CHECK_EQ(first.action, Action::Prompt);
    CHECK_EQ(first.expireTick, std::uint64_t{110});
    CHECK_EQ(LeaveConfirmTracker::kWindowTicks, std::uint64_t{100});
    CHECK(!tracker.onClientResponse("bob", "room", Phase::InGame, 11, first.promptId, true));
    CHECK(!tracker.onClientResponse("alice", "room", Phase::InGame, 12, first.promptId + 1, true));
    CHECK(tracker.onClientResponse("alice", "room", Phase::InGame, 109, first.promptId, true));
    CHECK(!tracker.onClientResponse("alice", "room", Phase::InGame, 109, first.promptId, true));

    auto const cancelled = tracker.onUse("alice", "room", Phase::InGame, 120);
    CHECK(!tracker.onClientResponse("alice", "room", Phase::InGame, 121, cancelled.promptId, false));
    CHECK(!tracker.onClientResponse("alice", "room", Phase::InGame, 122, cancelled.promptId, true));
    auto const stale = tracker.onUse("alice", "room", Phase::InGame, 130);
    CHECK(!tracker.onClientResponse("alice", "room", Phase::InGame, 230, stale.promptId, true));
    auto const fresh = tracker.onUse("alice", "room", Phase::InGame, 230);
    CHECK_EQ(fresh.action, Action::Prompt);
    CHECK_NE(fresh.promptId, stale.promptId);
    tracker.pruneExpired(fresh.expireTick);
    CHECK(!tracker.onClientResponse("alice", "room", Phase::InGame, fresh.expireTick, fresh.promptId, true));
}

void testLeaveConfirmRoomPhaseAndSessionTransitions() {
    using Action = LeaveConfirmAction;
    using Phase = LeaveConfirmPhase;
    LeaveConfirmTracker tracker;
    auto const previous = tracker.onUse("alice", "a", Phase::Waiting, 10);
    CHECK(!tracker.onClientResponse("alice", "b", Phase::Waiting, 11, previous.promptId, true));
    CHECK(!tracker.onClientResponse("alice", "a", Phase::Waiting, 12, previous.promptId, true));
    auto const current = tracker.onUse("alice", "b", Phase::Waiting, 13);
    CHECK_EQ(current.action, Action::Prompt);
    auto const spectating = tracker.onUse("alice", "b", Phase::Spectating, 14);
    CHECK_EQ(spectating.action, Action::Prompt);
    CHECK_NE(spectating.promptId, current.promptId);
    CHECK(!tracker.onClientResponse("alice", "b", Phase::Spectating, 15, current.promptId, true));
    tracker.invalidate("alice");
    CHECK(!tracker.onClientResponse("alice", "b", Phase::Spectating, 16, spectating.promptId, true));
    CHECK_EQ(tracker.onUse("alice", "b", Phase::Unavailable, 17).action, Action::Ignored);
    CHECK_EQ(tracker.onUse("alice", "b", Phase::RespawnWait, 18).action, Action::Prompt);
}

// ============================================================================
// 10. Shop, wallet, and eligible-match supplies/rewards (P5)
// ============================================================================

using economy::CurrencyType;
using economy::PurchaseResult;

std::filesystem::path shopTemplatePath() { return gRepoRoot / "resources/server/shop.json"; }

class EconomyFixture {
public:
    explicit EconomyFixture(std::filesystem::path const& existingShop = {})
        : dbPath(temp.path() / "economy.db"), shopPath(existingShop.empty() ? temp.path() / "shop.json" : existingShop),
          service(economy::EconomyService::getInstance()) {
        std::string err;
        if (existingShop.empty()) CHECK_MSG(service.prepareShopCatalog(shopPath, false, &err), err);
        CHECK_MSG(service.open(dbPath, shopPath, &err), err);
    }
    ~EconomyFixture() { service.close(); }
    EconomyFixture(EconomyFixture const&) = delete;
    EconomyFixture& operator=(EconomyFixture const&) = delete;

    [[nodiscard]] nlohmann::json snapshot(std::string_view uuid) const {
        auto const state = service.exportClientSnapshot(uuid);
        CHECK(state.has_value());
        return *state;
    }

private:
    TempDirGuard temp{"economy"};

public:
    std::filesystem::path const dbPath;
    std::filesystem::path const shopPath;
    economy::EconomyService& service;
};

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using StatementHandle = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

SqliteHandle openTestSqlite(std::filesystem::path const& path, int flags) {
    sqlite3* raw = nullptr;
    auto const rc = sqlite3_open_v2(JsonStorage::pathToUtf8(path).c_str(), &raw, flags, nullptr);
    SqliteHandle db(raw, &sqlite3_close);
    CHECK_MSG(rc == SQLITE_OK, sqlite3_errstr(rc));
    return db;
}

std::array<std::int64_t, 4> economyRowCounts(std::filesystem::path const& path) {
    auto const db = openTestSqlite(path, SQLITE_OPEN_READONLY);
    sqlite3_stmt* raw = nullptr;
    auto const rc = sqlite3_prepare_v2(db.get(), R"sql(
        SELECT (SELECT count(*) FROM player_wallets), (SELECT count(*) FROM player_ownerships),
               (SELECT count(*) FROM player_supplies), (SELECT count(*) FROM player_economy_ledger);
    )sql", -1, &raw, nullptr);
    StatementHandle stmt(raw, &sqlite3_finalize);
    CHECK_MSG(rc == SQLITE_OK, sqlite3_errmsg(db.get()));
    CHECK_EQ(sqlite3_step(stmt.get()), SQLITE_ROW);
    return {sqlite3_column_int64(stmt.get(), 0), sqlite3_column_int64(stmt.get(), 1),
            sqlite3_column_int64(stmt.get(), 2), sqlite3_column_int64(stmt.get(), 3)};
}

economy::PurchaseRequest quote(economy::ShopCatalog const& catalog, std::string_view uuid, std::string_view nonce,
                              std::string_view sku, std::int64_t quantity = 1) {
    auto const* item = catalog.findItem(sku);
    CHECK_MSG(item != nullptr, std::string(sku));
    return {std::string(uuid), std::string(nonce), item->skuId, quantity, item->currency, item->price, catalog.catalogHash};
}

void testEconomyShopCatalogAndAtomicTx() {
    using Category = economy::ShopCategory;
    EconomyFixture fixture;
    auto& service = fixture.service;
    auto const catalog = service.getCatalog();
    CHECK_EQ(catalog.schemaVersion, 1);
    auto const& hash = catalog.catalogHash;
    CHECK_EQ(hash.size(), std::size_t{16});
    CHECK(hash.find_first_not_of("0123456789abcdef") == std::string::npos);
    std::set<Category> categories;
    for (auto const& item : catalog.items) categories.insert(item.category);
    std::set<Category> const expected{Category::Primary, Category::Secondary, Category::Melee, Category::Tactical,
                                     Category::Attachment, Category::Preset, Category::Supply};
    CHECK_EQ(categories, expected);
    auto const wireCatalog = service.exportCatalogSnapshot();
    CHECK_EQ(wireCatalog.at("categoryKeys").size(), std::size_t{9});
    CHECK_EQ(wireCatalog.at("catalogHash"), hash);
    for (auto cat : expected) CHECK(wireCatalog.at("categoryKeys").contains(economy::toString(cat)));

    CHECK(service.grantCurrency("buyer", CurrencyType::ArenaCoins, 650, "coins", "fixture"));
    CHECK(service.grantCurrency("buyer", CurrencyType::KillPoints, 200, "points", "fixture"));
    auto const rifle = quote(catalog, "buyer", "rifle", "shop_m4a1_bare");
    auto const scope = quote(catalog, "buyer", "scope", "shop_scope_acog");
    auto const preset = quote(catalog, "buyer", "preset", "shop_assault_default");
    auto const rejectUnchanged = [&](economy::PurchaseRequest const& request, PurchaseResult result) {
        auto const before = fixture.snapshot(request.uuid);
        auto const counts = economyRowCounts(fixture.dbPath);
        CHECK_EQ(service.executePurchase(request), result);
        CHECK_EQ(fixture.snapshot(request.uuid), before);
        CHECK_EQ(economyRowCounts(fixture.dbPath), counts);
    };

    auto bad = rifle;
    ++bad.expectedUnitPrice;
    rejectUnchanged(bad, PurchaseResult::PriceMismatch);
    bad = rifle;
    bad.expectedCurrency = CurrencyType::KillPoints;
    rejectUnchanged(bad, PurchaseResult::PriceMismatch);
    bad = rifle;
    bad.shopCatalogHash = "stale-catalog";
    rejectUnchanged(bad, PurchaseResult::PriceMismatch);
    bad.shopCatalogHash.clear();
    rejectUnchanged(bad, PurchaseResult::PriceMismatch);
    rejectUnchanged(scope, PurchaseResult::PrerequisiteMissing);
    rejectUnchanged(quote(catalog, "buyer", "over-limit", "shop_spare_ammo_ticket", 100), PurchaseResult::LimitReached);

    // The rejected quotes above did not poison these same nonces.
    CHECK_EQ(service.executePurchase(rifle), PurchaseResult::Success);
    rejectUnchanged(rifle, PurchaseResult::AlreadyProcessedIdempotent);
    bad = rifle;
    bad.txNonce = "already-owned";
    rejectUnchanged(bad, PurchaseResult::AlreadyOwned);
    rejectUnchanged(preset, PurchaseResult::InsufficientFunds); // prerequisite now met; 150 < 300 coins
    CHECK_EQ(service.executePurchase(scope), PurchaseResult::Success);
    auto const state = fixture.snapshot("buyer");
    CHECK_EQ(state.at("wallet").get<economy::PlayerWallet>(), (economy::PlayerWallet{"buyer", 100, 150}));
    auto const owned = state.at("ownerships").get<std::vector<economy::PlayerOwnershipEntry>>();
    CHECK_EQ(owned.size(), std::size_t{2});
    CHECK(std::ranges::any_of(owned, [](auto const& entry) { return entry.itemId == "m4a1_bare" && entry.source == "shop"; }));
    CHECK(std::ranges::any_of(owned, [](auto const& entry) { return entry.itemId == "scope_acog" && entry.source == "shop"; }));
    CHECK_EQ(state.at("purchaseLimitsRemaining").at(rifle.skuId), 0);
    CHECK_EQ(state.at("purchaseLimitsRemaining").at(scope.skuId), 0);
    CHECK(state.at("supplies").empty());
    CHECK((economyRowCounts(fixture.dbPath) == std::array<std::int64_t, 4>{2, 2, 0, 4}));

    economy::EconomyStore readback;
    CHECK(readback.open(fixture.dbPath));
    auto const ledger = readback.getRecentLedger("buyer");
    CHECK_EQ(ledger.size(), std::size_t{4});
    CHECK_EQ(ledger[0].txNonce, scope.txNonce);
    CHECK_EQ(ledger[0].txType, "shop_buy");
    CHECK_EQ(ledger[0].currency, "kill_points");
    CHECK_EQ(ledger[0].deltaAmount, -100);
    CHECK_EQ(ledger[0].balanceAfter, 100);
    CHECK_EQ(ledger[1].txNonce, rifle.txNonce);
    CHECK_EQ(ledger[1].currency, "arena_coins");
    CHECK_EQ(ledger[1].deltaAmount, -500);
    CHECK_EQ(ledger[1].balanceAfter, 150);
}

void testEconomyCatalogHashReloadIsStableAndRejectsStaleQuotes() {
    TempDirGuard temp("shop-reload");
    auto const path = temp.path() / "shop.json";
    auto const source = JsonStorage::readJsonFile(shopTemplatePath());
    CHECK(source.has_value());
    CHECK(JsonStorage::writeJsonAtomic(path, *source));
    EconomyFixture fixture{path};
    auto& service = fixture.service;
    auto const initial = service.getCatalog();
    auto const stale = quote(initial, "buyer", "reload-purchase", "shop_iron_sword");
    auto updated = *source;
    updated["catalogHash"] = "not-the-authoritative-hash";
    CHECK(JsonStorage::writeJsonAtomic(path, updated));
    CHECK(service.reloadCatalog());
    CHECK_EQ(service.getCatalog(), initial);

    // A display-only change keeps the price and currency unchanged, isolating the hash guard.
    updated["items"][0]["displayName"] = "Display-only change";
    CHECK(JsonStorage::writeJsonAtomic(path, updated));
    CHECK(service.reloadCatalog());
    auto const changed = service.getCatalog();
    CHECK_NE(changed.catalogHash, initial.catalogHash);
    CHECK_NE(changed.catalogHash, "not-the-authoritative-hash");
    CHECK_EQ(service.executePurchase(stale), PurchaseResult::PriceMismatch);
    CHECK(service.grantCurrency("buyer", CurrencyType::KillPoints, stale.expectedUnitPrice, "grant", "fixture"));
    auto fresh = stale;
    fresh.shopCatalogHash = changed.catalogHash;
    CHECK_EQ(service.executePurchase(fresh), PurchaseResult::Success);

    updated["items"] = "invalid-catalog";
    CHECK(JsonStorage::writeJsonAtomic(path, updated));
    std::string err;
    CHECK(!service.reloadCatalog(&err));
    CHECK(!err.empty());
    CHECK_EQ(service.getCatalog(), changed);
}

void testEconomyDualCurrencyGrantsAreIdempotent() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    CHECK(service.grantCurrency("alice", CurrencyType::KillPoints, 17, "grant-k", "fixture"));
    CHECK(service.grantCurrency("alice", CurrencyType::ArenaCoins, 80, "grant-a", "fixture"));
    CHECK(service.grantCurrency("alice", CurrencyType::KillPoints, 17, "grant-k", "same-request"));
    CHECK(service.grantCurrency("alice", CurrencyType::ArenaCoins, 80, "grant-a", "same-request"));
    CHECK(!service.grantCurrency("alice", CurrencyType::ArenaCoins, -1, "negative", "fixture"));
    CHECK((economyRowCounts(fixture.dbPath) == std::array<std::int64_t, 4>{2, 0, 0, 2}));

    economy::EconomyStore readback;
    CHECK(readback.open(fixture.dbPath));
    CHECK_EQ(readback.getWallet("alice"), (economy::PlayerWallet{"alice", 17, 80}));
    auto const ledger = readback.getRecentLedger("alice");
    CHECK_EQ(ledger.size(), std::size_t{2});
    CHECK_EQ(ledger[0].currency, "arena_coins");
    CHECK_EQ(ledger[0].deltaAmount, 80);
    CHECK_EQ(ledger[1].currency, "kill_points");
    CHECK_EQ(ledger[1].deltaAmount, 17);
}

void testEconomyPurchaseRollsBackIfLedgerWriteFails() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    auto const sword = quote(service.getCatalog(), "buyer", "rollback", "shop_iron_sword");
    CHECK(service.grantCurrency("buyer", CurrencyType::KillPoints, 40, "grant", "fixture"));
    auto const before = fixture.snapshot("buyer");
    auto const counts = economyRowCounts(fixture.dbPath);
    auto const db = openTestSqlite(fixture.dbPath, SQLITE_OPEN_READWRITE);
    // ABORT only the last statement, not the transaction: the store must undo the earlier debit and grant.
    CHECK_EQ(sqlite3_exec(db.get(), R"sql(
        CREATE TRIGGER l0_fail_purchase_ledger BEFORE INSERT ON player_economy_ledger
        WHEN NEW.tx_type = 'shop_buy' BEGIN SELECT RAISE(ABORT, 'L0 injected ledger failure'); END;
    )sql", nullptr, nullptr, nullptr), SQLITE_OK);
    CHECK_EQ(service.executePurchase(sword), PurchaseResult::DbError);
    CHECK_EQ(fixture.snapshot("buyer"), before);
    CHECK_EQ(economyRowCounts(fixture.dbPath), counts);
    CHECK_EQ(sqlite3_exec(db.get(), "DROP TRIGGER l0_fail_purchase_ledger;", nullptr, nullptr, nullptr), SQLITE_OK);
    CHECK_EQ(service.executePurchase(sword), PurchaseResult::Success); // same nonce is still usable
    auto const after = fixture.snapshot("buyer");
    CHECK_EQ(after.at("wallet").at("killPoints"), 15);
    CHECK_EQ(after.at("ownerships").size(), std::size_t{1});
    CHECK((economyRowCounts(fixture.dbPath) == std::array<std::int64_t, 4>{1, 1, 0, 2}));
}

void testEconomyPrivateAndSinglePlayerAiMatchesDoNotWriteRewards() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    // Room classification is a caller responsibility; P5 receives the authoritative false flag.
    economy::MatchRewardRequest cases[]{
        {.uuid = "private-player", .matchId = "private-room", .isEligibleForRewards = false,
         .won = true, .kills = 6, .headshots = 2},
        {.uuid = "solo-player", .matchId = "single-player-ai", .isEligibleForRewards = false,
         .won = true, .kills = 6, .headshots = 2},
    };
    for (auto const& match : cases) {
        std::string err;
        auto const receipt = service.settleMatchRewards(match, {}, &err);
        CHECK_MSG(receipt.has_value(), err);
        CHECK_EQ(receipt->killPoints, 0);
        CHECK_EQ(receipt->arenaCoins, 0);
        CHECK(!receipt->alreadyProcessed && !receipt->dailyCoinCapReached);
        CHECK(service.consumeActiveSuppliesForMatch(match.uuid, match.matchId, false).empty());
        CHECK((economyRowCounts(fixture.dbPath) == std::array<std::int64_t, 4>{0, 0, 0, 0}));
    }
    for (auto& match : cases) {
        match.isEligibleForRewards = true; // positive control with identical player/match IDs
        auto const receipt = service.settleMatchRewards(match);
        CHECK(receipt.has_value());
        CHECK_EQ(receipt->killPoints, 6);
        CHECK_EQ(receipt->arenaCoins, 150); // 30 finish + 50 win + 6*10 kills + 2*5 headshots
        auto const replay = service.settleMatchRewards(match);
        CHECK(replay && replay->alreadyProcessed);
        CHECK_EQ(replay->killPoints, 0);
        CHECK_EQ(replay->arenaCoins, 0);
    }
    CHECK((economyRowCounts(fixture.dbPath) == std::array<std::int64_t, 4>{4, 0, 0, 4}));
}

void testEconomySupplyPurchaseActivationAndEligibleStart() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    auto const ticket = quote(service.getCatalog(), "buyer", "supply", "shop_spare_ammo_ticket", 2);
    CHECK(service.grantCurrency("buyer", CurrencyType::ArenaCoins, 1000, "grant", "fixture"));
    CHECK_EQ(service.executePurchase(ticket), PurchaseResult::Success);
    CHECK_EQ(service.executePurchase(ticket), PurchaseResult::AlreadyProcessedIdempotent);
    auto const state = fixture.snapshot("buyer");
    CHECK_EQ(state.at("wallet").at("arenaCoins"), 760);
    CHECK(state.at("ownerships").empty());
    CHECK_EQ(state.at("purchaseLimitsRemaining").at(ticket.skuId), 97); // buy 2 packs, not 10 individual grants
    auto const supply = [&]() {
        auto const snapshot = fixture.snapshot("buyer");
        auto const entries = snapshot.at("supplies").get<std::vector<economy::PlayerSupplyEntry>>();
        CHECK_EQ(entries.size(), std::size_t{1});
        CHECK_EQ(entries[0].skuId, ticket.skuId);
        return entries[0];
    };
    CHECK_EQ(supply().quantity, 10);
    CHECK_EQ(supply().activeMatchesRemaining, 0);
    CHECK(!service.activateSupplyForNextMatch("buyer", ticket.skuId, false));
    CHECK_EQ(fixture.snapshot("buyer"), state);
    CHECK(service.activateSupplyForNextMatch("buyer", ticket.skuId, true));
    CHECK(!service.activateSupplyForNextMatch("buyer", ticket.skuId, true));
    auto const active = supply();
    CHECK_EQ(active.quantity, 9);
    CHECK_EQ(active.durationMatches, 1);
    CHECK_EQ(active.activeMatchesRemaining, 1);
    auto const activeCounts = economyRowCounts(fixture.dbPath);
    CHECK(service.consumeActiveSuppliesForMatch("buyer", "private", false).empty());
    CHECK(service.consumeActiveSuppliesForMatch("buyer", "", true).empty());
    CHECK_EQ(economyRowCounts(fixture.dbPath), activeCounts);
    CHECK_EQ(supply(), active);

    auto const used = service.consumeActiveSuppliesForMatch("buyer", "ranked-1", true);
    CHECK_EQ(used.size(), std::size_t{1});
    CHECK_EQ(used[0].skuId, ticket.skuId);
    CHECK_EQ(used[0].consumableKind, "reserve_ammo_boost");
    CHECK_EQ(used[0].quantity, 9);
    CHECK_EQ(used[0].activeMatchesRemaining, 0);
    CHECK_EQ(supply(), used[0]);
    // A replay must not spend a newly activated use, even though stock is now available again.
    CHECK(service.activateSupplyForNextMatch("buyer", ticket.skuId, true));
    auto const rearmed = supply();
    CHECK_EQ(rearmed.quantity, 8);
    CHECK_EQ(rearmed.activeMatchesRemaining, 1);
    auto const rearmedCounts = economyRowCounts(fixture.dbPath);
    CHECK(service.consumeActiveSuppliesForMatch("buyer", "ranked-1", true).empty());
    CHECK_EQ(economyRowCounts(fixture.dbPath), rearmedCounts);
    CHECK_EQ(supply(), rearmed);
    auto const usedAgain = service.consumeActiveSuppliesForMatch("buyer", "ranked-2", true);
    CHECK_EQ(usedAgain.size(), std::size_t{1});
    CHECK_EQ(supply().activeMatchesRemaining, 0);
}

void testProductPurchasePolicyDoesNotDoubleChargeAliases() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    auto const catalog = service.getCatalog();
    CHECK(service.grantCurrency("policy-buyer", CurrencyType::ArenaCoins, 2000, "coins", "test"));
    CHECK(service.grantCurrency("legacy-alias-owner", CurrencyType::ArenaCoins, 2000, "coins", "test"));
    CHECK(service.grantOwnership("legacy-alias-owner", "fixture-old-id", "test"));
    auto original = quote(catalog, "policy-buyer", "old-nonce", "shop_m4a1_bare");
    CHECK_EQ(service.executePurchase(original), PurchaseResult::Success);
    economy::PurchasePolicy const blocked{.canSell = false, .entitlementAliases = {}, .taczEntityId = {}, .iconItemId = {}};
    economy::PurchasePolicy const aliased{
        .canSell = true, .entitlementAliases = {"fixture-old-id"}, .taczEntityId = {}, .iconItemId = {}};
    auto const assertUnchanged = [&](economy::PurchaseRequest const& request, economy::PurchasePolicy const& policy,
                                      PurchaseResult expected) {
        auto const before = fixture.snapshot(request.uuid);
        auto const rows = economyRowCounts(fixture.dbPath);
        CHECK_EQ(service.executePurchase(request, policy), expected);
        CHECK_EQ(fixture.snapshot(request.uuid), before);
        CHECK_EQ(economyRowCounts(fixture.dbPath), rows);
    };
    auto staleRetry = original;
    staleRetry.shopCatalogHash = "stale-after-publication-change";
    assertUnchanged(staleRetry, blocked, PurchaseResult::AlreadyProcessedIdempotent);
    original.txNonce = "fresh-request-unbound-product";
    assertUnchanged(original, blocked, PurchaseResult::Disabled);
    auto buyer = quote(catalog, "legacy-alias-owner", "alias-purchase", "shop_m4a1_bare");
    assertUnchanged(buyer, aliased, PurchaseResult::AlreadyOwned);
    ++buyer.expectedUnitPrice;
    assertUnchanged(buyer, aliased, PurchaseResult::PriceMismatch);
}

void testGroupedProductArchiveRequiresEveryOfferOffShelf() {
    ArmoryItem base{}, alias{};
    base.id = "archival-base";
    base.category = ArmoryCategory::Primary;
    base.taczEntityId = "tacz:l0_fixture";
    alias = base;
    alias.id = "legacy-item-alias";
    alias.category = ArmoryCategory::Secondary;
    std::vector<ArmoryItem> const sources{base, alias};
    auto const key = products::armoryKey(base);
    CHECK_EQ(products::armoryKey(alias), key);
    economy::ShopCatalog catalog{};
    CHECK(!products::groupState(catalog, key, sources).canArchive());
    economy::ShopItem first{}, second{};
    first.skuId = "legacy-first";
    first.category = economy::ShopCategory::Primary;
    first.permanent = true;
    first.itemId = base.id;
    first.enabled = false;
    second = first;
    second.skuId = "legacy-second";
    second.itemId = alias.id;
    second.category = economy::ShopCategory::Secondary;
    second.enabled = true;
    catalog.items = {first, second};
    CHECK_EQ(products::productKey(first, sources), products::productKey(second, sources));
    CHECK_EQ(products::groupState(catalog, key, sources).count, std::size_t{2});
    CHECK(!products::groupState(catalog, key, sources).canArchive());
    catalog.items[1].enabled = false;
    CHECK(products::groupState(catalog, key, sources).canArchive());
    catalog.items[0].archived = true;
    CHECK(!products::groupState(catalog, key, sources).canArchive());
}

void testThrowableSelectionKeepsPerSlotMultiplicity() {
    CHECK_EQ(throwable_defaults::items.size(), std::size_t{4});
    CHECK_EQ(throwable_defaults::items[0].itemId, std::string_view{"bedrock_throw:m67_frag"});
    std::vector<std::string> selected{"throwable:m67_frag", "throwable:m67_frag", "throwable:m84_flash"};
    auto resolved = throwable_defaults::resolveSelected(selected, [](std::string const& id) -> std::optional<std::string> {
        if (id == "throwable:m67_frag") return "bedrock_throw:m67_frag";
        if (id == "throwable:m84_flash") return "bedrock_throw:m84_flash";
        return std::nullopt;
    });
    CHECK_EQ(resolved.size(), std::size_t{2});
    CHECK_EQ(resolved[0], std::string{"bedrock_throw:m67_frag"});
    CHECK_EQ(resolved[1], std::string{"bedrock_throw:m67_frag"});
    auto limited = throwable_defaults::resolveSelected(selected, [](std::string const&) -> std::optional<std::string> {
        return std::nullopt;
    });
    CHECK(limited.empty());
}

// These tests drive the same SQLite transaction and read model as the server;
// no runtime BDS, fixture deployment, or mock of the storage implementation.
using Json = nlohmann::json;

PlayerCenterMatchRecord r8Match(std::string mode = "tdm") {
    PlayerCenterMatchRecord game{};
    game.history.roomId = "l0-room";
    game.history.mode = std::move(mode);
    game.history.winnerTeam = "red";
    game.history.redScore = 50;
    game.history.blueScore = 30;
    game.history.mvpUuid = "internal-alice";
    game.history.mvpName = "Alice";
    game.history.durationSec = 140;
    game.mapId = "l0-map";
    game.mapName = "Test map";
    game.reasonKey = "combat.match.target_score";
    game.completed = true;
    game.ranked = true;
    PlayerCenterPlayerRecord alice{}, bob{};
    alice.uuid = "internal-alice";
    alice.name = "Alice";
    alice.team = TeamId::Red;
    alice.stats.kills = 3;
    alice.stats.deaths = 1;
    alice.stats.headshots = 1;
    alice.rewardKills = 3;
    alice.rewardHeadshots = 1;
    bob.uuid = "internal-bob";
    bob.name = "Bob";
    bob.team = TeamId::Blue;
    bob.stats.deaths = 3;
    bob.left = true;
    if (game.history.mode == "ffa") {
        game.history.winnerTeam = "none";
        game.history.winnerUuid = alice.uuid;
        game.history.soloScore = 3;
        alice.team = bob.team = TeamId::None;
        alice.score = 3;
    }
    game.players = {alice, bob};
    return game;
}

Json r8Query(SqliteDb const& db, std::string const& requester, std::string_view kind, Json filters = Json::object(), bool ok = true) {
    filters["kind"] = kind;
    filters["requestId"] = "l0-correlation-token";
    auto const response = db.queryPlayerCenter(requester, filters);
    CHECK_EQ(response.at("kind").get<std::string>(), std::string(kind));
    CHECK_EQ(response.at("requestId"), "l0-correlation-token");
    CHECK_MSG(response.at("ok") == ok, response.dump());
    return response;
}

void testPlayerCenterAtomicReportAndLedger() {
    EconomyFixture fixture;
    SqliteDb db;
    CHECK(db.open(fixture.dbPath));
    auto& service = fixture.service;
    std::string const alice = "internal-alice", bob = "internal-bob";
    CHECK(service.grantCurrency(alice, CurrencyType::ArenaCoins, 5000, "r8-coins", "L0 fixture"));
    CHECK(service.grantCurrency(alice, CurrencyType::KillPoints, 50, "r8-points", "L0 fixture"));
    auto const shop = service.getCatalog();
    auto const boost = quote(shop, alice, "r8-boost", "shop_double_kill_points");
    CHECK_EQ(service.executePurchase(boost), PurchaseResult::Success);
    CHECK(service.activateSupplyForNextMatch(alice, boost.skuId, true));

    auto match = r8Match();
    auto const started = db.startPlayerCenterMatch(match.history);
    CHECK(started.has_value());
    match.history.matchId = *started;
    CHECK_EQ(r8Query(db, alice, "history").at("total").get<int>(), 0);
    match.players[0].boostActivationId = db.captureMatchKillPointsBoost(alice);
    CHECK(match.players[0].boostActivationId.has_value());
    auto const pointsBefore = fixture.snapshot(alice).at("wallet").at("killPoints");
    auto const coinsBefore = fixture.snapshot(alice).at("wallet").at("arenaCoins");
    economy::MatchRewardPolicy policy;
    policy.dailyCoinCap = 100; // requested 115 → 100, including the -15 cap line
    CHECK_EQ(db.settlePlayerCenterMatch(match, policy), started);
    Json const filter{{"matchId", *started}};
    auto const report = r8Query(db, alice, "report", filter).at("report");
    auto const receipt = report.at("receipt");
    CHECK_EQ(report.at("result"), "win");
    CHECK_EQ(report.at("self").at("kills"), 3);
    CHECK_EQ(receipt.at("killPoints"), 6);
    CHECK_EQ(receipt.at("arenaCoins"), 100);
    CHECK_EQ(receipt.at("doubleKillPoints"), true);
    CHECK_EQ(receipt.at("dailyCoinCapReached"), true);
    CHECK_EQ(receipt.at("balancesBefore").at("kill_points"), pointsBefore);
    CHECK_EQ(receipt.at("balancesBefore").at("arena_coins"), coinsBefore);
    std::int64_t points = 0, coins = 0, clipped = 0;
    for (auto const& line : receipt.at("lines")) {
        auto const amount = line.at("amount").get<std::int64_t>();
        if (line.at("currency") == "kill_points") points += amount;
        else if (line.at("currency") == "arena_coins") coins += amount;
        else CHECK_MSG(false, line.dump());
        if (line.at("kind") == "daily_cap") clipped += amount;
    }
    CHECK_EQ(points, 6);
    CHECK_EQ(coins, 100);
    CHECK_EQ(clipped, -15);
    for (auto const& row : report.at("players")) {
        CHECK(!row.contains("uuid") && !row.contains("receipt") && !row.contains("balances"));
    }
    CHECK_EQ(r8Query(db, bob, "report", filter).at("report").at("result").get<std::string>(), "loss");
    CHECK_EQ(r8Query(db, "stranger", "report", filter, false).at("error").get<std::string>(), "not_found");
    auto const balances = fixture.snapshot(alice).at("wallet");
    auto const rows = economyRowCounts(fixture.dbPath);
    match.players[0].rewardKills = 21; // retry cannot reprice/recredit this match
    CHECK_EQ(db.settlePlayerCenterMatch(match, policy), started);
    CHECK_EQ(economyRowCounts(fixture.dbPath), rows);
    CHECK_EQ(Json(fixture.snapshot(alice).at("wallet")), balances);
    CHECK_EQ(Json(r8Query(db, alice, "report", filter).at("report")), report);
    CHECK_EQ(r8Query(db, alice, "history").at("total").get<int>(), 1);
    for (auto const& [currency, amount] : {std::pair{"kill_points", 6}, std::pair{"arena_coins", 100}}) {
        auto const ledger = r8Query(db, alice, "ledger", {{"matchId", *started}, {"currency", currency}, {"direction", "income"}});
        CHECK_EQ(ledger.at("total"), 1);
        CHECK_EQ(ledger.at("items")[0].at("deltaAmount"), amount);
        CHECK_EQ(ledger.at("items")[0].at("matchId"), *started);
    }
    auto const spent = r8Query(db, alice, "ledger", {{"direction", "expense"}, {"currency", "arena_coins"}});
    CHECK_EQ(spent.at("total"), 1);
    CHECK_EQ(spent.at("items")[0].at("deltaAmount"), -boost.expectedUnitPrice);
    db.close();
    CHECK(db.open(fixture.dbPath));
    CHECK_EQ(Json(r8Query(db, alice, "report", filter).at("report")), report);
}

void testPlayerCenterRankingsAndIneligibleHistory() {
    TempDirGuard temp("r8-player-center-ranking");
    SqliteDb db;
    CHECK(db.open(temp.path() / "r8.db"));
    std::string const alice = "internal-alice";
    auto const team = r8Match();
    auto const solo = r8Match("ffa");
    for (int i = 0; i < 5; ++i) CHECK(db.settlePlayerCenterMatch(team).has_value());
    CHECK(db.settlePlayerCenterMatch(solo).has_value());
    for (std::string const reason : {"private", "practice", "aborted"}) {
        auto ineligible = team;
        ineligible.completed = reason != "aborted";
        ineligible.ranked = reason == "aborted";
        ineligible.ineligibleReason = reason;
        auto const id = db.settlePlayerCenterMatch(ineligible);
        CHECK(id.has_value());
        auto const report = r8Query(db, alice, "report", {{"matchId", *id}}).at("report");
        auto const receipt = report.at("receipt");
        CHECK_EQ(receipt.at("status"), "ineligible");
        CHECK_EQ(receipt.at("reason"), reason);
        CHECK_EQ(receipt.at("eligible"), false);
        CHECK_EQ(receipt.at("killPoints"), 0);
        CHECK_EQ(receipt.at("arenaCoins"), 0);
        CHECK_EQ(r8Query(db, alice, "ledger", {{"matchId", *id}}).at("total").get<int>(), 0);
    }
    auto const career = r8Query(db, alice, "career").at("career");
    CHECK_EQ(career.at("matches"), 6);
    CHECK_EQ(career.at("byMode").at("tdm").at("wins"), 5);
    CHECK_EQ(career.at("byMode").at("ffa").at("wins"), 1);
    CHECK_EQ(career.at("byMode").at("dom").at("matches"), 0);
    CHECK_EQ(career.at("byMode").at("snd").at("matches"), 0);
    for (std::string const metric : {"kills", "wins", "kd", "winRate"}) {
        auto const ranked = r8Query(db, alice, "leaderboard", {{"metric", metric}, {"mode", "tdm"}});
        auto const& leaders = ranked.at("items");
        CHECK(!leaders.empty());
        CHECK_EQ(leaders[0].at("name"), "Alice");
        CHECK_EQ(leaders[0].at("rank"), 1);
        CHECK_EQ(leaders[0].at("self"), true);
        CHECK(!leaders[0].contains("uuid"));
        if (metric == "kd" || metric == "winRate") {
            CHECK_EQ(ranked.at("minimumMatches"), 5);
            CHECK(r8Query(db, alice, "leaderboard", {{"metric", metric}, {"mode", "ffa"}}).at("items").empty());
        }
    }
    CHECK_EQ(r8Query(db, alice, "history").at("total").get<int>(), 9);
    CHECK_EQ(r8Query(db, alice, "history", {{"mode", "ffa"}, {"result", "win"}, {"map", "l0-map"}}).at("total").get<int>(), 1);
    CHECK_EQ(r8Query(db, alice, "history", {{"mode", "ffa"}, {"result", "loss"}}).at("total").get<int>(), 0);
    CHECK_EQ(r8Query(db, alice, "history", {{"result", "aborted"}}).at("total").get<int>(), 1);
}

#include "test_r10.inl"
#include "r11_teams.inl"
#include "r11_tags.inl"
#include "r11_ui.inl"
#include "r12_admin.inl"
#include "r12_notice.inl"
#include "r12_nav.inl"
#include "r13_product_commerce.inl"
#include "afk_settings.inl"

void testR12Routing() {
    RoomConfig cfg;
    cfg.mode = GameModeType::TeamDeathmatch;
    cfg.bounds = {true, 0, 400, 79, 400, 415.99f, 85.99f, 415.99f};
    Location const origin{0, 404.5f, 80, 409.5f};
    cfg.rolePoints[PointRole::RedSpawn] = {origin};
    cfg.rolePoints[PointRole::BlueSpawn] = {{0, 411.5f, 80, 409.5f}};
    auto const route = bot_policy::destinations(cfg, origin, 1);
    CHECK(route.size() >= 3);
    CHECK(route.front().x > 406.5f && route.front().x < 410.5f);
    CHECK(std::ranges::all_of(route, [&](auto const& point) { return cfg.bounds.contains(point) && point.distanceTo(origin) >= 2; }));
    CHECK(bot_policy::destinations(cfg, origin, 0).front() != route.front());
    cfg.mode = GameModeType::Domination;
    Location const goal{0, 408.5f, 82, 402.5f};
    cfg.rolePoints[PointRole::CaptureA] = {goal};
    CHECK(bot_policy::destinations(cfg, origin, 0).front() == goal);
    cfg.mode = GameModeType::FreeForAll;
    cfg.rolePoints.clear();
    cfg.rolePoints[PointRole::NeutralSpawn] = {origin};
    CHECK(!bot_policy::destinations(cfg, origin, 0).empty());
}

void testR12Schedule() {
    using namespace bot_policy;
    Pressure signal;
    BotSettings cfg;
    CHECK_EQ(available(cfg, 120, signal.load), 8);
    signal.observe(18.0);
    CHECK(signal.load == Load::Normal);
    signal.observe(17.5);
    CHECK(signal.load == Load::Busy);
    signal.observe(16); signal.observe(15.8);
    CHECK_EQ(available(cfg, 0, signal.load), 15);
    signal.observe(16);
    CHECK_EQ(available(cfg, 0, signal.load), 0);
    signal.observe(16.5);
    CHECK(signal.load == Load::Busy);
    signal.observe(18.0); signal.observe(19.9);
    CHECK(signal.load == Load::Normal);
    CHECK(interval(0, Load::Normal) < interval(9000, Load::Busy));
    Samples samples;
    for (int i = 0; i <= 200; ++i) samples.add(i);
    CHECK_EQ(samples.percentile(95), 190.0);
    CHECK_EQ(samples.percentile(99), 198.0);
    CHECK_EQ(samples.mean(), 100.5);
    FairQueue q;
    for (int n = 0; n < 1500; ++n) q.add(std::to_string(n / 15), std::to_string(n));
    std::array<unsigned, 1500> visits{};
    for (int t = 0; t < 1500; ++t) for (int i = 0; i < 32; ++i) {
        auto const actor = std::stoi(q.next());
        CHECK_EQ(actor / 15, (t * 32 + i) % 100);
        ++visits.at(actor);
    }
    CHECK(std::ranges::all_of(visits, [](auto value) { return value == 32; }));
    for (int n = 0; n < 1500; ++n) q.remove(std::to_string(n / 15), std::to_string(n));
    CHECK(q.empty());
}

} // namespace

int wmain(int argc, wchar_t const* const* argv) {
    if (argc < 3 || !std::filesystem::is_directory(argv[1]) || !std::filesystem::is_directory(argv[2])) {
        std::cerr << "Run tests/unit/run_unit_tests.ps1 to provision a temporary test directory.\n";
        return 1;
    }
    gScratchDir = argv[1];
    gRepoRoot = argv[2];

    struct TestCase {
        char const*           name;
        std::function<void()> fn;
    };

    std::vector<TestCase> const tests = {
        {"throw_stock_allocation_reconciliation", testThrowStockAllocationAndReconciliation},
        {"throw_contract_tables_permissions_death", testThrowContractTablesPermissionsAndDeathFlags},
        {"throw_contract_release_order", testThrowContractReleaseOrdering},
        {"bot_flash_strong_hold_and_recovery", testBotFlashStrongHoldAndRecovery},
        {"bot_flash_weak_delay_does_not_accumulate", testBotFlashWeakDelayDoesNotAccumulate},
        {"bot_flash_duration_and_reset", testBotFlashDurationAndReset},
        {"bot_flash_query_failure", testBotFlashQueryFailure},
        {"loadout_slot_and_weapon_filters", [] {
            using namespace gamemod_tacz::client::ui::weapon_picker;
            CHECK(fitsSlot("primary", false, typeIndex("pistol")));
            CHECK(!fitsSlot("primary", true, typeIndex("pistol")));
            CHECK(fitsSlot("secondary", true, typeIndex("smg")));
            CHECK(!fitsSlot("secondary", false, typeIndex("smg")));
            CHECK(!fitsSlot("rpg", false, 7));
            CHECK(!fitsSlot("attachment", true, 8));
            CHECK(fitsSlot("", false, 1));
            CHECK(!fitsSlot("", true, 1));
            CHECK(fitsSlot("", true, 6));
            CHECK(typeIndex("dmr") == typeIndex("sniper"));
            CHECK(typeIndex("lmg") == typeIndex("mg"));
            Filter filter;
            CHECK(filter.accepts(typeIndex("custom"), false));
            filter.category = filterIndex(typeIndex("rifle"));
            CHECK(filter.accepts(typeIndex("rifle"), false));
            CHECK(!filter.accepts(typeIndex("sniper"), true));
            filter.unlockedOnly = true;
            CHECK(!filter.accepts(typeIndex("rifle"), false));
            CHECK(filter.accepts(typeIndex("rifle"), true));
            filter.category = labels.size() - 1;
            CHECK(filter.accepts(typeIndex("custom"), true));
            CHECK(!filter.accepts(typeIndex("shotgun"), true));
        }},
        {"loadout_equipped_unlocked_then_locked", [] {
            using namespace gamemod_tacz::client::ui::weapon_picker;
            std::vector<Choice> rows{{0, false, false}, {1, true, false}, {2, false, true},
                                     {3, true, true}, {4, true, false}, {5, false, false}};
            sortChoices(rows);
            std::array<std::size_t, 6> const expected{3, 1, 4, 0, 2, 5};
            for (std::size_t i = 0; i < rows.size(); ++i) CHECK(rows[i].index == expected[i]);
            rows.clear();
            sortChoices(rows);
            CHECK(rows.empty());
        }},
        {"bot_aim_view_cone_and_angles", testBotAimViewConeAndAngles},
        {"bot_aim_turn_rate_and_shortest_arc", testBotAimTurnRateAndShortestArc},
        {"bot_aim_fire_tolerance_and_scatter", testBotAimFireToleranceAndScatter},
        {"spectate_flight_policy", testSpectateFlightPolicy},
        {"combat_sounds_bundled", [] { testCombatSoundsBuiltinC1AndWZ1To3(gRepoRoot); }},
        {"combat_sounds_discovery", [] { testCombatSoundsDiscoverDedupAndReload(gRepoRoot); }},
        {"combat_sounds_export", [] { testCombatSoundsExportExampleAndPcmRoundTrip(gRepoRoot); }},
        {"room_population_by_phase", testRoomPopulationByPhase},
        {"room_forfeit_ai_presence", testRoomForfeitPreservesAiMatchesAndStopsWithoutHumans},
        {"room_afk_warning_kick_reset", testRoomAfkWarningKickAndResetPolicy},
        {"afk_settings_wire", afk_settings_tests::afkSettingsWireContract},
        {"afk_settings_persistence", afk_settings_tests::afkSettingsPersistenceAndCas},
        {"afk_settings_requests", afk_settings_tests::afkAdminRequestContract},
        {"server_list_population", testServerListPopulation},
        {"r12_notice_announcements", testR12BotNoticeAnnouncementFilter},
        {"r12_notice_ownership", testR12BotNoticeIdentityLifecycle},
        {"r12_notice_console", testR12BotNoticeConsoleFilter},
        {"r12_notice_settings", testR12BotNoticeGuardsAndSettings},
        {"r12_nav_graph", testR12NavGraphLayersAndAStar},
        {"r12_nav_queue", testR12NavBoundedQueueAndStaleResults},
        {"r12_nav_blockers", testR12NavRoomLocalDynamicBlockers},
        {"r12_nav_traffic", testR12NavMultiBotTrafficSplit},
        {"r12_nav_yield", testR12NavLocalYielding},
        {"r12_nav_stuck", testR12NavStuckRecoveryAndConfigure},
        {"r12_nav_reload", testR12NavTemplateSharingHotReloadAndDiagnostics},
        {"r12_nav_lifecycle", testR12NavLifecycleAndGoalResolution},
        {"r12_schedule", testR12Schedule},
        {"r12_routes", testR12Routing},
        {"r12_admin_wire", r12_admin::botSettingsWireContract},
        {"r12_admin_persistence", r12_admin::botSettingsPersistenceAndCas},
        {"r12_admin_requests", r12_admin::botAdminRequestContract},
        {"r11_ui_unicode_selection_paste", r11_ui::unicodeSelectionAndPaste},
        {"r11_ui_paste_validation", r11_ui::pasteValidation},
        {"r11_ui_url_paste", r11_ui::longUrlTrimAndNoTruncation},
        {"r11_ui_secret_clipboard", r11_ui::noSecretClipboardWrites},
        {"r11_ui_cover_privacy", r11_ui::coverPrivacyDefaults},
        {"r11_ui_feedback", r11_ui::feedbackTimingAndOrdering},
        {"r11_appearance_persistence", testAppearancePersistence},
        {"r11_appearance_validation", testAppearanceValidation},
        {"r11_name_tag_relationship", testR11NameTagRelationship},
        {"r11_name_tag_reveal_window", testR11NameTagRevealWindow},
        {"r11_team_uniform_eligibility", testR11TeamUniformEligibility},
        {"r11_team_uniform_style_colors", testR11TeamUniformStyleAndLiveColors},
        {"base64_empty_and_ascii",                        testBase64EmptyAndAscii                       },
        {"base64_binary_with_nuls_all_bytes",             testBase64BinaryWithNulsAllBytes              },
        {"base64_whitespace_and_invalid_rejection",       testBase64WhitespaceAndInvalidRejection       },
        {"types_location_and_arena_bounds",               testLocationDistanceAndArenaBounds            },
        {"types_json_roundtrip",                          testTypesJsonRoundtrip                        },
        {"room_protocol_host_config_and_action",          testRoomProtocolHostConfigAndAction           },
        {"host_spawn_protection_protocol_and_legacy_config", testHostSpawnProtectionProtocolAndLegacyConfig},
        {"room_player_spawn_protection_boundaries", testRoomPlayerSpawnProtectionBoundaries},
        {"r8_player_center_protocol_discriminators", testPlayerCenterProtocolDiscriminators},
        {"server_tick_stats_conversion_and_bounds", testServerTickStatsConversionAndBounds},
        {"server_tick_stats_refresh_and_capability_gate", testServerTickStatsRefreshAndCapabilityGate},
        {"weapon_rules_reserve_bonus_and_pickup_slot", testWeaponRulesReserveBonusAndPickupSlot},
        {"manual_respawn_eligibility_and_cooldown",        testManualRespawnEligibilityAndCooldown       },
        {"factory_oem_requires_exact_gun_identity",       testOemTemplateGunIdentity                     },
        {"combat_shot_attribution_exact_room_life_and_fallback", testCombatShotAttributionRequiresExactRoomAndLife},
        {"combat_immunity_preserves_native_contact_and_other_targets", testCombatImmunityPreservesNativeContactAndOtherTargets},
        {"combat_direct_hit_live_damage_after_verification", testCombatDirectHitUsesOnlyLiveDamageAfterVerification},
        {"combat_direct_contact_exact_identity_until_post", testCombatDirectContactRequiresExactIdentityUntilPost},
        {"combat_explosion_continuation_exact_child_and_tick", testCombatExplosionContinuationBindsExactChildAndTick},
        {"combat_explosion_shooter_first_and_enemy_first", testCombatExplosionShooterFirstAndEnemyFirst},
        {"combat_explosion_no_posthumous_streak", testCombatExplosionDoesNotRestartStreak},
        {"preset_preview_resolves_first_heavy_without_armory_row", testPresetPreviewResolvesFirstHeavyGunWithoutArmoryRow},
        {"factory_oem_display_name_deduplicates_prefix",  testFactoryOemDisplayNameDeduplicatesPrefix    },
        {"armory_access_requires_listing_or_ownership",   testArmoryAccessRequiresListingOrOwnership     },
        {"empty_team_forfeit_json_default_and_override",  testEmptyTeamForfeitJsonDefaultAndOverride      },
        {"room_types_validate_params",                    testRoomParamsValidation                      },
        {"room_types_validate_points",                    testRoomPointsValidation                      },
        {"spawn_selector_farthest_from_enemy",            testSpawnSelectorFarthestFromEnemy            },
        {"spawn_selector_recent_reuse_rotation",          testSpawnSelectorRecentReuseRotation          },
        {"spawn_selector_too_close_penalty",              testSpawnSelectorTooClosePenalty              },
        {"spawn_selector_ignores_other_dimensions",       testSpawnSelectorIgnoresOtherDimensions       },
        {"spawn_selector_penalizes_confirmed_exposure",    testSpawnSelectorExposure                     },
        {"spawn_selector_single_spawn_and_empty",         testSpawnSelectorSingleSpawnAndEmptyFallback  },
        {"config_manager_defaults_invariants_persist",    testConfigManagerDefaultsInvariantsAndPersistence},
        {"tacz_reserve_config_defaults_and_serialization", testTaczReserveConfigDefaultsAndSerialization},
        {"reserve_config_cas_persistence_and_preservation", testReserveConfigCasPersistenceAndPreservation},
        {"json_storage_rooms_utf8_atomic_and_delete",     testJsonStorageRoomsUtf8AtomicAndDelete       },
        {"json_storage_armory_and_kits_roundtrip",        testJsonStorageArmoryAndKitsRoundtrip         },
        {"sqlite_db_wal_mode_and_all_five_tables",        testSqliteDbAllFiveTablesAndWal               },
        {"domination_capture_contest_and_score_clock",   testObjectiveCaptureAndContest              },
        {"snd_round_roster_and_bomb_clock",                testBombClockRoundAndDefuse                  },
        {"ffa_personal_score_and_deadline_tie",             testSoloScoreAndTimeTie                     },
        {"sqlite_db_migrates_preview_match_history",       testSqliteLegacyMatchMigration              },
        {"weapon_points_purchase_and_persistence",        testWeaponUnlockBalances                    },
        {"throwable_selection_keeps_per_slot_multiplicity", testThrowableSelectionKeepsPerSlotMultiplicity},
        {"tacz_pack_accepts_only_identical_duplicate_keys", testTaCZPackJsonIdenticalDuplicate         },
        {"tacz_pack_gun_type_is_normalized", testTaCZPackGunType},
        {"sgpk_zyx_non_cubic_and_macro_tile_plan", testSgpkZyxNonCubicAndMacroTilePlan},
        {"sgpk_rejects_corruption_and_multiple_structures", testSgpkCorruptionAndMultipleStructuresRejected},
        {"sgpk14_structured_items_and_optional_sections", testSgpkStructuredItemsAndOptionalSections},
        {"sgpk14_item_policy_and_unmarked_legacy", testSgpkItemPolicyAndUnmarkedLegacy},
        {"sgpk14_edition_provenance_and_structured_validation", testSgpkEditionProvenanceAndStructuredValidation},
        {"template_container_save_preference_metadata", testTemplateContainerSavePreferenceMetadata},
        {"legacy_template_spawn_pitch_normalization", testLegacyTemplateSpawnPitchNormalization},
        {"template_embedded_container_items_restore_policy", testEmbeddedContainerItemsRestorePolicy},
        {"template_room_rules_validation_and_parity", testTemplateRoomRulesValidationAndModeParity},
        {"template_room_rules_inheritance_and_snapshot", testTemplateRoomRulesInheritanceAndResolvedSnapshot},
        {"template_room_rules_metadata_json_roundtrip", testTemplateRoomRulesMetadataValidationAndJsonRoundtrip},
        {"template_room_rules_required_humans_bots", testTemplateRoomRulesRequiredHumansWithBots},
        {"sgpk_plan_cache_eviction_and_invalidation", testSgpkPlanCacheEvictionAndInvalidation},
        {"slot_pool_clearance_lobby_exclusion_ttl_and_ledger", testSlotPoolClearanceLobbyExclusionTtlAndLedger},
        {"slot_pool_retires_only_matching_idle_caches", testSlotPoolRetiresOnlyMatchingIdleCaches},
        {"slot_ledger_restart_locks_all_recovery_slots", testSlotLedgerRestartLocksAllRecoverySlots},
        {"dirty_block_tracker_dedup_restore_and_threshold", testDirtyBlockTrackerDedupRestoreAndThreshold},
        {"i18n_bilingual_load_format_and_fallback", testI18nBilingualLoadFormatAndFallback},
        {"i18n_missing_translation_falls_back_to_default_catalog", testI18nMissingTranslationFallsBackToDefaultCatalog},
        {"functional_items_metadata_and_leave_confirm", testFunctionalItemsMetadataAndLeaveConfirm},
        {"respawn_waiting_hotbar_layout", testRespawnWaitingHotbarLayout},
        {"leave_confirm_client_response_and_timeout", testLeaveConfirmClientResponseAndTimeout},
        {"leave_confirm_room_phase_and_session_transitions", testLeaveConfirmRoomPhaseAndSessionTransitions},
        {"economy_shop_catalog_and_atomic_tx", testEconomyShopCatalogAndAtomicTx},
        {"economy_catalog_hash_reload_rejects_stale_quotes", testEconomyCatalogHashReloadIsStableAndRejectsStaleQuotes},
        {"economy_dual_currency_grants_are_idempotent", testEconomyDualCurrencyGrantsAreIdempotent},
        {"economy_purchase_rolls_back_if_ledger_write_fails", testEconomyPurchaseRollsBackIfLedgerWriteFails},
        {"economy_private_and_single_player_ai_matches_do_not_write_rewards", testEconomyPrivateAndSinglePlayerAiMatchesDoNotWriteRewards},
        {"economy_supply_purchase_activation_and_eligible_start", testEconomySupplyPurchaseActivationAndEligibleStart},
        {"r8_product_purchase_policy_and_aliases", testProductPurchasePolicyDoesNotDoubleChargeAliases},
        {"r8_grouped_product_archive_requires_all_off_shelf", testGroupedProductArchiveRequiresEveryOfferOffShelf},
        {"r13_new_commerce_category_mapping_and_gates", testR13NewCommerceCategoryMappingAndGates},
        {"r13_heavy_throwable_catalog_pricing_reload_archive", testR13HeavyThrowableCatalogPricingReloadAndArchive},
        {"r8_player_center_atomic_report_and_ledger", testPlayerCenterAtomicReportAndLedger},
        {"r8_player_center_rankings_and_ineligible_history", testPlayerCenterRankingsAndIneligibleHistory},
        {"r10_shop_factory_first_install_only", testR10ShopFactoryOnlyOnFirstInstall},
        {"r10_shop_preserves_custom_and_empty_catalogs", testR10ShopPreservesCompleteCustomAndEmptyCatalogs},
        {"r10_shop_incremental_upgrade_backup_and_extensions", testR10ShopIncrementalUpgradeBackupAndExtensions},
        {"r10_shop_rejects_missing_or_invalid_old_catalog", testR10ShopRejectsMissingOrInvalidOldCatalog},
        {"r10_shop_rejects_rebinding_and_atomic_write_failure", testR10ShopRejectsRebindingAndAtomicWriteFailure},
        {"r10_purchase_snapshots_are_immutable", testR10PurchaseSnapshotsRemainImmutable},
        {"r10_purchase_snapshot_failure_rolls_back_entire_sale", testR10PurchaseSnapshotFailureRollsBackEntireSale},
        {"r10_legacy_ledger_does_not_invent_purchase_snapshot", testR10LegacyLedgerDoesNotInventPurchaseSnapshot},
        {"r10_zero_price_visible_only_in_all_directions", testR10ZeroPriceVisibleOnlyInAllDirections},
        {"r10_template_presentation_leaves_sgpk_and_gameplay_metadata_unchanged", testR10TemplatePresentationLeavesSgpkAndGameplayMetadataUnchanged},
        {"r10_map_description_revision_and_http_config_limits", testR10MapDescriptionRevisionAndHttpConfigLimits},
        {"r10_match_presentation_pins_digest_and_redacts_urls", testR10MatchPresentationPinsDigestAndRedactsUrls},
        {"r10_remote_cover_url_policy_offline", testR10RemoteCoverUrlPolicyIsOffline},
        {"r10_cover_image_complete_decode_and_bounds", testR10CoverImageCompleteDecodeAndBounds},
        {"r10_local_cover_import_exact_content_addressed_path", testR10LocalCoverImportExactContentAddressedPath},
        {"r10_map_protocol_bounded_projection_authorizes_only_local", testR10MapProtocolBoundedProjectionAuthorizesOnlyLocal},
        {"r10_local_cover_chunk_session_ordering_and_bounds", testR10LocalCoverChunkSessionOrderingAndBounds},
    };

    std::vector<std::string> prefixes;
    for (int i = 3; i < argc; ++i) {
        auto const prefix = JsonStorage::pathToUtf8(argv[i]);
        if (prefix.empty() || std::ranges::none_of(tests, [&](auto const& tc) {
                return std::string_view(tc.name).starts_with(prefix);
            })) {
            std::cerr << "No L0 tests match prefix: " << prefix << '\n';
            return 2;
        }
        prefixes.push_back(prefix);
    }
    int passed = 0;
    int failed = 0;

    for (auto const& tc : tests) {
        if (!prefixes.empty() && std::ranges::none_of(prefixes, [&](auto const& prefix) {
                return std::string_view(tc.name).starts_with(prefix);
            })) continue;
        try {
            tc.fn();
            std::cout << "[PASS] " << tc.name << '\n';
            ++passed;
        } catch (TestFailure const& ex) {
            std::cout << "[FAIL] " << tc.name << ": " << ex.what() << '\n';
            ++failed;
        } catch (std::exception const& ex) {
            std::cout << "[FAIL] " << tc.name << ": unexpected std::exception: " << ex.what() << '\n';
            ++failed;
        } catch (...) {
            std::cout << "[FAIL] " << tc.name << ": unexpected unknown exception\n";
            ++failed;
        }
    }

    if (!prefixes.empty()) std::cout << "[L0] Filtered: " << passed + failed << " of " << tests.size() << '\n';
    std::cout << "=== L0 Unit Tests: " << passed << " passed, " << failed << " failed (" << passed + failed
              << " total) ===\n";
    return failed == 0 ? 0 : 1;
}
