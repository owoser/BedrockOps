// Included by test_core.cpp after the shared L0 fixture and assertion helpers.

std::string readR10Bytes(std::filesystem::path const& path) {
    std::ifstream in(path, std::ios::binary);
    CHECK(in.is_open());
    std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(!in.bad());
    return bytes;
}

void writeR10Bytes(std::filesystem::path const& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    CHECK(out.is_open());
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    CHECK(out.good());
}

Json readR10ShopTemplate() { return Json::parse(readR10Bytes(shopTemplatePath())); }

std::vector<std::filesystem::path> r10ShopBackups(std::filesystem::path const& shop) {
    std::vector<std::filesystem::path> backups;
    for (auto const& item : std::filesystem::directory_iterator(shop.parent_path())) {
        if (item.path().filename().wstring().starts_with(L"shop.json.pre-upgrade-")) backups.push_back(item.path());
    }
    return backups;
}

void testR10ShopFactoryOnlyOnFirstInstall() {
    TempDirGuard temp("r10-shop-factory");
    auto const data = temp.path() / "new-data";
    auto const shop = data / "shop.json";
    std::string error;
    CHECK(!std::filesystem::exists(data));
    CHECK_MSG(economy::EconomyService::prepareShopCatalog(shop, false, &error), error);
    auto const seed = readR10Bytes(shop);
    auto const disk = Json::parse(seed);
    CHECK_EQ(disk.at("schemaVersion"), 2);
    CHECK_EQ(disk.at("items"), Json(readR10ShopTemplate().at("items")));
    CHECK(r10ShopBackups(shop).empty());
    auto const preRestart = std::filesystem::last_write_time(shop);
    CHECK_MSG(economy::EconomyService::prepareShopCatalog(shop, true, &error), error);
    CHECK_EQ(readR10Bytes(shop), seed);
    CHECK_EQ(std::filesystem::last_write_time(shop), preRestart);
    EconomyFixture fixture(shop);
    CHECK_EQ(fixture.service.getCatalog().schemaVersion, 1); // Disk and wire schema evolve independently.
    CHECK_EQ(readR10Bytes(shop), seed);
}

void testR10ShopPreservesCompleteCustomAndEmptyCatalogs() {
    TempDirGuard temp("r10-shop-existing");
    auto const shop = temp.path() / "shop.json";
    auto doc = readR10ShopTemplate();
    doc["items"].erase(doc["items"].begin() + 1, doc["items"].end());
    doc["items"][0]["price"] = 71;
    doc["items"][0]["displayName"] = "服主定制";
    doc["operatorNote"] = {"keep", "root"};
    std::string error;
    auto const custom = "\n" + doc.dump(4) + "\r\n\t";
    writeR10Bytes(shop, custom);
    CHECK_MSG(economy::EconomyService::prepareShopCatalog(shop, true, &error), error);
    {
        EconomyFixture fixture(shop);
        auto const catalog = fixture.service.getCatalog();
        CHECK_EQ(catalog.items.size(), std::size_t{1});
        CHECK_EQ(catalog.items[0].price, 71);
        CHECK_EQ(catalog.items[0].displayName, "服主定制");
    }
    CHECK_EQ(readR10Bytes(shop), custom);
    CHECK(r10ShopBackups(shop).empty());
    // "No items" is an operator policy, not justification to refill from defaults.
    std::string const empty = R"({"schemaVersion":1,"items":[],"emptyByDesign":true})";
    writeR10Bytes(shop, empty);
    CHECK_MSG(economy::EconomyService::prepareShopCatalog(shop, true, &error), error);
    {
        EconomyFixture fixture(shop);
        CHECK(fixture.service.getCatalog().items.empty());
    }
    CHECK_EQ(readR10Bytes(shop), empty);
    CHECK(r10ShopBackups(shop).empty());
}

void testR10ShopIncrementalUpgradeBackupAndExtensions() {
    TempDirGuard temp("r10-shop-upgrade");
    auto const shop = temp.path() / "shop.json";
    auto doc = readR10ShopTemplate();
    doc["catalogHash"] = "not-a-quote-hash";
    doc["operator"] = {{"message", "旧服扩展"}, {"flags", {true, nullptr, 41}}};
    auto& archived = doc["items"][0];
    archived["enabled"] = false;
    archived["archived"] = true;
    archived["authorTag"] = "archived-extension";
    auto& custom = doc["items"][1];
    custom["price"] = 37;
    custom["extra"] = {{"icons", {"brass", "blue"}}};
    for (auto const* key : {"archived", "description", "caliber", "tags"}) custom.erase(key);
    auto const original = " \r\n" + doc.dump(3) + "\r\n";
    writeR10Bytes(shop, original);
    std::string error;
    CHECK_MSG(economy::EconomyService::prepareShopCatalog(shop, true, &error), error);
    auto const backups = r10ShopBackups(shop);
    CHECK_EQ(backups.size(), std::size_t{1});
    CHECK_EQ(readR10Bytes(backups.front()), original);
    auto const upgraded = readR10Bytes(shop);
    doc["schemaVersion"] = 2;
    custom["archived"] = false;
    custom["description"] = "";
    custom["caliber"] = "";
    custom["tags"] = Json::array();
    CHECK_EQ(Json::parse(upgraded), doc); // No default rows, overwrites, or lost unknown fields.
    auto const unchangedTime = std::filesystem::last_write_time(shop);
    CHECK_MSG(economy::EconomyService::prepareShopCatalog(shop, true, &error), error);
    CHECK_EQ(readR10Bytes(shop), upgraded);
    CHECK_EQ(std::filesystem::last_write_time(shop), unchangedTime);
    CHECK_EQ(r10ShopBackups(shop), backups);

    EconomyFixture fixture(shop);
    auto& service = fixture.service;
    auto next = service.getCatalog();
    CHECK(next.items[0].archived && !next.items[0].enabled);
    CHECK_NE(next.catalogHash, "not-a-quote-hash");
    auto const wire = service.exportCatalogSnapshot();
    CHECK(!wire.contains("operator") && !wire.at("items").at(1).contains("extra"));
    next.items[1].price = 39;
    CHECK_MSG(service.replaceShopCatalog(next, next.catalogHash, &error), error);
    doc["items"][1]["price"] = 39;
    CHECK_EQ(Json::parse(readR10Bytes(shop)), doc); // Normal mutations must also preserve extensions.
    CHECK_EQ(readR10Bytes(backups.front()), original);
}

