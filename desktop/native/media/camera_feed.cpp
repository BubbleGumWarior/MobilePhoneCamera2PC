// Publishes decoded frames to the PhoneCam virtual camera through the shared-memory section
// that the camera DLL creates (see phonecam_shared.h for who creates what and why).
#include <vector>

#include "phonecam_native.h"
#include "phonecam_shared.h"

using namespace phonecam;

struct PcnCameraFeed {
    HANDLE section = nullptr;
    SharedHeader* header = nullptr;
    ULONGLONG nextOpenAttempt = 0;
    std::vector<uint8_t> scaled;
    std::vector<int> xMap;
    int mapSrcW = 0, mapSrcH = 0;

    ~PcnCameraFeed() {
        if (header) UnmapViewOfFile(header);
        if (section) CloseHandle(section);
    }

    bool EnsureOpen() {
        if (header) return true;
        ULONGLONG now = GetTickCount64();
        if (now < nextOpenAttempt) return false;
        nextOpenAttempt = now + 1000;
        HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kGlobalSectionName);
        if (!h) h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kLocalSectionName);
        if (!h) return false;
        auto* view = static_cast<SharedHeader*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, kSectionBytes));
        if (!view) {
            CloseHandle(h);
            return false;
        }
        section = h;
        header = view;
        return true;
    }

    // Nearest-neighbour scale into 1920x1080, letterboxed to keep the aspect ratio.
    const uint8_t* Fit(const uint8_t* src, int sw, int sh) {
        if (sw == static_cast<int>(kWidth) && sh == static_cast<int>(kHeight)) return src;
        const int dw = kWidth, dh = kHeight;
        scaled.resize(kFrameBytes);
        uint8_t* dst = scaled.data();
        memset(dst, 16, static_cast<size_t>(dw) * dh);           // black Y
        memset(dst + dw * dh, 128, static_cast<size_t>(dw) * dh / 2);  // neutral UV

        int ow = dw, oh = dh;
        if (static_cast<int64_t>(sw) * dh > static_cast<int64_t>(sh) * dw) oh = (dw * sh / sw) & ~1;
        else ow = (dh * sw / sh) & ~1;
        const int ox = ((dw - ow) / 2) & ~1, oy = ((dh - oh) / 2) & ~1;

        if (mapSrcW != sw || mapSrcH != sh || static_cast<int>(xMap.size()) != ow) {
            xMap.resize(ow);
            for (int x = 0; x < ow; ++x) xMap[x] = static_cast<int>(static_cast<int64_t>(x) * sw / ow);
            mapSrcW = sw;
            mapSrcH = sh;
        }
        for (int y = 0; y < oh; ++y) {
            const uint8_t* s = src + static_cast<size_t>(y * sh / oh) * sw;
            uint8_t* d = dst + static_cast<size_t>(oy + y) * dw + ox;
            for (int x = 0; x < ow; ++x) d[x] = s[xMap[x]];
        }
        const uint8_t* srcUv = src + static_cast<size_t>(sw) * sh;
        uint8_t* dstUv = dst + static_cast<size_t>(dw) * dh;
        for (int y = 0; y < oh / 2; ++y) {
            const uint8_t* s = srcUv + static_cast<size_t>(y * sh / oh) * sw;
            uint8_t* d = dstUv + static_cast<size_t>(oy / 2 + y) * dw + ox;
            for (int x = 0; x < ow; x += 2) {
                const int sx = xMap[x] & ~1;
                d[x] = s[sx];
                d[x + 1] = s[sx + 1];
            }
        }
        return dst;
    }
};

PCN_API HRESULT __stdcall pcn_camfeed_create(PcnCameraFeed** out) {
    if (!out) return E_POINTER;
    *out = new (std::nothrow) PcnCameraFeed();
    return *out ? S_OK : E_OUTOFMEMORY;
}

PCN_API void __stdcall pcn_camfeed_destroy(PcnCameraFeed* feed) { delete feed; }

PCN_API HRESULT __stdcall pcn_camfeed_publish(PcnCameraFeed* feed, const uint8_t* nv12, int32_t width,
                                              int32_t height) {
    if (!feed || !nv12 || width <= 0 || height <= 0 || (width | height) & 1) return E_INVALIDARG;
    if (!feed->EnsureOpen()) return S_FALSE;
    if (feed->header->magic != kMagic) return S_FALSE;
    PublishFrame(feed->header, feed->Fit(nv12, width, height));
    return S_OK;
}
