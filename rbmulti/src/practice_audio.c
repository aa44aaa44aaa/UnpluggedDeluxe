// MODO PRÁCTICA, parte de audio: saltar a un punto de la canción (antes el plugin aparte rbpractice, 2026-11-06).
//
// Gancho en el hilo bbe_atrac3_decode (jal FUN_089b4fdc, el que copia los datos descifrados de cada pista al ATRAC):
// se descartan datos por tramas ATRAC completas (192 B = 1024 muestras) y el reloj de la canción (muestras reproducidas,
// player+0x32c) se adelanta en el instante exacto del corte, así audio, notas y reloj saltan juntos.
// Salto rápido: en vez de leer y descartar, se mueve el lector del .ATM y se avanza el cifrado (ver plan_jump).
// Vale igual para las customs: su .ATM tiene el mismo formato (5 pistas intercaladas, HC-128).
#include "common.h"
#include <pspatrac3.h>

#define CALL_FEED      0x089B61A8   // jal FUN_089b4fdc dentro del hilo bbe_atrac3_decode
#define FUN_FEED       0x089B4FDC
#define PTR_PLAYER     0x08B7DDB4   // AudioStreamPlayer de la canción

#define MIPS_JAL(a) (0x0C000000u | (((u32)(a) >> 2) & 0x03FFFFFFu))

// índices (en palabras) dentro del AudioStreamPlayer
#define P_NTRACKS   1
#define P_TRKSIZE   5      // +0x14: tamaño de cada pista (bytes)
#define P_FILL      0x13
#define P_CONSUMED  0x18
#define P_RCVD      0x1d   // +0x74: bytes recibidos por pista
#define P_DONEMASK  0x27
#define P_STREAMPOS 0x2b   // +0xac: bytes del flujo intercalado ya repartidos
#define P_MULTI     0x2c
#define P_ATRACID   0x7f
#define P_BUDGET    0x93
#define P_CURBUF    0xae
#define P_SAMPLES   0xcb   // +0x32c: reloj de la canción (muestras)
#define P_RD_SECTOR (0x274 / 4 + 9)   // lector: siguiente sector a leer
#define P_RD_END    (0x274 / 4 + 0xb) // lector: fin de archivo (bytes)

#define FRAME_BYTES   192
#define FRAME_SAMPLES 1024
#define RATE          44100

// ---- salto rápido: mover el lector de archivo en vez de leer y descartar ----
// El .ATM intercala las 5 pistas en trozos de 400 B y cada pista va cifrada (HC-128, bloques de 64 B). Un salto J
// múltiplo de 256000 B conserva a la vez sectores (2048), rondas (2000) y bloques del cifrado (J/5 = 800 bloques), así:
//   1) se suma J/2048 al sector del lector (las siguientes lecturas empiezan J bytes más allá);
//   2) cuando el demux llega a la frontera X: se avanza el cifrado de cada pista J/5/64 bloques, se suma J a la posición
//      del flujo y J/5 a los bytes recibidos por pista.
#define ATM_HEADER    0x38
#define CIPHER_STATE  0x08B7DDC8     // estado HC-128 por pista
#define CIPHER_STRIDE 0x10CC
#define FUN_KEYSTREAM 0x0888EC50     // genera 64 B de keystream y avanza el estado
#define JUMP_UNIT     256000

volatile int pa_req_target = -1;     // salto a posición absoluta (muestras); lo pide la práctica
volatile int pa_clock_pending;       // muestras que faltan por sumar al reloj (salto en curso)
volatile int pa_abort;               // cancelar el salto en curso (se sale de la canción)
volatile int pa_dbg_jump;            // para el log: último salto rápido (bytes)
int pa_ok;                           // 1 = gancho puesto

static int skip_left[8];
static u32 clock_at;
static int jump_pending, jump_j;
static u32 jump_x;
typedef void (*feed_fn)(int *player, int *out);
typedef void (*ks_fn)(void *state, u32 *out);

int *pa_player(void) { u32 p = R32(PTR_PLAYER); return valid_ptr(p) ? (int *)p : 0; }
int pa_song_samples(void) { int *p = pa_player(); return p ? p[P_SAMPLES] : 0; }
int pa_song_len_s(void) {
    int *p = pa_player();
    if (!p || p[P_NTRACKS] <= 0 || p[P_NTRACKS] > 8) return 0;
    return (int)((long long)p[P_TRKSIZE] * FRAME_SAMPLES / FRAME_BYTES / RATE);
}

static void plan_jump(int *p, int bytes_per_track) {
    int n = p[P_NTRACKS];
    if (n != 5) return;                                   // la cuenta de J/5 solo vale con 5 pistas
    u32 fnext = (u32)p[P_STREAMPOS] + ATM_HEADER;
    u32 x = (u32)p[P_RD_SECTOR] * 2048u;
    if (x < fnext) return;
    int staged = 0;
    for (int i = 0; i < n; i++) { int a = p[P_FILL + i] - p[P_CONSUMED + i]; if (a > staged) staged = a; }
    int room = bytes_per_track - (int)((x - fnext) / n) - staged - 40000;   // margen
    if (room < JUMP_UNIT / 5) return;
    u32 j = (u32)(room / (JUMP_UNIT / 5)) * JUMP_UNIT;
    u32 end = (u32)p[P_RD_END];
    if (end && x + j + 0x20000 > end) return;
    p[P_RD_SECTOR] += j / 2048;                           // (sin llamadas al sistema en medio: atómico en PPSSPP)
    jump_x = x; jump_j = (int)j; jump_pending = 1;
}

