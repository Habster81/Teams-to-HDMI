// Teams-to-HDMIOutput-Tool - pixel format conversion to 8 bit BGRA (BT.709, video levels)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#include "Convert.h"

#include "../../common/SharedProtocol.h"

#include <cstring>

namespace thdmi {

namespace {

// BT.709 limited range -> full range RGB, fixed point (x256)
struct YuvTable {
    int y[256], rv[256], gu[256], gv[256], bu[256];
    YuvTable()
    {
        for (int i = 0; i < 256; ++i) {
            y[i] = 298 * (i - 16);
            rv[i] = 459 * (i - 128);
            gu[i] = -55 * (i - 128);
            gv[i] = -136 * (i - 128);
            bu[i] = 541 * (i - 128);
        }
    }
};
const YuvTable& table()
{
    static const YuvTable t;
    return t;
}

inline uint8_t clamp8(int v)
{
    v = (v + 128) >> 8;
    return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v);
}

inline void yuvToBgra(const YuvTable& t, int Y, int U, int V, uint8_t* out)
{
    const int y = t.y[Y];
    out[0] = clamp8(y + t.bu[U]);
    out[1] = clamp8(y + t.gu[U] + t.gv[V]);
    out[2] = clamp8(y + t.rv[V]);
    out[3] = 255;
}

void uyvy(const uint8_t* src, int w, int h, int sr, uint8_t* dst, int dr)
{
    const YuvTable& t = table();
    for (int row = 0; row < h; ++row) {
        const uint8_t* s = src + size_t(row) * sr;
        uint8_t* d = dst + size_t(row) * dr;
        int x = 0;
        for (; x + 1 < w; x += 2, s += 4, d += 8) {
            yuvToBgra(t, s[1], s[0], s[2], d);
            yuvToBgra(t, s[3], s[0], s[2], d + 4);
        }
        if (x < w)
            yuvToBgra(t, s[1], s[0], s[2], d);
    }
}

void v210(const uint8_t* src, int w, int h, int sr, uint8_t* dst, int dr)
{
    const YuvTable& t = table();
    for (int row = 0; row < h; ++row) {
        const uint32_t* s = reinterpret_cast<const uint32_t*>(src + size_t(row) * sr);
        uint8_t* d = dst + size_t(row) * dr;
        for (int x = 0; x < w; x += 6, s += 4) {
            // 4 words carry 6 pixels: Cb0 Y0 Cr0 | Y1 Cb1 Y2 | Cr1 Y3 Cb2 | Y4 Cr2 Y5 (10 bit each)
            const uint32_t w0 = s[0], w1 = s[1], w2 = s[2], w3 = s[3];
            const int cb0 = (w0 & 0x3ff) >> 2, y0 = ((w0 >> 10) & 0x3ff) >> 2, cr0 = ((w0 >> 20) & 0x3ff) >> 2;
            const int y1 = (w1 & 0x3ff) >> 2, cb1 = ((w1 >> 10) & 0x3ff) >> 2, y2 = ((w1 >> 20) & 0x3ff) >> 2;
            const int cr1 = (w2 & 0x3ff) >> 2, y3 = ((w2 >> 10) & 0x3ff) >> 2, cb2 = ((w2 >> 20) & 0x3ff) >> 2;
            const int y4 = (w3 & 0x3ff) >> 2, cr2 = ((w3 >> 10) & 0x3ff) >> 2, y5 = ((w3 >> 20) & 0x3ff) >> 2;
            const int ys[6] = {y0, y1, y2, y3, y4, y5};
            const int us[3] = {cb0, cb1, cb2};
            const int vs[3] = {cr0, cr1, cr2};
            for (int i = 0; i < 6 && x + i < w; ++i)
                yuvToBgra(t, ys[i], us[i / 2], vs[i / 2], d + (x + i) * 4);
        }
    }
}

} // namespace

bool convertToBgra(const uint8_t* src, uint32_t format, int width, int height, int srcRowBytes, uint8_t* dst,
                   int dstRowBytes)
{
    switch (format) {
    case shm::PixUYVY8:
        uyvy(src, width, height, srcRowBytes, dst, dstRowBytes);
        return true;
    case shm::PixV210:
        v210(src, width, height, srcRowBytes, dst, dstRowBytes);
        return true;
    case shm::PixBGRA8:
        for (int y = 0; y < height; ++y) {
            const uint8_t* s = src + size_t(y) * srcRowBytes;
            uint8_t* d = dst + size_t(y) * dstRowBytes;
            memcpy(d, s, size_t(width) * 4);
            for (int x = 0; x < width; ++x)
                d[x * 4 + 3] = 255; // Teams may leave alpha at 0; the output is always opaque
        }
        return true;
    case shm::PixARGB8:
        for (int y = 0; y < height; ++y) {
            const uint8_t* s = src + size_t(y) * srcRowBytes;
            uint8_t* d = dst + size_t(y) * dstRowBytes;
            for (int x = 0; x < width; ++x, s += 4, d += 4) {
                d[0] = s[3];
                d[1] = s[2];
                d[2] = s[1];
                d[3] = 255;
            }
        }
        return true;
    default:
        return false;
    }
}

} // namespace thdmi
