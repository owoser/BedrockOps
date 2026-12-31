#include "economy/EconomyStore.h"
#include "economy/MatchRewards.h"

#include <chrono>
#include <limits>
#include <stdexcept>
#include <sqlite3.h>
#include <utility>

namespace gamemod_tacz::economy {
namespace {

using Amount = std::int64_t;
constexpr Amount kMaxAmount = std::numeric_limits<Amount>::max();
constexpr std::string_view kKillPoints = toString(CurrencyType::KillPoints);
constexpr std::string_view kArenaCoins = toString(CurrencyType::ArenaCoins);

constexpr char kSchema[] = R"sql(
CREATE TABLE IF NOT EXISTS player_wallets (
    uuid TEXT NOT NULL,
    currency TEXT NOT NULL CHECK(currency IN ('kill_points', 'arena_coins')),
    balance INTEGER NOT NULL CHECK(typeof(balance) = 'integer' AND balance >= 0),
    updated_at INTEGER NOT NULL,
    PRIMARY KEY (uuid, currency)
);
CREATE TABLE IF NOT EXISTS player_ownerships (
    uuid TEXT NOT NULL,
    item_id TEXT NOT NULL,
    source TEXT NOT NULL,
    acquired_at INTEGER NOT NULL,
    PRIMARY KEY (uuid, item_id)
);
CREATE TABLE IF NOT EXISTS player_supplies (
    uuid TEXT NOT NULL,
    sku_id TEXT NOT NULL,
    item_id TEXT NOT NULL,
    consumable_kind TEXT NOT NULL,
    quantity INTEGER NOT NULL CHECK(typeof(quantity) = 'integer' AND quantity >= 0),
    duration_matches INTEGER NOT NULL CHECK(duration_matches > 0),
    active_matches_remaining INTEGER NOT NULL CHECK(active_matches_remaining BETWEEN 0 AND duration_matches),
    updated_at INTEGER NOT NULL,
    PRIMARY KEY (uuid, sku_id)
);
CREATE TABLE IF NOT EXISTS player_economy_ledger (
    ledger_id INTEGER PRIMARY KEY,
    uuid TEXT NOT NULL,
    tx_nonce TEXT NOT NULL,
    nonce_scope TEXT NOT NULL,
    tx_type TEXT NOT NULL,
    currency TEXT NOT NULL CHECK(currency IN ('', 'kill_points', 'arena_coins')),
    delta_amount INTEGER NOT NULL,
    balance_after INTEGER NOT NULL CHECK(balance_after >= 0),
    ref_id TEXT NOT NULL,
    reason TEXT NOT NULL,
    quantity INTEGER NOT NULL CHECK(quantity >= 0),
    created_at INTEGER NOT NULL,
    UNIQUE(uuid, nonce_scope, tx_nonce)
);
CREATE INDEX IF NOT EXISTS idx_economy_ledger_recent ON player_economy_ledger(uuid, ledger_id);
CREATE INDEX IF NOT EXISTS idx_economy_ledger_purchase_limits
    ON player_economy_ledger(uuid, ref_id) WHERE tx_type = 'shop_buy';
CREATE INDEX IF NOT EXISTS idx_economy_ledger_daily_coins
    ON player_economy_ledger(uuid, created_at) WHERE tx_type = 'match_reward' AND currency = 'arena_coins';
CREATE INDEX IF NOT EXISTS idx_economy_ledger_activation
    ON player_economy_ledger(uuid,ref_id,ledger_id) WHERE tx_type = 'supply_activate';
-- Additive migration: legacy ledger rows stay intact and have no purchase snapshot.
CREATE UNIQUE INDEX IF NOT EXISTS idx_economy_ledger_snapshot_owner ON player_economy_ledger(ledger_id,uuid);
CREATE TABLE IF NOT EXISTS player_purchase_snapshots (
    ledger_id INTEGER PRIMARY KEY,
    uuid TEXT NOT NULL,
    display_name TEXT NOT NULL,
    category TEXT NOT NULL,
    tacz_entity_id TEXT NOT NULL,
    icon_item_id TEXT NOT NULL,
    unit_price INTEGER NOT NULL CHECK(unit_price >= 0),
    purchase_quantity INTEGER NOT NULL CHECK(purchase_quantity > 0),
    granted_quantity INTEGER NOT NULL CHECK(granted_quantity > 0),
    permanent INTEGER NOT NULL CHECK(permanent IN (0,1)),
    consumable_kind TEXT NOT NULL,
    duration_matches INTEGER NOT NULL CHECK(duration_matches >= 0),
    FOREIGN KEY(ledger_id,uuid) REFERENCES player_economy_ledger(ledger_id,uuid)
);
)sql";

[[noreturn]] void fail(std::string_view message) { throw std::runtime_error(std::string(message)); }

void check(sqlite3* db, int rc) {
    if (rc != SQLITE_OK) fail(db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
}

void requireOpen(sqlite3* db) {
    if (!db) fail("Economy database is not open");
}

void execute(sqlite3* db, char const* sql) { check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr)); }

