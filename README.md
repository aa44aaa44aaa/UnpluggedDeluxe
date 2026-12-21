# Unplugged Deluxe (Improved Fork)

> This project is not affiliated with or endorsed by Harmonix, MTV Games, EA, or any other official entity associated with Rock Band. It is a fan-made utility for educational and personal use only.
>
> **Upstream Attribution & Licensing Note:** This repository is a fork of [maodus/UnpluggedDeluxe](https://github.com/maodus/UnpluggedDeluxe). All credit for the original reverse engineering, hooks, `.rbu` format, and plugin design goes to **maodus** and the contributors listed in Acknowledgements. Because the upstream repository does not specify an open-source license, this fork preserves upstream attribution without asserting a different license over upstream code.

A PSP / PPSSPP plugin that enables custom songs in **Rock Band Unplugged** (`ULUS10418`, US ISO CRC32 `FC17DAFF`), refactored for better stability on real PSP hardware (ARK-4, PRO-C, LME, Adrenaline), multi-language support, simpler setup, and built-in diagnostics.

---

## What's Improved in This Fork (`v2.1.0-fork`)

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

---

## Plugin Installation

### PSP (Real Hardware — ARK-4 / PRO-C / LME / PS Vita Adrenaline)

1. Make sure you have an up-to-date CFW with NoDRM enabled (ARK-4 includes built-in NoDRM; on PRO-C/LME install [nploader_mod](https://github.com/lusid1/nploader_mod)).
2. Extract **`PSP-UnpluggedDeluxe.zip`** so that the `UnpluggedDeluxe` folder is located at:
   ```
   ms0:/SEPLUGINS/UnpluggedDeluxe/
   ├── UDBootstrap.prx
   ├── UnpluggedDeluxe.prx
   └── UnpluggedDeluxe.ini
   ```
   *(PSP Go internal storage `ef0:/SEPLUGINS/UnpluggedDeluxe/` is also supported automatically.)*
3. Enable **only** `UDBootstrap.prx` for `ULUS10418`:
   - **ARK-4** (`ms0:/SEPLUGINS/PLUGINS.TXT`):
     ```
     ULUS10418, ms0:/SEPLUGINS/UnpluggedDeluxe/UDBootstrap.prx, on
     ```
   - **PRO-C / LME** (`ms0:/SEPLUGINS/GAME.TXT`):
     ```
     ms0:/SEPLUGINS/UnpluggedDeluxe/UDBootstrap.prx 1
     ```
4. **Recommended CFW settings (PSP 2000/3000/Go/Vita):**
   - **CPU Clock in Games:** `Auto` or `Balanced` (avoid forcing Overclock if you experience instability at boot).
   - **Extra Memory / Force High Memory Layout:** `On` / `Forced` if available for ~47 MB free user RAM headroom.
5. Launch Rock Band Unplugged. Diagnostic logs are written to `UDBootstrap.log` and `UnpluggedDeluxe.log` in the plugin folder.

### PPSSPP (Emulator)

1. Extract **`PPSSPP-UnpluggedDeluxe.zip`** into your PPSSPP `PSP/PLUGINS/` directory so you have:
   ```
   PSP/PLUGINS/UnpluggedDeluxe/
   ├── UnpluggedDeluxe.prx
   ├── plugin.ini
   └── UnpluggedDeluxe.ini
   ```
2. Launch Rock Band Unplugged (`ULUS10418`).

---

## Custom Songs

- Custom audio (`.ATM`): see [maodus/ATMTool](https://github.com/maodus/ATMTool).
- Custom charts/metadata (`.rbu`): see [maodus/mid2rbu](https://github.com/maodus/mid2rbu).
- If you want to disable solo phrases on custom tracks, enable **No Solos** in-game (`Extras -> Modify Game`).

### Custom Song Installation

> **WARNING:** Back up your save file before installing custom songs.

You need **YOURENOROCKNROLLFUN** and a template DLC (recommended: **CONSTANTMOTION**, 06:57 length) inside `ms0:/PSP/GAME/ULUS10418/MUSIC/` (or `PPSSPP/PSP/GAME/ULUS10418/MUSIC/`).

1. Duplicate `CONSTANTMOTION/` and rename the folder with a **`Z`** prefix (e.g. `ZMYSONG/`).
2. Remove `CONSTANTMOTION.ATM`, and copy your `ZMYSONG.ATM` and `ZMYSONG.rbu` into `ZMYSONG/` (matching the folder name in **UPPERCASE**).
3. Rename or provide `ZMYSONG_PREVIEW.AT3` (if missing, `v2.1.0-fork` automatically falls back to `CONSTANTMOTION_PREVIEW.AT3`).

Expected folder layout:
```
PSP/GAME/ULUS10418/MUSIC/ZMYSONG/
├── TEXT/
├── BEATMATCH.STR.EDAT
├── JB000466.STR.EDAT
├── JS000466.STR.EDAT
├── ZMYSONG.ATM
├── ZMYSONG.rbu
└── ZMYSONG_PREVIEW.AT3   (optional in v2.1.0-fork; falls back automatically)
```

---

## Building from Source

Requires the [pspdev](https://github.com/pspdev/pspdev) toolchain (`psp-gcc`, `psp-fixup-imports`, `psp-prxgen`):

```bash
python3 build.py
```

Outputs:
- `build/UnpluggedDeluxe.prx`
- `build/UDBootstrap.prx`
- `dist/PSP-UnpluggedDeluxe.zip`
- `dist/PPSSPP-UnpluggedDeluxe.zip`

---

## Acknowledgements

- **[maodus](https://github.com/maodus/UnpluggedDeluxe)** — original UnpluggedDeluxe, ATMTool, mid2rbu, and RBUTool.
- MiloHax Discord server.
- Contributors of the RB3 decompilation effort.
