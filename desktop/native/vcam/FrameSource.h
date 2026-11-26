#pragma once

#include "common.h"
#include "phonecam_shared.h"

#include <vector>

// Produces NV12 frames for the camera: the latest frame the desktop app published to
// shared memory, or a "waiting for phone" placeholder when there is none (or it is stale).
class FrameSource {
public:
    FrameSource();
    ~FrameSource();
    FrameSource(const FrameSource&) = delete;
    FrameSource& operator=(const FrameSource&) = delete;

    // Writes exactly phonecam::kFrameBytes into dst. Returns true if it was a live frame.
    bool Fill(uint8_t* dst);

private:
    void TryOpenSection();
    void DrawPlaceholder(uint8_t* dst);

    HANDLE m_section = nullptr;
    phonecam::SharedHeader* m_header = nullptr;
    ULONGLONG m_nextOpenAttempt = 0;
    std::vector<uint8_t> m_background;
    uint64_t m_placeholderFrames = 0;
};
