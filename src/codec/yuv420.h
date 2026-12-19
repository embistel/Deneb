#pragma once
// 8-bit 4:2:0 YCbCr made into RGBA as libavif makes it through libyuv (I420ToARGBMatrixFilter, bilinear chroma), in
// bands side by side: AVIF and HEIC on the CPU (codec/avif.cpp, codec/heif.cpp), and the same numbers for the
// integrated GPU's passes that make the same pixels (shaders/nv12_cs.hlsl, shaders/heic_cs.hlsl).
#include "image.h"

#include <cstdint>

namespace libyuv {
struct YuvConstants;
}

namespace deneb {

// libyuv's fixed-point constants (row_common.cc, YUVCONSTANTSBODY) as numbers: Y scale and bias, U to B, U to G,
// V to G, V to R.
struct YuvFixed {
    int yg, yb, ub, ug, vg, vr;
};

// libyuv's constants for an 8-bit picture of this matrix (ITU-T H.273 MatrixCoefficients) and range, as libavif picks
// them for RGBA (reformat_libyuv.c: libyuv's ABGR with U and V swapped, so the Yvu set): BT.709; BT.601, BT.470BG
// and unspecified; BT.2020 NCL. Null for any other matrix. k: the same constants as numbers.
const libyuv::YuvConstants* LibyuvConstants(uint32_t matrix, bool fullRange, YuvFixed* k = nullptr);

// The w x h picture's planes into out's rows (out allocated for it: RGBA, 8-bit), with libyuv's bilinear chroma, in
// bands side by side; the rows at the bands' edges made again as the whole picture has them, so the pixels are one
// libyuv call's to the bit. False when libyuv failed.
bool I420ToRgbaBands(const uint8_t* y, int yStride, const uint8_t* u, int uStride, const uint8_t* v, int vStride, uint32_t w,
                     uint32_t h, const libyuv::YuvConstants* k, Image& out);

} // namespace deneb
