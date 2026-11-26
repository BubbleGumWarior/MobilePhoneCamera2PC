// Publishes frames to the BubbleLink virtual camera through the shared-memory section that the
// camera DLL creates (see bubblelink_shared.h for who creates what and why). Frames go across at
// their own size; the camera scales them to whatever format the consuming app picked.
#include <vector>

#include "nv12_scale.h"
#include "bubblelink_native.h"
#include "bubblelink_shared.h"

using namespace bubblelink;

struct PcnCameraFeed {
    HANDLE section = nullptr;
    SharedHeader* header = nullptr;
    ULONGLONG nextOpenAttempt = 0;
    nv12::Scaler scaler;
    std::vector<uint8_t> scaled;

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
    if (!HeaderValid(feed->header)) return S_FALSE;
    if (static_cast<uint32_t>(width) <= kMaxWidth && static_cast<uint32_t>(height) <= kMaxHeight) {
        PublishFrame(feed->header, nv12, width, height);
    } else {
        // Larger than the camera ever outputs: shrink to fit first.
        feed->scaled.resize(kMaxFrameBytes);
        feed->scaler.Fit(nv12, width, height, feed->scaled.data(), kMaxWidth, kMaxHeight);
        PublishFrame(feed->header, feed->scaled.data(), kMaxWidth, kMaxHeight);
    }
    return S_OK;
}
