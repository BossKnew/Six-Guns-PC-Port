<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns para PC

**Recorre el Lejano Oeste en Windows con teclado y ratón.**

[![PC version](https://img.shields.io/badge/release-v1.1.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | **[Español](README_es.md)** | [Français](README_fr.md) | [日本語](README_ja.md) | [简体中文](README_zh-Hans.md)

<img src="../startup.png" alt="Pantalla de carga de Six-Guns" width="49%"> <img src="../ride.png" alt="Paseo a caballo" width="49%">

</div>

> [!NOTE]
> Gracias a [@sp00nznet](https://github.com/sp00nznet) y a los colaboradores de [AndroidRecomp](../../third_party/androidrecomp) por el traductor ARM64 y las funciones de ejecución que usa este proyecto.

## ✨ Características

- Juega sin conexión con apuntado por ratón, atajos de teclado y partidas locales.
- La **tienda sin conexión** ofrece todas las funciones habituales de la tienda en línea. Consigue gratis los 22 paquetes de recursos y activa, mejora o renueva tu membresía VIP.
- Hasta **4K y 60 FPS** de renderizado. Las GPU compatibles permiten usar la superresolución Intel XeSS y la generación de fotogramas 2×.
- El ZIP portátil incluye las bibliotecas gráficas. No necesitas herramientas de desarrollo para jugar.

<a name="requirements"></a>

## 💻 Requisitos

- Windows 10 u 11 de 64 bits, una GPU con Direct3D 12 y una carpeta con permisos de escritura.
- Tu propia copia autorizada de **Six-Guns 2.9.9a** para Android. El APK y los dos OBB son obligatorios y se distribuyen por separado del proyecto.

## 📦 Instalación

**v1.1.0** solo está disponible por ahora como [código fuente](#build). Los pasos siguientes se aplican a las versiones ya publicadas para Windows.

1. Descarga el ZIP para Windows x64 de [Releases](https://github.com/BossKnew/Six-Guns-PC-Port/releases) y extrae todo su contenido. Deja las DLL junto a `SixGuns-PC.exe`.
2. Coloca el `.apk` original en `GameFiles`.
3. Descomprime el paquete de datos y coloca **los dos archivos `.obb`** (main y patch) en `GameFiles`. No descomprimas los OBB.
4. Ejecuta `SixGuns-PC.exe`. Conserva los tres archivos con sus extensiones. El programa busca en todas las subcarpetas, aunque tengan nombres en otros idiomas o varios niveles de profundidad.

```text
SixGuns-PC.exe
GameFiles/
├── Aplicación/Six-Guns.apk
└── Datos/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb
```

<details>
<summary>Comprobar los archivos</summary>

Ejecuta este comando en PowerShell desde la carpeta del EXE. El código `0` indica que los tres archivos son válidos. Si obtienes `2`, comprueba la versión y la integridad de los archivos.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| Archivo | SHA-256 |
| --- | --- |
| APK | `224f2f7d9e4e3f49ffbc40094747cb85cae798ce2dc95c14e7026c23d8840f37` |
| main.29431 | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| patch.29523 | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Idiomas

El juego recuerda tu idioma y usa sus fuentes originales. Los menús **Display** y **Graphics** siempre están en inglés. Si eliges inglés, chino simplificado o chino tradicional, las indicaciones del teclado y el ratón aparecen en inglés. Los textos de la historia y las misiones se mantienen en el idioma elegido.

## 💾 Partidas y ajustes

Antes de actualizar, cierra el juego y haz una copia de `offline.sav` (progreso) y `graphics.ini` (vídeo), junto al EXE. Los registros están en `sessions`.

## 🎮 Controles

| Acción | Teclado y ratón |
| --- | --- |
| Desplazarse y dirigir la montura | WASD |
| Disparar / apuntar | Clic izquierdo / Mantener el derecho |
| Recargar / lanzar bomba / rodar / darse la vuelta / dar una patada | R / G / Space / T / V |
| Arma siguiente / anterior | Q o rueda abajo / Rueda arriba |
| Distancia de cámara sin apuntar. Usa la rueda sola para ajustar la mira de aumento variable | Ctrl + rueda |
| Interactuar o ponerse a cubierto cuando aparezca el icono | E |
| Llamar al caballo, montar o desmontar / galopar / frenar | F / Shift / S |
| Mapa / pausa o volver / tienda / suministros rápidos | M / Esc / I / H |
| Mantener para liberar el cursor / alternar captura | Alt / F9 |
| Ajustar ventana / pantalla completa sin bordes | F10 / F11 |

## 🖥️ Pantalla y gráficos

Haz clic en el engranaje del menú principal y elige **Display** o **Graphics**. **Restore Defaults** solo restablece los ajustes de la página actual. Pulsa **Apply** o Enter para guardar. Esc descarta los cambios pendientes.

Por defecto se usan **1440p, modo ventana, sincronización vertical y 60 FPS**. La simulación funciona a 25 Hz. A 60 FPS se interpola el movimiento en escenas compatibles y se puede activar la generación de fotogramas. Sin superresolución puedes elegir FXAA o SMAA. El filtrado anisotrópico llega a 16×.

<a name="build"></a>

## 🛠️ Compilar el código

Instala PowerShell 7, Visual Studio con MSVC x64 y las herramientas de CMake de C++ para Windows, el SDK de Windows con `fxc.exe`, CMake 3.26 o posterior, Ninja y Python 3.12. Extrae [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) en `sdk/XeSS-SDK-3.0.2`. Coloca los tres archivos en `GameFiles` en la raíz del repositorio.

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

El script descarga y verifica zlib y traduce localmente la biblioteca ARM64 del APK. La primera compilación tarda varios minutos. Usa `-XeSS` o `-PythonExe` para indicar otras rutas.

Para ejecutar las [pruebas del traductor](../../tests) sin los archivos del juego, abre Developer PowerShell para x64 en la raíz del repositorio y ejecuta `python -m unittest discover -s tests`.

## 🧩 Compatibilidad

La versión 1.1.0 corrige los huecos en los bordes de los cuadros de diálogo y alinea los botones inferiores de los menús de ajustes. El traductor ARM64 ahora resuelve con mayor precisión los casos límite de las operaciones aritméticas y comprueba más destinos de salto.

Esta versión solo admite 2.9.9a. La tienda modifica la partida local. Los servicios en línea no están disponibles. Quedan misiones y configuraciones gráficas por probar.

## ⚖️ Licencia

La licencia [MIT](../../LICENSE) solo cubre el código original de la capa de compatibilidad. No otorga derechos sobre el juego, su código original o traducido, las ilustraciones, los nombres ni las fuentes. Consulta [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md). Este proyecto no oficial es independiente de Gameloft.