static void jump_check(int *p) {
    if (!jump_pending || p[P_CURBUF] != 0) return;
    if ((u32)p[P_STREAMPOS] + ATM_HEADER != jump_x) return;
    int n = p[P_NTRACKS], per = jump_j / n;
    static u32 ks[16];
    for (int i = 0; i < n; i++) {
        void *st = (void *)(CIPHER_STATE + i * CIPHER_STRIDE);
        for (int k = 0; k < per / 64; k++) ((ks_fn)FUN_KEYSTREAM)(st, ks);
        p[P_RCVD + i] += per;
        skip_left[i] -= per;
    }
    p[P_STREAMPOS] += jump_j;
    jump_pending = 0;
    pa_dbg_jump = jump_j;
}

static int drop_pending(int *p) {
    int n = p[P_NTRACKS], left = 0;
    if (p[P_CURBUF] == 0 || p[P_MULTI] == 0) {
        for (int i = 0; i < n; i++) left |= skip_left[i];
        return left;
    }
    for (int i = 0; i < n; i++) {
        if (skip_left[i] <= 0) continue;
        u32 bit = 1u << i;
        if (p[P_DONEMASK] & bit) { left = 1; continue; }
        int avail = p[P_FILL + i] - p[P_CONSUMED + i];
        int d = avail < skip_left[i] ? avail : skip_left[i];
        if (d > 0) { p[P_CONSUMED + i] += d; skip_left[i] -= d; }
        if (p[P_CONSUMED + i] >= p[P_FILL + i]) p[P_DONEMASK] |= bit;
        if (skip_left[i] > 0) left = 1;
    }
    return left;
}

static void cancel_now(void) {
    for (int i = 0; i < 8; i++) skip_left[i] = 0;
    pa_clock_pending = 0; jump_pending = 0; pa_req_target = -1;
    pa_abort = 0;
}

static void feed_hook(int *p, int *out) {
    feed_fn orig = (feed_fn)FUN_FEED;
    int n = p[P_NTRACKS];
    if (pa_abort) cancel_now();
    if (pa_req_target >= 0 && n > 0 && n <= 8 && pa_clock_pending == 0) {
        int remain = 0;
        sceAtracGetRemainFrame(p[P_ATRACID], &remain);
        if (remain < 0) remain = 0;
        clock_at = (u32)p[P_SAMPLES] + (u32)remain * FRAME_SAMPLES;
        int frames = (pa_req_target - (int)clock_at) / FRAME_SAMPLES;
        pa_req_target = -1;
        if (frames > 0) {
            for (int i = 0; i < n; i++) skip_left[i] += frames * FRAME_BYTES;
            pa_clock_pending = frames * FRAME_SAMPLES;
            if (p[P_MULTI] && !jump_pending) plan_jump(p, frames * FRAME_BYTES);
        }
    }
    if (drop_pending(p)) {
        // El hilo de audio espera aquí hasta terminar de descartar (si no, el ATRAC se vacía y el juego corta la
        // canción). Cupo 0 a las pistas que saltan: se descifra pero no se entrega.
        u32 t0 = sceKernelGetSystemTimeLow();
        for (;;) {
            int tmp[8] = {0}, got = 0, saved[8];
            for (int i = 0; i < n; i++) { saved[i] = p[P_BUDGET + i]; if (skip_left[i] > 0) p[P_BUDGET + i] = 0; }
            jump_check(p);
            orig(p, tmp);
            for (int i = 0; i < n; i++) p[P_BUDGET + i] = saved[i];
            for (int i = 0; i < n; i++) got |= tmp[i];
            if (got) { for (int i = 0; i < n; i++) out[i] = tmp[i]; goto clock; }
            if (pa_abort) { cancel_now(); break; }
            if (!drop_pending(p)) break;
            if (sceKernelGetSystemTimeLow() - t0 > 30000000u) break;
            if (p[P_CURBUF] == 0) sceKernelDelayThread(500);
        }
    }
    jump_check(p);
    orig(p, out);
clock:
    if (pa_clock_pending && (u32)p[P_SAMPLES] >= clock_at) {
        p[P_SAMPLES] += pa_clock_pending;
        pa_clock_pending = 0;
    }
}

// Si el viejo plugin rbpractice está instalado y llegó antes, la llamada ya no es la original: no se toca (y la
// práctica de este plugin queda apagada para no hacer el trabajo dos veces).
int pa_install(void) {
    u32 w = R32(CALL_FEED);
    if (w != MIPS_JAL(FUN_FEED)) { logf("practica: el hilo de audio ya esta enganchado (%08x), rbpractice instalado?", w); return -1; }
    R32(CALL_FEED) = MIPS_JAL(feed_hook);
    sceKernelDcacheWritebackRange((void *)CALL_FEED, 4);
    sceKernelIcacheInvalidateRange((void *)CALL_FEED, 4);
    pa_ok = 1;
    return 0;
}
