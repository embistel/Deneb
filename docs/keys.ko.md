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
| ↑ / ↓ | 이미지를 위 / 아래로 스크롤(창 높이의 15%) |
| 오른쪽 드래그, Shift+드래그 | ROI 선택 (`Ctrl+A` 전체) |
| 컬러 막대 클릭 / 드래그 / 오른쪽 클릭 | 클리핑 경고 표시(View > Colour map > Display colour map): 위쪽 절반은 이상, 아래쪽 절반은 이하. 누른 채 움직이면 1픽셀에 값 1씩, 오른쪽 클릭은 지우기 |
| F / 0 / 1…8 / + − | 화면 맞춤 / 확대 초기화(열었을 때처럼, 100% 이하) / 100%…12800% / 확대·축소 |
| R / Shift+R / M / Shift+M | 시계 방향 / 반시계 방향 회전, 좌우 / 상하 반전. 보이는 방향만 바뀌고 픽셀 좌표·ROI·보정 영역은 파일 기준 그대로입니다. 저장과 복사는 보이는 방향대로 씁니다(JPEG을 JPEG으로 저장하면 방향 태그로, 무손실). Deneb를 닫을 때까지 파일마다 기억 |
| Ctrl+0…4 | 채널: 합성·R·G·B·A (따로 보는 채널은 그레이로 표시) |
| L | 레벨: 비트 깊이 전체 ↔ 자동(min–max) |
| G / V / S | 픽셀 격자(끄면 확대도 부드럽게) / 픽셀 값 / 확대·축소 필터: 부드럽게 ↔ Nearest-Neighbor |
| P | 재생 / 일시정지: 애니메이션, 또는 다중 페이지 TIFF의 페이지(0.1초마다 한 장) |
| . / , 그리고 Ctrl+PageDown / Ctrl+PageUp | 애니메이션의 다음 / 이전 프레임, 또는 다중 페이지 TIFF의 다음 / 이전 페이지(재생은 멈춤) |
| Ctrl+Home / Ctrl+End | 첫 / 마지막 프레임 또는 페이지 |
| Ctrl+C / Ctrl+X / Ctrl+Z | ROI 복사 / 잘라내기 / 되돌리기(크롭 또는 보정). 복사에는 커브, 밝기·대비·컬러 보정과 회전이 적용됨 |
| Ctrl+S | 저장: 크롭, 커브, 밝기·대비·컬러 보정, 회전을 열려 있는 파일 자체에 씁니다. 먼저 묻고(Save / Save as ... / 취소, Enter만 누르면 취소), 바뀐 것이 없거나, ROI를 선택했거나, 여러 페이지 TIFF이거나, 그 파일에 바로 쓸 수 없으면(Deneb가 쓰는 형식은 PNG, TIFF, JPH, 그리고 블록을 그대로 두는 JPEG뿐이라 보정한 JPEG은 안 됨) 대신 Save as가 열림 |
| Ctrl+Shift+S | 다른 이름으로 저장: ROI 또는 이미지를 PNG, TIFF, JPH로, JPEG은 무손실 크롭으로 저장. 보정과 회전이 적용됨 |
| B / H / J / U / C | 보정 패널. 오른쪽 아래 아이콘 바(아이콘에 마우스를 올리면 이름과 키가 보임)나 Alt+Space > Adjust 메뉴로도 엽니다. Adjust > View adjust tools로 아이콘 바를 숨길 수 있고(설정이 기억됨), 숨겨도 키와 메뉴로 패널을 열 수 있으며 패널은 아이콘 바 자리에 뜹니다. 같은 키, 그 아이콘, Esc로 닫고, 다른 키나 아이콘을 누르면 바로 그 패널로 바뀝니다. 패널은 아이콘 바 바로 왼쪽, 이미지 위에 배경 상자 없이 흰 선과 옅은 어두운 테두리로만 그려집니다. 패널 안을 클릭하거나 드래그하면 포인터 위치의 값이 바로 적용되고(핸들을 누르면 그 자리에서 잡음) 화면이 따라 바뀝니다. 우클릭은 이 패널의 값을 0으로 되돌립니다. 누를 때마다 실행 취소 한 단계이고, 드래그 중 Esc는 그 드래그를 취소합니다. ROI가 있으면 그 영역(새 영역은 이미지의 커브와 보정을 복사해서 시작), 없으면 이미지 전체에 적용되며, 패널이 열려 있는 동안 그 테두리가 보입니다. 사용 순서: [밝기·색 보정하기](adjust.ko.md) |
| B | 밝기 / 대비: 정사각형의 아래 눈금자가 대비, 왼쪽 눈금자가 밝기, 가운데가 0, 가장자리가 ±100 |
| H | 하이라이트 / 섀도: 같은 정사각형, 아래가 하이라이트, 왼쪽이 섀도. 하이라이트는 밝은 톤을 올리거나(+) 낮추고(−), 섀도는 어두운 톤을 올리거나(+) 더 깊게(−) 합니다. 검정과 흰색은 그대로입니다 |
| J | RGB 밸런스(RGB 이미지): 빨강·초록·파랑을 한 칸 건너 꼭짓점에, 그 보색(청록·자홍·노랑)을 맞은편에 둔 육각형. 한 번 클릭으로 세 채널 게인을 함께 정합니다. 꼭짓점 쪽은 그 색을 더하고 맞은편 쪽은 뺍니다. 채널 값은 자기 꼭짓점에서 +100, 맞은편 꼭짓점에서 −100이며, 중심에서 그 값만큼 그 채널 색의 선이 뻗습니다. 따뜻한 톤은 주황(빨강과 노랑 사이) 쪽, 시원한 톤은 파랑 쪽입니다 |
| U | 색조 / 채도(RGB 이미지): 색상환. 위에서부터의 각도만큼 모든 색조를 돌리고(핸들은 빨강이 바뀌는 색 위에 있음), 중심에서의 거리가 채도입니다. 점선 가운데 원이 0, 바깥 테두리가 +100(선명), 중심이 −100(흑백)입니다. 테두리를 가로지르는 눈금이 각도를, 핸들을 지나는 실선 원이 채도를 보여 줍니다 |
| C | 커브: 보정 대상의 히스토그램이 선 그래프로 깔립니다(그레이: 흰 선 하나, RGB: 빨강·초록·파랑). 드래그로 제어점을 추가하거나(커서 아래 점이 있으면 그 점을 잡음) 옮기고, 우클릭으로 점을 지웁니다(양 끝점은 모서리로 돌아감). 합성 보기에서는 R·G·B에 함께 적용되고, 채널을 따로 보면(`Ctrl+1…3`) 그 채널만의 커브를 편집합니다. 알파 채널에는 쓸 수 없습니다(`Ctrl+0`으로 합성 보기) |
| T | 자동 색상: ROI가 있으면 그 영역, 없으면 이미지 전체(그레이 이미지는 자동 대비). 가장 어두운 색과 가장 밝은 색을 검정과 흰색으로 맞추고 무채색에 가까운 중간톤을 회색으로 모아, 색 틀어짐은 없애고 색이 강한 장면은 색을 유지합니다. 결과는 커브로 들어갑니다. 밝기 범위는 RGB 커브(`C`로 바로 보이고 편집, 양끝이 검정·흰점), 색 보정은 그 아래 R·G·B 커브(얇은 선으로 표시, `Ctrl+1…3` 후 `C`로 편집)이며, 그 대상의 기존 커브를 대신합니다. 다른 패널의 보정은 그 뒤에 그대로 적용됩니다. 실행 취소 한 단계이고, 다시 누르면 변화 없음으로 표시 |
| Ctrl+Y / Ctrl+R | 다시 실행 / 커브·밝기·대비·컬러 보정 전체 지우기 |
| Ctrl+Shift+C | 파일 경로 복사 |
| Ctrl+O, 파일 드롭 / F5 | 열기 / 다시 읽기 |
| Q | 화면의 파일을 `Deneb.ini`에 등록한 이미지 편집기(Photoshop, GIMP 등)로 엽니다(아래 참고). 디스크에 있는 파일 그대로 넘기므로, 아직 저장하지 않은 잘라내기·보정·회전은 들어가지 않으며 알림에 그렇게 표시합니다. 편집기를 등록하지 않았으면 아무 일도 하지 않습니다 |
| Delete | 파일을 휴지통으로 옮기고 다음 이미지를 표시. 먼저 확인을 묻고, "Don't ask me again"을 체크하면 더 묻지 않음(Config > Ask before deleting으로 다시 켬). |
| I / Tab / F1 또는 `/` | 정보 패널 / 하단 상태 패널(상태 기억) / 도움말 |
| F11, Enter, 더블클릭 | 전체 화면 |
| Esc | 도움말 닫기 → 보정 패널 닫기 → ROI 해제 → 전체 화면 해제 → 종료 |
| Ctrl+W | 창 닫기(종료) |
| Alt+Space, 제목 표시줄 아이콘 | 창 메뉴: File(열기·다시 읽기·저장·다른 이름으로 저장), View(화면 맞춤·확대 초기화·100%·전체 화면·회전·반전, 그리고 Colour map 하위 메뉴: gray / viridis / inferno·컬러맵 막대와 클리핑 경고), Adjust(보정 패널 다섯 개, 자동 색상, 보정 지우기, 아이콘 바 표시 켜기·끄기), Config(확대·축소 필터, 휠 확대 단계, 픽셀 격자, 픽셀 값, 정보 패널, 상태 패널, 배경, GPU 코덱, 삭제 전 확인), 도움말, About. 항목마다 단축키가 함께 표시되며, 키는 바꿀 수 있습니다(아래 "단축키 바꾸기"). |

