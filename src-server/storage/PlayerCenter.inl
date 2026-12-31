// Included in SqliteDb.cpp; these statements share its connection and mutex.
namespace {
using Json = nlohmann::json;
using Number = int64_t;

struct Transaction {
    sqlite3* db;
    bool committed = false;
    explicit Transaction(sqlite3* db_, bool write) : db(db_) {
        if (sqlite3_exec(db, write ? "BEGIN IMMEDIATE;" : "BEGIN;", nullptr, nullptr, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(db));
        }
    }
    ~Transaction() { if (!committed) (void)sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr); }
    void commit() {
        if (sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
        committed = true;
    }
};

class CenterStatement {
public:
    CenterStatement(sqlite3* db, char const* sql) : mDb(db) {
        std::string error;
        if (!mStmt.prepare(db, sql, error)) throw std::runtime_error(error);
    }
    CenterStatement(sqlite3* db, std::string const& sql) : CenterStatement(db, sql.c_str()) {}
    void bind(int at, std::string_view value) { check(bindText(mStmt.get(), at, value)); }
    void bind(int at, Number value) { check(sqlite3_bind_int64(mStmt.get(), at, value) == SQLITE_OK); }
    void bindNull(int at) { check(sqlite3_bind_null(mStmt.get(), at) == SQLITE_OK); }
    bool next() {
        auto const rc = sqlite3_step(mStmt.get());
        if (rc == SQLITE_ROW) return true;
        check(rc == SQLITE_DONE);
        return false;
    }
    void write() { if (next()) throw std::runtime_error("Unexpected row from player center write"); }
    bool isNull(int col) const { return sqlite3_column_type(mStmt.get(), col) == SQLITE_NULL; }
    Number number(int col) const { return sqlite3_column_int64(mStmt.get(), col); }
    std::string text(int col) const { return readText(mStmt.get(), col); }
    Json optionalNumber(int col) const { return isNull(col) ? Json(nullptr) : Json(number(col)); }
private:
    void check(bool ok) const { if (!ok) throw std::runtime_error(sqlite3_errmsg(mDb)); }
    sqlite3* mDb;
    ScopedStmt mStmt;
};

constexpr std::string_view wireMode(GameModeType mode) {
    switch (mode) {
    case GameModeType::TeamDeathmatch: return "tdm";
    case GameModeType::Domination: return "dom";
    case GameModeType::SearchAndDestroy: return "snd";
    case GameModeType::FreeForAll: return "ffa";
    }
    return {};
}

std::string_view matchResult(PlayerCenterMatchRecord const& match, PlayerCenterPlayerRecord const& player) {
    if (!match.completed) return "aborted";
    auto const& h = match.history;
    if (!h.winnerUuid.empty()) return player.uuid == h.winnerUuid ? "win" : "loss";
    if (h.winnerTeam == "red" || h.winnerTeam == "blue") return h.winnerTeam == toString(player.team) ? "win" : "loss";
    return "draw";
}

Number reserveMatch(sqlite3* db, std::string_view roomId, std::string_view mode) {
    CenterStatement stmt(db, R"sql(
        INSERT INTO match_history (room_id,mode,winner_team,red_score,blue_score,duration_sec,finished_at)
        VALUES (?1,?2,'none',0,0,0,0)
    )sql");
    stmt.bind(1, roomId);
    stmt.bind(2, mode);
    stmt.write();
    return sqlite3_last_insert_rowid(db);
}

bool validKey(std::string_view text) { return !text.empty() && text.size() <= 256 && !text.contains('\0'); }

void awardCareer(sqlite3* db, PlayerCenterPlayerRecord const& p, bool won, Number endedAt) {
    CenterStatement stmt(db, R"sql(
        INSERT INTO player_stats (uuid,last_name,matches_played,wins,kills,deaths,assists,headshots,best_streak,updated_at)
        VALUES (?1,?2,1,?3,?4,?5,?6,?7,?8,?9)
        ON CONFLICT(uuid) DO UPDATE SET last_name=excluded.last_name,matches_played=matches_played+1,
            wins=wins+excluded.wins,kills=kills+excluded.kills,deaths=deaths+excluded.deaths,
            assists=assists+excluded.assists,headshots=headshots+excluded.headshots,
            best_streak=MAX(best_streak,excluded.best_streak),updated_at=excluded.updated_at
    )sql");
    stmt.bind(1, p.uuid);
    stmt.bind(2, p.name);
    stmt.bind(3, won);
    stmt.bind(4, p.stats.kills);
    stmt.bind(5, p.stats.deaths);
    stmt.bind(6, p.stats.assists);
    stmt.bind(7, p.stats.headshots);
    stmt.bind(8, std::max(p.stats.maxStreak, p.stats.streak));
    stmt.bind(9, endedAt);
    stmt.write();
}

struct HistoricalMapPresentation {
    std::string description;
    std::string source = "none";
    std::string sha256;
};

HistoricalMapPresentation captureMapPresentation(Json const& input) {
    // Whitelist only report fields. The URL and revision do not prove the bytes
    // served by a mutable remote URL, and historical clients must not fetch it.
    HistoricalMapPresentation saved;
    if (!input.is_object()) return saved;
    if (auto const desc = input.find("description"); desc != input.end() && desc->is_string()) {
        auto const& text = desc->get_ref<std::string const&>();
        if (validMapDescription(text)) saved.description = text;
    }
    auto const cover = input.find("cover");
    if (cover == input.end() || !cover->is_object()) return saved;
    auto const source = cover->find("source");
    auto const sha = cover->find("sha256");
    if (source == cover->end() || (*source != "remote" && *source != "local")
        || sha == cover->end() || !sha->is_string()) return saved;
    auto digest = detail::toAsciiLower(sha->get_ref<std::string const&>());
    if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos) return saved;
    saved.source = source->get<std::string>();
    saved.sha256 = std::move(digest);
    return saved;
}

