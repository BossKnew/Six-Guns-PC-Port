<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns para PC

**Recorre el Lejano Oeste en Windows con teclado y ratón.**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | **[Español](README_es.md)** | [Français](README_fr.md) | [日本語](README_ja.md) | [한국어](README_ko.md) | [Português](README_pt.md) | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="Pantalla de carga de Six-Guns" width="49%"> <img src="../ride.jpg" alt="Paseo a caballo" width="49%">

</div>

> [!NOTE]
> Un agradecimiento especial a [@sp00nznet](https://github.com/sp00nznet) y a los colaboradores de **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)**. Al adaptar *Six-Guns* a Windows, tomamos como referencia su traductor ARM64.

## ✨ Características

- Juega sin conexión con apuntado por ratón, atajos de teclado y partidas locales.
- La **tienda sin conexión** ofrece todas las funciones habituales de la tienda en línea. Consigue gratis los 22 paquetes de recursos y activa, mejora o renueva tu membresía VIP.
- Hasta **4K y 60 FPS** de renderizado. Las GPU compatibles permiten usar la superresolución Intel XeSS y la generación de fotogramas 2×.
- Gráficos mejorados con sombreado **PBR**, mapeo de tonos **HDR lineal**, oclusión ambiental **GTAO** y sombras de contacto.
- El ZIP portátil incluye las bibliotecas gráficas. No necesitas herramientas de desarrollo para jugar.

<a name="requirements"></a>

## 💻 Requisitos

- Windows 10 u 11 de 64 bits, una GPU con Direct3D 12 y una carpeta con permisos de escritura.
- Tu propia copia autorizada de **Six-Guns 2.9.9a** para Android. El APK y los dos OBB son obligatorios y se distribuyen por separado del proyecto.

## 📦 Instalación

**v1.3.0** · [ZIP para Windows x64](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [Compilar el código](#build)

1. Extrae todo el ZIP en una carpeta con permisos de escritura. Deja las DLL junto a `SixGuns-PC.exe`.
2. Coloca cualquier `.apk` compatible de Six-Guns 2.9.9a (con el `libAndroid.so` ARM64 coincidente) en `GameFiles`. No se requiere firma del APK ni verificación SHA-256 del APK completo.
3. Coloca **los dos archivos `.obb`** (`main.29431` y `patch.29523`, sin descomprimir) en `GameFiles`, o usa un `.apk` que incluya los datos OBB (entradas `.obb` directas o partes OBB divididas). Si un solo `.apk` integra tanto un APK compatible de 2.9.9a como los OBB, no hacen falta archivos `.obb` adicionales; también puedes combinar un APK con OBB integrados junto con un `.apk` compatible independiente.
4. Ejecuta `SixGuns-PC.exe`. Mantén los archivos en su sitio con sus extensiones `.apk`/`.obb`. El programa busca en todas las subcarpetas de `GameFiles`, incluso anidadas, con nombres en otros idiomas o en ubicaciones distintas (no uses enlaces simbólicos ni uniones).

```text
SixGuns-PC.exe
GameFiles/
├── Aplicación/Six-Guns.apk
└── Datos/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# O con un APK que incluya los datos OBB (solo si también integra un APK 2.9.9a compatible, o junto a uno):
GameFiles/
└── Paquete/Six-Guns.apk
```

<details>
<summary>Comprobar los archivos</summary>

Ejecuta este comando en PowerShell desde la carpeta del EXE. El código `0` indica que el APK y ambos OBB (independientes o integrados) son válidos. Si obtienes `2`, comprueba que el APK contiene el `libAndroid.so` ARM64 coincidente y que los hashes de ambos OBB coinciden. No se comprueban la firma ni el SHA-256 del APK completo.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| Archivo | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so` (dentro del APK) | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Idiomas

El juego recuerda tu idioma y usa las fuentes originales. En todos los idiomas, los menús **Display** y **Graphics** y las indicaciones de teclado y ratón de la versión para PC aparecen en inglés. Los textos de la historia y las misiones se mantienen en el idioma elegido.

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

Por defecto se usan **1440p, modo ventana, sincronización vertical y 60 FPS**. La simulación funciona a 25 Hz. A 60 FPS se interpola el movimiento en escenas compatibles y se puede activar la generación de fotogramas. Sin superresolución, **SMAA** y el filtrado anisotrópico **16×** están activados por defecto (también puedes elegir FXAA y niveles inferiores). **Enhanced Shading** (`PBR + HDR`, activado por defecto) añade iluminación PBR, mapas normales restaurados y tone mapping HDR FP16; **Enhanced Shadows** (`On` / `Off`, activado por defecto) activa GTAO y sombras de contacto en espacio de pantalla.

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

El traductor ARM64 ahora resuelve con mayor precisión los casos límite de las operaciones aritméticas y comprueba más destinos de salto.

Esta versión solo admite 2.9.9a. La tienda modifica la partida local. Los servicios en línea no están disponibles. Quedan misiones y configuraciones gráficas por probar.

## ⚖️ Licencia

La licencia [MIT](../../LICENSE) solo cubre el código original de la capa de compatibilidad. No otorga derechos sobre el juego, su código original o traducido, las ilustraciones, los nombres ni las fuentes. Consulta [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md). Este proyecto no oficial es independiente de Gameloft.
