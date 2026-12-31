void testR13NewCommerceCategoryMappingAndGates() {
    using namespace gamemod_tacz;

    CHECK_EQ(toString(ArmoryCategory::Heavy), std::string_view{"rpg"});
    CHECK_EQ(toString(ArmoryCategory::Throwable), std::string_view{"throwable"});
    CHECK_EQ(nlohmann::json(economy::ShopCategory::Heavy).get<std::string>(), "heavy");
    CHECK_EQ(nlohmann::json(economy::ShopCategory::Throwable).get<std::string>(), "throwable");
    CHECK_EQ(nlohmann::json(armory_access::shopCategoryName(ArmoryCategory::Heavy)).get<economy::ShopCategory>(),
             economy::ShopCategory::Heavy);
    CHECK_EQ(nlohmann::json(armory_access::shopCategoryName(ArmoryCategory::Throwable)).get<economy::ShopCategory>(),
             economy::ShopCategory::Throwable);
    CHECK_EQ(nlohmann::json("heavy").get<economy::ShopCategory>(), economy::ShopCategory::Heavy);
    CHECK_EQ(nlohmann::json("throwable").get<economy::ShopCategory>(), economy::ShopCategory::Throwable);
    bool rejectedRpgShopCategory = false;
    try { (void)nlohmann::json("rpg").get<economy::ShopCategory>(); }
    catch (std::exception const&) { rejectedRpgShopCategory = true; }
    CHECK(rejectedRpgShopCategory);

    constexpr std::array<std::pair<std::string_view, std::string_view>, 4> btNames{{
        {"throwable:m67_frag", "M67 破片手雷"},
        {"throwable:m18_smoke", "M18 烟雾弹"},
        {"throwable:m84_flash", "M84 闪光弹"},
        {"throwable:molotov", "燃烧瓶"},
    }};
    for (auto const& [identity, defaultName] : btNames) {
        CHECK_EQ(throwable_defaults::displayNameFor(identity, ""), defaultName);
        CHECK_EQ(throwable_defaults::displayNameFor(identity, identity), defaultName);
        CHECK_EQ(throwable_defaults::displayNameFor(identity, defaultName), defaultName);
        CHECK_EQ(throwable_defaults::displayNameFor(identity, "M自定义名称"), "M自定义名称");
    }

    ArmoryItem rpg{};
    rpg.id = "rpg7";
    rpg.category = ArmoryCategory::Heavy;
    rpg.taczEntityId = "tacz:rpg7";

    ArmoryItem throwable{};
    throwable.id = "m67-frag";
    throwable.category = ArmoryCategory::Throwable;
    throwable.taczEntityId = "bedrock_throw:m67_frag";

    std::vector<ArmoryItem> const armoryRows{rpg, throwable};
    auto const resolve = [&](std::string_view id) { return resolveShopTaczEntityId(id, armoryRows); };
    auto const makeProduct = [](economy::ShopCategory category, std::string sku, std::string itemId) {
        economy::ShopItem item{};
        item.skuId = std::move(sku);
        item.category = category;
        item.itemId = std::move(itemId);
        item.displayName = item.skuId;
        return item;
    };
    auto const heavyProduct = makeProduct(economy::ShopCategory::Heavy, "r13-heavy-rpg7", rpg.id);
    auto const throwableProduct = makeProduct(economy::ShopCategory::Throwable, "r13-throwable-m67", throwable.id);
    CHECK(armory_access::productMatchesIdentity(heavyProduct, rpg, resolve));
    CHECK(armory_access::productMatchesIdentity(throwableProduct, throwable, resolve));

    for (auto category : {economy::ShopCategory::Primary, economy::ShopCategory::Secondary,
                          economy::ShopCategory::Tactical}) {
        auto wrongCategory = throwableProduct;
        wrongCategory.category = category;
        CHECK(!armory_access::productMatchesIdentity(wrongCategory, throwable, resolve));
    }
    auto wrongRpgCategory = heavyProduct;
    wrongRpgCategory.category = economy::ShopCategory::Primary;
    CHECK(!armory_access::productMatchesIdentity(wrongRpgCategory, rpg, resolve));
}

