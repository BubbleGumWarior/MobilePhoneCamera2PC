#include <string.h>

#include <algorithm>
#include <vector>

#include "bubblelink_native.h"

namespace {
inline uint8_t Clamp(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }
}  // namespace

// Rotates (clockwise) and optionally mirrors an NV12 frame. dst must hold width*height*3/2 bytes;
// for 90/270 the output is height x width.
PCN_API HRESULT __stdcall pcn_nv12_transform(const uint8_t* src, int32_t width, int32_t height, int32_t rotation,
                                             int32_t mirror, uint8_t* dst, int32_t* outWidth, int32_t* outHeight) {
    if (!src || !dst || !outWidth || !outHeight || (width | height) & 1) return E_INVALIDARG;
    if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270) return E_INVALIDARG;
    const bool swap = rotation == 90 || rotation == 270;
    const int dw = swap ? height : width, dh = swap ? width : height;
    *outWidth = dw;
    *outHeight = dh;

    // Fast paths for the common landscape cases (upside-down phone, mirror only): plain
    // row-by-row reversal, cheap enough for 4K at high frame rates.
    if ((rotation == 180 && !mirror) || (rotation == 0 && mirror)) {
        const bool flipRows = rotation == 180;
        const uint8_t* srcUv = src + static_cast<size_t>(width) * height;
        uint8_t* dstUv = dst + static_cast<size_t>(width) * height;
        for (int y = 0; y < height; ++y) {
            const uint8_t* s = src + static_cast<size_t>(flipRows ? height - 1 - y : y) * width;
            uint8_t* d = dst + static_cast<size_t>(y) * width;
            for (int x = 0; x < width; ++x) d[x] = s[width - 1 - x];
        }
        const int ch = height / 2, cw = width / 2;
        for (int y = 0; y < ch; ++y) {
            const uint16_t* s = reinterpret_cast<const uint16_t*>(srcUv + static_cast<size_t>(flipRows ? ch - 1 - y : y) * width);
            uint16_t* d = reinterpret_cast<uint16_t*>(dstUv + static_cast<size_t>(y) * width);
            for (int x = 0; x < cw; ++x) d[x] = s[cw - 1 - x];  // move U,V pairs together
        }
        return S_OK;
    }

    // For a destination pixel (x, y) in a plane of size (pw, ph) = dst plane, find the source pixel
    // in a source plane of size (sw, sh).
    auto map = [&](int x, int y, int sw, int sh, int& sx, int& sy) {
        if (mirror) x = (swap ? sh : sw) - 1 - x;
        switch (rotation) {
            case 0: sx = x; sy = y; break;
            case 90: sx = y; sy = sh - 1 - x; break;
            case 180: sx = sw - 1 - x; sy = sh - 1 - y; break;
            default: sx = sw - 1 - y; sy = x; break;  // 270
        }
    };

    for (int y = 0; y < dh; ++y) {
        uint8_t* d = dst + static_cast<size_t>(y) * dw;
        for (int x = 0; x < dw; ++x) {
            int sx, sy;
            map(x, y, width, height, sx, sy);
            d[x] = src[static_cast<size_t>(sy) * width + sx];
        }
    }
    // Chroma: half-resolution plane of interleaved U,V pairs; move whole pairs.
    const uint8_t* srcUv = src + static_cast<size_t>(width) * height;
    uint8_t* dstUv = dst + static_cast<size_t>(dw) * dh;
    const int cw = width / 2, ch = height / 2, dcw = dw / 2, dch = dh / 2;
    for (int y = 0; y < dch; ++y) {
        uint8_t* d = dstUv + static_cast<size_t>(y) * dw;
        for (int x = 0; x < dcw; ++x) {
            int sx, sy;
            map(x, y, cw, ch, sx, sy);
            const uint8_t* s = srcUv + static_cast<size_t>(sy) * width + sx * 2;
            d[x * 2] = s[0];
            d[x * 2 + 1] = s[1];
        }
    }
    return S_OK;
}

// Works on 2x2 blocks so each chroma sample is converted once.
PCN_API void __stdcall pcn_nv12_to_bgra(const uint8_t* nv12, int32_t width, int32_t height, uint8_t* bgra,
                                        int32_t stride) {
    const uint8_t* uvPlane = nv12 + static_cast<size_t>(width) * height;
    for (int y = 0; y < height; y += 2) {
        const uint8_t* y0 = nv12 + static_cast<size_t>(y) * width;
        const uint8_t* y1 = y0 + width;
        const uint8_t* uv = uvPlane + static_cast<size_t>(y / 2) * width;
        uint8_t* d0 = bgra + static_cast<size_t>(y) * stride;
        uint8_t* d1 = d0 + stride;
        for (int x = 0; x < width; x += 2) {
            const int u = uv[x] - 128, v = uv[x + 1] - 128;
            const int rd = 409 * v + 128, gd = -100 * u - 208 * v + 128, bd = 516 * u + 128;
            auto put = [&](uint8_t* d, int yy) {
                const int c = 298 * (yy - 16);
                d[0] = Clamp((c + bd) >> 8);
                d[1] = Clamp((c + gd) >> 8);
                d[2] = Clamp((c + rd) >> 8);
                d[3] = 255;
            };
            put(d0 + x * 4, y0[x]);
            put(d0 + x * 4 + 4, y0[x + 1]);
            put(d1 + x * 4, y1[x]);
            put(d1 + x * 4 + 4, y1[x + 1]);
        }
    }
}

