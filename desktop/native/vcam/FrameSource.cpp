#include "FrameSource.h"

#include "nv12_draw.h"

#include <sddl.h>
#include <stdio.h>

using namespace phonecam;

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

FrameSource::FrameSource() : m_background(kFrameBytes) {
    // Static part of the placeholder, drawn once.
    uint8_t* f = m_background.data();
    const int w = kWidth, h = kHeight;
    nv12::FillRect(f, w, h, 0, 0, w, h, nv12::FromRgb(24, 28, 36));

    const nv12::Yuv bars[] = {nv12::FromRgb(192, 192, 192), nv12::FromRgb(192, 192, 0),
                              nv12::FromRgb(0, 192, 192),   nv12::FromRgb(0, 192, 0),
                              nv12::FromRgb(192, 0, 192),   nv12::FromRgb(192, 0, 0),
                              nv12::FromRgb(0, 0, 192)};
    const int barW = w / 7;
    for (int i = 0; i < 7; ++i) nv12::FillRect(f, w, h, i * barW, h - 120, barW + 2, 120, bars[i]);

    nv12::DrawTextCentered(f, w, h, 300, 24, "PHONECAM", nv12::FromRgb(240, 240, 240));
    nv12::DrawTextCentered(f, w, h, 560, 8, "WAITING FOR PHONE", nv12::FromRgb(150, 160, 175));
}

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

bool FrameSource::Fill(uint8_t* dst) {
    TryOpenSection();
    if (m_header && ReadFrame(m_header, dst)) return true;
    DrawPlaceholder(dst);
    return false;
}

void FrameSource::DrawPlaceholder(uint8_t* dst) {
    memcpy(dst, m_background.data(), kFrameBytes);
    const int w = kWidth, h = kHeight;
    const uint64_t n = m_placeholderFrames++;

    // A box sliding left-right so a frozen pipeline is obvious.
    const int span = w - 2 * 160 - 80;
    int pos = static_cast<int>(n * 12 % (2 * span));
    if (pos > span) pos = 2 * span - pos;
    nv12::FillRect(dst, w, h, 160 + pos, 720, 80, 80, nv12::FromRgb(255, 170, 40));

    char counter[32];
    snprintf(counter, sizeof(counter), "%llu", static_cast<unsigned long long>(n));
    nv12::DrawText(dst, w, h, 40, 40, 4, counter, nv12::FromRgb(110, 120, 135));
}