void appendMapPresentation(sqlite3* db, Number matchId, Json const& input) {
    auto const saved = captureMapPresentation(input);
    if (saved.description.empty() && saved.sha256.empty()) return;
    CenterStatement stmt(db, R"sql(
        INSERT INTO match_report_presentations (match_id,description,cover_source,cover_sha256) VALUES (?1,?2,?3,?4)
    )sql");
    stmt.bind(1,matchId); stmt.bind(2,saved.description); stmt.bind(3,saved.source); stmt.bind(4,saved.sha256);
    stmt.write();
    if (sqlite3_changes(db) != 1) throw std::runtime_error("Map presentation insert did not write a row");
}

constexpr char playerCenterSummarySql[] = R"sql(
    SELECT h.match_id,h.mode,r.map_id,r.map_name,h.finished_at,h.duration_sec,p.result,r.reason,r.reason_key,
           p.kills,p.deaths,p.assists,p.headshots,p.longest_streak,r.ranked,r.completed,
           h.red_score,h.blue_score,h.solo_score,h.winner_team,h.mvp_name,p.receipt,
           (SELECT w.name FROM match_report_players w WHERE w.match_id=h.match_id AND w.uuid=h.winner_uuid),
           p.place,p.score,p.team,m.description,m.cover_source,m.cover_sha256
    FROM match_report_players p JOIN match_reports r USING(match_id) JOIN match_history h USING(match_id)
    LEFT JOIN match_report_presentations m USING(match_id)
    WHERE p.uuid=?1 AND p.bot=0
)sql";

Json readSummary(CenterStatement const& row) {
    Json earnings = nullptr;
    Json rewardReason = nullptr;
    if (!row.isNull(21)) {
        auto receipt = Json::parse(row.text(21));
        earnings = {{"killPoints", receipt.at("killPoints")}, {"arenaCoins", receipt.at("arenaCoins")}};
        rewardReason = receipt.at("reason");
    }
    auto const kills = row.number(9);
    auto const deaths = row.number(10);
    return {{"matchId",row.number(0)}, {"mode",row.text(1)}, {"map",row.text(2)}, {"mapName",row.text(3)},
        {"endedAt",row.number(4)}, {"durationSeconds",row.number(5)}, {"result",row.text(6)},
        {"reason",row.text(7)}, {"reasonKey",row.text(8)}, {"kills",kills}, {"deaths",deaths},
        {"assists",row.number(11)}, {"headshots",row.number(12)}, {"longestStreak",row.number(13)},
        {"kd",static_cast<double>(kills) / std::max(Number{1},deaths)}, {"ranked",row.number(14)!=0},
        {"completed",row.number(15)!=0}, {"redScore",row.number(16)}, {"blueScore",row.number(17)},
        {"soloScore",row.number(18)}, {"winnerTeam",row.text(19)}, {"mvpName",row.text(20)},
        {"earnings",std::move(earnings)}, {"winnerName",row.text(22)}, {"place",row.optionalNumber(23)},
        {"score",row.optionalNumber(24)},{"team",row.text(25)},{"rewardReason",std::move(rewardReason)},
        {"presentation",{{"description",row.text(26)},{"revision",0},
            {"cover",{{"source",row.isNull(27) ? "none" : row.text(27)},
                {"url",""},{"revision",0},{"sha256",row.text(28)}}}}}};
}

