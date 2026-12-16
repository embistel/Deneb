#pragma once

// A Fujifilm X-Trans RAW developed on the GPU (shaders/xtrans_cs.hlsl): LibRaw's one-pass Markesteijn demosaic and the
// steps around it, with the same results. codec/raw.cpp works out on the CPU what LibRaw would from the file (black,
// white balance, colour) and hands it over here.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace deneb {

struct Image;
struct LensWarp;

struct XTransJob {
    uint32_t width = 0, height = 0;      // LibRaw's visible area
    const uint16_t* rawRows = nullptr;   // the start of its first row in LibRaw's unpacked raw_image
    uint32_t rawPitch = 0;               // bytes from one row of it to the next
    uint32_t rawLeft = 0;                // the visible area's first column in those rows
    uint8_t cfa[6][6] = {};              // colour of each site: 0 R, 1 G, 2 B
    int sgRow = 0, sgCol = 0;            // the solitary green's row and column, modulo 3
    int8_t hex[3][3][8][2] = {};         // LibRaw's allhex: (column, row) offsets
    uint16_t black[6][6] = {};           // black level per site (the colour's, as copy_bayer takes it off)
    int32_t pattern[6][6] = {};          // the black left per site for scale_colors, when hasPattern
    bool hasPattern = false;
    float scale[4] = {};                 // LibRaw's scale_mul
    float xyzCam[3][3] = {};             // LibRaw's xyz_cam
    float rgbCam[3][3] = {};             // camera RGB -> linear sRGB (LibRaw's out_cam)
    const std::atomic<bool>* cancel = nullptr;
    // The lens correction to make in the develop, on the GPU (lens_gpu.h), when it fits; else none is made here.
    const LensWarp* lens = nullptr;
};

// Starts making the GPU device on a thread of its own, the first time a file turns out to be X-Trans: it is ready by
// the time LibRaw has unpacked the file (making it takes about as long on some PCs).
void PrepareXTransGpu();

// The viewer: no device is made from HoldXTransGpu until ReleaseXTransGpu, called once the window's own Direct3D
// device is up. A device made beside the first frame would stall it (the driver's start-up holds the loader lock),
// and one made after the window's takes a fraction of the time (the driver is loaded by then). Developing waits.
void HoldXTransGpu();
void ReleaseXTransGpu();

// Develops job into out: RGBA16, linear sRGB as LibRaw's convert_to_rgb leaves it (before the tone curve). false: no
// GPU here, or it failed or was cancelled (err says which); the caller then leaves the file to LibRaw. lensDone: the
// picture is corrected for job.lens too (else the caller corrects it, when it asked for that).
bool DevelopXTransGpu(const XTransJob& job, Image& out, std::string& err, bool* lensDone = nullptr);

// Runs fn on that device (made if need be, as DevelopXTransGpu makes it), alone on it: a RAW's other work on the GPU
// (lens_gpu.cpp). false: no GPU here, cancelled while the device was held, or fn failed (err says which).
bool RunOnRawGpu(const std::atomic<bool>* cancel,
                 const std::function<bool(ID3D11Device*, ID3D11DeviceContext*, std::string&)>& fn, std::string& err);

}  // namespace deneb
