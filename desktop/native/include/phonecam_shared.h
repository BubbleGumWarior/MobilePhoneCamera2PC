// Contract shared by the virtual camera DLL (runs inside the Windows Frame Server
// service) and the desktop app that feeds it frames.
//
// Transport: one named shared-memory section holding a header plus a single NV12 frame,
// protected by a sequence lock (writer makes `sequence` odd while writing, even when done).
//
// Who creates it: the DLL. It runs as LOCAL SERVICE, which may create objects in the
// Global\ namespace; a normal desktop app may not. The app therefore only *opens* the
// section, retrying until the camera is in use. When the DLL is loaded in-process (self
// test), it falls back to the Local\ namespace and the app opens that instead.
#pragma once

#include <windows.h>
#include <stdint.h>

namespace phonecam {

// {44E3096D-856C-42DD-9F9D-4C51000F6B04}
inline constexpr GUID CLSID_PhoneCamSource =
    {0x44E3096D, 0x856C, 0x42DD, {0x9F, 0x9D, 0x4C, 0x51, 0x00, 0x0F, 0x6B, 0x04}};
inline constexpr wchar_t kClsidString[] = L"{44E3096D-856C-42DD-9F9D-4C51000F6B04}";
inline constexpr wchar_t kFriendlyName[] = L"PhoneCam";

inline constexpr wchar_t kGlobalSectionName[] = L"Global\\PhoneCam_Frames_v1";
inline constexpr wchar_t kLocalSectionName[] = L"Local\\PhoneCam_Frames_v1";

inline constexpr uint32_t kMagic = 0x4D414350;  // "PCAM"
inline constexpr uint32_t kVersion = 1;
inline constexpr uint32_t kWidth = 1920;
inline constexpr uint32_t kHeight = 1080;
inline constexpr uint32_t kFps = 30;
inline constexpr uint32_t kFrameBytes = kWidth * kHeight * 3 / 2;  // NV12
// A frame older than this is considered stale and the camera shows the placeholder.
inline constexpr uint64_t kStaleAfterMs = 1000;

struct SharedHeader {  // 64 bytes, so frame data stays 64-byte aligned
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t frameBytes;
    uint32_t reserved0;
    volatile LONG64 sequence;       // seqlock: odd while a write is in progress
    volatile LONG64 lastWriteTick;  // GetTickCount64() when the last frame was published
    volatile LONG64 framesWritten;
    volatile LONG64 framesRead;     // incremented by the camera, for diagnostics
    uint32_t reserved1[2];
};

static_assert(sizeof(SharedHeader) == 64);
inline constexpr size_t kSectionBytes = sizeof(SharedHeader) + kFrameBytes;

inline uint8_t* FrameData(SharedHeader* h) { return reinterpret_cast<uint8_t*>(h + 1); }

// Writer side: publish one NV12 frame of kFrameBytes.
inline void PublishFrame(SharedHeader* h, const uint8_t* nv12) {
    InterlockedIncrement64(&h->sequence);  // odd: writing
    memcpy(FrameData(h), nv12, kFrameBytes);
    InterlockedExchange64(&h->lastWriteTick, static_cast<LONG64>(GetTickCount64()));
    InterlockedIncrement64(&h->framesWritten);
    InterlockedIncrement64(&h->sequence);  // even: done
}

// Reader side: copy the latest frame if it is fresh and not torn. Returns false otherwise.
inline bool ReadFrame(SharedHeader* h, uint8_t* dst) {
    if (h->magic != kMagic || h->version != kVersion || h->frameBytes != kFrameBytes) return false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        LONG64 s1 = InterlockedCompareExchange64(&h->sequence, 0, 0);
        if (s1 & 1) { YieldProcessor(); continue; }
        LONG64 tick = InterlockedCompareExchange64(&h->lastWriteTick, 0, 0);
        if (tick == 0 || GetTickCount64() - static_cast<uint64_t>(tick) > kStaleAfterMs) return false;
        memcpy(dst, FrameData(h), kFrameBytes);
        MemoryBarrier();
        LONG64 s2 = InterlockedCompareExchange64(&h->sequence, 0, 0);
        if (s1 == s2) {
            InterlockedIncrement64(&h->framesRead);
            return true;
        }
    }
    return false;
}

inline void InitHeader(SharedHeader* h) {
    h->width = kWidth;
    h->height = kHeight;
    h->frameBytes = kFrameBytes;
    h->version = kVersion;
    MemoryBarrier();
    h->magic = kMagic;
}

}  // namespace phonecam
