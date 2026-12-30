#pragma once

#include <cmath>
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
struct PixelViewport {
    float guiWidth, guiHeight, scale;
};
[[nodiscard]] inline PixelViewport pixelViewport(float width, float height, float logicalScale,
                                                 float guiScale, Point window) {
    // Undo BO's HUD scale before converting the native viewport to physical pixels.
    float const w = width * logicalScale, h = height * logicalScale;
    float const sx = window.x / w, sy = window.y / h;
    // During a resize the client rectangle may already describe the next frame.
    bool const matches = sx >= 1.f && sy >= 1.f && std::abs(sx - sy) < .01f * sx;
    return {w, h, matches ? sx : guiScale};
}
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
inline constexpr Color Back{13.f/255,18.f/255,23.f/255}, Panel{22.f/255,30.f/255,37.f/255},
    Card{.106f,.145f,.18f}, Line{48.f/255,60.f/255,70.f/255};
inline constexpr Color White{.95f,.96f,.97f}, Muted{.645f,.694f,.733f}, Amber{1.f,.66f,.28f},
    Cyan{99.f/255,215.f/255,192.f/255};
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
enum class TextPolicy { Legacy, Menu, Pixels };
class UiRenderer {
  public:
    UiRenderer(MinecraftUIRenderContext&, Font&, IconPaths const&, float width, float height, float guiScale,
               Point mouse = {}, float logicalScale = 1.f, TextPolicy textPolicy = TextPolicy::Legacy);
    ~UiRenderer();
    UiRenderer(UiRenderer const&) = delete;
    UiRenderer& operator=(UiRenderer const&) = delete;
    float const width, height;
    Point const pointer;
    Point mouse; // Hidden from covered layers, restored for the topmost popup.

    void flushText();
    void clearTooltip();
    void offerTooltip(Rect r, std::string_view label);
    void drawTooltip();
    // Logical line-box height using the same bitmap scale as text(). Padding is in physical pixels.
    [[nodiscard]] float textLineHeight(float size = 1.f, float paddingPixels = 2.f) const;
    [[nodiscard]] float textWidth(std::string_view label, float size, float height) const;
    // Nested view over the same render target. One layout unit is one screen pixel.
    [[nodiscard]] UiRenderer pixelCanvas() const;
    [[nodiscard]] float guiScale() const { return mScale; }
    void fill(Rect r, Color color);
    void text(Rect r, std::string_view label, Color tint = White, float size = 1, Align align = Align::Left);
    void transientText(Rect r, std::string_view label, Color tint, float size);
    // Keep a complete amount at the largest fitting pixel scale; provide the full value on hover.
    void money(Rect r, std::string_view label, Color tint = White, float size = 1, Align align = Align::Left);
    bool icon(Rect r, std::string_view name, Color tint = White, std::string_view fallback = {}, bool fitBox = false);
    bool imageFile(Rect r, std::filesystem::path const& filePath, Color tint = {1.f, 1.f, 1.f}, bool preserveAspect = true);
    bool colorGunImage(Rect r, std::filesystem::path const& filePath);
    bool silhouetteImageFile(Rect r, std::filesystem::path const& filePath, Color tint = {1.f, 1.f, 1.f});
    // For an immutable, already validated local PNG from the cover cache. No frame-thread header reads.
    bool coverImage(Rect, std::filesystem::path const&, Point imageSize, bool crop, float zoom = 1.f);
    void verticalShade(Rect, Color color, float startAlpha, float endAlpha);
    bool artwork(Rect r, std::string_view name, bool cover = false);
    bool silhouetteArtwork(Rect r, std::string_view name, Color tint = White);
    struct Interaction {
        Point over{}, down{};
        float hoverMs = 0, press = 0;
        bool animate = false;
    } interaction;
    float hover(Rect box) const;
    void primary(Rect box, std::string_view label, bool arrow);
    bool surface(Rect box, std::string_view name, Color tint = {1,1,1});
    void drawPanel(Rect r, Color accent = Cyan);
    void drawCard(Rect r, bool selected = false);
    void interactiveCard(Rect r);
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
