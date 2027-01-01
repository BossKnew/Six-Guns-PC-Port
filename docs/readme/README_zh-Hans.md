<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# 六发左轮（Six-Guns）PC 版

**在 Windows 上用键鼠驰骋西部荒野。**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | [Español](README_es.md) | [Français](README_fr.md) | [日本語](README_ja.md) | [한국어](README_ko.md) | [Português](README_pt.md) | [Русский](README_ru.md) | **[简体中文](README_zh-Hans.md)** | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="六发左轮加载画面" width="49%"> <img src="../ride.jpg" alt="骑马探索西部荒野" width="49%">

</div>

> [!NOTE]
> 特别感谢 [@sp00nznet](https://github.com/sp00nznet) 和 **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)** 的所有贡献者。我们在将《六发左轮》移植到 Windows 的过程中，参考了他们的 ARM64 转译器。

## ✨ 主要特色

- 支持离线游玩、鼠标瞄准、键盘快捷键和本地存档。
- **离线商店完整保留了在线商店的常规功能**。全部 22 种资源包均可免费领取，支持 VIP 激活、升级和续期。
- 最高支持 **4K、60 FPS** 渲染。兼容的显卡可开启 Intel XeSS 超分辨率和 2 倍帧生成。
- 通过 **PBR** 材质光照、**线性 HDR** 色调映射、**GTAO** 环境光遮蔽与接触阴影全面增强画面表现。
- 便携版已包含图形运行库，玩家无需安装开发工具。

<a name="requirements"></a>

## 💻 系统要求

- Windows 10 或 11（64 位）、支持 Direct3D 12 的显卡和可写入的游戏目录。
- 请自备合法取得的 Android 版 **Six-Guns 2.9.9a**。必须同时具备一个 APK 和两个 OBB，下载包不含这些文件。

## 📦 安装方法

**v1.3.0** · [Windows x64 便携版](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [从源码构建](#build)

1. 将 ZIP 完整解压到可写目录。请保留 `SixGuns-PC.exe` 同目录下的 DLL。
2. 把任意兼容的 Six-Guns 2.9.9a `.apk`（内含匹配的 ARM64 `libAndroid.so`）放进 `GameFiles` 文件夹。不再要求 APK 签名和整包 SHA-256 校验。
3. 将 **main（`main.29431`）和 patch（`patch.29523`）两个完整的 `.obb` 文件** 放入 `GameFiles`——或直接使用内嵌 OBB 数据（完整 `.obb` 或分卷）的 `.apk`。若单个 `.apk` 已同时内嵌兼容的 2.9.9a APK 与 OBB，则无需额外放入 `.obb`；也可将含内嵌 OBB 的 `.apk` 与独立的兼容 `.apk` 搭配使用。
4. 双击 `SixGuns-PC.exe`。请保留文件原位及 `.apk`/`.obb` 扩展名。程序会自动递归搜索 `GameFiles` 下的所有子目录，支持多层嵌套、非英文路径和分开放置（不支持符号链接或目录联接）。

```text
SixGuns-PC.exe
GameFiles/
├── 安装包/Six-Guns.apk
└── 数据包/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# 或使用内嵌 OBB 的 APK（若同时内嵌兼容 2.9.9a APK 则只需单文件，否则搭配兼容 APK 使用）：
GameFiles/
└── 整合包/Six-Guns.apk
```

<details>
<summary>校验游戏文件</summary>

在 EXE 所在目录打开 PowerShell，运行下面的命令。返回 `0` 表示 APK 和两个 OBB（独立或内嵌）均通过校验；返回 `2` 时请核对 APK 内是否含匹配的 ARM64 `libAndroid.so` 及两个 OBB 的哈希。不再校验 APK 签名与整包 SHA-256。

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| 文件 | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so`（APK 内） | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 语言

游戏会记住所选语言并使用原版字库。所有语言下，PC 版新增的 **Display**（显示）和 **Graphics**（图形）菜单以及键鼠操作提示均以英文显示。剧情、任务和对白仍使用所选语言。

## 💾 存档与设置

更新前请先关闭游戏，备份 EXE 旁的 `offline.sav`（游戏进度）和 `graphics.ini`（画面设置）。运行日志保存在 `sessions`。

## 🎮 键鼠操作

| 动作 | 按键 |
| --- | --- |
| 移动、控制坐骑方向 | WASD |
| 射击 / 瞄准 | 左键 / 按住右键 |
| 装弹 / 投弹 / 翻滚 / 转身 / 近身踢击 | R / G / Space / T / V |
| 下一把 / 上一把武器 | Q 或滚轮向下 / 滚轮向上 |
| 非瞄准时调整镜头距离。使用可变倍瞄准镜时直接滚动滚轮调节倍率 | Ctrl + 滚轮 |
| 出现提示时互动或进出掩体 | E |
| 召马、上马或下马 / 加速 / 减速 | F / Shift / S |
| 地图 / 暂停或返回 / 商店 / 快捷补给 | M / Esc / I / H |
| 按住释放鼠标 / 切换自动捕获 | Alt / F9 |
| 调整窗口大小 / 无边框全屏 | F10 / F11 |

## 🖥️ 显示与图形

点击主菜单的齿轮，选择 **Display**（显示）或 **Graphics**（图形）。**Restore Defaults**（恢复默认）只重置当前页的设置。点击 **Apply**（应用）或按 Enter 保存，按 Esc 放弃未保存的修改。

默认使用 **1440p、窗口模式、垂直同步开启、60 FPS**。游戏逻辑每秒更新 25 次，60 FPS 模式会在支持的场景中进行动作插值。帧生成要求先设为 60 FPS。关闭超分辨率时，默认开启 **SMAA** 抗锯齿与 **16 倍**各向异性过滤（也可切换为 FXAA 或较低倍率）。**Enhanced Shading**（`PBR + HDR`，默认开启）启用微表面 PBR 光照、恢复角色/武器法线贴图与 FP16 HDR 电影级色调映射；**Enhanced Shadows**（`On` / `Off`，默认开启）启用 GTAO 环境光遮蔽与屏幕空间接触阴影。

<a name="build"></a>

## 🛠️ 从源码构建

安装 PowerShell 7、Visual Studio（含 MSVC x64 和用于 Windows 的 C++ CMake 工具）、带 `fxc.exe` 的 Windows SDK、CMake 3.26 或更高版本、Ninja 和 Python 3.12。将 [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) 解压到 `sdk/XeSS-SDK-3.0.2`，将三个游戏文件放到仓库根目录下的 `GameFiles`，然后在根目录运行以下命令。

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

构建脚本会下载并校验 zlib，在本地转换你提供的 APK 中的 ARM64 库。首次编译需要几分钟。可用 `-XeSS` 和 `-PythonExe` 指定路径。

运行[转译器测试](../../tests)无需游戏文件。在仓库根目录打开 x64 开发人员 PowerShell，执行 `python -m unittest discover -s tests` 即可。

## 🧩 兼容性

ARM64 转译器能更准确地处理算术运算的边界情况，并检查更多分支目标。

仅适配 2.9.9a。商店操作只影响本地存档，在线服务不可用。尚未验证所有任务和显卡组合。

## ⚖️ 许可

[MIT](../../LICENSE) 许可仅适用于本项目原创的兼容层代码，不授予游戏本体、原始或转换后的游戏代码、美术、名称或字体的任何权利。第三方许可见 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)。本项目为非官方移植，与 Gameloft 无关联。
