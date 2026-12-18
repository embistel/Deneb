# 차세대 로드맵: 디코드 속도와 NVIDIA 밖의 GPU

2026-12-17, Deneb 1.6.8 기준으로 쓴 계획입니다. 아래의 "예상"은 가설이고, 단계마다 먼저 잴 것을 적어 두었습니다. 다른
PC(iGPU가 있는 PC)에서 이어서 진행하려고 만든 문서입니다.

**진행 상황 (2026-12-18)**: iGPU가 있는 노트북에서 0단계를 재고 **4단계(하드웨어 JPEG 엔진)를 구현**했습니다
(`src/codec/igpu.cpp`). **JPEG XL의 iGPU 띠 겹치기**(libjxl 패치 `ports/libjxl`, `src/codec/jxlgpu.cpp`)도 넣었고,
Config > Integrated GPU로 켜고 끕니다. 결과는 각 단계 아래 "결과"에 있습니다. 1·2·3·5단계는 그대로입니다.
다른 포맷(AVIF, HEIC, WebP)은 조사하고 AVIF의 iGPU 시제품을 만들었습니다: "다른 포맷: iGPU로 더 빨라질 곳".

## 결론부터

- 큰 JPEG 디코드의 병목은 **직렬인 Huffman(엔트로피) 디코딩**입니다. IDCT, 업샘플링, 색 변환은 이미 여러 코어에서 잘 나뉩니다.
- iGPU가 IDCT·색 변환을 나눠 맡는 하이브리드는 만들 수 있지만, 큰 JPEG에서 얻을 폭은 작다고 봅니다(근거는 아래 표).
- 그래서 순서는 이렇습니다.
  1. **CPU 알고리즘**: 모든 PC에서 빨라지고, 이 Xeon에서도 개발·측정할 수 있습니다.
  2. **제조사와 무관한 GPU 기반**: 어댑터 선택, GPU 부하 측정.
  3. **iGPU 활용**: 하드웨어 JPEG 엔진, 그다음 실험으로 compute 후반부.

## 지금 코드 (1.6.8)

| 무엇 | 어디 | 요점 |
|---|---|---|
| JPEG 디코드 입구 | `src/codec/jpeg.cpp` `DecodeJpeg` | 2 MP 이상의 8-bit baseline은 `DecodeStrips8`이 가로 띠(strip)로 나눠 디코드 |
| restart 마커 strip | `DecodeRestartStrips8` | 마커에서 띠마다 독립 디코드. 반복 작업이 없어 `MaxThreads()`까지 확장 |
| 마커 없는 strip | `DecodeStrips8`, `StripBounds`, `EntropyShare` | TurboJPEG 부분 디코드. 띠 위쪽의 Huffman은 매번 다시 풀기 때문에 앞쪽 띠를 크게 잡음. `JpegThreads()` 12에서 멈춤 |
| progressive | `DecodeJpeg`의 `tj3Decompress8` | **1스레드**. 4 MP 이상이면 `DecodeJpegPreview`가 1/8 DC 미리보기를 먼저 보여 줌 |
| nvJPEG | `src/codec/nvjpg.cpp` | GPU_HYBRID: Huffman은 CPU 1스레드, 나머지는 GPU. 결과를 띠 단위로 RAM에 복사. 보낼 파일은 `JpegGpuWhyNot`이 고름 |
| 자체 Huffman 코덱 | `src/codec/jpegcrop.cpp` | baseline 디코더와 코더: `BitReader`, `DecodeBlock`, `RowBlocks`(절대 DC + 0이 아닌 AC), `CodeBlock`, `BitWriter`, `OptimalTable`, `DecodeState`(비트 위치 + DC 예측값 + MCU 번호), `DecodeRows`, `CropJpegParallel` |
| 렌더러 디바이스 | `src/renderer.cpp` `Renderer::CreateDevice` | `D3D11CreateDevice(nullptr, ...)`: **기본 어댑터**. 디코드 결과는 RAM에서 `UpdateSubresource`로 타일 업로드 |
| D3D11 compute (이미 제조사 무관) | `src/shaders/*_cs.hlsl`, `src/codec/lens_gpu.cpp`, `src/codec/xtrans_gpu.cpp` | 조정, 히스토그램·통계, 렌즈 보정, X-Trans 현상. xtrans_gpu는 자기 디바이스를 만들지만 역시 기본 어댑터 |
| GPU 바쁨 판단 | `src/codec/gpuload.cpp` | **NVML 전용**. NVIDIA가 아니면 판단하지 못함 |

용어 하나: "타일 디코드"라고 부르던 것은 두 단계입니다. 디코드는 가로 **띠**(strip)로 나눠 하고, 표시는 1024² **타일**을 보이는
것만 VRAM에 올립니다(`vram-budget`). 하이브리드로 빨라질 수 있는 것은 앞쪽 디코드 단계입니다.

## 기준 수치 (`docs/performance.md`, i9-14900HX / RTX 4060 Laptop)

디코드만 잰 시간(ms)입니다.

| JPEG | CPU | nvJPEG | 비고 |
|---|---|---|---|
| 24 MP 4:2:0, restart 마커 | 11 (32스레드) / 41 (4코어) | 40 | 마커 있으면 CPU가 3–6배 빠름 |
| 100 MP 4:2:0, restart 마커 | 45 / 164 | 176 | |
| 393 MP 4:4:4, restart 마커 | 121 / 448 | 719 | Deneb이 저장한 파일 |
| 24 MP, 마커 없음 | 65 | 50 | 뷰어 안에서 잼 |
| 100 MP, 마커 없음 | 251 | 184 | |
| 300 MP, 마커 없음 | 700 | 517 | GPU가 이겨도 1.35배 |
| 24 MP progressive | 273 (1스레드) | 113 | GPU가 확실히 이기는 유일한 경우 |

- Carina 모자이크(1.3 GP, 4:4:4, MCU 행마다 restart)는 Xeon에서 화면까지 2.2 s 걸립니다. 이미 restart strip 경로를 탑니다.
- HTJ2K 16384×8192 12-bit: OpenJPH 타일 병렬 118 ms, nvJPEG2000 99 ms. 차이가 작습니다.

## 왜 iGPU 하이브리드의 몫이 작은가

- **restart 마커가 있는 파일**(카메라 JPEG, Deneb 저장본, Carina)은 Huffman까지 모든 코어가 나눠 풉니다. RTX 4060보다도 3–6배 빠르니 더 약한 iGPU가 들어갈 자리가 없습니다.
- **마커 없는 baseline**에서는 nvJPEG도 Huffman을 CPU 1스레드에 두고 나머지만 GPU로 보내는데 1.35배입니다. iGPU로 같은 분업을 해도 이 상한을 넘기 어렵습니다.
- 마커 없는 strip의 속도 상한은 약 1/h입니다(h = Huffman 몫, `EntropyShare`는 0.15–0.6). 띠 n개로 걸리는 시간은 h / (1 − (1 − h)^n)이라 h = 0.3이면 스레드를 늘려도 약 3.3배에서 멈춥니다. 이 한계를 깨는 것이 GPU보다 큰 몫입니다.
- **노트북 iGPU는 자원을 나눠 씁니다.** 코어와 패키지 전력 예산, DRAM 대역폭을 함께 씁니다. 동시에 돌리면 CPU 클럭이 내려갈 수 있고, 기가픽셀 픽셀 버퍼(Carina 5.2 GB)도 같은 RAM에 있습니다.
- **HX급 노트북 iGPU는 작습니다.** i9-14900HX의 iGPU는 작은 UHD(EU 수는 0단계에서 확인)라서 32스레드 strip 풀에 코어 한 개 정도를 보탤 것으로 추정합니다(측정 전).
- 이득이 날 만한 PC는 **코어가 적고 iGPU가 강한** 쪽입니다. 780M/890M급 AMD APU나 Core Ultra의 Arc iGPU가 그렇습니다. 지금은 그런 측정 장비가 없습니다.

## 0단계: 테스트 PC 파악 (다른 PC에서 가장 먼저)

1. **사양을 기록합니다.** CPU(코어·스레드), iGPU 모델(EU/CU 수), dGPU 유무, RAM, Windows 버전.
2. **렌더러가 어느 GPU 위에 있는지 확인합니다.**
   - `Deneb.exe <사진> --log --no-activate`로 실행하고 `%TEMP%\deneb.log`의 `device ready at … ms (<어댑터 이름>)` 줄을 봅니다.
   - 정보 패널(`I`)의 `GPU` 줄도 같은 이름입니다.
   - 패널을 iGPU가 구동하는 노트북이면 조정, 렌즈, X-Trans compute가 이미 iGPU에서 돌고 CUDA만 dGPU에 있을 수 있습니다.
   - 로그 오염 주의: 시험 실행 전에 `TMP`와 `TEMP`를 스크래치 폴더로 돌려 사용자 로그에 시험 줄이 섞이지 않게 합니다.
