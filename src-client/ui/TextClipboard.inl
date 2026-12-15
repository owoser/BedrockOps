// Included only by ClientUiHost.cpp. Never read from render, focus, or availability checks.
HWND foregroundInputWindow() {
    auto const window = GetForegroundWindow();
    DWORD pid = 0;
    return window && GetWindowThreadProcessId(window, &pid) && pid == GetCurrentProcessId() ? window : nullptr;
}

std::optional<std::string> readInputClipboard() {
    constexpr std::size_t maxUnits = 64 * 1024;
    auto const window = foregroundInputWindow();
    if (!window || !OpenClipboard(window)) return std::nullopt;
    struct Close { ~Close() { CloseClipboard(); } } close;
    auto const handle = GetClipboardData(CF_UNICODETEXT);
    if (!handle) return std::nullopt;
    auto const size = GlobalSize(handle) / sizeof(wchar_t);
    if (!size || size > maxUnits) return std::nullopt;
    auto const* data = static_cast<wchar_t const*>(GlobalLock(handle));
    if (!data) return std::nullopt;
    struct Unlock { HGLOBAL handle; ~Unlock() { GlobalUnlock(handle); } } unlock{handle};
    auto const* end = std::find(data, data + size, L'\0');
    auto const units = static_cast<int>(end - data);
    if (end == data + size || !units) return std::nullopt;
    auto const bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, units, nullptr, 0, nullptr, nullptr);
    if (!bytes) return std::nullopt;
    std::string text(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, units, text.data(), bytes, nullptr, nullptr) != bytes)
        return std::nullopt;
    return text;
}

bool writeInputClipboard(std::string_view text) {
    if (text.empty()) return false;
    auto const window = foregroundInputWindow();
    if (!window) return false;
    auto const bytes = static_cast<int>(text.size());
    auto const units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    if (!units) return false;
    auto const memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<std::size_t>(units) + 1) * sizeof(wchar_t));
    if (!memory) return false;
    auto* data = static_cast<wchar_t*>(GlobalLock(memory));
    bool const encoded = data && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, data, units) == units;
    if (data) {
        if (encoded) data[units] = L'\0';
        GlobalUnlock(memory);
    }
    bool copied = false;
    if (encoded && OpenClipboard(window)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        CloseClipboard();
    }
    if (!copied) GlobalFree(memory);
    return copied;
}
