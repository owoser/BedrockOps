// Included inside ClientUiHost::Impl; owns only view-local state.
    int gunsmithStatsOffset = 0, gunsmithStatsLimit = 0;
    int expandedStatsOffset = 0, expandedStatsLimit = 0;
    Rect gunsmithStatsBounds{};
    bool statsSupplementExpanded = false, statsOnlyChanges = false;
    enum class GunPropertyLine { Data, Group, Notice };
    struct GunPropertyViewRow {
        GunPropertyLine kind;
        std::string_view title;
        std::size_t dataIndex = 0;
    };
    std::vector<GunPropertyViewRow> gunPropertyRows;
    bool gunPropertyRowsDirty = true;

    void drawExpandedGunStats(UiRenderer&, ClientSnapshot const&);
    void drawGunStats(UiRenderer&, Rect, std::string_view gunId, Attachments const&, bool expanded);