3. **코드를 고치지 않고 iGPU와 dGPU를 비교합니다.**
   - 먼저 장치 관리자 > 디스플레이 어댑터에 Intel/AMD iGPU가 보이는지 확인합니다. dGPU가 꽂힌 데스크톱은 BIOS에서 iGPU를 꺼 두는 경우가 많고, 그러면 아래 전환은 아무 효과가 없습니다.
   - Windows 설정 > 디스플레이 > 그래픽 설정에서 `Deneb.exe`를 "절전"(iGPU) 또는 "고성능"(dGPU)으로 바꿔 가며 같은 측정을 합니다.
   - 둘 중 어느 쪽이 기본 어댑터가 되는지가 바뀝니다.
4. **iGPU 연산력을 Deneb 작업으로 재 봅니다.**
   - RAW 렌즈 보정 로그 `raw: lens corrected on the GPU in N ms`
   - X-Trans 로그 `raw: X-Trans developed on the GPU in N ms`
   - 이 두 줄을 iGPU와 dGPU에서 비교합니다. 5단계로 갈지 판단하는 실측 근거입니다.
5. **기준선을 잽니다.**
   - 측정 명령
     - `deneb-cli bench <파일> 15 --cpu`(best 값)
     - `DENEB_JPEG_THREADS=1`(한 번에 디코드)과 기본값
     - 4코어 에뮬레이션: 실행 셸에 4-CPU affinity를 겁니다. `GetActiveProcessorCount`는 affinity를 보지 않으므로 스레드 수도 따로 줍니다. `deneb-cli`는 `DENEB_JPEG_THREADS=4`(CLI는 `max-threads`를 읽지 않음), 뷰어는 포터블 `Deneb.ini`의 `max-threads=4`.
   - 시험 파일
     - `tools/make_benchset.py`의 세트
     - Carina(`tools/fetch_gigaset.py`)
     - 마커 없는 baseline과 progressive: Pillow로 저장하면 restart 마커가 없고, `progressive=True`로 progressive를 만듭니다. 24/45/100 MP로 준비합니다.
   - 사진은 하나씩 따로 폴더에 둡니다(이웃 미리 읽기가 섞이지 않게).
   - 결과는 `build\bench\results\`에 둡니다(커밋 안 됨).

1·2단계는 CPU 작업이라 어느 PC에서나(이 Xeon 포함) 진행할 수 있습니다. 3–5단계는 iGPU가 있는 PC가 필요합니다.

### 결과: Lenovo 21N5 (2026-12-18)

- **사양**: i9-14900HX(24코어 32스레드, P코어 8), Intel UHD Graphics(Raptor Lake-S 모바일, 내장 화면을 구동), RTX 4060
  Laptop, RAM 96 GB, Windows 11 Pro 26300.
- **렌더러**: 기본 어댑터가 RTX 4060입니다. 시제품으로 잰 D3D11 디바이스 생성은 RTX 4060 1315 ms(잠든 dGPU), iGPU 45–64 ms였습니다.
- **UMA**: iGPU는 D3D11 FL 12_1, `UnifiedMemoryArchitecture` 1, `MapOnDefaultBuffers` 1, `MapOnDefaultTextures` 1. D3D12도
  UMA, CacheCoherentUMA, `OpenExistingHeapFromAddress`가 됩니다(MB당 0.08–0.1 ms). RTX 4060은 UMA 0.
- **iGPU 메모리 대역폭**(compute): 쓰기 약 32 GB/s, 복사 약 62 GB/s. CPU가 매핑한 DEFAULT 버퍼를 읽는 속도 약 20 GB/s(캐시됨).
- **JPEG 엔진 경로**: iGPU의 D3D11 비디오 디코드 프로필 80개에 표준 프로필(`DXVA_ModeMJPEG_VLD_*`, `DXVA_ModeJPEG_VLD_*`)이
  없습니다. Media Foundation의 "Intel® Hardware M-JPEG Decoder MFT"가 있어 이것을 씁니다.

## 1단계: progressive JPEG 병렬화 (CPU)

**지금**: 1스레드로 디코드합니다(24 MP 273 ms, nvJPEG 113 ms).

**아이디어**: 세 단계로 나눕니다.

- 계수 읽기(`jpeg_read_coefficients`, 직렬)
- MCU 행마다 restart 마커가 있는 baseline으로 재코딩(병렬, `jpegcrop.cpp`의 코더)
- `DecodeRestartStrips8`(병렬)

계수가 같으니 픽셀도 같아야 합니다(아래 주의 참고).

**먼저 잴 것** (이 값이 상한을 정합니다)

- `jpeg_read_coefficients`만 걸린 시간 ÷ 전체 디코드 시간. 이 몫이 60%면 이 방법으로는 최대 약 1.6배입니다.
- 코드 없이 해 보는 확인:
  - 변환: progressive 파일을 baseline + MCU 행마다 restart로 무손실 변환합니다.
    - libjpeg-turbo 설치본의 `jpegtran -restart 1 -optimize`
    - 또는 `tj3Transform`(`TJXOP_NONE`, `TJXOPT_OPTIMIZE`, `TJPARAM_RESTARTROWS` = 1). 무손실 변환의 기본값은 `TJPARAM_PROGRESSIVE` = 0(단일 스캔)입니다. 3.2.0 헤더에서 확인했습니다.
  - 비교: `deneb-cli hash`로 원본과 변환본의 픽셀 해시를 비교하고, `deneb-cli bench`로 변환본의 디코드 시간을 잽니다.
  - 변환 자체는 1스레드이니 속도는 보지 않습니다.

**구현 메모**

- libjpeg의 whole-image 계수 배열(`jvirt_barray`, natural order)을 `RowBlocks`(zigzag 인덱스, 절대 DC) 형태로 바꿔 `CodeBlock`에 넘깁니다.
- 테이블은 `OptimalTable`(두 번 거침) 또는 표준 테이블(한 번에, 더 빠름). 어느 쪽이 나은지 잽니다.
- 재코딩 결과를 파일로 쓰지 않고 메모리에서 바로 restart strip 디코드로 넘깁니다.
- 1/8 DC 미리보기는 그대로 둡니다.

**주의**

- **block smoothing**: 계수가 끝까지 정제(refine)되지 않은 progressive 파일(`coef_bits`가 0이 아님)은 libjpeg-turbo가 출력에 block smoothing을 겁니다. 이런 파일은 재코딩본과 픽셀이 달라지니 감지해서 기존 경로로 보냅니다. 해시 비교로 확인합니다.
- **메모리**: 계수 버퍼가 샘플당 2바이트(4:2:0에서 픽셀당 약 3 B), 여기에 재코딩 스트림이 더해집니다. 기가픽셀 progressive는 `ram-budget` 안인지 봅니다.
- 12-bit, 산술 부호화, CMYK는 대상이 아닙니다.

**합격 기준**

- 시험 세트 전부 `deneb-cli hash`가 같습니다.
- 24 MP progressive가 측정상 뚜렷이 빨라집니다. 목표는 "먼저 잴 것"에서 나온 직렬 몫으로 정합니다(직렬 몫이 60%면 273 ms → 약 170 ms가 한계라 nvJPEG의 113 ms에는 못 미칩니다).
- 4코어 에뮬레이션에서 느려지지 않습니다.

## 2단계: restart 마커 없는 baseline: 추측 병렬 Huffman (CPU)

**지금**: 앞쪽을 크게 잡은 strip의 상한은 약 1/h입니다(100 MP 251 ms, 300 MP 700 ms). 미리 한 번 훑어 위치를 적어 두는
방식도 그 훑기가 직렬이라 상한이 같습니다. `CropJpegParallel`의 "마커 없음" 경로가 바로 이 직렬 훑기입니다.

**아이디어** (Weißenberger & Schmidt의 방식을 CPU 스레드에 적용)

1. 엔트로피 데이터를 N조각으로 나누고, 스레드마다 조각 시작에서 추측으로 디코드를 시작합니다.
2. Huffman 코드는 자기 동기화(self-synchronizing)하는 성질이 있어 몇 코드워드 안에 실제 흐름과 맞물립니다. 이웃 조각의 상태와 비교해 동기점을 확정합니다.
   - JPEG에서는 비트 위치뿐 아니라 MCU 안의 블록 순번과 블록 안의 계수 순번까지 맞아야 동기입니다.
3. MCU 번호는 조각별 MCU 수의 누적합으로, DC 예측값은 DC 차이의 누적합으로 보정합니다.
4. 결과로 MCU 행 경계마다 `DecodeState`를 얻습니다.

**동기점에서 픽셀까지 가는 길**

- (a) **재코딩**: 전체를 restart 있는 JPEG로 다시 쓰고(1단계와 같은 코더) `DecodeRestartStrips8`로 디코드합니다.
  - 엔트로피 작업이 세 번(추측 디코드, 재코딩, 재디코드)이지만 모두 병렬입니다.
- (b) **부분 JPEG**: 띠마다 원본 비트를 시프트해 복사하고 첫 MCU의 DC만 절대값으로 다시 코딩해 부분 JPEG를 만듭니다.
  - 가볍지만 함정이 두 가지 있습니다.
    - 최적화된 원본 DHT에는 절대 DC 값의 카테고리 코드가 없을 수 있어서 헤더의 테이블을 보강해야 합니다.
    - 비트를 시프트하면 `0xFF 00` 바이트 스터핑이 어긋납니다. 스터핑을 풀고 시프트한 뒤 다시 넣어야 합니다.

**먼저 잴 것**

- 실제 사진에서 조각 경계마다 동기까지 걸리는 비트 수의 분포.
- 32스레드와 4코어에서 (a)의 전체 시간을 지금과 비교합니다.

**위험**: 후속 연구(arXiv 2201.09118)가 자기 동기화 방식의 성능 병목을 지적했습니다. 동기가 실패하거나 늦으면 기존 경로로 갑니다.

**합격 기준**

- 해시가 같습니다.
- 마커 없는 100 MP가 지금(i9 251 ms)보다 측정상 빨라집니다.
- 4코어에서 손해가 없습니다.

## 3단계: GPU 선택과 부하 측정을 제조사와 무관하게

- **어댑터 선택**
  - `IDXGIFactory6::EnumAdapterByGpuPreference` 또는 Config 항목(자동 / 절전 / 고성능)으로 고릅니다.
  - 렌더러와 `xtrans_gpu`가 같은 어댑터를 쓰게 합니다.
  - 화면을 구동하지 않는 어댑터에서 렌더하면 프레젠트 때 어댑터 사이 복사가 생깁니다. 기본값은 지금처럼 둡니다.
- **GPU 부하**
  - NVML 외에 PDH `\GPU Engine(*)\Utilization Percentage`(Windows 10 1709+)를 씁니다.
  - 엔진 종류(3D, Compute, VideoDecode)와 프로세스별로 나눠 볼 수 있습니다.
  - Deneb 자신의 몫을 빼는 기존 로직(`gpuload::AddOwnGpuMs`)과 맞춥니다.
- **초기화 시점**: PDH 쿼리 초기화도 첫 프레임 뒤로 미룹니다.

## 4단계: 하드웨어 JPEG 엔진 (Intel Quick Sync, AMD VCN)

**왜 해 볼 만한가**: 고정 기능 회로라 EU 수와 상관없고 CPU나 셰이더를 쓰지 않습니다. i9-14900HX의 작은 UHD에서도 의미 있게
잴 수 있습니다.

**경로 후보** (모두 확인 필요)

- Media Foundation 하드웨어 MJPEG 디코더 MFT: `MFTEnumEx`에 `MFT_ENUM_FLAG_HARDWARE`, 입력 `MFVideoFormat_MJPG`
- D3D11/D3D12 Video 디코드의 JPEG 프로필
- Intel oneVPL(`MFX_CODEC_JPEG`), AMD AMF

**예상 제약**

- baseline만 지원하고 progressive는 안 됩니다.
- 최대 크기 제한이 있습니다(16K급으로 알려져 있으나 확인 필요).
- 지원하는 크로마 서브샘플링 범위를 확인해야 합니다.
- 출력이 NV12 등이면 RGBA 변환이 필요합니다.

**역할**: 지금 nvJPEG처럼 미리 읽기(read-ahead)를 덜어 주고, 중간 크기의 마커 없는 baseline을 맡습니다. 기가픽셀은 대상이 아닙니다.

**픽셀**: libjpeg-turbo와 다르므로 nvJPEG와 같은 "저장 전에 CPU로 다시 디코드" 경로를 그대로 씁니다. 엔진은 `out.decoder`
이름으로 구분합니다.

**먼저 잴 것**: 엔진이 있는지(MFT 목록), 24/45/100 MP 디코드 시간, RAM에 픽셀이 올 때까지의 시간.

**규칙**: 초기화는 첫 프레임 뒤에 합니다(CUDA와 같은 규칙).

### 결과: 구현 (`src/codec/igpu.cpp`, `src/shaders/yuy2_cs.hlsl`)

- **구조**: UMA iGPU의 D3D11 디바이스 위에서 MJPEG MFT(비동기)가 YUY2 텍스처로 디코드하고, compute 셰이더가 libjpeg-turbo와
  같은 방식(h2v1·h2v2 fancy 업샘플링, `jdcolor.c` 고정소수점)으로 RGBA를 만들어 **CPU가 매핑한 DEFAULT 버퍼**에 씁니다. 이미지의
  픽셀이 곧 그 버퍼입니다(`Buffer::Adopt`): RAM으로 되읽는 복사가 없습니다. 이미지가 풀리면 Unmap합니다.
- **받는 파일**(`JpegIgpuWhyNot`): 8-bit baseline Huffman, YCbCr 4:2:0·4:2:2 또는 회색, 가로·세로 16384 이하, 2 MP 이상.
  4:4:4와 가로 16400은 엔진이 답하지 않고(시간 초과), 가로 20000·세로 16400은 입력 형식부터 거부합니다. restart 마커는 디코드하지만 CPU의 restart
  strip이 훨씬 빨라 CPU로 보냅니다. progressive는 받지 않습니다.
- **픽셀**: libjpeg-turbo 대비 평균 0.02, 최대 3(회색 최대 1), 63–66 dB(24·45·100·179 MP, 4:2:0·4:2:2, 홀수 크기). IDCT가 달라
  비트 단위로 같지 않으므로 저장·복사 전에는 nvJPEG처럼 CPU로 다시 디코드합니다. 디코더 이름은 `JPEG engine (iGPU)`입니다.
- **시작**: 첫 프레임 뒤 별도 스레드에서 디바이스, MFT, 셰이더를 만들고(약 150 ms) 열린 사진으로 한 번 디코드해 둡니다
  (크기가 바뀐 뒤 첫 디코드가 느려서, 이웃 사진과 같은 크기로 미리 설정). Explorer 썸네일 DLL은 시작하지 않습니다.
- **경로**: 미리 읽기는 엔진이 비어 있으면 엔진, 아니면 nvJPEG, 둘 다 바쁘면 CPU입니다. 120 ms 간격으로 넘겨도 모두 캐시에서
  바로 보였고, 세 디코더가 동시에 일했습니다. 화면에 띄울 이미지는 엔진을 먼저 잡도록 미리 읽기가 비켜 주고(`ScreenClaim`),
  엔진·nvJPEG·CPU 중 이 전원 상태에서 화면 이미지를 가장 빨리 디코드한 쪽으로 보냅니다(각자 화면 이미지 3장을 잴 때까지
  차례로 시험, 8장마다 한 번은 다른 쪽).

**잰 값** (`deneb-cli bench`, 전원 연결·최고 성능, 디코드만, 첫 회를 뺀 5회의 중앙값; 왼쪽은 연달아, 오른쪽은 매번 1.5 s 쉰 뒤)

| 4:2:0 q92 | CPU strip | nvJPEG | iGPU 엔진 |
|---|---|---|---|
| 12 MP | 17.4 / 20.6 ms | 17.3 / 23 ms | 12.1 / 18.8 ms |
| 24 MP | 32.7 / 34.2 | 31.7 / 35.6 | 21.9 / 34.5 |
| 45 MP | 61.3 / 64.1 | 58.2 / 139.3 | 40.5 / 62.6 |
| 100 MP | 103.8 / 105.7 | 131.8 / 143.8 | 75.6 / 124.1 |
| 179 MP | 162.5 / 166.2 | 215.9 / 231.8 | 132.5 / 181.9 |

- 엔진의 24 MP 약 22 ms 중 엔진 디코드 15–17 ms, RGBA로 만들기 6–8 ms입니다. 쉰 뒤에는 GPU 클럭이 내려가 느려집니다.
- 뷰어에서 End로 건너뛴 45 MP(같은 크기 사진 60장, 2.5 s 쉰 뒤, 3회): 키에서 화면까지 엔진 120–128 ms, nvJPEG 116–118 ms,
  CPU 116–129 ms. 전원 연결 상태의 이 PC에서는 셋이 비슷합니다. 연달아 건너뛰면 학습값이 엔진 1.6 ms/MP, nvJPEG 2.3, CPU 2.4로
  엔진을 골랐습니다.
- **아직 재지 않은 것**: 배터리에서의 엔진. CPU는 배터리(19%)에서 24 MP 120 ms, 100 MP 371 ms로 전원 연결 때의 3–4배였습니다.

**남은 것**

- 이미지마다 새 GPU 버퍼를 만들어 OS가 0으로 채웁니다(45 MP 180 MB). 풀린 버퍼를 잠시 모아 다시 쓰면 줄일 수 있습니다.
- 학습값은 실행마다 새로 배웁니다(`jpegtune`처럼 `Deneb.ini`에 남기지 않음).
- 3단계(PDH)가 없어 iGPU 부하는 보지 않습니다. NVIDIA가 바쁘면(`gpuload`) 엔진도 함께 쉽니다.

## 5단계 (실험): D3D11 compute로 JPEG 후반부

**구조**: CPU가 Huffman을 풀어 계수까지 만들고, GPU가 역양자화, IDCT, 업샘플링, YCbCr→RGB를 맡습니다. 1·2단계의 계수 경로와
이어집니다.

**장점**: libjpeg-turbo의 ISLOW IDCT, fancy upsampling, 색 변환은 모두 정수 연산이라 비트 단위로 같게 만들 수 있습니다. 그러면
nvJPEG와 달리 저장 전 재디코드가 필요 없습니다.

**이득 조건**: 코어가 적고 iGPU가 강한 PC입니다. 32스레드 PC나 16 EU UHD에서는 이득이 없을 것으로 예상합니다.

**비용**

- 계수 업로드: 4:2:0에서 픽셀당 약 3 B.
- RAM으로 되읽기: RGBA 4 B. UMA iGPU에서는 복사를 줄일 여지가 있습니다(D3D12 custom heap, D3D11.3 `MapOnDefaultTextures`; 확인 필요).
- 노트북은 전원 연결과 배터리 둘 다에서 잽니다.

**갈지 판단하는 근거**: 0단계의 iGPU compute 실측, 그리고 1·2단계를 마친 뒤 CPU 시간에서 IDCT·색 변환의 몫이 얼마나 남았는지.

**선행 연구**: Sodsong et al., CPU와 GPU를 동적으로 나누는 JPEG 디코드(arXiv 1311.5304).

### 결과: 시제품 (2026-12-18, Intel UHD Graphics, 전원 연결)

계수는 libjpeg의 `jpeg_read_coefficients`로 얻어 CPU가 매핑한 DEFAULT 버퍼에 넣고, compute 셰이더 두 개(IDCT 한 번, 업샘플링과 색
변환 한 번)가 RGBA를 CPU가 매핑한 버퍼에 씁니다. 셰이더는 libjpeg-turbo 3.2.0의 `jidctint.c`(범위 제한 표 포함), `jdsample.c`의 h2v1·h2v2
fancy 업샘플링, `jdcolor.c`를 그대로 옮겼습니다.

- **픽셀**: 시험한 13개 파일 모두 `tj3Decompress8`(RGBA)와 바이트 단위로 같습니다: 4:2:0, 4:2:2, 4:4:4, 회색, 6001×4001,
  restart 마커, 20000×5000, 16400×4000, 4000×16400, 12–179 MP. 엔진이 못 받는 4:4:4와 16384 px 초과도 됩니다.
- **주의**: 버퍼 앞을 벗어난 주소(0 − 4)를 읽으면 Intel 드라이버가 0이 아닌 값을 돌려줘 첫 8픽셀이 틀렸습니다. 주소는 버퍼 안에서만 만듭니다.

| 4:2:0 | 후반부, CPU 1스레드 | 후반부, iGPU | 계수를 버퍼에 복사 (1스레드) |
|---|---|---|---|
| 12 MP | – | 3.7 ms | 3.3 ms |
| 24 MP | 21.0 ms | 7.2 | 6.2 |
| 45 MP | 40.0 | 14.0 | 11.7 |
| 100 MP | 81.1 | 30.3 | 25.6 |
| 179 MP | 144.5 | 54.1 | 44.9 |

- "후반부, CPU 1스레드"는 libjpeg-turbo의 전체 디코드에서 Huffman만(`jpeg_skip_scanlines`)의 시간을 뺀 값입니다. iGPU는 GPU
  타임스탬프이고, 디스패치에서 CPU가 픽셀을 읽을 수 있을 때까지는 0.5 ms가 더 걸렸습니다(되읽는 복사 없음).
- 24 MP 4:2:2 8.2 ms, 4:4:4 10.8 ms, 회색 5.8 ms. 첫 실행은 셰이더 준비로 250 ms쯤 걸립니다.
- iGPU의 후반부는 CPU 코어 약 2.7개 몫입니다. 이 i9(P코어 8개)에서는 CPU가 더 빠릅니다. restart 마커가 있는 100 MP는 CPU
  전체 디코드가 26.9 ms입니다. 마커가 없으면 Huffman(100 MP 한 스레드 91 ms)이 하한이라 엔진(74.5 ms)보다 느립니다.
- 이득이 날 곳(추정): 코어가 적은 PC, 배터리, 더 큰 iGPU(측정 전). 그리고 비트 단위로 같으니 저장 전 재디코드가 필요 없습니다.
- **한 패스로 합치기**: 색차는 IDCT해 평면에 두고, 휘도는 IDCT한 그룹이 바로 업샘플링·색 변환까지 합니다(휘도 평면을 쓰고 다시
  읽지 않음). 픽셀은 그대로 같고, GPU 시간은 이렇게 줄었습니다(두 패스 → 한 패스, 중앙값):

  | 파일 | 두 패스 | 한 패스 |
  |---|---|---|
  | 24 MP 4:2:0 | 7.2 ms | 6.7 ms |
  | 100 MP 4:2:0 | 29.8 | 27.5–27.8 |
  | 20000×5000 4:2:0 | 29.3 | 27.4 |
  | 24 MP 4:4:4 | 10.9 | 9.6 |
  | 24 MP 회색 | 5.8 | 3.1 |

- 그러니 4:2:0에서는 메모리 이동이 아니라 **연산**이 시간을 정합니다. 100 MP 4:2:0에서 휘도 IDCT 약 11 ms, 색차 IDCT 5 ms,
  업샘플링·색 변환 13 ms입니다. 색 변환을 float(곱과 합이 모두 2^24 미만이라 정확)로 바꿔도 픽셀은 같았지만 오히려 4–7% 느렸습니다.
  이 UHD(작은 iGPU)에서는 4:2:0이 MP당 약 0.28 ms에서 멈춥니다.
- **전체 경로**: libjpeg-turbo의 Huffman이 계수를 iGPU 버퍼에 바로 씁니다(메모리 관리자의 가상 배열 요청을 가로채 매핑한 버퍼의
  행을 줌; 배열은 0으로 차 있어야 해 iGPU가 먼저 지움). restart 마커가 MCU 행 단위면 8구간 묶음마다 헤더 높이를 고친 작은 JPEG로
  여러 스레드가 동시에 풉니다. 픽셀은 모든 실행에서 같았습니다. Deneb `bench`(최솟값)와 맞춘 8회 중 최솟값, 디코드만:

  | 4:2:0 | CPU 32스레드 | 하이브리드 | CPU, P코어 2개 | 하이브리드, P코어 2개 | 엔진, P코어 2개 |
  |---|---|---|---|---|---|
  | 24 MP | 32.1 ms | 40.6 | 42.9 | 42.3 | 23.1 |
  | 24 MP restart | 8.6 | 14.7 | 36.6 | 28.4 | 22.7 |
  | 100 MP | 103.5 | 133.2 | 146.5 | 136.2 | 74.3 |
  | 100 MP restart | 26.5 | 42.2 | 120.4 | 91.7 | 74.8 |

  하이브리드 칸에 0으로 채우기 2–7 ms는 빠져 있습니다. P코어 4개(선호도 0x55)에서는 restart 파일이 CPU와 비슷합니다(24 MP 20.0
  대 23.0, 100 MP 64.5 대 69.4). 32스레드에서 마커 없는 파일은 Huffman 한 스레드(100 MP 104.8 ms)가 CPU 전체(103.5)와 같아 이길 수
  없습니다. 코어 제한은 같은 PC의 흉내이고, 배터리는 재지 않았습니다. 시제품은 Deneb에 넣지 않았습니다.
- **주의 2**: 출력 버퍼의 뷰를 띠로 나눌 때, 0이 아닌 곳에서 시작하는 raw UAV를 `ClearUnorderedAccessViewUint`로 지우면 Intel UHD
  드라이버가 장치를 잃었습니다(`DXGI_ERROR_DEVICE_REMOVED`). 첫 띠만 지우거나 지우지 않습니다.
- **JXL**: VarDCT(가변 블록, XYB, 필터, ANS)라 이 셰이더를 그대로 쓸 수 없습니다. JPEG를 무손실 재압축한 JXL을 JPEG로
  되돌려 푸는 것도 24 MP 98.7 ms, 100 MP 337.5 ms로, libjxl이 바로 푸는 32.8 / 101.1 ms보다 깁니다.
- **libjxl 개조 시제품**(2026-12-18, `build/jxlgpu/`, libjxl 0.11.2 패치): libjxl이 계수나 XYB 평면을 호출한 쪽 메모리(매핑한
  UMA 버퍼)에 쓰게 하고, 나머지를 iGPU가 합니다. 같은 프로그램에서 libjxl 그대로와 비교한 최솟값입니다.
  - JPEG 재압축 JXL: ANS까지 CPU, IDCT·업샘플링·색 변환은 JPEG 하이브리드 셰이더. 픽셀은 모든 실행에서 원본 JPEG를
    libjpeg-turbo로 푼 것과 같고, libjxl 자신의 픽셀과는 값의 약 45–50%가 다릅니다(최대 9–10, 4:4:4 39).
    32스레드 24 / 100 MP 25.1 → 22.1, 80.2 → 69.2 ms(4:4:4는 31.0 → 32.1로 느림), P코어 2개 135.8 → 97.6, 491.5 → 341.7 ms.
  - 손실 JXL: 복원 필터까지 CPU, XYB → sRGB와 디더링은 iGPU(float16 평면, libjxl 8비트와 97.7% 같고 최대 2).
    iGPU 몫이 CPU 뒤에 줄지어 붙어 32스레드에서는 느립니다(100 MP 168.2 → 180.5 ms). P코어 4개 548.1 → 398.4, P코어 2개
    1021.8 → 715.9 ms. 한 스레드에서 sRGB 감마(FromLinear)가 506 ms 중 144 ms입니다. libjxl의 빠른 경로는
    `JXL_HIGH_PRECISION` 기본값에서 꺼져 있고 ARM 전용입니다.
  - 무손실은 모듈러 그룹 디코드가 약 95%라 옮길 몫이 없습니다. 첫 실행에는 iGPU 버퍼 만들기 10–77 ms가 더해집니다.
  - **손실 JXL 띠 겹치기**(`jxlring.cpp`): libjxl이 XYB 평면을 256행 띠로 쓰고, 띠의 마지막 행을 쓴 워커가 그 띠를
    unmap + dispatch합니다(다른 워커가 보내는 중이면 줄에 두고 계속 디코드). 띠 버퍼는 고리로 재사용하고(이미지 높이의
    1/4 띠 + 3, 100 MP 198 MB), 띠에 차례대로만 줍니다(나중 띠가 먼저 가져가면 교착이 났습니다). 32스레드 100 MP
    167.3 → 136.7 ms, 새 출력 메모리일 때 217.8 → 141.1 ms. P코어 2개 1019.4 → 681.1 ms. 새 프로세스의 첫 디코드도
    165.0 ms(libjxl 첫 디코드 227.6). 워커 오버헤드(보내기, 매핑, 기다림)는 스레드 시간의 1% 안쪽입니다.
  - 넘기기를 따로 깨운 스레드에 맡기면 코어가 모두 바쁠 때 늦게 돕니다(24 MP: 띠가 27.6 ms에 다 써졌는데 37.2 ms에
    넘어감). 이미지 크기만 한 평면 버퍼는 100 MP에서 만들기만 46–51 ms가 듭니다.
  - **JPEG 재압축 JXL 띠 겹치기**(`jxlhring.cpp`, `backring.hlsl`): libjxl이 계수 블록 행의 주소를 물어 256행 띠
    버퍼에 쓰고, 그룹을 다 쓰면 알립니다. 띠의 마지막 그룹을 쓴 워커가 그 띠의 크로마 IDCT를 넘기고, 위아래 띠의
    크로마가 다 되면 루마 IDCT·업샘플링·색 변환을 넘깁니다. 픽셀은 모든 실행에서 libjpeg-turbo와 같습니다.
    32스레드 libjxl → 띠 없는 하이브리드 → 띠 겹치기: 24 MP 25.8 → 21.9 → 16.4, 4:4:4 32.2 → 32.6 → 25.3, 100 MP
    80.4 → 67.9 → 46.6 ms. 새 출력 메모리일 때 100 MP 131.1 → 71.4 → 55.8 ms, 새 프로세스의 첫 디코드 140.2 대
    68.6 ms. P코어 2개 100 MP 494.1 → 335.0 → 313.4 ms(띠 겹치기의 몫은 0–6%).
  - 띠 버퍼는 이미지 높이에서 정한 고리(100 MP 12개, 계수 108 MB + 크로마 평면 48 MB)이고 Y·Cb·Cr을 버퍼 하나에 둡니다.
    P코어 2개에서 버퍼 셋의 Map(WRITE)이 24 MP에 15.7 ms였습니다(iGPU를 기다린 것은 아님). 버린 것: 출력 버퍼를 다른
    스레드에서 만들기(100 MP 첫 디코드 75–92 대 70–73 ms), dynamic 버퍼(첫 디코드 82 대 69–70 ms), 미리 매핑하는 도우미
    스레드(P코어 2개 24 MP 105.1 대 96.9 ms). 32스레드 100 MP는 디코드 뒤 iGPU 꼬리가 4.9 ms 남습니다(iGPU 일 27.6 ms,
    디코드 41.7 ms).
- **결과: Deneb 통합**(2026-12-18, `src/codec/jxlgpu.cpp`, 셰이더 `jxl_jpeg_cs.hlsl`·`jxl_xyb_cs.hlsl`):
  - libjxl 0.11.2를 overlay 포트 `ports/libjxl`로 패치합니다(`deneb-igpu-hooks.patch`). 훅은 디코드마다 `thread_local`로
    걸고(`deneb_hooks.h`), 프레임을 받을지는 Deneb가 정합니다(`take`, XYB `planes`). 받지 않으면 libjxl이 그대로 풉니다.
  - 대상: 8–134 MP, 알파 없는 8-bit 컬러 정지 이미지(헤더만 먼저 읽어 판단). 손실은 sRGB XYB만. 한 번에 한 파일이고,
    화면 이미지는 100 ms까지 기다리고 미리 읽기는 기다리지 않습니다. 첫 화면 뒤 `.jxl`이 있는 폴더에서 시작합니다.
  - 픽셀: 재압축 JPEG는 원본을 libjpeg-turbo로 푼 것과 모든 시험에서 같습니다(4:2:0·4:2:2·4:4:4, 프로그레시브·restart
    원본, 6001×4001, 방향 3·5·6, Display P3). 손실은 시험 파일에서 샘플의 2.3%가 libjxl과 다르고 최대 2였는데, 벤치용
    `jxl_100mp`는 3.2%가 다르고 0.004%가 3–5입니다(채도 높은 색의 어두운 채널, 예: B 4 대 7. float16 평면의 정밀도
    때문으로 추정, 확인 안 함). 거의 모두 1단계입니다. libjxl은 디더 위치를
    회전한 뒤 좌표로 잡아 자기 자신도 방향 8과 1을 돌린 것이 ±1 다르고, Deneb는 저장된 좌표로 잡습니다.
  - 속도(`deneb-cli bench`, 전원 연결, 32스레드, 최솟값, libjxl → iGPU): 재압축 8 MP 17.9 → 15.0, 24 MP 38.1 → 30.5,
    4:4:4 24 MP 43.5 → 37.3, 45 MP 64.8 → 45.0, 100 MP 117.0 → 79.7 ms. 손실 8 MP 27.1 → 25.3, 24 MP 54.8 → 49.2,
    45 MP 94.4 → 76.3, 100 MP 190.8 → 145.4 ms. 시제품의 "새 출력 메모리" 숫자와 맞습니다(Deneb는 디코드마다 새 버퍼).
    8 MP 아래는 재지 않았습니다.
  - 저장·복사는 libjxl 단독으로 다시 풀어 씁니다. 실패하면 libjxl 단독으로 다시 풀고, GPU 고장이 세 번 이어지면 끕니다.
  - 시험 스위치: `DENEB_IGPU_TEST=none`(iGPU 없는 PC처럼), `=fail`(준비 뒤 디코드 실패). `deneb-cli --igpu`/`--no-igpu`,
    뷰어 `--igpu on|off|force`. 시험 파일을 만든 인코더는 `build/jxlgpu/mkjxl.cpp`입니다.
  - **134 MP 상한**(2026-12-18 고침): GPU가 픽셀을 쓰는 버퍼의 뷰는 앞쪽 2^27개 원소(512 MB)까지만 만들어집니다
    (`D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP`). 상한이 2 GB로 되어 있어 250·400 MP 손실 파일은 1.6 GB 버퍼를
    만들었다가 띠 뷰에서 실패해 libjxl로 넘겼고, 400 MP 디코드가 761 대신 905–938 ms(19% 느림, `deneb-cli bench`),
    뷰어 강제 모드의 250 MP는 490 대신 600 ms였습니다. 이제 헤더에서 134 MP를 넘으면 훅을 걸지 않습니다: 400 MP
    838.5 대 CPU 838.1 ms, 250 MP 524.6 대 519.3, 140 MP 295.0 대 293.5. 상한 바로 아래 127 MP(13824×9216)는
    265.8 → 200.2 ms이고 마지막 띠까지 픽셀이 맞습니다(libjxl과 3.1%가 다르고 최대 5, `jxl_100mp`와 같은 양상).
  - **실행할 때 여는 첫 파일**(2026-12-18 측정, 하지 않기로 함): 첫 화면 뒤에 iGPU를 켜므로 첫 `.jxl`은 libjxl
    단독입니다. `App::Run`에서 바로 켜 보니 준비가 45–85 ms 걸렸습니다(프로세스의 첫 DXGI 팩토리 약 23 ms, Intel
    장치 28–54 ms, 셰이더 셋 1.5 ms. 스레드 우선순위를 올려도 같음). libjxl은 디코드 시작 약 2 ms 뒤에 프레임을
    넘길지 묻습니다(400 MP에서 잼). 그러니 40 ms 넘게 기다려야 하는데, iGPU가 준비돼 있을 때 줄어드는 첫 디코드는
    약 30 ms(100 MP 205–213 → 174–178 ms)입니다. 켜기만 하고 기다리지 않아도 첫 디코드가 3–4 ms 느려졌습니다
    (100 MP 207 → 211, 2 MP 17.5 → 21). 134 MP 상한 때문에 기다릴 만한 큰 파일도 없습니다. 첫 화면 뒤에 켜면 준비는
    10–13 ms입니다.

## 다른 포맷: iGPU로 더 빨라질 곳 (조사, 2026-12-18)

i9-14900HX + Intel UHD Graphics, 전원 연결. 시험 파일은 벤치 사진(12·20·45·100 MP)을 Pillow로 AVIF(8비트 4:2:0, quality 80,
speed 6)와 WebP(손실, quality 85)로, Windows의 HEIF 인코더(WIC)로 HEIC(512×512 타일 격자, 품질 0.8)로 만든 것입니다. 도구와
파일은 `build/igpucodec`에 있습니다(커밋하지 않음): `probe`(디코더 프로필), `mfdec`(하드웨어 디코드), `split`(단계별 시간),
`wicdec`(Windows 디코더), `extract.py`(HEIF/AVIF에서 코딩된 그림 꺼내기), `cmpluma.py`(결과 확인), `avifgpu`와
`nv12_cs.hlsl`(AVIF 시제품).

### iGPU가 하드웨어로 푸는 것

D3D11 디코더 프로필(`probe`):

| 코덱 | Intel UHD | RTX 4060 Laptop | 쓰는 포맷 |
|---|---|---|---|
| HEVC Main, Main10, Main12, 4:2:2, 4:4:4 | 16384×16384까지 | 8192×8192까지 (4:2:2 없음) | HEIC |
| AV1 Profile 0 (4:2:0, 8/10비트) | 16384×16384까지 | 8192×8192까지 | AVIF |
| VP9 Profile 0/2 | 16384×16384까지 | 8192×8192까지 | (없음) |
| VP8 | 없음 | 없음 | WebP 손실 |
| H.264 | 4096까지 | 4096까지 | (없음) |

- RTX 4060은 8192를 넘는 그림을 못 받아 45 MP(8256 폭)부터 AV1 디코드가 그림을 내지 않았습니다. 큰 사진에는 iGPU가 맞습니다.
- 하드웨어 MFT는 MJPEG뿐입니다(지금 JPEG 엔진이 씀). HEVC와 AV1은 Store 확장(HEVCVideoExtension, AV1VideoExtension)의
  MFT가 우리 D3D11 장치를 받아 DXVA로 풉니다. 이 PC에는 둘 다 깔려 있습니다. HEVC 확장은 유료이거나 제조사가 넣은 것이라
  모든 PC에 있지는 않습니다.

### 지금 CPU 디코드

Deneb 1.7 `deneb-cli bench`, 5회 중 최솟값(ms). Windows 디코더(WIC, 사진 앱 경로)는 참고로 같은 파일을 32bpp로:

| 파일 | AVIF | HEIC | WebP | PNG | WIC AVIF | WIC HEIC | WIC WebP |
|---|---|---|---|---|---|---|---|
| 12 MP | 91 | 118 | 215 | 156 | 93 | 321 | 190 |
| 20 MP | 122 | 172 | 353 | 318 | 113 | 606 | 359 |
| 45 MP | 236 | 304 | 630 | 588 | 368 | 1583 | 619 |
| 100 MP | 474 | 562 | 1510 | 1188 | 724 | 4720 | 1651 |

단계별로 나누면(`split`, Deneb와 같은 vcpkg 라이브러리, 32스레드, 5회 중 최솟값, ms):

| 단계 | 12 MP | 45 MP | 100 MP |
|---|---|---|---|
| AVIF: dav1d 디코드 (YUV까지) | 36 | 95 | 185 |
| AVIF: `avifImageYUVToRGB` (RGBA) | 14 | 54 | 116 |
| HEIC: libheif → YCbCr 4:2:0 | 38 | 112 | 200 |
| HEIC: libheif → RGBA | 99 | 227 | 496 |
| WebP: `WebPDecodeRGBAInto` (지금 Deneb) | 185 | 530 | 1405 |
| WebP: `WebPDecode`, `use_threads`, RGBA | 119 | 339 | 855 |
| WebP: `WebPDecode`, `use_threads`, YUV만 | 107 | 291 | 761 |

- **AVIF**: 색 변환은 `maxThreads` 1·8·32에서 126·121·131 ms로 같았습니다. 한 스레드로 도는 셈입니다. dav1d는 1스레드
  1071 ms, 8스레드 219 ms입니다. 디코드와 변환의 합(301 ms)과 Deneb(474 ms)의 차이 약 170 ms는 변환을 따로 만든 버퍼에 한
  뒤 한 스레드로 복사하는 몫으로 봅니다(애니메이션 경로는 이미 프레임에 바로 변환).
- **HEIC**: libheif의 색 변환이 100 MP에서 약 300 ms로 디코드(200 ms)보다 깁니다. Deneb는 그 뒤 RGB를 RGBA로 한 스레드에서
  한 번 더 옮깁니다.
- **WebP**: 정지 이미지는 libwebp의 필터 스레드(`use_threads`)를 쓰지 않습니다. 켜면 1.6배 빨랐습니다(100 MP 1405 → 855 ms).

### 하드웨어 디코드 (iGPU)

`mfdec`: Store 확장의 MFT에 iGPU의 D3D11 장치를 주고 코딩된 그림을 모두 넣은 뒤, 마지막 그림 전체를 복사해 그 복사가 끝날
때까지 잽니다. 복사 자체의 시간(같은 복사를 한 번 더 해서 잰 값)은 뺐습니다. 5회 중 최솟값(ms):

| | 12 MP | 20 MP | 45 MP | 100 MP |
|---|---|---|---|---|
| AV1 (AVIF 한 장) | 24.7 | 35.2 | 75.9 | 173 |
| HEVC (HEIC 512×512 타일) | 30 (54장) | 40 (84장) | 72 (187장) | 171 (384장) |
| 비교: dav1d / libde265, 32스레드 | 36 / 38 | — | 95 / 112 | 185 / 200 |

- **처음 잰 AV1 값(12 MP 1.4 ms … 100 MP 29 ms)은 틀렸습니다.** 마지막 그림의 1픽셀만 복사해 기다렸는데, 그 복사는 AV1
  디코드가 끝나기를 기다리지 않았습니다. 그림 전체를 복사하면 기다립니다. HEVC는 두 방법의 값이 같았습니다.
- 결과는 맞습니다. 마지막 그림의 휘도를 원본과 비교하면 PSNR 44 dB(AV1), 48 dB(HEVC)로 인코드 손실 수준입니다. AV1은 아래
  시제품에서 RGBA까지 libavif와 모든 값이 같았습니다.
- 둘 다 압축된 데이터를 초당 약 100–180 MB 처리하는 속도입니다(AV1 100 MP 15.5 MB에 약 150 ms, HEVC 30.7 MB에 171 ms). 이
  i9의 32스레드 CPU 디코더와 비슷합니다.
- HEVC는 저지연 모드(`MF_LOW_LATENCY`)도 같았습니다.

### 결과: AVIF 시제품 (iGPU의 하드웨어 AV1 + 색 변환 셰이더)

`build/igpucodec/avifgpu.cpp`, `nv12_cs.hlsl`. 작은 상자 파서가 주 항목의 AV1 데이터를 꺼내 AV1 확장의 MFT에 줍니다(iGPU의
D3D11 장치, 출력 텍스처는 셰이더가 읽을 수 있게 `MF_SA_D3D11_BINDFLAGS`). compute 패스가 NV12에서 RGBA를 만듭니다. libavif가
libyuv로 하는 그대로입니다: `I420ToARGBMatrixBilinear`의 업샘플링(가장자리 규칙 포함)과 `YuvPixel`의 6비트 고정소수점, 행렬·범위별
상수(`getLibYUVConstants`). 결과는 CPU가 바로 매핑하는 기본 버퍼에 들어갑니다(UMA, 복사 없음). 8비트 4:2:0, 알파·격자·변환 없는
것만 받습니다.

픽셀은 네 파일 모두 libavif의 결과와 **모든 값이 같았습니다**(12 MP는 높이 2769로 홀수). 시간은 파일 바이트부터 RGBA까지, 5회 중
최솟값(ms)입니다:

| 경로 | 12 MP | 20 MP | 45 MP | 100 MP |
|---|---|---|---|---|
| Deneb 1.7 (`bench`) | 91 | 122 | 236 | 474 |
| CPU: libavif + dav1d, 프레임에 바로 변환 | 49 | 65 | 146 | 275 |
| CPU: 같은 디코드, 변환을 32개 띠로 나눠 동시에 | 36 | 41 | 92 | 154 |
| iGPU: 하드웨어 AV1 + 셰이더 | 30 | 44 | 93 | 218 |

- 100 MP iGPU의 몫: 하드웨어 디코드 약 150 ms, 셰이더 25 ms(GPU 타임스탬프), 400 MB 버퍼 만들기 0.6 ms, 상자 파싱 2 ms.
  버퍼를 다시 쓰면 202 ms였습니다. 준비는 장치 38 ms, Media Foundation과 AV1 디코더 37 ms, 크기마다 디코더 설정 3 ms,
  셰이더 0.3 ms입니다.
- 띠로 나눈 CPU 변환은 100 MP에서 16 ms였습니다(한 스레드 116 ms). 띠마다 libyuv를 따로 부르면 띠의 첫 행과 마지막 행이 그림의
  가장자리처럼 처리돼 그 행만 값이 다릅니다. 경계마다 위아래 3행을 따로 변환해 그 두 행을 덮어쓰면 같아질 것으로 봅니다(만들지도 확인하지도 않음).
- dav1d는 이 그림에서 8스레드에서 멈춥니다: 100 MP 4스레드 290, 8스레드 182, 32스레드 약 185 ms. 12 MP는 42, 30, 36 ms.
- **결론**: 이 i9에서는 CPU를 고치는 쪽(474 → 154 ms, 3.1배)이 iGPU(218 ms)보다 빠릅니다. iGPU 경로는 CPU가 기다리기만 하니
  코어가 적은 PC나 다음 사진을 미리 푸는 동안에 이득이 있을 수 있습니다(측정 전: 4스레드로 줄이면 dav1d만 290 ms).

### 결과: CPU 시간, 작은 CPU 흉내, 두 장 동시에

같은 시제품에 덧붙여 잰 값입니다(5회 중 최솟값). 여기서 iGPU는 이벤트를 돌며 기다리지 않고 `Map`이 기다리게 했습니다. 그래서
100 MP가 앞 표(218 ms)보다 느린 244–250 ms입니다. 어디서 차이가 나는지는 아직 모릅니다(디코드 몫이 42 → 66–70 ms).
"N스레드"는 dav1d의 `maxThreads`와 변환 띠 수를 N으로 줄인 것입니다. 이 i9의 빠른 코어로 하니 실제 4코어 노트북보다 후한 흉내입니다.

| | 12 MP | 45 MP | 100 MP |
|---|---|---|---|
| CPU 4스레드 (띠 변환) | 48 | 151 | 336 |
| CPU 8스레드 | 33 | 93 | 211 |
| CPU 32스레드 | 35 | 92 | 156 |
| iGPU | 30–31 | 95–96 | 244–250 |
| CPU 시간 한 장당: CPU 32스레드 경로 | 194 | — | 1803 |
| CPU 시간 한 장당: iGPU 경로 | 0–3 | 9–12 | 25–44 |

- **CPU가 4스레드면 iGPU가 모든 크기에서 빨랐습니다**(1.3–1.6배). 8스레드에서는 비슷하고, 32스레드의 100 MP에서는 CPU가 빠릅니다.
- iGPU 경로는 CPU 시간을 CPU 경로의 4% 이하만 씁니다(`GetProcessTimes`, 15.6 ms 단위라 작은 값은 거칩니다).
- **두 장 동시에**(한 장은 iGPU, 한 장은 CPU): 둘 다 끝나는 시간이 100 MP 4스레드 350 ms(CPU 혼자 한 장 336), 32스레드
  272 ms(CPU 혼자 두 장이면 312), 12 MP 32스레드 39 ms(두 장 70)였습니다. CPU가 다른 사진을 푸는 동안 iGPU는 거의 공짜로
  한 장을 더 풉니다. 100 MP 32스레드에서는 함께 돌 때 iGPU 쪽이 246 → 284 ms로 느려졌습니다(메모리 대역을 나눠 쓰는 것으로 봄).
- iGPU가 더 큰 PC(Iris Xe, 80–96 EU)에서는 셰이더 몫(100 MP 25 ms)이 줄 것입니다. 하드웨어 디코드는 고정 회로라 세대가 같으면
  비슷할 것으로 봅니다(둘 다 측정 전).

### 후보와 순서 (이득은 100 MP 기준)

1. **AVIF CPU 경로 고치기** (넣음, 아래 "결과: 구현"): 프레임에 바로, 띠로 나눠 변환하고 경계 3행을 맞춥니다. 474 → 약 155 ms(시제품에서 측정, 경계 맞추기
   전).
2. **HEIC도 같은 식으로**: libheif에서 YCbCr로 받아 libyuv로 띠를 나눠 변환합니다. 562 → 약 220 ms(추정: 디코드 200 + 변환).
   nclx 행렬·범위, 10비트, 알파, 4:4:4는 처리하거나 지금 경로로 둡니다.
3. **WebP `use_threads`**: 1510 → 약 860 ms(측정).
4. **AVIF iGPU 경로** (넣음, 아래 "결과: 구현"): CPU가 4스레드면 1.3–1.6배 빨랐고(흉내), CPU 시간은 4% 이하만 씁니다. 넣는다면 JPEG 엔진처럼
   측정한 속도로 CPU와 iGPU 중 고르고, 미리 읽기에서는 CPU와 나눠 맡깁니다. 조건: AV1 확장, 4:2:0, 16384 이하. 10비트(P010), 격자, 알파는 아직 없습니다.
5. **HEIC를 iGPU HEVC로**: 디코드 200 → 171 ms뿐이고 HEVC 확장이 유료라 뒤로 둡니다.
6. **안 되는 것**: WebP 손실(VP8 하드웨어 없음), PNG·TIFF·EXR(inflate가 직렬), RAW(디모자이크는 이미 GPU), HTJ2K(아래 보류
   그대로).

### 결과: 구현 (AVIF CPU 경로 + iGPU 경로, 2026-12-19, 1.7.0 다음)

**CPU 경로** (`src/codec/avif.cpp`): libavif가 디코드한 YUV를 이미지의 픽셀에 바로 변환합니다. 8비트 4:2:0, 알파 없음, libyuv에
상수가 있는 행렬(BT.709, BT.601·BT.470BG·미지정, BT.2020 NCL; 전체·제한 범위)이면 libavif와 같은 `I420ToARGBMatrixFilter`(쌍선형)를
띠(스레드 수의 2배, 띠마다 32행 이상)로 나눠 동시에 부르고, 띠 경계마다 경계 두 행 위부터 3행을 따로 변환해 경계의 두 행을
덮어씁니다. 그 밖은 `avifImageYUVToRGB`로 이미지에 바로 변환합니다. 애니메이션 프레임도 같은 변환을 씁니다.

**iGPU 경로** (`src/codec/avifgpu.cpp`, `src/shaders/nv12_cs.hlsl`): 시제품을 옮긴 것입니다. 받는 것은 한 장짜리 8비트 4:2:0 AV1
가운데 필름 그레인·알파·격자·clap·점진적 표시가 없고, 행렬이 libyuv에 있으며, 2 MP 이상이고 한 변이 16384 이하인 것입니다. 그 밖의
파일과 이 경로가 실패한 파일은 CPU 경로로 갑니다. 화면의 이미지는 JPEG 엔진처럼 전원 상태별로 잰 속도로 고릅니다. 모를 때는
표본이 적은 쪽(같으면 CPU), 알면 빠른 쪽을 쓰고 8번에 한 번은 다른 쪽을 씁니다. 미리 읽는 이웃은 iGPU가 비어 있을 때만 iGPU,
아니면 CPU가 맡습니다. Config > Integrated GPU를 끄면 엔진을 시작하지 않습니다.

**픽셀**: libavif가 직접 디코드한 결과와 픽셀의 SHA-256으로 비교했습니다(`build/igpucodec`: `avifref`, `mkavif2.py`,
`cmphash.py`). 시험 파일은 19개입니다. 크기는 12–144 MP, 홀수 크기, 33×17, 31×65, 1201×901이고, 전체·제한 범위, colr를 고쳐 만든
601·709·2020, FCC, 알파, 4:4:4, 회전을 담았습니다. CPU 경로는 모두 같았습니다(회전 파일은 참조 도구가 회전하지 않아 다르고, CPU와
iGPU는 서로 같습니다). iGPU 경로도 받는 파일에서 모두 같았습니다. libyuv 상수 6조는 (Y, U, V) 16,777,216개 모두에서 libyuv와
같았습니다.

**시간** (`deneb-cli bench`, 8회 중 최솟값, ms; 디코드 뒤 Deneb의 통계 계산 포함, 스레드 수는 `--threads`):

| 경로 | 12 MP | 20 MP | 45 MP | 100 MP | 144 MP |
|---|---|---|---|---|---|
| Deneb 1.7.0 | 91 | 122 | 236 | 474 | — |
| CPU, 32스레드 | 38.2 | 46.8 | 102.4 | 173.2 | 214.6 |
| CPU, 8스레드 | 36.4 | 43.9 | 103.1 | 235.9 | 271.9 |
| CPU, 4스레드 | 52.9 | 74.7 | 167.1 | 376.1 | 480.4 |
| iGPU | 30.9 | 45.4 | 95.5 | 227.0 | 296.5 |

- CPU 32스레드는 1.7.0보다 2.3–2.7배 빠릅니다. iGPU는 CPU가 4스레드면 모든 크기에서 1.6–1.75배 빠르고, 8스레드와는 비슷합니다
  (12 MP에서는 iGPU가 15% 짧고, 144 MP에서는 9% 깁니다). 32스레드의 100 MP 이상에서는 CPU가 빠릅니다.
- **CPU 시간 한 장당**(프로세스 시간, 9회와 1회의 차를 8로 나눔, 디코드 뒤 통계 포함): 12 MP는 CPU 경로 377 ms, iGPU 경로 8 ms,
  100 MP는 2301 ms와 381 ms입니다. iGPU 쪽 381 ms는 거의 다 두 경로에 공통인 통계(한 스레드로 139 ms)입니다. 디코드 자체는
  15.6 ms(측정 단위) 이하였습니다.
- **두 장 동시에** (100 MP, 프로세스 둘이 하나는 CPU, 하나는 iGPU로 12회씩 함께, 평균 ms; iGPU 혼자는 233.2):

| CPU 쪽 | CPU 혼자 | 함께: CPU | 함께: iGPU | 초당 장수 (CPU 혼자 → 함께) |
|---|---|---|---|---|
| 32스레드 | 181.5 | 186.1 | 245.5 | 5.5 → 9.4 |
| 8스레드 | 240.2 | 255.6 | 242.0 | 4.2 → 8.0 |
| 4스레드 | 378.0 | 395.1 | 236.1 | 2.6 → 6.8 |

  함께 돌아도 서로 거의 느려지지 않습니다(CPU 쪽 2.5–6.4%, iGPU 쪽 1.2–5.3%).
- **뷰어** (`--log`): 100 MP 사본 12장을 150 ms마다 넘기니 이웃을 iGPU와 CPU가 번갈아 맡았고(iGPU가 바쁘면 CPU), 모든 장이
  캐시에서 바로 나왔습니다. 처음 연 파일과 그 이웃 셋은 엔진이 준비되기 전(실행 뒤 약 0.5–0.8초)이라 CPU가 풀었습니다. 알파와
  2 MP 미만 파일은 그 이유를 남기고 CPU로 갔습니다. Config > Integrated GPU를 끄면 엔진을 시작하지 않고 모두 CPU였습니다.
- **디코더의 메모리**: AV1 확장의 디코더는 출력 텍스처 17장을 차례로 쓰고, 텍스처마다 처음 쓸 때 메모리가 잡힙니다. 그대로 두니
  100 MP를 디코드할 때마다 GPU 메모리 사용량(`QueryVideoMemoryInfo`)이 145 MB씩 늘었고(12회에 2681 MB), 12 MP에서는 17장째에서
  멈췄습니다. 100 MP 17장이면 약 2.5 GB입니다. `MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT`(0, 1, 4)도, 출력 형식을 다시 정하는 것도 이를
  바꾸지 못했고, 디코더를 놓아야 돌려받았습니다. 그래서 한 장 더 쓰면 텍스처가 256 MB를 넘을 디코더는 디코드 뒤에 다른
  스레드에서 놓고(7–15 ms), 다음 디코드가 새로 만듭니다(1.5 ms). 새 디코더의 첫 그림은 100 MP에서 약 10 ms 느립니다. 미리 만들고
  설정해 두어도 같았습니다. 이후 100 MP 12회의 사용량은 1083 MB(벤치가 쥔 이미지 두 장 768 MB 포함)로 일정했습니다.

## 보류: HTJ2K의 비 NVIDIA GPU

i9에서 OpenJPH 타일 병렬이 nvJPEG2000의 1.2–1.9배 안에 있습니다. 우선순위가 낮습니다.

## 지킬 규칙

- **시작 속도가 먼저**입니다. 새 디바이스, 디코더, 카운터의 초기화는 첫 프레임 뒤에 합니다. 시작 시간은 실제 실행으로만 잽니다(`--shot`은 시작 시간 측정이 아닙니다).
- **측정한 것만 말합니다.** 릴리스 노트에는 "측정상 ~가 줄었다"처럼 씁니다.
- **기가픽셀**: 이동할 때마다 하는 작업에는 상한을 둡니다. UMA iGPU는 픽셀 버퍼와 같은 RAM을 쓰니 `ram-budget`을 지킵니다.
- **저장하는 픽셀은 libjpeg-turbo 기준**입니다. 다른 디코더의 결과는 저장 전에 CPU로 다시 디코드합니다.

## 참고

- [Accelerating JPEG Decompression on GPUs (Weißenberger & Schmidt, arXiv 2111.09219)](https://arxiv.org/abs/2111.09219)
- [Massively Parallel Huffman Decoding on GPUs (ICPP 2018)](https://doi.org/10.1145/3225058.3225076)
- [Optimizing Huffman Decoding for Error-Bounded Lossy Compression on GPUs (arXiv 2201.09118)](https://arxiv.org/abs/2201.09118): 자기 동기화 방식의 병목 지적
- [Dynamic Partitioning-based JPEG Decompression on Heterogeneous Multicore Architectures (arXiv 1311.5304)](https://arxiv.org/abs/1311.5304)