void testR13HeavyThrowableCatalogPricingReloadAndArchive() {
    using namespace gamemod_tacz;
    using economy::CurrencyType;
    using economy::ShopCategory;

    EconomyFixture fixture;
    auto& service = fixture.service;
    auto draftCatalog = service.getCatalog();
    economy::ShopItem rpg{};
    rpg.skuId = "r13-heavy-rpg7";
    rpg.category = ShopCategory::Heavy;
    rpg.itemId = "rpg7";
    rpg.displayName = "RPG7";
    rpg.price = 0;
    rpg.enabled = false;
    economy::ShopItem throwable{};
    throwable.skuId = "r13-throwable-m67";
    throwable.category = ShopCategory::Throwable;
    throwable.itemId = "m67-frag";
    throwable.displayName = "M67";
    throwable.price = 0;
    throwable.enabled = false;
    draftCatalog.items.push_back(rpg);
    draftCatalog.items.push_back(throwable);
    std::string error;
    CHECK_MSG(service.replaceShopCatalog(draftCatalog, service.getCatalog().catalogHash, &error), error);

    auto priced = service.getCatalog();
    auto* rpgSku = const_cast<economy::ShopItem*>(priced.findItem(rpg.skuId));
    auto* throwableSku = const_cast<economy::ShopItem*>(priced.findItem(throwable.skuId));
    CHECK(rpgSku != nullptr);
    CHECK(throwableSku != nullptr);
    rpgSku->price = 450;
    rpgSku->currency = CurrencyType::ArenaCoins;
    rpgSku->enabled = true;
    throwableSku->price = 35;
    throwableSku->currency = CurrencyType::KillPoints;
    throwableSku->enabled = true;
    CHECK_MSG(service.replaceShopCatalog(priced, service.getCatalog().catalogHash, &error), error);

    CHECK(service.grantCurrency("r13-rpg-buyer", CurrencyType::ArenaCoins, 900, "rpg-coins", "test"));
    CHECK(service.grantCurrency("r13-throw-buyer", CurrencyType::KillPoints, 70, "throw-points", "test"));
    auto rpgPurchase = quote(service.getCatalog(), "r13-rpg-buyer", "rpg-once", rpg.skuId);
    auto throwablePurchase = quote(service.getCatalog(), "r13-throw-buyer", "throw-once", throwable.skuId);
    CHECK_EQ(rpgPurchase.expectedCurrency, CurrencyType::ArenaCoins);
    CHECK_EQ(throwablePurchase.expectedCurrency, CurrencyType::KillPoints);
    CHECK_EQ(service.executePurchase(rpgPurchase), economy::PurchaseResult::Success);
    CHECK_EQ(service.executePurchase(rpgPurchase), economy::PurchaseResult::AlreadyProcessedIdempotent);
    CHECK_EQ(service.executePurchase(throwablePurchase), economy::PurchaseResult::Success);
    CHECK_EQ(service.executePurchase(throwablePurchase), economy::PurchaseResult::AlreadyProcessedIdempotent);
    auto rpgNewNonce = rpgPurchase;
    rpgNewNonce.txNonce = "rpg-new-nonce";
    CHECK_EQ(service.executePurchase(rpgNewNonce), economy::PurchaseResult::AlreadyOwned);
    auto throwableNewNonce = throwablePurchase;
    throwableNewNonce.txNonce = "throw-new-nonce";
    CHECK_EQ(service.executePurchase(throwableNewNonce), economy::PurchaseResult::AlreadyOwned);
    auto const rpgBuyerAfterPurchase = fixture.snapshot("r13-rpg-buyer");
    auto const throwableBuyerAfterPurchase = fixture.snapshot("r13-throw-buyer");
    CHECK_EQ(rpgBuyerAfterPurchase.at("wallet").at("arenaCoins").get<std::int64_t>(), 450);
    CHECK_EQ(throwableBuyerAfterPurchase.at("wallet").at("killPoints").get<std::int64_t>(), 35);

    auto rpgRow = ArmoryItem{};
    rpgRow.id = "rpg7";
    rpgRow.category = ArmoryCategory::Heavy;
    rpgRow.taczEntityId = "tacz:rpg7";
    auto throwableRow = ArmoryItem{};
    throwableRow.id = "m67-frag";
    throwableRow.category = ArmoryCategory::Throwable;
    throwableRow.taczEntityId = "bedrock_throw:m67_frag";
    auto const resolveEntity = [](std::string_view id) {
        static const std::vector<ArmoryItem> rows = [] {
            auto heavy = ArmoryItem{};
            heavy.id = "rpg7";
            heavy.category = ArmoryCategory::Heavy;
            heavy.taczEntityId = "tacz:rpg7";
            auto throwable = ArmoryItem{};
            throwable.id = "m67-frag";
            throwable.category = ArmoryCategory::Throwable;
            throwable.taczEntityId = "bedrock_throw:m67_frag";
            return std::vector<ArmoryItem>{std::move(heavy), std::move(throwable)};
        }();
        return resolveShopTaczEntityId(id, rows);
    };
    auto const activeCatalog = service.getCatalog();
    CHECK(armory_access::resolveProduct(activeCatalog, rpgRow, resolveEntity) != nullptr);
    CHECK(armory_access::resolveProduct(activeCatalog, throwableRow, resolveEntity) != nullptr);
    auto const categoryKeys = service.exportCatalogSnapshot().at("categoryKeys");
    CHECK_EQ(categoryKeys.at("heavy"), "ui.shop.category.heavy");
    CHECK_EQ(categoryKeys.at("throwable"), "ui.shop.category.throwable");
    CHECK(!categoryKeys.contains("rpg"));
    auto wrongCategory = activeCatalog;
    for (auto& item : wrongCategory.items) if (item.skuId == throwable.skuId) item.category = ShopCategory::Tactical;
    CHECK(armory_access::resolveProduct(wrongCategory, throwableRow, resolveEntity) == nullptr);

    auto changedOnDisk = economy::catalog_file::load(fixture.shopPath);
    auto revised = changedOnDisk.catalog;
    auto* reloadedSku = const_cast<economy::ShopItem*>(revised.findItem(throwable.skuId));
    CHECK(reloadedSku != nullptr);
    reloadedSku->price = 42;
    CHECK(economy::catalog_file::save(fixture.shopPath, changedOnDisk, revised).catalog.items.size() == revised.items.size());
    CHECK_MSG(service.reloadCatalog(&error), error);
    auto const reloaded = service.getCatalog();
    CHECK_EQ(reloaded.findItem(throwable.skuId)->price, 42);
    CHECK_EQ(reloaded.findItem(throwable.skuId)->currency, CurrencyType::KillPoints);

    auto listed = reloaded;
    auto* listedRpg = const_cast<economy::ShopItem*>(listed.findItem(rpg.skuId));
    auto* listedThrowable = const_cast<economy::ShopItem*>(listed.findItem(throwable.skuId));
    CHECK(listedRpg != nullptr);
    CHECK(listedThrowable != nullptr);
    listedRpg->enabled = false;
    listedThrowable->enabled = false;
    CHECK_MSG(service.replaceShopCatalog(listed, reloaded.catalogHash, &error), error);
    auto archived = service.getCatalog();
    auto* archivedRpg = const_cast<economy::ShopItem*>(archived.findItem(rpg.skuId));
    auto* archivedThrowable = const_cast<economy::ShopItem*>(archived.findItem(throwable.skuId));
    CHECK(archivedRpg != nullptr);
    CHECK(archivedThrowable != nullptr);
    archivedRpg->archived = true;
    archivedThrowable->archived = true;
    CHECK_MSG(service.replaceShopCatalog(archived, service.getCatalog().catalogHash, &error), error);
    auto archivedPurchase = rpgPurchase;
    archivedPurchase.txNonce = "rpg-after-archive";
    CHECK_EQ(service.executePurchase(archivedPurchase), economy::PurchaseResult::Disabled);
    auto archivedThrowablePurchase = throwablePurchase;
    archivedThrowablePurchase.txNonce = "throw-after-archive";
    CHECK_EQ(service.executePurchase(archivedThrowablePurchase), economy::PurchaseResult::Disabled);
    auto const archivedRpgBuyer = fixture.snapshot("r13-rpg-buyer");
    auto const archivedThrowableBuyer = fixture.snapshot("r13-throw-buyer");
    CHECK_EQ(archivedRpgBuyer.at("wallet").at("arenaCoins").get<std::int64_t>(), 450);
    CHECK_EQ(archivedThrowableBuyer.at("wallet").at("killPoints").get<std::int64_t>(), 35);

    auto restored = service.getCatalog();
    auto* restoredRpg = const_cast<economy::ShopItem*>(restored.findItem(rpg.skuId));
    auto* restoredThrowable = const_cast<economy::ShopItem*>(restored.findItem(throwable.skuId));
    CHECK(restoredRpg != nullptr);
    CHECK(restoredThrowable != nullptr);
    restoredRpg->archived = false;
    restoredThrowable->archived = false;
    CHECK_MSG(service.replaceShopCatalog(restored, service.getCatalog().catalogHash, &error), error);
    auto const restoredCatalog = service.getCatalog();
    auto const* restoredDraft = restoredCatalog.findItem(rpg.skuId);
    auto const* restoredThrowableDraft = restoredCatalog.findItem(throwable.skuId);
    CHECK(restoredDraft != nullptr);
    CHECK(restoredThrowableDraft != nullptr);
    CHECK(!restoredDraft->enabled);
    CHECK(!restoredDraft->archived);
    CHECK_EQ(restoredDraft->currency, CurrencyType::ArenaCoins);
    CHECK_EQ(restoredDraft->price, 450);
    CHECK(!restoredThrowableDraft->enabled);
    CHECK(!restoredThrowableDraft->archived);
    CHECK_EQ(restoredThrowableDraft->currency, CurrencyType::KillPoints);
    CHECK_EQ(restoredThrowableDraft->price, 42);
}
