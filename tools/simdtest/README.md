# The SIMD code on x64 and on ARM64

Deneb's kernels are written once, in AVX2 intrinsics. On ARM64 `src/avx2neon.h` gives those intrinsics as NEON, and
the kernels NEON does better its own way have a second form under `#if DENEB_NEON` (`src/arch.h`). Both must give the
same pixels. Two programs check it, each built for x64 and for ARM64 from the same source:

| Program | What it does |
|---|---|
| `deneb-simdops` (`ops.cpp`) | Runs every intrinsic of `avx2neon.h` on 100,000 random and awkward values (NaN, infinities, halves, codes at their limits) and prints a hash of the results for each |
| `deneb-simdtest` (`kernels.cpp`) | Runs `src/`'s kernels (the window before Direct3D is up, copy, reduction, resizing, adjustments) over made-up pictures and writes the pixels to a file; `compare` lists the cases that differ, and by how much |

```powershell
.\build.cmd                                                        # once for each, to configure
.\build.cmd arm64
cmake --build build\release --target deneb-simdops deneb-simdtest  # in the x64 command prompt of Visual Studio
cmake --build build\release-arm64 --target deneb-simdops deneb-simdtest   # in its x64_arm64 one
```

Run each on its own processor and compare: the hashes of `deneb-simdops` line by line, the files of
`deneb-simdtest write <file>` with `deneb-simdtest compare <x64 file> <ARM64 file>` (either build reads both).
`tools/armtest` does it on an ARM64 PC, with every other check. Without such a PC the ARM64 programs run on Linux
under Wine for ARM64 and `qemu-aarch64`: slow, but the pixels are the processor's. Wine 9 needs `QEMU_CPU=cortex-a76`
(its stack walk loops on signed return addresses), `WINEDLLOVERRIDES=vcomp140=n` (Microsoft's OpenMP, the one shipped,
in place of its own) and the programs in a folder of its C drive.

After a change to a kernel or to `avx2neon.h` both are worth a run. An intrinsic the header does not have yet does not
compile on ARM64: add it there, and a line for it in `ops.cpp`.
