# Deneb: 설치

[English](install.md) | **한국어** · [README](../README.ko.md)

설치 프로그램이 하는 일과, 무인 설치, 포터블 zip, 업그레이드, 제거 방법입니다.

## 필요한 사양

- Windows 10 또는 11, x64. ARM64용 Windows 11에서는 이름에 `arm64`가 든 파일을 씁니다([아래](#arm64용-windows)).
- x64에서는 AVX2를 지원하는 프로세서: 인텔 4세대 Core(Haswell, 2013) 이후, AMD Excavator(2015)와 Ryzen. 일부 펜티엄·셀러론·아톰에는 없으며, 이
  경우 Deneb와 설치 프로그램이 안내하고 멈춥니다.
- Direct3D 11을 지원하는 그래픽 카드나 내장 그래픽. NVIDIA 카드가 있으면 몇 가지 형식을 더 빨리 디코딩하지만 꼭 필요하지는 않습니다.

## 설치 프로그램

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
- `.gz`: 다른 프로그램이 `.gz`를 차지하고 있지 않으면 더블클릭 시 Deneb이 열리도록 선택할 수 있습니다(기본 선택, `*.bmp.gz` 프레임용).
  어느 쪽이든 모든 `.gz` 파일의 우클릭 메뉴에 "Open with Deneb"이 추가됩니다. 이미지가 아닌 `.gz`를 열면 Deneb이 오류를 표시합니다.
- 탐색기 썸네일은 두 설치 방식 모두에서 등록됩니다. 다른 프로그램(또는 Windows)의 썸네일 처리기가 이미 있는 형식은 그대로 두고, 그 형식의 기본 앱을 Deneb으로 정한 경우에만 Deneb 썸네일을 씁니다(나중에 기본 앱을 바꿔도 다음 실행 때 반영). JPEG·PNG·JPEG XR은 예외로, Deneb의 처리기가 파일을 Windows 처리기에 먼저 넘기고 Windows가 만들지 못할 때나 HDR 파일(PQ·HLG PNG, float JPEG XR: Windows는 원래 신호를 그대로 보여 줌)일 때만 직접 만듭니다.
- AI 업스케일은 선택 항목이며, 설치 화면에서 *Also install AI upscaling*(약 15 MB 추가)을 체크하지 않으면 설치되지 않습니다.
  150 %부터 확대해서 볼 때 화면에 보이는 부분을 작은 신경망이 더 세밀하게 그리고(`U`, 또는 `G`로 한 단계씩), 다른 이름으로
  저장과 폴더에 저장에서 150 % 이상 키울 때도 쓸 수 있는 기능입니다. 빠른 그래픽 카드가 필요합니다. 선택하지 않으면 관련 파일이 설치되지 않고 메뉴·단축키·설정에도 나오지 않습니다. 나중에
  추가하거나 빼려면 설치 파일을 다시 실행하세요. Microsoft Store 버전에는 들어 있지 않습니다.

## SmartScreen과 Defender

- 서명되지 않은 실행 파일이라 SmartScreen 경고가 나오면 "추가 정보 → 실행"을 누르세요. Windows는 서명 없는 프로그램을
  파일 자체로만 알아보므로 새 버전마다 평판이 없는 상태로 시작하고, 갓 나온 버전은 Defender나 Smart App Control이 막을 수
  있습니다. 파일의 SHA-256(`Get-FileHash DenebSetup-<버전>.exe`)이 릴리스 페이지에 나온 값과 같은지 확인하고, 탐지 이름을
  적어 [이슈](https://github.com/embistel/Deneb/issues)로 알려 주세요.

## 무인 설치

- 무인 설치: `DenebSetup-<버전>.exe /S` (`/noassoc` 연결 없이, `/nogz` `.gz` 더블클릭은 그대로 두기, `/upscale` AI 업스케일
  포함. 반대는 각각 `/assoc`, `/gz`, `/noupscale`). 이 옵션이 없으면 처음 설치할 때는 파일을 연결하고 AI 업스케일은 빼며,
  이미 설치되어 있으면 바탕화면 바로가기까지 지금 상태를 그대로 유지합니다.

## 포터블

설치 없이 쓰려면 `Deneb.exe`와 DLL들을 한 폴더에 두고 `Deneb.exe --register` / `--unregister`(연결),
`--register-thumbnails` / `--unregister-thumbnails`(탐색기 썸네일)를 실행하면 됩니다. 폴더를 지우기 전에는 해제하는 두 명령을
먼저 실행하세요. 포터블 zip에는 AI 업스케일이 들어 있지 않습니다.

## ARM64용 Windows

ARM64 프로세서(스냅드래곤 X 등) PC를 위해 `DenebSetup-<버전>-arm64.exe`와 `Deneb-<버전>-arm64-portable.zip`이 있습니다. 같은 프로그램을
그 프로세서용으로 컴파일한 것입니다. 무인 설치 옵션을 포함해 이 문서의 내용이 그대로 적용되고, 설치할 때 AI 업스케일도 고를 수 있습니다.

- 그래픽 카드가 그리거나 계산하는 것은 모두 Direct3D 11을 쓰고, 퀄컴 드라이버가 이를 지원합니다. NVIDIA 카드가 필요한 기능(CUDA로 하는
  JPEG·JPEG 2000 디코딩, 더 빠른 업스케일 방식)은 x64 전용입니다. 업스케일은 대신 컴퓨트 셰이더로 합니다.
- 그래픽 카드가 없는 ARM64 서버에서 시험했고, 한 사용자가 스냅드래곤 폰(Proton)에서 실행해 보았습니다. 퀄컴 GPU가 있는 PC에서는 아직 직접
  실행해 보지 못했습니다. 어떤 그림에서 Deneb가 꺼지면 Config > Integrated GPU를 끄고 [알려 주세요](https://github.com/embistel/Deneb/issues/15).
- x64 설치 프로그램은 x64 PC용입니다. ARM64용 Windows 11에서도 에뮬레이션이 AVX2를 지원하면 실행될 수 있지만 더 느립니다.

## 업그레이드와 제거

- 업그레이드할 때 탐색기의 썸네일 호스트가 이전 `DenebThumb.dll`을 붙잡고 있으면(불러온 DLL을 프로세스가 끝날 때까지
  씀) 그 호스트를 끝내, 새 썸네일은 새 버전이 만듭니다. 탐색기가 호스트를 다시 띄웁니다.
- 제거: 설정 → 앱 → Deneb image viewer, 또는 설치 폴더(`%LOCALAPPDATA%\Programs\Deneb`)의 `Uninstall.exe`. Deneb을 제거하는 일만 하는 작은 프로그램입니다. 1.3.1까지는 설치 파일 전체가 `DenebSetup.exe`라는 이름으로 남았는데, 1.4.0 이상을 설치하면 지워집니다.
