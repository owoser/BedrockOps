// Native popup implementation; included by ClientUiHost.cpp.
namespace {
void dropdownChevron(UiRenderer& r, float x, float y, bool up, Color tint) {
    for (int i = -3; i <= 3; ++i) {
        auto const distance = static_cast<float>(std::abs(i));
        r.fill({x + static_cast<float>(i), y + (up ? distance - 1.f : 2.f - distance), 1.1f, 1.2f}, tint);
    }
}
void dropdownCheck(UiRenderer& r, float x, float y, Color tint) {
    constexpr std::array<float, 6> heights{0, 1, 2, 1, 0, -1};
    for (std::size_t i = 0; i < heights.size(); ++i)
        r.fill({x + static_cast<float>(i), y + heights[i], 1.2f, 1.15f}, tint);
}
} // namespace

bool ClientUiHost::Impl::drawDropdown(UiRenderer& r, Rect anchor, std::string_view id, std::string_view summary,
                                      std::vector<DropdownOption> options,
                                      std::function<void(std::size_t)> onSelect, bool multi, bool enabled) {
    enabled = enabled && !options.empty() && static_cast<bool>(onSelect) && !id.empty();
    bool const open = enabled && dropdown.id == id;
    if (open) {
        dropdown.submitted = true;
        dropdown.multi = multi;
        dropdown.options = std::move(options);
        dropdown.select = std::move(onSelect);
        // Refit using this frame's viewport, the same logical space used for hit tests.
        auto const step = std::max(19.f, r.textLineHeight(.94f, 4.f));
        constexpr float gap = 3.f, margin = 4.f, border = 2.f;
        auto const below = r.height - margin - (anchor.y + anchor.h + gap);
        auto const above = anchor.y - gap - margin;
        auto const wanted = step * static_cast<float>(std::min<std::size_t>(8, dropdown.options.size())) + 2 * border;
        auto const up = below < wanted && above > below;
        auto const room = std::max(0.f, up ? above : below);
        auto const width = std::min(std::max(100.f, anchor.w), r.width - 2 * margin);
        dropdown.capacity = std::max(0, std::min(8, static_cast<int>((room - 2 * border) / step)));
        auto const h = step * static_cast<float>(std::min<std::size_t>(dropdown.options.size(), dropdown.capacity))
                       + 2 * border;
        dropdown.panel = {std::clamp(anchor.x, margin, std::max(margin, r.width - width - margin)),
                          up ? anchor.y - gap - h : anchor.y + anchor.h + gap, width, h};
        auto const count = static_cast<int>(dropdown.options.size());
        dropdown.offset = std::clamp(dropdown.offset, 0, std::max(0, count - dropdown.capacity));
        if (dropdown.active >= count || (dropdown.active >= 0 && !dropdown.options[dropdown.active].enabled))
            dropdown.active = -1;
        if (!std::exchange(dropdown.initialized, true)) {
            auto where = std::ranges::find_if(dropdown.options, [](DropdownOption const& o) { return o.enabled && o.checked; });
            if (where != dropdown.options.end()) dropdown.active = static_cast<int>(where - dropdown.options.begin());
            else moveDropdown(1);
            if (dropdown.active >= 0 && dropdown.capacity > 0)
                dropdown.offset = std::clamp(dropdown.active - dropdown.capacity + 1, 0,
                                             std::max(0, count - dropdown.capacity));
        }
    }
    bool const hot = enabled && (open || focusedDropdown == id || anchor.contains(r.mouse));
    r.fill(anchor, hot ? Cyan : Line);
    r.fill(anchor.inset(1), hot ? Color{.10f, .24f, .28f} : enabled ? Card : Panel);
    r.text({anchor.x + 5, anchor.y, anchor.w - 22, anchor.h}, summary, enabled ? White : Muted, .94f);
    if (anchor.w > 13.f && anchor.h > 6.f)
        dropdownChevron(r, anchor.x + anchor.w - 8.f, anchor.y + anchor.h * .5f - .5f, open, hot ? Cyan : Muted);
    if (enabled) {
        auto openMenu = [this, key = std::string{id}] {
            closeDropdown();
            dropdown.id = key;
            focusedDropdown = key;
        };
        dropdownAnchors.push_back({std::string{id}, openMenu});
        targets.push_back({anchor, std::move(openMenu), true});
    }
    return open;
}

