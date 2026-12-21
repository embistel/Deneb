#pragma once
// Gain maps (ISO 21496-1; Adobe's hdrgm and Google's UltraHDR JPEG, AVIF's tmap item): a file's SDR picture, the
// base, which any viewer shows, and a smaller map of how much brighter each place is in the HDR picture it was made
// from. An HDR display shows the base brightened by the map, as far as its headroom (peak over SDR white) reaches:
// all of it from the file's alternate headroom up, none at or below its base headroom, in between in proportion.
//
// Deneb decodes the base, and notes that the file has a map (Image::gainMap). Only on an HDR display
// (DecodeOptions::hdrHeadroom) is the image decoded again as its HDR rendition: the base made linear light, in its
// own primaries (or BT.2020 when an ICC profile describes it), multiplied by the map per channel, 1.0 the display's SDR
// white. The SDR display, thumbnails, Save, Copy and Batch keep the base: the file's own picture.
#include "codec/codec.h"

namespace deneb {

struct GainMapMeta {
    // Per channel (one map channel: the same three): the map's range in log2 of the gain, the gamma it was encoded
    // with, and the offsets added to the base and taken from the result (ISO 21496-1's k_sdr / k_hdr).
    float gainMin[3] = {0, 0, 0}, gainMax[3] = {1, 1, 1}, gamma[3] = {1, 1, 1};
    float baseOffset[3] = {1.0f / 64, 1.0f / 64, 1.0f / 64}, altOffset[3] = {1.0f / 64, 1.0f / 64, 1.0f / 64};
    float baseHeadroom = 0, altHeadroom = 1;  // log2: the base's (0, SDR) and the HDR picture's
    bool useBaseColorSpace = true;            // the map applies in the base's primaries (else in altPrimaries)
    uint8_t altPrimaries = 2;                 // CICP of the HDR picture's primaries (2: unspecified)
    const char* from = "";                    // where it was read: "tmap item", "ISO 21496-1", "hdrgm XMP"
};

// The share of the map that a display of headroom (log2) shows: 0 the base, 1 the alternate picture.
float GainMapWeight(const GainMapMeta& m, float headroom);

// After a JPEG or AVIF decode (codec.cpp): Image::gainMap and gainMapHeadroom set, and the pixels replaced by the HDR
// rendition when opt.hdrHeadroom asks for it and the map adds anything there. Nothing changes for other files.
void ApplyGainMap(const uint8_t* data, size_t size, FileFormat f, Image& img, const DecodeOptions& opt);

// codec/avif.cpp: the gain map of an AVIF, decoded alone (its pixels as libavif makes RGB of them, turned and mirrored
// as the base is) and its metadata. false: err says why.
bool AvifGainMap(const uint8_t* data, size_t size, Image& map, GainMapMeta& meta, std::string& err);

}  // namespace deneb