void testR10ShopRejectsMissingOrInvalidOldCatalog() {
    TempDirGuard temp("r10-shop-reject");
    auto const shop = temp.path() / "shop.json";
    std::string error;
    // The startup gate supplies the already-established data/DB evidence; the entire shop file is absent.
    CHECK(!economy::EconomyService::prepareShopCatalog(shop, true, &error));
    CHECK(!error.empty() && !std::filesystem::exists(shop));
    auto const backup = temp.path() / "shop.json.pre-upgrade-fixture.bak";
    writeR10Bytes(backup, "saved old bytes");
    CHECK(!economy::EconomyService::prepareShopCatalog(shop, false, &error));
    CHECK(!error.empty() && !std::filesystem::exists(shop));
    CHECK_EQ(readR10Bytes(backup), "saved old bytes");

    auto const original = readR10ShopTemplate();
    auto higher = original;
    higher["schemaVersion"] = 3;
    auto badType = original;
    badType["items"][0]["archived"] = "false";
    auto missingRequired = original;
    missingRequired["items"][0].erase("price");
    auto missingV2Flag = original;
    missingV2Flag["schemaVersion"] = 2;
    missingV2Flag["items"][0].erase("archived");
    for (std::string const& bytes : {std::string("{truncated"), std::string(), higher.dump(), badType.dump(),
                                     missingRequired.dump(), missingV2Flag.dump(),
                                     std::string(R"({"schemaVersion":1,"items":[],"items":[]})")}) {
        writeR10Bytes(shop, bytes);
        CHECK(!economy::EconomyService::prepareShopCatalog(shop, false, &error));
        CHECK(!error.empty());
        CHECK_EQ(readR10Bytes(shop), bytes);
        CHECK_EQ(r10ShopBackups(shop).size(), std::size_t{1});
    }
}

class R10ReadOnlyFile {
public:
    explicit R10ReadOnlyFile(std::filesystem::path const& path) : mPath(path), mAttributes(::GetFileAttributesW(path.c_str())) {
        CHECK(mAttributes != INVALID_FILE_ATTRIBUTES);
        CHECK(::SetFileAttributesW(mPath.c_str(), mAttributes | FILE_ATTRIBUTE_READONLY));
    }
    ~R10ReadOnlyFile() { (void)::SetFileAttributesW(mPath.c_str(), mAttributes); }
    R10ReadOnlyFile(R10ReadOnlyFile const&) = delete;
    R10ReadOnlyFile& operator=(R10ReadOnlyFile const&) = delete;

private:
    std::filesystem::path mPath;
    DWORD mAttributes;
};

void testR10ShopRejectsRebindingAndAtomicWriteFailure() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    auto const original = service.getCatalog();
    auto const bytes = readR10Bytes(fixture.shopPath);
    auto candidate = original;
    candidate.items[0].itemId = "different_backing_item";
    std::string error;
    CHECK(!service.replaceShopCatalog(candidate, original.catalogHash, &error));
    CHECK(!error.empty());
    CHECK_EQ(readR10Bytes(fixture.shopPath), bytes);
    CHECK_EQ(service.getCatalog(), original);

    auto manualEdit = Json::parse(bytes);
    manualEdit["items"][0]["itemId"] = "different_backing_item";
    manualEdit["items"][0].erase("description"); // Validation must precede an otherwise applicable upgrade.
    auto const edited = manualEdit.dump();
    writeR10Bytes(fixture.shopPath, edited);
    CHECK(!service.reloadCatalog(&error));
    CHECK(!error.empty());
    CHECK_EQ(readR10Bytes(fixture.shopPath), edited);
    CHECK_EQ(service.getCatalog(), original);
    CHECK(r10ShopBackups(fixture.shopPath).empty());
    writeR10Bytes(fixture.shopPath, bytes);

    candidate = original;
    candidate.items[0].displayName = "valid edit after failure";
    {
        R10ReadOnlyFile denyReplace(fixture.shopPath);
        CHECK(!service.replaceShopCatalog(candidate, original.catalogHash, &error));
        CHECK(!error.empty());
        CHECK_EQ(readR10Bytes(fixture.shopPath), bytes);
        CHECK_EQ(service.getCatalog(), original);
        for (auto const& entry : std::filesystem::directory_iterator(fixture.shopPath.parent_path())) {
            CHECK(!entry.path().filename().wstring().starts_with(L"shop.json."));
        }
    }
    CHECK_MSG(service.replaceShopCatalog(candidate, original.catalogHash, &error), error);
    auto const saved = service.getCatalog();
    CHECK_EQ(saved.items[0].displayName, candidate.items[0].displayName);
    CHECK_NE(readR10Bytes(fixture.shopPath), bytes);
}

void r10Sql(sqlite3* db, char const* sql) {
    auto const result = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
    CHECK_MSG(result == SQLITE_OK, sqlite3_errmsg(db));
}

