// Multijugador en red local para Rock Band Unplugged (USA, ULUS10418) — port de mabifield/rbu-multiplayer (MIT).
// 100% compatible en protocolo de red (UDP 19733/19734, v12) con rbmulti EUR (ULES01243) y con UnpluggedDeluxe 0-DLC.
#ifndef COMMON_H
#define COMMON_H

#include <pspkernel.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <stdarg.h>

#define PLUGIN_VERSION 12   // 1.1 (COOP / VERSUS). La 1.0 es la 11: no se enlazan entre sí
#define PLUGIN_DIR_DEFAULT "ms0:/PSP/PLUGINS/rbmulti/"

// ---- util.c ----
extern char g_plugin_dir[160];
void plugin_dir_init(SceSize args, void *argp);
void plugin_path(char *out, int out_sz, const char *file);
void *memcpy(void *dst, const void *src, unsigned int n);
void *memset(void *dst, int c, unsigned int n);
int memcmp(const void *a, const void *b, unsigned int n);
unsigned int strlen(const char *s);
char *strncpy(char *dst, const char *src, unsigned int n);
int mini_vsnprintf(char *buf, int size, const char *fmt, va_list ap);
int mini_snprintf(char *buf, int size, const char *fmt, ...);
void logf(const char *fmt, ...);   // al búfer en memoria; log_flush() lo vuelca a fichero
void log_flush(void);
extern volatile int g_log_sync;     // 1 = cada logf se escribe al momento (depuración de cuelgues)
u32 rnd32(void);

// ---- direcciones del juego (USA ULUS10418, verificadas contra volcado RAM) ----
#define G_UI_PTR     0x08B891C4
#define G_CFG        0x08B7D588   // flags de modo
#define G_GAME_PTR   0x08B7D5A8   // partida
#define G_SONG_PTR   0x08B7D5A4   // canción (contiene el BeatMatcher en +0x19c)

#define CFG_AUTOPLAY 0x0001
#define CFG_SURVIVAL 0x0040
#define CFG_WARMUP   0x0080
#define CFG_NOSOLO   0x0100   // ignora las gemas de solo
#define CFG_NOFAIL   0x2000
#define CFG_NOINPUT  0x4000
#define CFG_LOCKTRK  0x8000

#define VT_SINK      0x08B35060   // sink del juego (BeatMatchSink)
#define VT_AUDIO     0x08B350F8   // MasterAudio (misma interfaz)
#define VT_BM0       0x08B351C0   // BeatMatcher
#define VT_BM1       0x08B3523C   // BeatMatcher, 2ª base (this+4)
#define FN_SINK_HIT  0x08A91240   // para verificar que es el ejecutable esperado
#define FN_BM_SETTRK 0x08AB3DB0
#define SONG_STARS   0x30C        // song+0x30C: 6 umbrales de puntuación de las estrellas (el 5.º = 5 estrellas)
#define FN_FAILCHECK 0x08A17384   // fallo de canción si una pista tiene energía <= 0 (sin CFG_NOFAIL)
#define FN_RELEASE   0x08A80AD8   // libera pistas capturadas (cola de captura en game+0x718)
#define JAL_RELEASE  0x08A96DF8   // única llamada (jal) a FN_RELEASE
#define FN_GEM       0x08A96D78   // siguiente gema de una pista (juego, pista): arranca los solos y vacía las demás pistas mientras duran
#define JAL_GEM      0x08AF7808   // única llamada (jal) a FN_GEM
#define FN_SOLOPREP  0x08A929F8   // al cargar: borra (marca 7) las notas de las demás pistas alrededor de cada solo
#define JAL_SOLOPREP 0x08AB2D50   // única llamada
#define FN_BLANK     0x08A90188   // (msA, msB, canción, pista) borra las notas de una pista en esa ventana
#define JAL_BLANK1   0x08A92D20   // ventana previa + solo, en las 4 pistas
#define JAL_BLANK2   0x08A9302C   // hueco tras el solo, en su propia pista
#define G_REL_PENDING 0x08B7DB78  // estado interno de FN_RELEASE (liberación pendiente)