class Statement {
public:
    Statement(sqlite3* db, char const* sql) : mDb(db) {
        requireOpen(db);
        check(db, sqlite3_prepare_v2(db, sql, -1, &mStmt, nullptr));
    }
    ~Statement() { sqlite3_finalize(mStmt); }
    Statement(Statement const&) = delete;
    Statement& operator=(Statement const&) = delete;

    void bind(int pos, std::string_view value) {
        check(mDb, sqlite3_bind_text64(mStmt, pos, value.empty() ? "" : value.data(), value.size(), SQLITE_TRANSIENT,
                                      SQLITE_UTF8));
    }
    void bind(int pos, Amount value) { check(mDb, sqlite3_bind_int64(mStmt, pos, value)); }
    bool next() {
        int const rc = sqlite3_step(mStmt);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        check(mDb, rc);
        return false;
    }
    void write() {
        if (next()) fail("Unexpected row from economy write");
    }
    std::string text(int col) const {
        auto const* bytes = reinterpret_cast<char const*>(sqlite3_column_text(mStmt, col));
        if (!bytes) fail("Missing text in economy row");
        return std::string(bytes, static_cast<std::size_t>(sqlite3_column_bytes(mStmt, col)));
    }
    Amount number(int col) const {
        if (sqlite3_column_type(mStmt, col) != SQLITE_INTEGER) fail("Expected integer in economy row");
        return sqlite3_column_int64(mStmt, col);
    }
    int count(int col) const {
        auto const value = number(col);
        if (!std::in_range<int>(value)) fail("Economy count out of range");
        return static_cast<int>(value);
    }

private:
    sqlite3* mDb;
    sqlite3_stmt* mStmt = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* db, bool write = true) : mDb(db) {
        requireOpen(db);
        execute(db, write ? "BEGIN IMMEDIATE;" : "BEGIN;");
    }
    ~Transaction() {
        if (!mCommitted) (void)sqlite3_exec(mDb, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
    Transaction(Transaction const&) = delete;
    Transaction& operator=(Transaction const&) = delete;

    void commit() {
        execute(mDb, "COMMIT;");
        mCommitted = true;
    }

private:
    sqlite3* mDb;
    bool mCommitted = false;
};

Amount timestamp() {
    return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()).time_since_epoch().count();
}

void validateKey(std::string_view key) {
    if (!detail::validKey(key)) fail("Invalid economy identifier");
}

// Nonces are unique per player and operation scope. A client purchase must
// never be able to reserve the nonce of a server-generated settlement or grant.
bool hasNonce(sqlite3* db, std::string_view uuid, std::string_view scope, std::string_view nonce) {
    Statement stmt(db, "SELECT 1 FROM player_economy_ledger WHERE uuid=?1 AND nonce_scope=?2 AND tx_nonce=?3;");
    stmt.bind(1, uuid);
    stmt.bind(2, scope);
    stmt.bind(3, nonce);
    return stmt.next();
}

Amount appendLedger(sqlite3* db, std::string_view scope, EconomyLedgerEntry const& row) {
    Statement stmt(db, R"sql(
        INSERT INTO player_economy_ledger
            (uuid,nonce_scope,tx_nonce,tx_type,currency,delta_amount,balance_after,ref_id,reason,quantity,created_at)
        VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11) RETURNING ledger_id;
    )sql");
    stmt.bind(1, row.uuid);
    stmt.bind(2, scope);
    stmt.bind(3, row.txNonce);
    stmt.bind(4, row.txType);
    stmt.bind(5, row.currency);
    stmt.bind(6, row.deltaAmount);
    stmt.bind(7, row.balanceAfter);
    stmt.bind(8, row.refId);
    stmt.bind(9, row.reason);
    stmt.bind(10, row.quantity);
    stmt.bind(11, row.createdAt);
    if (!stmt.next()) fail("Economy ledger insert did not write a row");
    auto const id = stmt.number(0);
    if (stmt.next()) fail("Economy ledger insert wrote more than one row");
    return id;
}

void appendPurchaseSnapshot(sqlite3* db, Amount ledgerId, std::string_view uuid, ShopItem const& item,
                            PurchasePolicy const& policy, Amount purchaseQuantity, Amount grantedQuantity) {
    Statement stmt(db, R"sql(
        INSERT INTO player_purchase_snapshots
            (ledger_id,uuid,display_name,category,tacz_entity_id,icon_item_id,unit_price,
             purchase_quantity,granted_quantity,permanent,consumable_kind,duration_matches)
        VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12);
    )sql");
    stmt.bind(1, ledgerId);
    stmt.bind(2, uuid);
    stmt.bind(3, item.displayName);
    stmt.bind(4, toString(item.category));
    stmt.bind(5, policy.taczEntityId);
    stmt.bind(6, policy.iconItemId);
    stmt.bind(7, item.price);
    stmt.bind(8, purchaseQuantity);
    stmt.bind(9, grantedQuantity);
    stmt.bind(10, item.permanent ? 1 : 0);
    stmt.bind(11, item.consumableKind);
    stmt.bind(12, item.durationMatches);
    stmt.write();
    // This also rejects a silent RAISE(IGNORE); a successful sale must have a receipt.
    if (sqlite3_changes(db) != 1) fail("Purchase snapshot insert did not write a row");
}

