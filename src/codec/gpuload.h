#pragma once
// Load-aware GPU/CPU choice for work that can run on either (JPEG 2000 decoding; the display always stays on the GPU).
// Once the GPU decoder is up, a background thread samples the GPU's utilisation (NVML) and the CPU's every 500 ms,
// both without Deneb's own share. While other programs (an AI job, a game) keep the GPU at kBusyPercent or more,
// that work goes to whichever of the two is less loaded.
#include <string>

namespace deneb::gpuload {

constexpr int kBusyPercent = 70;

// Idempotent. nvj2k calls it once CUDA is ready, with the CUDA device's PCI bus id ("0000:01:00.0"; nullptr: NVML
// device 0). Loads nvml.dll from System32 at run time: without an NVIDIA driver nothing is sampled.
void Start(const char* pciBusId);
// GPU time Deneb itself just spent (an nvJPEG2000 decode): excluded from the GPU reading.
void AddOwnGpuMs(double ms);

struct Reading {
    bool valid = false;    // false until the first full interval, and always without NVML: GPU as before
    int gpu = 0, cpu = 0;  // percent used by other processes
};
Reading Current();
// valid, the GPU at kBusyPercent or more, and the CPU less loaded than the GPU.
inline bool PreferCpu(const Reading& r) { return r.valid && r.gpu >= kBusyPercent && r.cpu < r.gpu; }
// "GPU 85%, CPU 20% (other programs) - decoding on the CPU"; empty without a reading.
std::string StatusText();

} // namespace deneb::gpuload
