#include <algorithm>

#include "phonecam_native.h"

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
