# 차세대 로드맵: 디코드 속도와 NVIDIA 밖의 GPU

2026-12-17, Deneb 1.6.8 기준으로 쓴 계획입니다. **아직 아무것도 구현하거나 측정하지 않았습니다.** 아래의 "예상"은 모두
가설이고, 단계마다 먼저 잴 것을 적어 두었습니다. 다른 PC(iGPU가 있는 PC)에서 이어서 진행하려고 만든 문서입니다.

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
