// Tiny header-only NV12 drawing helpers: solid rectangles and a 5x7 bitmap font.
// Used for the "waiting for phone" placeholder frame and for test feeds.
#pragma once

#include <stdint.h>
#include <string.h>
#include <algorithm>

namespace nv12 {

struct Yuv {
    uint8_t y, u, v;
};

// BT.601 limited range, matching what most webcams emit.
inline Yuv FromRgb(int r, int g, int b) {
    auto clamp = [](int x) { return static_cast<uint8_t>(std::clamp(x, 0, 255)); };
    return {clamp(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16),
            clamp(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128),
            clamp(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128)};
}

inline void FillRect(uint8_t* frame, int w, int h, int x, int y, int rw, int rh, Yuv c) {
    int x0 = std::max(0, x) & ~1, y0 = std::max(0, y) & ~1;
    int x1 = std::min(w, x + rw), y1 = std::min(h, y + rh);
    if (x0 >= x1 || y0 >= y1) return;
    for (int row = y0; row < y1; ++row) memset(frame + row * w + x0, c.y, x1 - x0);
    uint8_t* uv = frame + w * h;
    for (int row = y0 / 2; row < (y1 + 1) / 2; ++row) {
        uint8_t* p = uv + row * w;
        for (int col = x0; col < x1; col += 2) {
            p[col] = c.u;
            p[col + 1] = c.v;
        }
    }
}

// 5x7 glyphs, one byte per row, bit 4 = leftmost pixel.
inline const uint8_t* Glyph(char ch) {
    static const uint8_t kSpace[7] = {0, 0, 0, 0, 0, 0, 0};
    struct Entry { char c; uint8_t rows[7]; };
    static const Entry kGlyphs[] = {
        {'A', {0b01110, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}},
        {'B', {0b11110, 0b10001, 0b10001, 0b11110, 0b10001, 0b10001, 0b11110}},
        {'C', {0b01110, 0b10001, 0b10000, 0b10000, 0b10000, 0b10001, 0b01110}},
        {'D', {0b11110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b11110}},
        {'E', {0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b11111}},
        {'F', {0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b10000}},
        {'G', {0b01110, 0b10001, 0b10000, 0b10111, 0b10001, 0b10001, 0b01111}},
        {'H', {0b10001, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}},
        {'I', {0b01110, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}},
        {'K', {0b10001, 0b10010, 0b10100, 0b11000, 0b10100, 0b10010, 0b10001}},
        {'L', {0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b11111}},
        {'M', {0b10001, 0b11011, 0b10101, 0b10101, 0b10001, 0b10001, 0b10001}},
        {'N', {0b10001, 0b11001, 0b10101, 0b10011, 0b10001, 0b10001, 0b10001}},
        {'O', {0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}},
        {'P', {0b11110, 0b10001, 0b10001, 0b11110, 0b10000, 0b10000, 0b10000}},
        {'R', {0b11110, 0b10001, 0b10001, 0b11110, 0b10100, 0b10010, 0b10001}},
        {'S', {0b01111, 0b10000, 0b10000, 0b01110, 0b00001, 0b00001, 0b11110}},
        {'T', {0b11111, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100}},
        {'U', {0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}},
        {'W', {0b10001, 0b10001, 0b10001, 0b10101, 0b10101, 0b10101, 0b01010}},
        {'0', {0b01110, 0b10001, 0b10011, 0b10101, 0b11001, 0b10001, 0b01110}},
        {'1', {0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}},
        {'2', {0b01110, 0b10001, 0b00001, 0b00010, 0b00100, 0b01000, 0b11111}},
        {'3', {0b11111, 0b00010, 0b00100, 0b00010, 0b00001, 0b10001, 0b01110}},
        {'4', {0b00010, 0b00110, 0b01010, 0b10010, 0b11111, 0b00010, 0b00010}},
        {'5', {0b11111, 0b10000, 0b11110, 0b00001, 0b00001, 0b10001, 0b01110}},
        {'6', {0b00110, 0b01000, 0b10000, 0b11110, 0b10001, 0b10001, 0b01110}},
        {'7', {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b01000, 0b01000}},
        {'8', {0b01110, 0b10001, 0b10001, 0b01110, 0b10001, 0b10001, 0b01110}},
        {'9', {0b01110, 0b10001, 0b10001, 0b01111, 0b00001, 0b00010, 0b01100}},
        {'.', {0, 0, 0, 0, 0, 0b01100, 0b01100}},
        {'-', {0, 0, 0, 0b11111, 0, 0, 0}},
    };
    for (const auto& g : kGlyphs)
        if (g.c == ch) return g.rows;
    return kSpace;
}

inline int TextWidth(const char* text, int scale) {
    int n = static_cast<int>(strlen(text));
    return n == 0 ? 0 : (n * 6 - 1) * scale;
}

inline void DrawText(uint8_t* frame, int w, int h, int x, int y, int scale, const char* text, Yuv c) {
    for (const char* p = text; *p; ++p, x += 6 * scale) {
        const uint8_t* rows = Glyph(*p);
        for (int r = 0; r < 7; ++r)
            for (int col = 0; col < 5; ++col)
                if (rows[r] & (0x10 >> col))
                    FillRect(frame, w, h, x + col * scale, y + r * scale, scale, scale, c);
    }
}

inline void DrawTextCentered(uint8_t* frame, int w, int h, int y, int scale, const char* text, Yuv c) {
    DrawText(frame, w, h, (w - TextWidth(text, scale)) / 2, y, scale, text, c);
}

}  // namespace nv12