휠 확대 단계는 기본값인 확대 단계(100, 150, 200, 300% …) 외에 노치당 ×2, ×1.25, ×1.1을 고를 수 있고, `Deneb.ini`의 `wheel-zoom`에 1.01–4 사이 배율을 직접 적어도 됩니다. 정밀 터치패드의 스크롤·핀치는 움직인 만큼 부드럽게 확대·축소하며, 같은 비율을 따릅니다. Ctrl+휠은 항상 ×1.1입니다.

Config에서 바꾼 설정은 같은 단축키로 바꾼 것까지 바로 `%APPDATA%\Deneb\Deneb.ini`에 저장됩니다. `Deneb.exe` 옆에 `Deneb.ini`가 있으면 그 파일을 씁니다(포터블). 확대 배율, 채널, 레벨, ROI는 저장하지 않습니다. `vram-budget`(16–65536 MB, 기본 128)은 `Deneb.ini`에서만 정합니다: 이미지 하나가 VRAM에 둘 수 있는 양으로, 이보다 큰 이미지는 타일로 스트리밍합니다(화면에 보이는 타일은 항상 유지). `max-threads`(1–1024, 기본 `auto`)도 마찬가지입니다: Deneb와 코덱 라이브러리가 디코딩에 동시에 쓰는 CPU 스레드의 최대 수로, `auto`는 다른 프로그램을 위해 하드웨어 스레드 하나를 남깁니다(32개 중 31개).

