#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace gamemod_tacz::client::ui {

// Offsets are UTF-8 byte offsets at Unicode scalar boundaries, not glyph indices.
constexpr bool utf8Trail(char c) { return (static_cast<unsigned char>(c) & 0xc0) == 0x80; }
inline std::size_t clampTextOffset(std::string_view text, std::size_t i) {
    i = std::min(i, text.size());
    while (i > 0 && i < text.size() && utf8Trail(text[i])) --i;
    return i;
}
inline std::size_t prevTextOffset(std::string_view text, std::size_t i) {
    return i > 0 ? clampTextOffset(text, i - 1) : 0;
}
inline std::size_t nextTextOffset(std::string_view text, std::size_t i) {
    if (i < text.size()) while (++i < text.size() && utf8Trail(text[i])) {}
    return i;
}
inline std::size_t textScalarCount(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char c) { return !utf8Trail(c); }));
}
struct Scalar {
    std::uint32_t code = 0;
    std::size_t bytes = 0;
};
inline Scalar decodeScalar(std::string_view text) {
    if (text.empty()) return {};
    auto const c = static_cast<unsigned char>(text.front());
    if (c < 0x80) return {c, 1};
    auto const n = c >= 0xf0 && c <= 0xf4 ? 4u : c >= 0xe0 && c < 0xf0 ? 3u : c >= 0xc2 && c < 0xe0 ? 2u : 0u;
    if (!n || text.size() < n) return {};
    std::uint32_t code = c & (0x7fu >> n);
    for (std::size_t j = 1; j < n; ++j) {
        if (!utf8Trail(text[j])) return {};
        code = (code << 6) | (static_cast<unsigned char>(text[j]) & 0x3f);
    }
    auto const minimum = n == 2 ? 0x80u : n == 3 ? 0x800u : 0x10000u;
    return code < minimum || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff ? Scalar{} : Scalar{code, n};
}
constexpr bool textWhitespace(std::uint32_t c) {
    return c == ' ' || (c >= 0x09 && c <= 0x0d) || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}
inline std::string_view trimTextWhitespace(std::string_view text) {
    while (!text.empty()) {
        auto const scalar = decodeScalar(text);
        if (!scalar.bytes || !textWhitespace(scalar.code)) break;
        text.remove_prefix(scalar.bytes);
    }
    while (!text.empty()) {
        auto const start = prevTextOffset(text, text.size());
        auto const scalar = decodeScalar(text.substr(start));
        if (scalar.bytes != text.size() - start || !textWhitespace(scalar.code)) break;
        text = text.substr(0, start);
    }
    return text;
}

enum class EditAlphabet { SingleLine, Digits, HexColor };
struct TextEditPolicy {
    std::size_t maxBytes;
    std::size_t maxScalars;
    EditAlphabet alphabet = EditAlphabet::SingleLine;
    bool trimPaste = false; // Remote URL may be pasted with surrounding whitespace.
};
enum class EditResult { Unchanged, Changed, Rejected };
enum class TextMove { Left, Right, Home, End };
enum class TextDelete { Back, Forward, All };

struct TextEdit {
    std::size_t caret = 0, anchor = 0;

    void place(std::string_view text, std::size_t i, bool extend = false) {
        caret = clampTextOffset(text, i);
        anchor = extend ? clampTextOffset(text, anchor) : caret;
    }
    void selectAll(std::string_view text) { anchor = 0; caret = text.size(); }
    [[nodiscard]] std::pair<std::size_t, std::size_t> selection(std::string_view text) const {
        auto const a = clampTextOffset(text, anchor), c = clampTextOffset(text, caret);
        return {std::min(a, c), std::max(a, c)};
    }
    [[nodiscard]] std::string_view selected(std::string_view text) const {
        auto const [first, last] = selection(text);
        return text.substr(first, last - first);
    }
    void move(std::string_view text, TextMove direction, bool extend) {
        auto const [first, last] = selection(text);
        auto const at = clampTextOffset(text, caret);
        auto i = at;
        switch (direction) {
        case TextMove::Left: i = !extend && first != last ? first : prevTextOffset(text, at); break;
        case TextMove::Right: i = !extend && first != last ? last : nextTextOffset(text, at); break;
        case TextMove::Home: i = 0; break;
        case TextMove::End: i = text.size(); break;
        }
        place(text, i, extend);
    }
    bool erase(std::string& text, TextDelete direction) {
        auto [first, last] = selection(text);
        if (direction == TextDelete::All) { first = 0; last = text.size(); }
        else if (first == last) {
            if (direction == TextDelete::Forward) last = nextTextOffset(text, last);
            else first = prevTextOffset(text, first);
        }
        if (first == last) return false;
        text.erase(first, last - first);
        place(text, first);
        return true;
    }
    EditResult insert(std::string& text, std::string_view input, TextEditPolicy policy, bool paste = false) {
        auto const exact = paste || policy.trimPaste;
        if (paste && policy.trimPaste) input = trimTextWhitespace(input);
        auto const [first, last] = selection(text);
        auto const before = std::string_view(text).substr(0, first);
        auto const after = std::string_view(text).substr(last);
        auto remainingBytes = policy.maxBytes - std::min(policy.maxBytes, before.size() + after.size());
        auto remainingScalars = policy.maxScalars -
            std::min(policy.maxScalars, textScalarCount(before) + textScalarCount(after));
        std::string safe;
        while (!input.empty()) {
            auto const [c, n] = decodeScalar(input);
            auto const digit = c >= '0' && c <= '9';
            auto const allowed = n && c >= 0x20 && !(c >= 0x7f && c <= 0x9f) && c != 0x2028 && c != 0x2029 &&
                (policy.alphabet == EditAlphabet::SingleLine || digit ||
                 (policy.alphabet == EditAlphabet::HexColor &&
                  (c == '#' || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))));
            if (allowed) {
                if (n > remainingBytes || !remainingScalars) {
                    if (exact) return EditResult::Rejected;
                    break;
                }
                safe.append(input.substr(0, n));
                remainingBytes -= n;
                --remainingScalars;
            } else if (exact) return EditResult::Rejected;
            input.remove_prefix(n ? n : 1);
        }
        if (safe.empty()) return EditResult::Unchanged;
        auto const changed = std::string_view(text).substr(first, last - first) != safe;
        if (changed) text.replace(first, last - first, safe);
        place(text, first + safe.size());
        return changed ? EditResult::Changed : EditResult::Unchanged;
    }
};

// The injected writer is never invoked for a secret or an empty selection. Failed copies never cut.
template <class Write>
bool copyOrCut(TextEdit& edit, std::string& value, bool secret, bool cut, Write&& write) {
    auto const selected = edit.selected(value);
    if (secret || selected.empty() || !write(selected)) return false;
    return cut && edit.erase(value, TextDelete::Back);
}

} // namespace gamemod_tacz::client::ui
