#include "FrameSource.h"

#include "nv12_draw.h"

#include <sddl.h>
#include <stdio.h>

#include <algorithm>

using namespace bubblelink;

namespace {

// SYSTEM, LOCAL SERVICE, Administrators and any signed-in user may read/write the section.
constexpr wchar_t kSectionSddl[] = L"D:P(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GA;;;AU)";

HANDLE CreateSection(const wchar_t* name) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(kSectionSddl, SDDL_REVISION_1, &sd, nullptr))
        return nullptr;
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                  static_cast<DWORD>(kSectionBytes), name);
    LocalFree(sd);
    return h;
}

}  // namespace

FrameSource::FrameSource() : m_incoming(kMaxFrameBytes), m_scratch(kMaxFrameBytes) {}

FrameSource::~FrameSource() {
    if (m_header) UnmapViewOfFile(m_header);
    if (m_section) CloseHandle(m_section);
}

void FrameSource::TryOpenSection() {
    ULONGLONG now = GetTickCount64();
    if (m_header || now < m_nextOpenAttempt) return;
    m_nextOpenAttempt = now + 1000;

    // Inside Frame Server (LOCAL SERVICE) Global\ works; in an ordinary process it is
    // denied and we fall back to Local\ (used by the in-process self test).
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kGlobalSectionName);
    if (!h) h = CreateSection(kGlobalSectionName);
    if (!h) h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kLocalSectionName);
    if (!h) h = CreateSection(kLocalSectionName);
    if (!h) return;

    auto* header = static_cast<SharedHeader*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, kSectionBytes));
    if (!header) {
        CloseHandle(h);
        return;
    }
    if (header->magic != kMagic) InitHeader(header);  // fresh section (zero-filled)
    m_section = h;
    m_header = header;
}

bool FrameSource::Fill(uint8_t* dst, int width, int height) {
    TryOpenSection();
    uint32_t w = 0, h = 0;
    const ULONGLONG now = GetTickCount64();
    if (m_header && ReadFrame(m_header, m_scratch.data(), &w, &h)) {
        m_incoming.swap(m_scratch);
        m_lastWidth = w;
        m_lastHeight = h;
        m_lastGoodTick = now;
    }
    // A missed read (the app was mid-write) repeats the previous frame rather than flashing the
    // placeholder; only a phone that stopped sending gets the placeholder.
    if (m_lastGoodTick != 0 && now - m_lastGoodTick <= kStaleAfterMs) {
        m_scaler.Fit(m_incoming.data(), static_cast<int>(m_lastWidth), static_cast<int>(m_lastHeight), dst, width, height);
        return true;
    }
    DrawPlaceholder(dst, width, height);
    return false;
}

void FrameSource::DrawPlaceholder(uint8_t* dst, int w, int h) {
    const double s = h / 1080.0;  // layout is designed at 1080p and scaled
    auto px = [s](double v) { return std::max(1, static_cast<int>(v * s + 0.5)); };

    if (m_bgWidth != w || m_bgHeight != h) {
        // Static part, drawn once per output size.
        m_background.assign(static_cast<size_t>(w) * h * 3 / 2, 0);
        uint8_t* f = m_background.data();
        nv12::FillRect(f, w, h, 0, 0, w, h, nv12::FromRgb(24, 28, 36));
        const nv12::Yuv bars[] = {nv12::FromRgb(192, 192, 192), nv12::FromRgb(192, 192, 0),
                                  nv12::FromRgb(0, 192, 192),   nv12::FromRgb(0, 192, 0),
                                  nv12::FromRgb(192, 0, 192),   nv12::FromRgb(192, 0, 0),
                                  nv12::FromRgb(0, 0, 192)};
        const int barW = w / 7, barH = px(120);
        for (int i = 0; i < 7; ++i) nv12::FillRect(f, w, h, i * barW, h - barH, barW + 2, barH, bars[i]);
        nv12::DrawTextCentered(f, w, h, px(300), px(24), "BUBBLELINK", nv12::FromRgb(240, 240, 240));
        nv12::DrawTextCentered(f, w, h, px(560), px(8), "WAITING FOR PHONE", nv12::FromRgb(150, 160, 175));
        m_bgWidth = w;
        m_bgHeight = h;
    }
    memcpy(dst, m_background.data(), m_background.size());
    const uint64_t n = m_placeholderFrames++;

    // A box sliding left-right so a frozen pipeline is obvious.
    const int margin = px(160), box = px(80);
    const int span = std::max(1, w - 2 * margin - box);
    int pos = static_cast<int>(n * px(12) % (2 * span));
    if (pos > span) pos = 2 * span - pos;
    nv12::FillRect(dst, w, h, margin + pos, px(720), box, box, nv12::FromRgb(255, 170, 40));

    char counter[32];
    snprintf(counter, sizeof(counter), "%llu", static_cast<unsigned long long>(n));
    nv12::DrawText(dst, w, h, px(40), px(40), px(4), counter, nv12::FromRgb(110, 120, 135));
}
