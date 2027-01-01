<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns sur PC

**Parcourez le Far West sous Windows au clavier et à la souris.**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | [Español](README_es.md) | **[Français](README_fr.md)** | [日本語](README_ja.md) | [한국어](README_ko.md) | [Português](README_pt.md) | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="Écran de chargement de Six-Guns" width="49%"> <img src="../ride.jpg" alt="Promenade à cheval" width="49%">

</div>

> [!NOTE]
> Un grand merci à [@sp00nznet](https://github.com/sp00nznet) et aux contributeurs d’**[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)**. Leur traducteur ARM64 nous a servi de référence pour le portage de *Six-Guns* sous Windows.

## ✨ Points forts

- Jouez hors ligne avec la visée à la souris, des raccourcis clavier et une sauvegarde locale.
- La **boutique hors ligne** propose toutes les fonctionnalités habituelles de la boutique en ligne. Obtenez gratuitement les 22 packs de ressources, activez ou renouvelez votre statut VIP et passez au rang supérieur.
- Le rendu atteint **4K et 60 images/s**. Les cartes compatibles permettent d’activer la super-résolution Intel XeSS et la génération d’images 2×.
- Graphismes améliorés avec rendu **PBR**, mappage tonal **HDR linéaire**, occlusion ambiante **GTAO** et ombres de contact.
- Le ZIP portable inclut les bibliothèques graphiques. Aucun outil de développement à installer pour jouer.

<a name="requirements"></a>

## 💻 Configuration requise

- Windows 10 ou 11 (64 bits), une carte graphique compatible Direct3D 12 et un dossier accessible en écriture.
- Votre propre copie autorisée de **Six-Guns 2.9.9a** pour Android. L’APK et les deux OBB sont indispensables et ne figurent pas dans le ZIP.

## 📦 Installation

**v1.3.0** · [ZIP Windows x64](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [Compiler les sources](#build)

1. Extrayez tout le contenu du ZIP dans un dossier accessible en écriture. Laissez les DLL à côté de `SixGuns-PC.exe`.
2. Placez n’importe quel fichier `.apk` compatible de Six-Guns 2.9.9a (contenant la bibliothèque ARM64 `libAndroid.so` attendue) dans `GameFiles`. La signature de l’APK et le SHA-256 de l’APK entier ne sont plus vérifiés.
3. Placez **les deux fichiers `.obb`** (`main.29431` et `patch.29523`, intacts) dans `GameFiles`, ou utilisez un `.apk` embarquant les données OBB (entrées `.obb` directes ou fragments OBB). Si un seul `.apk` intègre à la fois un APK 2.9.9a compatible et les OBB, aucun fichier `.obb` séparé n’est requis ; un APK avec OBB embarqués peut aussi être associé à un `.apk` compatible autonome.
4. Lancez `SixGuns-PC.exe`. Gardez les fichiers du jeu en place avec leurs extensions `.apk`/`.obb`. Le jeu parcourt tous les sous-dossiers de `GameFiles`, même imbriqués, nommés dans une autre langue ou distincts selon les fichiers (sans liens symboliques ni jonctions).

```text
SixGuns-PC.exe
GameFiles/
├── Application/Six-Guns.apk
└── Données/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# Ou avec un APK intégrant les données OBB (seul s’il embarque aussi un APK 2.9.9a compatible, ou associé à un autre) :
GameFiles/
└── Paquet/Six-Guns.apk
```

<details>
<summary>Vérifier les fichiers</summary>

Lancez cette commande PowerShell depuis le dossier de l’EXE. Le code `0` confirme que l’APK et les deux OBB (autonomes ou embarqués) sont valides. En cas de code `2`, vérifiez que l’APK contient la bonne `libAndroid.so` ARM64 et que les deux empreintes OBB correspondent. La signature et le SHA-256 de l’APK entier ne sont pas vérifiés.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| Fichier | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so` (dans l’APK) | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Langues

Le jeu mémorise votre langue et utilise ses polices d’origine. Quelle que soit la langue choisie, les menus **Display** et **Graphics** ainsi que les indications de la version PC pour le clavier et la souris s’affichent en anglais. Les textes du scénario et des missions restent dans la langue choisie.

## 💾 Sauvegarde et réglages

Avant une mise à jour, fermez le jeu et copiez `offline.sav` (progression) et `graphics.ini` (vidéo) situés à côté de l’EXE. Les journaux sont dans `sessions`.

## 🎮 Commandes

| Action | Clavier et souris |
| --- | --- |
| Se déplacer et diriger le cheval | WASD |
| Tirer / viser | Clic gauche / Maintenir le bouton droit |
| Recharger / lancer une bombe / rouler / faire demi-tour / donner un coup de pied | R / G / Space / T / V |
| Arme suivante / précédente | Q ou molette bas / Molette haut |
| Distance de caméra hors visée. Utilisez la molette seule pour régler le zoom d’une lunette variable | Ctrl + molette |
| Interagir ou se mettre à couvert quand l’icône apparaît | E |
| Appeler le cheval, monter ou descendre / galoper / ralentir | F / Shift / S |
| Carte / pause ou retour / boutique / provisions rapides | M / Esc / I / H |
| Maintenir pour libérer le pointeur / activer ou désactiver sa capture | Alt / F9 |
| Ajuster la fenêtre / plein écran sans bordure | F10 / F11 |

## 🖥️ Affichage et graphismes

Cliquez sur la roue dentée du menu principal, puis choisissez **Display** ou **Graphics**. **Restore Defaults** réinitialise uniquement la page en cours. Cliquez sur **Apply** ou appuyez sur Entrée pour enregistrer. Échap annule les modifications en attente.

Par défaut, le jeu est **en fenêtre, en 1440p à 60 images/s avec synchronisation verticale**. La simulation tourne à 25 Hz. À 60 images/s, le jeu interpole les mouvements dans les scènes compatibles et permet la génération d’images. Sans super-résolution, **SMAA** et le filtrage anisotrope **16×** sont activés par défaut (FXAA et des niveaux inférieurs restent disponibles). **Enhanced Shading** (`PBR + HDR`, activé par défaut) active l’éclairage PBR, les normal maps restaurées et le tone mapping HDR FP16 ; **Enhanced Shadows** (`On` / `Off`, activé par défaut) active GTAO et les ombres de contact en espace écran.

<a name="build"></a>

## 🛠️ Compilation

Installez PowerShell 7, Visual Studio avec MSVC x64 et les outils CMake C++ pour Windows, le SDK Windows avec `fxc.exe`, CMake 3.26 ou plus récent, Ninja et Python 3.12. Extrayez [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) dans `sdk/XeSS-SDK-3.0.2`. Placez les trois fichiers dans `GameFiles` à la racine du dépôt.

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

Le script télécharge et vérifie zlib, puis traduit localement la bibliothèque ARM64 de votre APK. La première compilation prend plusieurs minutes. Utilisez `-XeSS` ou `-PythonExe` pour préciser les chemins.

Pour lancer les [tests du traducteur](../../tests) sans les fichiers du jeu, ouvrez Developer PowerShell pour x64 à la racine du dépôt et exécutez `python -m unittest discover -s tests`.

## 🧩 Compatibilité

Le traducteur ARM64 traite les cas limites des opérations arithmétiques avec plus de précision et vérifie davantage de cibles de branchement.

Seule la version 2.9.9a est prise en charge. La boutique modifie uniquement la sauvegarde locale. Les services en ligne sont indisponibles. Certaines missions et cartes graphiques restent à tester.

## ⚖️ Licence

La licence [MIT](../../LICENSE) couvre uniquement le code original de la couche de compatibilité. Elle ne confère aucun droit sur le jeu, son code original ou traduit, les illustrations, les noms ou les polices. Voir [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md). Ce portage non officiel est indépendant de Gameloft.
