#pragma once

#include "common.h"
#include "nv12_scale.h"
#include "bubblelink_shared.h"

#include <vector>

// Produces NV12 frames for the camera: the latest frame the desktop app published to shared
// memory, scaled to the format the consuming app picked, or a "waiting for phone" placeholder
// when there is none (or it is stale).
class FrameSource {
public:
    FrameSource();
    ~FrameSource();
    FrameSource(const FrameSource&) = delete;
    FrameSource& operator=(const FrameSource&) = delete;

    // Writes exactly width*height*3/2 bytes into dst. Returns true if it was a live frame.
    bool Fill(uint8_t* dst, int width, int height);

private:
    void TryOpenSection();
    void DrawPlaceholder(uint8_t* dst, int width, int height);

    HANDLE m_section = nullptr;
    bubblelink::SharedHeader* m_header = nullptr;
    ULONGLONG m_nextOpenAttempt = 0;
    std::vector<uint8_t> m_incoming;  // last good frame read from the app
    std::vector<uint8_t> m_scratch;   // read target; swapped with m_incoming on success
    uint32_t m_lastWidth = 0, m_lastHeight = 0;
    ULONGLONG m_lastGoodTick = 0;
    nv12::Scaler m_scaler;
    std::vector<uint8_t> m_background;
    int m_bgWidth = 0, m_bgHeight = 0;
    uint64_t m_placeholderFrames = 0;
};
