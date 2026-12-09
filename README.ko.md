# Deneb

[English](README.md) | **한국어**

머신비전·검사 영상을 위한 **초고속 GPU 이미지 뷰어**(Windows)입니다. 일반 뷰어들이 제대로 못 여는
**HTJ2K(`.jph`)** 를 비롯해 최신·비주류 포맷을 폭넓게 지원합니다.

쉘에서 더블클릭하면 즉시 이미지를 띄우는 것에 가장 집중했습니다. 16384×8192 12-bit HTJ2K(145 MB)가 실행 후
약 **0.2초** 만에 화면에 나타납니다. 일반 JPEG도 20 MP 사진이 약 **0.2초**로, 비교한 뷰어 중 가장 빠릅니다([비교](#다른-뷰어와-비교-jpeg)).
13억 화소 JPEG은 **2.3초**로, 다른 뷰어는 17초 이상 걸립니다([비교](#다른-뷰어와-비교-13억-화소-jpeg)).

![16K 전체 화면에서 픽셀 값까지 확대](docs/images/zoom.webp)

![B 키 밝기·대비와 N 키 컬러 밸런스(채도·색온도) 실시간 보정](docs/images/adjust.webp)

- Windows 10/11 x64, 단일 실행 파일(코덱 정적 링크) + 지연 로딩 DLL
- Direct3D 11 + 픽셀 셰이더로 표시, Direct2D/DirectWrite 오버레이
- HTJ2K/JPEG 2000은 NVIDIA nvJPEG2000 GPU 디코딩, GPU가 없으면 OpenJPH 타일 병렬 CPU 디코딩
- `B`(밝기·대비) / `N`(채도·색온도) 누른 채 마우스로 즉시 보정: GPU로 계산하고 저장 전까지 픽셀과 따로 보관, CPU 대체 경로는 AVX2 + 멀티스레드 최적화
- 탐색기 썸네일: `.jph`, `.jp2`, `.jxl`, `.exr`, `.qoi`, `*.bmp.gz` …

## 다운로드

**[Releases](https://github.com/embistel/Deneb/releases)** → `DenebSetup-<버전>.exe`(설치) 또는 `Deneb-<버전>-portable.zip`.

## 다른 뷰어와 비교 (JPEG)

같은 PC에서 각 뷰어로 JPEG을 열었을 때 **실행부터 사진이 화면에 보일 때까지** 걸린 시간입니다(중앙값, 낮을수록 빠름).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/bench-jpeg-dark.svg">
  <img src="docs/images/bench-jpeg-light.svg" alt="JPEG 열기 시간 비교: Deneb 1.2.0은 2 MP 182 ms, 20 MP 209 ms, 45 MP 317 ms로 비교한 뷰어 중 가장 빠름" width="100%">
</picture>

<details>
<summary>전체 결과 (8종, ms)</summary>

| 뷰어 | 2 MP | 12 MP | 20 MP | 45 MP | 45 MP progressive | 20 MP 4:4:4 | 20 MP EXIF 회전 | 45 MP EXIF 썸네일 |
|---|---|---|---|---|---|---|---|---|
| **Deneb 1.2.0** | **182** | **210** | **209** | **317** | **409** | **275** | **279** | **319** |
| Glide (Speed Boost) | 506 | 550 | 599 | 735 | 982 | 638 | 776 | 640 |
| IrfanView 4.76 | 475 | 666 | 743 | 975 | 1899 | 814 | 1335 | 925 |
| JPEGView 1.3.46 | 477 | 707 | 854 | 1066 | 1595 | 958 | 775 | 1077 |
| 꿀뷰(HoneyView) 5.53 | 737 | 879 | 894 | 1035 | 1896 | 1062 | 942 | 840 |
| Imagine 2.6.5 | 912 | 1036 | 1146 | 1274 | 2460 | 1192 | 1391 | 1209 |
| FastStone 8.0 | 664 | 1076 | 1259 | 1307 | 3003 | 1514 | 1843 | 1328 |
| QuickView 6.59 | 1104 | 1208 | 1300 | 1849 | 2563 | 1211 | 1330 | 1799 |
| XnView MP 1.12.3 | 1217 | 1337 | 1452 | 1622 | 2157 | 1581 | 1427 | 1663 |
| qView 7.1 | 1108 | 1375 | 1539 | 2017 | 2429 | 1589 | 1705 | 1860 |
| nomacs 3.22.5 | 1208 | 1452 | 1592 | 2021 | 2551 | 1695 | 1565 | 1927 |
| ImageGlass 10.0.6 | 1681 | 1613 | 1765 | 1714 | 1678 | 1809 | 1727 | 1561 |
| Glide 5.2.9 | 1970 | 1934 | 1962 | 1873 | 2023 | 2306 | 2251 | 1874 |
| Windows 사진 뷰어 | 2121 | 2310 | 2381 | 2773 | 3952 | 2481 | 2874 | 2853 |
| *Deneb 1.4.2, i9-14900HX / RTX 4060 (참고)* | *53* | *69* | *84* | *126* | *122* | *114* | *96* | *132* |

</details>

- **측정 방법**: `tools/viewbench`가 뷰어를 실행하고 DXGI Desktop Duplication으로 화면을 직접 캡처합니다. 사진 가운데 넣은 색 표식이 처음 보인 프레임까지의 시간을 잽니다. 창 위치·크기·확대 방식과 상관없이 같은 기준입니다.
- **조건**: Xeon E5-2698 v3, RTX 3090, Windows 10, 3840×2160 30 Hz 모니터(값마다 ±33 ms). 파일은 디스크 캐시에 올라온 상태이고, 뷰어는 기본 설정 그대로입니다. 매 측정마다 뷰어를 새로 실행했습니다(Glide는 아래에 따로 적었습니다).
- **참고 행**: 최신 PC인 Core i9-14900HX + RTX 4060 Laptop GPU, 3200×2000 60 Hz 패널(Windows 11, 2026년 12월, 파일마다 9회, ±17 ms)에서 잰 Deneb 1.4.2입니다. 다른 뷰어는 이 PC에서 측정하지 않았으므로 비교 대상이 아니라, 같은 테스트가 최신 하드웨어에서 얼마나 나오는지 보여 주는 값입니다(*성능* 절 참고).
- **"처음 보인 순간" 기준**입니다. EXIF 썸네일이나 저해상도 미리보기를 먼저 띄우는 뷰어도 그 시점으로 기록됩니다. Deneb도 progressive JPEG은 1/8 미리보기를 먼저 보여줍니다.
- 다른 뷰어는 8~9회씩, Deneb 1.2.0은 별도 시간대에 3회 쟀습니다. 두 시간대에 모두 잰 Deneb 1.1.0이 나중 시간대에서 평균 10%가량 느렸으므로, Deneb에 불리한 쪽의 비교입니다.
- IrfanView 4.76(64-bit)은 나중에 따로 5회 쟀습니다. 같은 시간대에 함께 잰 JPEGView는 위 표와 항목별로 -16~+8% 차이였습니다.
- QuickView 6.59.2.1도 또 다른 시간대에 5회 쟀습니다. 함께 잰 JPEGView는 위 표와 항목별로 -15~+15% 차이였습니다.
- Glide 5.2.9도 또 다른 시간대에 5회 쟀습니다. 함께 잰 JPEGView는 위 표와 항목별로 -14~-1% 차이였습니다. **Glide 5.2.9**는 Speed Boost를 끄고 매번 새로 실행한 값이고, **Glide (Speed Boost)** 는 기본 설정대로 백그라운드에 남아 있는 Glide 프로세스가 파일을 연 값입니다. Glide는 디코딩 중에 강제 종료되면 그 파일을 다음부터 열지 않으므로(충돌 보호), 다른 뷰어와 달리 매번 창을 닫아(WM_CLOSE) 끝냈습니다. 같은 시간대에 함께 잰 Deneb는 Speed Boost 상태의 Glide보다도 2.1–3.2배 빨랐습니다.
- 테스트 사진은 Wikimedia Commons의 CC0 사진 3장으로 만듭니다(`tools/make_benchset.py`). Windows 사진 앱은 스크립트로 실행하면 앱 선택 창이 떠서 제외했습니다.

## 다른 뷰어와 비교 (JPEG XL)

모두 libjxl로 CPU에서 디코딩합니다(Glide는 libjxl 0.13). 실행부터 사진이 화면에 보일 때까지 걸린 시간입니다(중앙값, ms, 낮을수록 빠름).

| 뷰어 | 2 MP | 20 MP | 45 MP | 100 MP | 20 MP 무손실 | 100 MP 무손실 |
|---|---|---|---|---|---|---|
| **Deneb 1.2.0** | **174** | **284** | **430** | **666** | **545** | **1766** |
| Glide (Speed Boost) | 598 | 712 | 942 | 1577 | 885 | 2338 |
| QuickView 6.59 | 1215 | 1286 | 1527 | 1922 | 1320 | 3500 |
| qView 7.1 | 1388 | 1687 | 1919 | 2553 | 2037 | 5204 |
| Glide 5.2.9 | 2436 | 2438 | 2169 | 2283 | 2241 | 3110 |
| *Deneb 1.4.2, i9-14900HX / RTX 4060 (참고)* | *63* | *117* | *202* | *371* | *307* | *1241* |

100 MP 파일을 열었을 때의 메모리입니다(MB).

| 뷰어 | 손실: 최대 RAM | 손실: 표시 후 RAM | 손실: GPU | 무손실: 최대 RAM | 무손실: 표시 후 RAM | 무손실: GPU |
|---|---|---|---|---|---|---|
| **Deneb 1.2.0** | 858 | 858 | 414 | 1661 | 858 | 406 |
| QuickView 6.59 | 1132 | 508 | 207 | 2102 | 588 | 161 |
| qView 7.1 | 3006 | 830 | – | 4132 | 931 | – |
| Glide 5.2.9 | 1774 | 593 | 67 | 1945 | 581 | 67 |

- **테스트 파일**: JPEG 비교와 같은 CC0 사진으로 2/20/45/100 MP JXL을 만들었습니다. 100 MP(12288×8192)는 사진 4장을 원래 해상도로 이어 붙였습니다. 손실은 libjxl distance 1.0, 기본 effort(cjxl 기본값과 같음)이고, 무손실은 20 MP와 100 MP 두 장입니다(`tools/make_jxlset.py`). 파일마다 따로 폴더에 두어, 이웃 파일을 미리 읽는 동작이 측정에 끼어들지 않게 했습니다.
- **시간**: JPEG와 같은 `tools/viewbench`로 쟀습니다. Deneb+qView, Deneb+QuickView 두 시간대에 5회씩 쟀고, Deneb 값은 두 시간대 10회의 중앙값입니다. Glide는 또 다른 두 시간대(새로 실행, Speed Boost)에 Deneb와 함께 5회씩 쟀습니다. 그때 Deneb는 위 표와 항목별로 -10~+21% 차이였고, 같은 시간대 값끼리 비교하면 Deneb가 새로 실행한 Glide보다 1.7–12배, Speed Boost 상태의 Glide보다 1.5–2.8배 빨랐습니다.
- **메모리**(`tools/viewmem.py`, 3회 중앙값): 최대 RAM은 프로세스의 최대 커밋 메모리(private bytes), 표시 후 RAM은 사진이 뜬 뒤(실행 8~12초 후) 값, GPU는 Windows 성능 카운터의 전용 GPU 메모리입니다. qView는 CPU로 그려서 GPU 메모리 카운터가 잡히지 않았습니다. Glide는 새로 실행해서 쟀습니다.
- **참고 행**: 위 JPEG 절에 적은 Core i9-14900HX PC에서 잰 Deneb 1.4.2입니다(파일마다 9회). 다른 뷰어는 이 PC에서 측정하지 않았으므로 비교 대상이 아닙니다.
- QuickView와 qView는 2 MP에서도 1.2~1.4초, Glide는 2.4초가 걸리며, 대부분 프로그램 시작 시간입니다. Deneb는 픽셀 값 확인을 위해 원본 해상도 이미지를 RAM에 두고 GPU에도 올리므로, 사진이 뜬 뒤의 메모리는 QuickView·Glide보다 많습니다.

## 다른 뷰어와 비교 (13억 화소 JPEG)

NASA Roman 카리나 성운 모자이크(45680×28406, 13억 화소, 1.3 GB JPEG 한 장)입니다. 실행부터 사진이 화면에 보일 때까지 걸린 시간과 연 상태의 메모리입니다(3회 중앙값, 낮을수록 좋음).

| 뷰어 | 화면 표시 (초) | 최대 RAM (MB) | GPU (MB) |
|---|---|---|---|
| **Deneb 1.4.0** | **2.3** | 6226 | **48** |
| QuickView 6.59 | 17.1 | 106 | 166 |
| Glide 5.2.9 | 17.4 | 504 | 172 |
| Deneb 1.3.1 | 18.4 | 19997 | 5163 |
| Imagine 2.6.5 | 19.0 | 3730 | – |
| ImageGlass 10.0.6 | 21.7 | 2437 | 136 |
| HoneyView 5.53 | 24.9 | 173 | – |
| IrfanView 4.76 | 25.6 | 4949 | – |
| Windows 사진 뷰어 | 28.8 | 212 | 119 |
| FastStone 8.0 | 35.1 | 259 | – |
| qView 7.1 | 42.9 | 9941 | – |
| JPEGView 1.3.46, XnView MP 1.12.3, nomacs 3.22.5 | 표시 못 함 | | |

- **테스트 파일**: 모자이크 가운데에 `tools/viewbench`의 색 표식을 그리고 원본과 같은 설정으로 다시 압축했습니다: 원본의 양자화 테이블, 4:4:4, MCU 행마다 restart marker, ICC·EXIF 유지(1.28 GB).
- **시간**: JPEG 비교와 같은 `tools/viewbench`로 쟀고, 모든 뷰어를 매번 새로 실행했습니다(Glide는 Speed Boost 없이). 다른 뷰어와 Deneb 1.3.1은 한 시간대에 3회씩, Deneb 1.4.0은 나중 시간대에 3회 쟀습니다(2.50, 2.34, 2.32초). 1.4.0의 디코딩과 타일 스트리밍이 들어간 개발 빌드가 첫 시간대에 2.30초, 나중에 다시 재서 2.34초였으므로 두 시간대 값은 비교할 수 있습니다.
- **메모리**: 사진이 뜨고 몇 초 뒤에 읽었습니다. 최대 RAM은 프로세스의 최대 커밋 메모리(private bytes), GPU는 Windows 성능 카운터의 전용 GPU 메모리이고, –는 잡히지 않은 경우입니다.
- Deneb는 이미지 전체를 RAM에 디코딩해 두므로(화소만 5.2 GB) 어느 부분이든 바로 100%로 보고 픽셀 값을 읽을 수 있고, VRAM에는 화면에 보이는 타일만 둡니다(아래 *초대형 이미지* 참고). 600 MB 아래로 쓰는 뷰어들은 원본 해상도 이미지를 자기 메모리에 담을 수 없는 크기이며, 그 뷰어들이 확대할 때 어떻게 동작하는지는 재지 않았습니다.
- ImageGlass는 3회 중 한 번 1.7초 만에 사진을 보여 주었습니다(나머지는 21.7초, 27.0초). JPEGView, XnView MP, nomacs는 120초 안에 사진을 보여 주지 못했습니다.

## 주요 기능

| 기능 | 내용 |
|---|---|
| 즉시 표시 | 실행 직후 디코딩을 시작하고, 첫 프레임은 GDI로 먼저 그립니다. 창은 열기 애니메이션 없이 바로 나타납니다. Direct3D·CUDA 초기화(NVIDIA 드라이버 기동 0.5–0.7초)는 그 뒤 백그라운드에서 진행되고, 끝나는 즉시 GPU 표시로 전환됩니다. |
| 대용량 JPEG | 2 MP 이상 baseline JPEG은 최대 12개 띠로 나눠 **병렬 디코딩**(45 MP 345 → 126 ms). 결과는 한 번에 디코딩한 것과 비트 단위로 같습니다. MCU 행 경계에 restart marker(DRI)가 있으면 marker에서 띠를 잘라 모든 코어에 나누고, 어느 띠도 위쪽 데이터를 다시 읽지 않습니다: 13억 화소 NASA 카리나 모자이크가 15초 → 1.2초, 행마다 restart가 있는 45 MP 사진이 124 → 39 ms. progressive JPEG은 DC 스캔만 읽은 1/8 미리보기를 먼저 보여줍니다. |
| 초대형 이미지 | 텍스처가 VRAM 예산(기본 128 MB, 8-bit 약 24 MP)보다 커지는 이미지는 **타일 단위로 스트리밍**합니다. 박스 필터로 만든 축소 피라미드 중 거친 단계(예산의 1/4 이하)만 GPU에 늘 두고, 확대 배율에 맞는 단계의 1024×1024 타일을 화면에 보이는 것만, 가운데부터 올립니다. 타일이 올라오기 전에는 더 거친 그림을 먼저 보여 주고, 예산을 넘으면 가장 오래 안 쓴 타일부터 내립니다. 50% 미만에서는 모든 단계가 박스 필터 평균이므로 최근접 필터도 평균된 단계에서 샘플링합니다. 2560×1440 전체 화면에서 NASA Roman 카리나 성운 모자이크(45680×28406, 13억 화소)를 열면 Deneb 전체의 VRAM 사용량이 화면 맞춤으로 처음 열 때 83 MB, 800%부터 화면 맞춤까지 확대·축소하고 이동하는 동안 최대 약 220 MB입니다(본 타일은 예산까지 캐시로 남김, 이전 5 GB). 디코딩 후 업로드도 2.8초에서 0.5초로 줄었습니다. 예산은 `Deneb.ini`의 `vram-budget`(MB)입니다. |
| JPEG 2000 미리보기 | 큰 JPH/JP2는 1/8 등 축소 해상도를 먼저 디코딩해 보여주고(화면 맞춤 상태에서는 원본과 구분 불가), 전체 해상도가 끝나면 교체합니다. |
| GPU 코덱 | HTJ2K/JPEG 2000은 GPU가 준비되면 **nvJPEG2000**(16384×4096 8-bit 약 40 ms), 그 전이나 NVIDIA GPU가 없으면 **OpenJPH 타일 병렬** CPU 디코딩. 두 경로 모두 비트 단위로 동일한 결과. 다른 프로그램(AI 작업, 게임 등)이 GPU를 70% 이상 쓰는 동안에는 CPU와 GPU 중 덜 바쁜 쪽에서 디코딩합니다(0.5초마다 확인, Deneb 자신의 사용량은 빼고 계산). GPU 코덱이 켜져 있으면 `.jph` 저장도 nvJPEG2000이 인코딩하고, 그렇지 않으면 OpenJPH가 씁니다(픽셀은 동일). Config > GPU codec을 끄면 둘 다 항상 CPU이고, 끈 상태로 시작하면 CUDA를 띄우지 않습니다. 화면 표시는 항상 GPU입니다. |
| 고속 브라우징 | PageDown/PageUp(→/←, Space/Backspace)으로 폴더 내 이전/다음 이미지. 진행 방향으로 3장 + 반대 방향 1장을 미리 디코딩·GPU 업로드해 둡니다(메모리 예산 내 LRU). 디코딩한 화소가 그 예산의 1/4을 넘는 JPEG·PNG(RAM 32 GB 이상에서 약 8억 화소, 16 GB에서 약 4억 화소)는 미리 디코딩하지 않고 화면에 띄울 때 디코딩합니다: 13억 화소 카리나 모자이크 옆에 같은 크기 파일이 있어도 열 때 최대 메모리가 11.7 GB에서 6.2 GB로 줄었습니다. |
| 확대/축소 | 휠 = 커서 기준 확대/축소. 100% 미만은 기본 **Catmull-Rom**으로 리샘플링(Mitchell-Netravali·Lanczos·Linear·Nearest-Neighbor 선택 가능, `S`로 Nearest-Neighbor와 전환), 100% 이상은 픽셀 격자가 켜져 있으면 **Nearest-Neighbor**, 격자를 끄면(`G`) 확대도 같은 필터로 보간. 1–8 키 = 100%…12800%. |
| 픽셀 값 그리드 | 일정 배율 이상에서 픽셀 격자와 값을 셀 안에 즉시 표시(셰이더에서 직접 그림, 개수와 무관하게 빠름). 8-bit `000`, 12-bit 이상은 `000`(상위) / `.00`(하위 2자리) 두 줄, 컬러는 R/G/B 세 줄. 앞자리 0은 흐리게. |
| 채널 분리 | `C`로 RGB → R → G → B → A 순환. 분리된 채널은 그레이로 표시되고 그 채널 값이 그리드에 표시됩니다. |
| 비트 깊이 | 12/16-bit를 원래 값 그대로 보관. 표시는 실제 비트 깊이 기준(`L`로 min–max 자동 레벨). |
| HDR | PQ·HLG(BT.2020) AVIF/HEIF/JPEG XL/PNG를 파일의 색 정보(CICP)대로 표시. 일반 모니터에서는 BT.2390 톤 매핑으로 SDR 화면에 맞추고, Windows HDR이 켜진 모니터에서는 FP16 scRGB로 모니터 최대 밝기까지 출력합니다. `L`(자동 레벨)은 원래 신호 값을 보여줍니다. SDR 이미지는 이전과 같은 경로입니다. |
| .gz / .zst | `name.bmp.gz`, `name.jph.gz` 등 즉시 해제. Luciora의 다중 멤버 gzip은 멤버 단위 **병렬 해제**(Python 2.1 s → 18 ms). |
| ROI | 우클릭 드래그(또는 Shift+드래그)로 선택 → `Ctrl+C` 클립보드 복사(화면 그대로의 비트맵 + **원본 값 16-bit PNG**), `Ctrl+X` 잘라내기 보기, `Ctrl+S` PNG/TIFF/**JPH(무손실 HTJ2K)** 저장. JPEG은 JPEG으로도 저장(아래). |
| 저장 시 메타데이터 | PNG와 TIFF는 원본(JPEG, PNG, TIFF, WebP, AVIF, HEIF, JPEG XL, JPEG 2000)의 **ICC 프로필**이 픽셀에 맞으면 유지합니다. CMYK JPEG의 프로필이나, Deneb가 회색으로 판단한 이미지의 RGB 프로필은 넣지 않습니다. PNG는 AVIF/HEIF/JPEG XL/PNG의 **CICP 색 정보**(`cICP`: HDR PQ/HLG, BT.2020, Display P3, sRGB)도 유지하므로 저장한 HDR 크롭을 다시 열면 HDR로 보입니다. 이때 색 정보가 있는 10/12-bit 이미지는 PNG·CICP 규격대로 16-bit 전체 범위로 늘려 저장합니다(색 정보가 없는 10–16-bit 데이터는 이전처럼 값 그대로 `sBIT`와 함께 저장). PNG에는 JPEG, PNG, WebP, AVIF, HEIF의 **EXIF**도 넣습니다. 픽셀을 화면에 보이는 방향으로 저장하므로 방향은 1로, 픽셀 크기는 저장한 크기로 바꾸고 썸네일은 뺍니다. `Ctrl+C`로 복사하는 PNG도 같지만 EXIF는 넣지 않습니다. 유지하지 않는 것: XMP, TIFF·JPH의 CICP(TIFF에는 표준 위치가 없고 JPH는 sRGB/회색 colr 박스를 그대로 씀), `.gz`/`.zst` 파일의 메타데이터(이를 위해 다시 압축을 풀지 않음). 메타데이터는 저장할 때 파일 헤더에서만 읽고, 열 때는 읽지 않습니다. |
| JPEG 무손실 크롭 | JPEG에서 `Ctrl+S`를 누르면 **JPEG - lossless crop** 형식이 추가되고 기본으로 선택됩니다. 영역의 DCT 블록을 새 JPEG으로 그대로 옮기므로(TurboJPEG 변환, `jpegtran -crop`과 같은 방식) 디코딩·재압축이 없습니다. 크롭은 원본의 계수를 그대로 가지므로 같은 픽셀로 보입니다(크로마 서브샘플링이 있으면 가장 바깥 1–2 px 행·열은 색 업샘플링이 바깥 픽셀을 더 이상 보지 못해 조금 다를 수 있음). EXIF·ICC·XMP·주석은 유지하고(휴대폰이 JPEG 뒤에 붙이는 이미지, 곧 HDR 게인맵·깊이 맵의 MPF 색인은 그 이미지가 크롭에 없으므로 뺍니다), 전체 이미지의 EXIF 썸네일은 빼고 픽셀 크기 값은 갱신합니다. 방향 태그는 그대로 두므로 크롭은 선택한 영역과 같은 방향으로 보입니다. JPEG 블록은 8 또는 16 px이라 크롭의 (저장 기준) 위·왼쪽 가장자리는 그 격자까지 바깥으로 넓어지며, 실제로 저장된 영역은 토스트에 표시됩니다. progressive·산술 부호화·12-bit 파일은 그 형식을 유지하고 restart marker도 유지합니다. 열려 있는 파일 위에 저장하면 임시 파일을 거쳐 바꾸고 다시 읽습니다. 밝기·대비·컬러 보정은 블록에 넣을 수 없어, 보정한 JPEG과 무손실(SOF3) JPEG은 PNG/TIFF/JPH로 저장합니다. |
| 밝기·대비·컬러 | `B`를 누른 채 마우스를 움직이면 위아래는 밝기, 좌우는 대비(−100…+100), `N`을 누른 채 움직이면 위아래는 색온도(따뜻함/시원함), 좌우는 채도(선명/흑백)가 대화상자 없이 바로 화면에 반영됩니다. ROI가 있으면 그 영역(이미지당 최대 16개, 조정 중 외곽선 표시), 없으면 이미지 전체에 적용됩니다. 픽셀은 그대로 두고 값만 파일별로 세션 동안 보관해 이미지 셰이더로 적용하므로 확대·픽셀 값에는 영향이 없으며 `B`와 `N`의 값은 서로 유지됩니다. `Ctrl+Z` / `Ctrl+Y` 실행 취소 / 다시 실행, `Ctrl+R` 전체 지우기(되돌릴 수 있음). 저장과 복사는 컴퓨트 셰이더(GPU가 없으면 비트 일치 AVX2 + 멀티스레드 CPU 경로)로 값을 구워 넣고, `.jph`로 저장하면 그 GPU 버퍼를 nvJPEG2000이 **그대로 인코딩**합니다(픽셀이 CPU를 거치지 않음). 열려 있는 파일 위에 저장하면 다시 읽어 두 번 적용되지 않습니다. |
| 탐색기 썸네일 | `DenebThumb.dll`(IThumbnailProvider)이 Windows가 미리보기를 못 만드는 형식의 썸네일을 그립니다. JPEG 2000은 축소 해상도 디코딩으로 빠르게, `.gz`는 압축을 다 풀기 전에 내용을 확인해 이미지가 아닌 압축 파일은 바로 건너뜁니다. |

<table>
<tr><td><img src="docs/images/overview.png" alt="16K 12-bit HTJ2K 영상과 정보 패널"></td>
<td><img src="docs/images/values-12bit.png" alt="12-bit 픽셀 값 그리드"></td></tr>
<tr><td><img src="docs/images/values-rgb.png" alt="RGB 픽셀 값"></td>
<td><img src="docs/images/roi.png" alt="ROI 선택"></td></tr>
</table>

![탐색기 썸네일: .bmp.gz, .exr, .jxl, .qoi, .jph](docs/images/explorer-thumbnails.png)

## 지원 포맷

| 포맷 | 확장자 | 디코더 |
|---|---|---|
| HTJ2K / JPEG 2000 Part 15 | `.jph` `.jhc` `.j2c` | nvJPEG2000(GPU) / OpenJPH(CPU, 타일 병렬) |
| JPEG 2000 | `.jp2` `.j2k` `.jpc` `.jpx` `.jpf` | nvJPEG2000 / OpenJPEG |
| JPEG XL | `.jxl` | libjxl |
| AVIF | `.avif` `.avifs` | libavif + dav1d |
| HEIC / HEIF | `.heic` `.heif` `.hif` | libheif + libde265 (DLL) |
| WebP | `.webp` | libwebp |
| JPEG (8/12-bit, 무손실) | `.jpg` `.jpeg` `.jfif` | libjpeg-turbo (EXIF 회전 적용, 큰 파일은 병렬 분할 디코딩) |
| JPEG-LS | `.jls` | CharLS |
| PNG / APNG | `.png` | libspng (16-bit, sBIT), APNG 프레임 합성은 자체 구현 |
| TIFF / BigTIFF | `.tif` `.tiff` | libtiff (압축 스트립/타일 병렬 디코딩) |
| OpenEXR | `.exr` | tinyexr |
| QOI | `.qoi` | 자체 구현 |
| PNM / PAM / PFM | `.pgm` `.ppm` `.pbm` `.pnm` `.pam` `.pfm` | 자체 구현 (16-bit, float) |
| BMP | `.bmp` `.dib` | 자체 구현 (그레이 팔레트는 그레이로) |
| GIF | `.gif` | 자체 구현 |
| TGA, PSD, HDR | | stb_image |
| JPEG XR, DDS, ICO, 카메라 RAW 등 | `.jxr` `.wdp` `.dds` `.dng` `.cr2` … | Windows Imaging Component |
| gzip / zstd 래핑 | `*.gz` `*.zst` | libdeflate(병렬) / zstd |

포맷은 확장자가 아니라 파일 시그니처로 판별합니다.

GIF, APNG, WebP, JPEG XL, AVIF 애니메이션을 재생합니다. 첫 프레임은 정지 이미지와 똑같이 열리고(같은 디코딩,
같은 프리페치, 같은 썸네일), 화면에 뜬 뒤에 백그라운드 스레드가 다음 프레임을 디코딩합니다. 첫 루프의 프레임이
메모리 예산(남은 실제 메모리의 1/4, 최대 1.5 GB) 안에 들어가면 모두 보관해서, 두 번째 루프부터는 디코딩 없이
재생합니다(1080p 60프레임 약 475 MB, 4K 30프레임 약 950 MB, 다른 파일로 넘어가면 바로 해제). 예산을 넘는
애니메이션은 몇 장만 앞서 디코딩하며 루프마다 다시 디코딩합니다. 애니메이션 WebP는 여러 프레임을 동시에 디코딩합니다.

## 단축키

| 키 | 동작 |
|---|---|
| PageDown / → / Space | 다음 이미지 |
| PageUp / ← / Backspace | 이전 이미지 |
| Home / End | 처음 / 마지막 |
| 휠 / Ctrl+휠 / Shift+휠 | 확대·축소(단계는 Config > Wheel zoom) / 미세 확대 / 이전·다음 |
| 가운데 클릭 | 100% ↔ 화면 맞춤 |
| 왼쪽 드래그 | 이동 |
| 오른쪽 드래그, Shift+드래그 | ROI 선택 (`Ctrl+A` 전체) |
| F / 0 / 1…8 / + − | 화면 맞춤 / 확대 초기화(열었을 때처럼, 100% 이하) / 100%…12800% / 확대·축소 |
| C, Shift+C / Ctrl+0…4 | 채널 순환 / 합성·R·G·B·A |
| L | 레벨: 비트 깊이 전체 ↔ 자동(min–max) |
| G / V / S | 픽셀 격자(끄면 확대도 부드럽게) / 픽셀 값 / 확대·축소 필터: 부드럽게 ↔ Nearest-Neighbor |
| P / . / , | 애니메이션: 일시정지·재생 / 다음 프레임 / 이전 프레임 |
| Ctrl+C / Ctrl+X / Ctrl+Z / Ctrl+S | ROI 복사 / 잘라내기 / 되돌리기(크롭 또는 보정) / 저장. 복사와 저장에는 밝기·대비·컬러 보정이 적용됨 |
| B (누른 채) + 마우스 | 밝기(위아래)·대비(좌우): ROI가 있으면 그 영역, 없으면 이미지 전체. 창 크기의 절반 정도인 흰 가는선 정사각형이 가운데 뜨고 커서는 그 중심에서 시작합니다. 아래 변의 눈금자가 대비, 왼쪽 변의 눈금자가 밝기이고 현재값이 커서 위치에 표시됩니다. `B`를 떼면 편집이 끝나고 값은 유지됩니다. 누른 상태에서 Esc는 이동 취소 |
| N (누른 채) + 마우스 | 컬러 밸런스 — 색온도(위 따뜻한 톤 / 아래 시원한 톤)·채도(오른쪽 선명 / 왼쪽 흑백·물빠진 색): `B`와 같은 흰 정사각형·눈금자(좌측 `T`, 하단 `S`, RGB 이미지). `N`을 떼면 상태 유지, Esc는 이동 취소 |
| Ctrl+Y / Ctrl+R | 다시 실행 / 밝기·대비·컬러 보정 전체 지우기 |
| Ctrl+Shift+C | 파일 경로 복사 |
| Ctrl+O, 파일 드롭 / F5 | 열기 / 다시 읽기 |
| Delete | 파일을 휴지통으로 옮기고 다음 이미지를 표시. 먼저 확인을 묻고, "Don't ask me again"을 체크하면 더 묻지 않음(Config > Ask before deleting으로 다시 켬). |
| I / Tab / F1 | 정보 패널 / 하단 상태 패널(상태 기억) / 도움말 |
| F11, Enter, 더블클릭 | 전체 화면 |
| Esc | ROI 해제 → 전체 화면 해제 → 종료 |
| Alt+Space, 제목 표시줄 아이콘 | 창 메뉴: View(화면 맞춤·확대 초기화·100%·전체 화면), Config(확대·축소 필터, 휠 확대 단계, 픽셀 격자, 픽셀 값, 정보 패널, 상태 패널, 배경, GPU 코덱, 삭제 전 확인), 도움말, About. 항목마다 단축키가 함께 표시되며, 키는 바꿀 수 있습니다(아래 "단축키 바꾸기"). |

휠 확대 단계는 기본값인 확대 단계(100, 150, 200, 300% …) 외에 노치당 ×2, ×1.25, ×1.1을 고를 수 있고, `Deneb.ini`의 `wheel-zoom`에 1.01–4 사이 배율을 직접 적어도 됩니다. 정밀 터치패드의 스크롤·핀치는 움직인 만큼 부드럽게 확대·축소하며, 같은 비율을 따릅니다. Ctrl+휠은 항상 ×1.1입니다.

Config에서 바꾼 설정은 같은 단축키로 바꾼 것까지 바로 `%APPDATA%\Deneb\Deneb.ini`에 저장됩니다. `Deneb.exe` 옆에 `Deneb.ini`가 있으면 그 파일을 씁니다(포터블). 확대 배율, 채널, 레벨, ROI는 저장하지 않습니다. `vram-budget`(16–65536 MB, 기본 128)은 `Deneb.ini`에서만 정합니다: 이미지 하나가 VRAM에 둘 수 있는 양으로, 이보다 큰 이미지는 타일로 스트리밍합니다(화면에 보이는 타일은 항상 유지). `max-threads`(1–1024, 기본 `auto`)도 마찬가지입니다: Deneb와 코덱 라이브러리가 디코딩에 동시에 쓰는 CPU 스레드의 최대 수로, `auto`는 다른 프로그램을 위해 하드웨어 스레드 하나를 남깁니다(32개 중 31개).

### 단축키 바꾸기

창 메뉴에 있는 단축키는 물론 메뉴에 없는 키까지, 모두 **`deneb_keys.ini`**에서 바꿀 수 있습니다. 파일은 처음 실행할 때 `Deneb.ini`와 같은 곳에 만들어집니다: `%APPDATA%\Deneb\deneb_keys.ini`, 또는 `Deneb.exe` 옆에 `Deneb.ini`나 `deneb_keys.ini`가 있으면 그 옆(포터블). 메모장으로 열어 고치고 Deneb를 다시 실행하면 됩니다. 파일을 지우면 기본값으로 돌아가고, 지운 줄은 기본 키와 함께 다시 추가됩니다.

```ini
[View]
Fit to window=F
Full screen=F11, Enter

[Config]
Pixel grid=G

[Instance]
Next image=PageDown, Right, Space
Save=^S
```

- **섹션**은 메뉴입니다: `[View]`, `[Config]`, `[Config/Background]`(Config의 하위 메뉴), `[Menu]`(Help, About). **`[Instance]`**는 어느 메뉴에도 없는 키입니다: 이미지 넘기기, 확대 배율, 채널, 복사, 저장 등.
- **줄**은 `항목 이름 = 키, 키 ...`입니다. 항목 이름은 파일에 적힌 메뉴 이름 그대로입니다. 키를 여러 개 주려면 쉼표로 나누고, 값을 비우면 키가 없습니다.
- 키 앞에 **`^`**(Ctrl), **`+`**(Shift), **`!`**(Alt)를 붙입니다. 띄어쓰지 않습니다: `^S`는 Ctrl+S, `^+C`는 Ctrl+Shift+C, `+C`는 Shift+C, `!Enter`는 Alt+Enter입니다.
- 같은 키를 두 항목에 주면 파일에서 먼저 나오는 항목이 가지고, 다른 쪽은 키가 없습니다. 메뉴에는 항목의 첫 번째 키가 표시됩니다.
- 마우스, 휠, `B` / `N`을 누른 채 조정하는 동작은 바꿀 수 없습니다. F1 도움말에는 기본 키가 적혀 있습니다.

**키 이름**은 줄이지 않고 전체를 씁니다. 글자와 숫자는 그대로 씁니다(`G`, `5`).

| 키 | 쓰는 법 | 키 | 쓰는 법 |
|---|---|---|---|
| Page Down / Page Up | `PageDown` / `PageUp` | 방향키 | `Left` `Right` `Up` `Down` |
| Home / End | `Home` / `End` | Insert / Delete | `Insert` / `Delete` |
| Enter / Space | `Enter` / `Space` | Backspace / Tab | `Backspace` / `Tab` |
| Esc | `Esc` | F1 – F24 | `F1` … `F24` |
| 숫자패드 0 – 9 | `Numpad0` … `Numpad9` | 숫자패드 + / − | `NumpadPlus` / `NumpadMinus` |
| + / − (본 키) | `Plus` / `Minus` | , . / | `Comma` `Period` `Slash` |

## 설치

[Releases](https://github.com/embistel/Deneb/releases)에서 `DenebSetup-<버전>.exe`를 실행합니다.

- 현재 사용자용 설치(`%LOCALAPPDATA%\Programs\Deneb`), 관리자 권한 불필요
- "Install and associate image files" 선택 시 `.jph` `.j2c` 등 아직 다른 프로그램이 차지하지 않은 형식은
  Deneb이 기본 뷰어가 되고, 나머지(`.jpg` `.png` …)는 "연결 프로그램"에 추가됩니다. Windows는 이미 지정된 기본
  앱을 프로그램이 바꾸지 못하게 막으므로, 해당 형식은 파일 우클릭 → 연결 프로그램 → 다른 앱 선택 → Deneb → 항상 으로 지정하세요.
- `.gz`: 다른 프로그램이 `.gz`를 차지하고 있지 않으면 더블클릭 시 Deneb이 열리도록 선택할 수 있습니다(기본 선택, `*.bmp.gz` 프레임용).
  어느 쪽이든 모든 `.gz` 파일의 우클릭 메뉴에 "Open with Deneb"이 추가됩니다. 이미지가 아닌 `.gz`를 열면 Deneb이 오류를 표시합니다.
- 탐색기 썸네일은 두 설치 방식 모두에서 등록됩니다. 다른 프로그램(또는 Windows)의 썸네일 처리기가 이미 있는 형식은 그대로 두고, 그 형식의 기본 앱을 Deneb으로 정한 경우에만 Deneb 썸네일을 씁니다(나중에 기본 앱을 바꿔도 다음 실행 때 반영).
- 제거: 설정 → 앱 → Deneb image viewer, 또는 설치 폴더(`%LOCALAPPDATA%\Programs\Deneb`)의 `Uninstall.exe`. 설치 파일에서 설치할 파일들을 뺀 제거 전용 프로그램입니다. 1.3.1까지는 설치 파일 전체가 `DenebSetup.exe`라는 이름으로 남았는데, 1.4.0 이상을 설치하면 지워집니다.
- 무인 설치: `DenebSetup-<버전>.exe /S` (`/noassoc` 연결 없이, `/nogz` `.gz` 더블클릭은 그대로 두기)
- 서명되지 않은 실행 파일이라 SmartScreen 경고가 나오면 "추가 정보 → 실행"을 누르세요.

설치 없이 쓰려면 `Deneb.exe`와 DLL들을 한 폴더에 두고 `Deneb.exe --register` / `--unregister`(연결),
`--register-thumbnails` / `--unregister-thumbnails`(탐색기 썸네일)를 실행하면 됩니다.

## 성능 (측정값)

두 PC에서 측정했습니다:

- **Xeon / RTX 3090**: Xeon E5-2698 v3 (16코어, 2014년), RTX 3090, Windows 10, 3840×2160 30 Hz 모니터. 지금까지 공개한 값입니다(JPEG 화면 표시 시간은 Deneb 1.2.0).
- **i9-14900HX / RTX 4060**: Core i9-14900HX (P 8 + E 16코어, 2024년), RTX 4060 Laptop GPU(3200×2000 60 Hz 패널은 Intel 내장 GPU가 구동), 96 GB, Windows 11, 전원 연결 + 균형 조정 전원 관리 옵션. 이 저장소에서 빌드한 Deneb 1.4.2, 2026년 12월 측정.

–는 그 PC에서 측정하지 않은 파일입니다. 1204×32843 Luciora 프레임은 Xeon에만 있고, 16384×4096 검사 프레임은 i9-14900HX / RTX 4060 PC에만 있는 실제 프레임입니다.

첫 화면(프로세스 생성 → 이미지가 창에 그려질 때까지, i9-14900HX / RTX 4060은 `Deneb.exe --log`로 7회 중앙값, 파일마다 따로 폴더에 둠):

| 파일 | Xeon / RTX 3090 | i9-14900HX / RTX 4060 | 비고 |
|---|---|---|---|
| `.jph` 16384×8192 12-bit, 8 타일, 145 MB | 160–210 ms | 42 ms | 1/8 미리보기, 전체 해상도는 Xeon에서 약 430 ms, i9-14900HX / RTX 4060에서 133 ms에 디코딩 완료 |
| Luciora 프레임 `.jph` 1204×32843 8-bit, 9 타일 | 120 ms | – | 1/32 미리보기 |
| Luciora 프레임 `.bmp.gz` 1204×32843 (151 gzip 멤버) | 156 ms | – | 병렬 해제 15 ms + BMP 9 ms |
| 검사 프레임 `.jph` 16384×4096 8-bit, 4 타일 | – | 28 ms | 1/8 미리보기, 전체 해상도는 84 ms에 디코딩 완료 |
| `.jpg` 1920×1080 | 135 ms | 22 ms | |

JPEG을 연 뒤 **화면에 실제로 보일 때까지**(`tools/viewbench.py`: 화면 캡처로 이미지 중앙의 색 표식을 감지, 중앙값. Xeon은 Deneb 1.2.0, 30 Hz 모니터라 ±33 ms. i9-14900HX / RTX 4060은 Deneb 1.4.2, 60 Hz 패널이라 ±17 ms, 파일마다 9회):

| 파일 | Xeon / RTX 3090 | i9-14900HX / RTX 4060 | 비고 |
|---|---|---|---|
| 1920×1080 (2 MP) | 182 ms | 53 ms | |
| 6000×3375 (20 MP) | 209 ms | 84 ms | 4:4:4는 275 / 114 ms |
| 8256×5504 (45 MP) | 317 ms | 126 ms | |
| 8256×5504 (45 MP) progressive | 409 ms | 122 ms | 1/8 미리보기, Xeon에서 전체 해상도는 약 0.9초 뒤 |

JPEG XL, 같은 방법:

| 파일 | Xeon / RTX 3090 | i9-14900HX / RTX 4060 |
|---|---|---|
| 2 MP | 174 ms | 63 ms |
| 20 MP | 284 ms | 117 ms |
| 45 MP | 430 ms | 202 ms |
| 100 MP | 666 ms | 371 ms |
| 20 MP 무손실 | 545 ms | 307 ms |
| 100 MP 무손실 | 1766 ms | 1241 ms |

디코딩만(웜 상태, `deneb-cli bench`, 최고 기록):

| 파일 | PC | OpenJPH 1스레드 | OpenJPH 타일 병렬 | nvJPEG2000 |
|---|---|---|---|---|
| 16384×8192 12-bit JPH (8 타일) | Xeon / RTX 3090 | – | 244 ms | 143 ms |
| | i9-14900HX / RTX 4060 | 575 ms | 118 ms | 99 ms |
| 16384×4096 8-bit JPH (4 타일) | Xeon / RTX 3090 | 563 ms | 208 ms | 40 ms |
| | i9-14900HX / RTX 4060 | 247 ms | 73 ms | 39 ms |
| 1204×32843 8-bit JPH (9 타일) | Xeon / RTX 3090 | 268 ms | 58 ms | 28 ms |

i9-14900HX / RTX 4060의 16384×8192 이미지는 `tools/make_demo.py`의 웨이퍼, 16384×4096 이미지는 `tools/corpus.py`의 합성 프레임이고 둘 다 `deneb-mkjph`로 만들었습니다. 실제 16384×4096 검사 프레임은 230 / 74 / 39 ms였습니다. i9-14900HX / RTX 4060의 "1스레드"는 `deneb-cli`를 P코어 하나에 고정해 잰 값입니다. i9-14900HX / RTX 4060에서는 타일 병렬 OpenJPH가 nvJPEG2000의 1.2–1.9배 이내로 따라붙습니다(Xeon에서는 1.7–5배 느렸습니다).

Xeon에서 고속 탐색(실제 40 MP 프레임 `.bmp.gz`/`.jph` + 67 MP 프레임, 40 ms 간격 PageDown 27회): 20회 캐시 적중(즉시 표시),
나머지 7회도 키 입력 후 23–32 ms 안에 표시, 작업 집합 1.4 GB(캐시 예산 내).

## 빌드

필요: Visual Studio 2022(C++), vcpkg, (선택) CUDA 13 + nvJPEG2000 SDK.

```powershell
$env:VCPKG_ROOT = "D:\Dev\vcpkg"        # vcpkg 클론 경로
$env:DENEB_NVJPEG2K_ROOT = "D:\Dev\nvjpeg2k-0.12.0\libnvjpeg_2k-windows-x86_64-0.12.0.58_cuda13-archive"   # 선택
.\build.cmd
```

결과물은 `build\release\`에 생성됩니다: `Deneb.exe`, `DenebThumb.dll`, `deneb-cli.exe`, `deneb-mkjph.exe`,
`DenebSetup-<버전>.exe`. 의존 라이브러리는 `vcpkg.json`(manifest)과 `triplets/x64-windows-deneb.cmake`(정적 링크 +
정적 CRT, libheif/libde265만 DLL)로 자동 빌드됩니다. nvJPEG2000이 없으면 JPEG 2000은 CPU로만 디코딩합니다.

## 도구

| 도구 | 용도 |
|---|---|
| `deneb-cli info/hash/bench/selftest/dump/encode/meta/thumb/shellthumb` | 헤드리스 디코딩, 픽셀 SHA-256, 벤치마크(`--cpu`/`--gpu`), 저장 시 유지할 ICC 프로필·EXIF(`meta`), 썸네일(자체 경로 / 탐색기 경유) |
| `deneb-cli frames <file> [outdir] [--loops N]` | 애니메이션 검증: 합성된 모든 프레임(PNG), 지연, 디코딩 시간, 1프레임 대 정지 이미지, 2회차 대 1회차, 최대 메모리 |
| `deneb-cli adjust <in> <out> [--brightness B] [--contrast C] [--roi x0,y0,x1,y1:B,C]… [--crop x,y,w,h] [--cpu\|--gpu]` | 뷰어 없이 밝기·대비 적용: 같은 컴퓨트 셰이더를 쓰고 `.jph`는 GPU 버퍼에서 바로 기록. `--cpu`는 기준 구현 |
| `deneb-cli jpegcrop <in.jpg> <out.jpg> x,y,w,h` | 저장과 같은 JPEG 무손실 크롭(영역은 EXIF 방향을 적용한 화면 기준 픽셀). 실제로 저장된 영역을 출력 |
| `deneb-mkjph <입력> <출력.jph>` | Luciora `Htj2kCodec`과 동일한 설정(가역 5/3, 64×64 코드블록, RPCL, 4096 타일)으로 nvJPEG2000 JPH 생성 |
| `python tools/corpus.py --real <frame.bmp.gz> [--gpu]` | 테스트 코퍼스 생성 후 모든 디코더를 Pillow/OpenCV/원본과 픽셀 비교 (49개 파일 전부 일치) |
| `python tools/make_demo.py`, `tools/make_screenshots.py` | 합성 데모 영상과 README 스크린샷(실제 GPU 경로로 렌더링) |
| `Deneb.exe <파일> --shot out.png [--zoom N --at x,y --channel c --roi x0,y0,x1,y1]` | 실제 GPU 경로로 렌더링한 화면 캡처 |
| `Deneb.exe --log` | `%TEMP%\deneb.log` 에 시작 단계별 시간 기록 |

## 구조

```
src/main.cpp        진입점(명령행, 등록)          src/app.*        창·입력·탐색·ROI·시작 순서
src/renderer.*      D3D11 스왑체인·타일 텍스처     src/shaders/     NN 표시·레벨·채널·격자·값 셰이더
src/hud.*           D2D/DirectWrite 오버레이       src/gdiview.*    D3D 준비 전 첫 프레임(GDI)
src/loader.*        디코딩 스레드·프리페치·캐시     src/codec/       포맷 판별과 각 디코더/인코더
src/player.*        애니메이션 재생(디코딩 스레드·프레임 큐·첫 루프 캐시·프레임 타이머)
src/thumb/          탐색기 썸네일 프로바이더(DLL)  installer/       DenebSetup(사용자별 설치기)
tools/              코퍼스 검증, 데모 영상, 스크린샷, 아이콘, nvJPEG2000 JPH 생성기, 뷰어 벤치마크(viewbench)
```

## 라이선스

Deneb 소스 코드는 [MIT 라이선스](LICENSE)입니다. 이 라이선스는 Deneb 자체 코드에만 적용됩니다.

서드파티 구성 요소의 라이선스는 설치 폴더의 `THIRD_PARTY_NOTICES.txt`에 모여 있습니다. libheif/libde265(LGPL-3.0)는
교체 가능한 별도 DLL로 배포되고, nvJPEG2000 런타임(`nvjpeg2k_0.dll`)은 NVIDIA 라이선스에 따라 수정 없이 함께 배포됩니다.
`docs/images`의 이미지는 합성 데이터(`tools/make_demo.py`)와 Wikimedia Commons CC0 사진(`adjust.webp`)으로 렌더링했습니다.
