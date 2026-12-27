# ⚡ Unplugged Deluxe

**[Español](#español)** | **[English](#english)**

---

<a id="español"></a>

## Español

> Este proyecto no está afiliado ni respaldado por Harmonix, MTV Games, EA ni ninguna otra entidad oficial asociada a Rock Band. Es una utilidad creada por fans únicamente para uso educativo y personal.
>
> **Atribución y nota de licencia:** Este proyecto nació a partir de [maodus/UnpluggedDeluxe](https://github.com/maodus/UnpluggedDeluxe). Todo el crédito por la ingeniería inversa original, los hooks iniciales, el formato `.rbu` y el diseño base del plugin corresponde a **maodus** y a los colaboradores mencionados en los Agradecimientos. Dado que el repositorio original no especifica una licencia open-source explícita, este proyecto conserva la atribución original sin imponer una licencia distinta sobre el código heredado. El módulo multijugador (`rbmulti/`, portado a USA `ULUS10418`) conserva su licencia MIT original de **mabifield**.

Suite completa para **Rock Band Unplugged** (`ULUS10418`, ISO USA con CRC32 `FC17DAFF`) en **PSP real** (ARK-4, PRO-C, LME, PS Vita Adrenaline) y **PPSSPP**: canciones personalizadas (*customs*) en modo **0-DLC**, editor visual **RBU Studio**, **multijugador LAN/Wi-Fi de 2 jugadores**, modo práctica, capturas de pantalla integradas y logo animado en neón-cian **UNPLUGGED ⚡ DELUXE**.

![Intro del rayo eléctrico encendiendo el logo UNPLUGGED DELUXE](docs/img/titulo-rayo.jpg)

### Capturas de Pantalla

| Pantalla de Inicio (`UNPLUGGED ⚡ DELUXE`) | Menú Principal + Multijugador Nativo |
|---|---|
| ![Logo UNPLUGGED DELUXE en pantalla de inicio](docs/img/titulo.jpg) | ![Menú principal con logo neón y fila MULTIJUGADOR](docs/img/menu.jpg) |

| Canciones Custom 0-DLC con Ícono ⚡ | Multijugador Online Oficial (Salas 4 dígitos) |
|---|---|
| ![Lista de canciones custom con ícono neón-cian](docs/img/customs.jpg) | ![Lobby Multijugador Online con salas abiertas y código de 4 dígitos](docs/img/online.jpg) |

| Reparto de la Banda (COOP / VERSUS) | Editor de Efectos del Caos |
|---|---|
| ![Reparto de la banda estilo nativo Rock Band Unplugged](docs/img/reparto.jpg) | ![Editor de efectos del caos estilo nativo](docs/img/caos.jpg) |

| RBU Studio — Importador y 5 Stems | RBU Studio — Editor Visual de 4 Carriles |
|---|---|
| ![Importador RBU Studio](docs/img/rbu-studio.jpg) | ![Editor visual 4 carriles RBU Studio](docs/img/rbu-studio-editor.jpg) |

### Novedades y Mejoras (`v2.8.0`)

- **Multijugador Online por Internet (Salas con Código de 4 Dígitos + Lista de Salas Abiertas + Servidor Oficial) (`v2.8.0`):**
  - Juega **PSP real ↔ PPSSPP**, **PSP ↔ PSP** o **PPSSPP ↔ PPSSPP** por Internet **sin VPN, sin ZeroTier y sin abrir puertos en tu casa** gracias al servidor oficial de salas y relay UDP incluido por defecto (`155.181.159.83:19733`, alojado en Oracle Cloud Santiago).
  - Crea una **sala pública** (aparece en vivo en `SALAS ABIERTAS`) o una **sala privada** con código de 4 dígitos, o únete con un clic. Incluye UDP *hole punching* P2P automático + fallback transparente a relay (incluyendo envío de canciones custom) y botón **`□ SERVIDOR`** in-game + código del servidor ([server/](server/)) por si quieres alojar tu propio servidor privado.
- **Interfaz Multijugador Oficial en Vivo, Pausa Nativa y Transición del Tigre/León (`v2.8.0`):**
  - Nuevo motor de tema en tiempo real ([rbu_theme.inc](rbmulti/src/rbu_theme.inc)) que lee **directamente desde la RAM del juego** las texturas oficiales (tigre/león del menú principal con ojos dorados latiendo, tentáculos azul-petróleo, damasco de `QuickPlaySelect`, esquinas florales, cenefas de encaje, caja de contador con filigranas, barra de desplazamiento metálica, cintas barrocas y diálogos `ConfirmationPopup`/`Loading`) y las **fuentes tipográficas oficiales** (título gótico Rock Band, lista condensada, barra de ayuda e iconos oficiales de botones PlayStation `○ × △ □ ◀ ▶ L R`), **sin redistribuir activos del juego ni consumir RAM estática adicional en PSP real**.
  - **Pausa nativa integrada (`EN PAUSA`):** en vez de un popup externo, modifica en vivo las filas del propio `PauseMenu` oficial del juego dejando únicamente `REANUDAR`, `CONTROLES` y `ABANDONAR` (con `○` para volver al juego).
  - **Transición oficial con el Tigre/León:** cubre limpiamente el paso hacia selección de canciones y carga de partida (incluso en perfiles nuevos descartando automáticamente *"¿Aprender a jugar?"*), y corrige el solapamiento del título nativo `MULTIJUGADOR` en USA `ULUS10418`.

- **Logo Animado en Neón-Cian `UNPLUGGED ⚡ DELUXE` en Pantalla de Inicio y Menú Principal (`v2.8.0`):**
  - Borra en memoria el texto rojo original *"UNPLUGGED"* (oscureciendo los rojos de la paleta CLUT en RAM, sin modificar la ISO ni redistribuir archivos del juego) y renderiza por GPU PSP un letrero de neón-cian con rayo eléctrico **UNPLUGGED ⚡ DELUXE** usando atlas SDF propios (`tools/gen_neon_deluxe.py`).
  - **Pantalla de inicio (`StartScreen`):** animación de arranque con caída de rayo eléctrico neón-cian, onda expansiva, temblor cinético, arcos eléctricos y encendido progresivo del letrero (100% autocontenido, sin archivos externos).
  - **Menú principal (`MainMenu`):** letrero sincronizado con la posición y opacidad del logo oficial, con zumbido de neón, parpadeo letra a letra y chispas eléctricas cian saliendo del rayo ⚡.
- **Multijugador 2 Jugadores LAN/Wi-Fi para USA `ULUS10418` — PSP Real ↔ PPSSPP y PPSSPP ↔ PPSSPP (`rbmulti/`, MIT) (`v2.7.0`):**
  - Port completo de [mabifield/overplugged-multiplayer](https://github.com/mabifield/overplugged-multiplayer) (`rbmulti v12`, licencia MIT preservada en `rbmulti/LICENSE`) a **USA `ULUS10418`** con las ~45 direcciones verificadas contra volcado RAM de `ULUS10418`, manteniendo compatibilidad total de protocolo UDP (`puertos 19733/19734`, `v12`) con `rbmulti` EUR.
  - **Integración nativa con `UnpluggedDeluxe` 0-DLC:** expone el puente `RBCA` (`ud_api_refresh`), resuelve IDs acortados de 18 caracteres en `CUSTOMS/`, omite escribir `BEATMATCH.STR.EDAT` (~6 MB ahorrados por canción recibida) y recarga customs recién transferidas al vuelo sin reiniciar el juego.
  - **Estabilidad para PSP real (probado de principio a fin PSP real ↔ PC PPSSPP):**
    - `UDBootstrap.prx` carga automáticamente `rbmulti.prx` (opcional) en `PSP_SMEM_High` justo después de `UnpluggedDeluxe.prx` sin tocar `GAME.txt`.
    - `build.py` marca los imports `sceNet`, `sceNetInet`, `sceNetApctl` y `sceAtrac3plus` como *late-bind* (`0x4009`) para carga limpia en firmware real.
    - Reserva temprana de `1280 KB` (`RBM_NET_RSV`) liberada al abrir red (evita `0x800208D9`/`0x80020190` tras el heap de RBU), pool `sceNetInit(0x40000)` de `256 KB`, backoff ante `ENOBUFS (105)` y control de retransmisiones para partidas completas sin cortes en Wi-Fi real (recomendado: desactivar *Modo ahorro de energía WLAN* en PSP y usar Wi-Fi 2,4 GHz `802.11 b/g/n`, `20 MHz`, `WPA2-AES` con ARK-4 WPA2).
    - Detección dinámica de carpeta (`ms0:/SEPLUGINS/...`, `ef0:/SEPLUGINS/...`, `ms0:/PSP/PLUGINS/...`), autodetección de perfil Wi-Fi (`1..5`) y `rbmulti.ini` opcional (`peer_ip`, `port_offset`, `peer_port_offset`, `apctl_slot`) para jugar por VPN/Internet o probar 2 instancias en la misma PC.
- **Corrección de Crash por Nombres Largos y Más RAM Libre (`v2.6.1`):**
  - Genera automáticamente IDs virtuales cortos de máximo 18 caracteres alfanuméricos (menores que el oficial `YOURENOROCKNROLLFUN` de 19 chars) redirigidos por VFS a tu carpeta real — elimina los pitidos/apagones en Quickplay y freezes al abrir `.ATM` en canciones con nombres de carpeta largos (`25+` caracteres), ¡sin renombrar carpetas!
  - Heap por defecto reducido de 512 KB a 320 KB (`UnpluggedDeluxe.ini`), liberando +192 KB extra de RAM de usuario para `sceAtrac` en PSP real.
- **Efectos de Pantalla `BEATMATCH` en RAM (`RBFX`) y Corrección Oficial de `GameGem`, Solos y Compases (`v2.6.0`):**
  - Bloque opcional y retrocompatible `RBFX` al final del `.RBU` que parchea en RAM la tabla de scripts del `BEATMATCH` (`0x096E5280`) sin gastar heap extra — limpia los filtros aleatorios heredados de `AQUALUNG` e inyecta cualquiera de los 13 efectos verificados (`fx38`–`fx52`: VHS, Visión Nocturna, Sepia, B&N, Negativo, Motion Blur, Caleidoscopio, etc.) en modo 0-DLC de 2 archivos.
  - Empaquetado oficial de `GameGem` (`dur_ms`, `dur_ms+94`, `dur_ticks`, byte HOPO/alternancia, flags oficiales de solo y conteo por botones en acordes) e índices reales de `MeasureChange.measure` para corregir compases/frases larguísimos y solos.
- **RBU Studio Pro (`tools/rbu_studio/`):**
  - **Editor visual de Frases (`BarInfo`), Tempo/Compás y Efectos FX:** cortar/unir frases con un clic, auto-cortar compases lentos/largos, marcadores de BPM/métrica y pista dedicada de efectos de pantalla.
  - **Pulidor PSP estilo Harmonix (`chart_polisher.py`):** alternancia de manos Viterbi en tramos rápidos (`≤ 150 ms`), arreglo de acordes `← + ↑` en el D-pad, humanizador Experto (*The Trooper* / oficiales p99), repartidor de repeticiones y simplificador de 5 niveles.
  - **Importador de paquetes Rock Band 3 Xbox 360 CON (`.rb3con`) (`rb3con_importer.py`):** lector STFS + `songs.dta` en Python puro y separación de `.mogg` multicanal sin cifrar (`0x0A`) con `ffmpeg`.
  - **Productividad y Sincronización de Audio:** Deshacer/Rehacer (`Ctrl+Z`/`Ctrl+Y`), Seleccionar/Copiar/Pegar/Borrar (`Ctrl+C`/`Ctrl+V`), **Offset de audio (ms)** en vivo con botón *"Cabezal → 1ª nota"* horneado al `.ATM`, volumen en el juego (`-12` a `+12 dB`) y subida binaria directa de `.flac` (incluyendo 24-bit/96 kHz) con preview automático para navegador.
- **Ícono Exclusivo de Rayo Neón-Cian ⚡ para Canciones Custom (`IconsSM-0`):**
  - Inyecta dinámicamente un ícono circular 20×20 estilo Rock Band con aro neón-cian y rayo blanco ⚡ directamente en el atlas de sprites y paleta `IconsSM-0` del juego en tiempo de ejecución (configurable con `custom_icon = 1` en `UnpluggedDeluxe.ini`).
  - Los nombres de artista se muestran completos y limpios por defecto (`custom_tag_mode = 0`, con la etiqueta `[CUSTOM]` opcional aún configurable).
- **Capturas de Pantalla Integradas sin Tearing (Botón `♪` Corchea + Aviso en Pantalla):**
  - Presiona el botón físico de la **Corchea (`♪`)** en tu PSP (o `L + R + SELECT` en PPSSPP) en cualquier momento para guardar un `.bmp` nítido de 480×272 en `ms0:/PICTURE/UnpluggedDeluxe/RBU_xxx.bmp` mediante captura atómica en VBlank, con un aviso neón-cian en pantalla al terminar.
- **Modo 0-DLC y 0-NPDRM real (sin DLCs oficiales, sin carpeta `MUSIC/`, sin `nploader`):**
  - Solo crea una carpeta en `ms0:/PSP/GAME/ULUS10418/CUSTOMS/<NombreCancion>/` y coloca tu `.ATM` + `.RBU` (y opcional `.AT3` de preview): funciona incluso **sin carpeta `MUSIC/`** y **sin ningún DLC oficial instalado**.
  - Redirección VFS + bypass NPDRM (`sceIoOpenAsync` / `sceIoOpen` / `sceIoGetstat` / `sceIoDopen` / `sceIoIoctl` / `sceNpDrmEdataSetupKey` / `sceNpDrmEdataGetDataSize`) que carga `BEATMATCH.STR` directo desde `disc0:` (`AQUALUNG`) en modo plano, muestra los customs desbloqueados en Quickplay al instante (incluso sin "Desbloquear todas las canciones") y calcula dinámicamente los offsets del diccionario para cualquier cantidad de DLCs.
  - Totalmente retrocompatible con carpetas antiguas `MUSIC/Z*` y DLCs instalados.
- **Duración exacta, puntajes independientes y cortes reales de 1★–5★ / Estrellas Doradas:**
  - Calcula automáticamente la duración real desde el `.RBU` y parchea `track_root + 0x124` (`song_end_ms`) en memoria (adiós al límite de 06:57 — probado en canciones de más de 7 minutos).
  - IDs de guardado deterministas (FNV-1a) para que cada custom mantenga su propio puntaje y estrellas sin colisiones.
  - Recalcula automáticamente los 6 umbrales de estrellas (`track_root + 0x30C..0x320` y `+0x304`) en proporción a las notas y sustains reales de cada custom.
- **Reubicación completa de las 3 tablas de diccionario (`d1` / `d2` / `d3`) y etiqueta `[CUSTOM]` opcional:**
  - Etiqueta opcional (`custom_tag` / `custom_tag_mode`) en `UnpluggedDeluxe.ini` (por defecto `0` al contar con el ícono exclusivo de rayo ⚡).
  - Reubica **las tres** tablas paralelas del diccionario (`+0x00`, `+0x30`, `+0x60`) a buffers propios en cero, eliminando los congelamientos en Quickplay con 2 o más customs y en modo 0-DLC.
- **Pipeline de audio open-source en RBU Studio (`tools/rbu_studio/`):**
  - Codificación completa de `.ATM` multipista (5 stems independientes en ATRAC3 66 kbps `0x0270`, 3 bandas QMF) y `_PREVIEW.AT3` estéreo ATRAC3+ (`0xFFFE`) usando `atracdenc` open-source + `ffmpeg` (sin depender de `at3tool.exe` de Sony) con encriptación HC-128 en Python puro.
- **Corrige el congelamiento y apagón en el primer logo en PSP real:**
  - `PSP_HEAP_SIZE_KB(0)`, cargador kernel open-source `UDBootstrap.prx` (`PSP_SMEM_High`) y umbral inteligente 24 MB / 52 MB (`>= 28 MB`).
- **Soporte multiidioma (Español, Inglés, Francés, Alemán e Italiano):**
  - Resuelve automáticamente el puntero del diccionario activo en tiempo de ejecución (probado en PSP 3010 real tanto en inglés como en español).
- **Carga más segura y validador en PC (`tools/check_customs.py`):**
  - Evita crasheos por `NULL` en pistas vacías/instrumentales (`0` gemas o `0` barras), limita los solos de UI (`MAX_UI_SOLOS = 4`), opción `disable_solos = 1`, fallback automático de preview y script validador/instalador en Python.

### Instalación del Plugin

#### PSP (Consola real — ARK-4 / PRO-C / LME / PS Vita Adrenaline)

1. Asegúrate de usar un CFW actualizado con NoDRM activo (ARK-4 ya incluye NoDRM integrado; en PRO-C/LME instala [nploader_mod](https://github.com/lusid1/nploader_mod)).
2. Descomprime **`PSP-RBMulti-US.zip`** (paquete completo con customs + multijugador + práctica + logo neón `UNPLUGGED ⚡ DELUXE`) o **`PSP-UnpluggedDeluxe.zip`** (solo customs) de modo que la carpeta `UnpluggedDeluxe` quede en:
   ```text
   ms0:/SEPLUGINS/UnpluggedDeluxe/
   ├── UDBootstrap.prx
   ├── UnpluggedDeluxe.prx
   ├── rbmulti.prx          (opcional: multijugador, modo práctica y logo neón)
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

1. Descomprime **`PPSSPP-UnpluggedDeluxe.zip`** y **`PPSSPP-RBMulti-US.zip`** dentro de la carpeta `PSP/PLUGINS/` de PPSSPP:
   ```text
   PSP/PLUGINS/
   ├── UnpluggedDeluxe/
   │   ├── UnpluggedDeluxe.prx
   │   ├── plugin.ini
   │   └── UnpluggedDeluxe.ini
   └── rbmulti/
       ├── rbmulti.prx
       ├── plugin.ini
       └── LICENSE
   ```
2. Inicia Rock Band Unplugged (`ULUS10418`).

### Canciones Personalizadas (Customs)

- Audio personalizado (`.ATM`): revisa [maodus/ATMTool](https://github.com/maodus/ATMTool) o usa **RBU Studio** incluido en este repositorio.
- Charts y metadatos (`.rbu`): revisa [maodus/mid2rbu](https://github.com/maodus/mid2rbu) o usa **RBU Studio**.
- Si prefieres desactivar las frases de solo en canciones custom, activa **No Solos** dentro del juego (`Extras -> Modify Game`).

#### Instalación de una Canción Custom (Modo directo 0-DLC)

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

- Importa carpetas de Clone Hero / YARG / RhythmVerse (`song.ini` + `.mid` o `.chart`), paquetes `.rb3con` y archivos `.RBU` existentes.
- Reducción inteligente de 5 → 4 carriles para PSP, mapeo melódico de voces, y generación automática de Easy/Medium/Hard y Overdrive.
- Editor visual HTML5 Canvas de 4 carriles con forma de onda, reproducción Web Audio, metrónomo, grabación en vivo al ritmo (`A S D F` / `1 2 3 4`), sustains, Overdrive, Solos, Frases y Efectos FX.
- Encriptador/desencriptador `.ATM` HC-128 integrado en Python puro y validador de códec ATRAC3 (`0x0270`, 66 kbps).

### Compilar desde el Código Fuente

Requiere el toolchain [pspdev](https://github.com/pspdev/pspdev) (`psp-gcc`, `psp-fixup-imports`, `psp-prxgen`):

```bash
python3 build.py
```

Archivos generados:
- `build/UnpluggedDeluxe.prx`
- `build/UDBootstrap.prx`
- `build/rbmulti.prx`
- `dist/PSP-UnpluggedDeluxe.zip`
- `dist/PPSSPP-UnpluggedDeluxe.zip`
- `dist/PSP-RBMulti-US.zip` (paquete completo para PSP real con `UDBootstrap.prx` + `UnpluggedDeluxe.prx` + `rbmulti.prx`)
- `dist/PPSSPP-RBMulti-US.zip` (plugin acompañante multijugador + práctica + logo neón para PPSSPP)

### Agradecimientos

- **[maodus](https://github.com/maodus/UnpluggedDeluxe)** — autor original de UnpluggedDeluxe, ATMTool, mid2rbu y RBUTool.
- **[mabifield/overplugged](https://github.com/mabifield/overplugged)** y **[mabifield/overplugged-multiplayer](https://github.com/mabifield/overplugged-multiplayer)** (MIT) — autor original de `rbmulti` (portado a USA `ULUS10418` + hardware PSP real), técnica de borrado de paleta y letrero neón SDF en RAM, hallazgos de la VM de efectos de pantalla en `BEATMATCH`, documentación de campos oficiales de `GameGem`, algoritmos de alternancia de manos/humanizador PSP y notas de formato STFS/DTA `.rb3con`.
- Servidor de Discord MiloHax.
- Colaboradores del proyecto de decompilación de RB3.

---

<a id="english"></a>

## English

> This project is not affiliated with or endorsed by Harmonix, MTV Games, EA, or any other official entity associated with Rock Band. It is a fan-made utility for educational and personal use only.
>
> **Attribution & Licensing Note:** This project builds upon [maodus/UnpluggedDeluxe](https://github.com/maodus/UnpluggedDeluxe). All credit for the original reverse engineering, hooks, `.rbu` format, and base plugin design goes to **maodus** and the contributors listed in Acknowledgements. Because the original repository does not specify an open-source license, this project preserves attribution without asserting a different license over inherited upstream code. The multiplayer module (`rbmulti/`, ported to USA `ULUS10418`) preserves its original MIT license from **mabifield**.

All-in-one suite for **Rock Band Unplugged** (`ULUS10418`, US ISO CRC32 `FC17DAFF`) on **real PSP hardware** (ARK-4, PRO-C, LME, PS Vita Adrenaline) and **PPSSPP**: true **0-DLC** custom songs, **RBU Studio** visual 4-lane editor, **2-player LAN/Wi-Fi multiplayer**, practice mode, tear-free built-in screenshots, and an animated neon-cyan **UNPLUGGED ⚡ DELUXE** game logo.

![Boot lightning strike igniting the UNPLUGGED DELUXE neon logo](docs/img/titulo-rayo.jpg)

### Screenshots

| Title Screen (`UNPLUGGED ⚡ DELUXE`) | Main Menu + Native Multiplayer Row |
|---|---|
| ![Title screen neon logo](docs/img/titulo.jpg) | ![Main menu with neon logo and MULTIPLAYER row](docs/img/menu.jpg) |

| 0-DLC Custom Songs with ⚡ Badge | 2-Player LAN / Wi-Fi Multiplayer (Native UI) |
|---|---|
| ![Custom songs with neon-cyan lightning icon](docs/img/customs.jpg) | ![Native-styled 2-player LAN/Wi-Fi lobby](docs/img/multijugador.jpg) |

| Band Setup (COOP / VERSUS) | Chaos Effects Editor |
|---|---|
| ![Native Rock Band Unplugged band setup screen](docs/img/reparto.jpg) | ![Native-styled chaos effects editor](docs/img/caos.jpg) |

| RBU Studio — Importer & 5-Stem Pipeline | RBU Studio — 4-Lane Visual Highway Editor |
|---|---|
| ![RBU Studio Importer](docs/img/rbu-studio.jpg) | ![RBU Studio 4-Lane Visual Editor](docs/img/rbu-studio-editor.jpg) |

### What's New & Improved (`v2.8.0`)

- **Authentic In-RAM Official Rock Band Unplugged Multiplayer UI (Live Official Graphics & Fonts) (`v2.8.0`):**
  - New runtime theme engine ([rbu_theme.inc](rbmulti/src/rbu_theme.inc)) reads the game's own official textures directly from PSP RAM (teal tentacles, `QuickPlaySelect` damask panels, blue floral corners, lace trim borders, ornate swirl counter boxes, metallic scrollbar pillar, baroque ribbons, and `ConfirmationPopup` dialog bands) alongside the **official game fonts** (gothic Rock Band header font, condensed list font, help bar font, and official PlayStation button glyphs `○ × △ □ ◀ ▶ L R`) — **zero redistributed game assets and zero extra static RAM overhead on real PSP**.
  - Also fixes the USA `ULUS10418` native `MULTIJUGADOR` header overlap animation.

- **Animated Neon-Cyan `UNPLUGGED ⚡ DELUXE` In-Game Logo on Title & Main Menu (`v2.8.0`):**
  - Erases the stock red *"UNPLUGGED"* text directly in RAM (darkening red CLUT entries without modifying the ISO or redistributing game assets) and renders a PSP-GPU neon-cyan + lightning **UNPLUGGED ⚡ DELUXE** sign from custom SDF atlases (`tools/gen_neon_deluxe.py`).
  - **Title Screen (`StartScreen`):** self-contained boot lightning-strike intro with cyan-white shockwave, kinetic screen shake, crackling surface arcs, and progressive neon tube ignition.
  - **Main Menu (`MainMenu`):** tracks the official logo's animated position and alpha every frame with live neon hum, letter-by-letter flicker, and electric cyan sparks shooting from the ⚡ bolt.
- **2-Player LAN/Wi-Fi Multiplayer for USA `ULUS10418` — Real PSP ↔ PPSSPP & PPSSPP ↔ PPSSPP (`rbmulti/`, MIT) (`v2.7.0`):**
  - Full port of [mabifield/overplugged-multiplayer](https://github.com/mabifield/overplugged-multiplayer) (`rbmulti v12`, MIT license preserved in `rbmulti/LICENSE`) to **USA `ULUS10418`** with all ~45 EBOOT addresses verified against decrypted `ULUS10418` RAM, keeping 100% UDP wire-protocol compatibility (`ports 19733/19734`, `v12`) with EUR `rbmulti`.
  - **Seamless `UnpluggedDeluxe` 0-DLC Integration:** exposes the `RBCA` hot-refresh bridge (`ud_api_refresh`), resolves 18-character shortened custom IDs in `CUSTOMS/`, skips writing `BEATMATCH.STR.EDAT` (~6 MB saved per received song), and reloads received customs live without restarting the game!
  - **Real PSP Hardware Hardening (tested end-to-end Real PSP ↔ PC PPSSPP):**
    - `UDBootstrap.prx` automatically loads optional `rbmulti.prx` into `PSP_SMEM_High` right after `UnpluggedDeluxe.prx` (no `GAME.txt` changes needed).
    - `build.py` marks `sceNet`, `sceNetInet`, `sceNetApctl`, and `sceAtrac3plus` imports as late-binding weak (`0x4009`) so real PSP `loadcore` loads `rbmulti.prx` cleanly before `sceUtilityLoadNetModule`.
    - Early `1280 KB` user-RAM reservation (`RBM_NET_RSV`) released right before `inet_up()` prevents `0x800208D9`/`0x80020190` (`NO_MEMORY`) after RBU claims its heap, with a `256 KB` `sceNetInit(0x40000)` pool, `ENOBUFS (105)` backoff, and 30 Hz retransmit pacing for rock-solid real-PSP Wi-Fi stability.
    - Runtime plugin directory detection (`ms0:/SEPLUGINS/...`, `ef0:/SEPLUGINS/...`, `ms0:/PSP/PLUGINS/...`), automatic Infrastructure Wi-Fi slot detection (`1..5`), and optional `rbmulti.ini` (`peer_ip`, `port_offset`, `peer_port_offset`, `apctl_slot`) for VPN/Internet play or 2-instance localhost testing.
- **Long-Name Stack Overflow Fix & Extra Free RAM Headroom (`v2.6.1`):**
  - Automatically generates compact, deterministic 18-character alphanumeric virtual IDs (shorter than stock 19-char `YOURENOROCKNROLLFUN`) mapped transparently via VFS to your actual folder on disk — fixes Quickplay audio-beep freezes and `.ATM` load crashes on customs with long folder names (`25+` chars) without renaming any folders!
  - Lowered default custom heap from 512 KB to 320 KB (`UnpluggedDeluxe.ini`), freeing +192 KB extra user RAM for `sceAtrac` / `sceIoOpenAsync` on real PSP hardware.
- **In-RAM `BEATMATCH` Screen Effects (`RBFX`) & Official `GameGem` / Solo / Phrase Fixes (`v2.6.0`):**
  - Optional backwards-compatible `RBFX` trailer at the end of `.RBU` patches the loaded `BEATMATCH` script VM event list directly in RAM (`0x096E5280`) with zero extra heap allocation — strips random template `AQUALUNG` filters and injects any of 13 verified screen effects (`fx38`–`fx52`: VHS, Night Vision, Sepia, B&W, Negative, Motion Blur, Kaleidoscope, etc.) in 0-DLC 2-file mode!
  - Official `GameGem` binary packing (`dur_ms`, `dur_ms+94`, `dur_ticks`, HOPO/alt byte, official solo gem flags + chord button counting) and exact `MeasureChange.measure` indices fix overly long phrases and solo percentage bugs.
- **RBU Studio Pro Upgrades (`tools/rbu_studio/`):**
  - **Visual Phrase (`BarInfo`), Tempo/TimeSig & Screen FX Editor:** cut/merge phrases on the timeline, 1-click auto-split for overly long slow measures, live BPM/time-signature markers, and a dedicated Screen Effects strip.
  - **PSP Harmonix-Style Chart Polisher (`chart_polisher.py`):** Viterbi hand-alternation for fast runs (`≤ 150 ms`), awkward D-pad `Left+Up` chord fix, *The Trooper* / official p99 Expert humanizer, repetition spreader, and 5-level simplifier.
  - **Rock Band 3 Xbox 360 CON (`.rb3con`) Importer (`rb3con_importer.py`):** pure-Python STFS + `songs.dta` reader + `ffmpeg` multitrack `.mogg` stem splitter (for unencrypted `0x0A` `.mogg` packages).
  - **Workflow & Audio Sync:** Undo/Redo (`Ctrl+Z`/`Ctrl+Y`), Select/Copy/Paste/Delete (`Ctrl+C`/`Ctrl+V`), live **Audio Offset (ms)** with 1-click *"Playhead → 1st Note"* alignment baked into `.ATM`, in-game volume gain (`-12` to `+12 dB`), and streaming binary `.flac` (including 24-bit/96 kHz) upload with automatic browser preview.
- **Exclusive Neon-Cyan Lightning Icon ⚡ for Custom Songs (`IconsSM-0`):**
  - Dynamically injects a custom 20×20 Rock Band-style circular neon-cyan + white-hot lightning badge directly into the game's `IconsSM-0` sprite atlas & CLUT at runtime (configurable via `custom_icon = 1` in `UnpluggedDeluxe.ini`).
  - Artist names now display cleanly without clipping by default (`custom_tag_mode = 0`, optional `[CUSTOM]` text tag still configurable).
- **Built-in Tear-Free Screenshot Capture (`♪` Music Note Button + On-Screen Toast):**
  - Press the PSP hardware **Music Note (`♪`)** button (or `L + R + SELECT` on PPSSPP) anytime to snap an atomic, tear-free 480×272 24-bit `.bmp` to `ms0:/PICTURE/UnpluggedDeluxe/RBU_xxx.bmp`, followed by a sleek neon-cyan confirmation banner.
- **True 0-DLC & 0-NPDRM Mode (zero official DLCs, zero `MUSIC/` folder, zero `nploader` required!):**
  - Drop just `.ATM` + `.RBU` (and optional `.AT3` preview) inside `ms0:/PSP/GAME/ULUS10418/CUSTOMS/<AnySongName>/` — works even with **no `MUSIC/` folder at all** and **no official DLCs installed**!
  - Full VFS + NPDRM bypass (`sceIoOpenAsync` / `sceIoOpen` / `sceIoGetstat` / `sceIoDopen` / `sceIoIoctl` / `sceNpDrmEdataSetupKey` / `sceNpDrmEdataGetDataSize`) loads `BEATMATCH.STR` directly from `disc0:` (`AQUALUNG`) in plain mode, unlocks customs in Quickplay immediately (even without "Unlock All Songs"), and computes dynamic dictionary offsets for any DLC count (0 to 57+).
  - Fully backwards-compatible with legacy `MUSIC/Z*` folders and installed DLCs.
- **Exact custom song duration, independent save IDs & accurate 1★–5★ / Gold★ star thresholds:**
  - Automatically computes the real duration from each `.RBU` chart and patches `track_root + 0x124` (`song_end_ms`) in memory (removes the 06:57 template length limit — verified on 7+ minute songs!).
  - Deterministic FNV-1a save IDs so every custom song keeps its own permanent score/star record.
  - Automatically recalculates all 6 star cutoffs (`track_root + 0x30C..0x320` and `+0x304`) proportionally to each custom's actual note/sustain base points.
- **Full 3-table dictionary relocation (`d1` / `d2` / `d3`) & optional `[CUSTOM]` tag:**
  - Optional `custom_tag` / `custom_tag_mode` in `UnpluggedDeluxe.ini` (defaults to `0` since the exclusive lightning badge is enabled).
  - Relocates **all three** parallel language dictionary tables (`+0x00`, `+0x30`, `+0x60`) into dedicated zero-initialized buffers, eliminating Quickplay crashes with 2+ custom songs or in 0-DLC mode.
- **Open-source RBU Studio audio pipeline (`tools/rbu_studio/`):**
  - Full 5-stem multi-track `.ATM` (ATRAC3 66 kbps `0x0270`, 3-QMF bands) and stereo ATRAC3+ (`0xFFFE`) `_PREVIEW.AT3` encoding using open-source `atracdenc` + `ffmpeg` (zero Sony `at3tool.exe` required!) with pure-Python HC-128 encryption.
- **Fixes first-logo freeze & shutdown on PSP hardware:**
  - `PSP_HEAP_SIZE_KB(0)`, open-source kernel `UDBootstrap.prx` (`PSP_SMEM_High`), and smart 24 MB vs 52 MB auto-heap threshold (`>= 28 MB`).
- **Multi-language support (English, Spanish, French, German, Italian):**
  - Automatically resolves the active language dictionary pointer at runtime (tested on real PSP 3010 in both English and Spanish).
- **Safer chart loading & PC validator (`tools/check_customs.py`):**
  - Prevents NULL-pointer crashes on instrumental / empty tracks (`0` gems or `0` bars), clamps UI solos (`MAX_UI_SOLOS = 4`), optional `disable_solos = 1`, automatic preview fallback, and PC validator/installer script.

### Plugin Installation

#### PSP (Real Hardware — ARK-4 / PRO-C / LME / PS Vita Adrenaline)

1. Make sure you have an up-to-date CFW with NoDRM enabled (ARK-4 includes built-in NoDRM; on PRO-C/LME install [nploader_mod](https://github.com/lusid1/nploader_mod)).
2. Extract **`PSP-RBMulti-US.zip`** (all-in-one customs + multiplayer + practice + neon `UNPLUGGED ⚡ DELUXE` logo) or **`PSP-UnpluggedDeluxe.zip`** (customs only) so that the `UnpluggedDeluxe` folder is located at:
   ```text
   ms0:/SEPLUGINS/UnpluggedDeluxe/
   ├── UDBootstrap.prx
   ├── UnpluggedDeluxe.prx
   ├── rbmulti.prx          (optional: multiplayer, practice mode & neon logo)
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

1. Extract **`PPSSPP-UnpluggedDeluxe.zip`** and **`PPSSPP-RBMulti-US.zip`** into your PPSSPP `PSP/PLUGINS/` directory:
   ```text
   PSP/PLUGINS/
   ├── UnpluggedDeluxe/
   │   ├── UnpluggedDeluxe.prx
   │   ├── plugin.ini
   │   └── UnpluggedDeluxe.ini
   └── rbmulti/
       ├── rbmulti.prx
       ├── plugin.ini
       └── LICENSE
   ```
2. Launch Rock Band Unplugged (`ULUS10418`).

### Custom Songs

- Custom audio (`.ATM`): see [maodus/ATMTool](https://github.com/maodus/ATMTool) or use the built-in **RBU Studio**.
- Custom charts/metadata (`.rbu`): see [maodus/mid2rbu](https://github.com/maodus/mid2rbu) or use **RBU Studio**.
- If you want to disable solo phrases on custom tracks, enable **No Solos** in-game (`Extras -> Modify Game`).

#### Custom Song Installation (0-DLC Drop-in Mode)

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

- Imports Clone Hero / YARG / RhythmVerse folders (`song.ini` + `.mid` or `.chart`), `.rb3con` packages, and existing `.RBU` files.
- Smart 5-lane → 4-lane PSP reduction, pitched vocal → 4-lane mapping, automatic Easy/Medium/Hard & Overdrive generation.
- Visual HTML5 Canvas 4-lane highway editor with audio waveform, Web Audio playback, metronome, live tap-to-chart (`A S D F` / `1 2 3 4`), sustains, Overdrive, Solos, Phrases, and Screen FX.
- Built-in pure-Python HC-128 `.ATM` encoder/decoder & ATRAC3 (`0x0270` 66 kbps) validator.

### Building from Source

Requires the [pspdev](https://github.com/pspdev/pspdev) toolchain (`psp-gcc`, `psp-fixup-imports`, `psp-prxgen`):

```bash
python3 build.py
```

Outputs:
- `build/UnpluggedDeluxe.prx`
- `build/UDBootstrap.prx`
- `build/rbmulti.prx`
- `dist/PSP-UnpluggedDeluxe.zip`
- `dist/PPSSPP-UnpluggedDeluxe.zip`
- `dist/PSP-RBMulti-US.zip` (all-in-one Real PSP package with `UDBootstrap.prx` + `UnpluggedDeluxe.prx` + `rbmulti.prx`)
- `dist/PPSSPP-RBMulti-US.zip` (PPSSPP companion multiplayer + practice + neon logo plugin)

### Acknowledgements

- **[maodus](https://github.com/maodus/UnpluggedDeluxe)** — original UnpluggedDeluxe, ATMTool, mid2rbu, and RBUTool.
- **[mabifield/overplugged](https://github.com/mabifield/overplugged)** & **[mabifield/overplugged-multiplayer](https://github.com/mabifield/overplugged-multiplayer)** (MIT) — original `rbmulti` 2-player multiplayer plugin (ported to USA `ULUS10418` + real PSP hardware), in-RAM palette-erasure & SDF neon logo technique, RBU `BEATMATCH` screen-effects VM discovery, official `GameGem` field documentation, PSP hand-alternation / humanizer algorithms, and STFS/DTA `.rb3con` format notes.
- MiloHax Discord server.
- Contributors of the RB3 decompilation effort.
