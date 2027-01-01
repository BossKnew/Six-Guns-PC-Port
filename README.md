<div align="center">

<img src="docs/icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns for PC

**Ride across the Wild West on Windows with a mouse and keyboard.**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](LICENSE)

**[English](README.md)** | [Deutsch](docs/readme/README_de.md) | [Español](docs/readme/README_es.md) | [Français](docs/readme/README_fr.md) | [日本語](docs/readme/README_ja.md) | [한국어](docs/readme/README_ko.md) | [Português](docs/readme/README_pt.md) | [Русский](docs/readme/README_ru.md) | [简体中文](docs/readme/README_zh-Hans.md) | [繁體中文](docs/readme/README_zh-Hant.md)

<img src="docs/startup.jpg" alt="Six-Guns loading screen" width="49%"> <img src="docs/ride.jpg" alt="Riding on horseback" width="49%">

</div>

> [!NOTE]
> Special thanks to [@sp00nznet](https://github.com/sp00nznet) and the **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)** contributors. We drew on their ARM64 translator when porting *Six-Guns* to Windows.

## ✨ Highlights

- Play offline with mouse aiming, keyboard shortcuts and a local save.
- The **offline shop** offers all the standard features of the online shop. Get all 22 resource packs for free and enjoy full VIP benefits, including activation, upgrades, and renewals.
- Render at up to **4K and 60 FPS**. On supported GPUs, enable Intel XeSS Super Resolution and 2× frame generation.
- Enhanced visuals with **PBR** shading, **linear HDR** tone mapping, **GTAO** ambient occlusion, and contact shadows.
- The portable ZIP includes the graphics runtimes. Players need no development tools.

<a name="requirements"></a>

## 💻 System requirements

- Windows 10 or 11 (x64), a Direct3D 12 GPU and a writable folder.
- Your own authorized Android copy of **Six-Guns 2.9.9a**. The APK and both OBB files are required and are excluded from the download.

## 📦 Installation

**v1.3.0** · [Windows x64 ZIP](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [Build from source](#build)

1. Extract the entire ZIP into a writable folder. Keep the DLLs beside `SixGuns-PC.exe`.
2. Put any compatible Six-Guns 2.9.9a `.apk` (containing the matching ARM64 `libAndroid.so`) under `GameFiles`. APK signature and whole-APK SHA-256 checks are not required.
3. Put **both** `.obb` files (`main.29431` and `patch.29523`, intact) under `GameFiles`—or use an `.apk` that embeds the OBB data (direct `.obb` entries or split OBB parts). If a single `.apk` embeds both a compatible 2.9.9a APK and the OBBs, no separate `.obb` files are needed; an APK with embedded OBBs can also be paired with a compatible standalone `.apk`.
4. Run `SixGuns-PC.exe`. Keep the game files in place. Subfolders under `GameFiles` can be nested, have non-English names or differ between files. Keep the `.apk`/`.obb` extensions (do not use symlinks or junctions).

```text
SixGuns-PC.exe
GameFiles/
├── Android/Six-Guns.apk
└── Data/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# Or with an APK that embeds the OBB data (alone if it also embeds a compatible 2.9.9a APK, or paired with one):
GameFiles/
└── Bundle/Six-Guns.apk
```

<details>
<summary>Verify your files</summary>

Run this in PowerShell beside the EXE. Exit code `0` means the APK and both OBBs (standalone or embedded) passed. For `2`, check that the APK contains the matching ARM64 `libAndroid.so` and both OBB hashes match. Whole-APK SHA-256 and APK signatures are not checked.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| File | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so` (inside APK) | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Languages

The game remembers your language and uses its original fonts. For all languages, the PC port uses English for the **Display** and **Graphics** menus and any keyboard and mouse prompts it adds. Story and quest text stays in your chosen language.

## 💾 Saves and settings

Close the game and back up `offline.sav` (progress) and `graphics.ini` (video settings) beside the EXE before updating. Logs are in `sessions`.

## 🎮 Controls

| Action | Keyboard and mouse |
| --- | --- |
| Move and steer | WASD |
| Fire / aim | Left click / Hold right click |
| Reload / throw bomb / roll / turn around / kick | R / G / Space / T / V |
| Next / previous weapon | Q or wheel down / Wheel up |
| Camera distance outside aim. Use the wheel alone to zoom with a variable scope | Ctrl + wheel |
| Interact or use cover at the prompt | E |
| Call, mount or dismount / gallop / slow down | F / Shift / S |
| Map / pause or back / shop / quick supplies | M / Esc / I / H |
| Hold to release pointer / toggle capture | Alt / F9 |
| Fit window / borderless fullscreen | F10 / F11 |

## 🖥️ Display and graphics

Click the gear in the main menu and choose **Display** or **Graphics**. **Restore Defaults** resets only the current page. Click **Apply** or press Enter to save. Esc discards unsaved changes.

The default is **1440p, windowed, VSync on, 60 FPS**. The simulation runs at 25 Hz. At 60 FPS, supported scenes interpolate motion. Frame generation requires 60 FPS. With upscaling off, **SMAA** and **16×** anisotropic filtering are enabled by default (FXAA and lower filtering levels are also available). **Enhanced Shading** (`PBR + HDR`, on by default) enables microfacet PBR lighting, restored character/weapon normal maps, and an FP16 HDR Filmic tone-mapping pipeline; **Enhanced Shadows** (`On` / `Off`, on by default) enables GTAO and screen-space contact shadows.

<a name="build"></a>

## 🛠️ Build from source

Install PowerShell 7, Visual Studio with MSVC x64 and C++ CMake tools for Windows, the Windows SDK with `fxc.exe`, CMake 3.26+, Ninja and Python 3.12. Extract [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) to `sdk/XeSS-SDK-3.0.2`. Place the three files in `GameFiles` at the repository root.

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

The build downloads and verifies zlib and translates the ARM64 library from your APK locally. The first build takes several minutes. Use `-XeSS` or `-PythonExe` for custom paths.

To run the [translator tests](tests) without game files, open an x64 Developer PowerShell at the repository root and run `python -m unittest discover -s tests`.

## 🧩 Compatibility

The ARM64 translator now handles arithmetic edge cases more accurately and checks more branch targets.

This port targets 2.9.9a. Store changes affect the local save only. Online services are unavailable. Testing has not covered every mission or GPU.

## ⚖️ License

The [MIT](LICENSE) license covers only this project's original compatibility code. It grants no rights to the game, original or translated game code, artwork, names or fonts. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). This unofficial project is independent of Gameloft.
