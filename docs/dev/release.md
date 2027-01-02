# 릴리스 절차

`build/release`의 결과물을 GitHub에 올릴 때의 순서. **오탐 확인(3, 6)은 건너뛰지 않는다.**

1. **버전**: `CMakeLists.txt`, `cmake/msix.cmake`, `installer/setup.rc`, `res/deneb.rc`, `vcpkg.json`. README는 설치 파일에 들어가므로 마지막
   빌드 전에 고친다.
2. **빌드**: `build.cmd portable`과 `build.cmd arm64 portable`(1.8.10부터 ARM64도 함께 낸다). 설치 파일과 포터블 zip이 각각
   `build\release`와 `build\release-arm64`에 생긴다. 올리기 전에 `arm64` 브랜치로 push해 GitHub의 ARM64 서버 시험을 통과시킨다. 배포 DLL을 지난 릴리스의 zip과 비교한다.
3. **오탐 확인, 올리기 전**: 아래 명령이 `all let through`로 끝나야 한다. `STOPPED`가 있으면 올리지 않는다. Defender의 클라우드는
   처음 보는 파일을 일단 통과시키고 몇 분 뒤에 판정하므로 5분 간격으로 두 번 검사한다. 지금까지의 판정은 7분, 12분, 13분째에
   나왔으므로 두 번으로는 놓칠 수 있다. 올린 뒤의 검사(6)로 다시 확인하고, 더 오래 보려면 `-Minutes 20`을 붙인다.

   ```
   powershell -ExecutionPolicy Bypass -File tools\avcheck.ps1
   ```

4. **설치 시험**: 설치, 덮어 설치, 제거.
5. **올리기**: 커밋, 태그 `vX.Y.Z`, 릴리스 노트(영어, 한국어), 설치 파일과 포터블 zip(x64와 ARM64, 모두 네 개). 올라간 파일의 SHA-256을 빌드한 것과 비교한다.
6. **오탐 확인, 올린 뒤**: 몇 시간 뒤와 다음 날 3의 명령에 `-Minutes 0`을 붙여 다시 돌린다. 다른 백신의 결과는
   VirusTotal에서 SHA-256으로 찾아본다(설치 파일과 `Uninstall.exe` 둘 다).
7. winget: 새 버전마다 PR 하나. Microsoft Store: `build.cmd msix`.

## 막혔을 때

1. 어느 파일인지 찾는다. `avcheck.ps1`이 설치 파일과 그 안의 프로그램을 따로 검사한다.
2. 오염이 아닌지 확인한다. 태그의 소스로 다시 빌드해 `.text`, `.data`, `.pdata` 섹션이 같은지 본다.
3. Microsoft에 오탐으로 신고한다: https://www.microsoft.com/wdsi/filesubmission (Software developer, *Incorrectly detected as malware*).
   같은 소스를 다시 빌드하는 것은 소용없다. 처음에는 통과하지만 몇 분 뒤에 다시 막힌다.
4. 올라간 파일을 바꿀 때 포터블 zip은 그대로 둔다. winget 매니페스트에 zip의 SHA-256이 적혀 있어, 바꾸면 winget 설치가 실패한다.

## 1.8.1 설치 파일이 막힌 일 (2026-12-31)

11:19에 올린 `DenebSetup-1.8.1.exe`를 16:52에 다른 PC의 Defender가 Chrome에서 받는 도중 막았다(`Trojan:Win32/Wacatac.B!ml`, `!ml`은
기계학습의 추정). 이 PC에서 재현한 결과:

| 파일 | 직접 검사(MpCmdRun) | 다운로드 검사(`IAttachmentExecute::Save`) |
|---|---|---|
| `DenebSetup-1.8.1.exe` | 통과 | **막힘** |
| 내용 없는 설치 프로그램(= 안에 든 `Uninstall.exe`, 427 KB) | 통과 | **막힘** |
| 1.8.1 포터블 zip, `Deneb.exe`, DLL, `deneb_config.exe` | 통과 | 통과 |
| 1.8.0 설치 파일과 zip, 1.7.19 설치 파일, 1.7.13~1.8.0의 `Uninstall.exe` | 통과 | 통과 |
| 1.8.1의 설치 프로그램을 같은 소스로 다시 빌드한 것 | - | 처음과 3분 뒤 통과, 7분 뒤 **막힘** |
| 1.8.0의 소스를 다시 빌드한 것(버전 정보만 1.8.1로 바꾼 것도) | - | 계속 통과 |

- 직접 검사만으로는 알 수 없었다. 2026-12-22에 재현하지 못한 것도 직접 검사만 했기 때문일 수 있다.
- 올라간 파일과 다시 빌드한 것의 `.text`, `.data`, `.pdata`, `.reloc`은 같았다. 오염된 것이 아니다.
- 판정은 1.8.1 설치 프로그램의 코드 모양에 좁게 붙어 있다. 한 군데만 바꾼 빌드 여섯 가지(`RegGetValueW`를 안 쓰기, 선택을 레지스트리에
  안 적기, 제거 부분을 나누기, CFG 켜기, CFG와 CET 켜기, 따로 된 제거 프로그램)가 모두 8분 넘게 통과했다. 어떤 특징이 의심을
  샀는지는 알 수 없고, 다음 버전의 코드가 우연히 또 걸릴 수도 있다. 그래서 릴리스마다 확인한다.
- 고친 것: `Uninstall.exe`는 설치 프로그램에서 내용만 뺀 것이라 자기를 `DenebSetup.exe`라고 적고, 쓰지 않는 압축 풀기 코드를 담고 있었다.
  제거만 하는 따로 된 프로그램(`installer/uninstall.cpp`, 함께 쓰는 부분은 `common.h`)으로 나누고, 둘 다 Control Flow Guard와 CET를 켰다.

## 1.8.3을 올리기 전에 막힌 일 (2026-12-31)

`deneb_config.exe`가 0, 4, 9분에는 통과하고 12분째 다운로드 검사에서 같은 이름(`Wacatac.B!ml`)으로 막혔다. 올리기 전이라 받은 사람은 없다.

- 소스로 다시 빌드한 것과 `.text`, `.data`, `.pdata`, `.rsrc`, `.reloc`이 같았다. 오염된 것이 아니다.
- 1.8.1의 `deneb_config.exe`는 통과했다. 그 뒤로 바뀐 것은 설정 두 가지와 설명 글이다.
- 고친 것: 설치 프로그램처럼 Control Flow Guard와 CET를 켰다.
- 검사 마지막 회에야 걸렸으므로 `avcheck.ps1`의 기본 시간을 12분에서 20분으로 늘렸다.

## 1.8.4를 올리기 전에 막힌 일 (2027-01-01)

`deneb_config.exe`가 0, 4, 9분에는 통과하고 13분째 다운로드 검사에서 또 같은 이름으로 막혔다. CFG와 CET를 켠 상태였다.

- 소스로 다시 빌드한 것과 디버그 정보(`.rdata` 안의 PDB 경로와 식별자)만 달랐다. 오염된 것이 아니다.
- 판정이 나면 같은 파일이 어디에 있든 열리지 않는다. 그 전에 설치해 본 PC의 설정 프로그램도 함께 막혔다. 시험 설치는 검사 뒤에 한다.
- 고친 것: 설치 프로그램과 `Uninstall.exe`처럼 `/GL`과 `/LTCG` 없이 빌드한다. 20분 내내 통과했다.
- 코드 서명이 없는 한 다음 버전이 또 걸릴 수 있다.