std::int64_t r10SqlInteger(sqlite3* db, char const* sql) {
    sqlite3_stmt* raw = nullptr;
    auto const result = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    StatementHandle stmt(raw, &sqlite3_finalize);
    CHECK_MSG(result == SQLITE_OK, sqlite3_errmsg(db));
    CHECK_EQ(sqlite3_step(stmt.get()), SQLITE_ROW);
    CHECK_EQ(sqlite3_column_type(stmt.get(), 0), SQLITE_INTEGER);
    auto const count = sqlite3_column_int64(stmt.get(), 0);
    CHECK_EQ(sqlite3_step(stmt.get()), SQLITE_DONE);
    return count;
}

Json r10Ledger(SqliteDb const& db, std::string const& uuid, std::string_view direction = "all",
               economy::ShopCatalog const* current = nullptr) {
    auto const page = db.queryPlayerCenter(uuid, {{"kind", "ledger"}, {"direction", direction}}, current);
    CHECK_MSG(page.at("ok") == true, page.dump());
    return page;
}

void testR10PurchaseSnapshotsRemainImmutable() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    std::string const buyer = "l0-r10-buyer";
    CHECK(service.grantCurrency(buyer, CurrencyType::ArenaCoins, 1000, "coins", "fixture"));
    auto const old = service.getCatalog();
    auto const rifle = quote(old, buyer, "r10-rifle", "shop_m4a1_bare");
    auto const ammo = quote(old, buyer, "r10-ammo", "shop_spare_ammo_ticket", 2);
    economy::PurchasePolicy const backing{
        .canSell = true, .entitlementAliases = {}, .taczEntityId = "tacz:m4a1", .iconItemId = "tacz:modern_kinetic_gun"};
    CHECK_EQ(service.executePurchase(rifle, backing), PurchaseResult::Success);
    CHECK_EQ(service.executePurchase(ammo), PurchaseResult::Success);

    SqliteDb db;
    CHECK(db.open(fixture.dbPath));
    auto const first = r10Ledger(db, buyer, "expense", &old);
    CHECK_EQ(first.at("total"), 2);
    auto const& ammoLine = first.at("items").at(0);
    auto const& rifleLine = first.at("items").at(1);
    CHECK_EQ(ammoLine.at("deltaAmount"), -240);
    CHECK_EQ(ammoLine.at("balanceAfter"), 260);
    CHECK_EQ(ammoLine.at("quantity"), 2);
    CHECK_EQ(ammoLine.at("purchaseSnapshot"), (Json{{"displayName", old.findItem(ammo.skuId)->displayName},
        {"category", "supply"}, {"taczEntityId", ""}, {"iconItemId", ""}, {"unitPrice", 120},
        {"purchaseQuantity", 2}, {"grantedQuantity", 10}, {"permanent", false},
        {"consumableKind", "reserve_ammo_boost"}, {"durationMatches", 1}}));
    CHECK_EQ(rifleLine.at("refId"), rifle.skuId);
    CHECK_EQ(rifleLine.at("itemId"), "m4a1_bare");
    CHECK_EQ(rifleLine.at("deltaAmount"), -500);
    CHECK_EQ(rifleLine.at("purchaseSnapshot"), (Json{{"displayName", old.findItem(rifle.skuId)->displayName},
        {"category", "primary"}, {"taczEntityId", backing.taczEntityId}, {"iconItemId", backing.iconItemId},
        {"unitPrice", 500}, {"purchaseQuantity", 1}, {"grantedQuantity", 1}, {"permanent", true},
        {"consumableKind", ""}, {"durationMatches", 0}}));
    CHECK(rifleLine.at("currentCatalogName").is_null());
    CHECK_EQ(r10Ledger(db, "other-player").at("total").get<int>(), 0);

    auto updated = old;
    for (auto& item : updated.items) {
        if (item.skuId == rifle.skuId || item.skuId == ammo.skuId) {
            item.displayName = "changed listing";
            item.price = 1;
            item.enabled = false;
        }
    }
    std::string error;
    CHECK_MSG(service.replaceShopCatalog(updated, old.catalogHash, &error), error);
    auto const newCatalog = service.getCatalog();
    CHECK_NE(newCatalog.catalogHash, old.catalogHash);
    economy::PurchasePolicy const removed{.canSell = false, .entitlementAliases = {}, .taczEntityId = {}, .iconItemId = {}};
    CHECK_EQ(service.executePurchase(rifle, removed), PurchaseResult::AlreadyProcessedIdempotent);
    CHECK_EQ(service.executePurchase(ammo, removed), PurchaseResult::AlreadyProcessedIdempotent);
    auto const raw = openTestSqlite(fixture.dbPath, SQLITE_OPEN_READONLY);
    CHECK_EQ(r10SqlInteger(raw.get(), R"sql(
        SELECT count(*) FROM player_purchase_snapshots s JOIN player_economy_ledger l USING (ledger_id,uuid)
        WHERE l.tx_type = 'shop_buy';
    )sql"), 2);
    db.close();
    CHECK(db.open(fixture.dbPath));
    CHECK_EQ(r10Ledger(db, buyer, "expense", &newCatalog), first);
}

