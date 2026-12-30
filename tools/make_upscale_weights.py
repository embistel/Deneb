"""res/upscale_fast.bin and res/upscale_detailed.bin from WinkyUpscaler 2's weights (https://github.com/zyromay/WinkyUpscaler-2,
Apache-2.0).

usage: python tools/make_upscale_weights.py WinkyUpscaler2-Fast_x4.safetensors res/upscale_fast.bin
       python tools/make_upscale_weights.py WinkyUpscaler2-Detailed_x4.safetensors res/upscale_detailed.bin --bytes

The weights in the order the shaders read them (src/shaders/upscale_cs.hlsl): one block a constant buffer, float4s as
half floats. src/upscale/upscaler.cpp makes the same list of dispatches, a block each, in this order.
File: "DNUP", uint32 blocks, uint32 float4s of each block, then the half floats of all of them.

--bytes: the trunk's matrices, nine tenths of all, a byte a weight: 11 MB for Detailed instead of 20. (Its results are
within 0.2/255 on average of those with half floats, 7/255 at worst; Fast's are 2 to 12 away on average.) Such a block has the
top bit of its size set. It is, for each output float4: float scale[4], float bias[4], then the bytes, weight = byte * scale of
its output channel; before them, once, uint32 float4s an output float4 (src/upscale/net.cpp, ReadWeights, makes half floats
of it again).
"""
import struct
import sys

import numpy as np
from safetensors.numpy import load_file

BYTES = 1 << 31  # the flag of a block in bytes


def main() -> None:
    w = {k: v.astype(np.float32) for k, v in load_file(sys.argv[1]).items()}
    small = "--bytes" in sys.argv[3:]
    trunk, detail = w["trunk.0.dw.weight"].shape[0], w["head.weight"].shape[0]
    blocks, pre, post = (len({k.split(".")[1] for k in w if k.startswith(n + ".")}) for n in ("trunk", "pre", "post"))
    up1, up2 = w["up.0.weight"].shape[0], w["up.3.weight"].shape[0]
    used: set[str] = set()
    out: list[tuple[int, bytes]] = []  # float4s (and the flag), the block as in the file

    def take(name: str) -> tuple[np.ndarray, np.ndarray]:
        for n in (name, name + ".fused"):
            if n + ".weight" in w:
                used.update((n + ".weight", n + ".bias"))
                return w[n + ".weight"], w[n + ".bias"]
        raise KeyError(name)

    def slices(weight: np.ndarray, bias: np.ndarray, order: np.ndarray) -> list[np.ndarray]:
        """One array of float4 per output float4: for each input float4, each tap, each of its 4 channels, what it gives
        the 4 outputs; the bias last."""
        o, i, kh, kw = weight.shape
        if i % 4:  # RGB: a fourth channel that gives nothing
            weight = np.concatenate([weight, np.zeros((o, 4 - i % 4, kh, kw), np.float32)], 1)
            i = weight.shape[1]
        res = []
        for at in range(0, len(order), 4):
            ch = order[at:at + 4]
            m = weight[ch].reshape(len(ch), i // 4, 4, kh * kw).transpose(1, 3, 2, 0).reshape(-1, len(ch))  # in slice, tap, in channel, out
            m = np.concatenate([m, bias[ch][None]], 0)
            if len(ch) < 4:
                m = np.concatenate([m, np.zeros((len(m), 4 - len(ch)), np.float32)], 1)
            res.append(m)
        return res

    def put(parts: list[np.ndarray], each: int, matrices: bool = False) -> None:
        for at in range(0, len(parts), each):
            block = np.concatenate(parts[at:at + each], 0)
            assert len(block) <= 4096, len(block)  # a constant buffer's most
            if not (matrices and small):
                half = block.astype("<f2")
                assert np.isfinite(half).all()
                out.append((len(block), half.tobytes()))
                continue
            n = len(parts[at])
            data = [struct.pack("<I", n)]
            for p in block.reshape(-1, n, 4):  # one output float4 (GATE: value and gate, one each)
                m, bias = p[:-1], p[-1]
                scale = np.maximum(np.abs(m).max(0) / 127, 1e-20).astype("<f4")
                data += [scale.tobytes(), bias.astype("<f4").tobytes(), np.clip(np.rint(m / scale), -127, 127).astype("i1").tobytes()]
            out.append((len(block) | BYTES, b"".join(data)))

    def plain(n: int) -> np.ndarray:
        return np.arange(n)

    def shuffled(n: int) -> np.ndarray:
        """Outputs before PixelShuffle(2), so that each float4 is 4 channels of one of the 4 pixels: channels, then pixel."""
        c = n // 4
        return np.array([(s + j) * 4 + k for s in range(0, c, 4) for k in range(4) for j in range(4)])

    def rep(name: str) -> None:  # two 3x3 of the detail branch
        put(slices(*take(name + ".a"), plain(detail)), 4)
        put(slices(*take(name + ".b"), plain(detail)), 4)

    # (put's second value: the float4s one dispatch writes, NO of the layer's shader in CMakeLists.txt)
    put(slices(*take("head"), plain(detail)), 8)
    for b in range(pre):
        rep(f"pre.{b}")
    put(slices(*take("to_half"), plain(trunk)), 8)
    for b in range(blocks):
        p = f"trunk.{b}."
        dw, dwb = take(p + "dw")
        put([np.concatenate([dw[s:s + 4, 0].reshape(4, 49).T, dwb[None, s:s + 4]], 0) for s in range(0, trunk, 4)], 4)
        value, gate = slices(*take(p + "value"), plain(trunk)), slices(*take(p + "gate"), plain(trunk))
        put([m for pair in zip(value, gate) for m in pair], 8, True)
        put(slices(*take(p + "down"), plain(trunk)), 8, True)
        put(slices(*take(p + "local"), plain(trunk)), 2, True)
        put(slices(*take(p + "mix"), plain(trunk)), 8, True)
    put(slices(*take("to_full.0"), shuffled(detail * 4)), 4)
    for b in range(post):
        rep(f"post.{b}")
    put(slices(*take("up.0"), shuffled(up1)), 4)
    put(slices(*take("up.3"), shuffled(up2)), 4)
    put(slices(*take("tail"), plain(3)), 1)
    left = set(w) - used
    assert not left, left

    data = b"DNUP" + struct.pack("<I", len(out)) + struct.pack(f"<{len(out)}I", *(n for n, _ in out)) + b"".join(d for _, d in out)
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print(f"{len(out)} blocks, {sum(n & ~BYTES for n, _ in out)} float4s, {len(data)} bytes")


if __name__ == "__main__":
    main()