Amount balance(sqlite3* db, std::string_view uuid, std::string_view currency) {
    Statement stmt(db, "SELECT balance FROM player_wallets WHERE uuid=?1 AND currency=?2;");
    stmt.bind(1, uuid);
    stmt.bind(2, currency);
    return stmt.next() ? stmt.number(0) : 0;
}

void setBalance(sqlite3* db, std::string_view uuid, std::string_view currency, Amount value, Amount now) {
    Statement stmt(db, R"sql(
        INSERT INTO player_wallets (uuid,currency,balance,updated_at) VALUES (?1,?2,?3,?4)
        ON CONFLICT(uuid,currency) DO UPDATE SET balance=excluded.balance, updated_at=excluded.updated_at;
    )sql");
    stmt.bind(1, uuid);
    stmt.bind(2, currency);
    stmt.bind(3, value);
    stmt.bind(4, now);
    stmt.write();
}

Amount credit(sqlite3* db, std::string_view uuid, std::string_view currency, Amount value, Amount now) {
    auto const old = balance(db, uuid, currency);
    if (value < 0 || value > kMaxAmount - old) fail("Economy wallet credit out of range");
    if (value > 0) setBalance(db, uuid, currency, old + value, now);
    return old + value;
}

bool hasLegacyOwnershipTable(sqlite3* db) {
    Statement stmt(db, "SELECT 1 FROM main.sqlite_master WHERE type='table' AND name='player_weapon_unlocks';");
    return stmt.next();
}

bool owns(sqlite3* db, std::string_view uuid, std::string_view itemId) {
    {
        Statement stmt(db, "SELECT 1 FROM player_ownerships WHERE uuid=?1 AND item_id=?2;");
        stmt.bind(1, uuid);
        stmt.bind(2, itemId);
        if (stmt.next()) return true;
    }
    // Existing permanent unlocks remain visible, without altering legacy tables
    // or importing a second spendable copy of the old kill-based balance.
    if (!hasLegacyOwnershipTable(db)) return false;
    Statement legacy(db, "SELECT 1 FROM main.player_weapon_unlocks WHERE uuid=?1 AND item_id=?2;");
    legacy.bind(1, uuid);
    legacy.bind(2, itemId);
    return legacy.next();
}

void insertOwnership(sqlite3* db, std::string_view uuid, std::string_view itemId, std::string_view source, Amount now) {
    Statement stmt(db, "INSERT INTO player_ownerships (uuid,item_id,source,acquired_at) VALUES (?1,?2,?3,?4);");
    stmt.bind(1, uuid);
    stmt.bind(2, itemId);
    stmt.bind(3, source);
    stmt.bind(4, now);
    stmt.write();
}

PlayerWallet readWallet(sqlite3* db, std::string_view uuid) {
    PlayerWallet wallet{std::string(uuid)};
    Statement stmt(db, "SELECT currency,balance FROM player_wallets WHERE uuid=?1;");
    stmt.bind(1, uuid);
    while (stmt.next()) {
        auto const currency = stmt.text(0);
        if (currency == kKillPoints) wallet.killPoints = stmt.number(1);
        if (currency == kArenaCoins) wallet.arenaCoins = stmt.number(1);
    }
    return wallet;
}

std::vector<PlayerOwnershipEntry> readOwnerships(sqlite3* db, std::string_view uuid) {
    Statement stmt(db, "SELECT uuid,item_id,source,acquired_at FROM player_ownerships WHERE uuid=?1 ORDER BY item_id;");
    stmt.bind(1, uuid);
    std::vector<PlayerOwnershipEntry> rows;
    while (stmt.next()) rows.push_back({stmt.text(0), stmt.text(1), stmt.text(2), stmt.number(3)});
    if (hasLegacyOwnershipTable(db)) {
        Statement legacy(db, R"sql(
            SELECT uuid,item_id,unlocked_at FROM main.player_weapon_unlocks AS legacy WHERE uuid=?1
                AND NOT EXISTS (SELECT 1 FROM player_ownerships AS owned
                    WHERE owned.uuid=legacy.uuid AND owned.item_id=legacy.item_id);
        )sql");
        legacy.bind(1, uuid);
        while (legacy.next()) rows.push_back({legacy.text(0), legacy.text(1), "kill_points", legacy.number(2)});
        std::ranges::sort(rows, {}, &PlayerOwnershipEntry::itemId);
    }
    return rows;
}

