<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns PC 版

**Windows でマウスとキーボードを使い、西部の荒野を駆け抜けよう。**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | [Español](README_es.md) | [Français](README_fr.md) | **[日本語](README_ja.md)** | [한국어](README_ko.md) | [Português](README_pt.md) | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="Six-Guns のロード画面" width="49%"> <img src="../ride.jpg" alt="馬に乗って荒野を探索" width="49%">

</div>

> [!NOTE]
> [@sp00nznet](https://github.com/sp00nznet) 氏と **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)** のコントリビューターの皆様に心より感謝します。『Six-Guns』を Windows に移植するにあたり、皆様が開発した ARM64 変換ツールを参考にしました。

## ✨ 主な機能

- マウスでの照準操作、キーボードショートカット、ローカルセーブに対応。オフラインで遊べます。
- **オフラインショップ**では、オンラインショップの通常機能をすべて利用できます。全 22 種類の資源パックを無料で入手でき、VIP の有効化、ランクアップ、期間延長にも対応しています。
- 最大 **4K・60 FPS** で描画。対応 GPU では Intel XeSS 超解像と 2 倍のフレーム生成を利用できます。
- **PBR** シェーディング、**リニア HDR** トーンマッピング、**GTAO** アンビエントオクルージョン、コンタクトシャドウで画質を強化。
- ポータブル版にはグラフィックス用ランタイムが付属します。プレイに開発ツールは不要です。

<a name="requirements"></a>

## 💻 必要環境

- Windows 10 または 11（64 ビット）、Direct3D 12 対応 GPU、書き込み可能なフォルダー。
- 正規に入手した Android 版 **Six-Guns 2.9.9a**。必要な APK 1 個と OBB 2 個は ZIP に含まれません。

## 📦 インストール

**v1.3.0** · [Windows x64 版 ZIP](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [ソースからビルド](#build)

1. ZIP 全体を書き込み可能なフォルダーに展開します。DLL は `SixGuns-PC.exe` と同じ場所に置いてください。
2. 一致する ARM64 版 `libAndroid.so` を含む、互換性のある Six-Guns 2.9.9a の `.apk` を `GameFiles` に入れます。APK の署名や APK 全体の SHA-256 検証は不要です。
3. **main（`main.29431`）と patch（`patch.29523`）の両方の `.obb`**（未展開）を `GameFiles` に入れるか、OBB データ（直接の `.obb` または分割 OBB）を内蔵した `.apk` を使用してください。1 つの `.apk` に互換性のある 2.9.9a APK と OBB が両方含まれている場合、別途 `.obb` は不要です。OBB 内蔵 APK を互換性のある単体 `.apk` と組み合わせて置くこともできます。
4. `SixGuns-PC.exe` を起動します。`GameFiles` 内の複数階層や日本語名・別々のサブフォルダーも自動検索します。拡張子（`.apk`/`.obb`）は維持し、ファイルはそのまま残してください（シンボリックリンクやジャンクションは不可）。

```text
SixGuns-PC.exe
GameFiles/
├── アプリ/Six-Guns.apk
└── データ/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# または OBB を内蔵した APK を使用する場合（互換 2.9.9a APK も内蔵なら単体で可、そうでなければ併用）:
GameFiles/
└── パッケージ/Six-Guns.apk
```

<details>
<summary>ファイルの確認</summary>

EXE のあるフォルダーで以下の PowerShell コマンドを実行します。`0` なら APK と両方の OBB（単体または内蔵）が正常です。`2` の場合は APK 内の ARM64 版 `libAndroid.so` と両方の OBB ハッシュを確認してください。APK 全体の SHA-256 と署名は検証しません。

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| ファイル | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so`（APK 内） | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 言語

ゲームは選択した言語を記憶し、オリジナルのフォントを使用します。すべての言語で、PC 版で追加された **Display** と **Graphics** のメニューやキーボードとマウスの操作ガイドは英語で表示されます。ストーリーやクエストの文章は選択した言語のままです。

## 💾 セーブデータと設定

更新前にゲームを終了し、EXE と同じ場所にある `offline.sav`（進行状況）と `graphics.ini`（画面設定）をバックアップしてください。ログは `sessions` に保存されます。

## 🎮 操作方法

| アクション | キーボードとマウス |
| --- | --- |
| 移動・馬の方向転換 | WASD |
| 射撃 / 照準 | 左クリック / 右長押し |
| リロード / 爆弾を投げる / 回避 / 振り向く / キック | R / G / Space / T / V |
| 次の武器 / 前の武器 | Q またはホイール下 / ホイール上 |
| 照準を合わせていないときにカメラの距離を変更。可変倍率スコープのズームはホイールのみ | Ctrl + ホイール |
| アイコン表示時に調べる・遮蔽物に隠れる | E |
| 馬を呼ぶ・乗る・降りる / 加速 / 減速 | F / Shift / S |
| マップ / 一時停止・戻る / ショップ / アイテムのクイック使用 | M / Esc / I / H |
| 押している間カーソルを解放 / 自動キャプチャ切り替え | Alt / F9 |
| ウィンドウサイズ調整 / ボーダーレス全画面 | F10 / F11 |

## 🖥️ 画面とグラフィックス

メインメニューの歯車から **Display** または **Graphics** を開きます。**Restore Defaults** で現在のページだけを初期設定に戻せます。**Apply** または Enter で保存し、Esc で未保存の変更を破棄します。

初期設定は **1440p、ウィンドウ表示、垂直同期オン、60 FPS** です。ゲーム内部の更新は 25 Hz で、60 FPS では対応シーンの動きを補間します。フレーム生成には 60 FPS の設定が必要です。超解像がオフの場合、初期設定では **SMAA** と異方性フィルタリング **16 倍**が有効です（FXAA や低倍率も選べます）。**Enhanced Shading**（`PBR + HDR`、初期設定オン）は PBR ライティング、法線マップの復元、FP16 HDR トーンマッピングを有効にし、**Enhanced Shadows**（`On` / `Off`、初期設定オン）は GTAO とスクリーンスペース接地影を有効にします。

<a name="build"></a>

## 🛠️ ソースからのビルド

PowerShell 7、MSVC x64 と Windows 用 C++ CMake ツールを含む Visual Studio、`fxc.exe` を含む Windows SDK、CMake 3.26 以降、Ninja、Python 3.12 をインストールします。[XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) を `sdk/XeSS-SDK-3.0.2` に展開し、ゲームの 3 ファイルをリポジトリ直下の `GameFiles` に入れます。

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

ビルド時に zlib をダウンロードして検証し、APK 内の ARM64 ライブラリをローカルで変換します。初回は数分かかります。パスの指定には `-XeSS` と `-PythonExe` を使えます。

ゲームファイルなしで[変換ツールのテスト](../../tests)を実行するには、リポジトリのルートで x64 用の Developer PowerShell を開き、`python -m unittest discover -s tests` を実行します。

## 🧩 互換性

ARM64 変換ツールでは、算術演算の境界値の扱いを修正し、分岐先の検証範囲を広げました。

2.9.9a のみ対応します。ショップの操作はローカルセーブにのみ反映されます。オンラインサービスは利用できません。すべてのミッションや GPU での動作は未確認です。

## ⚖️ ライセンス

[MIT](../../LICENSE) ライセンスの対象は独自に作成した互換レイヤーのコードのみです。ゲーム本体、変換前後のゲームコード、アートワーク、名称、フォントの権利は付与されません。詳細は [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md) をご覧ください。本プロジェクトは Gameloft とは関係のない非公式移植です。