Json readReport(sqlite3* db, std::string_view uuid, Number matchId) {
    CenterStatement header(db, std::string(playerCenterSummarySql) + " AND h.match_id=?2");
    header.bind(1, uuid);
    header.bind(2, matchId);
    if (!header.next()) return nullptr;
    auto report = readSummary(header);
    report["receipt"] = header.isNull(21) ? Json(nullptr) : Json::parse(header.text(21));
    auto players = Json::array();
    CenterStatement rows(db, R"sql(
        SELECT name,team,kills,deaths,assists,headshots,longest_streak,bot,departed,result,place,score,
               (uuid=?2) AS self,(uuid=h.mvp_uuid) AS mvp
        FROM match_report_players p JOIN match_history h USING(match_id)
        WHERE match_id=?1 ORDER BY place,team,kills DESC,assists DESC,deaths ASC,name COLLATE NOCASE,uuid
    )sql");
    rows.bind(1, matchId);
    rows.bind(2, uuid);
    while (rows.next()) {
        auto const isSelf = rows.number(12) != 0;
        Json p = {{"name",rows.text(0)},{"team",rows.text(1)},{"kills",rows.number(2)},{"deaths",rows.number(3)},
            {"assists",rows.number(4)},{"headshots",rows.number(5)},{"longestStreak",rows.number(6)},
            {"bot",rows.number(7)!=0},{"left",rows.number(8)!=0},{"result",rows.text(9)},
            {"place",rows.optionalNumber(10)},{"score",rows.optionalNumber(11)},{"self",isSelf},{"mvp",rows.number(13)!=0}};
        if (isSelf) report["self"] = p;
        players.push_back(std::move(p));
    }
    report["players"] = std::move(players);
    CenterStatement adjacent(db, R"sql(
        SELECT
          (SELECT h.match_id FROM match_report_players p JOIN match_history h USING(match_id)
           WHERE p.uuid=?1 AND p.bot=0 AND (h.finished_at,h.match_id)<(?2,?3)
           ORDER BY h.finished_at DESC,h.match_id DESC LIMIT 1),
          (SELECT h.match_id FROM match_report_players p JOIN match_history h USING(match_id)
           WHERE p.uuid=?1 AND p.bot=0 AND (h.finished_at,h.match_id)>(?2,?3)
           ORDER BY h.finished_at,h.match_id LIMIT 1)
    )sql");
    adjacent.bind(1, uuid);
    adjacent.bind(2, header.number(4));
    adjacent.bind(3, matchId);
    if (adjacent.next()) {
        report["previousMatchId"] = adjacent.optionalNumber(0);
        report["nextMatchId"] = adjacent.optionalNumber(1);
    }
    return report;
}

Json balances(sqlite3* db, std::string_view uuid) {
    CenterStatement stmt(db, "SELECT currency,balance FROM player_wallets WHERE uuid=?1;");
    stmt.bind(1, uuid);
    Json result = {{"kill_points",0},{"arena_coins",0},{"killPoints",0},{"arenaCoins",0}};
    while (stmt.next()) {
        auto const currency = stmt.text(0);
        auto const value = stmt.number(1);
        result[currency] = value;
        result[currency == "kill_points" ? "killPoints" : "arenaCoins"] = value;
    }
    return result;
}

// Parsing is type-strict and capped; all arguments are bound SQLite values.
std::string requestString(Json const& request, char const* key) {
    auto const it = request.find(key);
    if (it == request.end() || it->is_null()) return {};
    if (!it->is_string()) throw std::invalid_argument(key);
    auto const& value = it->get_ref<std::string const&>();
    if (value.size() > 256 || value.contains('\0')) throw std::invalid_argument(key);
    return value;
}

std::optional<Number> requestNumber(Json const& request, char const* key, bool acceptsString = false) {
    auto const it = request.find(key);
    if (it == request.end() || it->is_null()) return std::nullopt;
    if (it->is_number_unsigned() && !std::in_range<Number>(it->get<uint64_t>())) throw std::invalid_argument(key);
    if (it->is_number_integer()) return it->get<Number>();
    if (acceptsString && it->is_string()) {
        auto const& text = it->get_ref<std::string const&>();
        Number value;
        auto const [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec == std::errc{} && end == text.data() + text.size()) return value;
    }
    throw std::invalid_argument(key);
}

std::string modeFilter(Json const& request) {
    auto const input = requestString(request, "mode");
    if (input.empty() || input == "all") return {};
    if (auto mode = parseGameMode(input)) return std::string(wireMode(*mode));
    throw std::invalid_argument("mode");
}

constexpr Number pageSize = 10;
Number getPage(Json const& request) {
    auto const page = requestNumber(request, "page").value_or(1);
    if (page < 1 || page > std::numeric_limits<Number>::max() / pageSize) throw std::invalid_argument("page");
    return page;
}