void testR10PurchaseSnapshotFailureRollsBackEntireSale() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    std::string const buyer = "l0-failed-sale";
    CHECK(service.grantCurrency(buyer, CurrencyType::ArenaCoins, 1000, "coins", "fixture"));
    auto const catalog = service.getCatalog();
    auto const rifle = quote(catalog, buyer, "failure-rifle", "shop_m4a1_bare");
    auto const ammo = quote(catalog, buyer, "failure-ammo", "shop_spare_ammo_ticket", 2);
    auto const before = fixture.snapshot(buyer);
    auto const rows = economyRowCounts(fixture.dbPath);
    auto const db = openTestSqlite(fixture.dbPath, SQLITE_OPEN_READWRITE);
    for (auto const* raise : {"RAISE(ABORT, 'L0 injected snapshot failure')", "RAISE(IGNORE)"}) {
        auto const trigger = std::string("CREATE TRIGGER l0_fail_snapshot BEFORE INSERT ON player_purchase_snapshots ")
            + "BEGIN SELECT " + raise + "; END;";
        r10Sql(db.get(), trigger.c_str());
        for (auto const* request : {&rifle, &ammo}) {
            CHECK_EQ(service.executePurchase(*request), PurchaseResult::DbError);
            CHECK_EQ(fixture.snapshot(buyer), before); // Balance, entitlement/stock and purchase quota all unchanged.
            CHECK_EQ(economyRowCounts(fixture.dbPath), rows); // Includes the would-be ledger nonce.
            CHECK_EQ(r10SqlInteger(db.get(), "SELECT count(*) FROM player_purchase_snapshots;"), 0);
        }
        r10Sql(db.get(), "DROP TRIGGER l0_fail_snapshot;");
    }
    CHECK_EQ(service.executePurchase(rifle), PurchaseResult::Success);
    CHECK_EQ(service.executePurchase(ammo), PurchaseResult::Success);
    CHECK_EQ(r10SqlInteger(db.get(), "SELECT count(*) FROM player_purchase_snapshots;"), 2);
}

void testR10LegacyLedgerDoesNotInventPurchaseSnapshot() {
    TempDirGuard temp("r10-legacy-purchase");
    auto const path = temp.path() / "legacy.db";
    {
        // Exact pre-R10 ledger without its new snapshot table. Open must migrate additively.
        auto const raw = openTestSqlite(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        r10Sql(raw.get(), R"sql(
            CREATE TABLE player_economy_ledger (
                ledger_id INTEGER PRIMARY KEY, uuid TEXT NOT NULL, tx_nonce TEXT NOT NULL,
                nonce_scope TEXT NOT NULL, tx_type TEXT NOT NULL,
                currency TEXT NOT NULL CHECK(currency IN ('', 'kill_points', 'arena_coins')),
                delta_amount INTEGER NOT NULL, balance_after INTEGER NOT NULL CHECK(balance_after >= 0),
                ref_id TEXT NOT NULL, reason TEXT NOT NULL, quantity INTEGER NOT NULL CHECK(quantity >= 0),
                created_at INTEGER NOT NULL, UNIQUE(uuid, nonce_scope, tx_nonce)
            );
            INSERT INTO player_economy_ledger VALUES
                (19, 'old-buyer', 'old-nonce', 'purchase', 'shop_buy', 'kill_points', -9, 12,
                 'shop_iron_sword', 'iron_sword', 1, 1234),
                (20, 'another-buyer', 'old-nonce', 'purchase', 'shop_buy', 'kill_points', -31, 14,
                 'shop_iron_sword', 'different_item', 1, 5678);
        )sql");
    }
    SqliteDb db;
    CHECK(db.open(path));
    EconomyFixture shop;
    auto const catalog = shop.service.getCatalog();
    auto const matched = r10Ledger(db, "old-buyer", "expense", &catalog);
    CHECK_EQ(matched.at("total"), 1);
    auto const& line = matched.at("items").at(0);
    CHECK_EQ(line.at("ledgerId"), 19);
    CHECK_EQ(line.at("deltaAmount"), -9); // Not the current catalog price of 25.
    CHECK_EQ(line.at("balanceAfter"), 12);
    CHECK_EQ(line.at("createdAt"), 1234);
    CHECK_EQ(line.at("quantity"), 1);
    CHECK(line.at("purchaseSnapshot").is_null());
    CHECK_EQ(line.at("currentCatalogName"), catalog.findItem("shop_iron_sword")->displayName);
    auto const unmatched = r10Ledger(db, "another-buyer", "expense", &catalog);
    CHECK(unmatched.at("items").at(0).at("currentCatalogName").is_null());
    CHECK(unmatched.at("items").at(0).at("purchaseSnapshot").is_null());
    auto const absentCatalog = r10Ledger(db, "old-buyer", "expense");
    CHECK(absentCatalog.at("items").at(0).at("currentCatalogName").is_null());
    auto const raw = openTestSqlite(path, SQLITE_OPEN_READONLY);
    CHECK_EQ(r10SqlInteger(raw.get(), "SELECT count(*) FROM player_purchase_snapshots;"), 0);
}

void testR10ZeroPriceVisibleOnlyInAllDirections() {
    EconomyFixture fixture;
    auto& service = fixture.service;
    auto catalog = service.getCatalog();
    for (auto& item : catalog.items) if (item.skuId == "shop_iron_sword") item.price = 0;
    CHECK(service.replaceShopCatalog(catalog, catalog.catalogHash));
    catalog = service.getCatalog();
    std::string const buyer = "l0-free-buyer";
    auto const request = quote(catalog, buyer, "r10-free", "shop_iron_sword");
    CHECK_EQ(request.expectedUnitPrice, 0);
    CHECK_EQ(service.executePurchase(request), PurchaseResult::Success);
    SqliteDb db;
    CHECK(db.open(fixture.dbPath));
    auto const all = r10Ledger(db, buyer);
    CHECK_EQ(all.at("total"), 1);
    auto const& line = all.at("items").at(0);
    CHECK_EQ(line.at("txType"), "shop_buy");
    CHECK_EQ(line.at("currency"), "kill_points");
    CHECK_EQ(line.at("deltaAmount"), 0);
    CHECK_EQ(line.at("balanceAfter"), 0);
    CHECK_EQ(line.at("purchaseSnapshot").at("unitPrice"), 0);
    CHECK_EQ(fixture.snapshot(buyer).at("ownerships").size(), std::size_t{1});
    for (auto const direction : {"income", "expense"}) {
        auto const filtered = r10Ledger(db, buyer, direction);
        CHECK_EQ(filtered.at("total"), 0);
        CHECK(filtered.at("items").empty());
    }
}

void testR10TemplatePresentationLeavesSgpkAndGameplayMetadataUnchanged() {
    TempDirGuard temp("r10-map-presentation");
    auto const sgpkPath = temp.path() / "arena.sgpk";
    auto const metaPath = temp.path() / "template.json";
    auto const input = makeSgpkContainerFixture();
    std::string error;
    CHECK_MSG(saveTemplateSgpk(sgpkPath, input, &error), error);
    auto const sgpkBefore = readR10Bytes(sgpkPath);
    auto const sgpkTime = std::filesystem::last_write_time(sgpkPath);
    writeR10Bytes(metaPath, R"({"id":"arena","displayName":"Arène","sizeX":4,"sizeY":5,"sizeZ":6,
        "supportedModes":["ffa"],"maxPlayers":4,"gatherRel":{"x":1,"y":1,"z":1},
        "ffaSpawnsRel":[{"x":2,"y":1,"z":2}],"includeContainerItems":false,"allowGlassBreak":true})");
    auto const old = Json::parse(readR10Bytes(metaPath)).get<ArenaTemplateMeta>();
    CHECK_EQ(old.presentation, MapPresentation{});
    CHECK(!old.includeContainerItems && old.allowGlassBreak);
    auto current = old;
    MapPresentation const presentation{"中央交叉点\n第二行", {MapCoverSource::Remote, "https://cdn.example.com/arena.jpg", 5, {}}, 6};
    current.presentation = presentation;
    CHECK(JsonStorage::writeJsonAtomic(metaPath, Json(current)));
    auto const document = Json::parse(readR10Bytes(metaPath));
    auto restored = document.get<ArenaTemplateMeta>();
    CHECK_EQ(restored.presentation, presentation);
    restored.presentation = {};
    CHECK_EQ(restored, old);
    // A corrupt optional presentation alone never invalidates a legacy playable template.
    auto damaged = document;
    damaged["presentation"]["cover"]["revision"] = 7;
    CHECK_EQ(damaged.get<ArenaTemplateMeta>(), old);
    CHECK_EQ(readR10Bytes(sgpkPath), sgpkBefore);
    CHECK_EQ(std::filesystem::last_write_time(sgpkPath), sgpkTime);
    auto const plan = loadAndCompileBuildPlan(sgpkPath, &error);
    CHECK_MSG(plan != nullptr, error);
    CHECK(sgpk::hasContent(plan->contentMask, sgpk::ContentMask::Items));
}

