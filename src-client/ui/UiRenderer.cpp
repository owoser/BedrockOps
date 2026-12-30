#include "ui/UiRenderer.h"

#include "ui/TextEdit.h"

#include "mc/client/gui/CaretMeasureData.h"
#include "mc/client/gui/Font.h"
#include "mc/client/gui/TextMeasureData.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/resource/ResourceFileSystem.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/input/RectangleArea.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gamemod_tacz::client::ui {
namespace {
thread_local std::deque<std::string> textKeep;
thread_local unsigned frameDepth = 0;

RectangleArea area(Rect r, float scale, float logical) {
    auto snap = [=](float p) { return std::round(p * logical * scale) / scale; };
    RectangleArea a{};
    a._x0 = snap(r.x);
    a._x1 = snap(r.x + r.w);
    a._y0 = snap(r.y);
    a._y1 = snap(r.y + r.h);
    return a;
}

Point pngDimensions(std::filesystem::path const& path) {
    // Raw PNGs are immutable while active in the renderer's texture cache.
    static std::mutex mutex;
    static std::map<std::filesystem::path, Point> cache;
    std::lock_guard lock(mutex);
    if (auto const found = cache.find(path); found != cache.end()) return found->second;

    std::ifstream file(path, std::ios::binary);
    std::array<unsigned char, 24> header{};
    constexpr std::array<unsigned char, 16> prefix{137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (!file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size())) ||
        !std::equal(prefix.begin(), prefix.end(), header.begin())) return {};
    auto const dimension = [&](std::size_t at) {
        return (static_cast<std::uint32_t>(header[at]) << 24) |
               (static_cast<std::uint32_t>(header[at + 1]) << 16) |
               (static_cast<std::uint32_t>(header[at + 2]) << 8) | header[at + 3];
    };
    auto const w = dimension(16), h = dimension(20);
    if (w == 0 || h == 0 || w > 8192 || h > 8192 || std::uint64_t{w} * h > 16'777'216) return {};
    Point const size{static_cast<float>(w), static_cast<float>(h)};
    if (cache.size() >= 4096) cache.clear();
    cache.emplace(path, size);
    return size;
}

std::filesystem::path croppedIconPath(std::filesystem::path const& source, bool silhouette) {
    using Microsoft::WRL::ComPtr;
    static std::mutex mutex;
    static std::map<std::filesystem::path::string_type, std::filesystem::path> cache;
    std::lock_guard lock(mutex);
    std::error_code ec;
    auto const sourceSize = std::filesystem::file_size(source, ec);
    if (ec || sourceSize == 0) return {};
    auto const sourceTime = std::filesystem::last_write_time(source, ec);
    if (ec) return {};
    auto const cacheKey = source.native() + (silhouette ? L"|hud|" : L"|color|") + std::to_wstring(sourceSize) + L"|" +
                          std::to_wstring(sourceTime.time_since_epoch().count());
    if (auto const found = cache.find(cacheKey); found != cache.end()) return found->second;
    auto const com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return {};
    struct ComExit { HRESULT status; ~ComExit() { if (SUCCEEDED(status)) CoUninitialize(); } } comExit{com};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT width{}, height{};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(source.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) || !width || !height ||
        std::uint64_t(width) * height > 16'777'216 || FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                     0, WICBitmapPaletteTypeCustom))) return {};
    std::vector<BYTE> pixels(static_cast<std::size_t>(width) * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return {};
    UINT left = width, top = height, right = 0, bottom = 0;
    for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
        if (pixels[(static_cast<std::size_t>(y) * width + x) * 4 + 3] <= 8) continue;
        left = std::min(left, x); top = std::min(top, y); right = std::max(right, x + 1); bottom = std::max(bottom, y + 1);
    }
    if (right <= left || bottom <= top) return {};
    UINT const outW = right - left, outH = bottom - top;
    std::vector<BYTE> cropped(static_cast<std::size_t>(outW) * outH * 4);
    for (UINT y = 0; y < outH; ++y) for (UINT x = 0; x < outW; ++x) {
        auto const from = (static_cast<std::size_t>(top + y) * width + left + x) * 4;
        auto const to = (static_cast<std::size_t>(y) * outW + x) * 4;
        for (std::size_t channel = 0; channel < 3; ++channel)
            cropped[to + channel] = silhouette ? 255 : pixels[from + channel];
        cropped[to + 3] = pixels[from + 3];
    }
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(factory->CreateBitmapFromMemory(outW, outH, GUID_WICPixelFormat32bppBGRA, outW * 4,
                                               static_cast<UINT>(cropped.size()), cropped.data(), &bitmap))) return {};
    auto const key = std::hash<std::filesystem::path::string_type>{}(cacheKey);
    auto const tempRoot = std::filesystem::temp_directory_path(ec);
    if (ec) return {};
    auto const output = tempRoot / "BedrockOps-TaczIcons" / (std::to_wstring(key) + L".png");
    std::filesystem::create_directories(output.parent_path(), ec);
    if (ec) return {};
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> outFrame;
    auto format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(output.c_str(), GENERIC_WRITE)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&outFrame, nullptr)) || FAILED(outFrame->Initialize(nullptr)) ||
        FAILED(outFrame->SetSize(outW, outH)) || FAILED(outFrame->SetPixelFormat(&format)) ||
        !IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) || FAILED(outFrame->WriteSource(bitmap.Get(), nullptr)) ||
        FAILED(outFrame->Commit()) || FAILED(encoder->Commit())) return {};
    if (cache.size() >= 1024) cache.clear();
    cache.emplace(cacheKey, output);
    return output;
}

