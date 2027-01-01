<div align="center">

<img src="../icon.png" alt="Six-Guns" width="120" height="120">

# Six-Guns para PC

**Cavalgue pelo Velho Oeste no Windows com mouse e teclado.**

[![PC version](https://img.shields.io/badge/release-v1.3.0-0ccf33?style=for-the-badge&labelColor=313f53)](https://github.com/BossKnew/Six-Guns-PC-Port/releases/tag/v1.3.0)
[![Windows x64](https://img.shields.io/badge/platform-Windows%20x64-ee8d4e?style=for-the-badge&labelColor=313f53)](#requirements)
[![MIT](https://img.shields.io/badge/license-MIT-fdcd71?style=for-the-badge&labelColor=313f53)](../../LICENSE)

[English](../../README.md) | [Deutsch](README_de.md) | [Español](README_es.md) | [Français](README_fr.md) | [日本語](README_ja.md) | [한국어](README_ko.md) | **[Português](README_pt.md)** | [Русский](README_ru.md) | [简体中文](README_zh-Hans.md) | [繁體中文](README_zh-Hant.md)

<img src="../startup.jpg" alt="Tela de carregamento de Six-Guns" width="49%"> <img src="../ride.jpg" alt="Passeio a cavalo pelo Velho Oeste" width="49%">

</div>

> [!NOTE]
> Agradecemos em especial a [@sp00nznet](https://github.com/sp00nznet) e aos colaboradores do **[AndroidRecomp](https://github.com/sp00nznet/androidrecomp)**. Usamos o tradutor ARM64 do projeto como referência ao portar *Six-Guns* para o Windows.

## ✨ Destaques

- Jogue offline com mira pelo mouse, atalhos de teclado e progresso salvo no PC.
- A **loja offline** oferece todas as funções habituais da loja online. Resgate gratuitamente os 22 pacotes de recursos e aproveite todos os benefícios VIP, incluindo ativação, aumento de nível e renovação.
- Jogue com resolução de até **4K a 60 FPS**. Em placas de vídeo compatíveis, você pode ativar a super-resolução Intel XeSS e a geração de quadros em 2×.
- Gráficos aprimorados com sombreamento **PBR**, mapeamento de tons **HDR linear**, oclusão ambiental **GTAO** e sombras de contato.
- O ZIP da versão portátil já inclui as bibliotecas gráficas necessárias. Você pode jogar sem instalar ferramentas de desenvolvimento.

<a name="requirements"></a>

## 💻 Requisitos do sistema

- Windows 10 ou 11 (x64), uma placa de vídeo compatível com Direct3D 12 e uma pasta com permissão de gravação.
- Uma cópia autorizada de **Six-Guns 2.9.9a** para Android. Você precisa fornecer o APK e os dois arquivos OBB. O download não inclui esses arquivos.

## 📦 Instalação

**v1.3.0** · [ZIP para Windows x64](https://github.com/BossKnew/Six-Guns-PC-Port/releases/download/v1.3.0/Six-Guns-PC-1.3.0-Windows-x64.zip) · [Compilar a partir do código-fonte](#build)

1. Extraia todo o conteúdo do ZIP em uma pasta com permissão de gravação. Mantenha as DLLs na mesma pasta que `SixGuns-PC.exe`.
2. Coloque qualquer arquivo `.apk` compatível de Six-Guns 2.9.9a (contendo o `libAndroid.so` ARM64 correspondente) em `GameFiles`. Assinatura do APK e SHA-256 do APK inteiro não são exigidos.
3. Coloque **os dois arquivos `.obb`** (`main.29431` e `patch.29523`, intactos) em `GameFiles` — ou use um `.apk` que inclua os dados OBB (entradas `.obb` diretas ou partes divididas). Se um único `.apk` incorporar tanto um APK 2.9.9a compatível quanto os OBBs, não é preciso adicionar arquivos `.obb` separados; um APK com OBBs embutidos também pode ser combinado com um `.apk` compatível independente.
4. Execute `SixGuns-PC.exe`. Mantenha os arquivos no lugar e preserve as extensões `.apk`/`.obb`. Subpastas em `GameFiles` podem ter vários níveis, nomes em qualquer idioma ou locais diferentes (sem links simbólicos nem junções).

```text
SixGuns-PC.exe
GameFiles/
├── Aplicativo/Six-Guns.apk
└── Dados/Android/obb/com.gameloft.android.ANMP.GloftSXHM/
    ├── main.29431.com.gameloft.android.ANMP.GloftSXHM.obb
    └── patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb

# Ou com um APK que incorpore os dados OBB (sozinho se também incluir um APK 2.9.9a compatível, ou em conjunto com um):
GameFiles/
└── Pacote/Six-Guns.apk
```

<details>
<summary>Verificar os arquivos do jogo</summary>

Abra o PowerShell na pasta do executável e execute o comando abaixo. O código de saída `0` indica que o APK e os dois OBBs (separados ou embutidos) passaram na verificação. Se o código for `2`, confira se o APK contém o `libAndroid.so` ARM64 correspondente e se os dois hashes OBB conferem. Assinatura e SHA-256 do APK inteiro não são verificados.

```powershell
(Start-Process .\SixGuns-PC.exe -ArgumentList '--verify-files' -Wait -PassThru).ExitCode
```

| Arquivo | SHA-256 |
| --- | --- |
| `lib/arm64-v8a/libAndroid.so` (dentro do APK) | `502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e` |
| `main.29431` | `07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212` |
| `patch.29523` | `9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8` |

</details>

## 🌐 Idiomas

O jogo memoriza o idioma escolhido e usa as fontes originais. Em todos os idiomas, os menus **Display** e **Graphics** e as dicas de controle por teclado e mouse da versão para PC aparecem em inglês. Os textos da história e das missões permanecem no idioma escolhido.

## 💾 Progresso e configurações

Antes de atualizar, feche o jogo e faça uma cópia de segurança dos arquivos `offline.sav` (progresso) e `graphics.ini` (configurações de vídeo) na pasta do executável. Os registros ficam em `sessions`.

## 🎮 Controles

| Ação | Teclado e mouse |
| --- | --- |
| Mover o personagem e guiar a montaria | WASD |
| Atirar / mirar | Clique esquerdo / segure o botão direito |
| Recarregar / lançar bomba / rolar / dar meia-volta / chutar | R / G / Espaço / T / V |
| Arma seguinte / anterior | Q ou roda do mouse para baixo / roda para cima |
| Ajustar a distância da câmera fora do modo de mira. Em miras de ampliação variável, use só a roda do mouse para ajustar o zoom | Ctrl + roda do mouse |
| Interagir, entrar ou sair da cobertura quando a dica aparecer | E |
| Chamar o cavalo, montar ou desmontar / galopar / reduzir a velocidade | F / Shift / S |
| Mapa / pausar ou voltar / loja / suprimentos rápidos | M / Esc / I / H |
| Liberar o cursor temporariamente / ativar ou desativar a captura | Segure Alt / F9 |
| Ajustar a janela / tela cheia sem bordas | F10 / F11 |

## 🖥️ Exibição e gráficos

Clique na engrenagem do menu principal e escolha **Display** ou **Graphics**. **Restore Defaults** restaura os valores padrão apenas da página atual. Para salvar, clique em **Apply** ou pressione Enter. Esc descarta as alterações que ainda não foram salvas.

Por padrão, o jogo roda em **1440p, em janela, com VSync ativado e 60 FPS**. A simulação roda a 25 Hz. A 60 FPS, o jogo interpola os movimentos nas cenas compatíveis. A geração de quadros exige 60 FPS. Com o upscaling desativado, **SMAA** e filtragem anisotrópica **16×** ficam ativados por padrão (FXAA e níveis menores também estão disponíveis). **Enhanced Shading** (`PBR + HDR`, ativado por padrão) ativa iluminação PBR, mapas normais restaurados e tone mapping HDR FP16; **Enhanced Shadows** (`On` / `Off`, ativado por padrão) ativa GTAO e sombras de contato em espaço de tela.

<a name="build"></a>

## 🛠️ Compilar a partir do código-fonte

Instale o PowerShell 7, o Visual Studio com MSVC x64 e as ferramentas do CMake para C++ no Windows, o Windows SDK com `fxc.exe`, o CMake 3.26 ou superior, o Ninja e o Python 3.12. Extraia o [XeSS SDK 3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) em `sdk/XeSS-SDK-3.0.2`. Coloque os três arquivos do jogo na pasta `GameFiles` na raiz do repositório e execute os comandos abaixo a partir da raiz.

```powershell
python -m pip install -r tools/requirements-aot.txt
.\Build.ps1
.\SixGuns-PC.exe
```

O script de compilação baixa e verifica a zlib e traduz localmente a biblioteca ARM64 do seu APK. A primeira compilação leva alguns minutos. Use `-XeSS` e `-PythonExe` para especificar caminhos personalizados.

Os [testes do tradutor](../../tests) dispensam os arquivos do jogo. Abra o Developer PowerShell para x64 na raiz do repositório e execute `python -m unittest discover -s tests`.

## 🧩 Compatibilidade

O tradutor ARM64 agora trata casos extremos de operações aritméticas com mais precisão e verifica mais destinos de desvio.

Esta adaptação para PC é compatível com a versão 2.9.9a do jogo. As operações na loja afetam apenas o progresso salvo no PC. Os serviços online estão indisponíveis. Os testes ainda não cobrem todas as missões e placas de vídeo.

## ⚖️ Licença

A licença [MIT](../../LICENSE) se aplica apenas ao código de compatibilidade original deste projeto. Ela não concede direitos sobre o jogo, o código original ou traduzido do jogo, a arte, os nomes ou as fontes. Consulte [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md). Este é um projeto não oficial e independente da Gameloft.
