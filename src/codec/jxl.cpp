// JPEG XL via libjxl (multi-threaded runner, original bit depth preserved).
#include "codec/codec.h"

#include <jxl/decode.h>
#include <jxl/thread_parallel_runner.h>

namespace deneb {

bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    void* runner = JxlThreadParallelRunnerCreate(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads());
    struct Guard {
        JxlDecoder* d;
        void* r;
        ~Guard() { JxlDecoderDestroy(d); JxlThreadParallelRunnerDestroy(r); }
    } guard{dec, runner};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetParallelRunner(dec, JxlThreadParallelRunner, runner) != JXL_DEC_SUCCESS) {
        err = "JPEG XL: decoder setup failed";
        return false;
    }
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    JxlPixelFormat fmt{};
    bool haveImage = false;
    for (;;) {
        JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = "JPEG XL: corrupt or truncated file"; return false; }
        if (st == JXL_DEC_BASIC_INFO) {
            JxlDecoderGetBasicInfo(dec, &info);
            const bool alpha = info.alpha_bits > 0;
            const uint32_t srcCh = info.num_color_channels + (alpha ? 1 : 0);
            const bool isFloat = info.exponent_bits_per_sample > 0;
            const PixelType type = isFloat ? PixelType::F32 : info.bits_per_sample <= 8 ? PixelType::U8 : PixelType::U16;
            out.Allocate(info.xsize, info.ysize, srcCh, type, isFloat ? 32 : info.bits_per_sample);
            fmt.num_channels = out.channels;
            fmt.data_type = isFloat ? JXL_TYPE_FLOAT : type == PixelType::U8 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16;
            fmt.endianness = JXL_NATIVE_ENDIAN;
            fmt.align = 0;
        } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t need = 0;
            if (JxlDecoderImageOutBufferSize(dec, &fmt, &need) != JXL_DEC_SUCCESS || need != out.TotalBytes()) {
                err = "JPEG XL: unexpected buffer size";
                return false;
            }
            JxlDecoderSetImageOutBuffer(dec, &fmt, out.pixels.data(), out.TotalBytes());
            if (fmt.data_type != JXL_TYPE_FLOAT) {
                JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
                JxlDecoderSetImageOutBitDepth(dec, &bd);
            }
        } else if (st == JXL_DEC_FULL_IMAGE) {
            haveImage = true;
            break;  // first frame is enough
        } else if (st == JXL_DEC_SUCCESS) {
            break;
        }
    }
    if (!haveImage) { err = "JPEG XL: no image"; return false; }
    if (info.num_color_channels == 3 && info.alpha_bits == 0) {
        // libjxl filled the 4th channel with opaque alpha already when asked for 4 channels.
    }
    out.format = "JPEG XL";
    out.decoder = "libjxl";
    out.details = info.uses_original_profile ? "lossless/original profile" : "XYB (lossy)";
    if (info.have_animation) out.details += ", animated (frame 1)";
    return true;
}

} // namespace deneb
