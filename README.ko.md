# Deneb

[English](README.md) | **한국어**

머신비전·검사 영상을 위한 **초고속 GPU 이미지 뷰어**(Windows)입니다. 일반 뷰어들이 제대로 못 여는
**HTJ2K(`.jph`)** 를 비롯해 최신·비주류 포맷을 폭넓게 지원합니다.

쉘에서 더블클릭하면 즉시 이미지를 띄우는 것에 가장 집중했습니다. Core i9-14900HX 노트북에서 20 MP JPEG은 실행 후
**0.08초**, 100 MP JPEG XL은 **0.27초** 만에 화면에 나타나 비교한 뷰어 중 가장 빠릅니다([비교](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md#다른-뷰어와-비교-jpeg)).
16384×8192 12-bit HTJ2K(145 MB)는 0.04초에 미리보기가 뜨고 0.13초에 전체 해상도 디코딩이 끝납니다.
13억 화소 JPEG은 **1.0초**로, 다른 뷰어는 7.3초 이상 걸립니다([비교](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md#다른-뷰어와-비교-13억-화소-jpeg)).

![NASA 카리나 성운 모자이크(13억 화소) 전체에서 별 하나의 픽셀 값까지 확대](docs/images/zoom.webp)

*NASA 로만 우주망원경의 카리나 성운 모자이크(45680×28406, 1.3 GB JPEG 한 장)를 전체 화면에서 별 하나의 픽셀 값까지 확대합니다. 이미지: NASA, STScI, Caltech/IPAC.*

![아르누보 초상화를 보정 패널로: 밝기·대비(B), 톤 레벨(H), 색상 원 하나의 RGB·색조·채도(J), 히스토그램 위 S 커브(C), 자동 색상과 그 커브(T), 선택 영역의 얼굴만 따뜻하게](docs/images/color.webp)

![61 프레임 DICOM 유방 단층 합성 시리즈: 썸네일 줄로 프레임을 끝까지 넘겼다가 돌아오고, viridis·inferno 컬러맵과 컬러 바, 히스토그램 위 커브로 치밀 조직의 값을 넓힘](docs/images/dicom.webp)

*DICOM 유방 단층 합성 시리즈(1890×2457 10-bit 61 프레임, 566 MB): 첫 프레임 뒤에 모든 프레임을 백그라운드에서 디코딩해 두므로 썸네일 줄로 바로 넘겨 보고, 컬러맵과 커브로 치밀 조직을 드러냅니다. 이미지: NCI Imaging Data Commons, 컬렉션 ea1141 (CC BY 4.0).*

<sub>데이터 인용: Comstock, C., Gatsonis, C., Newstead, G., Snyder, B., Gareen, I., Bergin, J., Rahbar, H., Sung, J., Jacobs, C., Harvey, J., Nicholson, M., Ward, R., Holt, J., Prather, A., Miller, K., Schnall, M., Kuhl, C. (2023). Abbreviated Breast MRI and Digital Tomosynthesis Mammography in Screening Women With Dense Breasts (EA1141) (Version 2) [dataset]. The Cancer Imaging Archive. https://doi.org/10.7937/2bas-hr33</sub>

![림프절 절편의 전체 슬라이드 이미지 두 장: 빈 창에서 첫 장을 열어 슬라이드 전체에서 혈관 속 적혈구까지 100%로 부드럽게 확대하고 끌어 본 뒤, 왼쪽 썸네일 목록에서 둘째 장으로 넘어가 같은 방법으로 살펴봄. 상태 표시줄에 크기와 배율이 보임](docs/images/wsi.webp)

*림프절 절편의 전체 슬라이드 이미지(WSI) 두 장(135168×75264, 102억 화소, 1.8 GB TIFF와 77824×53760)을 실시간으로 녹화했습니다. 화면에 보이는 타일만 파일에서 읽으므로 각각 약 0.2초에 나타나고 메모리는 약 1.1 GB를 씁니다. 첫 장을 통째로 디코딩했을 때는 43 GB였습니다(Xeon E5-2698 v3 2개, RTX 3090, 파일은 디스크 캐시에 있음). 이미지: CAMELYON16, Radboud University Medical Center의 Computational Pathology Group (CC0 1.0).*

<sub>데이터 인용: Litjens, G., Bandi, P., Ehteshami Bejnordi, B., Geessink, O., Balkenhol, M., Bult, P., Halilovic, A., Hermsen, M., van de Loo, R., Vogels, R., Manson, Q. F., Stathonikos, N., Baidoshvili, A., van Diest, P., Wauters, C., van Dijk, M., van der Laak, J. (2018). 1399 H&E-stained sentinel lymph node sections of breast cancer patients: the CAMELYON dataset. GigaScience, 7(6), giy065. https://doi.org/10.1093/gigascience/giy065</sub>

- Windows 10/11 x64, 단일 실행 파일(코덱 정적 링크) + 지연 로딩 DLL. ARM64용 Windows 11은 시험용 빌드가 [Releases](https://github.com/embistel/Deneb/releases)에 있습니다(이름에 arm64, 실제 ARM64 PC에서는 아직 시험하지 못함)
- AVX2 지원 프로세서: 인텔 4세대 Core(Haswell, 2013) 이후, AMD Excavator(2015)·Ryzen(일부 펜티엄·셀러론·아톰에는 없음. 이 경우 Deneb와 설치 프로그램이 안내 후 중단)
- Direct3D 11 + 픽셀 셰이더로 표시, Direct2D/DirectWrite 오버레이
- HTJ2K/JPEG 2000은 NVIDIA nvJPEG2000 GPU 디코딩, GPU가 없으면 OpenJPH 타일 병렬 CPU 디코딩
- JPEG는 GPU가 더 빠른 경우(재시작 마커 없는 8 MP 이상 사진, 프로그레시브는 1 MP 이상) NVIDIA nvJPEG GPU 디코딩, 그 밖에는 CPU 병렬 분할 디코딩
- 포인터를 창 오른쪽 가장자리에 대면 나오는 아이콘 바의 보정 패널을 클릭·드래그해 즉시 보정(Settings > View > Adjust tool icons에서 항상 보이게 하거나 숨길 수 있고, 키와 메뉴로도 열림): 밝기·대비(`B`), 톤 레벨(`H`: 나오는 히스토그램 위의 검정·중간·흰색 핸들, 드래그나 휠로 노출, Auto, HDR 이미지의 헤드룸), 색상 원 하나의 RGB 밸런스·색조·채도(`J`: 원 안의 점은 RGB, 링을 돌리면 색조, 안쪽 원을 넓히면 채도), GPU 히스토그램 위의 커브(`C`), 자동 색상(`T`): GPU로 계산하고 저장 전까지 픽셀과 따로 보관, CPU 대체 경로는 AVX2 + 멀티스레드 최적화. 드래그 중 Shift로 한 축에 고정
- 오른쪽 위의 측정 아이콘: 가로(`L`)·세로(`K`) 라인 프로파일(드래그한 만큼 넓어지는 띠), 정밀 히스토그램이 있는 영역 통계(`N`). min, max, mean, sd를 모든 CPU 코어로 계산
- 색 관리: 이미지의 ICC 프로필(또는 CICP 색 정보, 카메라 JPEG의 EXIF가 밝힌 Adobe RGB, 없으면 sRGB)을 GPU에서 lcms2로 모니터 색으로 변환. 광색역 모니터에서 sRGB 사진이 과포화되지 않고, 모니터가 낼 수 없는 색은 자르지 않고 눌러 담음
- `Q`(File > Open in external editor)로 한 번 골라 둔 편집기(Photoshop, GIMP 등)에서 바로 열기
- 만화책(`.cbz`, `.cbr`, `.cb7`, `.cbt`)을 여러 페이지짜리 파일 하나로 열기: 안의 폴더는 자연 정렬 순서로 펴고 책 전체를 미리 디코딩하므로, `.`이나 `,`를 누르고 있으면 1초에 최대 60장으로 주르륵 넘어감
- 탐색기 썸네일: `.jph`, `.jp2`, `.jxl`, `.avif`, `.heic`, `.exr`, `.qoi`, `.svg`, 카메라 RAW(`.dng`, `.cr3`, `.nef`, `.arw` …), DICOM(`.dcm`), 만화책(첫 페이지), `*.bmp.gz` …

## 다운로드

**[Releases](https://github.com/embistel/Deneb/releases)** → `DenebSetup-<버전>.exe`(설치) 또는 `Deneb-<버전>-portable.zip`.

## 속도

각 뷰어로 JPEG을 열었을 때 **실행부터 사진이 화면에 보일 때까지** 걸린 시간입니다(5회 중앙값, 낮을수록 빠름). 2026년 12월 18일, 노트북 한 대에서 쟀습니다.

- Core i9-14900HX(P코어 8 + E코어 16, 32스레드), RAM 96 GB
- NVIDIA RTX 4060 Laptop GPU + Intel UHD Graphics, 3200×2000 패널 60 Hz
- Windows 11 Pro, 전원 연결

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/bench-jpeg-laptop-dark.svg">
  <img src="docs/images/bench-jpeg-laptop-light.svg" alt="Core i9-14900HX 노트북의 JPEG 열기 시간 비교: Deneb 1.6.10은 2 MP 50 ms, 20 MP 82 ms, 45 MP 116 ms로 비교한 뷰어 14종 중 가장 빠름" width="100%">
</picture>

| | Deneb 1.6.10 | 다음으로 빠른 뷰어 |
|---|---|---|
| 20 MP JPEG | **82 ms** | JPEGView, 148 ms |
| 45 MP progressive JPEG | **124 ms** | Glide, 442 ms |
| 100 MP JPEG XL | **270 ms** | QuickView, 356 ms |
| 13억 화소 JPEG | **0.98초** | QuickView, 7.27초 |

**앞서 Xeon 워크스테이션에서 잰 결과.** 같은 시험을 Xeon E5-2698 v3 2개(2소켓, 2 × 16코어, 32스레드), RTX 3090, 30 Hz 모니터(Windows 10, Deneb 1.6.1, 2026년 12월 15일까지)에서 잰 것으로, 지금까지 이 페이지에 있던 차트입니다. 그 PC에서는 다른 뷰어들이 훨씬 느렸습니다. Deneb보다 2.0–3.2배 오래 걸렸는데, 위 노트북에서는 1.4–1.9배입니다(progressive JPEG은 3.6배). 예를 들어 20 MP 사진을 JPEGView는 Xeon에서 854 ms, 노트북에서 148 ms에 열었고, Deneb는 221 ms와 82 ms였습니다.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/bench-jpeg-xeon-dark.svg">
  <img src="docs/images/bench-jpeg-xeon-light.svg" alt="Xeon E5-2698 v3 2소켓 워크스테이션의 JPEG 열기 시간 비교: Deneb 1.6.1은 2 MP 150 ms, 20 MP 221 ms, 45 MP 313 ms이고 다른 뷰어는 2 MP에 475 ms 이상" width="100%">
</picture>

**내장 GPU (1.6.11부터).** 두 벤치마크 모두 그 전의 Deneb로 쟀습니다. 1.6.11부터는 첫 이미지가 화면에 뜬 뒤 내장 GPU(노트북은 Intel UHD Graphics, Xeon에는 없음)도 디코딩합니다. 노트북에서 전원을 연결하고 디코딩만 잰 값입니다(`deneb-cli bench`).

| 디코딩만 | 내장 GPU 없이 | 내장 GPU와 함께 |
|---|---|---|
| 45 MP JPEG, baseline 4:2:0 | 61 ms(CPU), 58 ms(nvJPEG) | **41 ms** |
| 100 MP JPEG, baseline 4:2:0 | 104 ms(CPU) | **76 ms** |
| 100 MP JPEG XL, JPEG 재압축 | 117 ms | **80 ms** |

1.7.19부터 JPEG를 재압축한 JPEG XL은 1기가픽셀까지 내장 GPU가 나눠 디코딩합니다(전에는 134 MP). 손실 JPEG XL은 CPU가 4개 이하의 스레드로 계산할 때만 나눕니다. 그보다 많으면 libjxl 단독이 그만큼 빠릅니다.

실행할 때 여는 첫 이미지는 내장 GPU가 시작하기 전에 디코딩하므로 위의 화면 표시 시간은 그대로이고, 그다음 이미지부터 빨라집니다. 이 노트북에서 전원을 연결하고 뷰어로 보면 이 숫자만큼 빨라지지는 않습니다([성능](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md#내장-gpu-1611부터) 참고).

전체 결과, 메모리, Xeon 표, DICOM 시리즈, 측정 방법: [성능](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md).

## 주요 기능

- **즉시 뜨는 첫 화면**: 프로세스가 시작되자마자 디코딩하고, Direct3D와 CUDA가 뒤에서 준비되는 동안 첫 프레임을 GDI로 그립니다.
- **병렬 JPEG 디코딩**: 큰 JPEG을 모든 코어에서 띠 단위로 나눠 디코딩합니다. 13억 화소 카리나 성운 모자이크가 15초 → 1.2초. NVIDIA GPU에서는 사진을 nvJPEG로 디코딩합니다: 24 MP 65 → 50 ms, 프로그레시브 273 → 113 ms.
- **초대형 이미지 타일 스트리밍**: 화면에 보이는 타일만 GPU에 올립니다. 13억 화소 이미지에 VRAM 5 GB 대신 83 MB. 오버뷰가 있고 2 GB를 넘는 TIFF(병리 전체 슬라이드, 대형 GeoTIFF 지도)는 파일에서도 보이는 타일만 읽습니다. 비어 있는 메모리나 메모리 예산에 비해 큰 JPEG, HTJ2K, TIFF도 그렇게 읽습니다.
- **GPU HTJ2K / JPEG 2000**: nvJPEG2000(16384×4096을 약 40 ms), GPU가 없으면 타일 병렬 OpenJPH. 둘 다 비트 단위로 같은 결과.
- **픽셀 값**: 확대하면 픽셀 격자와 픽셀마다의 값(8–16-bit, R/G/B)을 셰이더가 그립니다. 12/16-bit 값은 그대로 유지합니다.
- **HDR**: PQ/HLG AVIF, HEIF, JPEG XL, PNG와 scRGB JPEG XR·JPEG XL(HDR 게임 캡처)을 SDR 모니터에서는 톤 매핑하고, Windows HDR을 켜면 모니터 최대 밝기로 보여 줍니다.
- **실시간 밝기·대비·컬러·커브**: 아이콘 바나 키로 여는 패널 네 개: 정사각형 위의 밝기·대비(`B`), 히스토그램 위 띠의 톤 레벨(`H`: 검정·감마·흰색, 섀도·중간 톤 대비·하이라이트, 노출), 색상 원 하나의 RGB 밸런스·색조·채도(`J`), 히스토그램 위의 커브(`C`). 클릭하거나 드래그하면 바로 반영되고(Shift: 한 축 고정), `T`는 자동 색상입니다. Settings > View > Adjust panel style을 *Classic*으로 두면 톤 레벨과 컬러를 슬라이더로 보정합니다. 편집에 이름을 붙여 저장했다가 다른 이미지에 불러올 수 있습니다(색 프리셋: `Ctrl+Shift+E` 저장, `Shift+E` 불러오기. 회색 이미지는 스트레치와 컬러 맵까지). 저장하기 전까지 픽셀은 그대로입니다. 사용 순서를 패널마다 그림으로: [색 보정 따라 하기](https://github.com/embistel/Deneb/blob/main/docs/color.ko.md).
- **측정**: 화면에 보이는 구간의 가로(`L`)·세로(`K`) 라인 프로파일, 드래그한 폭의 띠에 대한 min, max, mean, sd와 포인터 위치의 값, 그 옆에 포인터로 bin마다 읽는 스펙트럼(FFT). ROI나 이미지 전체의 영역 통계와 코드값마다 한 칸인 히스토그램(`N`).
- **ROI 복사·자르기·저장**: 클립보드에 16-bit PNG, 무손실 HTJ2K 저장, 다시 인코딩하지 않는 JPEG 무손실 자르기. ICC 프로파일·HDR 색 정보·EXIF를 유지합니다.
- **이름 바꾸기처럼 작은 대화상자 하나로 다른 이름으로 저장**: 이름, 형식, JPEG·WebP·JPEG XL 품질, 보정을 픽셀에 넣을지 XMP에 보관할지, 크기 바꿔 저장이면 크기까지: `800,600`은 잘라서 채우기·찌그러뜨리기·안에 맞추기 중에서, `800`은 긴 변, `50%`는 배율. 최근에 쓴 크기 10개를 기억합니다. `Ctrl+E`는 탐색기에서 파일 위치를 엽니다.
- **여러 장을 한꺼번에 저장**: 탐색 목록에서 선택하고 `F9`를 누르면 다른 형식·크기·색 프리셋으로 폴더에 모두 저장합니다. 네 장씩 동시에, 모든 코어로 처리합니다. 20~24 MP 사진 12장이 32코어 PC에서 JPEG 0.8초, PNG와 TIFF 1.5초, JPH 1.1초로, 같은 형식을 저장하는 다른 뷰어 다섯 개보다 모두 빨랐습니다([비교](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md#다른-뷰어와-비교-여러-장-저장)).
- **XMP: 별점, 라벨, 지점 태그, 픽셀을 바꾸지 않는 보정**: `Alt+1…5`로 별점(탐색기에도 표시), `Alt+6…9`로 색 라벨, `D`로 큰 이미지의 작은 지점에 이름 붙은 태그(`F3`으로 다음 태그로 이동), 이미지 전체의 보정은 픽셀을 그대로 두고 XMP에 보관할 수 있습니다(저장으로, 또는 다른 이름으로 저장해 새 파일에). 이 보정은 Lightroom과 darktable의 Lightroom 가져오기가 읽도록 Camera Raw 설정으로도 씁니다(노출, 채도, 나머지는 포인트 커브로). JPEG·PNG·WebP·TIFF는 다시 인코딩하지 않고 파일 안에, 다른 형식은 옆 파일에 쓰며(카메라 RAW는 Lightroom과 darktable이 읽는 `이름.xmp`, 두 프로그램이 이미 쓰고 있는 사이드카에는 Deneb 값만 넣음)(FITS 파일의 지점 태그는 FITS 방식대로 파일 안의 REGION 테이블에), 정보 패널에서 EXIF 다음에 XMP를 보여 줍니다. FITS 파일은 EXIF 자리에 헤더의 관측 정보(대상, 노출, 카메라, 망원경, WCS 등)를 보여 줍니다.
- **회전·반전**: 크기와 상관없이 바로 돌아가고 픽셀 값은 바로 선 채로 보입니다. 키나 오른쪽 위의 버튼으로 하고, 버튼 아이콘도 이미지처럼 돌아가고 뒤집힙니다. 저장할 때 파일의 방향 태그에 둘지(JPEG, PNG, WebP, TIFF: 픽셀은 그대로, JPEG은 다시 인코딩하지 않음) 픽셀에 적용할지 고릅니다.
- **컬러맵**: 그레이 이미지(8~16-bit, float)나 한 채널에 viridis·inferno를 셰이더로 입히며, 12/16-bit의 작은 차이도 구분됩니다. log helix는 선형 16-bit 하늘 프레임을 스트레치 없이 보여 주며, 하늘이 범위의 어디에 있든 별이 하늘과 다른 색으로 드러납니다. 왼쪽 컬러 막대를 클릭하면 클리핑 경고가 생기고, 드래그로 값 1 단위까지 맞춥니다.
- **탐색기 썸네일**: `.jph`, `.jxl`, `.exr`, `.qoi`, `.svg`, `*.bmp.gz` …, Windows Store 코덱이 없는 PC의 AVIF·HEIC, 그리고 Windows가 미리 보지 못하는 JPEG(한 변 65,500 px 초과, 12비트, 무손실). HDR은 톤 매핑
- **탐색기 배지**: 이미지 파일 아이콘에 붙는 표시로, 모든 보기(작은 아이콘, 자세히 포함)에서 보입니다. 사진에 EXIF가 있으면 정보 배지(흰 원 안의 검은 **i**), XMP에 지점 태그가 있으면 그 옆에 흰 **+**. 설치할 때 켤지 묻고(Windows가 관리자 권한을 한 번 요청), Settings > Files & saving > Explorer badge로 켜고 끕니다.
- **내 단축키와 설정**: 모든 단축키와 설정을 창 메뉴(Alt+Space)의 Settings ...(Deneb 옆의 `deneb_config.exe`)나 `deneb_keys.ini` / `Deneb.ini`에서 바꿀 수 있습니다. Settings에서 OK나 Apply를 누르면 열려 있는 Deneb 창에 바로 반영되고, 파일을 직접 고쳤다면 창이 시작할 때 읽습니다.

각 기능이 어떻게 동작하는지: [기능과 동작 방식](https://github.com/embistel/Deneb/blob/main/docs/howto.ko.md).

<table>
<tr><td><img src="docs/images/overview.png" alt="16K 12-bit HTJ2K 영상과 정보 패널"></td>
<td><img src="docs/images/values-12bit.png" alt="12-bit 픽셀 값 그리드"></td></tr>
<tr><td><img src="docs/images/values-rgb.png" alt="RGB 픽셀 값"></td>
<td><img src="docs/images/roi.png" alt="ROI 선택"></td></tr>
</table>

![탐색기 썸네일: .bmp.gz, .exr, .jxl, .qoi, .jph](docs/images/explorer-thumbnails.png)

## AI 업스케일 (선택 설치)

![거대한 그림 두 장의 일부를 400 %로 확대한 비교. 왼쪽은 Lanczos 필터, 오른쪽은 AI 업스케일: 1739년 파리 지도의 기마상은 판화 선이 계단 없이 매끈하고, 고흐의 별이 빛나는 밤은 붓 자국의 경계가 또렷함](docs/images/upscale.webp)

*Deneb에서 400 %로 확대한 화면. 왼쪽은 Lanczos 필터, 오른쪽은 AI 업스케일(Detailed)입니다. 위는 1739년 파리 지도(튀르고, 브르테즈), 아래는 고흐의 《별이 빛나는 밤》. 이미지: Wikimedia Commons, Google Art Project (퍼블릭 도메인).*

150 %부터 확대해서 볼 때, 화면에 보이는 부분을 신경망이 더 곱게 그려 줍니다. Luca Castelli(zyromay)가 만든
[**WinkyUpscaler 2**](https://github.com/zyromay/WinkyUpscaler-2)로, Windows 앱 [Winky](https://getwinky.me)에 쓰이는 오픈 소스 업스케일러입니다. Deneb는 그 두 모델을 자체 GPU 코드로
실행합니다. 150 %부터는 Fast가, 그린 세부가 화면에 거의 다 보이는 300 %부터는 계산량이 5배인 Detailed가 그립니다. RTX 4070 Ti에서 Full HD 화면
하나를 옮겨 볼 때마다 150 %의 Fast는 약 65 ms, 300 %의 Detailed는 약 72 ms가 걸립니다.

- `U`로 업스케일 화면을 켜고 끄고(300 % 아래에서는 먼저 Detailed로 다시 그림), `G`로 확대한 픽셀을 보여 주는 방법을 차례로 바꿉니다. 크기 바꿔 저장과 폴더에 저장에서 200 % 이상 키울 때도 쓸 수 있습니다.
- 세밀한 부분은 이미지에 들어 있던 정보가 아니라 신경망이 추정한 것입니다. 사진, 그림, 지도, 글자에는 좋지만 측정이나 의료 영상에는
  맞지 않습니다. 파일의 픽셀은 그대로이고, DICOM·FITS·16-bit 이미지는 업스케일하지 않습니다.
- 설치할 때 체크하지 않으면 설치되지 않습니다. 그때 Deneb는 원래의 빠른 뷰어 그대로이고 관련 메뉴도 나오지 않습니다.

## 문서

| 문서 | 내용 |
|---|---|
| [기능과 동작 방식](https://github.com/embistel/Deneb/blob/main/docs/howto.ko.md) | 기능마다 무엇을 어떻게 하는지: 첫 화면, 병렬 디코딩, 타일 스트리밍, GPU 코덱, 미리 읽기, 확대 필터, 회전, 컬러맵, HDR, 밝기·컬러 보정, 저장과 메타데이터 |
| [색 보정 따라 하기](https://github.com/embistel/Deneb/blob/main/docs/color.ko.md) | 색 보정 패널마다 보정 전·후 그림: 밝기, 톤 레벨, RGB 밸런스, 색조·채도, 커브, 자동 색상, 일부분만 보정, 되돌리기와 결과 남기기 |
| [단축키·마우스·설정](https://github.com/embistel/Deneb/blob/main/docs/keys.ko.md) | 모든 키와 마우스 동작, `Deneb.ini` 설정, `deneb_keys.ini`로 단축키 바꾸기 |
| [지원 포맷](https://github.com/embistel/Deneb/blob/main/docs/formats.ko.md) | 지원 포맷과 디코더, 애니메이션, 다중 페이지 TIFF, 만화책, DICOM |
| [성능](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md) | 다른 뷰어와 비교(JPEG, JPEG XL, 13억 화소, DICOM, 여러 장 저장)와 측정값 |
| [빌드](https://github.com/embistel/Deneb/blob/main/docs/build.ko.md) | 소스에서 빌드, 도구, 소스 구조 |

Deneb 안에서 `F1`을 누르면 이미지 위에 빠른 도움말이 나오고, 누를 때마다 지금 설정된 키와 마우스, 파일, 밝기와 색으로 넘어갑니다. 나머지 기능 전부와 키 바꾸기는 Settings(Alt+Space, `T`)의 *Keys & help* 페이지에 있습니다.

## 설치

[Releases](https://github.com/embistel/Deneb/releases)에서 `DenebSetup-<버전>.exe`를 실행합니다.

- 현재 사용자용 설치(`%LOCALAPPDATA%\Programs\Deneb`), 관리자 권한 불필요
- "Install and associate image files" 선택 시 `.jph` `.j2c` 등 아직 다른 프로그램이 차지하지 않은 형식은
  Deneb이 기본 뷰어가 되고, 나머지(`.jpg` `.png` …)는 "연결 프로그램"에 추가됩니다. Windows는 이미 지정된 기본
  앱을 프로그램이 바꾸지 못하게 막으므로, 해당 형식은 파일 우클릭 → 연결 프로그램 → 다른 앱 선택 → Deneb → 항상 으로 지정하거나,
  Windows 기본 앱 → 앱별 기본값 설정 → Deneb → 관리에서 지정하세요(Deneb이 여는 형식이 모두 나옵니다). 카메라 RAW
  (`.cr2` `.nef` `.arw` `.dng` …)가 다른 앱에 연결돼 있으면 설치 마지막에 기본 앱 설정을 열지 묻습니다.
- 나중에 어떤 형식을 Deneb에 연결할지 바꾸려면 Settings ... > *File types*에서 Deneb이 여는 형식마다
  체크를 켜고 끕니다(묶음별로, 지금 더블클릭하면 열리는 앱과 함께 표시). Apply를 누르면 체크한 형식은 설치 때처럼
  연결되고, 체크를 끈 형식은 Deneb이 빠지며 이전 기본 앱으로 돌아갑니다. 그 뒤 다시 설치하거나 `--register`를
  실행해도 뺀 형식은 그대로 둡니다. 다른 앱이 지정됐거나 Windows가 어느 앱으로 열지 묻는 형식은 사용자만
  Deneb으로 바꿀 수 있습니다. 페이지의 *Default apps* 버튼이 Windows 기본 앱의 Deneb 페이지를 엽니다.
- 업그레이드할 때 탐색기의 썸네일 호스트가 이전 `DenebThumb.dll`을 붙잡고 있으면(불러온 DLL을 프로세스가 끝날 때까지
  씀) 그 호스트를 끝내, 새 썸네일은 새 버전이 만듭니다. 탐색기가 호스트를 다시 띄웁니다.
- `.gz`: 다른 프로그램이 `.gz`를 차지하고 있지 않으면 더블클릭 시 Deneb이 열리도록 선택할 수 있습니다(기본 선택, `*.bmp.gz` 프레임용).
  어느 쪽이든 모든 `.gz` 파일의 우클릭 메뉴에 "Open with Deneb"이 추가됩니다. 이미지가 아닌 `.gz`를 열면 Deneb이 오류를 표시합니다.
- 탐색기 썸네일은 두 설치 방식 모두에서 등록됩니다. 다른 프로그램(또는 Windows)의 썸네일 처리기가 이미 있는 형식은 그대로 두고, 그 형식의 기본 앱을 Deneb으로 정한 경우에만 Deneb 썸네일을 씁니다(나중에 기본 앱을 바꿔도 다음 실행 때 반영). JPEG·PNG·JPEG XR은 예외로, Deneb의 처리기가 파일을 Windows 처리기에 먼저 넘기고 Windows가 만들지 못할 때나 HDR 파일(PQ·HLG PNG, float JPEG XR: Windows는 원래 신호를 그대로 보여 줌)일 때만 직접 만듭니다.
- 제거: 설정 → 앱 → Deneb image viewer, 또는 설치 폴더(`%LOCALAPPDATA%\Programs\Deneb`)의 `Uninstall.exe`. Deneb을 제거하는 일만 하는 작은 프로그램입니다. 1.3.1까지는 설치 파일 전체가 `DenebSetup.exe`라는 이름으로 남았는데, 1.4.0 이상을 설치하면 지워집니다.
- AI 업스케일은 선택 항목이며, 설치 화면에서 *Also install AI upscaling*(약 15 MB 추가)을 체크하지 않으면 설치되지 않습니다.
  150 %부터 확대해서 볼 때 화면에 보이는 부분을 작은 신경망이 더 곱게 그리고(`U`, 또는 `G`로 한 단계씩), 크기 바꿔
  저장과 폴더에 저장에서 200 % 이상 키울 때도 쓸 수 있는 기능입니다. 빠른 그래픽 카드가 필요합니다. 선택하지 않으면 관련 파일이 설치되지 않고 메뉴·단축키·설정에도 나오지 않습니다. 나중에
  추가하거나 빼려면 설치 파일을 다시 실행하세요. Microsoft Store 버전에는 들어 있지 않습니다.
- 무인 설치: `DenebSetup-<버전>.exe /S` (`/noassoc` 연결 없이, `/nogz` `.gz` 더블클릭은 그대로 두기, `/upscale` AI 업스케일
  포함. 반대는 각각 `/assoc`, `/gz`, `/noupscale`). 이 옵션이 없으면 처음 설치할 때는 파일을 연결하고 AI 업스케일은 빼며,
  이미 설치되어 있으면 바탕화면 바로가기까지 지금 상태를 그대로 유지합니다.
- 서명되지 않은 실행 파일이라 SmartScreen 경고가 나오면 "추가 정보 → 실행"을 누르세요. Windows는 서명 없는 프로그램을
  파일 자체로만 알아보므로 새 버전마다 평판이 없는 상태로 시작하고, 갓 나온 버전은 Defender나 Smart App Control이 막을 수
  있습니다. 파일의 SHA-256(`Get-FileHash DenebSetup-<버전>.exe`)이 릴리스 페이지에 나온 값과 같은지 확인하고, 탐지 이름을
  적어 [이슈](https://github.com/embistel/Deneb/issues)로 알려 주세요.

설치 없이 쓰려면 `Deneb.exe`와 DLL들을 한 폴더에 두고 `Deneb.exe --register` / `--unregister`(연결),
`--register-thumbnails` / `--unregister-thumbnails`(탐색기 썸네일)를 실행하면 됩니다. 폴더를 지우기 전에는 해제하는 두 명령을
먼저 실행하세요. 포터블 zip에는 AI 업스케일이 들어 있지 않습니다.

## 라이선스

Deneb 소스 코드는 [MIT 라이선스](LICENSE)입니다. 이 라이선스는 Deneb 자체 코드에만 적용됩니다.

서드파티 구성 요소의 라이선스는 설치 폴더의 `THIRD_PARTY_NOTICES.txt`에 모여 있습니다. libheif/libde265(LGPL-3.0)와
LibRaw(LGPL-2.1/CDDL-1.0)는 교체 가능한 별도 DLL로 배포되고, nvJPEG2000·nvJPEG 런타임(`nvjpeg2k_0.dll`, `nvjpeg64_13.dll`)은 NVIDIA 라이선스에 따라 수정 없이 함께 배포됩니다.
선택해서 설치하는 AI 업스케일(`DenebUpscale.dll`)은 [WinkyUpscaler 2](https://github.com/zyromay/WinkyUpscaler-2)(Fast와 Detailed 모델)를 Deneb에 맞게 고친 것입니다: Copyright 2026 Luca Castelli (zyromay / Winky, [getwinky.me](https://getwinky.me)), Apache License 2.0. 고지문과 라이선스는 함께 설치되는 `DenebUpscale-LICENSE.txt`에 있습니다.
`docs/images`의 이미지는 합성 데이터(`tools/make_demo.py`), Wikimedia Commons CC0 사진(`adjust.webp`, 색 보정 따라 하기의 `guide-*.webp` 그림: `tools/make_color_guide.py`), AI로 생성한 초상화(`Art_Nouveau_goddess.png`: `color.webp`와 따라 하기), NASA 로만 우주망원경의 카리나 성운 모자이크(`zoom.webp`: NASA, STScI, Caltech/IPAC; `tools/make_screenshots.py`), Wikimedia Commons의 퍼블릭 도메인 그림 두 장(`upscale.webp`: [1739년 파리 지도](https://commons.wikimedia.org/wiki/File:1739_map_of_Paris_by_Michel-%C3%89tienne_Turgot_and_Louis_Bretez.jpg)와 Google Art Project의 [별이 빛나는 밤](https://commons.wikimedia.org/wiki/File:Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg); `tools/make_upscale_demo.py`), NCI Imaging Data Commons의 유방 단층 합성 시리즈(`dicom.webp`: 컬렉션 ea1141, CC BY 4.0, [DOI 10.7937/2bas-hr33](https://doi.org/10.7937/2bas-hr33); `tools/make_dicom_demo.py`)로 렌더링했습니다. `wsi.webp`는 CAMELYON16 데이터셋(Radboud University Medical Center의 Computational Pathology Group, CC0 1.0, [DOI 10.1093/gigascience/giy065](https://doi.org/10.1093/gigascience/giy065))의 슬라이드 두 장을 연 Deneb 창을 녹화한 것입니다.