#define STUB_CTRL_LATCH 0x08B335A0
#define STUB_CTRL_READ  0x08B335B0
#define STUB_CTRL_PEEK  0x08B335B8
#define STUB_DISP_SETFB 0x08B335D0

#define TRK_POS_TABLE 0x08B50394  // pista -> posición en pantalla
#define POS_TRK_TABLE 0x08B503A4  // posición -> pista

#define R32(a)  (*(volatile u32 *)(a))
#define RF(a)   (*(volatile float *)(a))
#define R8(a)   (*(volatile u8 *)(a))
#define R16(a)  (*(volatile u16 *)(a))

static inline int valid_ptr(u32 p) { return p >= 0x08800000u && p < 0x0FC00000u && !(p & 3); }
static inline u32 game_ptr(void) { u32 g = R32(G_GAME_PTR); return valid_ptr(g) ? g : 0; }
static inline u32 song_ptr(void) { u32 s = R32(G_SONG_PTR); return valid_ptr(s) ? s : 0; }

#define GAME_TIME_MS(g)   RF((g) + 0x658)
#define GAME_TRACK(g)     R32((g) + 0x65C)
#define GAME_FLAGS(g)     R32((g) + 0x664)
#define GAME_SCORE(g)     R32((g) + 0x688)
#define GAME_EXT_ON(g)    (GAME_FLAGS(g) & 8)   // éxtasis activo
#define GAME_MULT(g)      RF((g) + 0x67C)   // multiplicador (1..5; x2 en éxtasis se calcula aparte)
#define GAME_STREAK(g)    R32((g) + 0x6BC)
#define TRK_ENERGY(g, i)  RF((g) + 0xD0 + (i) * 0x130)
#define TRK_CLEAR_A(g, i) R32((g) + 0xB0 + (i) * 0x130)
#define TRK_CLEAR_B(g, i) R32((g) + 0xB8 + (i) * 0x130)

// ---- hooks.c ----
typedef struct {
    u32 buttons;      // mantenidos (crudos, antes de filtrar)
    u32 pressed;      // flanco de subida en este fotograma
    u8 lx, ly;
} PadState;
extern PadState g_pad;
extern volatile int g_block_input;      // 1 = el juego no ve el mando
extern volatile u32 g_inject_make;      // botones a inyectar como pulsación (unos fotogramas)
extern volatile u32 g_mask_buttons;     // botones que el juego no ve (yo sí)
extern volatile int g_combo_ok;         // SELECT como modificador en canción (el juego no ve SELECT ni la cruceta)
#define FN_INPUT     0x088FC63C   // mando → acciones lógicas (lo llaman 5 jal; enganchado para «botones del revés»)
#define G_LOGIC_IN   0x08BEDDE8   // acciones lógicas: de8 mantenidas, df0, df8, e00 (cada una u32 + u32 alto)
extern volatile int g_mirror, g_radio;   // caos: botones del revés / radio lejana
extern volatile int g_versus;             // VERSUS: lo que falle el compañero no toca la energía de aquí
extern volatile int g_shake_x, g_shake_y;
extern volatile int g_cam_on; extern volatile float g_cam_a, g_cam_b;   // caos: matriz 2×2 sobre x,y de la proyección (giro y zoom) // caos: terremoto (desplazamiento ≥ 0 de la imagen, en píxeles)
void mp_on_swing(int track, int lane);    // pulsación de carril (sink +0x0C)
#define FN_REVIVE    0x08A7BBE0   // revivir pista muerta (partida, pista, efecto): +0x78 = 0 y energía de rescate
extern volatile int g_audio_stall_ms;   // ms que debe esperar el hilo de audio (para dejar que el otro me alcance)
int hooks_install(void);
void hooks_install_stubs(void);
const char *ui_top_menu(void);          // nombre del menú superior ("" si no hay)
int ui_menu_sel(void);
int ui_stack_has(const char *name);
u32 ui_menu_ptr(const char *name);       // menú de la pila con ese nombre (0 si no está)
u32 ui_node_find(u32 root, const char *name);   // nodo con nombre en el árbol de un menú (0 si no está)
void inject_event(int slot, int track, int a2, int a3, float ms);   // evento del compañero
void bm_set_track(int track);
void bm_request_track(int track);   // como el jugador (con filtro)
void game_fail_check(void);
void sus_sweep(void);                  // vacía las listas de notas largas de pistas no mostradas (desbordamiento)
extern int g_sus_fixes;
void sink_set_active(int track);        // solo la pista mostrada (game+0x65C)
void game_release(int *queue);          // llama a la FN_RELEASE original

