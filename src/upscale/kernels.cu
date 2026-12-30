// The upscaling networks (net.h, WinkyUpscaler 2, Apache-2.0) as CUDA kernels: what ../shaders/upscale_cs.hlsl does,
// a kernel a layer and network, on an NVIDIA GPU's matrix units (warp matrix functions, mma.h). nvcc makes a fat binary of it, which
// cuda.cpp loads when it is first used: nothing of it runs as Deneb starts.
//
// The features are half floats, all channels of a pixel side by side, with a border of zeros (kBorder) that is never
// written: the network's own padding. 16 pixels in a row by 16 channels are then a matrix as they lie in memory, for
// each tap of a convolution, and a row of it begins on 32 bytes, as the matrix loads want it, from 16 channels up.
#include <cuda_fp16.h>
#include <mma.h>

#include "cuda_args.h"

using deneb::CudaMap;
using deneb::CudaStep;
using namespace nvcuda;

namespace {

constexpr int kBorder = deneb::kCudaBorder;
enum Mode { kPlain, kRelu, kAdd, kShuffleAdd, kShuffleRelu, kGate };

template <int C> __device__ __forceinline__ __half* At(const CudaMap& m, int x, int y)
{
    return reinterpret_cast<__half*>(m.data) + (size_t(y - m.top + kBorder) * m.stride + x + kBorder) * C;
}

struct alignas(16) Eight { __half2 v[4]; };

// Eight channels of a pixel.
__device__ __forceinline__ void Load(const __half* p, float (&f)[8])
{
    Eight e;
    *reinterpret_cast<uint4*>(&e) = *reinterpret_cast<const uint4*>(p);
    for (int i = 0; i < 4; ++i) {
        f[2 * i] = __low2float(e.v[i]);
        f[2 * i + 1] = __high2float(e.v[i]);
    }
}

__device__ __forceinline__ void Store(__half* p, const float (&f)[8])
{
    Eight e;
    for (int i = 0; i < 4; ++i) e.v[i] = __floats2half2_rn(f[2 * i], f[2 * i + 1]);
    *reinterpret_cast<uint4*>(p) = *reinterpret_cast<const uint4*>(&e);
}

// A convolution of IN channels to OUT: KK taps (1, 9: 3x3, 4: 2x2 with stride 2). A warp makes 64 pixels of a row by 32
// channels (kGate: 16 of each of its two), so that every matrix it loads is used several times. Warps with the same channels
// come one after the other: they read the same weights.
// weights: [OUT / 16][KK][IN / 16] matrices, 16 in by 16 out; bias: [OUT / 16] matrices of 16 equal rows. kGate: the gate's after.
template <int IN, int OUT, int KK, Mode M> __device__ __forceinline__ void Convolve(const CudaStep& a)
{
    constexpr int kPixels = 4, kOuts = M == kGate ? 1 : 2, kSums = 2, kStride = KK == 4 ? 2 : 1;
    typedef wmma::fragment<wmma::matrix_a, 16, 16, 16, __half, wmma::row_major> A;
    typedef wmma::fragment<wmma::matrix_b, 16, 16, 16, __half, wmma::row_major> B;
    typedef wmma::fragment<wmma::accumulator, 16, 16, 16, float> C;
    alignas(64) __shared__ float shared[deneb::kCudaWarps][256];

    const int lane = threadIdx.x & 31, inBlock = threadIdx.x >> 5;
    const int warp = blockIdx.x * deneb::kCudaWarps + inBlock;
    const int cols = (a.width + 63) / 64, each = cols * (a.end - a.row), group = warp / each;
    if (group >= OUT / (16 * kOuts)) return;
    const int at = warp - group * each, y = a.row + at / cols, x0 = at % cols * 64;
    const int pixels = min(kPixels, (a.width - x0 + 15) / 16);
    const __half* weights = reinterpret_cast<const __half*>(a.weights) + size_t(group * kOuts) * KK * IN * 16;
    const float* bias = a.bias + group * kOuts * 256;
    constexpr size_t kGateWeights = size_t(OUT) * KK * IN;  // from a value's weight to its gate's

    C sum[kPixels][kSums];
#pragma unroll
    for (int s = 0; s < kSums; ++s) {
        wmma::load_matrix_sync(sum[0][s], bias + (M == kGate ? s * OUT * 16 : s * 256), 16, wmma::mem_row_major);
#pragma unroll
        for (int p = 1; p < kPixels; ++p) sum[p][s] = sum[0][s];
    }
    for (int k = 0; k < KK; ++k) {
        const int dx = KK == 9 ? k % 3 - 1 : k & 1, dy = KK == 9 ? k / 3 - 1 : k >> 1;
        const __half* in = At<IN>(a.in, x0 * kStride + (KK == 1 ? 0 : dx), y * kStride + (KK == 1 ? 0 : dy));
#pragma unroll 1
        for (int i = 0; i < IN / 16; ++i) {
            B w[kSums];
#pragma unroll
            for (int s = 0; s < kSums; ++s)
                wmma::load_matrix_sync(w[s], weights + size_t(k * (IN / 16) + i) * 256 + (M == kGate ? s * kGateWeights : size_t(s) * KK * IN * 16), 16);
#pragma unroll
            for (int p = 0; p < kPixels; ++p)
                if (p < pixels) {
                    A t;
                    wmma::load_matrix_sync(t, in + p * 16 * kStride * IN + i * 16, kStride * IN);
#pragma unroll
                    for (int s = 0; s < kSums; ++s) wmma::mma_sync(sum[p][s], t, w[s], sum[p][s]);
                }
        }
    }
    float* const mine = shared[inBlock];
#pragma unroll
    for (int p = 0; p < kPixels; ++p) {
        if (p >= pixels) break;
#pragma unroll
        for (int s = 0; s < kOuts; ++s) {
            C& c = sum[p][s];
            // (the same for every element: how a fragment is laid out over the threads does not matter)
            if (M == kGate)
                for (int e = 0; e < c.num_elements; ++e) c.x[e] /= 1 + expf(-sum[p][1].x[e]);
            if (M == kRelu || M == kShuffleRelu)
                for (int e = 0; e < c.num_elements; ++e) c.x[e] = fmaxf(c.x[e], 0);
            __syncwarp();
            wmma::store_matrix_sync(mine, c, 16, wmma::mem_row_major);
            __syncwarp();
            // A thread writes 8 channels of one of the 16 pixels.
            const int x = x0 + p * 16 + (lane >> 1), ch = (group * kOuts + s) * 16 + (lane & 1) * 8;
            if (x < a.width) {
                float f[8];
                for (int e = 0; e < 8; ++e) f[e] = mine[lane * 8 + e];
                __half* to;
                const __half* add = nullptr;
                if (M == kShuffleAdd || M == kShuffleRelu) {  // OUT / 4 channels of each of the 2x2 pixels made from this one
                    constexpr int kOf = OUT / 4;
                    const int q = ch / kOf, c4 = ch % kOf, qx = x * 2 + (q & 1), qy = y * 2 + (q >> 1);
                    to = At<kOf>(a.out, qx, qy) + c4;
                    if (M == kShuffleAdd) add = At<kOf>(a.add, qx, qy) + c4;
                    else if (y < 0 || y >= a.height) for (float& v : f) v = 0;  // rows beyond the image: the next layer's padding
                } else {
                    to = At<OUT>(a.out, x, y) + ch;
                    if (M == kAdd) add = At<OUT>(a.add, x, y) + ch;
                }
                if (add) {
                    float g[8];
                    Load(add, g);
                    for (int e = 0; e < 8; ++e) f[e] += g[e];
                }
                if (M == kAdd && a.add2.data) {
                    float g[8];
                    Load(At<OUT>(a.add2, x, y) + ch, g);
                    for (int e = 0; e < 8; ++e) f[e] += g[e];
                }
                Store(to, f);
            }
            __syncwarp();
        }
    }
}

// 7x7, each of the C channels by itself: a thread makes 4 of them. weights: [C / 4][49 taps, bias] of float4.
template <int C> __device__ __forceinline__ void Depthwise(const CudaStep& a)
{
    const int n = blockIdx.x * blockDim.x + threadIdx.x, c = n % (C / 4), x = n / (C / 4) % a.width, y = a.row + n / (C / 4) / a.width;
    if (y >= a.end) return;
    const float4* w = reinterpret_cast<const float4*>(a.weights) + c * 50;
    float4 sum = w[49];
    for (int dy = 0; dy < 7; ++dy) {
        const __half* row = At<C>(a.in, x - 3, y + dy - 3) + c * 4;
#pragma unroll
        for (int dx = 0; dx < 7; ++dx) {
            const uint2 t = *reinterpret_cast<const uint2*>(row + dx * C);
            const __half2 lo = *reinterpret_cast<const __half2*>(&t.x), hi = *reinterpret_cast<const __half2*>(&t.y);
            const float4 k = w[dy * 7 + dx];
            sum.x += __low2float(lo) * k.x;
            sum.y += __high2float(lo) * k.y;
            sum.z += __low2float(hi) * k.z;
            sum.w += __high2float(hi) * k.w;
        }
    }
    uint2 t;
    *reinterpret_cast<__half2*>(&t.x) = __floats2half2_rn(sum.x, sum.y);
    *reinterpret_cast<__half2*>(&t.y) = __floats2half2_rn(sum.z, sum.w);
    *reinterpret_cast<uint2*>(At<C>(a.out, x, y) + c * 4) = t;
}

// 3x3 on the image, to C channels: a thread makes 4 of them. weights: [C / 4][9 taps by 3 (and a fourth, 0) channels, bias].
template <int C> __device__ __forceinline__ void Head(const CudaStep& a)
{
    const int n = blockIdx.x * blockDim.x + threadIdx.x, c = n % (C / 4), x = n / (C / 4) % a.width, y = a.row + n / (C / 4) / a.width;
    if (y >= a.end) return;
    const float4* w = reinterpret_cast<const float4*>(a.weights) + c * 37;
    float4 sum = w[36];
    for (int k = 0; k < 9; ++k) {
        const int px = x + k % 3 - 1, py = y + k / 3 - 1;
        if (px < 0 || py < 0 || px >= a.width || py >= a.height) continue;
        const int ix = min(px, a.imageWidth - 1), iy = min(py, a.imageHeight - 1);  // (an odd size: its last column or row again)
        float v[3];
        if (a.gray) v[0] = v[1] = v[2] = a.image[size_t(iy) * a.imagePitch + ix * a.pixelBytes] / 255.0f - 0.45f;
        else {
            const uchar4 t = reinterpret_cast<const uchar4*>(a.image + size_t(iy) * a.imagePitch)[ix];
            v[0] = t.x / 255.0f - 0.45f;
            v[1] = t.y / 255.0f - 0.45f;
            v[2] = t.z / 255.0f - 0.45f;
        }
#pragma unroll
        for (int i = 0; i < 3; ++i) {
            const float4 m = w[k * 4 + i];
            sum.x += v[i] * m.x;
            sum.y += v[i] * m.y;
            sum.z += v[i] * m.z;
            sum.w += v[i] * m.w;
        }
    }
    uint2 t;
    *reinterpret_cast<__half2*>(&t.x) = __floats2half2_rn(sum.x, sum.y);
    *reinterpret_cast<__half2*>(&t.y) = __floats2half2_rn(sum.z, sum.w);
    *reinterpret_cast<uint2*>(At<C>(a.out, x, y) + c * 4) = t;
}

// 3x3 from C channels to RGB, + the image enlarged bilinearly. width, height: the result's. weights: [C / 4 by 9 taps by 4, bias].
template <int C> __device__ __forceinline__ void Tail(const CudaStep& a)
{
    const int n = blockIdx.x * blockDim.x + threadIdx.x, x = n % a.width, y = a.row + n / a.width;
    if (y >= a.end || x >= a.imageWidth * 4 || y >= a.imageHeight * 4) return;
    const float4* w = reinterpret_cast<const float4*>(a.weights);
    float r = w[C * 9].x, g = w[C * 9].y, b = w[C * 9].z;
    for (int k = 0; k < 9; ++k) {
        const __half* const in = At<C>(a.in, x + k % 3 - 1, y + k / 3 - 1);
        float t[C];
#pragma unroll
        for (int i = 0; i < C; i += 8) Load(in + i, *reinterpret_cast<float(*)[8]>(t + i));
#pragma unroll
        for (int i = 0; i < C; ++i) {
            const float4 m = w[((i >> 2) * 9 + k) * 4 + (i & 3)];
            r += t[i] * m.x;
            g += t[i] * m.y;
            b += t[i] * m.z;
        }
    }
    const float sx = (x + 0.5f) / 4 - 0.5f, sy = (y + 0.5f) / 4 - 0.5f, fx = sx - floorf(sx), fy = sy - floorf(sy);
    float base[4] = {};
    for (int i = 0; i < 4; ++i) {
        const int ix = min(max(int(floorf(sx)) + (i & 1), 0), a.imageWidth - 1), iy = min(max(int(floorf(sy)) + (i >> 1), 0), a.imageHeight - 1);
        const float m = ((i & 1) ? fx : 1 - fx) * ((i >> 1) ? fy : 1 - fy) / 255;
        if (a.gray) {
            const float v = a.image[size_t(iy) * a.imagePitch + ix * a.pixelBytes] * m;
            base[0] += v;
            base[1] += v;
            base[2] += v;
            base[3] += 255 * m;
        } else {
            const uchar4 t = reinterpret_cast<const uchar4*>(a.image + size_t(iy) * a.imagePitch)[ix];
            base[0] += t.x * m;
            base[1] += t.y * m;
            base[2] += t.z * m;
            base[3] += t.w * m;
        }
    }
    const auto to8 = [](float v) { return static_cast<unsigned char>(__saturatef(v) * 255 + 0.5f); };
    reinterpret_cast<uchar4*>(a.result)[size_t(y) * a.imageWidth * 4 + x] = make_uchar4(to8(r + base[0]), to8(g + base[1]), to8(b + base[2]), to8(base[3]));
}

}  // namespace

