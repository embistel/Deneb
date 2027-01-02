# Deneb: 빌드

[English](build.md) | **한국어** · [README](../README.ko.md)

## 빌드

필요: Visual Studio 2022(C++), vcpkg, (선택) CUDA 13 + nvJPEG2000 SDK(그러면 CUDA Toolkit의 nvJPEG로 JPEG도 GPU에서 디코딩).

```powershell
$env:VCPKG_ROOT = "D:\Dev\vcpkg"        # vcpkg 클론 경로
$env:DENEB_NVJPEG2K_ROOT = "D:\Dev\nvjpeg2k-0.12.0\libnvjpeg_2k-windows-x86_64-0.12.0.58_cuda13-archive"   # 선택
.\build.cmd
```

결과물은 `build\release\`에 생성됩니다: `Deneb.exe`, `DenebThumb.dll`, `DenebUpscale.dll`, `deneb-cli.exe`, `deneb-mkjph.exe`,
`DenebSetup-<버전>.exe`. 의존 라이브러리는 `vcpkg.json`(manifest)과 `triplets/x64-windows-deneb.cmake`(정적 링크 +
정적 CRT, libheif/libde265와 LibRaw만 DLL)로 자동 빌드됩니다. nvJPEG2000이 없으면 JPEG 2000과 JPEG는 CPU로만 디코딩합니다.
`DenebUpscale.dll`(`src\upscale\`)에는 두 신경망의 가중치를 포함해 업스케일의 모든 것이 들어 있습니다(`tools\make_upscale_weights.py`가 공개된 가중치로 `res\upscale_fast.bin`과 `res\upscale_detailed.bin`을 만듭니다). `Deneb.exe`는 이 DLL에 링크되지
않고 없어도 동작하며, 화면을 처음 업스케일하거나 업스케일로 키워 저장할 때 불러옵니다. 설치 파일에서는 기본으로 꺼져 있는 선택 항목입니다. DLL이 옆에
없으면 Deneb은 업스케일을 어디에도 표시하지 않으므로(`src\settings.cpp`의 `UpscalerInstalled`), 그 상태를 보려면 DLL을 다른 곳으로
옮기면 됩니다. Store 패키지와 포터블 zip에는 넣지 않습니다. DLL을 넣을 때는 신경망(WinkyUpscaler 2, Apache License 2.0)의 고지문과
라이선스인 `res\DenebUpscale-LICENSE.txt`도 함께 넣어야 합니다. CUDA 커널을 빌드하려면 CUDA Toolkit 12.8 이상이 필요하고, 없으면
Direct3D로만 업스케일합니다.
LibRaw는 `ports\libraw`의 오버레이 포트로 빌드합니다. OpenMP를 켜고, 패치 일곱 개(`*.patch`)를 붙입니다. X-Trans 디모자이크의
타일이 모자이크 사본을 읽게 하는 것, 무손실 DNG와 Sony 무손실 ARW의 타일(DNG는 restart 구간도)을 모든 스레드에서 푸는 것,
Sony 손실 ARW와 Panasonic C6 RW2의 줄도 모든 스레드에서 푸는 것, 압축 NEF와 PEF의 코드를 파일 버퍼에서 64비트씩 읽는 것,
코드가 앞의 것에 이어지는 형식(CR2, CRW, PEF, NEF, Sony의 첫 ARW, ORF, 삼성 SRW 32772, 하셀블라드 압축 3FR, Panasonic C8
RW2의 줄무늬 하나하나, restart 마커 없는 JPEG 하나로 된 무손실 DNG)을 추측한 시작점에서 읽은 조각을 참 디코드와 만나는 곳에서 이어 모든 스레드에서 푸는 것(패치 안의
`internal/deneb_codes.h`; 분할 있는 손실 NEF의 분할 아래 코드는 가장 긴 코드가 시작하는 곳으로 자리를 정함),
SRW·IIQ·DCR·Panasonic의 옛 RW2의 줄을 모든 스레드에서 푸는
것, RAF와 CR3를 버퍼에서 바로 읽는 것, 부동소수점·손실 DNG와 Sony YCbCr ARW(M·S 크기)의 타일을 모든 스레드에서 푸는 것,
LibRaw가 직접 하는 현상의 단계(이미지로 복사, 블랙 레벨, 화이트 밸런스, 색 변환, 감마 곡선을 거친 그림)를 모든 스레드에서
하는 것입니다.
libdeflate는 `ports\libdeflate`에서 빌드합니다. `libdeflate_deflate_compress_part`가 이어지는 스트림의 한 부분을 압축해,
PNG의 이미지 데이터를 모든 스레드에서 나누어 압축합니다.
tinyexr는 `ports\tinyexr`에서 빌드합니다. 스레드를 켜서 Deneb의 스레드 풀에서 돌리고, ZIP 블록은 libdeflate로 풀며, 스캔라인
이미지는 줄을 푸는 대로 넘겨주고, 압축 없는 블록의 half 값을 half 그대로 읽을 때도(내장 GPU용) float로 읽을 때처럼
블록 데이터의 길이를 확인합니다.
libwebp는 `ports\libwebp`에서 빌드합니다. 4분의 1 메가픽셀 이상인 그림을 Deneb의 스레드 풀에서 디코딩합니다
(`webp_run_workers`): 손실은 비트스트림을 줄마다 읽는 동안 다른 스레드가 읽은 줄을 복원·루프 필터·변환하고, 무손실은 픽셀을
읽는 동안 다른 스레드가 변환합니다(`whole-picture-workers.patch`).
DirectXTex는 `ports\directxtex`에서 OpenMP 없이(`BC_USE_OPENMP=OFF`) 빌드합니다. OpenMP는 Deneb가 쓰지 않는 BC6H / BC7
압축에만 쓰이고, 켜면 `Deneb.exe`와 `DenebThumb.dll`이 시작할 때 vcomp140.dll을 불러옵니다.
libjxl은 `ports\libjxl`에서 Deneb의 패치 다섯 개를 붙여 빌드합니다. 프레임을 내장 GPU에 넘기는 것(`deneb-igpu-hooks.patch`),
무손실 이미지의 더 빠른 루프(`deneb-fast-modular.patch`), 큰 이미지의 1/8 그림을 나머지를 디코드하는 동안 먼저 받는
것(`deneb-dc-preview.patch`), 손실 인코딩의 계산을 줄이고 더 많이 나란히 하는 것(`deneb-fast-encode.patch`), 블록 변환을 고르는 계산을
그래픽카드에 맡기는 것(`deneb-encode-hooks.patch`)입니다. Visual Studio의 *Windows용 C++ Clang 컴파일러*가 설치되어
있으면 clang-cl로 컴파일합니다. 픽셀은 같고 손실 이미지의 시간은 약 0.6배입니다. 없으면 Visual C++로 컴파일하고 빌드가 그렇다고
알립니다. 나중에 설치했다면 포트의 `port-version`을 바꿔야 합니다. 그대로 두면 vcpkg가 이미 만든 라이브러리를 씁니다. `ports`나
`triplets`의 파일을 고치면 다음 `build.cmd`가 빌드 폴더를 다시 구성하고 vcpkg도 다시 돌립니다.

콘솔에서 `cmake --build`를 바로 쓰지 말고 `build.cmd`로 빌드하세요. 실행하는 동안 콘솔을 UTF-8로 바꿨다가 끝나면 되돌리므로,
영어가 아닌 Visual Studio도 include 안내 문구를 빌드 폴더를 만들 때와 같은 코드 페이지로 출력하고, 헤더를 고치면 그 헤더를
쓰는 소스가 모두 다시 컴파일됩니다. 이 방식 이전에 만든 빌드 폴더는 한 번 다시 구성되고 모든 소스가 한 번 다시 컴파일됩니다.

## ARM64용 Windows

```powershell
.\build.cmd arm64        # x64 PC에서 실행. "arm64 clean", "arm64 msix"도 위와 같음
```

같은 파일들을 ARM64용으로 `build\release-arm64\`에 만듭니다(`DenebSetup-<버전>-arm64.exe`, 뒤에 `portable`을 붙이면 `Deneb-<버전>-arm64-portable.zip`도). 라이브러리는 따로
`build\vcpkg_installed_arm64`에 둡니다. Visual Studio에 *MSVC v143 - VS 2022 C++ ARM64/ARM64EC 빌드 도구*와 *Windows용
C++ Clang 컴파일러*가 더 필요합니다. Deneb 자체는 Visual C++로, NEON 코드를 Visual C++가 못 만들거나(libyuv, dav1d, Highway,
libjxl) Clang이 더 잘 만드는 코덱은 clang-cl로 컴파일하며(`triplets/arm64-windows-deneb.cmake`), `ports\`의
`arm64-*.patch`가 라이브러리가 ARM64에서 빼놓은 부분을 켭니다. 설치 파일을 묶는 프로그램은 빌드하는 PC에서 돌므로 먼저
만듭니다(`build\host`).

- **SIMD**: 커널은 AVX2 내장 함수로 한 번만 씁니다. `src/avx2neon.h`가 그것을 비트까지 같은 결과의 NEON으로 바꾸고, NEON이 자기
  방식으로 더 잘하는 커널(픽셀을 채널로 나누고 합치기, PNG 필터, 표 조회)은 `#if DENEB_NEON` 아래에 따로 있습니다. 곱셈과
  덧셈을 한 번에 반올림하는 명령은 쓰지 않아 픽셀이 x64 빌드와 같습니다. [tools/simdtest](../tools/simdtest/README.md)가 둘을
  비교합니다.