PlayerSupplyEntry supplyRow(Statement const& stmt) {
    return {stmt.text(0), stmt.text(1), stmt.text(2), stmt.text(3), stmt.number(4), stmt.count(5), stmt.count(6),
            stmt.number(7)};
}

std::vector<PlayerSupplyEntry> readSupplies(sqlite3* db, std::string_view uuid, bool activeOnly = false) {
    Statement stmt(db, R"sql(
        SELECT uuid,sku_id,item_id,consumable_kind,quantity,duration_matches,active_matches_remaining,updated_at
        FROM player_supplies WHERE uuid=?1 AND
            (active_matches_remaining > 0 OR (?2 = 0 AND quantity > 0)) ORDER BY sku_id;
    )sql");
    stmt.bind(1, uuid);
    stmt.bind(2, activeOnly ? 1 : 0);
    std::vector<PlayerSupplyEntry> rows;
    while (stmt.next()) rows.push_back(supplyRow(stmt));
    return rows;
}

// Never overwrite the identity of an already-paid supply lot when reloading a SKU.
// Use a new SKU when changing the granted item, effect, or duration.
bool addSupply(sqlite3* db, std::string_view uuid, ShopItem const& item, Amount quantity, Amount now) {
    Statement stmt(db, R"sql(
        INSERT INTO player_supplies
            (uuid,sku_id,item_id,consumable_kind,quantity,duration_matches,active_matches_remaining,updated_at)
        VALUES (?1,?2,?3,?4,?5,?6,0,?7)
        ON CONFLICT(uuid,sku_id) DO UPDATE SET quantity=quantity+excluded.quantity,updated_at=excluded.updated_at
        WHERE item_id=excluded.item_id AND consumable_kind=excluded.consumable_kind
            AND duration_matches=excluded.duration_matches AND quantity <= ?8;
    )sql");
    stmt.bind(1, uuid);
    stmt.bind(2, item.skuId);
    stmt.bind(3, item.itemId);
    stmt.bind(4, item.consumableKind);
    stmt.bind(5, quantity);
    stmt.bind(6, item.durationMatches);
    stmt.bind(7, now);
    stmt.bind(8, kMaxAmount - quantity);
    stmt.write();
    return sqlite3_changes(db) == 1;
}

bool withinLimit(sqlite3* db, std::string_view uuid, ShopItem const& item, Amount quantity) {
    if (item.limitPerPlayer == 0) return true;
    if (quantity > item.limitPerPlayer) return false;
    auto remaining = item.limitPerPlayer - quantity;
    Statement stmt(db, R"sql(
        SELECT quantity FROM player_economy_ledger WHERE uuid=?1 AND ref_id=?2 AND tx_type='shop_buy';
    )sql");
    stmt.bind(1, uuid);
    stmt.bind(2, item.skuId);
    while (stmt.next()) {
        auto const previous = stmt.number(0);
        if (previous > remaining) return false;
        remaining -= previous;
    }
    return true;
}

std::map<std::string, Amount> readPurchasedUnits(sqlite3* db, std::string_view uuid) {
    Statement stmt(db, "SELECT ref_id,quantity FROM player_economy_ledger WHERE uuid=?1 AND tx_type='shop_buy';");
    stmt.bind(1, uuid);
    std::map<std::string, Amount> counts;
    while (stmt.next()) {
        auto& total = counts[stmt.text(0)];
        total += std::min(kMaxAmount - total, stmt.number(1));
    }
    return counts;
}

std::string makeNonce(sqlite3* db) {
    Statement stmt(db, "SELECT lower(hex(randomblob(16)));");
    if (!stmt.next()) fail("Unable to generate economy audit nonce");
    return stmt.text(0);
}

Amount remainingDailyCoins(sqlite3* db, std::string_view uuid, Amount now, Amount cap) {
    auto const utcDay = std::chrono::floor<std::chrono::days>(std::chrono::sys_seconds{std::chrono::seconds{now}});
    auto const start = std::chrono::duration_cast<std::chrono::seconds>(utcDay.time_since_epoch()).count();
    Statement stmt(db, R"sql(
        SELECT delta_amount FROM player_economy_ledger WHERE uuid=?1 AND created_at>=?2 AND created_at<?3
            AND tx_type='match_reward' AND currency='arena_coins';
    )sql");
    stmt.bind(1, uuid);
    stmt.bind(2, start);
    stmt.bind(3, start + 86'400);
    while (cap > 0 && stmt.next()) {
        auto const awarded = stmt.number(0);
        if (awarded < 0) fail("Unexpected negative match reward in economy ledger");
        cap -= std::min(cap, awarded);
    }
    return cap;
}

void appendMatchRewards(sqlite3* db, std::string const& uuid, std::string const& matchId,
                        Amount kills, Amount coins, Amount killAfter, Amount coinAfter, Amount now) {
    appendLedger(db, "match_reward_kill", {0, uuid, matchId, "match_reward", std::string(kKillPoints),
        kills, killAfter, matchId, "match_settlement", 0, now});
    appendLedger(db, "match_reward_coin", {0, uuid, matchId, "match_reward", std::string(kArenaCoins),
        coins, coinAfter, matchId, "match_settlement", 0, now});
}

} // namespace

