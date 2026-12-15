#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Font;
class MinecraftUIRenderContext;
class RectangleArea;

namespace gamemod_tacz::client::ui {
struct Point {
    float x = -1, y = -1;
};
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] bool contains(Point p) const { return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h; }
    [[nodiscard]] Rect inset(float gap) const { return {x + gap, y + gap, w - 2 * gap, h - 2 * gap}; }
};
struct Color {
    float r, g, b, a = 1.0f;
};
struct TextInputView {
    std::size_t caret, anchor, first;
    bool blink;
};
struct TextInputLayout {
    std::size_t first = 0;
    std::vector<std::pair<float, std::size_t>> stops; // Logical x -> original UTF-8 offset.
    [[nodiscard]] std::size_t at(float x) const;
};
inline constexpr Color Back{12.f / 255, 24.f / 255, 34.f / 255},
    Panel{19.f / 255, 35.f / 255, 46.f / 255}, Card{24.f / 255, 43.f / 255, 55.f / 255},
    Line{49.f / 255, 72.f / 255, 84.f / 255};
inline constexpr Color White{.94f, .97f, .98f}, Muted{.66f, .77f, .82f}, Amber{1.f, .745f, .318f},
    Cyan{.38f, .96f, .89f};
inline constexpr Color Red{1.f, .35f, .36f}, Blue{.34f, .65f, 1.f}, Green{.34f, .92f, .58f};

class IconPaths {
  public:
    void load(std::filesystem::path const& modDir);
    void clear();
    [[nodiscard]] std::string_view raw(std::string_view name) const;

  private:
    std::map<std::string, std::string, std::less<>> mPaths;
};

enum class Align { Left, Center, Right };
enum class TextPolicy { Legacy, Menu };
class UiRenderer {
  public:
    UiRenderer(MinecraftUIRenderContext&, Font&, IconPaths const&, float width, float height, float guiScale,
               Point mouse = {}, float logicalScale = 1.f, TextPolicy textPolicy = TextPolicy::Legacy);
    ~UiRenderer();
    UiRenderer(UiRenderer const&) = delete;
    UiRenderer& operator=(UiRenderer const&) = delete;
    float const width, height;
    Point const mouse;

    void flushText();
    void clearTooltip();
    void offerTooltip(Rect r, std::string_view label);
    void drawTooltip();
    // Logical line-box height using the same bitmap scale as text(). Padding is in physical pixels.
    [[nodiscard]] float textLineHeight(float size = 1.f, float paddingPixels = 2.f) const;
    void fill(Rect r, Color color);
    void text(Rect r, std::string_view label, Color tint = White, float size = 1, Align align = Align::Left);
    void transientText(Rect r, std::string_view label, Color tint, float size);
    // Keep a complete amount at the largest fitting pixel scale; provide the full value on hover.
    void money(Rect r, std::string_view label, Color tint = White, float size = 1, Align align = Align::Left);
    bool icon(Rect r, std::string_view name, Color tint = White, std::string_view fallback = {}, bool fitBox = false);
    bool imageFile(Rect r, std::filesystem::path const& filePath, Color tint = {1.f, 1.f, 1.f}, bool preserveAspect = true);
    // For an immutable, already validated local PNG from the cover cache. No frame-thread header reads.
    bool coverImage(Rect, std::filesystem::path const&, Point imageSize, bool crop, float zoom = 1.f);
    void verticalShade(Rect, Color color, float startAlpha, float endAlpha);
    bool artwork(Rect r, std::string_view name, bool cover = false);
    void drawPanel(Rect r, Color accent = Cyan);
    void drawCard(Rect r, bool selected = false);
    void drawButton(Rect r, std::string_view label, bool enabled = true, Color tint = Cyan);
    void drawTab(Rect r, std::string_view label, bool selected);
    void drawProgressBar(Rect r, float progress, Color tint = Cyan);
    void drawStatCompareBar(Rect r, float base, float current, bool lowerBetter = false);
    void drawBadge(Rect r, std::string_view label, Color tint = Amber);
    void drawTextInput(Rect r, std::string_view value, std::string_view placeholder, bool focused, bool caret);
    TextInputLayout drawEditableInput(Rect, std::string_view value, std::string_view placeholder,
                                      bool secret, TextInputView const* selection);

  private:
    MinecraftUIRenderContext& mContext;
    Font& mFont;
    IconPaths const& mIcons;
    float const mScale, mLogicalScale;
    TextPolicy const mTextPolicy;
    [[nodiscard]] float glyphPixels(float size) const;
    [[nodiscard]] float fitTextSize(float size, float boxGuiHeight, float wrapHeight) const;
    std::string mTooltip;
    bool mDrawingTooltip = false;
    void textImpl(Rect, std::string_view, Color, float, Align, bool fitWidth, bool tooltip = true);
    void textRun(RectangleArea, std::string, Color, float effectiveSize, float wrapHeight);
    bool image(Rect, std::filesystem::path const&, Color, bool contain, bool cover, Point knownSize = {},
               float zoom = 1.f);
};

[[nodiscard]] std::string_view pingIcon(int ms);
[[nodiscard]] Color pingColor(int ms);
[[nodiscard]] Point cursorWindowExtent();
[[nodiscard]] Point cursorPoint(float guiScale, float viewWidth, float viewHeight);
} // namespace gamemod_tacz::client::ui
