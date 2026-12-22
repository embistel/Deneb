#pragma once
// The integrated GPU that shares the computer's memory, for codec/igpu.cpp (its JPEG engine) and codec/jxlgpu.cpp
// (JPEG XL's last steps): each makes a Direct3D 11 device of its own on it.
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <string>

namespace deneb::igpu {

struct UmaDevice {
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;  // multithread protected: images unmap their buffers from any thread
    std::string name;
    UINT vendor = 0;
    LUID luid{};
};

// The first GPU, from the one that draws the least power (the integrated one first), with unified memory whose
// default buffers the CPU maps; its device made with flags (D3D11_CREATE_DEVICE_*). Direct3D is loaded at run time.
// False with err (what each GPU lacked) when there is none.
bool CreateUmaDevice(UINT flags, UmaDevice& out, std::string& err);

// DENEB_IGPU_TEST, to try what Deneb does without the integrated GPU: "none" (no GPU qualifies, as on a PC without
// one) or "fail" (every decode on it fails once set up: the file is decoded again without it). "warp": Windows' own
// renderer in its place, to run the GPU's paths on a PC that has no such GPU. Else empty.
const std::string& TestMode();

} // namespace deneb::igpu