- **저장**: 인코더의 커널도 NEON입니다. PNG 필터와 그 선택, TIFF의 예측, 네 번째 채널 빼기, 16비트 샘플의 바이트 순서 바꾸기,
  OpenJPH의 블록 인코더(`ports\openjph\arm64-neon.patch`가 AVX2판을 NEON 레지스터 두 개씩으로 옮깁니다. 이 패치가 없으면
  ARM64에서는 OpenJPH의 일반 C++ 코드가 돕니다)입니다. 파일은 x64 빌드와 바이트까지 같고, 부동소수점으로 판단하는 JPEG XL만
  일부 다릅니다.
- **GPU**: 화면 표시, 보정, 카메라 RAW, 내장 GPU 경로는 모두 Direct3D 11이고, 퀄컴 Adreno 드라이버가 직접 지원합니다. 다른
  백엔드는 없습니다. 내장 GPU 경로에는 버퍼를 CPU에 매핑할 수 있는 통합 메모리가, JPEG 엔진에는 YUY2를 내는 하드웨어 디코더가
  필요합니다. `deneb-cli gpucaps`가 PC에 무엇이 있는지 출력합니다. CUDA(nvJPEG, nvJPEG2000, 업스케일 커널)는 x64 전용이고,
  `DenebUpscale.dll`은 그곳에서 신경망을 컴퓨트 셰이더로 돌립니다.