constexpr bool utf8Continuation(char c) {
    return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
}
std::size_t nextUtf8(std::string_view text, std::size_t current) {
    while (++current < text.size() && utf8Continuation(text[current])) {}
    return current;
}
// Strip Minecraft formatting codes and raw controls before measuring server labels.
std::string safeLabel(std::string_view label) {
    std::string result;
    for (std::size_t i = 0; i < label.size() && i < 384;) {
        auto c = static_cast<unsigned char>(label[i]);
        if (c < 32 || c == 127) {
            ++i;
            continue;
        }
        if (label.substr(i).starts_with("\xC2\xA7")) {
            i = std::min(i + 3, label.size());
            continue;
        }
        auto const n = c < 128 ? 1u : c >= 0xF0 && c <= 0xF4 ? 4u : c >= 0xE0 && c <= 0xEF ? 3u :
                       c >= 0xC2 && c <= 0xDF ? 2u : 0u;
        if (n == 0) {
            ++i;
            continue;
        }
        if (i + n > label.size()) break;
        auto const sequence = label.substr(i + 1, n - 1);
        if (!std::ranges::all_of(sequence, utf8Continuation)) {
            ++i;
            continue;
        }
        result.append(label.substr(i, n));
        i += n;
    }
    return result;
}
} // namespace

