Deneb on a Windows on ARM64 PC: the test

1. Copy this whole folder to the PC (a USB stick will do). Windows 11 on ARM64; nothing else needs to be installed.
2. Start run.cmd. It took 14 minutes on a 32-core x64 PC, and will take longer on a smaller one. Deneb's window opens three
   times near the end; "run.cmd -Quick" leaves the times and those windows out. Windows may warn about programs it does
   not know: they are not signed.
3. Send back report.zip (a GitHub issue takes it as an attachment). It holds the PC's CPU, GPU, driver and screens, the test's
   results, and pictures of Deneb's own window with the samples; look through it first if you like.

report\report.txt says "ok" or "BAD" for each part:
  SIMD             every NEON stand-in for an AVX2 intrinsic, and Deneb's kernels, against x64's results
  Files on the CPU each sample's pixels against the x64 build's: the same (lossy JPEG XL may be 1 step away, by libjxl's
                   own code)
  Saving           each kind of picture saved as every type: the same file as x64's, or as good as (lossy ones)
  The same file    decoded ten times on every thread: the same each time
  Files on the GPU what the integrated GPU's paths do here, which are off, and why; the pixels against the CPU's
  The window       pictures drawn through Direct3D and through GDI, to look at (shot-*.png)
  Times            each kind of file on the CPU, with the integrated GPU, and the x64 program emulated
gpucaps.txt lists what the PC's GPU and decoders offer.

Then by hand: install DenebSetup-*-arm64.exe, open a folder of pictures from Explorer, zoom, turn pages, play an
animation, look at Explorer's thumbnails, and uninstall it.

----
Deneb의 ARM64용 Windows 시험

1. 이 폴더 전체를 ARM64 PC(Windows 11)에 복사합니다. 따로 설치할 것은 없습니다.
2. run.cmd를 실행합니다. 32코어 x64 PC에서 14분 걸렸고, 작은 PC에서는 더 걸립니다. 끝 무렵 Deneb 창이 세 번 열렸다 닫힙니다. "run.cmd -Quick"은 시간 측정과 그 창을 뺍니다.
   서명하지 않은 프로그램이라 Windows가 경고할 수 있습니다.
3. report.zip을 가져옵니다. report\report.txt에 항목마다 ok 또는 BAD가 적힙니다.

그다음 손으로: DenebSetup-*-arm64.exe를 설치해 탐색기에서 사진 폴더를 열고, 확대, 페이지 넘기기, 애니메이션 재생, 탐색기
섬네일을 확인한 뒤 제거해 봅니다.