void testR10MapDescriptionRevisionAndHttpConfigLimits() {
    CHECK(validMapDescription(""));
    CHECK(validMapDescription("掩体\n中庭\t屋顶"));
    std::string limit;
    for (std::size_t i = 0; i < 120; ++i) limit += "\xF0\x9F\x8C\x84";
    CHECK_EQ(limit.size(), std::size_t{480});
    CHECK(validMapDescription(limit));
    CHECK(!validMapDescription(limit + 'x'));
    CHECK(!validMapDescription(std::string(121, 'x')));
    for (auto const invalid : {std::string_view("\xC0\xAF"), std::string_view("\xED\xA0\x80"),
                               std::string_view("\xF4\x90\x80\x80"), std::string_view("\xE9\xBB"),
                               std::string_view("\0", 1), std::string_view("\r"), std::string_view("\xC2\x85")}) {
        CHECK(!validMapDescription(invalid));
    }
    Json const legacyCoverOnly{{"cover", {{"source", "none"}, {"revision", 8}}}};
    CHECK_EQ(legacyCoverOnly.get<MapPresentation>().revision, std::uint64_t{8});
    auto const atLimit = Json{{"revision", kMaxMapPresentationRevision}}.get<MapPresentation>();
    CHECK_EQ(atLimit.revision, kMaxMapPresentationRevision);
    for (auto const& revision : Json::array({-1, 1.0, "1", kMaxMapPresentationRevision + 1})) {
        Json const doc{{"revision", revision}};
        bool rejected = false;
        try { (void)doc.get<MapPresentation>(); } catch (std::invalid_argument const&) { rejected = true; }
        CHECK(rejected);
    }
    CHECK(!Json::object().get<PluginConfig>().allowHttpMapCovers);
    for (auto const& value : Json::array({true, false, 1, "true", nullptr})) {
        Json const config{{"mapCovers", {{"allowHttp", value}}}};
        CHECK_EQ(config.get<PluginConfig>().allowHttpMapCovers, value == true);
    }
}

void testR10MatchPresentationPinsDigestAndRedactsUrls() {
    TempDirGuard temp("r10-map-report");
    auto const path = temp.path() / "legacy-map.db";
    SqliteDb db;
    CHECK(db.open(path));
    auto const legacy = db.settlePlayerCenterMatch(r8Match());
    CHECK(legacy.has_value());
    db.close();
    {
        auto const raw = openTestSqlite(path, SQLITE_OPEN_READWRITE);
        r10Sql(raw.get(), "DROP TABLE match_report_presentations;"); // Restore the pre-R10 schema shape.
    }
    CHECK(db.open(path));
    std::string const alice = "internal-alice";
    auto const old = r8Query(db, alice, "report", {{"matchId", *legacy}});
    CHECK_EQ(old.at("report").at("presentation").get<MapPresentation>(), MapPresentation{});

    auto match = r8Match();
    auto const digest = std::string(64, 'b');
    MapPresentation const remote{"比赛开始时的简介", {MapCoverSource::Remote, "https://cdn.example.com/live.png", 7, digest}, 8};
    match.presentation = remote;
    auto const id = db.settlePlayerCenterMatch(match);
    CHECK(id.has_value());
    match.history.matchId = *id;
    auto const expected = historicalMapPresentation(remote);
    CHECK_EQ(expected.cover.source, MapCoverSource::Remote);
    CHECK_EQ(expected.cover.sha256, digest);
    CHECK(expected.cover.url.empty());
    CHECK_EQ(expected.cover.revision, std::uint64_t{0});
    CHECK_EQ(expected.revision, std::uint64_t{0});
    match.presentation = MapPresentation{"已更换", {MapCoverSource::Local, {}, 15, std::string(64, 'c')}, 15};
    CHECK_EQ(db.settlePlayerCenterMatch(match), id);
    db.close();
    CHECK(db.open(path));
    auto const report = r8Query(db, alice, "report", {{"matchId", *id}});
    CHECK_EQ(report.at("report").at("presentation").get<MapPresentation>(), expected);
    CHECK(report.dump().find(remote.cover.url) == std::string::npos);
    auto const history = r8Query(db, alice, "history");
    auto const& items = history.at("items");
    auto const row = std::ranges::find_if(items, [&](auto const& item) { return item.at("matchId") == *id; });
    CHECK(row != items.end());
    CHECK_EQ(row->at("presentation").get<MapPresentation>(), expected);

    match.history.matchId = 0;
    auto urlOnly = remote;
    urlOnly.cover.sha256.clear();
    match.presentation = urlOnly;
    auto const urlOnlyId = db.settlePlayerCenterMatch(match);
    CHECK(urlOnlyId.has_value());
    auto const noDigest = r8Query(db, alice, "report", {{"matchId", *urlOnlyId}});
    CHECK_EQ(noDigest.at("report").at("presentation").get<MapPresentation>(),
             (MapPresentation{urlOnly.description, {}, 0}));
}

