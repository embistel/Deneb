#include "codec/anim.h"

#include "codec/codec.h"

namespace deneb {

namespace {
// Keeps the file bytes alive for the per-format decoder that reads them.
class OwningAnimation final : public AnimDecoder {
public:
    OwningAnimation(Buffer&& data) : data_(std::move(data)) {}
    bool Open(FileFormat f, unsigned threads, std::string& err)
    {
        const uint8_t* d = data_.data();
        const size_t n = data_.size();
        switch (f) {
        case FileFormat::GIF: inner_ = OpenGifAnimation(d, n, err); break;
        case FileFormat::PNG: inner_ = OpenApngAnimation(d, n, err); break;
        case FileFormat::WEBP: inner_ = OpenWebpAnimation(d, n, threads, err); break;
        case FileFormat::JXL: inner_ = OpenJxlAnimation(d, n, threads, err); break;
        case FileFormat::AVIF: inner_ = OpenAvifAnimation(d, n, threads, err); break;
        default: err = std::string("no animation support for ") + FormatName(f); break;
        }
        if (!inner_) return false;
        width = inner_->width;
        height = inner_->height;
        srcChannels = inner_->srcChannels;
        type = inner_->type;
        bitDepth = inner_->bitDepth;
        frameCount = inner_->frameCount;
        loops = inner_->loops;
        firstIsStill = inner_->firstIsStill;
        return true;
    }
    bool Next(Image& out, double& delayMs, std::string& err) override { return inner_->Next(out, delayMs, err); }
    bool Rewind(std::string& err) override { return inner_->Rewind(err); }

private:
    Buffer data_;
    std::unique_ptr<AnimDecoder> inner_;
};
}

std::unique_ptr<AnimDecoder> OpenAnimation(Buffer&& file, const std::wstring& nameHint, unsigned threads, std::string& err)
{
    std::wstring name = nameHint;
    FileFormat f = DetectFormat(file.data(), file.size(), ExtensionOf(name));
    if (f == FileFormat::GZIP || f == FileFormat::ZSTD) {
        Buffer inner;
        if (!(f == FileFormat::GZIP ? Gunzip(file.data(), file.size(), inner, err) : Unzstd(file.data(), file.size(), inner, err)))
            return nullptr;
        file = std::move(inner);
        const std::wstring ext = ExtensionOf(name);
        if (!ext.empty()) name.resize(name.size() - ext.size() - 1);
        f = DetectFormat(file.data(), file.size(), ExtensionOf(name));
    }
    auto dec = std::make_unique<OwningAnimation>(std::move(file));
    if (!dec->Open(f, threads, err)) return nullptr;
    return dec;
}

} // namespace deneb
