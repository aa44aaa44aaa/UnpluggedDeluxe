// Enganches al juego: stubs de importación (mando, pantalla) y vtables (sink de beatmatch, audio, BeatMatcher).
#include "common.h"

#define MIPS_J(a)  (0x08000000u | (((u32)(a) >> 2) & 0x03FFFFFFu))

PadState g_pad;
volatile int g_block_input;
volatile u32 g_inject_make;
volatile u32 g_mask_buttons;
volatile int g_combo_ok;   // en canción, panel de ayuda abierto (toque de SELECT): el juego no ve estos botones
#define COMBO_BTNS (PSP_CTRL_SELECT | PSP_CTRL_RIGHT | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_UP)   // △○×□ siguen tocando
static int inject_frames, inject_new;
static u32 inject_btn, inject_break;

// ---- trampolines a los stubs originales (2 instrucciones copiadas: "jr ra; syscall" o "j otro_plugin; nop") ----
static u32 tramp[6][2] __attribute__((aligned(16)));
#define o_latch ((int (*)(SceCtrlLatch *))tramp[0])
#define o_read  ((int (*)(SceCtrlData *, int))tramp[1])
#define o_peek  ((int (*)(SceCtrlData *, int))tramp[2])
#define o_setfb ((int (*)(void *, int, int, int))tramp[3])
#define o_getfb ((int (*)(void **, int *, int *, int))tramp[4])
#define o_geenq ((int (*)(void *, void *, int, void *))tramp[5])

static void flush(void *p, int n) {
    sceKernelDcacheWritebackRange(p, n);
    sceKernelIcacheInvalidateRange(p, n);
}

static void hook_stub(u32 stub, void *hook, u32 *tr) {
    tr[0] = R32(stub);
    tr[1] = R32(stub + 4);
    flush(tr, 8);
    R32(stub) = MIPS_J(hook);
    R32(stub + 4) = 0;
    flush((void *)stub, 8);
}

// ---- audio: frenar el reloj de la canción (el tiempo del juego sale de la salida de audio) ----
volatile int g_audio_stall_ms;
volatile int g_mute;             // práctica: silencio mientras se reinicia la canción y se salta al tramo
static u32 tramp_a[4][2] __attribute__((aligned(16)));
static void audio_stall(void) {
    int ms = g_audio_stall_ms;
    if (ms > 0) { g_audio_stall_ms = 0; sceKernelDelayThread(ms * 1000); }
}
// Caos «radio lejana»: volumen bajo que va y viene, con cortes sueltos (interferencias).
volatile int g_radio;
static int radio_vol(int v) {
    if (g_mute) return 0;
    if (!g_radio) return v;
    static u32 n;
    n++;
    if (rnd32() % 9 == 0) return 0;                                  // corte
    int w = (int)(n % 40); if (w > 20) w = 40 - w;                    // vaivén lento
    return v * (18 + w) / 100;
}
static int hk_aout2(int vol, void *buf) { audio_stall(); return ((int (*)(int, void *))tramp_a[0])(radio_vol(vol), buf); }
static int hk_aout(int ch, int vol, void *buf) { audio_stall(); return ((int (*)(int, int, void *))tramp_a[1])(ch, radio_vol(vol), buf); }
static int hk_aoutp(int ch, int l, int r, void *buf) { audio_stall(); return ((int (*)(int, int, int, void *))tramp_a[2])(ch, radio_vol(l), radio_vol(r), buf); }
static int hk_aoutpn(int ch, int l, int r, void *buf) { return ((int (*)(int, int, int, void *))tramp_a[3])(ch, g_mute ? 0 : l, g_mute ? 0 : r, buf); }

// ---- mando ----
static void filter_pad(SceCtrlData *pad, int count) {
    for (int i = 0; i < count; i++) {
        if (g_block_input) {
            pad[i].Buttons = 0;
            pad[i].Lx = 128; pad[i].Ly = 128;
        }
        u32 m = g_mask_buttons;
        if (g_combo_ok) m |= COMBO_BTNS;   // panel de ayuda abierto: el juego no ve sus botones
        pad[i].Buttons &= ~m;
        if (inject_frames > 0) pad[i].Buttons |= inject_btn;
    }
}

static int hk_read(SceCtrlData *pad, int count) {
    int r = o_read(pad, count);
    if (r > 0) filter_pad(pad, r);
    return r;
}

static int hk_peek(SceCtrlData *pad, int count) {
    int r = o_peek(pad, count);
    if (r > 0) filter_pad(pad, r);
    return r;
}