void testR10RemoteCoverUrlPolicyIsOffline() {
    using namespace bedrockops::covers;
    auto const canonical = validateRemoteUrl("HTTPS://CDN.Example.COM:443/folder/%E5%9B%BE.png");
    CHECK(canonical.has_value());
    CHECK_EQ(canonical->url, "https://cdn.example.com/folder/%E5%9B%BE.png");
    CHECK_EQ(canonical->host, "cdn.example.com");
    CHECK_EQ(canonical->port, 443);
    CHECK(canonical->https);
    CHECK(!validateRemoteUrl("http://cdn.example.com/cover.png"));
    auto const optedIn = validateRemoteUrl("HTTP://CDN.Example.COM:80", true);
    CHECK(optedIn.has_value());
    CHECK_EQ(optedIn->url, "http://cdn.example.com/");
    CHECK_EQ(optedIn->port, 80);
    CHECK(!optedIn->https);
    for (auto const* rejected : {"file:///cover.png", "ftp://cdn.example.com/a.png", "https://user@cdn.example.com/a.png",
                                "https://cdn.example.com:444/a.png", "http://cdn.example.com:443/a.png",
                                "https://127.0.0.1/a.png", "https://0x7f000001/a.png", "https://[::1]/a.png",
                                "https://localhost/a.png", "https://images.local/a.png", "https://a..example.com/a.png",
                                "https://cdn.example.com./a.png", "https://cdn.example.com/a?size=1",
                                "https://cdn.example.com/a#view", "https://cdn.example.com/%3fx", "https://cdn.example.com/%23x",
                                "https://cdn.example.com/%00", "https://cdn.example.com/%5C", "https://cdn.example.com/%zz",
                                "https://cdn.example.com/a\\b", "https://cdn.example.com/a b"}) {
        CHECK_MSG(!validateRemoteUrl(rejected, true), rejected);
    }
    std::string limit = "https://cdn.example.com/";
    limit.resize(kMaxUrlBytes, 'a');
    CHECK(validateRemoteUrl(limit).has_value());
    CHECK(!validateRemoteUrl(limit + 'a'));
    CHECK(isPublicIpv4({8, 8, 8, 8}));
    constexpr std::array<std::array<std::uint8_t, 4>, 8> nonPublicV4{{
        {127, 0, 0, 1}, {10, 0, 0, 1}, {169, 254, 169, 254}, {100, 64, 0, 1},
        {192, 0, 2, 1}, {172, 31, 255, 255}, {192, 168, 0, 1}, {239, 0, 0, 1},
    }};
    for (auto const& a : nonPublicV4) {
        CHECK(!isPublicIpv4(a));
    }
    CHECK(isPublicIpv6({0x26, 0x06, 0x47, 0x00}));
    CHECK(!isPublicIpv6({}));
    CHECK(!isPublicIpv6({0xfe, 0x80}));
    CHECK(!isPublicIpv6({0xfc, 0x00}));
    CHECK(!isPublicIpv6({0x20, 0x01, 0x0d, 0xb8}));
    CHECK(!isPublicIpv6({0x20, 0x02}));
    CHECK((!isPublicIpv6({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 127, 0, 0, 1})));
}

// Tiny 2x3 RGB fixtures: no external assets or codecs are used to produce bytes during L0.
constexpr std::string_view kR10Png = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAADCAIAAAA2iEnWAAAAFElEQVR4nGNU9m9hYGBgYgADKAUAEjUA/JZKsTUAAAAASUVORK5CYII=";
constexpr std::string_view kR10Jpeg =
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/"
    "2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAADAAIDASIAAhEBAxEB/8QAFQABAQ"
    "AAAAAAAAAAAAAAAAAAAAb/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFAEBAAAAAAAAAAAAAAAAAAAABf/EABQRAQAAAAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/AIcA8If/2Q==";

std::vector<std::uint8_t> r10ImageBytes(std::string_view base64) {
    auto bytes = base64DecodeBytes(base64);
    CHECK(bytes.has_value());
    return std::move(*bytes);
}

