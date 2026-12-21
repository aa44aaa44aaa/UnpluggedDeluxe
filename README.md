# Unplugged Deluxe (Improved Fork)

**[English](#english)** | **[Español](#español)**

---

<a id="english"></a>

## English

> This project is not affiliated with or endorsed by Harmonix, MTV Games, EA, or any other official entity associated with Rock Band. It is a fan-made utility for educational and personal use only.
>
> **Upstream Attribution & Licensing Note:** This repository is a fork of [maodus/UnpluggedDeluxe](https://github.com/maodus/UnpluggedDeluxe). All credit for the original reverse engineering, hooks, `.rbu` format, and plugin design goes to **maodus** and the contributors listed in Acknowledgements. Because the upstream repository does not specify an open-source license, this fork preserves upstream attribution without asserting a different license over upstream code.

A PSP / PPSSPP plugin that enables custom songs in **Rock Band Unplugged** (`ULUS10418`, US ISO CRC32 `FC17DAFF`), refactored for better stability on real PSP hardware (ARK-4, PRO-C, LME, Adrenaline), multi-language support, simpler setup, and built-in diagnostics.

### What's Improved in This Fork (`v2.1.0-fork`)

- **Fixes first-logo freeze & shutdown on PSP hardware:**
  - Replaced `PSP_HEAP_SIZE_MAX()` with `PSP_HEAP_SIZE_KB(0)` so newlib never starves the game's user RAM partition.
  - Added open-source kernel bootstrapper (`bootstrap/` -> `UDBootstrap.prx`) that politely waits for `"rockband"` and loads `UnpluggedDeluxe.prx` into high user RAM (`PSP_SMEM_High`) without fragmenting the game heap.
  - Smart memory threshold: pre-allocates the custom heap only when Extra Memory / High Memory Layout is active (`>= 28 MB` free at boot), and defers allocation on standard `24 MB` user RAM.
- **Multi-language support (English, Spanish, French, German, Italian):**
  - Automatically resolves the active language dictionary pointer at runtime instead of relying solely on the hardcoded English pointer (`0x08B5D010`).
- **Safer custom song loading & preview fallback:**
  - Prevents NULL-pointer crashes on instrumental / empty tracks (`0` gems or `0` bars).
  - Clamps UI solo slots (`MAX_UI_SOLOS = 4`) and validates metadata bounds.
  - Automatic `_PREVIEW.AT3` fallback to `CONSTANTMOTION_PREVIEW.AT3` if a custom song is missing its preview audio, preventing song-select hangs.
- **Configuration & diagnostics (`UnpluggedDeluxe.ini`):**
  - Optional INI file in the plugin folder for logging (`UnpluggedDeluxe.log` / `UDBootstrap.log`), heap size/mode, custom `MUSIC/` folder override, and hex hook overrides for testing other regions (`ULES01243`, `ULES01242`, `ULUS10467`).
  - Automatic `ms0:/` and `ef0:/` (PSP Go) detection and MIPS opcode validation before patching.
- **Reproducible builds:**
  - Self-contained `build.py` + GitHub Actions workflow (`.github/workflows/build.yml`) that builds both `.prx` modules and packages both `.zip` archives.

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

#### Custom Song Installation

> **WARNING:** Back up your save file before installing custom songs.

You need **YOURENOROCKNROLLFUN** and a template DLC (recommended: **CONSTANTMOTION**, 06:57 length) inside `ms0:/PSP/GAME/ULUS10418/MUSIC/` (or `PPSSPP/PSP/GAME/ULUS10418/MUSIC/`).

1. Duplicate `CONSTANTMOTION/` and rename the folder with a **`Z`** prefix (e.g. `ZMYSONG/`).
2. Remove `CONSTANTMOTION.ATM`, and copy your `ZMYSONG.ATM` and `ZMYSONG.rbu` into `ZMYSONG/` (matching the folder name in **UPPERCASE**).
3. Rename or provide `ZMYSONG_PREVIEW.AT3` (if missing, `v2.1.0-fork` automatically falls back to `CONSTANTMOTION_PREVIEW.AT3`).

Expected folder layout:
```text
PSP/GAME/ULUS10418/MUSIC/ZMYSONG/
├── TEXT/
├── BEATMATCH.STR.EDAT
├── JB000466.STR.EDAT
├── JS000466.STR.EDAT
├── ZMYSONG.ATM
├── ZMYSONG.rbu
└── ZMYSONG_PREVIEW.AT3   (optional in v2.1.0-fork; falls back automatically)
```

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

### Mejoras de este Fork (`v2.1.0-fork`)

- **Corrige el congelamiento y apagón en el primer logo en PSP real:**
  - Reemplaza `PSP_HEAP_SIZE_MAX()` por `PSP_HEAP_SIZE_KB(0)` para que newlib no agote la partición de RAM de usuario del juego.
  - Incluye un cargador kernel de código abierto (`bootstrap/` -> `UDBootstrap.prx`) que espera de forma limpia al módulo `"rockband"` y carga `UnpluggedDeluxe.prx` en la zona alta de RAM de usuario (`PSP_SMEM_High`) sin fragmentar el heap del juego.
  - Umbral inteligente de memoria: solo pre-reserva el heap de customs en el arranque cuando está activo Extra Memory / High Memory Layout (`>= 28 MB` libres), y difiere la reserva hasta cargar la canción en modo estándar de `24 MB`.
- **Soporte multiidioma (Español, Inglés, Francés, Alemán e Italiano):**
  - Resuelve automáticamente el puntero del diccionario activo en tiempo de ejecución en lugar de depender únicamente del puntero fijo de inglés (`0x08B5D010`).
- **Carga más segura de canciones custom y respaldo automático de preview:**
  - Evita cierres por punteros `NULL` en pistas vacías o canciones instrumentales (`0` gemas o `0` barras).
  - Limita de forma segura los slots de solos en la interfaz (`MAX_UI_SOLOS = 4`) y valida los límites de metadatos.
  - Fallback automático de `_PREVIEW.AT3` hacia `CONSTANTMOTION_PREVIEW.AT3` cuando falta el audio de vista previa de una custom, evitando bloqueos en la pantalla de selección de canciones.
- **Configuración y logs de diagnóstico (`UnpluggedDeluxe.ini`):**
  - Archivo INI opcional en la carpeta del plugin para habilitar logs (`UnpluggedDeluxe.log` / `UDBootstrap.log`), ajustar el tamaño/modo de heap, cambiar la carpeta `MUSIC/` y probar offsets en hexadecimal para otras regiones (`ULES01243`, `ULES01242`, `ULUS10467`).
  - Detección automática de `ms0:/` y `ef0:/` (PSP Go) y validación de opcodes MIPS antes de aplicar parches en memoria.
- **Compilación reproducible:**
  - Script autocontenido `build.py` + workflow de GitHub Actions (`.github/workflows/build.yml`) que compila ambos `.prx` y empaqueta ambos `.zip`.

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

#### Instalación de una Canción Custom

> **ADVERTENCIA:** Haz una copia de seguridad de tu partida guardada (*save*) antes de instalar canciones custom.

Necesitas tener el DLC **YOURENOROCKNROLLFUN** y un DLC plantilla (se recomienda **CONSTANTMOTION**, de 06:57 de duración) dentro de `ms0:/PSP/GAME/ULUS10418/MUSIC/` (o `PPSSPP/PSP/GAME/ULUS10418/MUSIC/`).

1. Duplica la carpeta `CONSTANTMOTION/` y renómbrala con el prefijo **`Z`** (por ejemplo, `ZMICANCION/`).
2. Elimina `CONSTANTMOTION.ATM` y copia tus archivos `ZMICANCION.ATM` y `ZMICANCION.rbu` dentro de `ZMICANCION/` (con el mismo nombre de la carpeta en **MAYÚSCULAS**).
3. Renombra o coloca `ZMICANCION_PREVIEW.AT3` (si falta, `v2.1.0-fork` usará automáticamente `CONSTANTMOTION_PREVIEW.AT3` como respaldo).

Estructura esperada de la carpeta:
```text
PSP/GAME/ULUS10418/MUSIC/ZMICANCION/
├── TEXT/
├── BEATMATCH.STR.EDAT
├── JB000466.STR.EDAT
├── JS000466.STR.EDAT
├── ZMICANCION.ATM
├── ZMICANCION.rbu
└── ZMICANCION_PREVIEW.AT3   (opcional en v2.1.0-fork; usa fallback automático)
```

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