Json historyPage(sqlite3* db, std::string_view uuid, Json const& request, Number limit) {
    auto const page = getPage(request);
    auto const mode = modeFilter(request);
    auto result = requestString(request, "result");
    if (result == "all") result.clear();
    if (!result.empty() && result != "win" && result != "loss" && result != "draw" && result != "aborted"
        && result != "unranked" && result != "practice" && result != "unknown") throw std::invalid_argument("result");
    auto const map = requestString(request, "map");
    auto const from = requestNumber(request, "from").value_or(0);
    auto const to = requestNumber(request, "to").value_or(std::numeric_limits<Number>::max());
    if (from < 0 || to < from) throw std::invalid_argument("date_range");
    constexpr auto condition = " AND (?2='' OR h.mode=?2) AND (?3='' OR p.result=?3 OR "
        "(?3 IN ('unranked','practice') AND r.ranked=0 AND r.completed=1))"
        " AND (?4='' OR r.map_id=?4) AND h.finished_at BETWEEN ?5 AND ?6";
    auto bindFilters = [&](CenterStatement& stmt) {
        stmt.bind(1,uuid); stmt.bind(2,mode); stmt.bind(3,result); stmt.bind(4,map); stmt.bind(5,from); stmt.bind(6,to);
    };
    CenterStatement rows(db, std::string(playerCenterSummarySql) + condition +
        " ORDER BY h.finished_at DESC,h.match_id DESC LIMIT ?7 OFFSET ?8");
    bindFilters(rows);
    rows.bind(7,limit);
    rows.bind(8,(page-1)*limit);
    auto items = Json::array();
    while (rows.next()) items.push_back(readSummary(rows));
    if (limit != pageSize) return items;
    CenterStatement count(db, std::string("SELECT COUNT(*) FROM match_report_players p JOIN match_reports r USING(match_id) "
        "JOIN match_history h USING(match_id) WHERE p.uuid=?1 AND p.bot=0") + condition);
    bindFilters(count);
    if (!count.next()) throw std::runtime_error("Missing history count");
    CenterStatement choices(db, R"sql(
        SELECT r.map_id,r.map_name FROM match_report_players p JOIN match_reports r USING(match_id)
        WHERE p.uuid=?1 AND p.bot=0 AND r.map_id<>'' AND p.match_id IN (
            SELECT MAX(p2.match_id) FROM match_report_players p2 JOIN match_reports r2 USING(match_id)
            WHERE p2.uuid=?1 AND p2.bot=0 GROUP BY r2.map_id
        ) ORDER BY r.map_name COLLATE NOCASE,r.map_id LIMIT 100
    )sql");
    choices.bind(1,uuid);
    auto maps = Json::array();
    while (choices.next()) maps.push_back({{"map",choices.text(0)},{"mapName",choices.text(1)}});
    return {{"items",std::move(items)},{"page",page},{"pageSize",limit},{"total",count.number(0)},{"maps",std::move(maps)}};
}

Json legacyPurchaseName(economy::ShopCatalog const* catalog, std::string_view sku, std::string_view item) {
    if (!catalog || !validKey(sku) || !validKey(item)) return nullptr;
    auto const* current = catalog->findItem(sku);
    // No alias, category, price or name inference from current stock. A duplicate SKU
    // or changed backing item cannot identify the legacy purchase with certainty.
    if (!current || current->itemId != item || current->displayName.empty()
        || std::ranges::count(catalog->items, sku, &economy::ShopItem::skuId) != 1) return nullptr;
    return current->displayName;
}