`Deneb.ini`의 `[View]` 아래 설정 전체입니다(`on` / `off`는 `1` / `0`, `true` / `false`, `yes` / `no`로 적어도 되고, 읽을 수 없는 값이면 기본값을 씁니다):

| 키 | 값(맨 앞이 기본값) | Deneb에서 바꾸는 곳 |
|---|---|---|
| `filter` | `catmull-rom`, `mitchell`, `lanczos`, `linear`, `nearest` | Config > Zoom filter(`S`: Nearest-Neighbor ↔ 원래 필터) |
| `grid` / `values` | `on`, `off` | Config > Pixel grid(`G`) / Pixel values(`V`) |
| `info` | `off`, `on` | Config > Info panel(`I`) |
| `status-panel` | `on`, `off` | Config > Status panel(`Tab`) |
| `background` | `dark`, `black`, `gray`, `white` | Config > Background |
| `wheel-zoom` | `levels`, 또는 노치당 배율 1.01–4 | Config > Wheel zoom |
| `gpu-decode` | `on`, `off` | Config > GPU codec |
| `confirm-delete` | `on`, `off` | Config > Ask before deleting |
| `tool-bar` | `on`, `off` | Adjust > View adjust tools |
| `vram-budget` | `128`, 또는 16–65536(MB) | `Deneb.ini`에서만 |
| `max-threads` | `auto`, 또는 1–1024 | `Deneb.ini`에서만 |

`Q`로 여는 편집기도 `Deneb.ini`의 `[External]`에서 정합니다. 새로 만들어진 `Deneb.ini`에는 빈 값으로 들어가 있고, 그 전부터 쓰던 파일이면 직접 적거나 `Q`를 한 번 누르면 생깁니다. 프로그램의 전체 경로를 적고, `%LOCALAPPDATA%` 같은 환경 변수도 쓸 수 있습니다. 뒤에 인수를 붙일 때는 경로를 따옴표로 감쌉니다. 인수 안의 `%1`이 파일이고, 없으면 파일이 맨 뒤에 붙습니다. 프로그램은 이미지가 있는 폴더에서 시작하고, 파일을 고치면 다시 실행하지 않아도 다음 `Q`부터 적용됩니다. 메모장에서 UTF-8, ANSI, 유니코드 어느 형식으로 저장해도 한글이 든 경로를 그대로 읽습니다.