// ---- mp.c ----
void mp_frame(void);                             // una vez por fotograma (hilo principal del juego, desde ReadLatch)
int mp_on_event(int which, int slot, int track, int a2, int a3, float ms); // 1 = descartar
void mp_after_event(int which, int slot, int track, float mult_before);   // tras el evento local original
int mp_hide_solo(int track);                       // ¿ignorar los solos de esta pista? (VERSUS sin duelo: los del compañero)
void solo_windows_update(void);                    // cada fotograma tocando: rehace el borrado si un solo cambia de dueño (caos)
void mp_release(int *queue);                      // sustituye a la llamada a FN_RELEASE
int mp_filter_track(int cur, int want);          // pista permitida a la que ir, o -1
void mp_debug_poll(void);
void mp_watchdog(void);                          // desde el hilo de red cada 100 ms
extern volatile int g_wd_where;                  // qué estaba haciendo el plugin (para el chivato de cuelgues)

// ---- net.c ----
void net_reserve_mem(void);
int net_start(void);
extern volatile int g_net_state;        // ver NET_*
extern volatile int g_net_peers;
enum { NET_OFF = 0, NET_STARTING, NET_NO_WLAN, NET_CONNECTING, NET_READY, NET_ERROR };
int net_send(const void *data, int len);
int net_recv(void *data, int maxlen);   // 0 si no hay nada
void net_request(int on);
#define NET_XPORT 19734                 // descarga de canciones (la partida va en 19733)
extern volatile u32 g_net_my_ip, g_net_peer_ip;
int net_sock_open(int port);            // UDP no bloqueante; -1 si falla
void net_sock_close(int s);
int net_sock_send(int s, int port, const void *data, int len);   // al compañero, o difusión si aún no se conoce
int net_sock_recv(int s, void *data, int maxlen);                // solo lo del compañero; 0 = nada