void detail::ensureEconomySchema(sqlite3* db) { execute(db, kSchema); }

std::optional<std::int64_t> detail::captureKillPointsBoost(sqlite3* db, std::string_view uuid) {
    validateKey(uuid);
    // The activation ledger ID identifies the exact card cycle, even if it
    // expires and another card of the same SKU is subsequently activated.
    Statement stmt(db, R"sql(
        SELECT l.ledger_id FROM player_supplies AS s JOIN player_economy_ledger AS l
            ON l.uuid=s.uuid AND l.ref_id=s.sku_id AND l.tx_type='supply_activate'
        WHERE s.uuid=?1 AND s.consumable_kind='double_kill_points' AND s.active_matches_remaining>0
        ORDER BY l.ledger_id DESC LIMIT 1;
    )sql");
    stmt.bind(1, uuid);
    if (!stmt.next()) return std::nullopt;
    return stmt.number(0);
}

std::int64_t detail::requestedMatchCoins(MatchRewardRequest const& request, MatchRewardPolicy const& policy) {
    if (request.kills < 0 || request.headshots < 0 || request.headshots > request.kills || policy.dailyCoinCap < 0) {
        fail("Invalid match reward inputs");
    }
    Amount total = 0;
    auto add = [&](Amount rate, Amount count) {
        if (rate < 0 || (count > 0 && rate > (kMaxAmount - total) / count)) {
            fail("Invalid match reward inputs or amount overflow");
        }
        total += rate * count;
    };
    add(policy.matchFinishRewardCoin, 1);
    add(policy.matchWinBonusCoin, request.won ? 1 : 0);
    add(policy.killRewardCoin, request.kills);
    add(policy.headshotBonusCoin, request.headshots);
    return total;
}

nlohmann::json detail::applyPlayerCenterReward(
    sqlite3* db, MatchRewardRequest const& request, MatchRewardPolicy const& policy,
    std::optional<std::int64_t> boostActivationId, std::string_view ineligibleReason, std::int64_t now
) {
    using Json = nlohmann::json;
    auto lines = Json::array();
    if (!request.isEligibleForRewards) {
        return {{"status", "ineligible"}, {"reason", ineligibleReason}, {"eligible", false}, {"killPoints", 0},
                {"arenaCoins", 0}, {"balancesBefore", nullptr}, {"balancesAfter", nullptr},
                {"dailyCoinCapReached", false}, {"doubleKillPoints", false}, {"lines", std::move(lines)}};
    }
    validateKey(request.uuid);
    validateKey(request.matchId);
    // If this is ever hit, don't publish a second receipt or career increment.
    if (hasNonce(db, request.uuid, "match_reward_kill", request.matchId)) fail("Match reward already exists");
    auto const requestedCoins = requestedMatchCoins(request, policy);
    bool boost = false;
    if (boostActivationId && captureKillPointsBoost(db, request.uuid) == boostActivationId) {
        Statement spend(db, R"sql(
            UPDATE player_supplies SET active_matches_remaining=active_matches_remaining-1, updated_at=?3
            WHERE uuid=?1 AND sku_id=(SELECT ref_id FROM player_economy_ledger WHERE ledger_id=?2)
                AND consumable_kind='double_kill_points' AND active_matches_remaining>0
            RETURNING sku_id;
        )sql");
        spend.bind(1, request.uuid);
        spend.bind(2, *boostActivationId);
        spend.bind(3, now);
        if (!spend.next()) fail("Active kill point card changed during settlement");
        auto const sku = spend.text(0);
        if (spend.next()) fail("Expected one kill point card to be consumed");
        appendLedger(db, "kill_points_boost", {0, request.uuid, request.matchId, "supply_effect", {}, 0, 0,
            sku, "double_kill_points", 1, now});
        boost = true;
    }
    auto const kills = static_cast<Amount>(request.kills);
    auto const killPoints = kills * (boost ? 2 : 1);
    auto const awardedCoins = std::min(requestedCoins, remainingDailyCoins(db, request.uuid, now, policy.dailyCoinCap));
    auto const killAfter = credit(db, request.uuid, kKillPoints, killPoints, now);
    auto const coinAfter = credit(db, request.uuid, kArenaCoins, awardedCoins, now);
    appendMatchRewards(db, request.uuid, request.matchId, killPoints, awardedCoins, killAfter, coinAfter, now);
    auto line = [&](std::string_view currency, std::string_view kind, Amount count, Amount rate) {
        if (count != 0 && rate != 0) lines.push_back({{"currency", currency}, {"kind", kind},
            {"amount", count * rate}, {"count", count}, {"rate", rate}});
    };
    line(kKillPoints, "kills", kills, 1);
    if (boost) line(kKillPoints, "double_kill_points", kills, 1);
    line(kArenaCoins, "finish", 1, policy.matchFinishRewardCoin);
    if (request.won) line(kArenaCoins, "win", 1, policy.matchWinBonusCoin);
    line(kArenaCoins, "kills", kills, policy.killRewardCoin);
    line(kArenaCoins, "headshots", request.headshots, policy.headshotBonusCoin);
    line(kArenaCoins, "daily_cap", 1, awardedCoins - requestedCoins);
    return {{"status", "credited"}, {"reason", nullptr}, {"eligible", true}, {"killPoints", killPoints},
            {"arenaCoins", awardedCoins},
            {"balancesBefore", {{"kill_points", killAfter - killPoints}, {"arena_coins", coinAfter - awardedCoins}}},
            {"balancesAfter", {{"kill_points", killAfter}, {"arena_coins", coinAfter}}},
            {"dailyCoinCapReached", awardedCoins < requestedCoins}, {"doubleKillPoints", boost}, {"lines", std::move(lines)}};
}