Json ledgerPage(sqlite3* db, std::string_view uuid, Json const& request, Number limit,
                economy::ShopCatalog const* currentCatalog) {
    auto const page = getPage(request);
    auto currency = requestString(request,"currency");
    if (currency == "all") currency.clear();
    if (currency == "coin" || currency == "arenaCoins") currency = "arena_coins";
    if (currency == "kp" || currency == "killPoints") currency = "kill_points";
    if (!currency.empty() && currency != "arena_coins" && currency != "kill_points") throw std::invalid_argument("currency");
    auto direction = requestString(request,"direction");
    if (direction == "all") direction.clear();
    if (!direction.empty() && direction != "income" && direction != "expense") throw std::invalid_argument("direction");
    auto const matchId = requestNumber(request,"matchId",true);
    if (matchId && *matchId < 1) throw std::invalid_argument("matchId");
    constexpr auto condition = R"sql(
        WHERE l.uuid=?1 AND l.currency<>'' AND (l.delta_amount<>0 OR l.tx_type='shop_buy')
            AND (?2='' OR l.currency=?2) AND (?3='' OR (?3='income' AND l.delta_amount>0)
                OR (?3='expense' AND l.delta_amount<0))
            AND (?4='' OR (l.tx_type='match_reward' AND l.ref_id=?4))
    )sql";
    auto const nonce = matchId ? "pc:" + std::to_string(*matchId) : std::string{};
    auto bindFilters = [&](CenterStatement& stmt) {
        stmt.bind(1,uuid); stmt.bind(2,currency); stmt.bind(3,direction); stmt.bind(4,nonce);
    };
    CenterStatement rows(db, std::string(R"sql(
        SELECT l.ledger_id,l.tx_type,l.currency,l.delta_amount,l.balance_after,l.ref_id,l.reason,l.quantity,l.created_at,
            (SELECT p.match_id FROM match_report_players p WHERE p.uuid=l.uuid AND p.bot=0
                AND l.tx_type='match_reward' AND l.ref_id LIKE 'pc:%'
                AND p.match_id=CAST(substr(l.ref_id,4) AS INTEGER) AND l.ref_id='pc:' || p.match_id),
            s.ledger_id,s.display_name,s.category,s.tacz_entity_id,s.icon_item_id,s.unit_price,s.purchase_quantity,
            s.granted_quantity,s.permanent,s.consumable_kind,s.duration_matches
        FROM player_economy_ledger l LEFT JOIN player_purchase_snapshots s
            ON s.ledger_id=l.ledger_id AND s.uuid=l.uuid AND l.tx_type='shop_buy'
    )sql") + condition + " ORDER BY l.ledger_id DESC LIMIT ?5 OFFSET ?6");
    bindFilters(rows);
    rows.bind(5,limit);
    rows.bind(6,(page-1)*limit);
    auto items = Json::array();
    while (rows.next()) {
        auto const txType = rows.text(1);
        bool const purchase = txType == "shop_buy";
        auto const publicType = purchase ? "shop_buy" : txType == "match_reward" ? "match_reward"
            : txType == "currency_grant" ? "currency_grant" : "adjustment";
        // Stored administrative reasons and legacy match refs can contain account/room IDs.
        // Only structural product IDs from verified purchases are useful UI data.
        auto const* reason = purchase ? "shop_purchase" : txType == "match_reward" ? "match_settlement" : publicType;
        auto item = Json{{"ledgerId",rows.number(0)},{"txType",publicType},{"currency",rows.text(2)},
            {"deltaAmount",rows.number(3)},{"balanceAfter",rows.number(4)},
            {"refId",purchase ? Json(rows.text(5)) : Json(nullptr)}, {"itemId",purchase ? Json(rows.text(6)) : Json(nullptr)},
            {"reason",reason},{"quantity",rows.number(7)},{"createdAt",rows.number(8)},{"matchId",rows.optionalNumber(9)}};
        if (purchase) {
            item["purchaseSnapshot"] = nullptr;
            item["currentCatalogName"] = nullptr;
            if (!rows.isNull(10)) {
                item["purchaseSnapshot"] = {{"displayName",rows.text(11)},{"category",rows.text(12)},
                    {"taczEntityId",rows.text(13)},{"iconItemId",rows.text(14)},{"unitPrice",rows.number(15)},
                    {"purchaseQuantity",rows.number(16)},{"grantedQuantity",rows.number(17)},
                    {"permanent",rows.number(18)!=0},{"consumableKind",rows.text(19)},{"durationMatches",rows.number(20)}};
            } else {
                item["currentCatalogName"] = legacyPurchaseName(currentCatalog, rows.text(5), rows.text(6));
            }
        }
        items.push_back(std::move(item));
    }
    if (limit != pageSize) return items;
    CenterStatement count(db, std::string("SELECT COUNT(*) FROM player_economy_ledger l ") + condition);
    bindFilters(count);
    if (!count.next()) throw std::runtime_error("Missing ledger count");
    return {{"items",std::move(items)},{"page",page},{"pageSize",limit},{"total",count.number(0)},{"balances",balances(db,uuid)}};
}
constexpr auto rankedPlayers = R"sql(
    FROM match_report_players p JOIN match_reports r USING(match_id) JOIN match_history h USING(match_id)
    WHERE p.bot=0 AND r.ranked=1 AND r.completed=1
)sql";

Json stats(Number matches, Number wins, Number kills, Number deaths, Number assists, Number headshots, Number streak) {
    auto ratio = [](Number numerator, Number denominator) -> Json {
        if (!denominator) return nullptr;
        return static_cast<double>(numerator) / static_cast<double>(denominator);
    };
    return {{"matches",matches},{"wins",wins},{"kills",kills},{"deaths",deaths},{"assists",assists},
        {"headshots",headshots},{"longestStreak",streak},{"kd",ratio(kills,std::max(Number{1},deaths))},
        {"kda",ratio(kills+assists,std::max(Number{1},deaths))},{"winRate",ratio(wins,matches)},
        {"headshotRate",ratio(headshots,kills)}};
}

Json careerTrend(sqlite3* db, std::string_view uuid, std::string_view mode, Number limit) {
    CenterStatement stmt(db,std::string(R"sql(
        SELECT h.match_id,h.mode,r.map_id,r.map_name,h.finished_at,p.result,p.kills,p.deaths,p.assists,p.headshots
    )sql") + rankedPlayers + " AND p.uuid=?1 AND (?2='' OR h.mode=?2)"
        " ORDER BY h.finished_at DESC,h.match_id DESC LIMIT ?3");
    stmt.bind(1,uuid);
    stmt.bind(2,mode);
    stmt.bind(3,limit);
    auto points=Json::array();
    while (stmt.next()) {
        auto const kills=stmt.number(6), deaths=stmt.number(7), assists=stmt.number(8);
        points.push_back({{"matchId",stmt.number(0)},{"mode",stmt.text(1)},{"map",stmt.text(2)},{"mapName",stmt.text(3)},
            {"endedAt",stmt.number(4)},{"result",stmt.text(5)},{"kills",kills},{"deaths",deaths},{"assists",assists},
            {"headshots",stmt.number(9)},{"kd",static_cast<double>(kills)/std::max(Number{1},deaths)}});
    }
    std::reverse(points.begin(),points.end());
    return points;
}

