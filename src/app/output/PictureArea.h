// Teams-to-HDMIOutput-Tool - finds the active picture inside a frame (black bars left and right)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
//
// Teams sends a portrait video (smartphone) inside the 16:9 mode of the device, with black bars at the
// sides. Filling the screen would zoom into it ("only the nose"). This looks at a few rows of the raw
// frame only (no full scan, no conversion) and returns where the picture between the bars is.
#pragma once

#include "../../common/SharedProtocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace thdmi {

// 8 bit luma of pixel x in a row (approximate for RGB; enough to tell black from picture)
inline int lumaAt(const uint8_t* row, uint32_t format, int x)
{
    switch (format) {
    case shm::PixUYVY8:
        return row[size_t(x) * 2 + 1];
    case shm::PixV210: {
        // 6 pixels in 4 little-endian words: Y0 w0[10..19], Y1 w1[0..9], Y2 w1[20..29],
        // Y3 w2[10..19], Y4 w3[0..9], Y5 w3[20..29]
        const uint8_t* b = row + size_t(x / 6) * 16;
        static const int word[6] = {0, 1, 1, 2, 3, 3};
        static const int shift[6] = {10, 0, 20, 10, 0, 20};
        const int k = x % 6;
        const uint8_t* p = b + word[k] * 4;
        const uint32_t w = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        return int((w >> shift[k]) & 0x3ff) >> 2;
    }
    case shm::PixBGRA8: {
        const uint8_t* p = row + size_t(x) * 4; // B G R A
        return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
    }
    case shm::PixARGB8: {
        const uint8_t* p = row + size_t(x) * 4; // A R G B
        return (p[1] * 77 + p[2] * 150 + p[3] * 29) >> 8;
    }
    default:
        return 0;
    }
}

struct ActiveArea {
    int left = -1, right = -1;  // outermost columns with picture over all sampled rows, -1 = all black
    bool symmetric = false;     // bars left and right about equally wide (pillarbox)
    bool valid() const { return right >= left && left >= 0; }
    int width() const { return valid() ? right - left + 1 : 0; }
};

// Samples 16 rows spread over the middle 80 % of the height and scans each from both edges until the
// luma is above `threshold` (32: black in limited range 16 and full range 0, with compression noise).
inline ActiveArea findActiveArea(const uint8_t* data, uint32_t format, int w, int h, int rowBytes, int threshold = 32)
{
    ActiveArea a;
    if (!data || w < 16 || h < 16)
        return a;
    int left = w, right = -1;
    constexpr int kRows = 16;
    for (int r = 0; r < kRows; ++r) {
        const int y = std::min(h - 1, h / 10 + (h * 8 / 10) * r / (kRows - 1));
        const uint8_t* row = data + size_t(y) * size_t(rowBytes);
        for (int x = 0; x < left; ++x)
            if (lumaAt(row, format, x) > threshold) {
                left = x;
                break;
            }
        for (int x = w - 1; x > right; --x)
            if (lumaAt(row, format, x) > threshold) {
                right = x;
                break;
            }
    }
    if (right < left)
        return a; // everything black: dark scene or no picture, no decision
    a.left = left;
    a.right = right;
    const int barL = left, barR = w - 1 - right;
    a.symmetric = std::abs(barL - barR) <= w / 40 + 8; // centred within 2.5 % of the width
    return a;
}

// Width of the picture between symmetric bars (the full width when the bars are not symmetric),
// -1 when no decision is possible.
inline int activeWidth(const uint8_t* data, uint32_t format, int w, int h, int rowBytes, int threshold = 32)
{
    const ActiveArea a = findActiveArea(data, format, w, h, rowBytes, threshold);
    if (!a.valid())
        return -1;
    return a.symmetric ? a.width() : w;
}

// true when the frame should never be filled or stretched: portrait frame, or a portrait / nearly square
// picture with black bars inside a landscape frame (active aspect below 1.2)
inline bool looksPortrait(int activeW, int w, int h)
{
    if (h > w)
        return true;
    return activeW > 0 && h > 0 && double(activeW) / double(h) < 1.2;
}

} // namespace thdmi