void ClientUiHost::Impl::closeDropdown() { dropdown = {}; }

void ClientUiHost::Impl::moveDropdown(int delta) {
    auto const count = static_cast<int>(dropdown.options.size());
    auto next = dropdown.active;
    if (next < 0) next = delta > 0 ? -1 : count;
    do { next += delta; } while (next >= 0 && next < count && !dropdown.options[next].enabled);
    if (next < 0 || next >= count) return;
    dropdown.active = next;
    if (dropdown.capacity <= 0) return;
    if (next < dropdown.offset) dropdown.offset = next;
    else if (next >= dropdown.offset + dropdown.capacity) dropdown.offset = next - dropdown.capacity + 1;
}

void ClientUiHost::Impl::chooseDropdown(int index) {
    if (!dropdown.submitted || index < 0 || index >= static_cast<int>(dropdown.options.size()) ||
        !dropdown.options[index].enabled || !dropdown.select) return;
    cue(Cue::Tap);
    auto select = dropdown.select;
    if (!dropdown.multi) closeDropdown();
    else dropdown.submitted = false; // Reports/pages refresh their state and callback next frame.
    targets.clear();
    select(static_cast<std::size_t>(index));
}

void ClientUiHost::Impl::drawDropdownLayer(UiRenderer& r) {
    if (dropdown.id.empty()) return;
    if (!dropdown.submitted || dropdown.capacity <= 0) {
        closeDropdown();
        return;
    }
    r.flushText();
    r.clearTooltip();
    auto const panel = dropdown.panel;
    auto const count = static_cast<int>(dropdown.options.size());
    auto const visibleCount = std::min(count, dropdown.capacity);
    auto const step = (panel.h - 4.f) / static_cast<float>(visibleCount);
    auto const scrollable = count > visibleCount;
    if (r.mouse.x != dropdown.lastMouse.x || r.mouse.y != dropdown.lastMouse.y) {
        dropdown.keyboard = false;
        dropdown.lastMouse = r.mouse;
    }
    r.fill(panel, Cyan);
    r.fill(panel.inset(1), Panel);
    for (int row = 0; row < visibleCount; ++row) {
        auto const index = dropdown.offset + row;
        auto const& option = dropdown.options[index];
        Rect const b{panel.x + 2, panel.y + 2 + static_cast<float>(row) * step,
                     panel.w - (scrollable ? 8.f : 4.f), step};
        if (option.enabled && b.contains(r.mouse) && !dropdown.keyboard) {
            if (frameFx.popup == 1 && dropdown.active != index &&
                (r.mouse.x != frameFx.pointer.x || r.mouse.y != frameFx.pointer.y))
                hoverCue(ClientClock::now());
            dropdown.active = index;
        }
        bool const highlighted = option.enabled && index == dropdown.active;
        if (highlighted || option.checked) r.fill(b, highlighted ? Color{.10f, .26f, .30f} : Card);
        if (dropdown.multi) {
            Rect const check{b.x + 5, b.y + (step - 8) * .5f, 8, 8};
            r.fill(check, option.checked ? Cyan : Line);
            r.fill(check.inset(1), option.checked ? Cyan : Back);
            if (option.checked) dropdownCheck(r, check.x + 1.f, check.y + 3.f, Back);
        } else if (option.checked) {
            dropdownCheck(r, b.x + b.w - 12.f, b.y + step * .5f - .5f, Cyan);
        }
        auto const left = dropdown.multi ? 18.f : 6.f;
        auto const right = dropdown.multi ? 4.f : 17.f;
        r.text({b.x + left, b.y, b.w - left - right, step}, option.label,
               !option.enabled ? Muted : option.checked ? Cyan : White, .94f);
    }
    if (scrollable) {
        auto const h = panel.h - 4.f;
        auto const stepRatio = h / static_cast<float>(count);
        r.fill({panel.x + panel.w - 5, panel.y + 2, 3, h}, Back);
        r.fill({panel.x + panel.w - 5, panel.y + 2 + stepRatio * static_cast<float>(dropdown.offset), 3,
                stepRatio * static_cast<float>(visibleCount)}, Muted);
    }
}