void testR10CoverImageCompleteDecodeAndBounds() {
    using namespace bedrockops::covers;
    struct Fixture { std::string_view base64, digest; ImageFormat format; };
    for (auto const& image : {Fixture{kR10Png, "205cad13d92b138f1152f3daa91323faa8855df1d1d4e98ca766665a8836f56f", ImageFormat::Png},
                              Fixture{kR10Jpeg, "2c834a46be6b9d8e7746f7d46b123ecccb8496c9816a3c19873467e75d2eeb18", ImageFormat::Jpeg}}) {
        auto bytes = r10ImageBytes(image.base64);
        auto const info = validateImage(bytes);
        CHECK(info.has_value());
        CHECK_EQ(info->format, image.format);
        CHECK_EQ(info->width, std::uint32_t{2});
        CHECK_EQ(info->height, std::uint32_t{3});
        CHECK_EQ(info->sha256, image.digest);
        bytes.push_back(0);
        CHECK(!validateImage(bytes)); // No trailing opaque payload.
        bytes.resize(bytes.size() - 2);
        CHECK(!validateImage(bytes)); // Truncated framing.
    }
    for (auto const* invalid : {
        // 4001 x 4000 IHDR, with a correct CRC for the dimensions (above the decoded-pixel limit).
        "iVBORw0KGgoAAAANSUhEUgAAD6EAAA+gCAIAAACO3x9rAAAAFElEQVR4nGNU9m9hYGBgYgADKAUAEjUA/JZKsTUAAAAASUVORK5CYII=",
        // Complete outer PNG framing, but corrupt IDAT data; a header check alone is insufficient.
        "iVBORw0KGgoAAAANSUhEUgAAAAIAAAADCAIAAAA2iEnWAAAADUlEQVRub3QgemxpYiBkYXRhGS8RbwAAAABJRU5ErkJggg==",
        // Animation control chunk with correct framing/CRC.
        "iVBORw0KGgoAAAANSUhEUgAAAAIAAAADCAIAAAA2iEnWAAAACGFjVEwAAAACAAAAAPONk3AAAAAUSURBVHicY1T2b2FgYGBiAAMoBQASNQD8lkqxNQAAAABJRU5ErkJggg==",
        "R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7" // GIF is not an accepted format.
    }) CHECK(!validateImage(r10ImageBytes(invalid)));
    auto tooBig = r10ImageBytes(kR10Png);
    tooBig.resize(kMaxImageBytes + 1);
    CHECK(!validateImage(tooBig));
}

void testR10LocalCoverImportExactContentAddressedPath() {
    TempDirGuard temp("r10-cover-import");
    auto const inbox = temp.path() / "map_covers";
    CHECK(std::filesystem::create_directory(inbox));
    auto const bytes = r10ImageBytes(kR10Png);
    std::string_view const payload(reinterpret_cast<char const*>(bytes.data()), bytes.size());
    writeR10Bytes(inbox / "Cover.PNG", payload);
    auto const imported = map_covers::importFile(temp.path(), "Cover.PNG");
    CHECK(imported.has_value());
    CHECK_EQ(*imported, "205cad13d92b138f1152f3daa91323faa8855df1d1d4e98ca766665a8836f56f");
    auto const objects = temp.path() / "map_cover_objects";
    auto const path = objects / *imported;
    CHECK(std::filesystem::is_regular_file(path));
    CHECK_EQ(readR10Bytes(path), payload);
    CHECK_EQ(readR10Bytes(inbox / "Cover.PNG"), payload);
    CHECK_EQ(map_covers::readImported(temp.path(), *imported), std::optional{bytes});
    auto const timestamp = std::filesystem::last_write_time(path);
    CHECK_EQ(map_covers::importFile(temp.path(), "Cover.PNG"), imported);
    CHECK_EQ(std::filesystem::last_write_time(path), timestamp);
    std::vector<std::filesystem::path> files;
    for (auto const& entry : std::filesystem::directory_iterator(objects)) files.push_back(entry.path().filename());
    CHECK_EQ(files, std::vector<std::filesystem::path>{path.filename()});
    for (auto const* name : {"../Cover.PNG", "sub/Cover.PNG", "CON.png", "foo.png:stream", "a..png", "https://cdn.example.com/x.png"}) {
        CHECK(!map_covers::validImportFilename(name));
        CHECK(!map_covers::importFile(temp.path(), name));
    }
    writeR10Bytes(inbox / "wrong.jpg", payload);
    CHECK(!map_covers::importFile(temp.path(), "wrong.jpg"));
    writeR10Bytes(inbox / "big.png", std::string(bedrockops::covers::kMaxImageBytes + 1, '\0'));
    CHECK(!map_covers::importFile(temp.path(), "big.png"));
    std::filesystem::create_hard_link(inbox / "Cover.PNG", inbox / "linked.png");
    CHECK(!map_covers::importFile(temp.path(), "linked.png"));
    CHECK(!map_covers::readImported(temp.path(), "../Cover.PNG"));
    // Same filename and valid signature but changed bytes must not reach a transfer.
    auto tampered = std::string(payload);
    tampered.back() ^= 1;
    writeR10Bytes(path, tampered);
    CHECK(!map_covers::readImported(temp.path(), *imported));
    CHECK_EQ(readR10Bytes(path), tampered);
}