// ---- Online Rooms & UDP Relay (Oracle Cloud / servidor en rbmulti.ini) ----
#define RBMO_MAX_ROOMS 8
typedef struct {
    u16 code;
    u16 age_s;
    char name[13];
    char cc[3];
} OnlineRoom;
enum {
    OL_IDLE = 0, OL_CREATING, OL_WAITING, OL_LISTING, OL_JOINING, OL_PAIRED, OL_ERROR
};
enum {
    OL_ERR_NONE = 0, OL_ERR_NOT_FOUND = 1, OL_ERR_FULL = 2, OL_ERR_TIMEOUT = 3, OL_ERR_NO_SERVER = 4
};
extern volatile int g_ol_mode;          // 0 = LAN, 1 = Online (salas/relay)
extern volatile int g_ol_state;         // ver OL_*
extern volatile int g_ol_err;           // ver OL_ERR_*
extern volatile u16 g_ol_code;          // código de sala activo (1000..9999)
extern volatile int g_ol_p2p;           // 1 = conexión directa P2P, 0 = relay UDP
extern volatile int g_ol_room_n;        // salas públicas abiertas (0..8)
extern OnlineRoom   g_ol_rooms[RBMO_MAX_ROOMS];
extern char         g_ol_server_str[48];
extern char         g_ol_player_name[13];
extern char         g_ol_my_cc[3];      // código país ISO-2 propio (auto GeoIP del servidor o rbmulti.ini)
extern char         g_ol_peer_cc[3];    // código país ISO-2 del compañero
extern volatile int g_ol_srv_rtt_ms;    // ping al servidor online (-1 si aún sin medir)
extern volatile int g_ol_peer_rtt_ms;   // ping extremo a extremo con el compañero (-1 si aún sin medir)
extern volatile int g_ol_peer_jit_ms;   // variación (jitter) del ping con el compañero (ms)
void net_set_lan(void);
void net_online_browse(void);
void net_online_create(int is_public);
void net_online_join(u16 code);
void net_online_leave(void);
void net_online_poll(void);             // llamado en cada fotograma desde el hilo principal
void net_online_set_relay(u32 ip_be, u16 port, int save_ini);
void net_online_set_official(int save_ini);
int  net_is_official_relay(void);
u32  net_get_relay_ip(void);
u16  net_get_relay_port(void);

// ---- practice_audio.c (modo práctica: salto dentro de la canción) ----
extern volatile int pa_req_target;      // pedir salto a esta posición (muestras, 44100/s)
extern volatile int pa_clock_pending;   // ≠ 0 mientras se salta
extern volatile int pa_abort;           // cancelar el salto
extern volatile int pa_dbg_jump;
extern int pa_ok;                       // 1 = el gancho de audio está puesto
extern volatile int g_mute;             // (hooks.c) silencio total
int pa_install(void);
int *pa_player(void);                   // AudioStreamPlayer de la canción (0 si no hay)
int pa_song_samples(void);              // reloj de la canción en muestras
int pa_song_len_s(void);                // duración en segundos

// ---- custom.c ----
#define FP_NAME 48
enum { FP_WAIT = 0, FP_NONE = 1 };      // calculando / no es una custom (o no está); otro valor = huella
u32 fp_get(const char *folder);
void fp_reset(void);
void fp_tick(void);                     // hilo de red
// canciones recibidas del anfitrión
#define RECV_MAX 32
typedef struct { char folder[FP_NAME], title[FP_NAME], artist[FP_NAME]; u32 fp, size; u8 had_own, keep, pad[2]; } Recv;
extern Recv g_recv[RECV_MAX], g_recv_done[RECV_MAX];
extern volatile int g_recv_n, g_recv_done_n, g_recv_apply, g_recv_fail;   // apply = 1: aplicar lo elegido (hilo de red)
void recv_boot(void);
// envío
extern volatile int g_x_busy, g_x_stop, g_x_ok, g_x_done;
extern volatile u32 g_x_cur, g_x_total;
extern int g_x_drop;
int xfer_start(int send, int id, const char *folder, u32 fp);
int customs_ready(void);
int customs_refresh(const char *folder);

// ---- ui.c ----
enum { ICON_DRUMS, ICON_BASS, ICON_GUITAR, ICON_MIC, ICON_STAR, ICON_CROWN, ICON_TROPHY, ICON_BOMB, ICON_SKULL, ICON_BOLT,
       ICON_LINK, ICON_PAD, ICON_DISC, ICON_FLAME, ICON_NOTE, ICON_CLOCK,
       ICON_COIN, ICON_RIM, ICON_STAR_L, ICON_STAR_D, ICON_GLINT };
