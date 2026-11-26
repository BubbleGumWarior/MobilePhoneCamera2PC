// Contract shared by the virtual camera DLL (runs inside the Windows Frame Server
// service) and the desktop app that feeds it frames.
//
// Transport: one named shared-memory section holding a header plus two NV12 frame slots of any
// size up to kMaxWidth x kMaxHeight. The writer fills the slot the reader isn't using, then
// publishes it as `latest`; each slot also has a sequence lock (odd while being written) so a
// reader can tell if a slot changed under it. With two slots a 4K frame can be read while the
// next one is written. The camera scales whatever arrives to the format the consuming app picked.
//
// Who creates it: the DLL. It runs as LOCAL SERVICE, which may create objects in the
// Global\ namespace; a normal desktop app may not. The app therefore only *opens* the
// section, retrying until the camera is in use. When the DLL is loaded in-process (self
// test), it falls back to the Local\ namespace and the app opens that instead.
#pragma once

#include <windows.h>
#include <stdint.h>

namespace bubblelink {

// {1073CFB4-790E-4A97-9389-B6FD0750A4FE}
inline constexpr GUID CLSID_BubbleLinkSource =
    {0x1073CFB4, 0x790E, 0x4A97, {0x93, 0x89, 0xB6, 0xFD, 0x07, 0x50, 0xA4, 0xFE}};
inline constexpr wchar_t kClsidString[] = L"{1073CFB4-790E-4A97-9389-B6FD0750A4FE}";
inline constexpr wchar_t kFriendlyName[] = L"BubbleLink";

// The name changes with the layout so mismatched builds never share a section.
inline constexpr wchar_t kGlobalSectionName[] = L"Global\\BubbleLink_Frames_v3";
inline constexpr wchar_t kLocalSectionName[] = L"Local\\BubbleLink_Frames_v3";

inline constexpr uint32_t kMagic = 0x4D414350;  // "PCAM"
inline constexpr uint32_t kVersion = 3;
inline constexpr uint32_t kMaxWidth = 3840;
inline constexpr uint32_t kMaxHeight = 2160;
inline constexpr uint32_t kMaxFrameBytes = kMaxWidth * kMaxHeight * 3 / 2;  // NV12
inline constexpr int kSlots = 2;
// A frame older than this is considered stale and the camera shows the placeholder.
inline constexpr uint64_t kStaleAfterMs = 1000;

struct SlotInfo {
    volatile LONG64 sequence;  // odd while the slot is being written
    volatile uint32_t width;
    volatile uint32_t height;
};

struct SharedHeader {  // 128 bytes, so frame data stays 64-byte aligned
    uint32_t magic;
    uint32_t version;
    uint32_t maxFrameBytes;
    volatile LONG latest;           // slot holding the newest complete frame
    volatile LONG64 lastWriteTick;  // GetTickCount64() when the last frame was published
    volatile LONG64 framesWritten;
    volatile LONG64 framesRead;     // incremented by the camera, for diagnostics
    SlotInfo slots[kSlots];
    uint8_t reserved[128 - 40 - kSlots * sizeof(SlotInfo)];  // 40 = the fields above
};

static_assert(sizeof(SharedHeader) == 128);
inline constexpr size_t kSectionBytes = sizeof(SharedHeader) + static_cast<size_t>(kSlots) * kMaxFrameBytes;

inline uint8_t* FrameData(SharedHeader* h, int slot) {
    return reinterpret_cast<uint8_t*>(h + 1) + static_cast<size_t>(slot) * kMaxFrameBytes;
}

inline bool HeaderValid(const SharedHeader* h) {
    return h->magic == kMagic && h->version == kVersion && h->maxFrameBytes == kMaxFrameBytes;
}

// Writer side: publish one NV12 frame (width, height even, at most kMaxWidth x kMaxHeight).
inline bool PublishFrame(SharedHeader* h, const uint8_t* nv12, uint32_t width, uint32_t height) {
    if (width > kMaxWidth || height > kMaxHeight || (width | height) & 1) return false;
    const int slot = (InterlockedCompareExchange(&h->latest, 0, 0) + 1) % kSlots;  // the one not being shown
    SlotInfo& s = h->slots[slot];
    InterlockedIncrement64(&s.sequence);  // odd: writing
    s.width = width;
    s.height = height;
    memcpy(FrameData(h, slot), nv12, static_cast<size_t>(width) * height * 3 / 2);
    InterlockedIncrement64(&s.sequence);  // even: done
    InterlockedExchange(&h->latest, slot);
    InterlockedExchange64(&h->lastWriteTick, static_cast<LONG64>(GetTickCount64()));
    InterlockedIncrement64(&h->framesWritten);
    return true;
}

// Reader side: copy the newest frame into dst (capacity >= kMaxFrameBytes) if it is fresh and
// wasn't overwritten while being copied. Returns false otherwise.
inline bool ReadFrame(SharedHeader* h, uint8_t* dst, uint32_t* width, uint32_t* height) {
    if (!HeaderValid(h)) return false;
    LONG64 tick = InterlockedCompareExchange64(&h->lastWriteTick, 0, 0);
    if (tick == 0 || GetTickCount64() - static_cast<uint64_t>(tick) > kStaleAfterMs) return false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const int slot = InterlockedCompareExchange(&h->latest, 0, 0) % kSlots;
        SlotInfo& s = h->slots[slot];
        LONG64 s1 = InterlockedCompareExchange64(&s.sequence, 0, 0);
        if (s1 & 1) { SwitchToThread(); continue; }
        uint32_t w = s.width, hh = s.height;
        if (w == 0 || hh == 0 || w > kMaxWidth || hh > kMaxHeight) return false;
        memcpy(dst, FrameData(h, slot), static_cast<size_t>(w) * hh * 3 / 2);
        MemoryBarrier();
        if (InterlockedCompareExchange64(&s.sequence, 0, 0) == s1) {
            *width = w;
            *height = hh;
            InterlockedIncrement64(&h->framesRead);
            return true;
        }
    }
    return false;
}

inline void InitHeader(SharedHeader* h) {
    h->latest = 0;
    h->maxFrameBytes = kMaxFrameBytes;
    h->version = kVersion;
    MemoryBarrier();
    h->magic = kMagic;
}

}  // namespace bubblelink