// El juego (FUN_088e35c4) deriva los botones mantenidos de uiPress del latch y hace su propio flanco.
static void frame_pre(void);
static void frame_tick(void);
static int hk_latch(SceCtrlLatch *l) {
    frame_pre();
    int r = o_latch(l);
    if (g_block_input) {
        l->uiMake = 0; l->uiBreak = 0; l->uiPress = 0; l->uiRelease = 0xFFFFFFFF;
    }
    u32 cm = g_combo_ok ? COMBO_BTNS : 0;
    if (g_mask_buttons | cm) {
        u32 m = g_mask_buttons | cm;
        l->uiMake &= ~m; l->uiBreak &= ~m; l->uiPress &= ~m; l->uiRelease |= m;
    }
    if (inject_frames > 0) {
        l->uiPress |= inject_btn;
        l->uiRelease &= ~inject_btn;
        l->uiBreak &= ~inject_btn;
        if (inject_new) { l->uiMake |= inject_btn; inject_new = 0; }
    } else if (inject_break) {
        l->uiBreak |= inject_break;
        inject_break = 0;
    }
    frame_tick();
    return r;
}

// ---- un tick por fotograma ----
// OJO: el juego llama a sceDisplaySetFrameBuf desde la interrupción de vblank o con las interrupciones desactivadas
// (cola de listas/volteos, FUN_088ffb1c). Ahí no se puede esperar ni llamar al código del juego: la lógica del plugin
// va en el hilo principal del juego (bbe_main), que llama a sceCtrlReadLatch una vez por fotograma (FUN_088e35c4).
static u32 pad_prev;
static void frame_pre(void) {
    SceCtrlData pad;
    if (o_peek(&pad, 1) > 0) {
        g_pad.buttons = pad.Buttons;
        g_pad.pressed = pad.Buttons & ~pad_prev;
        g_pad.lx = pad.Lx; g_pad.ly = pad.Ly;
        pad_prev = pad.Buttons;
    } else {
        g_pad.pressed = 0;
    }
    if (inject_frames > 0 && --inject_frames == 0) inject_break = inject_btn;
    if (inject_frames == 0 && g_inject_make) {
        inject_btn = g_inject_make;
        g_inject_make = 0;
        inject_frames = 5;
        inject_new = 1;
    }
}
static void frame_tick(void) { mp_frame(); }

volatile int g_versus;
volatile int g_shake_x, g_shake_y;
static int hk_setfb(void *top, int bufw, int fmt, int sync) {
    if (top) ui_flip(top, bufw, fmt);
    return o_setfb(top, bufw, fmt, sync);
}

// ---- terremoto: se mueve el origen de pantalla de la GE (OFFSETX 0x4C / OFFSETY 0x4D, 12.4) en las listas del juego ----
// (desplazar el framebuffer en sceDisplaySetFrameBuf no sirve en PPSSPP: con GPU por hardware sale negro)
// Antes de encolar cada lista se buscan esos comandos y se les suma el temblor. Si una lista no se rehace cada
// fotograma, se recuerda el valor original de cada palabra tocada y se restaura al acabar.
#define GE_PATCH_MAX 48
#define GE_SCAN_MAX  16384
static u32 *ge_addr[GE_PATCH_MAX], ge_orig[GE_PATCH_MAX], ge_mine[GE_PATCH_MAX];
static int ge_n;
int g_ge_found;                                       // comandos de offset vistos (pruebas)
static int ge_slot(u32 *p) {
    for (int i = 0; i < ge_n; i++) if (ge_addr[i] == p) return i;
    if (ge_n >= GE_PATCH_MAX) return -1;
    ge_addr[ge_n] = p; ge_orig[ge_n] = *p; ge_mine[ge_n] = 0xFFFFFFFF;
    return ge_n++;
}
static void ge_shake(u32 *list, u32 *stall) {
    int dx = g_shake_x, dy = g_shake_y;
    for (int i = 0; i < GE_SCAN_MAX; i++) {
        u32 *p = list + i;
        if (stall && p >= stall) break;
        if (!valid_ptr((u32)p)) break;
        u32 w = *p, op = w >> 24;
        if (op == 0x4C || op == 0x4D) {
            int k = ge_slot(p);
            if (k < 0) continue;
            if (w != ge_mine[k]) ge_orig[k] = w;             // la lista se ha rehecho: este es el valor bueno
            u32 v = ge_orig[k] & 0xFFFF;
            v = (v - (u32)((op == 0x4C ? dx : dy) * 16)) & 0xFFFF;   // origen más a la izquierda/arriba = imagen a la derecha/abajo
            ge_mine[k] = (ge_orig[k] & 0xFFFF0000) | v;
            *p = ge_mine[k];
            sceKernelDcacheWritebackRange(p, 4);
            g_ge_found++;
        } else if (op == 0x0C) break;                         // END
    }
}
static void ge_restore(void) {
    for (int i = 0; i < ge_n; i++)
        if (*ge_addr[i] == ge_mine[i]) { *ge_addr[i] = ge_orig[i]; sceKernelDcacheWritebackRange(ge_addr[i], 4); }
    ge_n = 0;
}
static int hk_geenq(void *list, void *stall, int cbid, void *arg) {
    // la lista puede venir por la dirección sin caché (bit 0x40000000): se lee/escribe por la normal
    if (g_shake_x | g_shake_y) ge_shake((u32 *)((u32)list & ~0x40000000u), stall ? (u32 *)((u32)stall & ~0x40000000u) : 0);
    else if (ge_n) ge_restore();
    return o_geenq(list, stall, cbid, arg);
}

