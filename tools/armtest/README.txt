Deneb on a Windows on ARM64 PC: the test

1. Copy this whole folder to the PC (a USB stick will do). Windows 11 on ARM64; nothing else needs to be installed.
2. Start run.cmd. It takes 10 to 30 minutes, and opens Deneb's window three times near the end. "run.cmd -Quick" leaves the
   times and those windows out. Windows may warn about programs it does not know: they are not signed.
3. Send back report.zip.

report\report.txt says "ok" or "BAD" for each part:
  SIMD             every NEON stand-in for an AVX2 intrinsic, and Deneb's kernels, against x64's results
  Files on the CPU each sample's pixels against the x64 build's (lossy JPEG XL may be 1 step away, a
                   camera RAW a few pixels in a million: the two C runtimes and libjxl's own code)
  Files on the GPU what the integrated GPU's paths do here, which are off, and why
  The window       pictures drawn through Direct3D and through GDI, to look at (shot-*.png)
  Times            each kind of file on the CPU, with the integrated GPU, and the x64 program emulated
gpucaps.txt lists what the PC's GPU and decoders offer.

Then by hand: install DenebSetup-*-arm64.exe, open a folder of pictures from Explorer, zoom, turn pages, play an
animation, look at Explorer's thumbnails, and uninstall it.

----
Deneb의 ARM64용 Windows 시험

1. 이 폴더 전체를 ARM64 PC(Windows 11)에 복사합니다. 따로 설치할 것은 없습니다.
2. run.cmd를 실행합니다. 10~30분 걸리고, 끝 무렵 Deneb 창이 세 번 열렸다 닫힙니다. "run.cmd -Quick"은 시간 측정과 그 창을 뺍니다.
   서명하지 않은 프로그램이라 Windows가 경고할 수 있습니다.
3. report.zip을 가져옵니다. report\report.txt에 항목마다 ok 또는 BAD가 적힙니다.

그다음 손으로: DenebSetup-*-arm64.exe를 설치해 탐색기에서 사진 폴더를 열고, 확대, 페이지 넘기기, 애니메이션 재생, 탐색기
섬네일을 확인한 뒤 제거해 봅니다.
