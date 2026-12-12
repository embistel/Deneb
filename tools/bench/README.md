# 천문 뷰어 비교 벤치: Deneb · Tenmon · AstroViewer

세 뷰어를 같은 방법으로 잽니다. 뷰어 창을 같은 자리와 크기로 띄우고, 화면을 계속 캡처해 그림이 멈출 때까지 걸린
시간을 봅니다. 뷰어 안을 들여다보지 않으므로 어느 뷰어든 같은 기준입니다.

작업 폴더는 `build/astrobench/`입니다. 시리즈, 61 MP 프레임, Tenmon, 결과, 캡처가 여기에 들어가며 커밋되지 않습니다.

## 준비

- **Python 패키지**: `mss numpy psutil pillow astropy`
- **시험 파일**: `samples/astro/`. 이 폴더가 없으면 아래 두 명령으로 만듭니다.
  - 실물 파일: `python tools/fetch_astroset.py`
  - 합성 파일: `python tools/make_astroset.py`
- **Deneb**: `build.cmd`로 빌드한 `build/release/Deneb.exe`.
- **Tenmon**: [릴리스 페이지](https://gitea.nouspiro.space/nou/tenmon/releases)에서 받습니다. 2026-12-12에는
  20261023 릴리스의 `tenmon-release-win64.zip`을 썼습니다.
  - zip 안의 `tenmon-release` 폴더 내용을 `build/astrobench/tenmon/`에 풉니다.
  - Tenmon 설정에서 "열 때 맞춤"과 "열 때 자동 스트레치"를 켭니다. 나머지는 기본값입니다.
- **AstroViewer**: Majinsoft의 무료 설치본(1.0.79)을 씁니다. 사용자별 기본 위치에 설치합니다.
- **다른 위치에 있는 뷰어**: `DENEB_EXE`, `TENMON_EXE`, `ASTROVIEWER_EXE`로 지정합니다.
- **나머지 입력**: 아래 명령이 만듭니다. 약 2 GB이고 10분쯤 걸립니다.
  - 26 MP 흑백·베이어 시리즈: 각 20장, 7번 프레임은 구름
  - 61 MP 프레임 세 개
  - 압축을 푼 Arp316 OSC 프레임

```bash
bash tools/bench/run.sh prepare
```

## 실행

```bash
bash tools/bench/run.sh deneb
```
```bash
bash tools/bench/run.sh tenmon open shots
```
```bash
bash tools/bench/run.sh probe
```

뷰어 하나의 모든 항목은 약 25분 걸립니다.

| 항목 | 재는 것 |
|---|---|
| `open` | 파일을 넘겨 실행한 때부터 최종 화면까지. 파일 7개, 5회(61 MP는 3회). 창이 처음 보인 시각과 최대 메모리도 기록 |
| `nav` | 26 MP 20장 폴더에서 → 키 한 번에 다음 이미지가 멈출 때까지, 한 장씩 |
| `burst` | → 키 10번을 40 ms(베이어는 100 ms도) 간격으로 누른 뒤 ← 10번, 두 차례. 몇 장을 옮겼는지와 멈춘 시각 |
| `shots` | 정확도용 캡처: 합성 FITS·XISF·SER, astropy 샘플, Han Kleijn의 베이어 패턴 9개, Arp316 |
| `probe` | 창 전체를 2초 동안 캡처해, 첫 그림과 최종 화면 사이의 모든 변화를 PNG로 남김 (Deneb 기본) |

결과는 `build/astrobench/res/<viewer>/`에 들어갑니다(`log.txt`, `*.json`, `shots_*/*.png`).

### 잴 때 지킬 것

- **포그라운드에서 돌리고, 그동안 PC에 손대지 않습니다.**
  - 마우스나 키보드 입력이 있으면 그 측정은 버려집니다.
  - 버린 측정은 20초 동안 입력이 없을 때 처음부터 다시 잽니다.
  - 다른 작업과 함께 백그라운드로 돌리면, 다른 앱 창이 맨 위로 고정한 뷰어 창 위로 올라올 수 있습니다. 그러면
    `covered`로 실패합니다.
- **화면 크기**: 창은 물리 픽셀 (40, 40)에 1800×1100으로 놓입니다. 화면이 그보다 커야 합니다.
- **창 크기와 버전에 묶인 좌표**:
  - `bench.py`의 `VIEW`: 그림 영역
  - Tenmon 디베이어 버튼 위치
  - AstroViewer 갤러리 클릭 위치
  - `analyze.py`의 `CROP`

  다른 버전에서는 캡처를 보고 이 좌표들을 다시 맞춥니다.
- **베이어 파일과 Tenmon**: Tenmon은 디베이어 켜기를 기억하지 않습니다. 그래서 `--bayer` 파일은 그림이 멈춘 뒤
  툴바 버튼을 누르고, 그 시간은 따로 기록합니다.
- **AstroViewer의 다음 이미지**: 명령줄로 연 뒤에는 다음 이미지가 동작하지 않습니다. 그래서 갤러리에서 2번 파일을
  열고 시작하며, 넘기기는 18단계입니다.
- **Tenmon 종료 확인**: Tenmon은 7평면 큐브(`cube_f32_7.fits`)를 열면 몇 초 뒤 종료됩니다. 같은 폴더의 파일은
  미리 읽기 때문에 함께 종료될 수 있습니다. 의심되는 파일은 그 파일 하나만 든 폴더에서
  `python tools/bench/crashcheck.py <exe> <file>`로 확인합니다.

## 정리

```bash
python tools/bench/analyze.py
```
```bash
python tools/bench/export_dash.py
```

- **`analyze.py`**: `res/summary.json`(중앙값, 95%, 최대 메모리)을 만들고, 파일별로 세 뷰어를 나란히 놓은
  `res/sheets/*.png`를 만듭니다. 정확도는 이 시트를 눈으로 보고 판정합니다.
- **`export_dash.py`**: 비교 대시보드의 데이터 파일 `build/astrobench/dash/*.json`(`{rows, meta}`, 한국어)을 씁니다.
  - 정확도 판정(`C`)과 기능 비교(`F`)는 2026-12-12 측정의 시트를 보고 적은 것입니다.
  - 새로 잰 뒤에는 시트를 다시 보고 고칩니다.

캡처는 화면을 그대로 찍습니다. 뷰어 창이 가려지면 다른 창도 찍히므로, 시트를 공유하기 전에 확인합니다.

## 2026-12-12 결과 요약

- **측정 환경**
  - 기기: i9-14900HX, 메모리 96 GB, 3200×2000 화면, 60 Hz
  - Deneb: 그날의 작업 트리(커밋 전)
  - Tenmon: 20261023 릴리스
  - AstroViewer: 1.0.79
- **최종 화면까지 걸린 시간** (중앙값, 초)

| 파일 | Deneb | Tenmon | AstroViewer |
|---|---|---|---|
| light_001 1200×800 | 0.074 | 0.538 | 1.285 |
| 26 MP 흑백 | 0.315 | 0.532 | 2.19 |
| 26 MP 베이어 | 0.40 | 0.532 + 디베이어 0.09 | 2.19 (흑백 표시) |
| 61 MP f32 | 0.477 | 0.793 | 3.34 |
| 61 MP RGB f32 | 0.509 | 1.697 | 열지 못함 |

- **다음 이미지** (26 MP, 중앙값)
  - Deneb: 흑백 0.017초, 베이어 0.017초
    - 자동 스트레치 통계를 미리 읽을 때 계산하도록 고친 같은 날 19:14 빌드로 `nav`와 `burst`만 다시 잰 값입니다.
    - 고치기 전에는 흑백과 베이어 모두 0.034초였습니다. 그 결과는 `res/deneb_before_stretch_ahead`에 있습니다.
  - Tenmon: 흑백 0.021초, 베이어 0.140초
  - AstroViewer: 약 0.62초
- **베이어 시리즈를 넘길 때 최대 메모리**: Deneb 4.5 GB, Tenmon 1.1 GB