// ---- cámara: FUN_0891a324(cámara) escribe la proyección en la lista del juego (0x3E000000 + 16 palabras 0x3F, float24,
// fila×columna con vectores fila: x_clip = v·col0, y_clip = v·col1). Tras la llamada se giran/escalan las columnas 0 y 1:
// col0' = a·col0 − b·col1, col1' = b·col0 + a·col1 (a = zoom·cos, b = zoom·sin). Solo perspectiva (cámara+0x1E8 ≠ 0).
// 180° (a = −1) da la vuelta sin cambiar el sentido de los triángulos (un volteo vertical haría que se descartaran).
#define FN_CAM 0x0891A324
volatile int g_cam_on; volatile float g_cam_a = 1.0f, g_cam_b;
static u32 cam_tr[4] __attribute__((aligned(16)));
static float f24(u32 w) { union { u32 u; float f; } x; x.u = w << 8; return x.f; }
static u32 w24(float f) { union { u32 u; float f; } x; x.f = f; return (x.u >> 8) | 0x3F000000; }
int g_cam_patched, g_cam_calls, g_cam_persp, g_cam_dist;   // pruebas
static void hk_cam(u32 cam) {
    u32 *before = (u32 *)R32(0x08C289A8);
    ((void (*)(u32))cam_tr)(cam);
    g_cam_calls++;
    if (!g_cam_on || !valid_ptr(cam) || R32(cam + 0x1E8) == 0) return;
    g_cam_persp++;
    {   u32 *e = (u32 *)R32(0x08C289A8); g_cam_dist = (int)(e - before); }
    u32 *end = (u32 *)R32(0x08C289A8), *beg = (u32 *)R32(0x08C289AC);
    if (!end || !beg || end <= beg) return;
    // solo lo que ha escrito ESTA llamada (si no escribe proyección, no se toca la de antes: se giraría dos veces)
    if (before >= beg && before <= end) beg = before;
    for (u32 *p = end - 17; p >= beg; p--) {
        if (p[0] != 0x3E000000) continue;
        int ok = 1;
        for (int i = 1; i <= 16; i++) if ((p[i] >> 24) != 0x3F) { ok = 0; break; }
        if (!ok) continue;
        float a = g_cam_a, b = g_cam_b;
        for (int r = 0; r < 4; r++) {
            float c0 = f24(p[1 + r * 4]), c1 = f24(p[2 + r * 4]);
            p[1 + r * 4] = w24(a * c0 - b * c1);
            p[2 + r * 4] = w24(b * c0 + a * c1);
        }
        g_cam_patched++;
        break;
    }
}

// ---- pila de menús del juego ----
static u32 top_menu_ptr(void) {
    u32 ui = R32(G_UI_PTR);
    if (!valid_ptr(ui)) return 0;
    u32 st = R32(ui + 0x1E0);
    if (!valid_ptr(st)) return 0;
    u32 n = R32(st + 0x88);
    if (n < 1 || n > 16) return 0;
    u32 m = R32(st + 0x44 + 4 * n);
    return valid_ptr(m) ? m : 0;
}

const char *ui_top_menu(void) {
    u32 m = top_menu_ptr();
    return m ? (const char *)(m + 0x10) : "";
}

int ui_menu_sel(void) {
    u32 m = top_menu_ptr();
    if (!m) return -1;
    for (int i = 0; i < 4; i++) {
        u32 w = R32(m + 0x168 + 4 * i);
        if (valid_ptr(w)) return (int)(R32(w + 0xC) * R32(w + 8) + R32(w + 0x10));
    }
    return -1;
}

static int streq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