EconomyStore::~EconomyStore() {
    if (mDb) sqlite3_close_v2(mDb);
}

bool EconomyStore::open(std::filesystem::path const& dbPath, std::string* outError) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    if (outError) outError->clear();
    if (mDb) {
        sqlite3_close_v2(mDb);
        mDb = nullptr;
    }
    try {
        auto const utf8 = dbPath.u8string();
        std::string const path(utf8.begin(), utf8.end());
        if (path.empty() || path.find('\0') != std::string::npos) fail("Invalid economy database path");
        if (path != ":memory:" && !dbPath.parent_path().empty()) {
            std::filesystem::create_directories(dbPath.parent_path());
        }
        auto const rc = sqlite3_open_v2(path.c_str(), &mDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        check(mDb, rc);
        execute(mDb, "PRAGMA busy_timeout=5000;");
        {
            Statement journal(mDb, "PRAGMA journal_mode=WAL;");
            if (!journal.next() || journal.text(0) != (path == ":memory:" ? "memory" : "wal")) {
                fail("Unable to enable WAL on the economy database");
            }
        }
        execute(mDb, "PRAGMA synchronous=FULL;");
        execute(mDb, "PRAGMA foreign_keys=ON;");
        Transaction tx(mDb);
        detail::ensureEconomySchema(mDb);
        tx.commit();
        return true;
    } catch (std::exception const& e) {
        if (mDb) sqlite3_close_v2(mDb);
        mDb = nullptr;
        mLastError = e.what();
        if (outError) *outError = mLastError;
        return false;
    }
}

void EconomyStore::close() {
    std::lock_guard lock(mMutex);
    if (mDb) sqlite3_close_v2(mDb);
    mDb = nullptr;
    mLastError.clear();
}

bool EconomyStore::isOpen() const {
    std::lock_guard lock(mMutex);
    return mDb != nullptr;
}

std::string EconomyStore::lastError() const {
    std::lock_guard lock(mMutex);
    return mLastError;
}

bool EconomyStore::checkpointWal() {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        requireOpen(mDb);
        check(mDb, sqlite3_wal_checkpoint_v2(mDb, "main", SQLITE_CHECKPOINT_FULL, nullptr, nullptr));
        return true;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return false;
    }
}

PlayerWallet EconomyStore::getWallet(std::string_view uuid) const {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        return readWallet(mDb, uuid);
    } catch (std::exception const& e) {
        mLastError = e.what();
        return {std::string(uuid)};
    }
}

bool EconomyStore::grantCurrency(
    std::string_view uuid, CurrencyType currency, Amount amount, std::string_view txNonce, std::string_view reason
) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        validateKey(txNonce);
        auto const key = toString(currency);
        if (key.empty() || amount <= 0) fail("Invalid economy currency grant");
        Transaction tx(mDb);
        if (hasNonce(mDb, uuid, "currency_grant", txNonce)) return true; // Successful replay, no mutation.
        auto const now = timestamp();
        auto const after = credit(mDb, uuid, key, amount, now);
        appendLedger(mDb, "currency_grant", {0, std::string(uuid), std::string(txNonce), "currency_grant", std::string(key),
            amount, after, {}, std::string(reason), 0, now});
        tx.commit();
        return true;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return false;
    }
}

std::vector<PlayerOwnershipEntry> EconomyStore::getOwnerships(std::string_view uuid) const {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        return readOwnerships(mDb, uuid);
    } catch (std::exception const& e) {
        mLastError = e.what();
        return {};
    }
}

bool EconomyStore::hasOwnership(std::string_view uuid, std::string_view itemId) const {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        validateKey(itemId);
        return owns(mDb, uuid, itemId);
    } catch (std::exception const& e) {
        mLastError = e.what();
        return false;
    }
}

