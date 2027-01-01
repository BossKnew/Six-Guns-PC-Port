# Third-party notices

The MIT license in `LICENSE` applies to the original Windows compatibility layer, platform adapters and translation tools by BossKnew. The following components retain their respective terms.

| Component | Use and notices |
| --- | --- |
| [AndroidRecomp](third_party/androidrecomp) | ARM64 lifter and runtime helpers, © 2026 sp00nznet. MIT. This port modifies the lifter and CPU helpers to handle ARM64 arithmetic and conversion edge cases. See `third_party/androidrecomp/LICENSE` in the source or `licenses/androidrecomp-LICENSE.txt` in the ZIP. |
| [SMAA](https://github.com/iryoku/smaa/tree/71c806a838bdd7d517df19192a20f0c61b3ca29d) | Shader and lookup tables. See `third_party/smaa/LICENSE.txt` or `licenses/smaa-LICENSE.txt`. |
| [zlib](https://zlib.net/) 1.4 | DEFLATE and CRC routines. The build checks the source archive against its SHA-256. See `licenses/zlib-LICENSE.txt` in the ZIP. |
| [Intel XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) | Unmodified XeSS, XeSS-FG and XeLL runtimes. See `licenses/XeSS-LICENSE.txt` and `licenses/XeSS-third-party-programs.txt`. |
| Microsoft Visual C++ | The ZIP includes the x64 redistributable runtime components used by the Intel DLLs. © Microsoft Corporation. Microsoft license terms apply. |
| [ACESFitted](https://github.com/TheRealMJP/BakingLab) | Filmic tone-mapping fit by Stephen Hill / MJP and David Neubelt. MIT. |
| [Khronos PBR Neutral](https://github.com/KhronosGroup/ToneMapping) | Neutral tone-mapping formula by Khronos Group. Apache-2.0. |
| Capstone and pyelftools | Python build dependencies installed separately. See their respective distributions for license terms. |

## Six-Guns

Six-Guns and the associated game code, logo, screenshots, characters and artwork belong to their respective rights holders. The project is unofficial and is not endorsed by Gameloft. The source tree contains no APK, OBB, original native library or generated translation units. The Windows executable links the x64 translation of the supported ARM64 code at build time. It reads the player's original APK and two OBB files at runtime. No rights to the original or translated game code or assets are granted by the project's MIT license.
