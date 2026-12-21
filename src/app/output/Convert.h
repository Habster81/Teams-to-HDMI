// Teams-to-HDMIOutput-Tool - pixel format conversion to 8 bit BGRA (BT.709, video levels)
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

#include <cstdint>

namespace thdmi {

// src: frame as delivered by Teams; dst: width*4 bytes per row.
// format: shm::PixelFormat (UYVY8, V210, BGRA8, ARGB8). Returns false for unknown formats.
bool convertToBgra(const uint8_t* src, uint32_t format, int width, int height, int srcRowBytes, uint8_t* dst,
                   int dstRowBytes);

} // namespace thdmi