Json careerGroup(sqlite3* db, std::string_view uuid, std::string_view mode, bool includeDetail = true) {
    auto static const filter = std::string(rankedPlayers) + " AND p.uuid=?1 AND (?2='' OR h.mode=?2)";
    auto bindFilters = [&](CenterStatement& stmt) { stmt.bind(1,uuid); stmt.bind(2,mode); };
    CenterStatement totals(db, std::string(R"sql(
        SELECT COUNT(*),COALESCE(SUM(p.result='win'),0),COALESCE(SUM(p.result='loss'),0),COALESCE(SUM(p.result='draw'),0),
            COALESCE(SUM(p.kills),0),COALESCE(SUM(p.deaths),0),COALESCE(SUM(p.assists),0),COALESCE(SUM(p.headshots),0),
            COALESCE(MAX(p.longest_streak),0),COALESCE(SUM(h.duration_sec),0),COALESCE(SUM(p.uuid=h.mvp_uuid),0)
    )sql") + filter);
    bindFilters(totals);
    if (!totals.next()) throw std::runtime_error("Missing player career totals");
    auto const tracked = totals.number(0);
    auto out = stats(tracked,totals.number(1),totals.number(4),totals.number(5),totals.number(6),totals.number(7),totals.number(8));
    Number legacy = 0;
    if (mode.empty()) {
        CenterStatement all(db, "SELECT matches_played,wins,kills,deaths,assists,headshots,best_streak FROM player_stats WHERE uuid=?1");
        all.bind(1,uuid);
        if (all.next()) {
            legacy = std::max(Number{0},all.number(0)-tracked);
            out = stats(all.number(0),all.number(1),all.number(2),all.number(3),all.number(4),all.number(5),all.number(6));
        }
    }
    out["trackedMatches"] = tracked;
    out["legacyMatches"] = legacy;
    auto exact = [&](int col) -> Json { return legacy == 0 ? Json(totals.number(col)) : Json(nullptr); };
    out["losses"] = exact(2);
    out["draws"] = exact(3);
    out["durationSeconds"] = exact(9);
    out["mvpCount"] = exact(10);
    out["trackedDurationSeconds"] = totals.number(9);
    out["trackedMvpCount"] = totals.number(10);
    if (!includeDetail) return out;
    auto best = [&](char const* column) -> Json {
        CenterStatement row(db, "SELECT h.match_id,r.map_id,r.map_name," + std::string(column) + filter
            + " ORDER BY " + column + " DESC,h.finished_at DESC,h.match_id DESC LIMIT 1");
        bindFilters(row);
        if (!row.next() || row.number(3) == 0) return nullptr;
        return {{"matchId",row.number(0)},{"map",row.text(1)},{"mapName",row.text(2)},{"value",row.number(3)}};
    };
    // When legacy matches exist, `best` cannot claim to cover their unrecorded detail.
    out["best"] = {{"kills",best("p.kills")},{"headshots",best("p.headshots")},{"longestStreak",best("p.longest_streak")}};
    out["bestTrackedOnly"] = legacy != 0;
    out["trend"] = careerTrend(db,uuid,mode,10);
    return out;
}

Json career(sqlite3* db, std::string_view uuid, std::string_view mode) {
    auto out = careerGroup(db,uuid,mode);
    if (mode.empty()) {
        Json byMode = Json::object();
        for (auto const* key : {"tdm","dom","snd","ffa"}) byMode[key] = careerGroup(db,uuid,key,false);
        out["byMode"] = std::move(byMode);
    }
    return out;
}

Json leaderboard(sqlite3* db, std::string_view uuid, Json const& request) {
    auto const mode = modeFilter(request);
    auto metric = requestString(request,"metric");
    if (metric.empty()) metric = "kills";
    constexpr Number minimumMatches = 5;
    std::string expression;
    if (metric == "kills") expression = "kills";
    else if (metric == "wins") expression = "wins";
    else if (metric == "kd") expression = "CAST(kills AS REAL)/MAX(1,deaths)";
    else if (metric == "winRate") expression = "CAST(wins AS REAL)/matches_played";
    else throw std::invalid_argument("metric");
    std::string sql = "SELECT uuid,last_name,matches_played,wins,kills,deaths,assists,headshots,best_streak," + expression
        + " AS metric_value FROM ";
    if (mode.empty()) sql += "player_stats";
    else sql += std::string(R"sql(
        (SELECT p.uuid,COALESCE((SELECT ps.last_name FROM player_stats ps WHERE ps.uuid=p.uuid), MAX(p.name)) AS last_name,
            COUNT(*) AS matches_played,SUM(p.result='win') AS wins,SUM(p.kills) AS kills,SUM(p.deaths) AS deaths,
            SUM(p.assists) AS assists,SUM(p.headshots) AS headshots,MAX(p.longest_streak) AS best_streak
    )sql") + rankedPlayers + " AND h.mode=?2 GROUP BY p.uuid)";
    sql += " WHERE matches_played>=?1 ORDER BY metric_value DESC,matches_played DESC,wins DESC,kills DESC,deaths ASC,uuid LIMIT 10";
    CenterStatement stmt(db,sql);
    stmt.bind(1,minimumMatches);
    if (!mode.empty()) stmt.bind(2,mode);
    auto items = Json::array();
    while (stmt.next()) {
        auto item = stats(stmt.number(2),stmt.number(3),stmt.number(4),stmt.number(5),stmt.number(6),stmt.number(7),stmt.number(8));
        item["name"] = stmt.text(1);
        item["rank"] = items.size()+1;
        item["self"] = stmt.text(0) == uuid;
        item["value"] = item.at(metric);
        items.push_back(std::move(item));
    }
    return {{"items",std::move(items)},{"metric",metric},{"mode",mode.empty()?"all":mode},{"minimumMatches",minimumMatches}};
}
} // namespace

