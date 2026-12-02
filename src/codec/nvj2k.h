#pragma once
// Optional GPU JPEG 2000 / HTJ2K decoder (NVIDIA nvJPEG2000, delay-loaded). One decode session, serialised.
#include "image.h"

#include <atomic>
#include <string>

namespace deneb::nvj2k {

enum class State { NotStarted, Initializing, Ready, Unavailable };

bool Compiled();                 // built with nvJPEG2000 support
void StartInit();                // idempotent; initialises CUDA + nvJPEG2000 on a background thread
State GetState();
bool WaitReady(double timeoutMs); // true when Ready
double InitMs();
std::string StatusText();        // "RTX 3090 (init 180 ms)" or why it is unavailable

struct StreamInfo {
    uint32_t width = 0, height = 0, components = 0, precision = 0;
    bool sameSize = true, anySigned = false;
};

// Decodes a JP2/JPH file or a raw codestream. `abandon` (optional) is checked between stages: when it
// turns true the decode stops early and returns false with err empty.
bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* abandon = nullptr);

} // namespace deneb::nvj2k