bool ClientUiHost::Impl::dropdownMouse(Point p, int action, int value) {
    if (dropdown.id.empty()) return false;
    if (action == 4 && value != 0) {
        if (dropdown.submitted && dropdown.panel.contains(p)) {
            auto const count = static_cast<int>(dropdown.options.size());
            dropdown.offset = std::clamp(dropdown.offset + (value < 0 ? 1 : -1), 0,
                                         std::max(0, count - dropdown.capacity));
            dropdown.active = -1;
            dropdown.keyboard = false;
            // Keep initialization from snapping the scrollbar to the checked option next frame.
            for (int i = dropdown.offset; i < std::min(count, dropdown.offset + dropdown.capacity); ++i)
                if (dropdown.options[i].enabled) { dropdown.active = i; break; }
        }
        return true;
    }
    if (action > 0 && value == 1) {
        if (!dropdown.submitted) { closeDropdown(); return true; }
        if (!dropdown.panel.contains(p)) { cue(Cue::Back); closeDropdown(); return true; }
        if (action != 1 || !dropdown.panel.inset(2).contains(p)) return true;
        auto const count = static_cast<int>(dropdown.options.size());
        auto const visibleCount = std::min(count, dropdown.capacity);
        if (visibleCount <= 0 || (visibleCount < count && p.x >= dropdown.panel.x + dropdown.panel.w - 6.f))
            return true;
        auto const step = (dropdown.panel.h - 4.f) / static_cast<float>(visibleCount);
        chooseDropdown(dropdown.offset + static_cast<int>((p.y - dropdown.panel.y - 2.f) / step));
    }
    return true;
}

bool ClientUiHost::Impl::dropdownKey(int code, bool repeat) {
    if (!dropdown.id.empty()) {
        if (code == VK_ESCAPE || code == VK_TAB) { if (!repeat) { cue(Cue::Back); closeDropdown(); } }
        else if (code == VK_UP || code == VK_DOWN || code == VK_LEFT || code == VK_RIGHT) {
            dropdown.keyboard = true;
            moveDropdown(code == VK_UP || code == VK_LEFT ? -1 : 1);
        } else if ((code == VK_RETURN || code == VK_SPACE) && !repeat) {
            chooseDropdown(dropdown.active);
        }
        return true; // No text or page shortcut while the menu owns navigation.
    }
    if (repeat || focused != Input::None || focusedDropdown.empty() ||
        (code != VK_RETURN && code != VK_SPACE && code != VK_DOWN && code != VK_UP)) return false;
    auto it = std::ranges::find(dropdownAnchors, focusedDropdown, &DropdownAnchor::id);
    if (it == dropdownAnchors.end()) return false;
    cue(Cue::Tap);
    it->open();
    dropdown.keyboard = true;
    return true;
}

void ClientUiHost::Impl::cycleModalFocus(bool reverse) {
    auto const fields = textFields.size();
    auto const count = fields + dropdownAnchors.size();
    if (!count) return;
    auto const field = std::ranges::find(textFields, focused, &std::pair<Input, Rect>::first);
    auto const anchor = std::ranges::find(dropdownAnchors, focusedDropdown, &DropdownAnchor::id);
    auto const current = field != textFields.end() ? static_cast<std::size_t>(field - textFields.begin())
                          : anchor != dropdownAnchors.end() ? fields + static_cast<std::size_t>(anchor - dropdownAnchors.begin())
                                                            : count;
    auto const next = current == count ? (reverse ? count - 1 : 0) : (current + (reverse ? count - 1 : 1)) % count;
    if (next < fields) focus(textFields[next].first, textFields[next].second);
    else {
        blur();
        focusedDropdown = dropdownAnchors[next - fields].id;
    }
}