std::optional<int64_t> SqliteDb::startPlayerCenterMatch(MatchHistoryRecord const& rec) {
    std::lock_guard lock(mMutex);
    if (!mDb) { mLastError = "Database is not open"; return std::nullopt; }
    try {
        auto const mode = parseGameMode(rec.mode);
        if (!mode || !validKey(rec.roomId)) throw std::invalid_argument("Invalid room or mode for player center match");
        return reserveMatch(mDb,rec.roomId,wireMode(*mode));
    } catch (std::exception const& e) { mLastError = e.what(); return std::nullopt; }
}

std::optional<int64_t> SqliteDb::captureMatchKillPointsBoost(std::string_view uuid) const {
    std::lock_guard lock(mMutex);
    if (!mDb) { mLastError = "Database is not open"; return std::nullopt; }
    try { return economy::detail::captureKillPointsBoost(mDb,uuid); }
    catch (std::exception const& e) { mLastError = e.what(); return std::nullopt; }
}

std::optional<int64_t> SqliteDb::settlePlayerCenterMatch(
    PlayerCenterMatchRecord const& rec, economy::MatchRewardPolicy const& policy
) {
    std::lock_guard lock(mMutex);
    if (!mDb) { mLastError = "Database is not open"; return std::nullopt; }
    try {
        auto const& h = rec.history;
        auto const mode = parseGameMode(h.mode);
        if (!mode || !validKey(h.roomId) || h.matchId < 0 || h.durationSec < 0 || rec.players.empty()) {
            throw std::invalid_argument("Invalid player center match");
        }
        Transaction tx(mDb,true);
        auto const matchId = h.matchId > 0 ? h.matchId : reserveMatch(mDb,h.roomId,wireMode(*mode));
        {
            CenterStatement identity(mDb, R"sql(
                SELECT room_id,mode,finished_at,(EXISTS (SELECT 1 FROM match_reports WHERE match_id=?1))
                FROM match_history WHERE match_id=?1
            )sql");
            identity.bind(1,matchId);
            if (!identity.next() || identity.text(0)!=h.roomId || identity.text(1)!=wireMode(*mode)) {
                throw std::invalid_argument("Invalid match reservation identity");
            }
            if (identity.number(3)!=0) return matchId; // Original receipt and results remain immutable.
            if (identity.number(2)!=0) throw std::invalid_argument("Cannot attach a report to a legacy match");
        }
        std::unordered_set<std::string_view> players;
        for (auto const& p : rec.players) {
            if (!validKey(p.uuid) || p.name.empty() || !players.insert(p.uuid).second || p.stats.kills<0 || p.stats.deaths<0
                || p.stats.assists<0 || p.stats.headshots<0 || p.stats.headshots>p.stats.kills || p.stats.streak<0
                || p.stats.maxStreak<0 || p.rewardKills<0 || p.rewardKills>p.stats.kills
                || p.rewardHeadshots<0 || p.rewardHeadshots>p.rewardKills) throw std::invalid_argument("Invalid match participant");
        }
        auto const ranked = rec.ranked && rec.completed;
        auto const now = nowEpochSeconds();
        auto const endedAt = h.finishedAt > 0 ? h.finishedAt : now;
        auto const nonce = "pc:" + std::to_string(matchId);
        CenterStatement history(mDb, R"sql(
            UPDATE match_history SET winner_team=?2,winner_uuid=?3,red_score=?4,blue_score=?5,solo_score=?6,
                mvp_uuid=?7,mvp_name=?8,duration_sec=?9,finished_at=?10 WHERE match_id=?1 AND finished_at=0
        )sql");
        history.bind(1,matchId); history.bind(2,h.winnerTeam); history.bind(3,h.winnerUuid);
        history.bind(4,h.redScore); history.bind(5,h.blueScore); history.bind(6,h.soloScore);
        history.bind(7,h.mvpUuid); history.bind(8,h.mvpName); history.bind(9,h.durationSec); history.bind(10,endedAt);
        history.write();
        CenterStatement report(mDb, "INSERT INTO match_reports VALUES (?1,?2,?3,?4,?5,?6,?7)");
        report.bind(1,matchId); report.bind(2,rec.mapId); report.bind(3,rec.mapName); report.bind(4,rec.reason);
        report.bind(5,rec.reasonKey); report.bind(6,ranked); report.bind(7,rec.completed);
        report.write();
        appendMapPresentation(mDb,matchId,rec.presentation);
        for (auto const& p : rec.players) {
            auto const outcome = matchResult(rec,p);
            auto const reason = !rec.completed ? std::string_view("aborted") : rec.ineligibleReason.empty()
                ? std::string_view("practice") : std::string_view(rec.ineligibleReason);
            CenterStatement row(mDb, "INSERT INTO match_report_players VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15)");
            row.bind(1,matchId); row.bind(2,p.uuid); row.bind(3,p.name); row.bind(4,toString(p.team));
            row.bind(5,p.stats.kills); row.bind(6,p.stats.deaths); row.bind(7,p.stats.assists); row.bind(8,p.stats.headshots);
            row.bind(9,std::max(p.stats.streak,p.stats.maxStreak)); row.bind(10,p.bot); row.bind(11,p.left); row.bind(12,outcome);
            if (*mode == GameModeType::FreeForAll) {
                auto const place = outcome == "win" ? Number{1} : 1 + std::ranges::count_if(rec.players,[&](auto const& other) {
                    if (other.uuid == p.uuid) return false;
                    // A completed forfeit's sole survivor wins even below a departed participant's score.
                    if (rec.completed && other.uuid == h.winnerUuid) return true;
                    return other.score > p.score;
                });
                row.bind(13,place); row.bind(14,p.score);
            } else { row.bindNull(13); row.bindNull(14); }
            if (p.bot) row.bindNull(15);
            else {
                if (ranked) awardCareer(mDb,p,outcome=="win",endedAt);
                auto receipt = economy::detail::applyPlayerCenterReward(mDb,
                    {p.uuid,nonce,ranked,outcome=="win",p.rewardKills,p.rewardHeadshots},policy,p.boostActivationId,reason,now);
                row.bind(15,receipt.dump(-1,' ',false,Json::error_handler_t::replace));
            }
            row.write();
        }
        tx.commit();
        return matchId;
    } catch (std::exception const& e) { mLastError = e.what(); return std::nullopt; }
}