bool EconomyStore::grantOwnership(std::string_view uuid, std::string_view itemId, std::string_view source) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        validateKey(itemId);
        validateKey(source);
        Transaction tx(mDb);
        if (owns(mDb, uuid, itemId)) return true;
        auto const now = timestamp();
        insertOwnership(mDb, uuid, itemId, source, now);
        appendLedger(mDb, "ownership", {0, std::string(uuid), std::string(itemId), "unlock", {}, 0, 0,
            std::string(itemId), std::string(source), 1, now});
        tx.commit();
        return true;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return false;
    }
}

std::vector<PlayerSupplyEntry> EconomyStore::getSupplies(std::string_view uuid) const {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        return readSupplies(mDb, uuid);
    } catch (std::exception const& e) {
        mLastError = e.what();
        return {};
    }
}

bool EconomyStore::activateSupplyForNextMatch(std::string_view uuid, std::string_view skuId) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        validateKey(skuId);
        Transaction tx(mDb);
        auto const now = timestamp();
        Statement stmt(mDb, R"sql(
            UPDATE player_supplies SET quantity=quantity-1, active_matches_remaining=duration_matches, updated_at=?3
            WHERE uuid=?1 AND sku_id=?2 AND quantity>0 AND active_matches_remaining=0
                AND NOT EXISTS (SELECT 1 FROM player_supplies AS active
                    WHERE active.uuid=?1 AND active.consumable_kind=player_supplies.consumable_kind
                        AND active.active_matches_remaining>0);
        )sql");
        stmt.bind(1, uuid);
        stmt.bind(2, skuId);
        stmt.bind(3, now);
        stmt.write();
        if (sqlite3_changes(mDb) == 0) return false;
        appendLedger(mDb, "supply_activate", {0, std::string(uuid), makeNonce(mDb), "supply_activate", {}, 0, 0,
            std::string(skuId), "next_eligible_match", 1, now});
        tx.commit();
        return true;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return false;
    }
}

std::vector<PlayerSupplyEntry> EconomyStore::consumeActiveSuppliesForMatch(std::string_view uuid, std::string_view matchId) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        if (!matchId.empty()) validateKey(matchId);
        Transaction tx(mDb);
        if (!matchId.empty() && (hasNonce(mDb, uuid, "supply_match", matchId)
            || hasNonce(mDb, uuid, "match_reward_kill", matchId))) return {};
        auto active = readSupplies(mDb, uuid, true);
        auto const now = timestamp();
        for (auto& item : active) {
            Statement stmt(mDb, R"sql(
                UPDATE player_supplies SET active_matches_remaining=active_matches_remaining-1,updated_at=?3
                WHERE uuid=?1 AND sku_id=?2 AND active_matches_remaining>0;
            )sql");
            stmt.bind(1, uuid);
            stmt.bind(2, item.skuId);
            stmt.bind(3, now);
            stmt.write();
            if (sqlite3_changes(mDb) != 1) fail("Active supply disappeared during consumption");
            --item.activeMatchesRemaining;
            item.updatedAt = now;
            appendLedger(mDb, "supply_use", {0, item.uuid, makeNonce(mDb), "supply_use", {}, 0, 0, item.skuId,
                std::string(matchId), 1, now});
            if (!matchId.empty() && item.consumableKind == "double_kill_points") {
                appendLedger(mDb, "kill_points_boost", {0, item.uuid, std::string(matchId), "supply_effect", {}, 0, 0,
                    item.skuId, item.consumableKind, 1, now});
            }
        }
        if (!matchId.empty()) {
            appendLedger(mDb, "supply_match", {0, std::string(uuid), std::string(matchId), "supply_match", {}, 0, 0,
                std::string(matchId), {}, 0, now});
        }
        tx.commit();
        return active;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return {};
    }
}

