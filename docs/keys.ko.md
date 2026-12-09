# Deneb: 단축키·마우스·설정

[English](keys.md) | **한국어** · [README](../README.ko.md)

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
| P | 재생 / 일시정지: 애니메이션, 또는 다중 페이지 TIFF의 페이지(0.1초마다 한 장) |
| . / , 그리고 Ctrl+PageDown / Ctrl+PageUp | 애니메이션의 다음 / 이전 프레임, 또는 다중 페이지 TIFF의 다음 / 이전 페이지(재생은 멈춤) |
| Ctrl+Home / Ctrl+End | 첫 / 마지막 프레임 또는 페이지 |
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
