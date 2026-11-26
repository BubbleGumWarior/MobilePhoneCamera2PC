// Header-only NV12 scaling (nearest neighbour), letterboxed to keep the aspect ratio.
// Shared by the camera DLL (fit the phone's frame to the format an app picked) and the media
// library.
#pragma once

#include <stdint.h>
#include <string.h>

#include <vector>

namespace nv12 {

class Scaler {
public:
    // Scales src (sw x sh) into dst (dw x dh), black bars where the aspect ratio differs.
    void Fit(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh) {
        if (sw == dw && sh == dh) {
            memcpy(dst, src, static_cast<size_t>(dw) * dh * 3 / 2);
            return;
        }
        int ow = dw, oh = dh;
        if (static_cast<int64_t>(sw) * dh > static_cast<int64_t>(sh) * dw) oh = static_cast<int>(static_cast<int64_t>(dw) * sh / sw) & ~1;
        else ow = static_cast<int>(static_cast<int64_t>(dh) * sw / sh) & ~1;
        const int ox = ((dw - ow) / 2) & ~1, oy = ((dh - oh) / 2) & ~1;

        if (ow != dw || oh != dh) {
            memset(dst, 16, static_cast<size_t>(dw) * dh);                     // black Y
            memset(dst + static_cast<size_t>(dw) * dh, 128, static_cast<size_t>(dw) * dh / 2);  // neutral UV
        }
        if (mapSw_ != sw || mapOw_ != ow) {
            xMap_.resize(ow);
            for (int x = 0; x < ow; ++x) xMap_[x] = static_cast<int>(static_cast<int64_t>(x) * sw / ow);
            mapSw_ = sw;
            mapOw_ = ow;
        }
        for (int y = 0; y < oh; ++y) {
            const uint8_t* s = src + static_cast<size_t>(static_cast<int64_t>(y) * sh / oh) * sw;
            uint8_t* d = dst + static_cast<size_t>(oy + y) * dw + ox;
            for (int x = 0; x < ow; ++x) d[x] = s[xMap_[x]];
        }
        const uint8_t* srcUv = src + static_cast<size_t>(sw) * sh;
        uint8_t* dstUv = dst + static_cast<size_t>(dw) * dh;
        for (int y = 0; y < oh / 2; ++y) {
            const uint8_t* s = srcUv + static_cast<size_t>(static_cast<int64_t>(y) * sh / oh) * sw;
            uint8_t* d = dstUv + static_cast<size_t>(oy / 2 + y) * dw + ox;
            for (int x = 0; x < ow; x += 2) {
                const int sx = xMap_[x] & ~1;
                d[x] = s[sx];
                d[x + 1] = s[sx + 1];
            }
        }
    }

private:
    std::vector<int> xMap_;
    int mapSw_ = 0, mapOw_ = 0;
};

}  // namespace nv12
