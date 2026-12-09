# Deneb: 지원 포맷

[English](formats.md) | **한국어** · [README](../README.ko.md)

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
| TIFF / BigTIFF | `.tif` `.tiff` | libtiff (압축 스트립/타일 병렬 디코딩, 다중 페이지 파일의 모든 페이지) |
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

다중 페이지 TIFF는 한 페이지짜리 파일과 똑같이 첫 페이지로 열리고, 제목 표시줄과 상태 표시줄에 페이지가
나옵니다(`page 3/12`). 애니메이션 프레임 키가 페이지에도 그대로 동작합니다. `.` / `,`(또는 Ctrl+PageDown /
Ctrl+PageUp)는 다음 / 이전 페이지, Ctrl+Home / Ctrl+End는 첫 / 마지막 페이지이고, `P`를 누르면 페이지를 차례로
넘기며 재생합니다(한 장에 최소 0.1초, 마지막 다음은 첫 페이지). 페이지마다 크기, 비트 깊이, 압축이 달라도 됩니다.
각 페이지는 폴더의 파일처럼 따로 디코딩됩니다. 넘기는 방향으로 다음 두 페이지와 이전 한 페이지를 미리 디코딩하고,
두 번째 페이지부터는 파일을 매핑해서 그 페이지 부분만 읽습니다(수 GB짜리 스택도 페이지마다 전체를 읽지 않음).
다음 페이지의 크기가 같으면 확대 배율, ROI, 채널이 그대로 유지되고, 밝기·컬러 보정은 페이지마다 따로 보관됩니다.
저장하면 화면의 페이지가 저장되고(`name_p3.png`), 다중 페이지 파일 자체에 덮어쓰기는 그 페이지만 남게 되므로
거부됩니다. Ctrl+Home / Ctrl+End는 애니메이션의 첫 / 마지막 프레임으로도 이동합니다.
