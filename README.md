# Unplugged Deluxe (Improved Fork)

**[English](#english)** | **[Español](#español)**

---

<a id="english"></a>

## English

> This project is not affiliated with or endorsed by Harmonix, MTV Games, EA, or any other official entity associated with Rock Band. It is a fan-made utility for educational and personal use only.
>
> **Upstream Attribution & Licensing Note:** This repository is a fork of [maodus/UnpluggedDeluxe](https://github.com/maodus/UnpluggedDeluxe). All credit for the original reverse engineering, hooks, `.rbu` format, and plugin design goes to **maodus** and the contributors listed in Acknowledgements. Because the upstream repository does not specify an open-source license, this fork preserves upstream attribution without asserting a different license over upstream code.

A PSP / PPSSPP plugin that enables custom songs in **Rock Band Unplugged** (`ULUS10418`, US ISO CRC32 `FC17DAFF`), refactored for better stability on real PSP hardware (ARK-4, PRO-C, LME, Adrenaline), multi-language support, simpler setup, and built-in diagnostics.

### What's Improved in This Fork (`v2.4.0-fork`)

- **2-file drop-in custom songs (`CUSTOMS/` folder — no template copying, no DLC dependency!):**
  - Drop just `.ATM` + `.RBU` (and optional `.AT3` preview) inside `ms0:/PSP/GAME/ULUS10418/CUSTOMS/<AnySongName>/` — no `Z` prefix required, no `.EDAT` files to copy, no `TEXT/` folder, no dependency on `YOURENOROCKNROLLFUN` or `CONSTANTMOTION`!
  - Full VFS redirection (`sceIoOpenAsync` + `sceIoOpen` + `sceIoGetstat`) reuses any installed DLC virtually or falls back to `disc0:` `AQUALUNG` in 0-DLC mode.
  - Fully backwards-compatible with legacy `MUSIC/Z*` folders.
- **Exact custom song duration & accurate 1★–5★ / Gold★ star thresholds:**
  - Automatically computes the real duration from each `.RBU` chart and patches `track_root + 0x124` (`song_end_ms`) in memory (removes the 06:57 template length limit).
  - Automatically recalculates all 6 star cutoffs (`track_root + 0x30C..0x320` and `+0x304`) proportionally to each custom's actual note/sustain base points instead of inheriting `CONSTANTMOTION`'s 2.1M-point 5★ cutoff.
- **Visual `[CUSTOM]` badge & safe dictionary relocation:**
  - Configurable `custom_tag` / `custom_tag_mode` in `UnpluggedDeluxe.ini` (default: `Artist [CUSTOM]`).
  - Relocates the dictionary pointer table into a dedicated buffer so up to 64 custom songs load safely without overflowing game memory.
- **Fixes first-logo freeze & shutdown on PSP hardware:**
  - `PSP_HEAP_SIZE_KB(0)`, open-source kernel `UDBootstrap.prx` (`PSP_SMEM_High`), and smart 24 MB vs 52 MB auto-heap threshold (`>= 28 MB`).
- **Multi-language support (English, Spanish, French, German, Italian):**
  - Automatically resolves the active language dictionary pointer at runtime (tested on real PSP 3010 in both English and Spanish).
- **Safer chart loading & PC validator (`tools/check_customs.py`):**
  - Prevents NULL-pointer crashes on instrumental / empty tracks (`0` gems or `0` bars), clamps UI solos (`MAX_UI_SOLOS = 4`), optional `disable_solos = 1`, automatic preview fallback, and PC validator/installer script.

### Plugin Installation

#### PSP (Real Hardware — ARK-4 / PRO-C / LME / PS Vita Adrenaline)

1. Make sure you have an up-to-date CFW with NoDRM enabled (ARK-4 includes built-in NoDRM; on PRO-C/LME install [nploader_mod](https://github.com/lusid1/nploader_mod)).
2. Extract **`PSP-UnpluggedDeluxe.zip`** so that the `UnpluggedDeluxe` folder is located at:
   ```text
   ms0:/SEPLUGINS/UnpluggedDeluxe/
   ├── UDBootstrap.prx
   ├── UnpluggedDeluxe.prx
   └── UnpluggedDeluxe.ini
   ```
   *(PSP Go internal storage `ef0:/SEPLUGINS/UnpluggedDeluxe/` is also supported automatically.)*
3. Enable **only** `UDBootstrap.prx` for `ULUS10418`:
   - **ARK-4** (`ms0:/SEPLUGINS/PLUGINS.TXT`):
     ```text
     ULUS10418, ms0:/SEPLUGINS/UnpluggedDeluxe/UDBootstrap.prx, on
     ```
   - **PRO-C / LME** (`ms0:/SEPLUGINS/GAME.TXT`):
     ```text
     ms0:/SEPLUGINS/UnpluggedDeluxe/UDBootstrap.prx 1
     ```
4. **Recommended CFW settings (PSP 2000/3000/Go/Vita):**
   - **CPU Clock in Games:** `Auto` or `Balanced` (avoid forcing Overclock if you experience instability at boot).
   - **Extra Memory / Force High Memory Layout:** `On` / `Forced` if available for ~47 MB free user RAM headroom.
5. Launch Rock Band Unplugged. Diagnostic logs are written to `UDBootstrap.log` and `UnpluggedDeluxe.log` in the plugin folder.

#### PPSSPP (Emulator)

1. Extract **`PPSSPP-UnpluggedDeluxe.zip`** into your PPSSPP `PSP/PLUGINS/` directory so you have:
   ```text
   PSP/PLUGINS/UnpluggedDeluxe/
   ├── UnpluggedDeluxe.prx
   ├── plugin.ini
   └── UnpluggedDeluxe.ini
   ```
2. Launch Rock Band Unplugged (`ULUS10418`).

### Custom Songs

- Custom audio (`.ATM`): see [maodus/ATMTool](https://github.com/maodus/ATMTool).
- Custom charts/metadata (`.rbu`): see [maodus/mid2rbu](https://github.com/maodus/mid2rbu).
- If you want to disable solo phrases on custom tracks, enable **No Solos** in-game (`Extras -> Modify Game`).

#### Custom Song Installation (`v2.3.0-fork` Drop-in Mode)

> **WARNING:** Back up your save file before installing custom songs.

No official DLCs or template `.EDAT` files need to be duplicated! Simply create a folder inside `CUSTOMS/` and drop your `.ATM` and `.RBU` files:

```text
PSP/GAME/ULUS10418/CUSTOMS/MYSONG/
├── MYSONG.ATM              (required: custom audio)
├── MYSONG.RBU              (required: custom chart & metadata)
└── MYSONG_PREVIEW.AT3      (optional: automatic fallback if omitted)
```

*(Legacy `PSP/GAME/ULUS10418/MUSIC/ZMYSONG/` folders remain 100% supported too.)*

You can also validate or install customs from your PC before unplugging your PSP:
```bash
python tools/check_customs.py <path_to_PSP/GAME/ULUS10418>
python tools/check_customs.py --install --root <path_to_ULUS10418> --id MYSONG --atm song.ATM --rbu song.rbu
```

### RBU Studio (All-in-One Importer, 4-Lane Visual Editor & PSP Packager)

Included in `tools/rbu_studio/` — pure Python (zero `pip install` required!):

```bash
# Launch the local visual 4-lane web editor (opens http://127.0.0.1:8765):
python tools/rbu_studio/app.py

# Or convert a Clone Hero / YARG / RhythmVerse folder in 1 command:
python tools/rbu_studio/app.py --convert <path_to_song_folder> --out <path_to_PSP/GAME/ULUS10418>
```

- Imports Clone Hero / YARG / RhythmVerse folders (`song.ini` + `.mid` or `.chart`) and existing `.RBU` files.
- Smart 5-lane → 4-lane PSP reduction, pitched vocal → 4-lane mapping, automatic Easy/Medium/Hard & Overdrive generation.
- Visual HTML5 Canvas 4-lane highway editor with audio waveform, Web Audio playback, metronome, live tap-to-chart (`A S D F` / `1 2 3 4`), sustains, Overdrive, and Solos.
- Built-in pure-Python HC-128 `.ATM` encoder/decoder & ATRAC3 (`0x0270` 66 kbps) validator (place `ffmpeg.exe` + `at3tool.exe` in `tools/rbu_studio/bin/` or PATH for 1-click `.ATM` + 30s `_PREVIEW.AT3` encoding).

### Building from Source

Requires the [pspdev](https://github.com/pspdev/pspdev) toolchain (`psp-gcc`, `psp-fixup-imports`, `psp-prxgen`):

```bash
python3 build.py
```

Outputs:
- `build/UnpluggedDeluxe.prx`
- `build/UDBootstrap.prx`
- `dist/PSP-UnpluggedDeluxe.zip`
- `dist/PPSSPP-UnpluggedDeluxe.zip`

### Acknowledgements

- **[maodus](https://github.com/maodus/UnpluggedDeluxe)** — original UnpluggedDeluxe, ATMTool, mid2rbu, and RBUTool.
- MiloHax Discord server.
- Contributors of the RB3 decompilation effort.

---

<a id="español"></a>

## Español

> Este proyecto no está afiliado ni respaldado por Harmonix, MTV Games, EA ni ninguna otra entidad oficial asociada a Rock Band. Es una utilidad creada por fans únicamente para uso educativo y personal.
>
> **Atribución al proyecto original y nota de licencia:** Este repositorio es un fork de [maodus/UnpluggedDeluxe](https://github.com/maodus/UnpluggedDeluxe). Todo el crédito por la ingeniería inversa original, los hooks, el formato `.rbu` y el diseño del plugin corresponde a **maodus** y a los colaboradores mencionados en los Agradecimientos. Dado que el repositorio original no especifica una licencia open-source explícita, este fork mantiene la atribución original sin imponer una licencia distinta sobre el código upstream.

Plugin para PSP / PPSSPP que permite cargar canciones personalizadas (*customs*) en **Rock Band Unplugged** (`ULUS10418`, ISO US con CRC32 `FC17DAFF`), refactorizado para mejorar la estabilidad en PSP real (ARK-4, PRO-C, LME, Adrenaline), añadir soporte multiidioma, simplificar la instalación e incorporar diagnósticos integrados.

### Mejoras de este Fork (`v2.4.0-fork`)

- **Instalación de customs con solo 2 archivos (carpeta `CUSTOMS/` — sin copiar plantillas ni depender de DLCs):**
  - Solo crea una carpeta en `ms0:/PSP/GAME/ULUS10418/CUSTOMS/<NombreCancion>/` y coloca tu `.ATM` + `.RBU` (y opcional `.AT3` de preview): sin prefijo `Z` obligatorio, sin copiar `.EDAT`, sin carpeta `TEXT/`, y sin depender de `YOURENOROCKNROLLFUN` ni de `CONSTANTMOTION`.
  - Redirección virtual VFS completa (`sceIoOpenAsync` + `sceIoOpen` + `sceIoGetstat`) que reutiliza al vuelo cualquier DLC instalado o `AQUALUNG` desde `disc0:` en modo 0-DLC.
  - Totalmente retrocompatible con carpetas antiguas `MUSIC/Z*`.
- **Duración exacta y cortes reales de 1★–5★ / Estrellas Doradas por canción:**
  - Calcula automáticamente la duración real desde el `.RBU` y parchea `track_root + 0x124` (`song_end_ms`) en memoria (adiós al límite de 06:57).
  - Recalcula automáticamente los 6 umbrales de estrellas (`track_root + 0x30C..0x320` y `+0x304`) en proporción a las notas y sustains reales de cada custom, en lugar de heredar los 2.1M de puntos de 5★ de `CONSTANTMOTION`.
- **Distintivo visual `[CUSTOM]` y tabla de diccionario segura:**
  - Etiqueta configurable (`custom_tag` / `custom_tag_mode`) en `UnpluggedDeluxe.ini` (por defecto: `Artista [CUSTOM]`).
  - Reubica la tabla de punteros del diccionario a un buffer propio para soportar hasta 64 customs sin pisar memoria del juego.
- **Corrige el congelamiento y apagón en el primer logo en PSP real:**
  - `PSP_HEAP_SIZE_KB(0)`, cargador kernel open-source `UDBootstrap.prx` (`PSP_SMEM_High`) y umbral inteligente 24 MB / 52 MB (`>= 28 MB`).
- **Soporte multiidioma (Español, Inglés, Francés, Alemán e Italiano):**
  - Resuelve automáticamente el puntero del diccionario activo en tiempo de ejecución (probado en PSP 3010 real tanto en inglés como en español).
- **Carga más segura y validador en PC (`tools/check_customs.py`):**
  - Evita crasheos por `NULL` en pistas vacías/instrumentales (`0` gemas o `0` barras), limita los solos de UI (`MAX_UI_SOLOS = 4`), opción `disable_solos = 1`, fallback automático de preview y script validador/instalador en Python.

### Instalación del Plugin

#### PSP (Consola real — ARK-4 / PRO-C / LME / PS Vita Adrenaline)

1. Asegúrate de usar un CFW actualizado con NoDRM activo (ARK-4 ya incluye NoDRM integrado; en PRO-C/LME instala [nploader_mod](https://github.com/lusid1/nploader_mod)).
2. Descomprime **`PSP-UnpluggedDeluxe.zip`** de modo que la carpeta `UnpluggedDeluxe` quede en:
   ```text
   ms0:/SEPLUGINS/UnpluggedDeluxe/
   ├── UDBootstrap.prx
   ├── UnpluggedDeluxe.prx
   └── UnpluggedDeluxe.ini
   ```
   *(También se detecta automáticamente en la memoria interna `ef0:/SEPLUGINS/UnpluggedDeluxe/` de PSP Go.)*
3. Activa **únicamente** `UDBootstrap.prx` para el ID `ULUS10418`:
   - **ARK-4** (`ms0:/SEPLUGINS/PLUGINS.TXT`):
     ```text
     ULUS10418, ms0:/SEPLUGINS/UnpluggedDeluxe/UDBootstrap.prx, on
     ```
   - **PRO-C / LME** (`ms0:/SEPLUGINS/GAME.TXT`):
     ```text
     ms0:/SEPLUGINS/UnpluggedDeluxe/UDBootstrap.prx 1
     ```
4. **Ajustes recomendados en el CFW (PSP 2000/3000/Go/Vita):**
   - **Frecuencia de CPU en juegos:** `Auto` o `Balanceado` (evita forzar `Overclock` si notas inestabilidad al arrancar).
   - **Extra Memory / Force High Memory Layout:** `On` / `Forced` si está disponible en tu CFW para contar con ~47 MB libres de RAM de usuario.
5. Inicia Rock Band Unplugged. Los logs de diagnóstico se guardan en `UDBootstrap.log` y `UnpluggedDeluxe.log` dentro de la carpeta del plugin.

#### PPSSPP (Emulador)

1. Descomprime **`PPSSPP-UnpluggedDeluxe.zip`** dentro de la carpeta `PSP/PLUGINS/` de PPSSPP para que quede así:
   ```text
   PSP/PLUGINS/UnpluggedDeluxe/
   ├── UnpluggedDeluxe.prx
   ├── plugin.ini
   └── UnpluggedDeluxe.ini
   ```
2. Inicia Rock Band Unplugged (`ULUS10418`).

### Canciones Personalizadas (Customs)

- Audio personalizado (`.ATM`): revisa [maodus/ATMTool](https://github.com/maodus/ATMTool).
- Charts y metadatos (`.rbu`): revisa [maodus/mid2rbu](https://github.com/maodus/mid2rbu).
- Si prefieres desactivar las frases de solo en canciones custom, activa **No Solos** dentro del juego (`Extras -> Modify Game`).

#### Instalación de una Canción Custom (Modo directo `v2.3.0-fork`)

> **ADVERTENCIA:** Haz una copia de seguridad de tu partida guardada (*save*) antes de instalar canciones custom.

¡Ya no necesitas duplicar archivos `.EDAT` ni depender de `YOURENOROCKNROLLFUN` o `CONSTANTMOTION`! Solo crea una carpeta dentro de `CUSTOMS/` y coloca tu `.ATM` y `.RBU`:

```text
PSP/GAME/ULUS10418/CUSTOMS/MICANCION/
├── MICANCION.ATM           (obligatorio: audio custom)
├── MICANCION.RBU           (obligatorio: chart y metadatos)
└── MICANCION_PREVIEW.AT3   (opcional: usa fallback automático si falta)
```

*(Las carpetas antiguas en `PSP/GAME/ULUS10418/MUSIC/ZMICANCION/` siguen siendo 100% compatibles).*

También puedes validar o instalar customs desde PC antes de desconectar la PSP:
```bash
python tools/check_customs.py <ruta_a_PSP/GAME/ULUS10418>
python tools/check_customs.py --install --root <ruta_a_ULUS10418> --id MICANCION --atm song.ATM --rbu song.rbu
```

### RBU Studio (Importador, Editor Visual 4-Carriles y Empaquetador PSP)

Incluido en `tools/rbu_studio/` — 100% Python estándar (sin `pip install`):

```bash
# Abrir el editor visual 4-carriles en tu navegador (http://127.0.0.1:8765):
python tools/rbu_studio/app.py

# O convertir una carpeta de Clone Hero / YARG / RhythmVerse en 1 comando:
python tools/rbu_studio/app.py --convert <ruta_carpeta_cancion> --out <ruta_a_PSP/GAME/ULUS10418>
```

- Importa carpetas de Clone Hero / YARG / RhythmVerse (`song.ini` + `.mid` o `.chart`) y archivos `.RBU` existentes.
- Reducción inteligente de 5 → 4 carriles para PSP, mapeo melódico de voces, y generación automática de Easy/Medium/Hard y Overdrive.
- Editor visual HTML5 Canvas de 4 carriles con forma de onda, reproducción Web Audio, metrónomo, grabación en vivo al ritmo (`A S D F` / `1 2 3 4`), sustains, Overdrive y Solos.
- Encriptador/desencriptador `.ATM` HC-128 integrado en Python puro y validador de códec ATRAC3 (`0x0270`, 66 kbps). *(Para generar `.ATM` y `_PREVIEW.AT3` automático desde `.mp3`/`.ogg`/`.wav`, coloca `ffmpeg.exe` y `at3tool.exe` en `tools/rbu_studio/bin/` o en tu `PATH`).*

### Compilar desde el Código Fuente

Requiere el toolchain [pspdev](https://github.com/pspdev/pspdev) (`psp-gcc`, `psp-fixup-imports`, `psp-prxgen`):

```bash
python3 build.py
```

Archivos generados:
- `build/UnpluggedDeluxe.prx`
- `build/UDBootstrap.prx`
- `dist/PSP-UnpluggedDeluxe.zip`
- `dist/PPSSPP-UnpluggedDeluxe.zip`

### Agradecimientos

- **[maodus](https://github.com/maodus/UnpluggedDeluxe)** — autor original de UnpluggedDeluxe, ATMTool, mid2rbu y RBUTool.
- Servidor de Discord MiloHax.
- Colaboradores del proyecto de decompilación de RB3.
