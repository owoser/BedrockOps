// Included at the end of ClientUiHost::Impl. View-local state only.
    std::array<weapon_picker::Filter, 2> weaponFilters{};
    int roomModeFilter = 0, roomStageFilter = 0, roomAccessFilter = 0, roomSeatsFilter = 0;
    bool roomSpectateFilter = false;
    int roomListColumns = 1; // Scroll offsets count grid rows, not individual cards.
    int shopOwnershipFilter = 0, shopPriceOrder = 0, shopCurrencyFilter = 0;
    std::string supplyAssetFilter, supplyKindFilter;

    void drawWaitingMapBanner(UiRenderer&, Rect, Json const& waiting);
    void resetRoomFilters();
    void resetPlayView();
