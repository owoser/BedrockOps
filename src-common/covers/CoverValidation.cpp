#include "CoverValidation.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <miniz/miniz.h>

#include <algorithm>
#include <climits>
#include <utility>
#include <vector>

namespace bedrockops::covers {
namespace {

using Microsoft::WRL::ComPtr;

constexpr bool digit(char c) noexcept { return c >= '0' && c <= '9'; }
constexpr bool alpha(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
constexpr bool hex(char c) noexcept { return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

bool publicDnsName(std::string_view host) {
    if (host.empty() || host.size() > 253 || host.back() == '.' || host.find('.') == host.npos) return false;
    auto rest = host;
    for (;;) {
        auto const dot = rest.find('.');
        auto const label = rest.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        for (char c : label) if (!digit(c) && !alpha(c) && c != '-') return false;
        if (dot == rest.npos) {
            // An alphabetic final label also excludes ambiguous libc integer/hex/octal IP forms.
            if (label.size() < 2 || !alpha(label.front())) return false;
            break;
        }
        rest.remove_prefix(dot + 1);
    }
    for (auto tail : {"local", "localdomain", "localhost", "internal", "lan", "home", "corp", "onion", "test", "invalid", "example", "arpa"}) {
        if (rest == tail) return false;
    }
    return true;
}

bool publicPath(std::string_view path) {
    constexpr std::string_view allowed{"/-._~!$&'()*+,;=:@"};
    for (std::size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        if (c == '%') {
            if (path.size() - i < 3 || !hex(path[i + 1]) || !hex(path[i + 2])) return false;
            auto value = [](char h) { return digit(h) ? h - '0' : lower(h) - 'a' + 10; };
            int const octet = (value(path[i + 1]) << 4) | value(path[i + 2]);
            if (octet < 0x20 || octet == 0x7f || octet == '\\' || octet == '?' || octet == '#') return false;
            i += 2;
        } else if (!digit(c) && !alpha(c) && allowed.find(c) == allowed.npos) return false;
    }
    return true;
}

struct ComApartment {
    HRESULT result{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    ~ComApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    bool available() const noexcept { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

constexpr std::uint32_t readBig32(std::uint8_t const* bytes) noexcept {
    return (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16) | (std::uint32_t(bytes[2]) << 8) | bytes[3];
}

constexpr std::uint32_t pngType(char const (&chars)[5]) noexcept {
    return (std::uint32_t(chars[0]) << 24) | (std::uint32_t(chars[1]) << 16) | (std::uint32_t(chars[2]) << 8)
        | std::uint32_t(chars[3]);
}

struct PngScanlines {
    struct Pass { std::size_t rowBytes{}, rows{}; };
    std::array<Pass, 7> passes{};
    std::size_t count{}, index{}, offset{};

    void add(std::size_t width, std::size_t rows, unsigned bitsPerPixel) {
        if (width && rows) passes[count++] = {(width * bitsPerPixel + 7) / 8 + 1, rows};
    }

    bool consume(std::span<const std::uint8_t> bytes) {
        while (!bytes.empty()) {
            if (index == count || (offset == 0 && bytes.front() > 4)) return false; // Filter precedes each row.
            auto& pass = passes[index];
            auto const take = std::min(bytes.size(), pass.rowBytes - offset);
            bytes = bytes.subspan(take);
            offset += take;
            if (offset == pass.rowBytes) {
                offset = 0;
                if (--pass.rows == 0) ++index;
            }
        }
        return true;
    }

    bool complete() const noexcept { return index == count; }
};

bool pngScanlines(std::span<const std::uint8_t> ihdr, PngScanlines& out) {
    auto const width = readBig32(ihdr.data());
    auto const height = readBig32(ihdr.data() + 4);
    if (!width || !height || std::uint64_t{width} * height > kMaxImagePixels || ihdr[10] || ihdr[11] || ihdr[12] > 1) return false;
    unsigned const depth = ihdr[8];
    bool const full = depth == 8 || depth == 16;
    bool const packed = depth == 1 || depth == 2 || depth == 4;
    unsigned channels{};
    switch (ihdr[9]) {
    case 0: if (packed || full) channels = 1; break;
    case 2: if (full) channels = 3; break;
    case 3: if (packed || depth == 8) channels = 1; break;
    case 4: if (full) channels = 2; break;
    case 6: if (full) channels = 4; break;
    default: return false;
    }
    if (!channels) return false;
    auto const bits = channels * depth;
    if (ihdr[12] == 0) {
        out.add(width, height, bits);
    } else {
        // Adam7 filters and packs each nonempty pass independently, starting at row zero.
        struct Pattern { std::uint32_t x, y, dx, dy; };
        constexpr Pattern adam7[]{{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                  {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
        for (auto [x, y, dx, dy] : adam7)
            if (width > x && height > y) out.add((width - x + dx - 1) / dx, (height - y + dy - 1) / dy, bits);
    }
    return true;
}

bool completePng(std::span<const std::uint8_t> bytes) {
    constexpr std::size_t chunkOverhead = 12;
    if (bytes.size() < chunkOverhead + 13 || readBig32(bytes.data()) != 13 || readBig32(bytes.data() + 4) != pngType("IHDR"))
        return false;
    PngScanlines scanlines;
    if (!pngScanlines(bytes.subspan(8, 13), scanlines)) return false;
    auto const colorType = bytes[8 + 9];
    auto const depth = bytes[8 + 8];
    struct Inflate {
        mz_stream stream{};
        bool const ok = mz_inflateInit(&stream) == MZ_OK;
        ~Inflate() { if (ok) mz_inflateEnd(&stream); }
    } inflate;
    if (!inflate.ok) return false;
    std::array<std::uint8_t, 8192> output{};
    bool first = true, palette = false, idat = false, idatClosed = false, streamEnd = false;
    while (bytes.size() >= chunkOverhead) {
        auto const length = readBig32(bytes.data());
        if (length > bytes.size() - chunkOverhead) return false;
        auto const typeBytes = bytes.subspan(4, 4);
        if (!std::ranges::all_of(typeBytes, [](std::uint8_t c) { return alpha(static_cast<char>(c)); }) || (typeBytes[2] & 0x20)) return false;
        auto const type = readBig32(typeBytes.data());
        auto const payload = bytes.subspan(8, length);
        auto const chunkData = bytes.subspan(4, 4 + length); // CRC includes the type but not the length field.
        if (mz_crc32(MZ_CRC32_INIT, chunkData.data(), chunkData.size()) != readBig32(bytes.data() + 8 + length)) return false;
        bytes = bytes.subspan(chunkOverhead + length);
        if (type != pngType("IDAT") && idat) idatClosed = true;
        switch (type) {
        case pngType("IHDR"):
            if (!first) return false;
            break;
        case pngType("acTL"): case pngType("fcTL"): case pngType("fdAT"):
            return false; // No animated PNG.
        case pngType("PLTE"):
            if (palette || idat || !length || length % 3 || length > 3 * 256 || colorType == 0 || colorType == 4
                || (colorType == 3 && length / 3 > (1u << depth))) return false;
            palette = true;
            break;
        case pngType("IDAT"): {
            if (idatClosed || (colorType == 3 && !palette)) return false;
            idat = true;
            if (payload.empty()) break; // Empty chunks are legal, but extra compressed bytes are not.
            if (streamEnd) return false;
            auto& z = inflate.stream;
            z.next_in = payload.data();
            z.avail_in = static_cast<unsigned int>(payload.size());
            for (;;) {
                auto const inputBefore = z.avail_in;
                z.next_out = output.data();
                z.avail_out = static_cast<unsigned int>(output.size());
                auto const status = mz_inflate(&z, MZ_NO_FLUSH);
                auto const count = output.size() - z.avail_out;
                if (!scanlines.consume(std::span{output}.first(count))) return false;
                if (status == MZ_STREAM_END) {
                    streamEnd = true;
                    if (z.avail_in || !scanlines.complete()) return false;
                    break;
                }
                // When output filled the buffer, drain any buffered inflate output before waiting for more input.
                if ((status == MZ_OK || status == MZ_BUF_ERROR) && !z.avail_in && z.avail_out) break;
                if (status != MZ_OK || (z.avail_in == inputBefore && !count)) return false;
            }
            break;
        }
        case pngType("IEND"):
            return !length && bytes.empty() && streamEnd;
        default:
            if ((typeBytes[0] & 0x20) == 0) return false; // Cannot safely ignore an unknown critical chunk.
            break;
        }
        first = false;
    }
    return false;
}

std::optional<ImageFormat> imageContainer(std::span<const std::uint8_t> bytes) {
    constexpr std::uint8_t png[]{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (bytes.size() >= sizeof(png) && std::ranges::equal(bytes.first(sizeof(png)), png))
        return completePng(bytes.subspan(sizeof(png))) ? std::optional{ImageFormat::Png} : std::nullopt;
    if (bytes.size() >= 4 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff
        && bytes[bytes.size() - 2] == 0xff && bytes.back() == 0xd9) return ImageFormat::Jpeg;
    return {};
}

} // namespace

std::optional<RemoteUrl> validateRemoteUrl(std::string_view url, bool allowHttp) {
    if (url.empty() || url.size() > kMaxUrlBytes) return {};
    auto const schemeEnd = url.find("://");
    if (schemeEnd != 5 && schemeEnd != 4) return {};
    std::string scheme(url.substr(0, schemeEnd));
    std::ranges::transform(scheme, scheme.begin(), lower);
    bool const https = scheme == "https";
    if (!https && (scheme != "http" || !allowHttp)) return {};
    url.remove_prefix(schemeEnd + 3);
    auto const slash = url.find('/');
    auto authority = url.substr(0, slash);
    auto const path = slash == url.npos ? std::string_view{"/"} : url.substr(slash);
    auto const colon = authority.find(':');
    if (colon != authority.npos) {
        if (authority.substr(colon + 1) != (https ? "443" : "80")) return {};
        authority = authority.substr(0, colon);
    }
    std::string host(authority);
    std::ranges::transform(host, host.begin(), lower);
    if (!publicDnsName(host) || !publicPath(path)) return {};
    std::string normalized = scheme + "://" + host;
    normalized.append(path);
    return RemoteUrl{std::move(normalized), std::move(host), static_cast<std::uint16_t>(https ? 443 : 80), https};
}

bool isPublicIpv4(std::array<std::uint8_t, 4> a) noexcept {
    // Reject RFC 6890 non-global space conservatively, including provider/benchmark/test ranges.
    return a[0] != 0 && a[0] != 10 && a[0] != 127 && a[0] < 224
        && !(a[0] == 100 && a[1] >= 64 && a[1] <= 127)
        && !(a[0] == 169 && a[1] == 254) && !(a[0] == 172 && a[1] >= 16 && a[1] <= 31)
        && !(a[0] == 192 && (a[1] == 168 || (a[1] == 0 && (a[2] == 0 || a[2] == 2)) || (a[1] == 88 && a[2] == 99)))
        && !(a[0] == 198 && (a[1] == 18 || a[1] == 19 || (a[1] == 51 && a[2] == 100)))
        && !(a[0] == 203 && a[1] == 0 && a[2] == 113);
}

bool isPublicIpv6(std::array<std::uint8_t, 16> a) noexcept {
    // Only currently delegated global unicast. Explicitly exclude transition/embedded and special allocations.
    return (a[0] & 0xe0) == 0x20
        && !(a[0] == 0x20 && a[1] == 0x01 && (a[2] < 2 || (a[2] == 0x0d && a[3] == 0xb8)))
        && !(a[0] == 0x20 && a[1] == 0x02)
        && !(a[0] == 0x3f && (a[1] & 0xf0) == 0xf0);
}

bool isSha256(std::string_view hash) noexcept {
    return hash.size() == 64 && std::ranges::all_of(hash, [](char c) { return digit(c) || (c >= 'a' && c <= 'f'); });
}

std::optional<std::string> sha256(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > ULONG_MAX) return {};
    struct Alg { BCRYPT_ALG_HANDLE handle{}; ~Alg() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); } } alg;
    std::array<UCHAR, 32> digest{};
    if (BCryptOpenAlgorithmProvider(&alg.handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0
        || BCryptHash(alg.handle, nullptr, 0, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size())) < 0) return {};
    constexpr std::string_view digits{"0123456789abcdef"};
    std::string result;
    result.reserve(64);
    for (auto byte : digest) { result.push_back(digits[byte >> 4]); result.push_back(digits[byte & 15]); }
    return result;
}

std::optional<ImageInfo> validateImage(std::span<const std::uint8_t> bytes) {
    if (bytes.empty() || bytes.size() > kMaxImageBytes) return {};
    auto const format = imageContainer(bytes);
    if (!format) return {};
    ComApartment com;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT count{}, width{}, height{};
    GUID container{};
    if (!com.available() || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
        || FAILED(factory->CreateStream(&stream))
        || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))
        || FAILED(CoCreateInstance(*format == ImageFormat::Png ? CLSID_WICPngDecoder : CLSID_WICJpegDecoder, nullptr,
                                   CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder)))
        || FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand))
        || FAILED(decoder->GetContainerFormat(&container))
        || !IsEqualGUID(container, *format == ImageFormat::Png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg)
        || FAILED(decoder->GetFrameCount(&count)) || count != 1 || FAILED(decoder->GetFrame(0, &frame))
        || FAILED(frame->GetSize(&width, &height)) || !width || !height || std::uint64_t{width} * height > kMaxImagePixels
        || FAILED(factory->CreateFormatConverter(&converter))
        || FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                        nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};
    // CopyPixels actually decodes; a valid header/size alone does not accept a broken payload.
    auto const stride = width * 4u;
    std::vector<BYTE> pixels(static_cast<std::size_t>(stride) * height);
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data()))) return {};
    auto digest = sha256(bytes);
    if (!digest) return {};
    return ImageInfo{*format, width, height, std::move(*digest)};
}

} // namespace bedrockops::covers
