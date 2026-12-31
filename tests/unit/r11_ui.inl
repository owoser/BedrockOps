namespace r11_ui {
using namespace gamemod_tacz::client::ui;
using namespace std::chrono_literals;

void unicodeSelectionAndPaste() {
    constexpr TextEditPolicy policy{16, 6};
    std::string text = "a中😀b";
    TextEdit edit;
    edit.move(text, TextMove::End, false);
    edit.move(text, TextMove::Left, false);
    edit.move(text, TextMove::Left, true);
    CHECK(edit.selected(text) == "😀");
    CHECK(edit.insert(text, "战役", policy, true) == EditResult::Changed);
    CHECK(text == "a中战役b");
    CHECK(edit.caret == std::string_view("a中战役").size());
    edit.move(text, TextMove::Home, true);
    CHECK(edit.selected(text) == "a中战役");
    edit.move(text, TextMove::Right, false);
    CHECK(edit.selected(text).empty());
    CHECK(edit.erase(text, TextDelete::Forward));
    CHECK(text == "a中战役");
    CHECK(edit.erase(text, TextDelete::Back));
    CHECK(text == "a中战");
    edit.move(text, TextMove::Home, false);
    CHECK(!edit.erase(text, TextDelete::Back));
    CHECK(edit.erase(text, TextDelete::All));
    CHECK(text.empty());
}

void pasteValidation() {
    constexpr TextEditPolicy digits{6, 6, EditAlphabet::Digits}, color{7, 7, EditAlphabet::HexColor}, pass{64, 64};
    TextEdit edit;
    std::string text = "123456";
    edit.selectAll(text);
    for (auto const bad : {"１２３", "12\n34", "12x34", "1234567", "12 34"}) {
        CHECK(edit.insert(text, bad, digits, true) == EditResult::Rejected);
        CHECK(edit.selected(text) == "123456");
        CHECK(text == "123456");
    }
    CHECK(edit.insert(text, "5", digits) == EditResult::Changed);
    CHECK(edit.insert(text, "8", digits) == EditResult::Changed);
    CHECK(text == "58");
    edit.selectAll(text);
    CHECK(edit.insert(text, "#12a3Bf", color, true) == EditResult::Changed);
    edit.selectAll(text);
    CHECK(edit.insert(text, "#12Z3Bf", color, true) == EditResult::Rejected);
    CHECK(edit.insert(text, "sec\r\nret", pass, true) == EditResult::Rejected);
    CHECK(edit.insert(text, "a\xE2\x80\xA8" "b", pass, true) == EditResult::Rejected);
    CHECK(edit.insert(text, "\xED\xA0\x80", pass, true) == EditResult::Rejected);
    CHECK(edit.insert(text, "中文密码🔒", pass, true) == EditResult::Changed);
    CHECK(text == "中文密码🔒");
    edit.selectAll(text);
    CHECK(edit.insert(text, std::string(65, 'x'), pass, true) == EditResult::Rejected);
    CHECK(edit.selected(text) == "中文密码🔒");
}

void longUrlTrimAndNoTruncation() {
    constexpr TextEditPolicy policy{2048, 2048, EditAlphabet::SingleLine, true};
    std::string url = "https://example.org/";
    url += std::string(2048 - url.size() - 4, 'x') + ".png";
    std::string draft = "https://example.org/old.png";
    TextEdit edit;
    edit.selectAll(draft);
    CHECK(edit.insert(draft, "\t　" + url + "\r\n ", policy, true) == EditResult::Changed);
    CHECK(draft == url);
    CHECK(edit.caret == url.size());
    edit.selectAll(draft);
    CHECK(edit.insert(draft, url + "x", policy, true) == EditResult::Rejected);
    CHECK(edit.insert(draft, "https://ex\nample.org/a.png", policy, true) == EditResult::Rejected);
    CHECK(edit.selected(draft) == url);
}

void noSecretClipboardWrites() {
    TextEdit edit;
    std::string text = "密😀码";
    edit.selectAll(text);
    int calls = 0;
    std::string copied;
    auto const write = [&](std::string_view selected) { ++calls; copied = selected; return true; };
    CHECK(!copyOrCut(edit, text, true, false, write));
    CHECK(!copyOrCut(edit, text, true, true, write));
    CHECK(calls == 0);
    CHECK(text == "密😀码");
    CHECK(!copyOrCut(edit, text, false, true, [](std::string_view) { return false; }));
    CHECK(text == "密😀码");
    CHECK(copyOrCut(edit, text, false, true, write));
    CHECK(calls == 1);
    CHECK(copied == "密😀码" && text.empty());
}

void coverPrivacyDefaults() {
    using Json = nlohmann::json;
    auto const fresh = CoverPreferences{};
    CHECK(!fresh.decided && fresh.https && !fresh.http && !fresh.invalid);
    Json legacy{{"schemaVersion", 1}, {"remoteCoversDecided", false}, {"remoteCoversAllowed", false},
                {"httpCoversAllowed", false}};
    auto state = readCoverPreferences(legacy);
    CHECK(!state.decided && state.https && !state.http && !state.invalid);
    legacy["remoteCoversDecided"] = true;
    state = readCoverPreferences(legacy);
    CHECK(state.decided && !state.https && !state.http && !state.invalid);
    legacy["httpCoversAllowed"] = true;
    state = readCoverPreferences(legacy);
    CHECK(state.decided && !state.https && state.http && !state.invalid);
    legacy["remoteCoversAllowed"] = true;
    state = readCoverPreferences(legacy);
    CHECK(state.decided && state.https && state.http && !state.invalid);
    legacy["httpCoversAllowed"] = "true";
    state = readCoverPreferences(legacy);
    CHECK(state.decided && !state.https && !state.http && state.invalid);
    CHECK(readCoverPreferences(Json{{"schemaVersion", 8}}).invalid);
    CHECK(readCoverPreferences(Json{{"schemaVersion", 1}, {"remoteCoversDecided", true}}).invalid);
    CHECK(readCoverPreferences(Json{{"schemaVersion", 1}, {"coverPrivacyInvalid", true}}).invalid);
}

void feedbackTimingAndOrdering() {
    auto const received = FeedbackClock::time_point{} + 10s;
    CHECK(feedbackOpacity(received + 2750ms, received) == 1.f);
    CHECK(feedbackOpacity(received + 2875ms, received) == .5f);
    CHECK(feedbackOpacity(received + 3000ms, received) == 0.f);
    CHECK(feedbackOpacity(received + 4s, received) == 0.f);
    CHECK(feedbackOpacity(received + 4s, received + 4s) == 1.f);
    CHECK(latestFeedback(false, 0, 0, 0) == FeedbackSource::None);
    CHECK(latestFeedback(true, 8, 8, 7) == FeedbackSource::Local);
    CHECK(latestFeedback(true, 8, 9, 7) == FeedbackSource::Room);
    CHECK(latestFeedback(true, 8, 9, 10) == FeedbackSource::Purchase);
    CHECK(latestFeedback(true, 8, 11, 10) == FeedbackSource::Room);
}
} // namespace r11_ui
