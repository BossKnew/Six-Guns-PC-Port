<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns sur PC

**Parcourez le Far West sous Windows au clavier et à la souris.**

[![PC version](https://img.shields.io/badge/release-v1.1.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Español](README_es.md) | **[Français](README_fr.md)** | [日本語](README_ja.md) | [简体中文](README_zh-Hans.md)

<img src="../startup.png" alt="Écran de chargement de Six-Guns" width="49%"> <img src="../ride.png" alt="Promenade à cheval" width="49%">

</div>

> [!NOTE]
> Merci à [@sp00nznet](https://github.com/sp00nznet) et aux contributeurs d’[AndroidRecomp](../../third_party/androidrecomp) pour le traducteur ARM64 et les fonctions d’exécution utilisés dans ce portage.

## ✨ Points forts

- Jouez hors ligne avec la visée à la souris, des raccourcis clavier et une sauvegarde locale.
- La **boutique hors ligne** propose toutes les fonctionnalités habituelles de la boutique en ligne. Obtenez gratuitement les 22 packs de ressources, activez ou renouvelez votre statut VIP et passez au rang supérieur.
- Le rendu atteint **4K et 60 images/s**. Les cartes compatibles permettent d’activer la super-résolution Intel XeSS et la génération d’images 2×.
- Le ZIP portable inclut les bibliothèques graphiques. Aucun outil de développement à installer pour jouer.

<a name="requirements"></a>

## 💻 Configuration requise

- Windows 10 ou 11 (64 bits), une carte graphique compatible Direct3D 12 et un dossier accessible en écriture.
- Votre propre copie autorisée de **Six-Guns 2.9.9a** pour Android. L’APK et les deux OBB sont indispensables et ne figurent pas dans le ZIP.

## 📦 Installation

Pour le moment, seule la [compilation à partir des sources](#build) permet de jouer à la **v1.1.0**. Les étapes ci-dessous concernent les versions Windows déjà publiées.

1. Téléchargez le ZIP Windows x64 depuis [Releases](https://github.com/BossKnew/Six-Guns-PC-Port/releases) et décompressez-le entièrement. Laissez les DLL à côté de `SixGuns-PC.exe`.
2. Placez le fichier `.apk` d’origine dans `GameFiles`.
3. Extrayez **les deux fichiers `.obb`** (main et patch) de l’archive de données et placez-les dans `GameFiles`. Ne décompressez pas les OBB.
4. Lancez `SixGuns-PC.exe`. Gardez les trois fichiers en place avec leurs extensions. Le jeu explore tous les sous-dossiers, même imbriqués ou nommés dans une autre langue.

```text
SixGuns-PC.exe
GameFiles/
├── Application/Six-Guns.apk
└── Données/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb
```

<details>
<summary>Vérifier les fichiers</summary>

Lancez cette commande PowerShell depuis le dossier de l’EXE. Le code `0` confirme que les trois fichiers sont valides. En cas de code `2`, vérifiez leur version et leur intégrité.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| Fichier | SHA-256 |
| --- | --- |
| APK | `224f2f7d9e4e3f49ffbc40094747cb85cae798ce2dc95c14e7026c23d8840f37` |
| main.29431 | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| patch.29523 | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Langues

Le jeu mémorise votre langue et utilise ses polices d’origine. Les menus **Display** et **Graphics** restent en anglais. Si vous choisissez l’anglais, le chinois simplifié ou le chinois traditionnel, les indications pour le clavier et la souris apparaissent en anglais. Les textes du scénario et des missions restent dans la langue choisie.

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

Par défaut, le jeu est **en fenêtre, en 1440p à 60 images/s avec synchronisation verticale**. La simulation tourne à 25 Hz. À 60 images/s, le jeu interpole les mouvements dans les scènes compatibles et permet la génération d’images. Désactivez la super-résolution pour choisir FXAA ou SMAA. Le filtrage anisotrope va jusqu’à 16×.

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

La version 1.1.0 corrige les bordures incomplètes des boîtes de dialogue et aligne les boutons en bas des pages de réglages. Le traducteur ARM64 traite les cas limites des opérations arithmétiques avec plus de précision et vérifie davantage de cibles de branchement.

Seule la version 2.9.9a est prise en charge. La boutique modifie uniquement la sauvegarde locale. Les services en ligne sont indisponibles. Certaines missions et cartes graphiques restent à tester.

## ⚖️ Licence

La licence [MIT](../../LICENSE) couvre uniquement le code original de la couche de compatibilité. Elle ne confère aucun droit sur le jeu, son code original ou traduit, les illustrations, les noms ou les polices. Voir [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md). Ce portage non officiel est indépendant de Gameloft.
