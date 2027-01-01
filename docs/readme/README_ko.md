<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns PC 버전

**Windows에서 마우스와 키보드로 서부의 황야를 누비세요.**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | [Español](README_es.md) | [Français](README_fr.md) | [日本語](README_ja.md) | **[한국어](README_ko.md)** | [Português](README_pt.md) | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="Six-Guns 로딩 화면" width="49%"> <img src="../ride.jpg" alt="말을 타고 서부를 탐험하는 모습" width="49%">

</div>

> [!NOTE]
> [@sp00nznet](https://github.com/sp00nznet) 님과 **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)** 기여자 여러분께 특별히 감사드립니다. *Six-Guns*를 Windows로 이식할 때 여러분이 개발한 ARM64 변환기를 참고했습니다.

## ✨ 주요 기능

- 오프라인으로 플레이할 수 있습니다. 마우스 조준과 키보드 단축키를 지원하며 진행 상황은 PC에 저장됩니다.
- **오프라인 상점**에서 온라인 상점의 일반 기능을 모두 이용할 수 있습니다. 자원 팩 22종을 무료로 받고 VIP 활성화, 등급 상승, 기간 연장 등 모든 혜택을 누리세요.
- 최대 **4K 해상도와 60 FPS**로 렌더링합니다. 지원하는 그래픽 카드에서는 Intel XeSS 초해상도와 2배 프레임 생성을 켤 수 있습니다.
- **PBR** 셰이딩, **선형 HDR** 톤 매핑, **GTAO** 앰비언트 오클루전 및 접촉 그림자로 그래픽을 향상했습니다.
- 무설치 ZIP 파일에 그래픽 런타임이 포함되어 있어 별도의 개발 도구 없이 플레이할 수 있습니다.

<a name="requirements"></a>

## 💻 시스템 요구 사항

- Windows 10 또는 11(64비트), Direct3D 12를 지원하는 그래픽 카드, 쓰기 권한이 있는 폴더가 필요합니다.
- 정식으로 입수한 Android용 **Six-Guns 2.9.9a**를 직접 준비하세요. APK 파일 1개와 OBB 파일 2개가 모두 필요하며 다운로드에는 포함되어 있지 않습니다.

## 📦 설치 방법

**v1.3.0** · [Windows x64용 ZIP](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [소스에서 빌드](#build)

1. 쓰기 권한이 있는 폴더에 ZIP 파일 전체를 압축 해제하세요. DLL 파일은 `SixGuns-PC.exe`와 같은 폴더에 두세요.
2. 일치하는 ARM64 `libAndroid.so`가 포함된 호환 Six-Guns 2.9.9a `.apk` 파일을 `GameFiles` 폴더에 넣으세요. APK 서명과 전체 APK의 SHA-256 검사는 필요하지 않습니다.
3. 압축을 풀지 않은 **`.obb` 파일 2개**(`main.29431`, `patch.29523`)를 모두 `GameFiles`에 넣거나, OBB 데이터(직접 `.obb` 항목 또는 분할 OBB 파트)가 내장된 `.apk`를 사용하세요. 단일 `.apk` 안에 호환 2.9.9a APK와 OBB가 모두 들어 있으면 별도의 `.obb` 파일이 필요 없으며, OBB 내장 APK를 호환 단독 `.apk`와 함께 둘 수도 있습니다.
4. `SixGuns-PC.exe`를 실행하세요. 게임 파일은 그대로 두고 `.apk`/`.obb` 확장자를 유지하세요. `GameFiles` 아래의 여러 단계 하위 폴더, 다양한 언어의 폴더 이름, 서로 다른 위치를 자동으로 검색합니다(심볼릭 링크 및 정션 제외).

```text
SixGuns-PC.exe
GameFiles/
├── 앱/Six-Guns.apk
└── 데이터/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# 또는 OBB가 내장된 APK 사용 시(호환 2.9.9a APK도 내장된 경우 단독, 그렇지 않으면 함께 배치):
GameFiles/
└── 패키지/Six-Guns.apk
```

<details>
<summary>게임 파일 확인</summary>

실행 파일이 있는 폴더에서 PowerShell을 열고 아래 명령을 실행하세요. 종료 코드가 `0`이면 APK와 두 OBB(독립 또는 내장)가 모두 검사를 통과한 것입니다. `2`이면 APK에 일치하는 ARM64 `libAndroid.so`가 있는지와 두 OBB 해시가 일치하는지 확인하세요. APK 서명과 전체 APK SHA-256은 검사하지 않습니다.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| 파일 | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so` (APK 내부) | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 언어

게임은 선택한 언어를 기억하며 원래 글꼴을 사용합니다. 모든 언어에서 PC 버전에 추가된 **Display** 및 **Graphics** 메뉴와 키보드·마우스 조작 안내는 영어로 표시됩니다. 스토리와 퀘스트 텍스트는 선택한 언어로 표시됩니다.

## 💾 저장 데이터 및 설정

업데이트하기 전에 게임을 종료하고 실행 파일과 같은 폴더에 있는 `offline.sav`(진행 상황)와 `graphics.ini`(그래픽 설정)를 백업하세요. 로그는 `sessions` 폴더에 저장됩니다.

## 🎮 조작법

| 동작 | 키보드 및 마우스 |
| --- | --- |
| 이동 및 방향 조절 | WASD |
| 사격 / 조준 | 왼쪽 클릭 / 오른쪽 버튼 길게 누르기 |
| 재장전 / 폭탄 던지기 / 구르기 / 뒤돌기 / 발차기 | R / G / 스페이스바 / T / V |
| 다음 무기 / 이전 무기 | Q 또는 휠 아래로 / 휠 위로 |
| 조준하지 않을 때 카메라 거리 조절. 가변 배율 조준경은 휠만 돌려서 확대·축소 | Ctrl + 휠 |
| 안내가 표시될 때 상호작용 또는 엄폐·엄폐 해제 | E |
| 말 부르기, 타기 또는 내리기 / 전력 질주 / 감속 | F / Shift / S |
| 지도 / 일시 정지 또는 뒤로 / 상점 / 빠른 보급 | M / Esc / I / H |
| 일시적으로 마우스 포인터 해제 / 자동 고정 전환 | Alt 길게 누르기 / F9 |
| 창 크기 맞춤 / 테두리 없는 전체 화면 | F10 / F11 |

## 🖥️ 화면 및 그래픽

메인 메뉴의 톱니바퀴를 클릭한 뒤 **Display** 또는 **Graphics**를 선택하세요. **Restore Defaults**는 현재 페이지의 설정만 기본값으로 되돌립니다. **Apply**를 클릭하거나 Enter를 누르면 저장됩니다. Esc를 누르면 저장하지 않은 변경 사항이 취소됩니다.

기본 설정은 **1440p, 창 모드, 수직 동기화 켜짐, 60 FPS**입니다. 게임 로직은 초당 25회 갱신됩니다. 60 FPS에서는 지원되는 장면의 움직임을 보간합니다. 프레임 생성은 60 FPS에서만 사용할 수 있습니다. 업스케일링을 끈 상태에서는 **SMAA**와 이방성 필터링 **16배**가 기본으로 켜져 있습니다(FXAA 및 낮은 배율도 선택 가능). **Enhanced Shading**(`PBR + HDR`, 기본 켜짐)은 PBR 조명, 복원된 노멀 맵, FP16 HDR 톤 매핑을 적용하고, **Enhanced Shadows**(`On` / `Off`, 기본 켜짐)는 GTAO와 화면 공간 접촉 그림자를 활성화합니다.

<a name="build"></a>

## 🛠️ 소스에서 빌드

PowerShell 7, Visual Studio(MSVC x64 및 Windows용 C++ CMake 도구 포함), Windows SDK(`fxc.exe` 포함), CMake 3.26 이상, Ninja, Python 3.12를 설치하세요. [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2)의 압축을 `sdk/XeSS-SDK-3.0.2`에 풀고 게임 파일 3개를 저장소 루트의 `GameFiles` 폴더에 넣으세요. 저장소 루트에서 아래 명령을 실행하세요.

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

빌드 스크립트가 zlib를 다운로드해 검증한 다음 APK의 ARM64 라이브러리를 로컬에서 변환합니다. 첫 빌드에는 몇 분이 걸립니다. 경로는 `-XeSS`와 `-PythonExe`로 지정할 수 있습니다.

[변환기 테스트](../../tests)에는 게임 파일이 필요하지 않습니다. 저장소 루트에서 x64용 개발자 PowerShell을 열고 `python -m unittest discover -s tests`를 실행하세요.

## 🧩 호환성

ARM64 변환기가 산술 연산의 경계값을 더 정확하게 처리하고 더 많은 분기 대상 주소를 검사합니다.

이 버전은 2.9.9a만 지원합니다. 상점 이용 내역은 로컬 저장 데이터에만 반영됩니다. 온라인 서비스는 이용할 수 없습니다. 모든 임무와 그래픽 카드에서 테스트를 마친 것은 아닙니다.

## ⚖️ 라이선스

[MIT](../../LICENSE) 라이선스는 이 프로젝트에서 직접 작성한 호환성 계층 코드에만 적용됩니다. 게임, 원본 및 변환된 게임 코드, 아트워크, 명칭이나 글꼴에 대한 권리를 부여하지 않습니다. 자세한 내용은 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)를 참조하세요. 이 프로젝트는 Gameloft와 무관한 비공식 프로젝트입니다.
