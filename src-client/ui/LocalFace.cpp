#include "ui/LocalFace.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/world/actor/player/SerializedSkinImpl.h"
#include "mc/world/actor/player/SerializedSkinRef.h"
#include <algorithm>

namespace gamemod_tacz::client::ui {
void LocalFace::sample(LocalPlayer const* player, bool outer) {
    side = 0;
    if (!player) return;
    auto const& skin = player->mSkin.get();
    if (!skin) return;
    auto const& owner = skin->mSkinImpl.get();
    if (!owner || owner->mObject.mIsPersona) return;
    auto const& image = owner->mObject.mSkinImage.get();
    auto const w = image.mWidth, h = image.mHeight;
    if (!((w == 64 && (h == 32 || h == 64)) || (w == 128 && h == 128))) return;
    if (image.imageFormat != mce::ImageFormat::RGBA8Unorm || image.mImageBytes.size() != w * h * 4) return;
    auto const* bytes = image.mImageBytes.data();
    if (!bytes) return;
    int const n = static_cast<int>(w / 8);
    bool visible = false;
    for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) {
        auto const* base = bytes + ((y + n) * w + n + x) * 4;
        auto const* hat = base + 4 * n * 4;
        auto const top = outer ? hat[3] / 255.f : 0.f;
        auto const bottom = base[3] / 255.f * (1 - top);
        auto const alpha = top + bottom;
        auto channel = [&](int i) {
            return alpha > 0 ? (base[i] * bottom + hat[i] * top) / (255.f * alpha) : 0.f;
        };
        pixels[y*n+x] = {channel(0), channel(1), channel(2), alpha};
        visible |= base[3] > 16;
    }
    if (visible) side = n;
}
bool LocalFace::draw(UiRenderer& r, Rect b) const {
    if (!side) return false;
    auto const step = (std::min(b.w,b.h)-2.f) / side;
    for (int y = 0; y < side; ++y) for (int x = 0; x < side;) {
        auto const c = pixels[y*side+x];
        int end = x+1;
        while (end < side) {
            auto const p = pixels[y*side+end];
            if (p.r != c.r || p.g != c.g || p.b != c.b || p.a != c.a) break;
            ++end;
        }
        r.fill({b.x+(b.w-step*side)*.5f+x*step,b.y+(b.h-step*side)*.5f+y*step,step*(end-x),step},c);
        x = end;
    }
    return true;
}
} // namespace gamemod_tacz::client::ui