PurchaseResult EconomyStore::executePurchase(
    ShopCatalog const& catalog, PurchaseRequest const& request, PurchasePolicy const& policy
) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(request.uuid);
        validateKey(request.txNonce);
        Transaction tx(mDb);
        if (hasNonce(mDb, request.uuid, "purchase", request.txNonce)) return PurchaseResult::AlreadyProcessedIdempotent;
        auto const* item = catalog.findItem(request.skuId);
        if (!item) return PurchaseResult::ItemNotFound;
        if (!item->enabled || item->archived || !policy.canSell) return PurchaseResult::Disabled;
        if (!detail::validShopItem(*item)) fail("Invalid shop item configuration");
        if (item->price != request.expectedUnitPrice || item->currency != request.expectedCurrency
            || catalog.catalogHash != request.shopCatalogHash) return PurchaseResult::PriceMismatch;
        if (request.quantity <= 0 || (item->permanent && request.quantity != 1)) return PurchaseResult::LimitReached;
        if (!item->prerequisiteItemId.empty() && !owns(mDb, request.uuid, item->prerequisiteItemId)) {
            return PurchaseResult::PrerequisiteMissing;
        }
        if (item->permanent && (owns(mDb, request.uuid, item->itemId)
            || std::ranges::any_of(policy.entitlementAliases, [&](std::string const& alias) {
                return detail::validKey(alias) && alias != item->itemId && owns(mDb, request.uuid, alias);
            }))) return PurchaseResult::AlreadyOwned;
        if (!withinLimit(mDb, request.uuid, *item, request.quantity) || request.quantity > kMaxAmount / item->grantQuantity
            || (item->price != 0 && request.quantity > kMaxAmount / item->price)) return PurchaseResult::LimitReached;
        auto const key = toString(item->currency);
        auto const cost = item->price * request.quantity;
        auto const before = balance(mDb, request.uuid, key);
        if (before < cost) return PurchaseResult::InsufficientFunds;
        auto const now = timestamp();
        auto const after = before - cost;
        auto const grantedQuantity = item->grantQuantity * request.quantity;
        if (cost != 0) setBalance(mDb, request.uuid, key, after, now);
        if (item->permanent) {
            insertOwnership(mDb, request.uuid, item->itemId, "shop", now);
        } else if (!addSupply(mDb, request.uuid, *item, grantedQuantity, now)) {
            fail("Existing supply stock conflicts with the SKU grant or its quantity overflows");
        }
        auto const ledgerId = appendLedger(mDb, "purchase", {0, request.uuid, request.txNonce, "shop_buy", std::string(key),
            -cost, after, item->skuId, item->itemId, request.quantity, now});
        appendPurchaseSnapshot(mDb, ledgerId, request.uuid, *item, policy, request.quantity, grantedQuantity);
        tx.commit();
        return PurchaseResult::Success;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return PurchaseResult::DbError;
    }
}

std::vector<EconomyLedgerEntry> EconomyStore::getRecentLedger(std::string_view uuid, int limit) const {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    if (limit <= 0) return {};
    try {
        validateKey(uuid);
        Statement stmt(mDb, R"sql(
            SELECT ledger_id,uuid,tx_nonce,tx_type,currency,delta_amount,balance_after,ref_id,reason,quantity,created_at
            FROM player_economy_ledger WHERE uuid=?1 ORDER BY ledger_id DESC LIMIT ?2;
        )sql");
        stmt.bind(1, uuid);
        stmt.bind(2, limit);
        std::vector<EconomyLedgerEntry> rows;
        while (stmt.next()) {
            rows.push_back({stmt.number(0), stmt.text(1), stmt.text(2), stmt.text(3), stmt.text(4), stmt.number(5),
                stmt.number(6), stmt.text(7), stmt.text(8), stmt.number(9), stmt.number(10)});
        }
        return rows;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return {};
    }
}

std::optional<PlayerEconomyState> EconomyStore::getPlayerEconomyState(std::string_view uuid) const {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        Transaction tx(mDb, false);
        PlayerEconomyState state{
            readWallet(mDb, uuid), readOwnerships(mDb, uuid), readSupplies(mDb, uuid), readPurchasedUnits(mDb, uuid)
        };
        tx.commit();
        return state;
    } catch (std::exception const& e) {
        mLastError = e.what();
        return std::nullopt;
    }
}

std::optional<MatchRewardReceipt> EconomyStore::grantMatchRewards(
    std::string_view uuid, std::string_view matchId, Amount killPoints, Amount arenaCoins, Amount dailyCoinCap
) {
    std::lock_guard lock(mMutex);
    mLastError.clear();
    try {
        validateKey(uuid);
        validateKey(matchId);
        if (killPoints < 0 || arenaCoins < 0 || dailyCoinCap < 0) fail("Invalid match reward amount");
        Transaction tx(mDb);
        if (hasNonce(mDb, uuid, "match_reward_kill", matchId)) return MatchRewardReceipt{0, 0, true, false};
        if (hasNonce(mDb, uuid, "kill_points_boost", matchId)) {
            if (killPoints > kMaxAmount / 2) fail("Boosted match reward amount overflows");
            killPoints *= 2;
        }
        auto const now = timestamp();
        auto const awardedCoins = std::min(arenaCoins, remainingDailyCoins(mDb, uuid, now, dailyCoinCap));
        auto const killAfter = credit(mDb, uuid, kKillPoints, killPoints, now);
        auto const coinAfter = credit(mDb, uuid, kArenaCoins, awardedCoins, now);
        appendMatchRewards(mDb, std::string(uuid), std::string(matchId), killPoints, awardedCoins, killAfter, coinAfter, now);
        tx.commit();
        return MatchRewardReceipt{killPoints, awardedCoins, false, awardedCoins < arenaCoins};
    } catch (std::exception const& e) {
        mLastError = e.what();
        return std::nullopt;
    }
}

} // namespace gamemod_tacz::economy
