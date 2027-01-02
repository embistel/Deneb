# Deneb

[English](README.md) | **한국어**

**다루기 까다로운 이미지까지 바로 여는 빠른 Windows 이미지 뷰어**입니다. 일반 사진은 물론 12·16비트 검사 이미지, 기가픽셀
스캔과 전체 슬라이드 이미지, DICOM, FITS, GeoTIFF, 카메라 RAW, HDR을 지원합니다.

20 MP JPEG은 **0.08초**, 13억 화소 JPEG은 **1.0초**([측정 방법](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md)), 102억 화소 슬라이드는 약 **0.2초** 만에 표시합니다.
확대하면 파일에 저장된 픽셀 값을 그대로 확인할 수 있으며, 측정, 지점 표시, 보정, 분류, 변환을 하나의 창에서 처리합니다.
사진 뷰어의 간편함과 분석 프로그램의 정확한 값 확인을 함께 제공합니다.

무료 오픈 소스(MIT)입니다. **[다운로드](https://github.com/embistel/Deneb/releases)** · **[사용 설명서](https://github.com/embistel/Deneb/blob/main/docs/manual.ko.md)** · [성능](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md)

![NASA 카리나 성운 모자이크(13억 화소) 전체에서 별 하나의 픽셀 값까지 확대](docs/images/zoom.webp)

*NASA 로만 우주망원경의 카리나 성운 모자이크(45680×28406, 1.3 GB JPEG 한 장)를 전체 화면에서 별 하나의 픽셀 값까지 확대합니다. 이미지: NASA, STScI, Caltech/IPAC.*

## 주요 용도

| 이미지 종류 | Deneb의 기능 |
|---|---|
| **검사·머신비전 이미지**: HTJ2K(`.jph`), `.bmp.gz`, `.pgm`, 8~16비트 TIFF와 PNG | 픽셀 격자와 원본 값 표시, 스펙트럼을 포함한 라인 프로파일, 영역 통계, 값 1 단위로 조정하는 클리핑 경고, 결함 위치에 이름을 붙이는 태그 |
| **아주 큰 이미지**: 이어 붙인 스캔, 전체 슬라이드 이미지, 모자이크 | 화면에 보이는 타일만 읽어, 135168×75264 슬라이드를 약 0.2초에 표시하고 메모리는 1.1 GB만 사용 |
| **DICOM 시리즈** | 첫 프레임을 0.1~0.2초에 표시하고 나머지는 백그라운드에서 디코딩. 실제 단위와 파일에 지정된 창(window) 적용 |
| **천문 FITS 프레임** | 자동 스트레치로 열기, 같은 스트레치를 고정해 여러 프레임 비교, 단축키 하나로 불량 프레임 분류 |
| **위성 영상과 고도 데이터** | 마우스 위치의 좌표, NDVI 등 밴드 연산, 음영기복, 지상 거리와 면적 측정 |
| **사진**: JPEG, RAW, HEIC, AVIF, JPEG XL, HDR | 모니터에 맞춘 색으로 빠르게 표시, 단축키 하나로 별점·라벨·폴더 이동, 색 보정 패널, 폴더 단위 변환 |
| **만화책**: `.cbz`, `.cbr`, `.cb7`, `.cbt` | 책 전체를 미리 디코딩해 두고, 빠르게 전체 내용을 확인 |

![림프절 절편의 전체 슬라이드 이미지 두 장: 빈 창에서 첫 장을 열어 슬라이드 전체에서 혈관 속 적혈구까지 100%로 부드럽게 확대하고 끌어 본 뒤, 왼쪽 썸네일 목록에서 둘째 장으로 넘어가 같은 방법으로 살펴봄. 상태 표시줄에 크기와 배율이 보임](docs/images/wsi.webp)

*림프절 절편의 전체 슬라이드 이미지(WSI) 두 장(135168×75264, 102억 화소, 1.8 GB TIFF와 77824×53760)을 실시간으로 녹화했습니다. 화면에 보이는 타일만 파일에서 읽으므로 각각 약 0.2초에 나타나고 메모리는 약 1.1 GB를 씁니다. 첫 장을 통째로 디코딩했을 때는 43 GB였습니다(Xeon E5-2698 v3 2개, RTX 3090, 파일은 디스크 캐시에 있음). 이미지: CAMELYON16, Radboud University Medical Center의 Computational Pathology Group (CC0 1.0).*

<sub>데이터 인용: Litjens, G., Bandi, P., Ehteshami Bejnordi, B., Geessink, O., Balkenhol, M., Bult, P., Halilovic, A., Hermsen, M., van de Loo, R., Vogels, R., Manson, Q. F., Stathonikos, N., Baidoshvili, A., van Diest, P., Wauters, C., van Dijk, M., van der Laak, J. (2018). 1399 H&E-stained sentinel lymph node sections of breast cancer patients: the CAMELYON dataset. GigaScience, 7(6), giy065. https://doi.org/10.1093/gigascience/giy065</sub>

![61 프레임 DICOM 유방 단층 합성 시리즈: 썸네일 줄로 프레임을 끝까지 넘겼다가 돌아오고, viridis·inferno 컬러맵과 컬러 바, 히스토그램 위 커브로 치밀 조직의 값을 넓힘](docs/images/dicom.webp)

*DICOM 유방 단층 합성 시리즈(1890×2457 10-bit 61 프레임, 566 MB): 첫 프레임 뒤에 모든 프레임을 백그라운드에서 디코딩해 두므로 썸네일 줄로 바로 넘겨 보고, 컬러맵과 커브로 치밀 조직을 드러냅니다. 이미지: NCI Imaging Data Commons, 컬렉션 ea1141 (CC BY 4.0).*

<sub>데이터 인용: Comstock, C., Gatsonis, C., Newstead, G., Snyder, B., Gareen, I., Bergin, J., Rahbar, H., Sung, J., Jacobs, C., Harvey, J., Nicholson, M., Ward, R., Holt, J., Prather, A., Miller, K., Schnall, M., Kuhl, C. (2023). Abbreviated Breast MRI and Digital Tomosynthesis Mammography in Screening Women With Dense Breasts (EA1141) (Version 2) [dataset]. The Cancer Imaging Archive. https://doi.org/10.7937/2bas-hr33</sub>

![아르누보 초상화를 보정 패널로: 밝기·대비(B), 톤 레벨(H), 색상 원 하나의 RGB·색조·채도(J), 히스토그램 위 S 커브(C), 자동 색상과 그 커브(T), 선택 영역의 얼굴만 따뜻하게](docs/images/color.webp)

## 다운로드

**[Releases](https://github.com/embistel/Deneb/releases)** → `DenebSetup-<버전>.exe`(설치, 관리자 권한 불필요) 또는 `Deneb-<버전>-portable.zip`.
ARM64 프로세서(스냅드래곤) PC에서는 `DenebSetup-<버전>-arm64.exe` 또는 `Deneb-<버전>-arm64-portable.zip`.

Windows 10 또는 11(x64), AVX2를 지원하는 프로세서(인텔은 2013년, AMD는 2015년 이후), Direct3D 11이 필요합니다. NVIDIA 카드나 인텔 내장
그래픽이 있으면 일부 형식이 더 빨라지지만 필수는 아닙니다. ARM64판은 ARM64용 Windows 11에서 쓰며, 퀄컴 GPU가
있는 PC에서는 아직 직접 시험하지 못했습니다([자세히](docs/install.ko.md#arm64용-windows)).

## 속도

각 뷰어로 JPEG을 열었을 때 **실행부터 사진이 화면에 보일 때까지** 걸린 시간입니다(5회 중앙값, 낮을수록 빠름). 2026년 12월 18일, 노트북 한 대에서 측정했습니다.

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

저장 속도도 빠릅니다. 20~24 MP 사진 12장을 JPEG으로 0.8초, PNG로 1.5초에 변환해, 비교한 다른 뷰어 5종보다 빨랐습니다
([비교](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md#다른-뷰어와-비교-여러-장-저장)). 61프레임 DICOM 시리즈는 첫 프레임을 0.1~0.2초에 표시합니다
([비교](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md#다른-뷰어와-비교-dicom)).

전체 결과, 다른 PC, 메모리, 내장 GPU, 측정 방법: [성능](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md).

## 기능

**열기**
- JPEG부터 HTJ2K, EXR, PSD까지 약 90개 확장자를 지원합니다: [지원 포맷](https://github.com/embistel/Deneb/blob/main/docs/formats.ko.md). HTJ2K, JPEG 2000, JPEG은 더 빠를 때 NVIDIA나 내장 GPU로, 그 밖에는 모든 CPU 코어로 디코딩합니다.
- 메모리나 그래픽 카드에 비해 큰 이미지는 확대하고 움직이는 대로 타일로 읽습니다.
- 앞뒤 이미지를 미리 디코딩하며, 이미지가 수천 장인 폴더도 탐색 목록으로 빠르게 확인합니다.
- Windows가 썸네일을 만들지 못하는 형식의 탐색기 썸네일, EXIF나 태그가 있는 이미지의 배지.

**창과 마우스**
- 마우스를 창 가장자리에 대면 그 자리의 항목이 나타납니다: 폴더의 썸네일(왼쪽), 파일의 페이지와 프레임(아래), 측정·보정 아이콘(오른쪽), 파일 정보(위). 평소에는 이미지를 가리지 않습니다.
- 연속 프레임(`V`): 이전·다음 이미지를 상하 또는 좌우로 이어서 표시합니다. 라인스캔 카메라의 프레임과 만화책에 적합합니다.
- 창의 너비나 높이에 맞추기(`W`), 확대한 위치를 보여 주는 네비게이터(`Z`), 제목 표시줄 숨기기(`Shift+Tab`), 창 크기 지정.

**분석**
- 픽셀 격자와 8~16비트 원본 값 표시, 단일 채널 보기, RAW와 FITS의 베이어 사이트 표시.
- 자동 스트레치, 컬러맵, 클리핑 경고가 있는 컬러 막대, 음영기복.
- 스펙트럼(FFT)을 포함한 가로·세로 프로파일, 화면이나 선택 영역의 통계와 정밀 히스토그램. 보정 패널과 함께 열어 둘 수 있고, 히스토그램은 보정을 따라 바뀝니다.
- 이름을 붙이는 점·사각형 태그. 파일의 메타데이터에 저장됩니다. 카메라의 측거점이 기록된 사진에서는 측거점도 태그 목록에 함께 나옵니다.

**색**
- 모니터에 맞춘 색 관리. 모니터가 표시할 수 없는 색은 잘라내지 않고 표시 가능한 범위로 부드럽게 맞춥니다. HDR 이미지는 Windows HDR에서 최대 밝기로, 일반 모니터에서는 톤 매핑하여 표시합니다.
- 밝기·대비, 노출, 톤 레벨, 색온도(자동 화이트 밸런스 포함), 색상 원, 커브, 자동 색상을 이미지 전체나 선택 영역에 적용. 톤과 컬러는 슬라이더로도 조정: [따라 하기](https://github.com/embistel/Deneb/blob/main/docs/color.ko.md).
- 같은 보정을 다른 이미지에 적용하는 색 프리셋.

**저장과 분류**
- 저장하기 전에는 파일이 바뀌지 않습니다. 픽셀은 그대로 두고 보정을 XMP에만 저장할 수도 있으며, 처음 보정이 함께 남아 언제든 되돌릴 수 있습니다.
- 다시 인코딩하지 않는 JPEG 자르기, 16비트 클립보드 복사, 무손실 HTJ2K.
- 단축키 하나로 이동, 복사, 별점, 라벨 지정. 여러 이미지를 다른 형식·크기·프리셋으로 일괄 변환(`F9`).

**다른 프로그램과 연결**
- `Q`로 보고 있는 파일을 지정해 둔 프로그램에서 엽니다. 스크립트 기반 분석(ImageJ / Fiji), 슬라이드 주석(QuPath), RAW 현상(darktable, Lightroom) 등 전문 작업에 활용할 수 있습니다.
- Deneb는 의료 기기가 아니므로, 진단에는 인증된 DICOM 뷰어를 사용해야 합니다.

모든 단축키와 설정을 바꿀 수 있습니다. 자세한 사용법과 원리: [사용 설명서](https://github.com/embistel/Deneb/blob/main/docs/manual.ko.md), [기능과 동작 방식](https://github.com/embistel/Deneb/blob/main/docs/howto.ko.md).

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

150 %부터 확대해서 볼 때, 화면에 보이는 부분을 신경망이 더 세밀하게 그립니다. Luca Castelli(zyromay)가 만든
[**WinkyUpscaler 2**](https://github.com/zyromay/WinkyUpscaler-2)로, Windows 앱 [Winky](https://getwinky.me)에 쓰이는 오픈 소스 업스케일러입니다. Deneb는 그 두 모델을 자체 GPU 코드로
실행합니다. 150 %부터는 Fast가, 그린 세부가 화면에 거의 다 보이는 300 %부터는 계산량이 5배인 Detailed가 그립니다. RTX 4070 Ti에서 Full HD 화면
하나를 옮겨 볼 때마다 150 %의 Fast는 약 65 ms, 300 %의 Detailed는 약 72 ms가 걸립니다.

- `U`로 업스케일 화면을 켜고 끄고(300 % 아래에서는 먼저 Detailed로 다시 그림), `G`로 확대한 픽셀을 보여 주는 방법을 차례로 바꿉니다. 다른 이름으로 저장과 폴더에 저장에서 150 % 이상 키울 때도 쓸 수 있습니다.
- 세밀한 부분은 이미지에 들어 있던 정보가 아니라 신경망이 추정한 것입니다. 사진, 그림, 지도, 글자에는 좋지만 측정이나 의료 영상에는
  맞지 않습니다. 파일의 픽셀은 그대로이고, DICOM·FITS·16-bit 이미지는 업스케일하지 않습니다.
- 설치할 때 선택한 경우에만 설치됩니다. 선택하지 않으면 관련 파일이 설치되지 않고 메뉴에도 표시되지 않습니다.

## 문서

| 문서 | 내용 |
|---|---|
| **[사용 설명서](https://github.com/embistel/Deneb/blob/main/docs/manual.ko.md)** | 기본 사용법: 창 구성, 폴더 탐색, 확대, 측정, 보정, 저장, 분류, 이미지 종류별 사용법, 문제 해결 |
| [색 보정 따라 하기](https://github.com/embistel/Deneb/blob/main/docs/color.ko.md) | 색 보정 패널마다 보정 전·후 그림 |
| [단축키·마우스·설정](https://github.com/embistel/Deneb/blob/main/docs/keys.ko.md) | 모든 키와 마우스 동작, `Deneb.ini` 설정, `deneb_keys.ini`로 단축키 바꾸기 |
| [지원 포맷](https://github.com/embistel/Deneb/blob/main/docs/formats.ko.md) | 지원 포맷과 디코더, 애니메이션, 다중 페이지 TIFF, 만화책, DICOM, FITS, GeoTIFF |
| [설치](https://github.com/embistel/Deneb/blob/main/docs/install.ko.md) | 설치 프로그램이 하는 일, 파일 연결, 무인 설치, 포터블, 제거 |
| [성능](https://github.com/embistel/Deneb/blob/main/docs/performance.ko.md) | 다른 뷰어와 비교(JPEG, JPEG XL, 13억 화소, DICOM, 여러 장 저장)와 측정값 |
| [기능과 동작 방식](https://github.com/embistel/Deneb/blob/main/docs/howto.ko.md) | 기능별 동작 원리: 첫 화면, 병렬 디코딩, 타일 스트리밍, GPU 코덱, HDR, 저장과 메타데이터 |
| [빌드](https://github.com/embistel/Deneb/blob/main/docs/build.ko.md) | 소스에서 빌드, 도구, 소스 구조 |

Deneb 안에서 `F1`을 누르면 이미지 위에 단축키와 마우스 도움말이 한 페이지씩 나옵니다. 나머지 설명과 단축키 바꾸기는 Settings(Alt+Space, `T`)의 *Keys & help* 페이지에 있습니다.

## 설치

`DenebSetup-<버전>.exe`를 실행합니다. "Install and associate image files"를 고르면 다른 프로그램이 맡지 않은 형식은 Deneb로 열리고, 나머지는
"연결 프로그램"에 추가됩니다. 다른 앱이 이미 맡은 기본 앱은 Windows에서 직접 바꿔야 합니다. 나중에는 Settings > *File types*에서 바꿉니다.
설치하지 않으려면 포터블 zip을 풀고 `Deneb.exe`를 실행합니다.

실행 파일에 서명이 없어서 SmartScreen 경고가 나올 수 있고("추가 정보 → 실행"), 갓 나온 버전은 Defender가 막을 수 있습니다. 파일의 SHA-256이
릴리스 페이지의 값과 같은지 확인하고, 탐지 이름을 적어 [이슈](https://github.com/embistel/Deneb/issues)로 알려 주세요.

파일 연결, 썸네일, 무인 설치, 업그레이드와 제거: [설치](https://github.com/embistel/Deneb/blob/main/docs/install.ko.md).

## 라이선스

Deneb 소스 코드는 [MIT 라이선스](LICENSE)입니다. 이 라이선스는 Deneb 자체 코드에만 적용됩니다.

서드파티 구성 요소의 라이선스는 설치 폴더의 `THIRD_PARTY_NOTICES.txt`에 모여 있습니다. libheif/libde265(LGPL-3.0)와
LibRaw(LGPL-2.1/CDDL-1.0)는 교체 가능한 별도 DLL로 배포되고, nvJPEG2000·nvJPEG 런타임(`nvjpeg2k_0.dll`, `nvjpeg64_13.dll`)은 NVIDIA 라이선스에 따라 수정 없이 함께 배포됩니다.
선택해서 설치하는 AI 업스케일(`DenebUpscale.dll`)은 [WinkyUpscaler 2](https://github.com/zyromay/WinkyUpscaler-2)(Fast와 Detailed 모델)를 Deneb에 맞게 고친 것입니다: Copyright 2026 Luca Castelli (zyromay / Winky, [getwinky.me](https://getwinky.me)), Apache License 2.0. 고지문과 라이선스는 함께 설치되는 `DenebUpscale-LICENSE.txt`에 있습니다.
`docs/images`의 이미지는 합성 데이터(`tools/make_demo.py`), Wikimedia Commons CC0 사진(`adjust.webp`, 색 보정 따라 하기의 `guide-*.webp` 그림: `tools/make_color_guide.py`), AI로 생성한 초상화(`Art_Nouveau_goddess.png`: `color.webp`, `manual-window.webp`, `manual-original.webp`, `manual-histogram.webp`, 따라 하기), [rawdb.dnglab.org](https://rawdb.dnglab.org)의 CC0 카메라 RAW 파일(`manual-tags.webp`), 윈저 매케이의 *Little Nemo in Slumberland* 1905년 12월 3일 자(`manual-comic.webp`, 퍼블릭 도메인), 제작자가 제공한 라인스캔 카메라의 프레임(`continuous-scan.webp`), [*Cory Doctorow's Futuristic Tales of the Here and Now*](https://archive.org/details/CoryDoctorowsFuturisticTalesOfTheHereAndNow)의 "Craphound" 페이지(IDW Publishing, 2008; 각색 Dara Naraghi, 그림 Paul McCaffrey; [CC BY-NC-SA 3.0 US](https://creativecommons.org/licenses/by-nc-sa/3.0/us/), 이 그림을 담은 `continuous-comic.webp`에도 같은 라이선스 적용), NASA 로만 우주망원경의 카리나 성운 모자이크(`zoom.webp`: NASA, STScI, Caltech/IPAC; `tools/make_screenshots.py`), Wikimedia Commons의 퍼블릭 도메인 그림 두 장(`upscale.webp`: [1739년 파리 지도](https://commons.wikimedia.org/wiki/File:1739_map_of_Paris_by_Michel-%C3%89tienne_Turgot_and_Louis_Bretez.jpg)와 Google Art Project의 [별이 빛나는 밤](https://commons.wikimedia.org/wiki/File:Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg); `tools/make_upscale_demo.py`), NCI Imaging Data Commons의 유방 단층 합성 시리즈(`dicom.webp`: 컬렉션 ea1141, CC BY 4.0, [DOI 10.7937/2bas-hr33](https://doi.org/10.7937/2bas-hr33); `tools/make_dicom_demo.py`)로 렌더링했습니다. `wsi.webp`는 CAMELYON16 데이터셋(Radboud University Medical Center의 Computational Pathology Group, CC0 1.0, [DOI 10.1093/gigascience/giy065](https://doi.org/10.1093/gigascience/giy065))의 슬라이드 두 장을 연 Deneb 창을 녹화한 것입니다.