// NV12 -> BGRA at 1/factor size (nearest neighbour). Used for the preview window, which never
// needs 4K. Output is (width/factor) x (height/factor).
PCN_API void __stdcall pcn_nv12_to_bgra_scaled(const uint8_t* nv12, int32_t width, int32_t height, int32_t factor,
                                               uint8_t* bgra, int32_t stride) {
    if (factor <= 1) {
        pcn_nv12_to_bgra(nv12, width, height, bgra, stride);
        return;
    }
    const int ow = width / factor, oh = height / factor;
    const uint8_t* uvPlane = nv12 + static_cast<size_t>(width) * height;
    for (int y = 0; y < oh; ++y) {
        const int sy = y * factor;
        const uint8_t* yr = nv12 + static_cast<size_t>(sy) * width;
        const uint8_t* uvr = uvPlane + static_cast<size_t>(sy / 2) * width;
        uint8_t* d = bgra + static_cast<size_t>(y) * stride;
        for (int x = 0; x < ow; ++x) {
            const int sx = x * factor;
            const int u = uvr[sx & ~1] - 128, v = uvr[(sx & ~1) + 1] - 128;
            const int c = 298 * (yr[sx] - 16);
            d[x * 4 + 0] = Clamp((c + 516 * u + 128) >> 8);
            d[x * 4 + 1] = Clamp((c - 100 * u - 208 * v + 128) >> 8);
            d[x * 4 + 2] = Clamp((c + 409 * v + 128) >> 8);
            d[x * 4 + 3] = 255;
        }
    }
}

// ---- compositor helpers (multi-phone split screen) ----

// Fills a rectangle of an NV12 canvas with one colour. x, y, w, h are rounded to even values.
PCN_API void __stdcall pcn_nv12_fill(uint8_t* canvas, int32_t cw, int32_t ch, int32_t x, int32_t y, int32_t w,
                                     int32_t h, uint8_t Y, uint8_t U, uint8_t V) {
    int x0 = std::max(0, x) & ~1, y0 = std::max(0, y) & ~1;
    int x1 = std::min(cw, x + w) & ~1, y1 = std::min(ch, y + h) & ~1;
    if (x0 >= x1 || y0 >= y1) return;
    for (int row = y0; row < y1; ++row) memset(canvas + static_cast<size_t>(row) * cw + x0, Y, x1 - x0);
    uint8_t* uv = canvas + static_cast<size_t>(cw) * ch;
    for (int row = y0 / 2; row < y1 / 2; ++row) {
        uint8_t* p = uv + static_cast<size_t>(row) * cw;
        for (int col = x0; col < x1; col += 2) {
            p[col] = U;
            p[col + 1] = V;
        }
    }
}

// Scales src (sw x sh) to fit inside the rectangle (rx, ry, rw, rh) of the canvas, keeping its
// aspect ratio and centring it (nearest neighbour). Pixels outside the fitted area are untouched.
PCN_API void __stdcall pcn_nv12_blit_fit(const uint8_t* src, int32_t sw, int32_t sh, uint8_t* canvas, int32_t cw,
                                         int32_t ch, int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    if (!src || !canvas || sw <= 0 || sh <= 0 || rw <= 1 || rh <= 1) return;
    int ow = rw, oh = rh;
    if (static_cast<int64_t>(sw) * rh > static_cast<int64_t>(sh) * rw) oh = static_cast<int>(static_cast<int64_t>(rw) * sh / sw);
    else ow = static_cast<int>(static_cast<int64_t>(rh) * sw / sh);
    ow &= ~1;
    oh &= ~1;
    const int ox = (rx + (rw - ow) / 2) & ~1, oy = (ry + (rh - oh) / 2) & ~1;
    if (ox < 0 || oy < 0 || ox + ow > cw || oy + oh > ch || ow <= 0 || oh <= 0) return;

    thread_local std::vector<int> xMap;
    xMap.resize(ow);
    for (int x = 0; x < ow; ++x) xMap[x] = static_cast<int>(static_cast<int64_t>(x) * sw / ow);

    for (int y = 0; y < oh; ++y) {
        const uint8_t* s = src + static_cast<size_t>(static_cast<int64_t>(y) * sh / oh) * sw;
        uint8_t* d = canvas + static_cast<size_t>(oy + y) * cw + ox;
        for (int x = 0; x < ow; ++x) d[x] = s[xMap[x]];
    }
    const uint8_t* srcUv = src + static_cast<size_t>(sw) * sh;
    uint8_t* dstUv = canvas + static_cast<size_t>(cw) * ch;
    for (int y = 0; y < oh / 2; ++y) {
        const uint8_t* s = srcUv + static_cast<size_t>(static_cast<int64_t>(y) * sh / oh) * sw;
        uint8_t* d = dstUv + static_cast<size_t>(oy / 2 + y) * cw + ox;
        for (int x = 0; x < ow; x += 2) {
            const int sx = xMap[x] & ~1;
            d[x] = s[sx];
            d[x + 1] = s[sx + 1];
        }
    }
}