u32 ui_menu_ptr(const char *name) {
    u32 ui = R32(G_UI_PTR);
    if (!valid_ptr(ui)) return 0;
    u32 st = R32(ui + 0x1E0);
    if (!valid_ptr(st)) return 0;
    u32 n = R32(st + 0x88);
    if (n < 1 || n > 16) return 0;
    for (u32 i = 1; i <= n; i++) {
        u32 m = R32(st + 0x44 + 4 * i);
        if (valid_ptr(m) && streq((const char *)(m + 0x10), name)) return m;
    }
    return 0;
}

int ui_stack_has(const char *name) { return ui_menu_ptr(name) != 0; }

// Nodo con nombre dentro del árbol de un menú (escena de la UI: nombre en +0x10, primer hijo +0x154, siguiente
// hermano +0x158; posición local float +0x70/+0x74, alfa +0x9C). Recorrido en profundidad acotado.
u32 ui_node_find(u32 root, const char *name) {
    u32 stack[48]; int sp = 0, budget = 4000;
    if (valid_ptr(root)) stack[sp++] = root;
    while (sp > 0 && budget-- > 0) {
        u32 a = stack[--sp];
        if (streq((const char *)(a + 0x10), name)) return a;
        u32 nx = R32(a + 0x158), ch = R32(a + 0x154);
        if (valid_ptr(nx) && sp < 48) stack[sp++] = nx;
        if (valid_ptr(ch) && sp < 48) stack[sp++] = ch;
    }
    return 0;
}

// ---- sink de beatmatch y audio ----
// Interfaz común: fn(this, a1 = pista, a2, a3, ..., f12 = ms). Se conservan todos los registros de argumentos.
typedef int (*evfn)(void *self, int a1, int a2, int a3, int t0, int t1, int t2, int t3, float f12, float f13);
int call16(void *fn, void *self, int a1, int a2, int a3, int t0, int t1, int t2, float f12, float f13);
#define NSLOT 28
static evfn o_sink[NSLOT], o_audio[NSLOT];
static int injecting;
volatile int g_dbg_audio;   // pruebas: 1 sin inyectar audio 10/14/18, 2 sin 1c, 4 sin +2c tras frase, 8 audio local de pistas ajenas pasa