void IconPaths::clear() {
    mPaths.clear();
}
void IconPaths::load(std::filesystem::path const& modDir) {
    clear();
    std::error_code ec;
    auto const base = std::filesystem::absolute(modDir / "resources" / "client", ec);
    if (ec) return;
    for (auto const* folder : {"icons", "branding"}) {
        for (std::filesystem::directory_iterator it(base / folder, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code status;
            if (!it->is_regular_file(status) || it->path().extension() != ".png") continue;
            auto name = it->path().filename().generic_u8string();
            auto path = it->path().generic_u8string();
            mPaths.emplace(std::string(name.begin(), name.end()), std::string(path.begin(), path.end()));
        }
        ec.clear();
    }
    // Only register known local pack icons. No path comes from a server item ID.
    auto const bt = base.parent_path().parent_path().parent_path() / "BedrockThrow";
    for (auto const* item : {"m67_frag", "m18_smoke", "m84_flash", "molotov"}) {
        for (auto const* location : {"cache/compiled", "base"}) {
            auto const path = bt / location / "resource_pack/textures/items/bedrock_throw" / (std::string(item) + ".png");
            if (!std::filesystem::is_regular_file(path, ec)) continue;
            auto const utf = path.generic_u8string();
            mPaths.emplace(std::string("bedrock_throw:") + item, std::string(utf.begin(), utf.end()));
            break;
        }
    }
}
std::string_view IconPaths::raw(std::string_view name) const {
    auto it = mPaths.find(name);
    return it == mPaths.end() ? std::string_view{} : std::string_view{it->second};
}

UiRenderer::UiRenderer(MinecraftUIRenderContext& context, Font& font, IconPaths const& icons, float w, float h,
                       float scale, Point pointer, float logical, TextPolicy textPolicy)
    : width(w / logical), height(h / logical), pointer{pointer.x / logical, pointer.y / logical}, mouse(this->pointer), mContext(context),
      mFont(font), mIcons(icons), mScale(std::max(1.0f, scale)), mLogicalScale(logical), mTextPolicy(textPolicy) {
    ++frameDepth;
}
UiRenderer::~UiRenderer() {
    flushText();
    // Other nested renders on this thread may still reference earlier strings.
    if (--frameDepth == 0) textKeep.clear();
}
void UiRenderer::flushText() {
    mContext.flushText(0.0f, std::nullopt); // LL 26.60.14 adds the optional obfuscation switch time.
}
void UiRenderer::clearTooltip() { mTooltip.clear(); }
void UiRenderer::offerTooltip(Rect r, std::string_view label) {
    if (!mDrawingTooltip && r.contains(mouse)) mTooltip = safeLabel(label);
}
void UiRenderer::drawTooltip() {
    if (mTooltip.empty() || width < 56.f || height < 30.f) return;
    auto const textSize = glyphPixels(1.f) / mScale;
    auto const boxWidth = std::clamp(mFont.getLineLength(mTooltip, textSize, false) / mLogicalScale + 16.f,
                                     48.f, std::min(width - 8.f, 360.f));
    auto const lineHeight = std::max(13.f, std::ceil(mFont.getWrapHeight() * textSize / mLogicalScale) + 2.f);
    auto const lineLimit = std::clamp(static_cast<int>((height - 17.f) / lineHeight), 1, 6);
    std::vector<std::string_view> lines;
    auto rest = std::string_view(mTooltip);
    auto const fits = [&](std::string_view value) {
        return mFont.getLineLength(std::string(value), textSize, false) <= (boxWidth - 14.f) * mLogicalScale;
    };
    while (!rest.empty() && lines.size() < static_cast<std::size_t>(lineLimit)) {
        if (lines.size() + 1 == static_cast<std::size_t>(lineLimit) || fits(rest)) {
            lines.push_back(rest);
            break;
        }
        std::size_t end = nextUtf8(rest, 0), space = 0;
        for (std::size_t i = end; i < rest.size();) {
            auto const next = nextUtf8(rest, i);
            if (!fits(rest.substr(0, next))) break;
            if (rest[i] == ' ') space = i;
            i = end = next;
        }
        if (space > 0) end = space;
        lines.push_back(rest.substr(0, end));
        rest.remove_prefix(end);
        auto const first = rest.find_first_not_of(' ');
        if (first == std::string_view::npos) break;
        rest.remove_prefix(first);
    }
    auto const boxHeight = lineHeight * static_cast<float>(lines.size()) + 9.f;
    auto const x = std::clamp(mouse.x + 9.f, 4.f, width - boxWidth - 4.f);
    auto const y = std::clamp(mouse.y + 12.f <= height - boxHeight - 4.f ? mouse.y + 12.f
                                                                      : mouse.y - boxHeight - 4.f,
                              3.f, std::max(3.f, height - boxHeight - 3.f));
    flushText();
    mDrawingTooltip = true;
    drawPanel({x, y, boxWidth, boxHeight}, Cyan);
    for (std::size_t i = 0; i < lines.size(); ++i)
        text({x + 7.f, y + 4.f + static_cast<float>(i) * lineHeight, boxWidth - 14.f, lineHeight}, lines[i]);
    mDrawingTooltip = false;
}
void UiRenderer::fill(Rect r, Color c) {
    if (!(r.w > 0 && r.h > 0 && c.a > 0)) return;
    auto const right = std::min(width, r.x + r.w), bottom = std::min(height, r.y + r.h);
    r.x = std::max(0.f, r.x);
    r.y = std::max(0.f, r.y);
    r.w = right - r.x;
    r.h = bottom - r.y;
    if (!(r.w > 0 && r.h > 0)) return;
    mContext.fillRectangle(area(r, mScale, mLogicalScale), mce::Color{c.r, c.g, c.b, 1.0f}, c.a);
}
float UiRenderer::glyphPixels(float size) const {
    auto const minimum = mTextPolicy == TextPolicy::Menu ? 2.f : 1.f;
    return std::max(minimum, std::round(mScale * mLogicalScale * size));
}
UiRenderer UiRenderer::pixelCanvas() const {
    auto const view = pixelViewport(width, height, mLogicalScale, mScale, cursorWindowExtent());
    return UiRenderer(mContext, mFont, mIcons, view.guiWidth, view.guiHeight, view.scale, {},
                      1.f / view.scale, TextPolicy::Pixels);
}
float UiRenderer::textLineHeight(float size, float paddingPixels) const {
    // One line's native font height at the requested bitmap scale, expressed in layout units.
    return (std::max(0.f, mFont.getWrapHeight()) * glyphPixels(size) + std::max(0.f, paddingPixels)) /
           (mScale * mLogicalScale);
}
float UiRenderer::fitTextSize(float size, float boxGuiHeight, float wrapHeight) const {
    auto const desired = glyphPixels(size) / mScale;
    if (wrapHeight <= 0.f || wrapHeight * desired <= boxGuiHeight) return desired;
    // Never let the menu minimum overflow a compact row. If even 1× cannot fit, omit the label.
    auto const availablePixels = std::floor(boxGuiHeight * mScale / wrapHeight);
    return availablePixels >= 1.f ? std::min(desired, availablePixels / mScale) : 0.f;
}
float UiRenderer::textWidth(std::string_view label, float size, float boxHeight) const {
    auto const scale = fitTextSize(size, boxHeight * mLogicalScale, mFont.getWrapHeight());
    return scale > 0.f ? std::ceil(mFont.getLineLength(safeLabel(label), scale, false) / mLogicalScale) : 0.f;
}
void UiRenderer::text(Rect r, std::string_view label, Color c, float size, Align align) {
    textImpl(r, label, c, size, align, false);
}
void UiRenderer::money(Rect r, std::string_view label, Color c, float size, Align align) {
    textImpl(r, label, c, size, align, true);
}
void UiRenderer::transientText(Rect r, std::string_view label, Color c, float size) {
    // A tooltip with an independent lifetime/opacity would keep the expiring message visible.
    textImpl(r, label, c, size, Align::Left, false, false);
}
void UiRenderer::textImpl(Rect r, std::string_view label, Color c, float size, Align align, bool fitWidth, bool tooltip) {
    if (!(r.w > 0 && r.h > 0 && size > 0) || label.empty() || c.a <= 0) return;
    auto s = safeLabel(label);
    if (s.empty()) return;
    auto line = area(r, mScale, mLogicalScale);
    auto const widthLimit = line._x1 - line._x0;
    auto const wrapHeight = mFont.getWrapHeight();
    auto effectiveSize = fitTextSize(size, line._y1 - line._y0, wrapHeight);
    if (fitWidth && effectiveSize > 0.f) {
        auto pixels = std::max(1, static_cast<int>(std::lround(effectiveSize * mScale)));
        while (pixels > 1 && mFont.getLineLength(s, effectiveSize, false) > widthLimit) {
            effectiveSize = static_cast<float>(--pixels) / mScale;
        }
        if (mFont.getLineLength(s, effectiveSize, false) > widthLimit) {
            if (tooltip) offerTooltip(r, s);
            s = "…";
        }
    }
    if (effectiveSize <= 0.f) {
        if (tooltip) offerTooltip(r, s);
        return;
    }
    if (mFont.getLineLength(s, effectiveSize, false) > widthLimit) {
        if (tooltip) offerTooltip(r, s);
        std::string const ellipsis{"…"};
        if (mFont.getLineLength(ellipsis, effectiveSize, false) > widthLimit) return;
        do {
            do {
                auto const ch = static_cast<unsigned char>(s.back());
                s.pop_back();
                if ((ch & 0xC0) != 0x80) break;
            } while (!s.empty());
        } while (!s.empty() && mFont.getLineLength(s + ellipsis, effectiveSize, false) > widthLimit);
        s += ellipsis;
    }
    auto const snap = [this](float v) { return std::round(v * mScale) / mScale; };
    if (align != Align::Left) {
        // Letting the engine center an odd number of leftover pixels can put
        // the glyph origin on a half pixel even when the box edges are snapped.
        auto const extra = std::max(0.f, widthLimit - mFont.getLineLength(s, effectiveSize, false));
        auto const maxOffset = std::floor(extra * mScale) / mScale;
        line._x0 += align == Align::Center ? std::min(maxOffset, snap(extra * .5f)) : maxOffset;
    }
    textRun(line, std::move(s), c, effectiveSize, wrapHeight);
}
void UiRenderer::textRun(RectangleArea line, std::string s, Color c, float effectiveSize, float wrapHeight) {
    if (s.empty() || c.a <= 0.f) return;
    auto const snap = [this](float v) { return std::round(v * mScale) / mScale; };
    constexpr auto a = ::ui::TextAlignment::Left;
    auto const lineH = wrapHeight * effectiveSize;
    // Match the native baseline without escaping a compact row's reserved box.
    auto const centerY = (line._y0 + line._y1 - lineH) * .5f;
    auto const lineY = mTextPolicy == TextPolicy::Pixels ? centerY : std::floor(centerY);
    line._y0 = std::clamp(snap(lineY), line._y0, std::max(line._y0, line._y1 - lineH));
    line._y1 = snap(line._y0 + lineH);
    textKeep.push_back(std::move(s));
    TextMeasureData tm{effectiveSize, 0.0f, false, false, false, a};
    CaretMeasureData cm{0, false};
    mContext.drawText(mFont, line, textKeep.back(), mce::Color{c.r, c.g, c.b, 1.f}, c.a, a, tm, cm);
}
bool UiRenderer::icon(Rect r, std::string_view name, Color c, std::string_view fallback, bool fitBox) {
    if (!(r.w > 0 && r.h > 0 && c.a > 0)) return false;
    auto const raw = mIcons.raw(name);
    if (!raw.empty()) {
        ResourceLocation const location{Core::PathView{raw}, ResourceFileSystem::Raw};
        auto const handle = mContext.getTexture(location, false);
        auto const& texture = handle.mClientTexture.get();
        if (texture && texture->mIsMissingTexture == IsMissingTexture::No &&
            (static_cast<unsigned char>(texture->mTextureLoadState) &
             static_cast<unsigned char>(TextureLoadState::LoadedBit))) {
            auto const snap = [this](float v) { return std::round(v * mScale) / mScale; };
            auto const fit = snap(std::min(r.w, r.h) * mLogicalScale);
            auto const iside = fitBox ? fit : std::max(16.f / mScale, fit);
            if (iside <= 0.f) return false;
            auto const ix = snap((r.x + r.w * .5f) * mLogicalScale - iside * .5f);
            auto const iy = snap((r.y + r.h * .5f) * mLogicalScale - iside * .5f);
            static HashedString const material{"ui_textured_and_color"};
            mContext.drawImage(texture->mClientTexture.get(), {ix, iy}, {iside, iside}, {0, 0}, {1, 1}, false);
            mContext.flushImages(mce::Color{c.r, c.g, c.b, 1.0f}, c.a, material);
            return true;
        }
    }
    if (fallback.empty())
        fill(r.inset(std::min(r.w, r.h) * .36f), c);
    else
        text(r, fallback, c, .75f, Align::Center);
    return false;
}
bool UiRenderer::imageFile(Rect r, std::filesystem::path const& filePath, Color tint, bool preserveAspect) {
    return image(r, filePath, tint, preserveAspect, false);
}
bool UiRenderer::colorGunImage(Rect r, std::filesystem::path const& filePath) {
    if (filePath.empty() || !filePath.is_absolute()) return false;
    auto const cached = croppedIconPath(filePath, false);
    return !cached.empty() && imageFile(r, cached);
}
bool UiRenderer::silhouetteImageFile(Rect r, std::filesystem::path const& filePath, Color tint) {
    if (filePath.empty() || !filePath.is_absolute()) return false;
    auto const cached = croppedIconPath(filePath, true);
    return !cached.empty() && image(r, cached, tint, true, false);
}
bool UiRenderer::artwork(Rect r, std::string_view name, bool cover) {
    auto const raw = mIcons.raw(name);
    if (raw.empty()) return false;
    auto const file = std::filesystem::path(std::u8string(raw.begin(), raw.end()));
    return image(r, file, {1, 1, 1}, !cover, cover);
}
bool UiRenderer::silhouetteArtwork(Rect r, std::string_view name, Color tint) {
    auto const raw = mIcons.raw(name);
    if (raw.empty()) return false;
    return silhouetteImageFile(r, std::filesystem::path(std::u8string(raw.begin(), raw.end())), tint);
}
bool UiRenderer::coverImage(Rect r, std::filesystem::path const& path, Point size, bool crop, float zoom) {
    if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0 || size.y <= 0) return false;
    return image(r, path, {1, 1, 1}, !crop, crop, size, zoom);
}
void UiRenderer::verticalShade(Rect r, Color c, float startAlpha, float endAlpha) {
    if (!(r.w > 0 && r.h > 0)) return;
    constexpr int bands = 16;
    auto const band = r.h / bands;
    for (int i = 0; i < bands; ++i) {
        c.a = std::lerp(startAlpha, endAlpha, static_cast<float>(i) / (bands - 1));
        fill({r.x, r.y + static_cast<float>(i) * band, r.w, band}, c);
    }
}
bool UiRenderer::image(Rect r, std::filesystem::path const& filePath, Color tint, bool contain, bool cover,
                       Point knownSize, float zoom) {
    if (!(r.w > 0 && r.h > 0 && tint.a > 0) || !filePath.is_absolute() || filePath.extension() != ".png") return false;
    auto const size = knownSize.x > 0 && knownSize.y > 0 ? knownSize : pngDimensions(filePath);
    if (size.x <= 0 || size.y <= 0) return false;
    auto const u8 = filePath.generic_u8string();
    auto const raw = std::string_view(reinterpret_cast<char const*>(u8.data()), u8.size());
    ResourceLocation const location{Core::PathView{raw}, ResourceFileSystem::Raw};
    auto const handle = mContext.getTexture(location, false);
    auto const& texture = handle.mClientTexture.get();
    if (!texture || texture->mIsMissingTexture != IsMissingTexture::No ||
        !(static_cast<unsigned char>(texture->mTextureLoadState) &
          static_cast<unsigned char>(TextureLoadState::LoadedBit))) return false;

    Point uvStart{0, 0}, uvSize{1, 1};
    if (cover) {
        auto const fit = std::max(r.w / size.x, r.h / size.y);
        auto const factor = 1.f / std::clamp(zoom, 1.f, 1.3f);
        uvSize = {r.w / (size.x * fit) * factor, r.h / (size.y * fit) * factor};
        uvStart = {(1.f - uvSize.x) * .59f, (1.f - uvSize.y) * .42f};
    } else if (contain) {
        auto const fit = std::min(r.w / size.x, r.h / size.y);
        auto const w = size.x * fit, h = size.y * fit;
        r = {r.x + (r.w - w) * .5f, r.y + (r.h - h) * .5f, w, h};
    }
    Rect const clipped{std::max(r.x, 0.f), std::max(r.y, 0.f), std::min(r.x + r.w, width) - std::max(r.x, 0.f),
                       std::min(r.y + r.h, height) - std::max(r.y, 0.f)};
    if (clipped.w <= 0.f || clipped.h <= 0.f) return false;
    uvStart.x += (clipped.x - r.x) / r.w * uvSize.x;
    uvStart.y += (clipped.y - r.y) / r.h * uvSize.y;
    uvSize.x *= clipped.w / r.w;
    uvSize.y *= clipped.h / r.h;
    auto const box = area(clipped, mScale, mLogicalScale);
    if (box._x1 <= box._x0 || box._y1 <= box._y0) return false;
    static HashedString const material{"ui_textured_and_color"};
    mContext.drawImage(texture->mClientTexture.get(), {box._x0, box._y0},
                       {box._x1 - box._x0, box._y1 - box._y0}, {uvStart.x, uvStart.y}, {uvSize.x, uvSize.y}, false);
    mContext.flushImages(mce::Color{tint.r, tint.g, tint.b, 1.f}, tint.a, material);
    return true;
}
bool UiRenderer::surface(Rect box, std::string_view name, Color tint) {
    auto const raw = mIcons.raw(name);
    return !raw.empty() && image(box, std::filesystem::path(std::u8string(raw.begin(), raw.end())), tint, false, false, {1,1});
}
float UiRenderer::hover(Rect b) const {
    if (!b.contains(mouse)) return 0;
    if (!interaction.animate) return 1;
    if (!b.contains(interaction.over)) return 0;
    float const remaining = 1.f - std::clamp(interaction.hoverMs / 110.f, 0.f, 1.f);
    return 1.f - remaining * remaining;
}
void UiRenderer::primary(Rect b, std::string_view label, bool arrow) {
    float const hot = hover(b);
    float const pressed = b.contains(interaction.down) ? interaction.press : 0;
    float const light = 1.f - .16f*pressed;
    if (!surface(b, "action.png", {light,light,light})) fill(b, Amber);
    if (hot > 0) fill({b.x, b.y, b.w, 1}, {1, .90f, .67f, .75f*hot});
    if (interaction.animate && hot > 0 && interaction.hoverMs < 320.f) {
        // Sweep stays inside the bevel and does not displace the hit rectangle.
        auto const t = interaction.hoverMs / 320.f;
        for (int i = 0; i < 12; ++i) {
            float const left = (t*1.4f - .36f + i*.024f)*b.w;
            float const x = std::max(0.f,left);
            float const w = std::min(b.w-5.f,left+b.w*.024f)-x;
            if (w > 0) fill({b.x+x,b.y+1,w,b.h-3},{1,1,1,.22f*(1.f-std::abs(i-5.5f)/6.f)});
        }
    }
    auto const pad = arrow ? 11.f : 2.f;
    Rect line{b.x+pad,b.y+pressed,b.w-pad-(arrow?25.f:2.f),b.h};
    auto const align = arrow ? Align::Left : Align::Center;
    if (!arrow || label != "进入大厅" ||
        !surface({line.x+1.f, line.y+(line.h-9.f)*.5f, 40.f, 9.f}, "enter.png"))
        text(line, label, Back, arrow ? 1.16f : 1.f, align);
    if (arrow) {
        surface({b.x+b.w-23.f+2.f*hot,b.y+(b.h-13.f)*.5f+pressed,13,13},"advance.png");
    }
}
void UiRenderer::drawPanel(Rect r, Color accent) {
    fill(r, Line);
    fill(r.inset(1), Panel);
    fill({r.x, r.y, std::min(48.f, r.w), 2}, accent);
}
void UiRenderer::drawCard(Rect r, bool selected) {
    fill(r, selected ? Cyan : Line);
    fill(r.inset(1), selected ? Color{.102f, .229f, .255f} : Card);
}
void UiRenderer::interactiveCard(Rect b) {
    drawCard(b);
    if (!b.contains(mouse)) return;
    // A shop card can contain multiple separate controls. Keep its frame lit
    // while the pointer crosses the gaps between those controls.
    float const hot = interaction.animate && b.contains(interaction.over) ? hover(b) : 1.f;
    fill(b, {Cyan.r, Cyan.g, Cyan.b, .10f * hot});
    fill({b.x, b.y, b.w, 1.f}, {Cyan.r, Cyan.g, Cyan.b, .72f * hot});
}
void UiRenderer::drawButton(Rect r, std::string_view label, bool enabled, Color tint) {
    auto const hot = enabled ? hover(r) : 0.f;
    float const press = enabled && r.contains(interaction.down) ? interaction.press : 0;
    auto const mix = [](Color a, Color b, float k) {
        return Color{std::lerp(a.r,b.r,k),std::lerp(a.g,b.g,k),std::lerp(a.b,b.b,k)};
    };
    fill(r, mix(Line, tint, hot));
    fill(r.inset(.75f), enabled ? mix(Card, tint, .11f*hot + .09f*press) : Panel);
    auto const pad = std::min(3.f, r.w * .1f);
    auto const neutral = tint.r == Cyan.r && tint.g == Cyan.g && tint.b == Cyan.b;
    auto const ink = neutral ? mix(White, tint, hot) : tint;
    text({r.x + pad, r.y+press, r.w - 2 * pad, r.h}, label, enabled ? ink : Muted, .88f, Align::Center);
}
void UiRenderer::drawTab(Rect r, std::string_view label, bool selected) {
    drawButton(r, label, true, selected ? Cyan : Muted);
    if (selected) fill({r.x, r.y + r.h - 2, r.w, 2}, Cyan);
}
void UiRenderer::drawProgressBar(Rect r, float progress, Color tint) {
    fill(r, Back);
    fill({r.x, r.y, r.w * std::clamp(progress, 0.f, 1.f), r.h}, tint);
}
void UiRenderer::drawStatCompareBar(Rect r, float base, float current, bool lowerBetter) {
    base = std::clamp(base, 0.f, 1.f);
    current = std::clamp(current, 0.f, 1.f);
    drawProgressBar(r, base, Muted);
    auto good = (current > base) != lowerBetter;
    fill({r.x + r.w * std::min(base, current), r.y, r.w * std::abs(base - current), r.h}, good ? Green : Red);
}
void UiRenderer::drawBadge(Rect r, std::string_view label, Color tint) {
    fill(r, Back);
    fill({r.x, r.y, 1, r.h}, tint);
    text({r.x + 2, r.y, r.w - 4, r.h}, label, tint, .82f, Align::Center);
}
void UiRenderer::drawTextInput(Rect r, std::string_view value, std::string_view placeholder, bool focused,
                               bool caret) {
    TextInputView const view{value.size(), value.size(), 0, caret};
    (void)drawEditableInput(r, value, placeholder, false, focused ? &view : nullptr);
}
std::size_t TextInputLayout::at(float x) const {
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (x < (stops[i - 1].first + stops[i].first) * .5f) return stops[i - 1].second;
    }
    return stops.empty() ? first : stops.back().second;
}
TextInputLayout UiRenderer::drawEditableInput(Rect r, std::string_view value, std::string_view placeholder,
                                              bool secret, TextInputView const* selection) {
    fill(r, selection ? Cyan : Line);
    fill(r.inset(1), Back);
    auto const box = Rect{r.x + 4, r.y, r.w - 8, r.h};
    auto line = area(box, mScale, mLogicalScale);
    auto const height = mFont.getWrapHeight();
    auto const size = fitTextSize(.90f, line._y1 - line._y0, height);
    auto const unit = 1.f / (mScale * mLogicalScale);
    auto const limit = line._x1 - line._x0 - 1.f / mScale;
    TextInputLayout layout;
    if (size <= 0 || limit <= 0) return layout;

    std::vector<std::size_t> offsets{0}, displayOffsets{0};
    std::string label;
    for (std::size_t start = 0; start < value.size();) {
        auto const [c, n] = decodeScalar(value.substr(start));
        auto const bytes = n ? n : 1;
        if (secret) label += '*';
        // Never let editable text inject native formatting, even across the horizontal viewport.
        else if (!n || c == 0xa7 || c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x2028 || c == 0x2029)
            label += "�";
        else label += value.substr(start, bytes);
        start += bytes;
        offsets.push_back(start);
        displayOffsets.push_back(label.size());
    }
    auto const index = [&](std::size_t byte) {
        return static_cast<std::size_t>(std::upper_bound(offsets.begin(), offsets.end(), byte) - offsets.begin() - 1);
    };
    auto const slice = [&](std::size_t a, std::size_t b) {
        return label.substr(displayOffsets[a], displayOffsets[b] - displayOffsets[a]);
    };
    auto const measure = [&](std::size_t a, std::size_t b) {
        return a == b ? 0.f : mFont.getLineLength(slice(a, b), size, false);
    };
    auto const caret = selection ? index(selection->caret) : 0;
    auto const anchor = selection ? index(selection->anchor) : 0;
    auto first = selection ? std::min(index(selection->first), caret) : 0;
    if (selection && measure(first, caret) > limit) {
        first = caret;
        while (first && measure(first - 1, caret) <= limit) --first;
    }
    auto end = first;
    auto const toLogical = [&](float x) { return (line._x0 + x) / mLogicalScale; };
    layout.first = offsets[first];
    layout.stops.emplace_back(toLogical(0), offsets[first]);
    while (end + 1 < offsets.size()) {
        auto const x = measure(first, end + 1);
        if (x > limit) break;
        ++end;
        layout.stops.emplace_back(toLogical(x), offsets[end]);
    }
    if (selection && caret >= first && caret <= end) {
        auto const firstSelected = std::max(first, std::min(caret, anchor));
        auto const lastSelected = std::min(end, std::max(caret, anchor));
        if (lastSelected > firstSelected) {
            auto const x = layout.stops[firstSelected - first].first;
            fill({x, box.y + 2, layout.stops[lastSelected - first].first - x, box.h - 4}, {.17f, .39f, .46f});
        }
        if (selection->blink) fill({layout.stops[caret - first].first, box.y + 2, unit, box.h - 4}, White);
    }
    if (!selection && value.empty()) textImpl(box, placeholder, Muted, .90f, Align::Left, false);
    else textRun(line, slice(first, end), White, size, height);
    return layout;
}
std::string_view pingIcon(int ms) {
    if (ms < 0 || ms >= 250) return "ping_0.png";
    if (ms >= 160) return "ping_1.png";
    if (ms >= 100) return "ping_2.png";
    if (ms >= 60) return "ping_3.png";
    return "ping_4.png";
}
Color pingColor(int ms) {
    return ms < 0 ? Muted : ms < 100 ? Green : ms < 180 ? Amber : Red;
}
namespace {
HWND cursorWindow(POINT pt) {
    auto const ownWindow = [](HWND window) {
        DWORD pid = 0;
        return window && GetWindowThreadProcessId(window, &pid) && pid == GetCurrentProcessId();
    };
    auto hwnd = GetForegroundWindow();
    if (!ownWindow(hwnd)) hwnd = GetActiveWindow();
    if (!ownWindow(hwnd)) hwnd = GetAncestor(WindowFromPoint(pt), GA_ROOT);
    return ownWindow(hwnd) ? hwnd : nullptr;
}
} // namespace
Point cursorWindowExtent() {
    POINT pt{};
    RECT rc{};
    if (!GetCursorPos(&pt) || !GetClientRect(cursorWindow(pt), &rc)) return {};
    return {static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top)};
}
Point cursorPoint(float guiScale, float viewWidth, float viewHeight) {
    POINT pt{};
    if (!GetCursorPos(&pt)) return {};
    auto const hwnd = cursorWindow(pt);
    if (!hwnd || !ScreenToClient(hwnd, &pt)) return {};
    RECT rc{};
    if (GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0 && viewWidth > 0 && viewHeight > 0)
        return {static_cast<float>(pt.x) * viewWidth / static_cast<float>(rc.right),
                static_cast<float>(pt.y) * viewHeight / static_cast<float>(rc.bottom)};
    auto const fallback = std::isfinite(guiScale) ? std::max(1.f, guiScale) : 1.f;
    return {static_cast<float>(pt.x) / fallback, static_cast<float>(pt.y) / fallback};
}
} // namespace gamemod_tacz::client::ui