- **시험**: `python tools/armtest/make_kit.py`가 ARM64 PC에서 시험할 것을 폴더 하나에 모읍니다. 복사해서 `run.cmd`를 실행하면
  커널과 파일들의 픽셀을 x64 빌드와 비교하고, 내장 GPU 경로를 시험하고, 종류마다 한 장씩 모든 형식으로 저장해 파일을 비교하고,
  시간을 재서 보고서로 묶습니다.

## 도구

| 도구 | 용도 |
|---|---|
| `deneb-cli info/hash/bench/selftest/dump/encode/meta/thumb/shellthumb` | 헤드리스 디코딩, 픽셀 SHA-256(`--pages`: 다중 페이지 TIFF의 모든 페이지), 벤치마크(`--cpu`/`--gpu`; `--lens off`: 카메라 RAW를 렌즈 보정 없이, `--camera-color off`: LibRaw의 색으로), 저장 시 유지할 ICC 프로필·EXIF(`meta`), 썸네일(자체 경로 / 탐색기 경유). `selftest`는 회전·반전의 방향 계산도 검사 |
| `deneb-cli light <files> [--bins] [--headroom STOPS]` | 정보 패널에 나오는 밝기 범위·색·밝기(잰 값과 적힌 값)와 읽는 데 걸린 시간(`--bins`: 반올림하지 않은 값과 그래프의 개수, SDR 흰색 10스톱 아래부터 스톱당 8칸. `--headroom`: SDR 흰색보다 그만큼 밝은 화면에서 게인맵으로 만드는 HDR 그림) |
| `deneb-cli pages <file> [--workers N] [--limit N] [--with-igpu] [--with-gpu] [--no-gates] [--free-gpu] [--first K] [--rounds R]` | 다중 페이지 파일(DICOM 파일의 프레임)의 모든 페이지를 여러 디코더가 나란히, 비는 대로 다음 페이지를 가져가며 한 번씩 디코딩: CPU 스레드 N개(기본 3, 로더와 같음; `--limit`: 디코딩마다 최대 N 스레드), iGPU JPEG 엔진에 넣는 스레드 하나, nvJPEG / nvJPEG2000에 넣는 스레드 하나(`--no-gates`: 측정용으로 크기와 상관없이 GPU로; `--free-gpu`: 뷰어가 배경 페이지를 읽을 때처럼 CPU 스레드가 비어 있는 GPU 디코더를 먼저 씀). 회차마다 걸린 시간·초당 페이지 수, 디코더마다 맡은 몫 |
| `deneb-cli gpucaps` | 이 PC가 GPU 경로에 무엇을 제공하는지(개발자에게 없는 PC의 보고용): GPU마다 식별자, Direct3D 11 기능(통합 메모리, 매핑되는 버퍼), 매핑한 버퍼를 CPU가 읽고 쓰는 속도, 비디오 디코더, Media Foundation의 JPEG·HEVC·AV1 디코더. 아무것도 바꾸지 않음 |
| `deneb-cli frames <file> [outdir] [--loops N]` | 애니메이션 검증: 합성된 모든 프레임(PNG), 지연, 디코딩 시간, 1프레임 대 정지 이미지, 2회차 대 1회차, 최대 메모리 |
| `deneb-cli adjust <in> <out> [--brightness B] [--contrast C] [--pivot P] [--black BP] [--shadow SH] [--mid R] [--mid-contrast MC] [--white WP] [--highlight HL] [--red R] [--green G] [--blue B] [--hue DEG] [--saturation S] [--kelvin K[,TINT]] [--auto-wb] [--temperature T] [--curve x,y;x,y;…] [--curve-r\|-g\|-b x,y;…] [--roi x0,y0,x1,y1:B,C[,R,G,B,HUE,SAT[,P,BP,SH,R,MC,WP,HL]]]… [--roi-curve x0,y0,x1,y1:m\|r\|g\|b:x,y;…]… [--auto] [--roi-auto x0,y0,x1,y1]… [--crop x,y,w,h] [--cpu\|--gpu]` | 뷰어 없이 커브와 보정 패널 값 적용(커브 점은 0..1, 톤 레벨의 검정점·흰점 `BP`, `WP`는 흰색의 1/10000(HDR 이미지는 `WP` 40000까지), 그 사이 중간 핸들의 위치 `R`은 1/1000(80–920), `SH`, `MC`, `HL`은 −100…100, `--pivot P`는 대비의 중간 톤을 1/10000로(0은 0.5). 1.7.1의 `--highlights`, `--shadows`, `--exposure`, `--gamma`와 값 9개·11개짜리 영역은 레벨로 바꿔 받음. `--kelvin K[,TINT]`는 빨강·초록·파랑을 그 색온도(2500–50000)와 틴트(−100…100)의 값으로 정하고 출력하며, `--temperature T`는 `--red T --green 2T/15 --blue -T`와 같고, 영역 값 네 개 `B,C,S,T`는 예전처럼 채도·색온도): 같은 컴퓨트 셰이더를 쓰고 `.jph`는 GPU 버퍼에서 바로 기록. `--cpu`는 비트 일치 기준 구현 |
| `deneb-cli color <파일들> [--display <icc>] [--display-colors windows\|edid\|srgb\|display-p3\|adobe-rgb] [--out-of-gamut fit\|clip] [--cpu out.png] [--at x,y]… [--table]` | 화면과 같은 색 관리: 모니터 프로필(또는 `--display`), 이미지마다 프로필, 변환 방식(행렬 또는 표)과 lcms2 자체와의 최대 오차, 변환 전후 색(`--at`, 기본은 가운데, 그다음 고정 색들). 모니터 밖으로 벗어난 정도도 나옴. `--cpu`는 CPU가 그리는 첫 화면 그대로 저장. `--table`은 표로 된 프로필처럼 모든 조합을 lcms2 표로 만듦 |
| `deneb-cli jpegcrop <in.jpg> <out.jpg> x,y,w,h [--orient N]` | 저장과 같은 JPEG 무손실 크롭(영역은 EXIF 방향을 적용한 화면 기준 픽셀, `--orient`: 화면을 EXIF 방향 N으로 돌린 것으로 보고 태그에 기록). 실제로 저장된 영역을 출력 |
| `deneb-mkjph <입력> <출력.jph>` | Luciora `Htj2kCodec`과 동일한 설정(가역 5/3, 64×64 코드블록, RPCL, 4096 타일)으로 nvJPEG2000 JPH 생성 |
| `python tools/corpus.py --real <frame.bmp.gz> [--gpu]` | 테스트 코퍼스 생성 후 모든 디코더를 Pillow/OpenCV/원본과 픽셀 비교 (49개 파일 전부 일치) |
| `python tools/make_demo.py`, `tools/make_screenshots.py`, `tools/make_upscale_demo.py` | 합성 데모 영상과 README 스크린샷(실제 GPU 경로로 렌더링) |
| `Deneb.exe <파일> --shot out.png [--zoom N --at x,y --channel c --roi x0,y0,x1,y1 --page N --orient N --colormap gray\|viridis\|inferno\|helix\|terrain --relief auto\|N --colormap-shape S --preset <파일> --color-bar --clip-high V --clip-low V --tool b\|h\|j\|u\|c --tool-hover b\|h\|j\|u\|c\|r\|m --status-panel on\|off --status-style bar\|island --navigator on\|off\|top-left\|top-right\|bottom-left\|bottom-right --continuous off\|below\|right\|above\|left --copy-view --fit-width --title-bar on\|off --fit-upscale on\|off --adjust-style pads\|classic --tool-bar off --tool-bar-edge left\|right\|top\|bottom --file-slider left\|right\|top\|bottom --frame-slider left\|right\|top\|bottom --display-profile <icc> --display-colors windows\|srgb\|display-p3\|adobe-rgb --out-of-gamut fit\|clip --color-management on\|off --stretch full\|minmax\|stf --bayer off\|file\|rggb\|grbg\|gbrg\|bggr --bands b\|r,g,b\|ndvi\|"formula"\|db\|phase\|intensity --fits-auto-color on\|off --help-overlay 1\|2\|3]` | 실제 GPU 경로로 렌더링한 화면 캡처. 열 수 없는 파일이면 종료 코드 1로 끝나고 이유를 표준 오류에 씁니다(`--levels`: `A` 모드; `--channel`: 0–4는 `Ctrl+0`…`4`, 5 / 6은 `Ctrl+5` / `Ctrl+6`의 Bayer 사이트; `--bayer`: View > Bayer pattern, `off`는 Bayer FITS 프레임을 디베이어하지 않은 회색 그대로; `--bands`: 다중 밴드 TIFF의 밴드 b를 회색으로, 또는 밴드 r, g, b를 컬러 합성으로(`Ctrl+B`는 하나씩 차례로); `--fits-auto-color`: Settings > Colour > Open with auto colour, `off`는 컬러 FITS 이미지를 저장된 그대로(선형); `--display-profile`: 그 ICC 프로필의 모니터에 맞춰 색 관리, 없으면 sRGB 기준; `--orient`: EXIF 방향 1–8로 회전·반전, 6이 `R`; `--colormap`: View > Colour map; `--preset`: 색 프리셋 파일(Adjust > Colour presets)을 이미지에 적용; `--colormap-shape`: 그 맵의 변주, -1..1(컬러 막대를 오른쪽 버튼으로 끈 것과 같음); `--color-bar`: View > Colour map > Display colour map; `--clip-high` / `--clip-low`: 그 막대의 클리핑 경고 값; `--tool`: 그 패널을 연 화면(보정 패널, 측정 패널, 또는 `N+B`처럼 하나씩 함께), `none`은 아이콘 바만; `--tool-hover`: 그 아이콘 위의 포인터, `r` / `m`은 회전·반전 버튼; `--tool-bar off`: Settings > View > Adjust tool icons를 끈 것처럼 아이콘 없이 패널만). `--tool-bar-edge`, `--file-slider`, `--frame-slider`: Settings > View > Layout의 도구 아이콘(색 지도 막대는 반대쪽), 탐색 목록, 페이지 줄 가장자리. 스크린샷 모드는 `Deneb.ini`를 읽지 않으므로 주지 않으면 기본값(오른쪽, 왼쪽, 아래)) |
| `Deneb.exe --log` | `%TEMP%\deneb.log` 에 시작 단계별 시간 기록 |

## 구조

```
src/main.cpp        진입점(명령행, 등록)          src/app.*        창·입력·탐색·ROI·시작 순서
src/renderer.*      D3D11 스왑체인·타일 텍스처     src/shaders/     NN 표시·레벨·채널·격자·값 셰이더
src/hud.*           D2D/DirectWrite 오버레이       src/gdiview.*    D3D 준비 전 첫 프레임(GDI)
src/hudhelp.cpp     빠른 도움말 세 페이지(F1)      src/config/      설정 프로그램(deneb_config), guide.h는 그 도움말 페이지
src/loader.*        디코딩 스레드·프리페치·캐시     src/codec/       포맷 판별과 각 디코더/인코더
src/player.*        애니메이션 재생(디코딩 스레드·프레임 큐·첫 루프 캐시·프레임 타이머)
src/thumb/          탐색기 썸네일 프로바이더(DLL)  installer/       DenebSetup(사용자별 설치기)
tools/              코퍼스 검증, 데모 영상, 스크린샷, 아이콘, nvJPEG2000 JPH 생성기, 뷰어 벤치마크(viewbench, batchbench)
```