// Tras el evento original se mira si cambió el multiplicador (para replicar subidas y reinicios).
#define HK(which, W, slot) \
static int hk_##which##_##slot(void *self, int a1, int a2, int a3, int t0, int t1, int t2, int t3, float f12, float f13) { \
    if (injecting) return call16(o_##which[0x##slot >> 2], self, a1, a2, a3, t0, t1, t2, f12, f13); \
    if (mp_on_event(W, 0x##slot, a1, a2, a3, f12)) return 0; \
    u32 g = game_ptr(); float m0 = g ? GAME_MULT(g) : 0; \
    int r = call16(o_##which[0x##slot >> 2], self, a1, a2, a3, t0, t1, t2, f12, f13); \
    if (g) mp_after_event(W, 0x##slot, a1, m0); \
    return r; \
}
// sink +0x0C = Swing(pista, carril): cada pulsación de carril (solo se mira; no se manda ni se descarta)
static int hk_sink_0c(void *self, int a1, int a2, int a3, int t0, int t1, int t2, int t3, float f12, float f13) {
    if (!injecting) mp_on_swing(a1, a2);
    return call16(o_sink[0x0C >> 2], self, a1, a2, a3, t0, t1, t2, f12, f13);
}
// sink +0x24 = frase completada (pista, frase*): captura la pista y sube el multiplicador
HK(sink, 0, 10) HK(sink, 0, 14) HK(sink, 0, 18) HK(sink, 0, 24)
HK(audio, 1, 10) HK(audio, 1, 14) HK(audio, 1, 18) HK(audio, 1, 1c)

static void hook_vt(u32 vt, int slot, evfn *save, void *hook) {
    save[slot >> 2] = (evfn)R32(vt + slot);
    R32(vt + slot) = (u32)hook;
}

// Lista de notas largas en curso por pista (la llena el Hit del juego, 0x08A921B4): 8 huecos por pista en G_SUS_LST,
// contador en G_SUS_CNT, sin comprobar el límite. El juego solo la vacía para la pista MOSTRADA (game+0x65C) al soltar o al
// cambiar de pista. Los Hit inyectados del compañero caen en pistas no mostradas → la lista crecía sin fin y machacaba la
// .bss de encima: tablas de carriles (0x08B7DD00, cámara del carril rota) y la bandera de fin de audio (0x08B7DE28,
// canción acabada antes de tiempo). Se vacía igual que lo hace el juego (FUN_08A17384 / SetActiveTrack).
#define G_SUS_CNT 0x08B7D954
#define G_SUS_FLG 0x08B7D964
#define G_SUS_LST 0x08B7D974
#define SUS_MAX   8
static void sus_clear(u32 g, int t) {
    int n = (int)R32(G_SUS_CNT + 4 * t);
    if (n > SUS_MAX) n = SUS_MAX;
    for (int i = 0; i < n; i++) {
        u32 o = R32(G_SUS_LST + 0x20 * t + 4 * i);
        if (valid_ptr(o)) { R32(o + 0x298) = 0; R32(o + 0x290) = 0x37ffffff; }
    }
    R32(g + 0x6A0 + 4 * t) = 0;
    R32(G_SUS_CNT + 4 * t) = 0;
    R32(G_SUS_FLG + 4 * t) = 0;
}
int g_sus_fixes;
// Cada fotograma en canción: ninguna pista no mostrada puede tener notas largas en curso, y ninguna pasa de 8.
void sus_sweep(void) {
    u32 g = game_ptr();
    if (!g) return;
    int act = (int)GAME_TRACK(g);
    for (int t = 0; t < 4; t++) {
        int n = (int)R32(G_SUS_CNT + 4 * t);
        if (n != 0 && (t != act || n >= SUS_MAX || n < 0)) { sus_clear(g, t); g_sus_fixes++; }
    }
}

// Reproduce en este juego un evento del compañero (pista remota).
void inject_event(int slot, int track, int a2, int a3, float ms) {
    u32 s = song_ptr();
    if (!s || !game_ptr() || slot < 0 || (slot >> 2) >= NSLOT) return;
    void *sink = (void *)R32(s + 0x19C + 0x24);
    void *audio = (void *)R32(s + 0x19C + 0x28);
    u32 g = game_ptr();
    // el multiplicador y la puntuación no los tocan los eventos inyectados (se sincronizan aparte)
    // ni el éxtasis: cada uno llena su barra con sus propias frases (game+0x694)
    float mult = GAME_MULT(g); u32 score = GAME_SCORE(g); float ext = RF(g + 0x694);
    int ve = g_versus && track >= 0 && track < 4; float en = 0;
    if (ve) { en = TRK_ENERGY(g, track); TRK_ENERGY(g, track) = 1.0f; }   // que sus fallos no maten aquí la pista
    static s32 phrase[8] __attribute__((aligned(16)));
    if (slot == 0x24) {   // frase completada: el sink solo lee los 2 primeros campos de la frase
        memset(phrase, 0, sizeof(phrase));
        phrase[0] = a2; phrase[1] = a3;
        a2 = (int)phrase; a3 = 0;
    }
    g_wd_where = 0x100 | slot;
    injecting = 1;
    if (o_sink[slot >> 2] && valid_ptr((u32)sink)) call16(o_sink[slot >> 2], sink, track, a2, a3, 0, 0, 0, ms, 0);
    int skip_a = (slot == 0x1C) ? (g_dbg_audio & 2) : (g_dbg_audio & 1);
    if (!skip_a && o_audio[slot >> 2] && valid_ptr((u32)audio)) call16(o_audio[slot >> 2], audio, track, a2, a3, 0, 0, 0, ms, 0);
    // tras la frase, el juego pone el audio de esa pista en automático: audio +0x2c (pista, 1)
    if (slot == 0x24 && !(g_dbg_audio & 4) && o_audio[0x2C >> 2] && valid_ptr((u32)audio)) call16(o_audio[0x2C >> 2], audio, track, 1, 0, 0, 0, 0, 0, 0);
    injecting = 0;
    if (track >= 0 && track < 4 && track != (int)GAME_TRACK(g) && R32(G_SUS_CNT + 4 * track)) sus_clear(g, track);
    g_wd_where = 0;
    GAME_MULT(g) = mult; GAME_SCORE(g) = score; RF(g + 0x694) = ext;
    if (ve) TRK_ENERGY(g, track) = en;
}

// ---- BeatMatcher::SetTrack ----
static void (*o_settrk)(void *bm, int track);

static void hk_settrk(void *bm, int track) {
    int cur = (int)R32((u32)bm + 0x8C);
    int t = mp_filter_track(cur, track);
    if (t < 0) return;
    call16(o_settrk, bm, t, 0, 0, 0, 0, 0, 0, 0);
}

// Cambia solo la pista que muestra el juego (sink +0x30 = SetActiveTrack, escribe game+0x65C), sin tocar el BeatMatcher.
void sink_set_active(int track) {
    u32 s = song_ptr();
    if (!s) return;
    u32 sink = R32(s + 0x19C + 0x24);
    if (valid_ptr(sink)) call16((void *)R32(VT_SINK + 0x30), (void *)sink, track, 0, 0, 0, 0, 0, 0, 0);
}

// Comprobación de fallo de la canción (la llama el juego tras penalizar energía): falla si una pista llega a 0.
void game_fail_check(void) {
    u32 g = game_ptr();
    if (g) call16((void *)FN_FAILCHECK, (void *)g, 0, 0, 0, 0, 0, 0, 0, 0);
}

// Como si el jugador pidiera cambiar de pista (pasa por mp_filter_track).
void bm_request_track(int track) {
    u32 s = song_ptr();
    if (s && o_settrk) hk_settrk((void *)(s + 0x19C), track);
}
void bm_set_track(int track) {
    u32 s = song_ptr();
    if (s && o_settrk) call16(o_settrk, (void *)(s + 0x19C), track, 0, 0, 0, 0, 0, 0, 0);
}

// ---- liberación de pistas capturadas (cadencia de frases) ----
#define MIPS_JAL(a) (0x0C000000u | (((u32)(a) >> 2) & 0x03FFFFFFu))
// VERSUS sin duelo (usuario, 2026-12-21): el solo del compañero no existe en mi consola. Mientras se procesa SU pista se pone
// CFG_NOSOLO, así sus gemas de solo son notas normales, game+0x664 no coge el 0x10 y el juego no me vacía las mías.
static void hk_gem(int g, int track) {
    int hide = mp_hide_solo(track) && !(R32(G_CFG) & CFG_NOSOLO);
    if (hide) R32(G_CFG) |= CFG_NOSOLO;
    call16((void *)FN_GEM, (void *)g, track, 0, 0, 0, 0, 0, 0, 0);
    if (hide) R32(G_CFG) &= ~CFG_NOSOLO;
}
// Al cargar, el juego borra las notas de las demás pistas durante cada solo (así solo se puede tocar el solo). Con los del
// compañero ocultos eso me dejaba la autopista vacía 20 s: sus ventanas no se aplican. Se guardan todas porque el caos
// puede cambiar de manos los instrumentos en mitad de la canción.
// los datos de la canción pueden quedar por encima de 0x0A000000 («memory = 40»): valid_ptr no sirve aquí
static int song_data(u32 p) { return p >= 0x08800000u && p < 0x0FC00000u && !(p & 3); }
#define SOLOWIN_MAX 72
static struct { float a, b; s8 solo, track; } solowin[SOLOWIN_MAX];
static int n_solowin; static u8 solowin_hidden;
static void hk_soloprep(void *song) {
    n_solowin = 0; solowin_hidden = 0;
    for (int t = 0; t < 4; t++) if (mp_hide_solo(t)) solowin_hidden |= 1 << t;
    call16((void *)FN_SOLOPREP, song, 0, 0, 0, 0, 0, 0, 0, 0);
    if (solowin_hidden) logf("solos: ventanas %d, ocultas las de %x", n_solowin, solowin_hidden);
}
static void solowin_apply(float a, float b, void *song, int track, int solo) {
    if (n_solowin < SOLOWIN_MAX) {
        solowin[n_solowin].a = a; solowin[n_solowin].b = b; solowin[n_solowin].solo = solo; solowin[n_solowin++].track = track;
    } else solo = track;                                   // no debería pasar: 3 solos por pista
    if (solo >= 0 && (solowin_hidden & (1 << solo))) return;
    call16((void *)FN_BLANK, song, track, 0, 0, 0, 0, 0, a, b);
}
// La 1.ª ventana acaba justo donde acaba el solo: con eso se sabe de qué pista es (vectores {ptr, n, cap} en canción+0x58, 0xC por pista).
static void hk_blank1(float a, float b, void *song, int track) {
    int solo = -1;
    for (int t = 0; t < 4 && solo < 0; t++) {
        u32 v = (u32)song + 0x58 + t * 0xC, d = R32(v), n = R32(v + 4);
        if (n && n < 16 && song_data(d)) for (u32 i = 0; i < n; i++) if (RF(d + i * 0x14) + RF(d + i * 0x14 + 4) == b) { solo = t; if (!(solowin_hidden & (1 << t))) break; }
    }
    if (solo < 0) logf("solos: ventana sin dueno (pista %d)", track);
    solowin_apply(a, b, song, track, solo);
}
static void hk_blank2(float a, float b, void *song, int track) { solowin_apply(a, b, song, track, track); }

static void solowin_restore(u32 s, int t, float a, float b) {   // quita la marca de borrado de carga (bit 4) en [a, b]
    u32 k = R32(R32(s + 0xD4) + 4 * t) * 4;
    u32 o = R32(R32(R32(R32(s + 0xEC) + k)) + 4 * t), i = R32(R32(R32(R32(R32(R32(s + 0x104) + k)))) + 4 * t);
    if (!song_data(o) || !song_data(i)) return;
    u32 d = R32(o + 8), n = R32(o + 0x10), f = R32(i + 4);
    if (n > R32(i + 0xC)) n = R32(i + 0xC);
    for (u32 j = 0; j < n; j++) {
        float ms = RF(d + j * 0x14);
        if (ms >= a && ms <= b && (R8(f + j) & 4)) R8(f + j) &= ~7;
    }
}
void solo_windows_update(void) {
    u32 s = song_ptr(), g = game_ptr(); int h = 0;
    if (!s || !g || !n_solowin) return;
    for (int t = 0; t < 4; t++) if (mp_hide_solo(t)) h |= 1 << t;
    if (h == solowin_hidden) return;
    float now = GAME_TIME_MS(g);
    for (int i = 0; i < n_solowin; i++)
        if (solowin[i].solo >= 0 && solowin[i].b > now && (h & ~solowin_hidden & (1 << solowin[i].solo)))
            solowin_restore(s, solowin[i].track, solowin[i].a > now ? solowin[i].a : now, solowin[i].b);
    // los que vuelven a ser míos y aún no han empezado (y los que ya lo eran, por si se solapan con uno recién quitado)
    for (int i = 0; i < n_solowin; i++)
        if (solowin[i].solo >= 0 && solowin[i].a > now && !(h & (1 << solowin[i].solo)))
            call16((void *)FN_BLANK, (void *)s, solowin[i].track, 0, 0, 0, 0, 0, solowin[i].a, solowin[i].b);
    solowin_hidden = h;
    logf("solos: ahora ocultos los de %x", h);
}
static void hk_release(int *queue) { g_wd_where = 2; mp_release(queue); g_wd_where = 0; }

// ---- caos «botones del revés»: tras traducir el mando a acciones (FN_INPUT), rojo ↔ azul y amarillo ↔ verde ----
// Bits lógicos de carril (FUN_08A7D5CC: bit 0x11 + carril en DAT_08BEE068 mantenidos, 070 pulsados, 078 soltados,
// 080 consumidos): rojo 0x20000, amarillo 0x40000, verde 0x80000, azul 0x100000 (0x10000 = éxtasis).
// Así vale para cualquier esquema de controles.
volatile int g_mirror;
static const u32 jal_input[5] = {0x089F0758, 0x089F076C, 0x08A36530, 0x08AFA2B0, 0x08AFBC98};
static u32 swap_bits(u32 v, u32 a, u32 b) { return ((v & a) != 0) != ((v & b) != 0) ? v ^ (a | b) : v; }
static void hk_input(void) {
    call16((void *)FN_INPUT, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    if (!g_mirror) return;
    for (int i = 0; i < 4; i++) {
        volatile u32 *p = (volatile u32 *)(G_LOGIC_IN + 8 * i);
        *p = swap_bits(swap_bits(*p, 0x20000, 0x100000), 0x40000, 0x80000);
    }
}
void game_release(int *queue) { call16((void *)FN_RELEASE, queue, 0, 0, 0, 0, 0, 0, 0, 0); }

int hooks_install(void) {
    if (R32(VT_SINK + 0x10) != FN_SINK_HIT || R32(VT_BM0 + 0x5C) != FN_BM_SETTRK) {
        logf("hooks: el ejecutable no es el esperado (%08x %08x)", R32(VT_SINK + 0x10), R32(VT_BM0 + 0x5C));
        return -1;
    }
    hook_vt(VT_SINK, 0x0C, o_sink, hk_sink_0c);
    hook_vt(VT_SINK, 0x10, o_sink, hk_sink_10);
    hook_vt(VT_SINK, 0x14, o_sink, hk_sink_14);
    hook_vt(VT_SINK, 0x18, o_sink, hk_sink_18);
    hook_vt(VT_SINK, 0x24, o_sink, hk_sink_24);
    o_audio[0x2C >> 2] = (evfn)R32(VT_AUDIO + 0x2C);          // solo para llamarla, sin engancharla
    hook_vt(VT_AUDIO, 0x10, o_audio, hk_audio_10);
    hook_vt(VT_AUDIO, 0x14, o_audio, hk_audio_14);
    hook_vt(VT_AUDIO, 0x18, o_audio, hk_audio_18);
    hook_vt(VT_AUDIO, 0x1C, o_audio, hk_audio_1c);
    o_settrk = (void (*)(void *, int))R32(VT_BM0 + 0x5C);
    R32(VT_BM0 + 0x5C) = (u32)hk_settrk;

    if (R32(JAL_RELEASE) == MIPS_JAL(FN_RELEASE)) {
        R32(JAL_RELEASE) = MIPS_JAL(hk_release);
        flush((void *)JAL_RELEASE, 4);
    } else logf("hooks: la llamada a la liberacion no es la esperada (%08x)", R32(JAL_RELEASE));
    if (R32(JAL_GEM) == MIPS_JAL(FN_GEM)) {
        R32(JAL_GEM) = MIPS_JAL(hk_gem);
        flush((void *)JAL_GEM, 4);
    } else logf("hooks: la llamada a las gemas no es la esperada (%08x)", R32(JAL_GEM));
    if (R32(JAL_SOLOPREP) == MIPS_JAL(FN_SOLOPREP) && R32(JAL_BLANK1) == MIPS_JAL(FN_BLANK) && R32(JAL_BLANK2) == MIPS_JAL(FN_BLANK)) {
        R32(JAL_SOLOPREP) = MIPS_JAL(hk_soloprep); R32(JAL_BLANK1) = MIPS_JAL(hk_blank1); R32(JAL_BLANK2) = MIPS_JAL(hk_blank2);
        flush((void *)JAL_SOLOPREP, 4); flush((void *)JAL_BLANK1, 4); flush((void *)JAL_BLANK2, 4);
    } else logf("hooks: las llamadas al borrado de los solos no son las esperadas");
    for (int i = 0; i < 5; i++) {
        if (R32(jal_input[i]) == MIPS_JAL(FN_INPUT)) { R32(jal_input[i]) = MIPS_JAL(hk_input); flush((void *)jal_input[i], 4); }
        else logf("hooks: la llamada %d a la entrada no es la esperada (%08x)", i, R32(jal_input[i]));
    }

    pa_install();                                   // práctica: salto dentro de la canción (practice_audio.c)
    logf("hooks: vtables instaladas (v%d)", PLUGIN_VERSION);
    return 0;
}

// Los stubs se enganchan más tarde (desde el hilo de red): si hay otro plugin que parchea los mismos stubs
// (rbpractice) y exige encontrarlos intactos, así él va primero y este se encadena encima.
void hooks_install_stubs(void) {
    hook_stub(STUB_CTRL_LATCH, hk_latch, tramp[0]);
    hook_stub(STUB_CTRL_READ, hk_read, tramp[1]);
    hook_stub(STUB_CTRL_PEEK, hk_peek, tramp[2]);
    hook_stub(STUB_DISP_SETFB, hk_setfb, tramp[3]);
    hook_stub(0x08B33610, hk_geenq, tramp[5]);     // sceGeListEnQueue
    {   // entrada de FUN_0891a324: «addiu sp,-0x90; sw s6,0x78(sp)» → trampolín, y salto a mi gancho
        u32 f = FN_CAM;
        // OJO: si PPSSPP ya ha compilado el bloque, la 1.ª palabra leída es su marca interna (0x68……, «emuhack»):
        // se acepta y en el trampolín van las instrucciones originales conocidas
        u32 w0 = R32(f);
        if ((w0 == 0x27BDFF70 || (w0 >> 24) == 0x68) && R32(f + 4) == 0xAFB60078) {
            cam_tr[0] = 0x27BDFF70; cam_tr[1] = 0xAFB60078; cam_tr[2] = MIPS_J(f + 8); cam_tr[3] = 0;
            flush(cam_tr, sizeof(cam_tr));
            R32(f) = MIPS_J(hk_cam); R32(f + 4) = 0;
            flush((void *)f, 8);
            logf("hooks: camara enganchada (%08x)", R32(f));
        } else logf("hooks: la camara no es la esperada (%08x %08x)", R32(f), R32(f + 4));
    }
    hook_stub(0x08B33540, hk_aout2, tramp_a[0]);   // sceAudioOutput2OutputBlocking
    hook_stub(0x08B33558, hk_aout, tramp_a[1]);    // sceAudioOutputBlocking
    hook_stub(0x08B33560, hk_aoutp, tramp_a[2]);   // sceAudioOutputPannedBlocking
    hook_stub(0x08B33598, hk_aoutpn, tramp_a[3]);  // sceAudioOutputPanned (solo para el silencio de la práctica)
    logf("hooks: stubs instalados");
}
