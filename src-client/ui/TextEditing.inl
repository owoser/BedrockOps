    void focus(Input in, Rect r) {
        if (focused != in || inputScreen != screen || inputDialog != dialog) {
            blur();
            focused = in;
            inputScreen = screen;
            inputDialog = dialog;
            editSecret = secretInput(in);
            edit.place(inputValue(in), inputValue(in).size());
        }
        keyboardRect = r;
        doKeyboard = !hasKeyboard;
        inputAt = ClientClock::now();
    }
    bool editingInput() const {
        return focused != Input::None && inputScreen == screen && inputDialog == dialog &&
               !tab && !settlementVisible() && dropdown.id.empty() && !mapCoverOpen && !coverConsentOpen &&
               ((focused != Input::TeamRed && focused != Input::TeamBlue && focused != Input::GuardColor) ||
                (screen == Screen::AdminPanel && adminTab == AdminTab::Rooms && editingAppearance));
    }
    void inputChanged() {
        inputAt = ClientClock::now();
        if (focused == Input::Search || focused == Input::WeaponSearch || focused == Input::AdminSearch) listOffset = 0;
        if (focused == Input::CreateSearch) createMapOffset = 0;
        if (focused == Input::LoadoutName) gunsDirty = true;
        if (focused == Input::HostPassword) hostDirty = true;
        if (focused == Input::CoverUrl) coverInputChanged(focused);
    }
    void insertInput(std::string_view input, bool paste = false) {
        auto policy = inputPolicy(focused);
        policy.trimPaste = focused == Input::CoverUrl && coverDraft.mode == CoverDraftMode::Remote;
        auto const result = edit.insert(inputValue(focused), input, policy, paste);
        if (result == EditResult::Changed) inputChanged();
        else if (result == EditResult::Rejected && paste)
            notify(policy.trimPaste ? "未粘贴：直链不能含换行或控制字符，且最多 2048 字节。"
                                    : "未粘贴：内容不符合输入框的字符或长度限制。");
        inputAt = ClientClock::now();
    }
    void pasteInput() {
        if (!modalInput() || !editingInput() || !viewportIsCurrent()) return;
        if (auto const text = readInputClipboard()) insertInput(*text, true);
        else notify("没有可粘贴的文本，或无法读取剪贴板。");
    }
    bool controlDown() const {
        // Right Alt can act as AltGr on international layouts; it is not a Ctrl shortcut.
        return (GetKeyState(VK_RMENU) & 0x8000) == 0 &&
            ((GetKeyState(VK_CONTROL) & 0x8000) != 0 || suppressedKeys[VK_CONTROL] ||
             suppressedKeys[VK_LCONTROL] || suppressedKeys[VK_RCONTROL]);
    }
    bool editKey(int code, bool repeat) {
        if (!editingInput()) return false;
        bool const extend = (GetKeyState(VK_SHIFT) & 0x8000) != 0 || suppressedKeys[VK_SHIFT] ||
                            suppressedKeys[VK_LSHIFT] || suppressedKeys[VK_RSHIFT];
        auto& value = inputValue(focused);
        switch (code) {
        case VK_LEFT: edit.move(value, TextMove::Left, extend); break;
        case VK_RIGHT: edit.move(value, TextMove::Right, extend); break;
        case VK_HOME: edit.move(value, TextMove::Home, extend); break;
        case VK_END: edit.move(value, TextMove::End, extend); break;
        case VK_BACK:
            if (edit.erase(value, controlDown() ? TextDelete::All : TextDelete::Back)) inputChanged();
            break;
        case VK_DELETE:
            if (edit.erase(value, TextDelete::Forward)) inputChanged();
            break;
        default:
            if (!controlDown()) return false;
            if (!repeat) switch (code) {
            case 'A': edit.selectAll(value); break;
            case 'V': pasteInput(); break;
            case 'C':
            case 'X':
                if (copyOrCut(edit, value, editSecret, code == 'X', writeInputClipboard)) inputChanged();
                break;
            }
            break;
        }
        inputAt = ClientClock::now();
        return true;
    }
    bool textInput(void const* scene, std::string_view input) {
        std::lock_guard lock(mutex);
        if (!modalInput()) return false;
        if (!hasKeyboard || !editingInput() || !foregroundInputWindow() || !viewportIsCurrent()) return true;
        if (!scene) return true;
        if (!inputScene) inputScene = scene;
        if (inputScene != scene) return true;
        // KeyInput owns shortcuts (including clipboard) and erasure. Native text is only insertion;
        // ignore Ctrl-generated echo/control characters, never treat them as another command.
        if (controlDown()) return true;
        insertInput(input);
        return true;
    }
