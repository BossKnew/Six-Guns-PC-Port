<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# 六發左輪（Six-Guns）PC 版

**在 Windows 上用滑鼠和鍵盤馳騁西部荒野。**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | [Español](README_es.md) | [Français](README_fr.md) | [日本語](README_ja.md) | [한국어](README_ko.md) | [Português](README_pt.md) | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | **[繁體中文](README_zh-Hant.md)**

<img src="../startup.jpg" alt="六發左輪載入畫面" width="49%"> <img src="../ride.jpg" alt="騎馬探索西部荒野" width="49%">

</div>

> [!NOTE]
> 特別感謝 [@sp00nznet](https://github.com/sp00nznet) 和 **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)** 的所有貢獻者。我們在將《六發左輪》移植到 Windows 的過程中，參考了他們的 ARM64 轉譯器。

## ✨ 主要特色

- 支援離線遊玩、滑鼠瞄準、鍵盤快速鍵和本機存檔。
- **離線商店完整保留了線上商店的常用功能**。22 種資源包都能免費領取，也可以啟用 VIP 資格、提升等級及續期。
- 最高支援 **4K 解析度、60 FPS**。使用相容的顯示卡即可開啟 Intel XeSS 超解析度和 2 倍畫格生成。
- 透過 **PBR** 材質光照、**線性 HDR** 色調映射、**GTAO** 環境光遮蔽與接觸陰影全面強化畫面表現。
- 免安裝版 ZIP 已內含必要的圖形函式庫，玩家無須安裝開發工具。

<a name="requirements"></a>

## 💻 系統需求

- Windows 10 或 11（64 位元）、支援 Direct3D 12 的顯示卡，以及具有寫入權限的資料夾。
- 請自備合法取得的 Android 版 **Six-Guns 2.9.9a**。遊戲需要一個 APK 和兩個 OBB 檔案，下載的 ZIP 不含這些檔案。

## 📦 安裝方式

**v1.3.0** · [Windows x64 免安裝版](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [從原始碼建置](#build)

1. 將 ZIP 完整解壓縮到具有寫入權限的資料夾。請將 DLL 檔案和 `SixGuns-PC.exe` 放在同一個資料夾。
2. 將任意相容的 Six-Guns 2.9.9a `.apk`（內含相符的 ARM64 `libAndroid.so`）放入 `GameFiles` 資料夾。不再要求 APK 簽章與整包 SHA-256 驗證。
3. 將 **main（`main.29431`）和 patch（`patch.29523`）兩個完整的 `.obb` 檔案** 放入 `GameFiles`——或直接使用內嵌 OBB 資料（完整 `.obb` 或分卷）的 `.apk`。若單一 `.apk` 已同時內嵌相容的 2.9.9a APK 與 OBB，無需額外放入 `.obb`；也可將含內嵌 OBB 的 `.apk` 與獨立的相容 `.apk` 搭配使用。
4. 按兩下 `SixGuns-PC.exe` 啟動遊戲。請保留檔案原位及 `.apk`/`.obb` 副檔名。程式會自動遞迴搜尋 `GameFiles` 下的所有子資料夾，支援多層巢狀、非英文路徑與分開存放（不支援符號連結或目錄聯結）。

```text
SixGuns-PC.exe
GameFiles/
├── 安裝檔/Six-Guns.apk
└── 資料檔/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# 或使用內嵌 OBB 的 APK（若同時內嵌相容 2.9.9a APK 則只需單檔，否則搭配相容 APK 使用）：
GameFiles/
└── 整合包/Six-Guns.apk
```

<details>
<summary>驗證遊戲檔案</summary>

在執行檔所在的資料夾開啟 PowerShell，執行以下命令。傳回 `0` 表示 APK 與兩個 OBB（獨立或內嵌）都通過驗證。若傳回 `2`，請核對 APK 內是否含相符的 ARM64 `libAndroid.so` 及兩個 OBB 的雜湊值。不再檢查 APK 簽章與整包 SHA-256。

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| 檔案 | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so`（APK 內） | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 語言

遊戲會記住所選語言並使用原版字型。所有語言下，PC 版新增的 **Display**（顯示）和 **Graphics**（圖形）選單以及鍵盤與滑鼠操作提示都以英文顯示。劇情、任務和對話仍使用所選語言。

## 💾 存檔與設定

更新前請先關閉遊戲，備份與執行檔放在同一個資料夾的 `offline.sav`（遊戲進度）和 `graphics.ini`（畫面設定）。執行記錄儲存在 `sessions` 資料夾。

## 🎮 鍵盤與滑鼠操作

| 動作 | 按鍵 |
| --- | --- |
| 移動、控制坐騎方向 | WASD |
| 射擊 / 瞄準 | 按滑鼠左鍵 / 按住滑鼠右鍵 |
| 裝填彈藥 / 投擲炸彈 / 翻滾 / 轉身 / 踢擊 | R / G / 空白鍵 / T / V |
| 下一把 / 上一把武器 | Q 或向下捲動滾輪 / 向上捲動滾輪 |
| 未瞄準時調整鏡頭距離。使用可變倍率瞄準鏡時，直接捲動滾輪即可調整倍率 | Ctrl + 滾輪 |
| 出現提示時互動或進出掩體 | E |
| 呼叫坐騎、上馬或下馬 / 加速 / 減速 | F / Shift / S |
| 地圖 / 暫停或返回 / 商店 / 快速補給 | M / Esc / I / H |
| 按住以暫時釋放游標 / 切換自動鎖定游標 | Alt / F9 |
| 調整視窗大小 / 無邊框全螢幕 | F10 / F11 |

## 🖥️ 顯示與圖形

按一下主選單的齒輪，選擇 **Display**（顯示）或 **Graphics**（圖形）。**Restore Defaults**（還原預設值）只會重設目前頁面的設定。按一下 **Apply**（套用）或按 Enter 儲存，按 Esc 則會捨棄尚未儲存的變更。

預設為 **1440p、視窗模式、開啟垂直同步、60 FPS**。遊戲邏輯每秒更新 25 次。60 FPS 模式會在支援的場景中進行動作插值。使用畫格生成功能前，請先設為 60 FPS。關閉超解析度時，預設開啟 **SMAA** 反鋸齒與 **16 倍**非等向性過濾（也可切換為 FXAA 或較低倍率）。**Enhanced Shading**（`PBR + HDR`，預設開啟）啟用微表面 PBR 光照、還原角色／武器法線貼圖與 FP16 HDR 色調映射；**Enhanced Shadows**（`On` / `Off`，預設開啟）啟用 GTAO 環境光遮蔽與螢幕空間接觸陰影。

<a name="build"></a>

## 🛠️ 從原始碼建置

安裝 PowerShell 7、Visual Studio（含 MSVC x64 和適用於 Windows 的 C++ CMake 工具）、包含 `fxc.exe` 的 Windows SDK、CMake 3.26 或更新版本、Ninja 和 Python 3.12。將 [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) 解壓縮到 `sdk/XeSS-SDK-3.0.2`，將三個遊戲檔案放入存放庫根目錄下的 `GameFiles` 資料夾，然後在根目錄執行以下命令。

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

建置指令碼會下載並驗證 zlib，接著在本機轉譯你提供的 APK 中的 ARM64 函式庫。首次建置需要幾分鐘。可用 `-XeSS` 和 `-PythonExe` 指定路徑。

執行[轉譯器測試](../../tests)無須遊戲檔案。在存放庫根目錄開啟 x64 開發人員 PowerShell，執行 `python -m unittest discover -s tests` 即可。

## 🧩 相容性

ARM64 轉譯器能更準確地處理算術運算的邊界情況，並檢查更多分支目標。

本移植版僅支援 2.9.9a。商店操作只會影響本機存檔，無法使用線上服務。目前尚未測試所有任務與顯示卡的組合。

## ⚖️ 授權條款

[MIT](../../LICENSE) 授權條款僅適用於本專案原創的相容層程式碼，不授予遊戲本體、原始或轉譯後的遊戲程式碼、美術素材、名稱或字型的任何權利。第三方授權條款請參閱 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)。本專案為非官方移植，與 Gameloft 無關。
