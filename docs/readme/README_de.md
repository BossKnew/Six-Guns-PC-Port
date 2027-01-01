<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns für PC

**Reite unter Windows mit Maus und Tastatur durch den Wilden Westen.**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | **[Deutsch](README_de.md)** | [Español](README_es.md) | [Français](README_fr.md) | [日本語](README_ja.md) | [한국어](README_ko.md) | [Português](README_pt.md) | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="Ladebildschirm von Six-Guns" width="49%"> <img src="../ride.jpg" alt="Ausritt im Wilden Westen" width="49%">

</div>

> [!NOTE]
> Unser besonderer Dank gilt [@sp00nznet](https://github.com/sp00nznet) und allen, die an **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)** mitgewirkt haben. Bei der Portierung von *Six-Guns* auf Windows haben wir uns an ihrem ARM64-Übersetzer orientiert.

## ✨ Highlights

- Spiele offline mit Maussteuerung zum Zielen, Tastaturkürzeln und lokalem Spielstand.
- Der **Offline-Shop** bietet alle regulären Funktionen des Online-Shops. Du erhältst alle 22 Ressourcenpakete kostenlos und kannst deinen VIP-Status aktivieren, erhöhen und verlängern.
- Spiele mit bis zu **4K und 60 FPS**. Auf unterstützten Grafikkarten kannst du Intel XeSS Super Resolution und die 2×-Framegenerierung aktivieren.
- Verbesserte Grafik mit **PBR**-Shading, **linearem HDR**-Tone-Mapping, **GTAO**-Umgebungsverdeckung und Kontaktschatten.
- Die portable Version enthält alle nötigen Grafikbibliotheken. Zum Spielen brauchst du keine Entwicklungswerkzeuge.

<a name="requirements"></a>

## 💻 Systemanforderungen

- Windows 10 oder 11 (64 Bit), eine Direct3D-12-fähige Grafikkarte und ein Ordner mit Schreibzugriff.
- Eine eigene, rechtmäßig erworbene Android-Version von **Six-Guns 2.9.9a**. Du benötigst die APK und beide OBB-Dateien. Sie sind im Download nicht enthalten.

## 📦 Installation

**v1.3.0** · [ZIP für Windows x64](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [Aus dem Quellcode kompilieren](#build)

1. Entpacke das gesamte ZIP-Archiv in einen Ordner mit Schreibzugriff. Lass die DLLs im selben Ordner wie `SixGuns-PC.exe`.
2. Lege eine beliebige kompatible `.apk`-Datei von Six-Guns 2.9.9a (mit der passenden ARM64-`libAndroid.so`) unter `GameFiles` ab. APK-Signatur und SHA-256 der gesamten APK werden nicht geprüft.
3. Lege **beide `.obb`-Dateien** (`main.29431` und `patch.29523`, ungepackt) unter `GameFiles` ab – oder verwende eine `.apk`, die die OBB-Daten einbettet (direkte `.obb`-Einträge oder geteilte OBB-Teile). Enthält eine einzelne `.apk` sowohl eine kompatible 2.9.9a-APK als auch die OBBs, sind keine separaten `.obb`-Dateien nötig; eine APK mit eingebetteten OBBs lässt sich auch mit einer kompatiblen eigenständigen `.apk` kombinieren.
4. Starte `SixGuns-PC.exe`. Lass die Spieldateien an ihrem Platz. Unterordner unter `GameFiles` können beliebig verschachtelt sein, nicht-englische Namen haben und sich zwischen den Dateien unterscheiden. Behalte die Dateiendungen `.apk`/`.obb` bei (keine symbolischen Links oder Junctions).

```text
SixGuns-PC.exe
GameFiles/
├── App/Six-Guns.apk
└── Daten/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# Oder mit einer APK mit eingebetteten OBB-Daten (allein, wenn sie auch eine kompatible 2.9.9a-APK enthält, oder zusammen mit einer):
GameFiles/
└── Paket/Six-Guns.apk
```

<details>
<summary>Spieldateien prüfen</summary>

Führe diesen Befehl in PowerShell im Ordner der EXE aus. Der Rückgabewert `0` bestätigt, dass die APK und beide OBBs (separat oder eingebettet) gültig sind. Prüfe bei `2`, ob die APK die passende ARM64-`libAndroid.so` enthält und beide OBB-Prüfsummen übereinstimmen. APK-Signatur und SHA-256 der gesamten APK werden nicht geprüft.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| Datei | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so` (in der APK) | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Sprachen

Das Spiel speichert deine Sprachwahl und verwendet die Originalschriften. In allen Sprachen erscheinen die Menüs **Display** und **Graphics** sowie die zusätzlichen Hinweise zur Maus- und Tastatursteuerung auf Englisch. Die Texte der Geschichte und der Missionen bleiben in der gewählten Sprache.

## 💾 Spielstand und Einstellungen

Schließe das Spiel vor dem Update und sichere `offline.sav` (Spielstand) und `graphics.ini` (Grafikeinstellungen) im Ordner der EXE. Die Protokolle findest du unter `sessions`.

## 🎮 Steuerung

| Aktion | Tastatur und Maus |
| --- | --- |
| Bewegen und lenken | WASD |
| Schießen / zielen | Linksklick / rechte Maustaste gedrückt halten |
| Nachladen / Bombe werfen / rollen / umdrehen / treten | R / G / Leertaste / T / V |
| Nächste / vorherige Waffe | Q oder Mausrad nach unten / Mausrad nach oben |
| Kameraabstand ändern, wenn du nicht zielst. Bei einem variablen Zielfernrohr nur mit dem Mausrad zoomen | Strg + Mausrad |
| Bei Aufforderung interagieren, in Deckung gehen oder sie verlassen | E |
| Pferd rufen, auf- oder absteigen / galoppieren / abbremsen | F / Umschalt / S |
| Karte / Pause oder zurück / Shop / Schnellversorgung | M / Esc / I / H |
| Mauszeiger vorübergehend freigeben / Mausfang umschalten | Alt gedrückt halten / F9 |
| Fenster einpassen / randloses Vollbild | F10 / F11 |

## 🖥️ Anzeige und Grafik

Klicke im Hauptmenü auf das Zahnrad und wähle **Display** oder **Graphics**. **Restore Defaults** setzt nur die aktuelle Seite zurück. Klicke zum Speichern auf **Apply** oder drücke die Eingabetaste. Esc verwirft ungespeicherte Änderungen.

Standardmäßig läuft das Spiel mit **1440p im Fenstermodus, aktiviertem VSync und 60 FPS**. Die Simulation läuft mit 25 Hz. Bei 60 FPS interpoliert das Spiel Bewegungen in unterstützten Szenen. Die Framegenerierung setzt 60 FPS voraus. Bei ausgeschaltetem Upscaling sind **SMAA** und **16×** anisotrope Filterung standardmäßig aktiviert (FXAA und niedrigere Stufen sind ebenfalls verfügbar). **Enhanced Shading** (`PBR + HDR`, standardmäßig an) aktiviert Mikrofacetten-PBR-Beleuchtung, wiederhergestellte Normal-Maps und eine FP16-HDR-Filmic-Tone-Mapping-Pipeline; **Enhanced Shadows** (`On` / `Off`, standardmäßig an) aktiviert GTAO und Screen-Space-Kontaktschatten.

<a name="build"></a>

## 🛠️ Aus dem Quellcode kompilieren

Installiere PowerShell 7, Visual Studio mit MSVC x64 und den C++-CMake-Tools für Windows, das Windows SDK mit `fxc.exe`, CMake ab Version 3.26, Ninja und Python 3.12. Entpacke das [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) nach `sdk/XeSS-SDK-3.0.2`. Lege die drei Spieldateien im Ordner `GameFiles` im Stammverzeichnis des Repositorys ab. Führe dort die folgenden Befehle aus.

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

Das Build-Skript lädt zlib herunter, prüft die Datei und übersetzt die ARM64-Bibliothek aus deiner APK lokal. Der erste Build dauert einige Minuten. Eigene Pfade kannst du mit `-XeSS` und `-PythonExe` angeben.

Die [Tests des Übersetzers](../../tests) benötigen keine Spieldateien. Öffne im Stammverzeichnis des Repositorys eine Developer PowerShell für x64 und führe `python -m unittest discover -s tests` aus.

## 🧩 Kompatibilität

Der ARM64-Übersetzer behandelt Grenzfälle bei Rechenoperationen jetzt genauer und prüft mehr Sprungziele.

Diese Portierung unterstützt nur Version 2.9.9a. Aktionen im Shop wirken sich nur auf den lokalen Spielstand aus. Online-Dienste sind nicht verfügbar. Bisher wurden nicht alle Missionen und Grafikkarten getestet.

## ⚖️ Lizenz

Die [MIT](../../LICENSE)-Lizenz gilt nur für den Code der Kompatibilitätsschicht, den das Projekt selbst entwickelt hat. Sie gewährt keine Rechte am Spiel, am ursprünglichen oder übersetzten Spielcode, an Grafiken, Namen oder Schriften. Weitere Hinweise findest du in [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md). Dieses inoffizielle Projekt ist von Gameloft unabhängig.
