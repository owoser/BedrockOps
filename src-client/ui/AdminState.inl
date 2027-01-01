// Included at the end of ClientUiHost::Impl; the host owns input and modal dispatch.
    struct AdminProductKey {
        std::string type, id, sku;
        [[nodiscard]] bool operator==(AdminProductKey const&) const = default;
        [[nodiscard]] bool valid() const { return !type.empty() && !id.empty(); }
    };
    enum class AdminStockFilter { All, Listed, Unlisted, Archived };
    enum class AdminStockPane { Catalog, Tools, CompactDetail };

    AdminStockFilter adminStockFilter = AdminStockFilter::All;
    AdminStockPane adminStockPane = AdminStockPane::Catalog;
    AdminProductKey adminSelectedProduct;
    int adminArmoryCategory = 0, adminDetailOffset = 0, adminDetailLimit = 0;
    std::array<int, 5> adminTabOffsets{};
    Rect adminDetailBounds{};
    std::string adminPrice, adminEditCurrency, adminRequestId, adminConfirmNote;
    Json adminProductDraft;
    std::string roomRulesTemplate;
    Json originalRules, draftRules;
    ClientClock::time_point adminRequestDeadline{};

    bool editingAppearance = false, pickingGuardColor = false;
    void drawGuardPalette(UiRenderer&, Rect, bool editable);
    AppearanceSettings appearanceDraft;
    std::string teamRed, teamBlue, appearanceRequest;
    std::uint64_t appearanceRevision = 0, appearanceEpoch = 0;
    void openAppearance();
    void drawAppearance(UiRenderer&, Rect, ClientSnapshot const&, bool allowed);
    void saveAppearance();

    bool editingBotSettings = false, botSettingsRuntimePane = false;
    BotSettings botSettingsDraft;
    std::string botSettingsRequestId, botNavigationRequestId, botNavigationTemplateId;
    std::uint64_t botSettingsRevision = 0, botSettingsEpoch = 0;
    Json botNavigationView;
    ClientClock::time_point botNavigationDeadline{};
    void resetBotSettings();
    void openBotSettings();
    void drawBotSettings(UiRenderer&, Rect, ClientSnapshot const&, bool allowed);
    void saveBotSettings();
    void requestBotNavigation(std::string_view action, std::string const& templateId);

    bool editingReserve = false;
    int reserveDraftPrimary = 6, reserveDraftSecondary = 3;
    int reserveDraftThrowables = 2, reserveDraftHeavy = 1;
    bool reserveAllowThrowables = true, reserveAllowHeavy = true;
    bool reserveThrowableRespawn = true, reserveHeavyRespawn = true;
    bool reserveThrowableKill = false, reserveHeavyKill = false;
    std::string reserveRequest;
    std::uint64_t reserveRevision = 0, reserveEpoch = 0;
    void openReserve();
    void drawReserve(UiRenderer&, Rect, ClientSnapshot const&, bool allowed);
    void saveReserve();

    bool editingAfkSettings = false;
    AfkSettings afkSettingsDraft;
    std::string afkSettingsRequestId;
    std::uint64_t afkSettingsRevision = 0, afkSettingsEpoch = 0;
    void resetAfkSettings();
    void openAfkSettings();
    void drawAfkSettings(UiRenderer&, Rect, ClientSnapshot const&, bool allowed);
    void saveAfkSettings();

    void resetAdminPage();
    bool scrollAdminDetails(Point, int);
    void adminCatalog(UiRenderer&, Rect, ClientSnapshot const&, bool);
    void adminProductDetails(UiRenderer&, Rect, Json const&, std::string const&, bool);
    void drawAdminProduct(UiRenderer&, ClientSnapshot const&);
    [[nodiscard]] static AdminProductKey adminProductKey(Json const&);
    [[nodiscard]] static Json const& findAdminProduct(Json const&, AdminProductKey const&);
    [[nodiscard]] static Json adminProductAction(Json const&, std::string const&, std::string_view);
    [[nodiscard]] bool canActOnAdminProduct(Json const&, ClientSnapshot const&) const;
    void submitAdminProduct(Json);
    void confirmAdminAction();

    enum class CoverDraftMode { Remote, Local, Remove };
    struct AdminCoverDraft {
        std::string id, originalDescription, originalUrl;
        std::uint64_t epoch = 0, revision = 0;
        Json original;
        CoverDraftMode mode = CoverDraftMode::Remote;
        bool loaded = false, stale = false, awaitingSnapshot = false, previewShown = false;
        int galleryOffset = 0, galleryLimit = 0;
        std::string previewInput, previewUrl, requestId, note;
        std::uint64_t previewRevision = 0;
        ClientClock::time_point previewDeadline{}, requestDeadline{};
        Color noteTint = Muted;
    } coverDraft;
    // These fields are bound by the host's input bridge only while the editor owns focus.
    std::string coverUrl, coverDescription;

    [[nodiscard]] bool coverEditorAuthorized(ClientSnapshot const&) const;
    void resetAdminCoverEditor();
    void openAdminCoverEditor(std::string const&);
    void coverInputChanged(Input);
    void startAdminCoverPreview();
    void submitAdminCover();