nlohmann::json SqliteDb::queryPlayerCenter(
    std::string const& uuid, nlohmann::json const& request, economy::ShopCatalog const* currentCatalog
) const {
    Json out = {{"kind",nullptr},{"requestId",nullptr},{"ok",false}};
    if (!request.is_object()) { out["error"]="invalid_request"; return out; }
    if (auto const kind = request.find("kind"); kind != request.end() && kind->is_string()
        && kind->get_ref<std::string const&>().size() <= 32) out["kind"] = *kind;
    if (request.contains("requestId")) {
        auto const& id = request.at("requestId");
        if (!id.is_null() && !id.is_number_integer() && (!id.is_string() || id.get_ref<std::string const&>().size()>128)) {
            out["error"]="invalid_request"; return out;
        }
        out["requestId"]=id;
    }
    if (!validKey(uuid)) { out["error"]="forbidden"; return out; }
    std::lock_guard lock(mMutex);
    if (!mDb) { out["error"]="database_unavailable"; return out; }
    try {
        auto const kind = requestString(request,"kind");
        for (auto const& [key, value] : request.items()) {
            if (key == "kind" || key == "requestId") continue;
            if (kind == "career" && key == "mode") continue;
            if (kind == "report" && key == "matchId") continue;
            if (kind == "history" && (key == "page" || key == "mode" || key == "result" || key == "map"
                || key == "from" || key == "to")) continue;
            if (kind == "ledger" && (key == "page" || key == "currency" || key == "direction" || key == "matchId")) continue;
            if (kind == "leaderboard" && (key == "mode" || key == "metric")) continue;
            throw std::invalid_argument("Unexpected player center field");
        }
        Transaction tx(mDb,false);
        if (kind == "overview") {
            auto const noFilters = Json::object();
            out["recent"] = historyPage(mDb,uuid,noFilters,3);
            out["career"] = careerGroup(mDb,uuid,{},false);
            out["career"]["trend"] = careerTrend(mDb,uuid,{},7);
            out["balances"] = balances(mDb,uuid);
            out["ledger"] = ledgerPage(mDb,uuid,noFilters,3,currentCatalog);
        } else if (kind == "career") out["career"]=career(mDb,uuid,modeFilter(request));
        else if (kind == "history") out.update(historyPage(mDb,uuid,request,pageSize));
        else if (kind == "report") {
            auto const matchId=requestNumber(request,"matchId",true);
            if (!matchId || *matchId<1) throw std::invalid_argument("matchId");
            auto report=readReport(mDb,uuid,*matchId);
            if (report.is_null()) { out["error"]="not_found"; return out; }
            out["report"]=std::move(report);
        } else if (kind == "ledger") out.update(ledgerPage(mDb,uuid,request,pageSize,currentCatalog));
        else if (kind == "leaderboard") out.update(leaderboard(mDb,uuid,request));
        else throw std::invalid_argument("kind");
        tx.commit();
        out["ok"]=true;
        return out;
    } catch (std::invalid_argument const&) {
        out["error"]="invalid_request";
    } catch (std::exception const& e) {
        mLastError=e.what();
        out["error"]="database_unavailable";
    }
    return {{"kind",out.at("kind")},{"requestId",out.at("requestId")},{"ok",false},{"error",out.at("error")}};
}