```ini
[External]
editor=C:\Program Files\GIMP 3\bin\gimp-3.exe
; 또는: editor="C:\Program Files\Adobe\Adobe Photoshop 2025\Photoshop.exe"
; 인수를 붙이면: editor="C:\Tools\editor.exe" --open "%1"
```

### 단축키 바꾸기

창 메뉴에 있는 단축키는 물론 메뉴에 없는 키까지, 모두 **`deneb_keys.ini`**에서 바꿀 수 있습니다. 파일은 처음 실행할 때 `Deneb.ini`와 같은 곳에 만들어집니다: `%APPDATA%\Deneb\deneb_keys.ini`, 또는 `Deneb.exe` 옆에 `Deneb.ini`나 `deneb_keys.ini`가 있으면 그 옆(포터블). 메모장으로 열어 고치고 Deneb를 다시 실행하면 됩니다. 파일을 지우면 기본값으로 돌아가고, 지운 줄은 기본 키와 함께 다시 추가됩니다.

```ini
[File]
Save=^S

[View]
Fit to window=F
Full screen=F11, Enter

[Config]
Pixel grid=G

[Instance]
Next image=PageDown, Right, Space
```

- **섹션**은 메뉴입니다: `[File]`, `[View]`, `[View/Colour map]`(View의 하위 메뉴), `[Adjust]`, `[Config]`, `[Config/Background]`(Config의 하위 메뉴), `[Menu]`(Help, About). **`[Instance]`**는 어느 메뉴에도 없는 키입니다: 이미지 넘기기, 확대 배율, 채널, 복사, 잘라내기 등. Open, Reload, Save는 File 메뉴가 생기기 전에는 `[Instance]` 항목이었습니다. 처음 실행할 때 그 키가 `[File]`의 Load ..., Reload, Save로 옮겨집니다. Auto colour와 Clear adjustments도 같은 방식으로 `[Adjust]`로, 컬러맵 항목은 `[View]`에서 `[View/Colour map]`으로 옮겨집니다. `C`가 커브가 되기 전에는 `C` / `Shift+C`가 채널을 순환했습니다. 처음 실행할 때 그 두 줄(Next / Previous channel)은 지워지고, Help 줄이 옛 기본값 `F1, H, Slash` 그대로면 `F1, Slash`로 바뀝니다(직접 바꾼 키는 그대로 둡니다).
- **줄**은 `항목 이름 = 키, 키 ...`입니다. 항목 이름은 파일에 적힌 메뉴 이름 그대로입니다. 키를 여러 개 주려면 쉼표로 나누고, 값을 비우면 키가 없습니다.
- 키 앞에 **`^`**(Ctrl), **`+`**(Shift), **`!`**(Alt)를 붙입니다. 띄어쓰지 않습니다: `^S`는 Ctrl+S, `^+C`는 Ctrl+Shift+C, `+C`는 Shift+C, `!Enter`는 Alt+Enter입니다.
- 같은 키를 두 항목에 주면 파일에서 먼저 나오는 항목이 가지고, 다른 쪽은 키가 없습니다. 메뉴에는 항목의 첫 번째 키가 표시됩니다.
- 마우스와 휠 동작은 바꿀 수 없습니다. F1 도움말에는 기본 키가 적혀 있습니다.

**키 이름**은 줄이지 않고 전체를 씁니다. 글자와 숫자는 그대로 씁니다(`G`, `5`).

| 키 | 쓰는 법 | 키 | 쓰는 법 |
|---|---|---|---|
| Page Down / Page Up | `PageDown` / `PageUp` | 방향키 | `Left` `Right` `Up` `Down` |
| Home / End | `Home` / `End` | Insert / Delete | `Insert` / `Delete` |
| Enter / Space | `Enter` / `Space` | Backspace / Tab | `Backspace` / `Tab` |
| Esc | `Esc` | F1 – F24 | `F1` … `F24` |
| 숫자패드 0 – 9 | `Numpad0` … `Numpad9` | 숫자패드 + / − | `NumpadPlus` / `NumpadMinus` |
| + / − (본 키) | `Plus` / `Minus` | , . / | `Comma` `Period` `Slash` |