void testR10MapProtocolBoundedProjectionAuthorizesOnlyLocal() {
    using namespace net;
    CHECK_EQ(static_cast<std::uint8_t>(RoomActionType::QueryMapPresentation), std::uint8_t{17});
    CHECK_EQ(static_cast<std::uint8_t>(RoomActionType::RequestLocalCover), std::uint8_t{18});
    CHECK_EQ(static_cast<std::uint8_t>(RoomSyncKind::MapPresentation), std::uint8_t{7});
    CHECK_EQ(static_cast<std::uint8_t>(RoomSyncKind::LocalCoverChunk), std::uint8_t{8});
    for (std::uint8_t i = 0; i <= 18; ++i) CHECK(isValidRoomAction(i));
    for (std::uint8_t i = 0; i <= 9; ++i) CHECK(isValidRoomSync(i));
    CHECK_EQ(static_cast<std::uint8_t>(RoomSyncKind::CombatFeedback), std::uint8_t{9});
    CHECK(isValidRoomAction(20) && !isValidRoomAction(21) && !isValidRoomSync(10) && !isValidRoomSync(255));
    for (auto const scope : {MapPresentationScope::Template, MapPresentationScope::Room, MapPresentationScope::Admin}) {
        CHECK_EQ(parseMapPresentationScope(mapPresentationScopeName(scope)), std::optional{scope});
    }
    CHECK(!parseMapPresentationScope("history"));
    CHECK(isMapIdentity(std::string(kMapIdentityBytes, 'a')));
    CHECK(!isMapIdentity(std::string(kMapIdentityBytes + 1, 'a')) && !isMapIdentity("a\nb"));
    CHECK(isCoverRequestId("123:4-5") && isCoverRequestId(std::string(80, '0')));
    CHECK(!isCoverRequestId(std::string(81, '0')) && !isCoverRequestId("http://x"));
    CHECK(parseCoverAction(R"({"scope":"template","requestId":"10:1","ids":["arena"]})").is_object());
    CHECK(parseCoverAction(R"({"ids":["unfinished]})").is_null());
    CHECK(parseCoverAction(R"({"ids":["a\"[]{}"]})").is_object());
    CHECK(parseCoverAction(R"({"ids":[{"inner":[1]}]})").is_null());
    CHECK(parseCoverAction(R"([1,2])").is_null());

    std::string const digest(64, 'a');
    std::string const url = "https://cdn.example.com/external.png";
    Json input{{"description", " map "}, {"revision", 7u}, {"ignored", "not sent"},
               {"cover", {{"source", "remote"}, {"url", url}, {"sha256", digest}, {"revision", 4u}, {"bytes", "not sent"}}}};
    auto const remote = boundedMapPresentation(input);
    CHECK_EQ(remote.at("cover").at("source"), "remote");
    CHECK_EQ(remote.at("cover").at("url"), url);
    CHECK_EQ(remote.at("cover").at("sha256"), digest);
    CHECK(localCoverHash(input).empty() && localCoverHash(remote).empty()); // A remote digest is never a server transfer grant.
    CHECK(!remote.contains("ignored") && !remote.at("cover").contains("bytes"));
    input["cover"]["source"] = "local";
    auto const local = boundedMapPresentation(input);
    CHECK_EQ(localCoverHash(local), digest);
    CHECK_EQ(local.at("cover").at("url"), "");
    CHECK_EQ(local.at("revision"), 7u);
    CHECK_EQ(local.at("cover").at("revision"), 4u);
    input["description"] = std::string(kMapDescriptionBytes + 1, 'd');
    input["cover"]["sha256"] = std::string(64, 'A');
    auto const invalid = boundedMapPresentation(input);
    CHECK_EQ(invalid.at("description"), "");
    CHECK_EQ(invalid.at("cover").at("source"), "none");
    CHECK(localCoverHash(invalid).empty());
}

void testR10LocalCoverChunkSessionOrderingAndBounds() {
    using namespace net;
    std::vector<std::uint8_t> bytes(kLocalChunkBytes + 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i % 251);
    auto const split = std::span<std::uint8_t const>(bytes);
    auto const first = encodeLocalCoverChunk(split.first(kLocalChunkBytes));
    auto const tail = encodeLocalCoverChunk(split.last(2));
    CHECK(!first.empty() && first.size() < kLocalChunkPacketBytes);
    CHECK_EQ(first, base64EncodeBytes((std::vector<std::uint8_t>{split.begin(), split.begin() + kLocalChunkBytes})));
    CHECK(encodeLocalCoverChunk(split).empty());
    CHECK(encodeLocalCoverChunk({}).empty());
    LocalCoverAssembler connection, otherConnection;
    CHECK_EQ(connection.append(0, 0, first), LocalChunkResult::Invalid);
    CHECK_EQ(connection.append(0, kLocalCoverBytes + 1, first), LocalChunkResult::Invalid);
    CHECK_EQ(connection.append(kLocalChunkBytes, bytes.size(), tail), LocalChunkResult::Invalid);
    CHECK_EQ(connection.append(0, bytes.size(), first), LocalChunkResult::Partial);
    CHECK(connection.take().empty());
    CHECK_EQ(connection.append(0, bytes.size(), first), LocalChunkResult::Invalid); // Duplicate.
    CHECK_EQ(connection.append(kLocalChunkBytes, bytes.size() - 1, tail), LocalChunkResult::Invalid); // Conflicting total.
    CHECK_EQ(connection.append(kLocalChunkBytes, bytes.size(), tail.substr(1)), LocalChunkResult::Invalid);
    auto dirtyTail = tail;
    dirtyTail[2] = '/'; // Nonzero padding bits in the final two-byte group.
    CHECK_EQ(connection.append(kLocalChunkBytes, bytes.size(), dirtyTail), LocalChunkResult::Invalid);
    CHECK_EQ(otherConnection.append(kLocalChunkBytes, bytes.size(), tail), LocalChunkResult::Invalid);
    CHECK_EQ(connection.append(kLocalChunkBytes, bytes.size(), tail), LocalChunkResult::Complete);
    CHECK_EQ(connection.take(), bytes);
    CHECK(connection.take().empty());
    CHECK_EQ(connection.append(kLocalChunkBytes, bytes.size(), tail), LocalChunkResult::Invalid); // New transfer cannot reuse old bytes.
    CHECK_EQ(connection.append(0, 1, "AB=="), LocalChunkResult::Invalid);
    CHECK_EQ(connection.append(0, 1, "AA=="), LocalChunkResult::Complete);
    CHECK_EQ(connection.take(), std::vector<std::uint8_t>{0});
    CHECK_EQ(otherConnection.append(0, kLocalCoverBytes, first), LocalChunkResult::Partial);
    CHECK(otherConnection.take().empty());
}