// The kernels of a network of T channels in the trunk, D in the detail branch, U2 and U4 enlarged 2 and 4 times (net.h).
#define UPSCALE_KERNELS(NAME, T, D, U2, U4)                                                     \
    __global__ void NAME##Head(CudaStep a) { Head<D>(a); }                                      \
    __global__ void NAME##Half(CudaStep a) { Convolve<D, T, 4, kPlain>(a); }                    \
    __global__ void NAME##Depthwise(CudaStep a) { Depthwise<T>(a); }                            \
    __global__ void NAME##Gate(CudaStep a) { Convolve<T, T, 1, kGate>(a); }                     \
    __global__ void NAME##Mix(CudaStep a) { Convolve<T, T, 1, kAdd>(a); }                       \
    __global__ void NAME##Local(CudaStep a) { Convolve<T, T, 9, kRelu>(a); }                    \
    __global__ void NAME##ToFull(CudaStep a) { Convolve<T, D * 4, 1, kShuffleAdd>(a); }         \
    __global__ void NAME##RepA(CudaStep a) { Convolve<D, D, 9, kRelu>(a); }                     \
    __global__ void NAME##RepB(CudaStep a) { Convolve<D, D, 9, kAdd>(a); }                      \
    __global__ void NAME##Up1(CudaStep a) { Convolve<D, U2 * 4, 9, kShuffleRelu>(a); }          \
    __global__ void NAME##Up2(CudaStep a) { Convolve<U2, U4 * 4, 9, kShuffleRelu>(a); }         \
    __global__ void NAME##Tail(CudaStep a) { Tail<U4>(a); }

extern "C" {
UPSCALE_KERNELS(Fast, 128, 32, 16, 8)
UPSCALE_KERNELS(Detailed, 192, 64, 32, 16)
}
