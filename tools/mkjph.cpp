// deneb-mkjph: encodes images to lossless HTJ2K .jph with nvJPEG2000, using the same parameters as
// Luciora's Htj2kCodec (reversible 5/3, 64x64 code blocks, RPCL, up to 5 levels, 4096x4096 tiles, raw J2K
// codestream wrapped in jph boxes). Used to produce test files identical in structure to Luciora output.
//   deneb-mkjph <input image> <output.jph> [--tile N] [--repeat N]
// --repeat N: encode N times and report the best encode time (the first includes nvJPEG2000's lazy setup).
#include "codec/codec.h"
#include "util.h"

#include <cuda_runtime_api.h>
#include <nvjpeg2k.h>

#include <algorithm>
#include <cstdio>
#include <vector>

using namespace deneb;

static void Put32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back(uint8_t(x >> 24)); v.push_back(uint8_t(x >> 16)); v.push_back(uint8_t(x >> 8)); v.push_back(uint8_t(x));
}
static void PutType(std::vector<uint8_t>& v, const char* t) { v.insert(v.end(), t, t + 4); }

#define CHECK(x) do { auto _s = (x); if (int(_s) != 0) { fprintf(stderr, "%s failed (%d)\n", #x, int(_s)); return 1; } } while (0)

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: deneb-mkjph <input> <output.jph> [--tile N]\n"); return 2; }
    uint32_t tile = 4096;
    int repeat = 1;
    for (int i = 3; i + 1 < argc; ++i) {
        if (!wcscmp(argv[i], L"--tile")) tile = uint32_t(_wtoi(argv[i + 1]));
        if (!wcscmp(argv[i], L"--repeat")) repeat = std::max(1, _wtoi(argv[i + 1]));
    }
    std::string err;
    DecodeOptions opt;
    opt.computeStats = false;
    ImagePtr img = DecodeFile(argv[1], err, opt);
    if (!img) { fprintf(stderr, "decode failed: %s\n", err.c_str()); return 1; }
    if (img->type == PixelType::F32) { fprintf(stderr, "float images are not supported\n"); return 1; }
    const uint32_t nc = img->srcChannels == 3 ? 3 : img->srcChannels == 1 ? 1 : img->channels;
    const uint32_t prec = img->type == PixelType::U8 ? 8 : img->bitDepth;
    const size_t bps = BytesPerSample(img->type);
    const uint32_t w = img->width, h = img->height;

    // Planar device buffers.
    std::vector<void*> planes(nc);
    std::vector<size_t> pitches(nc, size_t(w) * bps);
    std::vector<uint8_t> host(size_t(w) * h * bps);
    CHECK(cudaFree(nullptr));  // CUDA context creation, kept out of the upload time
    double uploadMs = 0;
    for (uint32_t c = 0; c < nc; ++c) {
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                std::memcpy(&host[(size_t(y) * w + x) * bps], img->Row(y) + (size_t(x) * img->channels + c) * bps, bps);
        CHECK(cudaMalloc(&planes[c], host.size()));
        const double t0 = NowMs();
        CHECK(cudaMemcpy(planes[c], host.data(), host.size(), cudaMemcpyHostToDevice));
        uploadMs += NowMs() - t0;
    }
    nvjpeg2kEncoder_t enc;
    nvjpeg2kEncodeState_t state;
    nvjpeg2kEncodeParams_t params;
    CHECK(nvjpeg2kEncoderCreateSimple(&enc));
    CHECK(nvjpeg2kEncodeStateCreate(enc, &state));
    CHECK(nvjpeg2kEncodeParamsCreate(&params));
    std::vector<nvjpeg2kImageComponentInfo_t> comps(nc, nvjpeg2kImageComponentInfo_t{w, h, uint8_t(prec), 0});
    nvjpeg2kEncodeConfig_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.stream_type = NVJPEG2K_STREAM_J2K;
    cfg.color_space = nc >= 3 ? NVJPEG2K_COLORSPACE_SRGB : NVJPEG2K_COLORSPACE_GRAY;
    cfg.rsiz = NVJPEG2K_RSIZ_HT;
    cfg.image_width = w;
    cfg.image_height = h;
    if (w > tile || h > tile) {
        cfg.enable_tiling = 1;
        cfg.tile_width = std::min(w, tile);
        cfg.tile_height = std::min(h, tile);
    }
    cfg.num_components = nc;
    cfg.image_comp_info = comps.data();
    cfg.prog_order = NVJPEG2K_RPCL;
    cfg.num_layers = 1;
    cfg.mct_mode = nc >= 3 ? 1 : 0;
    const uint32_t minSide = std::min(cfg.enable_tiling ? cfg.tile_width : w, cfg.enable_tiling ? cfg.tile_height : h);
    uint32_t res = 1;
    while (res < 6 && (minSide >> res) >= 1) ++res;
    cfg.num_resolutions = res;
    cfg.code_block_w = 64;
    cfg.code_block_h = 64;
    cfg.encode_modes = NVJPEG2K_MODE_HT;
    cfg.irreversible = 0;
    CHECK(nvjpeg2kEncodeParamsSetEncodeConfig(params, &cfg));
    nvjpeg2kImage_t in{planes.data(), pitches.data(), bps == 2 ? NVJPEG2K_UINT16 : NVJPEG2K_UINT8, nc};
    size_t len = 0;
    std::vector<uint8_t> cs;
    double first = 0, best = 1e30;
    for (int r = 0; r < repeat; ++r) {
        const double t0 = NowMs();  // encode + bitstream download to the host
        CHECK(nvjpeg2kEncode(enc, state, params, &in, nullptr));
        CHECK(cudaDeviceSynchronize());
        CHECK(nvjpeg2kEncodeRetrieveBitstream(enc, state, nullptr, &len, nullptr));
        cs.resize(len);
        CHECK(nvjpeg2kEncodeRetrieveBitstream(enc, state, cs.data(), &len, nullptr));
        CHECK(cudaDeviceSynchronize());
        const double t = NowMs() - t0;
        if (r == 0) first = t;
        best = std::min(best, t);
    }

    std::vector<uint8_t> f;
    Put32(f, 12); PutType(f, "jP  "); Put32(f, 0x0D0A870A);
    Put32(f, 20); PutType(f, "ftyp"); PutType(f, "jph "); Put32(f, 0); PutType(f, "jph ");
    Put32(f, 8 + 22 + 15); PutType(f, "jp2h");
    Put32(f, 22); PutType(f, "ihdr"); Put32(f, h); Put32(f, w);
    f.push_back(uint8_t(nc >> 8)); f.push_back(uint8_t(nc)); f.push_back(uint8_t(prec - 1)); f.push_back(7); f.push_back(0); f.push_back(0);
    Put32(f, 15); PutType(f, "colr"); f.push_back(1); f.push_back(0); f.push_back(0); Put32(f, nc >= 3 ? 16 : 17);
    Put32(f, uint32_t(len + 8)); PutType(f, "jp2c");
    f.insert(f.end(), cs.begin(), cs.begin() + len);
    if (!WriteWholeFile(argv[2], f.data(), f.size(), err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
    printf("wrote %s: %ux%u x%u %u-bit, %zu bytes (%.2f:1)\n", WideToUtf8(argv[2]).c_str(), w, h, nc, prec, f.size(),
        double(img->TotalBytes() * nc / img->channels) / f.size());
    printf("upload %.1f ms, encode best %.1f ms (first %.1f ms, %d runs)\n", uploadMs, best, first, repeat);
    return 0;
}
