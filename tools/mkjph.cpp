// deneb-mkjph: encodes images to lossless HTJ2K .jph with nvJPEG2000, using the same parameters as
// Luciora's Htj2kCodec (reversible 5/3, 64x64 code blocks, RPCL, up to 5 levels, 4096x4096 tiles, raw J2K
// codestream wrapped in jph boxes; codec/nvj2k.cpp). Used to produce test files identical in structure to
// Luciora output.
//   deneb-mkjph <input image> <output.jph> [--tile N] [--repeat N]
// --repeat N: encode N times and report the best encode time (the first includes nvJPEG2000's lazy setup).
#include "codec/codec.h"
#include "codec/nvj2k.h"
#include "util.h"

#include <algorithm>
#include <cstdio>

using namespace deneb;

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: deneb-mkjph <input> <output.jph> [--tile N] [--repeat N]\n"); return 2; }
    nvj2k::JphEncodeOptions opt;
    opt.tileSize = 4096;
    for (int i = 3; i + 1 < argc; ++i) {
        if (!wcscmp(argv[i], L"--tile")) opt.tileSize = uint32_t(_wtoi(argv[i + 1]));
        if (!wcscmp(argv[i], L"--repeat")) opt.repeat = std::max(1, _wtoi(argv[i + 1]));
    }
    std::string err;
    DecodeOptions decode;
    decode.computeStats = false;
    ImagePtr img = DecodeFile(argv[1], err, decode);
    if (!img) { fprintf(stderr, "decode failed: %s\n", err.c_str()); return 1; }
    if (img->type == PixelType::F32) { fprintf(stderr, "float images are not supported\n"); return 1; }
    const uint32_t nc = img->srcChannels == 3 ? 3 : img->srcChannels == 1 ? 1 : img->channels;
    const uint32_t prec = img->type == PixelType::U8 ? 8 : img->bitDepth;

    // The viewer starts nvJPEG2000 after its first frame; this tool has no frame to wait for.
    nvj2k::StartInit();
    if (!nvj2k::WaitReady(60000)) { fprintf(stderr, "nvJPEG2000 unavailable: %s\n", nvj2k::StatusText().c_str()); return 1; }
    Buffer f;
    if (!nvj2k::EncodeJph(*img, f, err, opt)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
    if (!WriteWholeFile(argv[2], f.data(), f.size(), err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
    printf("wrote %s: %ux%u x%u %u-bit, %zu bytes (%.2f:1)\n", WideToUtf8(argv[2]).c_str(), img->width, img->height, nc, prec, f.size(),
        double(img->TotalBytes() * nc / img->channels) / f.size());
    printf("upload %.1f ms, encode best %.1f ms (first %.1f ms, %d runs)\n", opt.uploadMs, opt.bestMs, opt.firstMs, opt.repeat);
    return 0;
}