void ui_begin(void);
void ui_rect(int x, int y, int w, int h, u32 abgr);
void ui_grad(int x, int y, int w, int h, u32 top, u32 bottom);
void ui_diamond(int cx, int cy, int h, u32 top, u32 bottom);
void ui_quad(int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3, u32 c0, u32 c1);   // esquinas en orden
void ui_heart(int cx, int cy, int r, u32 abgr);
void ui_circle(int cx, int cy, int r, u32 abgr);
void ui_icon(int x, int y, int size, int id, u32 abgr);   // ids: ICON_* de icons.h
void ui_game_tex32(int x, int y, int size, u32 pix, u32 pal, u32 abgr);   // textura 32x32 CLUT4 del juego
void ui_game_tex(int x, int y, int w, int h, int u0, int v0, int u1, int v1, u32 pix, u32 pal, int tw_log2, int th_log2,
                 int bits, int swz, u32 abgr);
void ui_game_tex_bind(u32 pix, u32 pal, int tw_log2, int th_log2, int bits, int swz, int linear);
void ui_game_tex_spr(int x, int y, int w, int h, int u0, int v0, int u1, int v1, u32 abgr);
void ui_game_tex_spr_begin(void);
void ui_game_tex_spr_add(int x, int y, int w, int h, int u0, int v0, int u1, int v1, u32 abgr);
void ui_game_tex_spr_end(void);
void ui_game_tex_quad(const short xy[8], const short uv[8], u32 abgr);
void ui_flush(const void *p, int n);
int ui_text_sc(int x, int y, u32 abgr, const char *s, int num, int den);   // texto escalado num/den
int ui_text_sc_w(const char *s, int num, int den);
int ui_title(int x, int y, int style, u32 abgr, const char *s, int num, int den);   // fuente de títulos (style: 0 oro, 1 cromo, 2 rojo, 3 blanco, 4 verde, 5 azul)
int ui_title_w(const char *s, int num, int den);
void ui_ring(int cx, int cy, int r0, int r1, int n, u32 cin, u32 cout);   // corona entre r0 y r1 (cuadrada fuera si r1 < 0)
void ui_band(const short *xs, const short *yt, const short *yb, int n, u32 ctop, u32 cbot);   // tira: línea gruesa o relleno
void ui_rects_begin(void);
void ui_rects_add(int x, int y, int w, int h, u32 abgr);
void ui_rects_end(void);
void ui_tris_begin(void);                                       // cuadriláteros libres en lote (una orden)
void ui_tris_quad(int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3, u32 c0, u32 c1);
void ui_tris_end(void);
int ui_text(int x, int y, u32 abgr, const char *utf8);       // devuelve el ancho
int ui_text_w(const char *utf8);
void ui_textc(int cx, int y, u32 abgr, const char *utf8);    // centrado en cx
void ui_textf(int x, int y, u32 abgr, const char *fmt, ...);
// letrero de neón UNPLUGGED DELUXE (neon.inc / intro.inc)
#define NEON_N 9
enum { NP_CYAN, NP_DELUXE, NP_BOLT, NP_OFF_CYAN, NP_OFF_DELUXE, NP_LUZ, NP_BLA };
void ui_neon_begin(int dx, int dy, int set);
void ui_neon_move(int dx, int dy);
void ui_neon_off(int i, float a);
void ui_neon_on(int i, float k);
void ui_neon_add(int i, int pal, float k);
void ui_neon_light(int cx, int cy, int rx, int ry, float r, float g, float b, float k);
void ui_neon_glow(int cx, int cy, int r, float cr, float g, float b, float k);
void ui_neon_sparks_begin(void);
void ui_neon_spark(float x, float y, float tx, float ty, float w, float r, float g, float b);
void ui_neon_end(void);
u32 ui_lum(float r, float g, float b, float k);
void ui_fx_begin(int m);
void ui_fx_v(float x, float y, u32 c);
void ui_fx_cut(void);
void ui_fx_end(void);
void ui_end(void);                      // publica la lista (hilo principal)
void ui_flip(void *fb, int bufw, int pixfmt);   // la encola (desde SetFrameBuf, sin esperar)
int ui_used(void);

#endif
