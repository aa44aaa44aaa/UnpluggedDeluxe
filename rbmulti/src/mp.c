// Lógica del multijugador: sala (anfitrión/invitado), elección de canción, reparto de instrumentos,
// arranque sincronizado, réplica de eventos de las pistas del compañero y pausa compartida.
#include "common.h"
#include <pspiofilemgr.h>

#define SETLIST_PTR   0x08B7B6E0   // [i] = hash de canción; +0x190 nº; +0x198 actual
#define SONGTAB_PTR   0x08C0B65C   // +0x30 nº de canciones; entrada i (0x114 bytes): hash en +0x34, nombre corto (char*) en +0x3C
#define G_SONG_STARTED 0x08B7D950

enum { ROLE_NONE, ROLE_HOST, ROLE_CLIENT };
enum {
    PH_OFF, PH_MENU, PH_LAN_MENU, PH_ONLINE, PH_LINK, PH_PICK, PH_SETUP, PH_LOAD, PH_HOLD, PH_PLAY, PH_PAUSE, PH_END, PH_KEEP
};
enum { CMD_NONE, CMD_RESUME, CMD_ABANDON };

#define MAGIC   0x504D4252   // "RBMP"
#define MAX_EV  40
#define EVRING  256
#define EV_MULT_UP    0xE0   // eventos sintéticos: el multiplicador del que los manda subió +1 / volvió a x1
#define EV_MULT_RESET 0xE1
#define EV_RELEASE    0xE2   // el que lo manda ha liberado su pista capturada
#define EV_BOMB       0xE3   // caos: la bomba pasa al rol a2 (efecto a3)
#define EV_CLAIM      0xE4   // supervivencia: el que lo manda se queda esa pista
#define EV_SWAP_REQ   0xE5   // propongo cambiar mi pista track por la tuya a2
#define EV_SWAP_OK    0xE6   // acepto: la pista track (tuya) pasa a ser mía y la a2 (mía) tuya
#define EV_GIVE_EXT   0xE7   // te doy a2/1000 de medidor de éxtasis
#define EV_REVIVE     0xE8   // mi consola ha rescatado tu pista track (con mi éxtasis): revívela
#define EV_EXT_COUNT  0xE9   // ¡éxtasis a la de 3!: a2 = ms de canción del «¡YA!»
#define EV_SOS        0xEA   // ¡socorro!: mi pista track, a2 = energía %, a3 = 1 si ha caído
static void help_on_event(int slot, int track, int a2, int a3);
static void draw_mult_tab(const char *num, u32 tint);
static void instr_icon_draw(int x, int y, int size, int trk, u32 c);
static void apply_peer_release(int t);
static void cx_on_note(int hit);
static void cx_on_phrase(void);
static void peer_claimed(int t);
static void snow_phrase(int mine);
static int cx_on(u32 g, int type);
static void cx_on_bomb(int holder, int id);
static void cx_reset(void);
static void night_line(char *b, int n);
static int fmt_pts(char *b, int n, u32 v);
static int echo_frames;

typedef struct { u8 slot, track; s16 pad; s32 a2, a3; float ms; } Event;

typedef struct {
    u32 magic;
    u8 ver, role, phase, flags;
    u32 session, tick;
    // preparación (manda el anfitrión)
    u32 song_hash;
    u8 difficulty, host_mask, start_rev, setup_open;
    u8 req_mask, req_rev, loaded, nosong;
    u8 cmd, cmd_rev, pause_rev, active_trk;
    char song_name[28];
    u8 x_id, x_state, x_pad[2];          // envío de la canción: nº (anfitrión; el invitado lo repite) y estado del invitado
    u32 fp; char folder[FP_NAME];        // custom: huella y carpeta de la canción elegida (la manda el anfitrión)
    // partida
    s32 song_ms;
    u32 score;
    float energy[4];
    float mult;
    u8 ext_on, dead_mask, nofail, cx_arg;   // dead_mask: mis pistas muertas (las mías mandan); nofail: casilla SIN FALLO
    s32 ext_start_ms;    // tiempo de canción en que activé el éxtasis
    u32 solo_hits;       // aciertos del solo en curso o del último (game+0x6C8)
    u32 solo_total;      // gemas del solo (game+0x6D0)
    u8 duel, duel_id, mode, failed;   // duelo de solos activado (lo elige el anfitrión) / nº de solo de la canción
    // modo caos: el efecto actual o anunciado lo decide el anfitrión (ms de canción)
    u8 cx_level, cx_id, cx_type, cx_target;
    s32 cx_start; u16 cx_dur, cx_hits;
    // setlist por turnos: la canción que propone el invitado / el anfitrión no la tiene
    u8 turns, pick_rev, pick_diff, pick_nack;
    u32 pick_hash;
    u16 night_songs; u8 versus, pad3;    // versus: 0 = COOP, 1 = VERSUS (lo elige el anfitrión)
    // estadísticas de la canción (resumen del final)
    u32 st_hits, st_notes, st_phrases, st_cx_pts;
    u8 st_cx_wins, st_booms, st_cx_seen, st_final;
    u8 snow, ext_pct; u16 streak;        // bola de nieve (anfitrión); mi medidor de éxtasis (%) y mi racha
    u32 cx_custom, cx_custom_hi;         // caos PERSONALIZADO: efectos permitidos (para que el invitado los vea)
    // eventos (fiables: se repiten hasta que el otro los confirma)
    u16 ev_seq0, ev_ack;
    u8 ev_n, pad[3];
    Event ev[MAX_EV];
} Pkt;

#define PF_CONTROLS 1                 // flags: estoy en la pantalla de controles (no se puede reanudar)
#define PF_SOLO     2                 // flags: VERSUS, estoy en mi solo (el otro no lo ve; el caos espera)
#define PKT_HEAD ((int)(sizeof(Pkt) - sizeof(Event) * MAX_EV))

// ---- estado ----
static int role, phase, frame;
static u32 session;
static u8 my_mask;                   // pistas que toco yo (bit por pista)
static u8 host_mask = 0x0C;          // pistas del anfitrión (por defecto guitarra + voz)
static u32 song_hash; static u8 difficulty; static char song_name[28];
static u8 start_rev, start_seen, pause_rev, pause_seen, cmd, cmd_rev, cmd_seen, req_rev, req_seen_rev, req_mask;
static int loaded, hold_ms, resume_frames = -1, nosong;
// CONTROLES desde la pausa: se abre la pantalla del propio juego (fila 3 de PauseMenu). 0 = no, 1 = entrando (macro),
// 2 = dentro (los botones van al juego), 3 = saliendo porque el compañero ha abandonado la canción.
static int pc_st, pc_home;               // pc_home: al salir, llevando el cursor del juego otra vez a REANUDAR
static char my_folder[FP_NAME]; static u32 my_fp;
static char load_folder[FP_NAME]; static int load_custom;   // la que se carga (para rbcustoms)
enum { XS_NONE, XS_ASK, XS_RECV, XS_DONE, XS_FAIL };         // invitado
static u8 x_id, x_seq, x_state;                              // x_id ≠ 0: hay envío (anfitrión: el mío; invitado: el que atiendo)
static int x_started;
static void x_cancel(void) { if (g_x_busy) g_x_stop = 1; if (role == ROLE_HOST) x_id = 0; x_started = 0; }
static u32 saved_cfg; static int cfg_saved;
static Pkt peer; static int peer_valid; static u32 last_rx;   // último paquete válido del compañero
static u32 tx_tick;
static int cursor, toast_frames, toast_red; static char toast[64];
static int link_dots;

static Event ring[EVRING]; static u16 out_head, peer_ack, in_expect;
static u32 n_sent_ev, n_applied_ev, n_dropped_ev;
#define SCORE_GAIN_PCT (versus ? 130 : 65)   // COOP: con 2 jugadores las estrellas llegaban demasiado pronto. VERSUS: el doble, porque
                                             // cada uno va solo contra los mismos umbrales (igual de difícil que en COOP)
static u32 gain_rem;
static u32 own_score, score_written;      // puntuación: cada juego solo suma su pista activa; se muestra la suma
static int drift_avg, drift_cool, n_stalls;
static s32 peer_ms_seen; static u32 peer_ms_t; static int peer_frozen;   // reloj del compañero medido cada 1 s
static int mult_mismatch;
// doble éxtasis: los dos lo activan con menos de 1 s de diferencia y el multiplicador está a x5 → x20
#define DBL_WINDOW_MS 1000
#define DBL_MULT      20
#define EXT_MULT_X5   11       // lo que da el juego con éxtasis a x5
static int solo_trk = -1, solo_lost;
static void dia_forget(void); static int dia_prepare(void); static void dia_coin(int cx, int cy, int sz, int i, int dia); static void dia_shine(int f);
static int dia_nc;
static int dia_frames = -1;    // estrellas de diamante: fotogramas desde que se consiguieron (-1 = no)
// duelo de solos: en cada solo tocan los dos la pista del solo, cada uno en su consola, y al final se comparan
static u8 duel_mode, duel_id;
// COOP / VERSUS (desde la v12). COOP: puntos, estrellas, multiplicador y caídas compartidos. VERSUS: cada consola lleva los
// suyos (los eventos del compañero solo sirven para ver y oír sus pistas); quien cae, pierde, y el otro acaba la canción.
static u8 versus;
static int ver_bad;                    // he oído a alguien con otra versión del protocolo
static int ko_seen;                    // VERSUS: ya he avisado de que el compañero ha caído
static u32 star_tg[6]; static int star_n, star_dia;   // COOP: umbrales y estrellas conseguidas (para el resumen)
static int duel_wait = -1, duel_anim = -1, duel_my_pct, duel_peer_pct, duel_my_hits, duel_peer_hits, duel_trk_shown;
static int duel_track(void) {   // pista del solo en duelo, o -1
    u32 g = game_ptr();
    if (!duel_mode || !g || !(GAME_FLAGS(g) & 0x10)) return -1;
    int t = (int)R32(g + 0x678);
    return t >= 0 && t < 4 ? t : -1;
}
static int in_song_phase(void);
// VERSUS sin duelo: cada uno toca sus solos y el otro ni se entera (su canción sigue y no se queda atrás en puntos).
int mp_hide_solo(int track) {
    return versus && !duel_mode && in_song_phase() && track >= 0 && track < 4 && !(my_mask & (1 << track));
}
static u32 g_dbg_force_song;   // pruebas: canción que elige el anfitrión (mpdbg cmd 12 <hash>)
static int my_ext_on, dbl_on, dbl_frames; static s32 my_ext_start;
static u32 dbl_rem, raw_dbl, own_dbl;            // resto de la conversión x11 → x20 (para no perder puntos al redondear)
static u32 n_phrases_sent, n_phrases_applied, n_mult_ev, n_rel_passes;

// ======================= MODO CAOS =======================
// El anfitrión sortea un efecto (ruleta de ROULETTE_MS) y fija en qué ms de canción empieza y cuánto dura; el invitado lo
// copia del paquete. Cada consola lo aplica con su propio reloj de canción (las dos van sincronizadas).
enum { CHAOS_OFF, CHAOS_SOFT, CHAOS_CRAZY, CHAOS_MAX, CHAOS_CUSTOM, CHAOS_N };
static const char *chaos_name[CHAOS_N] = {"NO", "SUAVE", "LOCO", "MAX", "PERSONALIZADO"};
enum { CX_NONE, CX_POINTS2, CX_FREE_EXT, CX_MAX_MULT, CX_FREEZE, CX_FOG, CX_BLACKOUT, CX_FAN, CX_FLASH, CX_BOMB, CX_SWAP, CX_TURBO, CX_ALLIN, CX_SNOW, CX_EXT2, CX_CONFETTI, CX_NEG, CX_MIRROR, CX_RADIO, CX_DICE,
       CX_DISCO, CX_SHARE, CX_RELAY, CX_BAN, CX_GOLD, CX_GHOST, CX_QUAKE, CX_SHY, CX_TORCH, CX_CURSE, CX_APOC,
       CX_HEART, CX_TILT, CX_FLIP, CX_N };
static const char *cx_name[CX_N] = {"", "LLUVIA DE PUNTOS ×2", "ÉXTASIS GRATIS", "MULTIPLICADOR ×5", "MULTIPLICADOR CONGELADO",
                                    "NIEBLA", "APAGÓN", "FAN PESADO", "DUELO RELÁMPAGO", "BOMBA", "¡INTERCAMBIO!", "TURBO",
                                    "TODO O NADA", "BOLA DE NIEVE", "ÉXTASIS AL DOBLE", "CONFETI", "PUNTOS EN NEGATIVO",
                                    "BOTONES DEL REVÉS", "RADIO LEJANA", "DADOS",
                                    "DISCO", "RACHA COMPARTIDA", "RELEVO", "CARRIL PROHIBIDO", "CARRIL DE ORO", "PISTA FANTASMA",
                                    "TERREMOTO", "GEMAS TÍMIDAS", "LINTERNA", "MALDICIÓN", "APOCALIPSIS",
                                    "RITMO CARDÍACO", "AUTOPISTA LOCA", "INVERTIDO"};
enum { K_GOOD, K_BAD, K_DUEL };
static const u8 cx_kind[CX_N] = {K_GOOD, K_GOOD, K_GOOD, K_GOOD, K_BAD, K_BAD, K_BAD, K_BAD, K_DUEL, K_DUEL, K_DUEL, K_BAD, K_DUEL, K_GOOD, K_GOOD, K_BAD, K_BAD, K_BAD, K_BAD, K_DUEL,
                                K_GOOD, K_GOOD, K_DUEL, K_BAD, K_GOOD, K_BAD, K_BAD, K_BAD, K_BAD, K_BAD, K_BAD,
                                K_BAD, K_BAD, K_BAD};
static const u32 cx_col[3] = {0x40E060, 0x4848FF, 0x30A8FF};   // verde, rojo, naranja (ABGR sin alfa)
static const u8 pool_soft[] = {CX_POINTS2, CX_FREE_EXT, CX_MAX_MULT, CX_FREEZE, CX_FOG, CX_FAN, CX_FLASH, CX_TURBO, CX_ALLIN, CX_SNOW, CX_EXT2, CX_CONFETTI, CX_NEG, CX_RADIO, CX_DICE,
                              CX_DISCO, CX_SHARE, CX_RELAY, CX_BAN, CX_GOLD, CX_GHOST, CX_QUAKE, CX_SHY, CX_HEART, CX_TILT};
// MAX = descontrol, no castigo: pesos por efecto (0 = usa 1). Juego puro ×5, caos jugable ×3, castigo/buenos ×1.
static const u8 cx_wmax[CX_N] = {
    [CX_BLACKOUT] = 5, [CX_FAN] = 5, [CX_CONFETTI] = 5, [CX_SWAP] = 5, [CX_BOMB] = 5, [CX_FLASH] = 5,
    [CX_TURBO] = 3, [CX_MIRROR] = 3, [CX_DICE] = 3, [CX_ALLIN] = 3, [CX_FOG] = 3,
    [CX_FREEZE] = 1, [CX_NEG] = 1, [CX_RADIO] = 1,
    [CX_RELAY] = 5, [CX_BAN] = 5, [CX_QUAKE] = 5, [CX_TORCH] = 5,
    [CX_GOLD] = 3, [CX_GHOST] = 3, [CX_SHY] = 3, [CX_DISCO] = 3, [CX_SHARE] = 3, [CX_APOC] = 2, [CX_CURSE] = 2,
    [CX_TILT] = 5, [CX_HEART] = 3, [CX_FLIP] = 3 };
static const u8 pool_crazy[] = {CX_POINTS2, CX_FREE_EXT, CX_MAX_MULT, CX_FREEZE, CX_FOG, CX_BLACKOUT, CX_FAN, CX_FLASH, CX_BOMB, CX_SWAP, CX_TURBO, CX_ALLIN, CX_SNOW, CX_EXT2, CX_CONFETTI, CX_NEG, CX_MIRROR, CX_RADIO, CX_DICE,
                               CX_DISCO, CX_SHARE, CX_RELAY, CX_BAN, CX_GOLD, CX_GHOST, CX_QUAKE, CX_SHY, CX_TORCH, CX_CURSE, CX_APOC, CX_HEART, CX_TILT, CX_FLIP};
#define ROULETTE_MS 3000
#define BOMB_MS     20000     // mecha de la bomba (se pasa completando una frase)
#define FLASH_BONUS 1000      // puntos por nota para el que gana el duelo relámpago

static u8 chaos_level;
static u64 cx_custom = ~1ull;          // PERSONALIZADO: efectos permitidos (bit = tipo CX_*); empieza con todos
static int chaos_crazy(void) { return chaos_level >= CHAOS_CRAZY; }   // LOCO, MAX y PERSONALIZADO: ritmo y efectos de LOCO
static u32 dice_rem;
// turbo: el juego trae un modo rápido (DAT_08B7B604 ≠ 0 → antelación de notas ×0,667, autopista ×1,5) que lee en vivo
#define G_FASTMODE 0x08B7B384
static int turbo_on; static u32 turbo_saved;
static u32 allin_gain; static int allin_bust;          // todo o nada: lo ganado en la ventana / ya he fallado
static int snow_mult = 5; static u32 snow_rem;          // bola de nieve: multiplicador virtual 5..8 (lo lleva el anfitrión)
static u32 neg_lost;                                   // puntos en negativo: lo que me han quitado
static float ext_last;                                 // éxtasis al doble: barra del fotograma anterior
static void turbo_set(int on) {
    if (on && !turbo_on) { turbo_saved = R32(G_FASTMODE); R32(G_FASTMODE) = 1; turbo_on = 1; }
    else if (!on && turbo_on) { R32(G_FASTMODE) = turbo_saved; turbo_on = 0; }
}
static struct { u8 id, type, target, arg; s32 start; int dur; } cx;   // arg: número de los dados   // target: bits de rol (1 anfitrión, 2 invitado)
static u8 cx_started, cx_ended;          // id del efecto ya empezado / terminado aquí
static s32 cx_next_at; static u8 cx_last;
static float fsin(float x); static float fcos(float x); static float ease_out(float t);
// ---- FOTOSENSIBILIDAD (petición del usuario): nada de destellos a pantalla completa ni de encender/apagar.
// Lo que late, late con wave8 (onda suave; periodo >= 30 fotogramas → 2 Hz como mucho). El «golpe» se hace con
// movimiento (escala que rebota, sacudida), nunca con luz.
static int wave8(int period, int phase) {      // 0..255, onda seno suave
    return (int)(127.5f + 127.5f * fsin((float)(frame + phase) * 6.2831853f / (float)period));
}
static u32 mixc(u32 a, u32 b, int t) {         // mezcla de colores ABGR (t 0..255: 0 = a, 255 = b)
    u32 r = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        int ca = (int)((a >> sh) & 0xFF), cb = (int)((b >> sh) & 0xFF);
        r |= (u32)(ca + (cb - ca) * t / 255) << sh;
    }
    return r;
}
static int cam_k100, dbg_cam_on; static float dbg_cam_a, dbg_cam_b;                                     // latido actual (0..100, para dibujar)
static int curse_pending;                                // maldición (anfitrión): el próximo malo, a los dos
static u32 share_me0, share_pe0, share_me_last, share_pe_last, share_best, share_cur;   // racha compartida
static int gold_pend, gold_pend_f, lane_flash, lane_flash_c; static u32 ban_lost, disco_rem;
static float cx_freeze;
static int cx_hits, cx_res_wait = -1;
static int bomb_holder, bomb_streak, boom_frames;
static u32 cx_pts0;
// estadísticas de la canción
static u32 st_hits, st_notes, st_phrases, st_cx_pts, st_cx_wins, st_booms, st_cx_seen;
// estadísticas ampliadas del resumen ([0] = yo, [1] = compañero). Todo se cuenta aquí: lo del compañero con sus
// paquetes (racha, éxtasis activo, puntos) y con los eventos de ayuda que recibo (no cambia el protocolo).
#define GR_MAX 32                                   // muestras de la gráfica (al llenarse se juntan de dos en dos)
static u32 gr_me[GR_MAX], gr_pe[GR_MAX]; static int gr_n, gr_step, sum_secs; static s32 gr_end_ms;   // sum_secs: segundos REALES de canción (GAME_TIME_MS va con el tempo)
static u32 st_best[2], st_ext_uses[2], st_give[2], st_resc[2], st_sos[2]; static int st_ext_prev[2];
static int fin_f;                                   // fotogramas del final de VERSUS (quién gana y por qué)
static int sum_f, sum_rel;                          // fotogramas del resumen / esperar a soltar tras cerrarlo
#define SUM_BTNS (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_SELECT | PSP_CTRL_START)
static int echo_trk;

static void cx_reset(void) {
    turbo_set(0); g_shake_x = g_shake_y = 0; g_cam_on = 0; curse_pending = 0; gold_pend = 0; lane_flash = 0;
    memset(&cx, 0, sizeof(cx)); cx_started = cx_ended = 0; cx_next_at = -1; cx_last = 0;
    cx_res_wait = -1; bomb_holder = 0; bomb_streak = 0; boom_frames = 0;
    st_hits = st_notes = st_phrases = st_cx_pts = st_cx_wins = st_booms = st_cx_seen = 0;
    gr_n = 0; gr_step = 4000; gr_end_ms = 0; sum_secs = 0;
    for (int i = 0; i < 2; i++) st_best[i] = st_ext_uses[i] = st_give[i] = st_resc[i] = st_sos[i] = st_ext_prev[i] = 0;
    echo_frames = 0;
}

// setlist por turnos (canción del anfitrión, canción del invitado…) y marcador de toda la noche
static u8 turns, pick_rev, pick_diff, pick_nack, pick_seen, nack_seen, host_nav;
static u32 pick_hash;
static int night_vs;                   // canciones de la noche jugadas en VERSUS
static int night_songs, night_done, night_mvp[2], summary_on;   // [0] = yo, [1] = compañero
static u32 night_pts[2];
static int pk_stage, pk_sel, pk_n, pk_nt = -1; static u16 pk_order[400];   // selector de canciones del invitado

// buzón de depuración (lo escribe el depurador de PPSSPP durante las pruebas)
struct Dbg {
    u32 magic1, magic2;
    volatile u32 cmd; s32 arg[6];
    u32 phase, role, my_mask, host_mask, frame, net_state, net_peers;
    u32 n_sent, n_applied, n_dropped, out_head, peer_ack, in_expect, last_rx;
    s32 offset_ms; u32 song_hash; u32 thread_fb, n_stalls; char top[32];
    u32 n_phrases_sent, n_phrases_applied, n_mult_ev, n_rel_passes, mult100, captured, dbl, ext, raw_dbl, own_dbl;
    u32 pr_state, pr_a, pr_b, pr_loops, pr_ui, pr_last;   // modo práctica (base + 180)
    u32 versus, own_score, peer_score, failed, ph_peer;    // base + 204
} g_dbg = {0x21474244, 0x55424D52};   // "DBG!" "RMBU"

static u32 now_ms(void) { return sceKernelGetSystemTimeLow() / 1000; }
static int streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int top_is(const char *n) { return streq(ui_top_menu(), n); }

// ---- entrada nativa del menú principal: «TIENDA DE MÚSICA» (tienda de PSP cerrada) pasa a ser «MULTIJUGADOR» ----
// Textos de la interfaz: tabla = [[0x08B88F0C] + idioma·4], texto = [tabla + índice·4]; idioma = [0x08B88F98] (4 = español).
// El texto 0x1CE es el de la tienda; la fila es la 5.ª del menú (índice 5). La etiqueta copia el texto al crearse,
// así que basta con cambiar el puntero de la tabla antes de que se dibuje el menú (se repone en cada fotograma).
#define UI_TXT_OBJ    0x08B88C8C
#define UI_TXT_LANG   0x08B88D18
#define TXT_STORE     0x1CE
#define MM_ROW_STORE  5
static const char TXT_MULTI_ES[] = "MULTIJUGADOR", TXT_MULTI_EN[] = "MULTIPLAYER";
static int menu_native;                 // 1 = la fila de la tienda ya dice MULTIJUGADOR
static void menu_native_tick(void) {
    u32 o = R32(UI_TXT_OBJ), lang = R32(UI_TXT_LANG);
    menu_native = 0;
    if (!valid_ptr(o) || lang >= 8) return;
    u32 t = R32(o + lang * 4);
    if (!valid_ptr(t)) return;
    u32 want = (u32)(lang == 4 ? TXT_MULTI_ES : TXT_MULTI_EN);
    u32 cur = R32(t + TXT_STORE * 4);
    if (cur != want) {
        if (!valid_ptr(cur)) return;     // tabla a medio cargar o distinta de la esperada: no se toca
        R32(t + TXT_STORE * 4) = want;
        static int said;
        if (!said) { said = 1; logf("menu: fila nativa MULTIJUGADOR (texto 0x%x, idioma %d)", TXT_STORE, (int)lang); }
    }
    menu_native = 1;
}
static int menu_native_ok(void) { return menu_native; }
static u32 rel_mask;                    // ver mp_frame
#define FAILED_NEW_SONG 3               // Failed_QP: REINTENTAR, ENTRENAMIENTO, CAMBIAR DIFICULTAD, NUEVA CANCIÓN, ABANDONAR
static int popcount4(int m) { return (m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1); }
static void set_toast(const char *s) { strncpy(toast, s, sizeof(toast) - 1); toast_frames = 240; toast_red = 0; }
static int in_song_phase(void) { return phase >= PH_LOAD && phase <= PH_PAUSE; }

// ---- macros de pulsaciones (para manejar los menús del propio juego) ----
enum { M_END, M_PRESS, M_SEL, M_WAIT_TOP, M_DELAY };
typedef struct { u8 op; u32 arg; const char *name; } Step;
static const Step *mac; static int mac_wait, mac_timeout, mac_failed;

static void macro_run(const Step *s) { mac = s; mac_wait = 0; mac_timeout = 0; mac_failed = 0; }
static int macro_busy(void) { return mac != 0; }

static void macro_tick(void) {
    if (!mac) return;
    if (mac_wait > 0) { mac_wait--; return; }
    switch (mac->op) {
    case M_END: mac = 0; return;
    case M_PRESS: g_inject_make = mac->arg; mac_wait = 14; mac++; break;
    case M_DELAY: mac_wait = mac->arg; mac++; break;
    case M_SEL: {
        int cur = ui_menu_sel();
        if (cur == (int)mac->arg) { mac++; mac_timeout = 0; break; }
        if (cur < 0 || ++mac_timeout > 40) { mac_failed = 1; mac = 0; break; }
        g_inject_make = cur < (int)mac->arg ? PSP_CTRL_DOWN : PSP_CTRL_UP;
        mac_wait = 9;
        break;
    }
    case M_WAIT_TOP:
        if (top_is(mac->name)) { mac++; mac_timeout = 0; break; }
        if (++mac_timeout > (int)mac->arg) { mac_failed = 1; mac = 0; }
        break;
    }
}

// ---- canciones ----
static u32 setlist_current(void) {
    u32 p = R32(SETLIST_PTR);
    if (!valid_ptr(p)) return 0;
    u32 cur = R32(p + 0x198);
    return cur < 100 ? R32(p + 4 * cur) : 0;
}

static void setlist_force(u32 hash) {
    u32 p = R32(SETLIST_PTR);
    if (!valid_ptr(p)) return;
    R32(p) = hash; R32(p + 0x190) = 1; R32(p + 0x198) = 0;
}

static const char *song_short_name(u32 hash) {
    u32 t = R32(SONGTAB_PTR);
    if (!valid_ptr(t)) return 0;
    int n = (int)R32(t + 0x30);
    for (int i = 0; i < n && i < 400; i++)
        if (R32(t + 0x34 + i * 0x114) == hash) {
            u32 s = R32(t + 0x3C + i * 0x114);
            return valid_ptr(s & ~3) ? (const char *)s : "?";
        }
    return 0;
}

// Modo de juego (lo elige el anfitrión en el reparto): normal, calentamiento (sin frases) o supervivencia (se puede fallar).
enum { MODE_NORMAL, MODE_WARMUP, MODE_SURVIVAL, MODE_N };
static u8 game_mode;
static u8 nofail = 1;          // casilla SIN FALLO del modo normal (la elige el anfitrión)
static u8 i_failed, i_failed_logged;            // mi consola ha fallado la canción (supervivencia)
static const char *mode_name[MODE_N] = {"NORMAL", "CALENTAMIENTO", "SUPERVIVENCIA"};
#define MODE_BITS (CFG_WARMUP | CFG_SURVIVAL | CFG_NOSOLO | CFG_NOFAIL)
// ¿se puede fallar? (pistas que mueren, rescates con éxtasis, canción fallada)
static int can_fail(void) { return game_mode == MODE_SURVIVAL || (game_mode == MODE_NORMAL && !nofail); }

static void apply_mode_flags(void) {
    if (!cfg_saved) { saved_cfg = R32(G_CFG); cfg_saved = 1; }
    u32 c = R32(G_CFG) & ~MODE_BITS;
    if (game_mode == MODE_WARMUP) c |= CFG_WARMUP | CFG_NOFAIL;
    else if (game_mode == MODE_SURVIVAL) c |= CFG_SURVIVAL;           // aquí sí se falla
    else if (nofail) c |= CFG_NOFAIL;                                 // normal sin la casilla: como 1 jugador
    R32(G_CFG) = c;
}

static void restore_mode_flags(void) {
    if (!cfg_saved) return;
    R32(G_CFG) = (R32(G_CFG) & ~MODE_BITS) | (saved_cfg & MODE_BITS);
    cfg_saved = 0;
}

static int restore_later;
static int end_ok;

// ---- sesión ----
static const Step mac_resume[] = { {M_SEL, 0}, {M_PRESS, PSP_CTRL_CROSS}, {M_END} };
static int keep_stage, keep_t, keep_sel, keep_later;     // pantalla «CANCIONES RECIBIDAS»
static int pick_curtain, pick_hold, pick_fade, pick_linked;   // telón oficial al entrar a QuickPlaySelect
static void leave(const char *why) {
    logf("mp: fin de sesion (%s) fase=%d", why, phase);
    int unpause = (phase == PH_HOLD || phase == PH_PAUSE) && !pc_st;   // que el juego no se quede en pausa (en CONTROLES, ya saldrá él)
    pc_st = 0; pc_home = 0;
    pick_curtain = 0; pick_hold = 0; pick_fade = 0; pick_linked = 0;
    x_cancel(); x_id = 0; x_state = XS_NONE;
    if (game_ptr() && ui_stack_has("HUD")) restore_later = 1;   // sigue la canción en solitario sin poder fallar
    else restore_mode_flags();
    turbo_set(0);
    role = ROLE_NONE; phase = PH_OFF; session = 0; peer_valid = 0; my_mask = 0;
    g_block_input = 0; mac = 0; resume_frames = -1;
    rel_mask = PSP_CTRL_CIRCLE; g_mask_buttons |= rel_mask;   // el ○ de «cancelar» no debe llegar al juego como ATRÁS
    if (unpause) macro_run(mac_resume);                               // REANUDAR: el cursor del juego puede estar en otra fila
    net_online_leave();
    net_set_lan();
    net_request(0);
    if (g_recv_n && ui_stack_has("QuickPlaySelect") && !ui_stack_has("HUD")) { phase = PH_KEEP; keep_stage = 0; g_block_input = 1; keep_t = 0; }
}

static void help_reset(void);
static void st_tick(u32 g);
static void reset_song_sync(void) {
    my_folder[0] = 0; my_fp = FP_WAIT;
    out_head = 0; peer_ack = 0; in_expect = 0; loaded = 0; hold_ms = 0; resume_frames = -1; nosong = 0;
    own_score = 0; score_written = 0; gain_rem = 0; drift_avg = 0; drift_cool = 120;
    peer_ms_seen = -1; peer_ms_t = now_ms(); peer_frozen = 0;
    mult_mismatch = 0; solo_trk = -1;
    duel_id = 0; duel_wait = -1; duel_anim = -1; i_failed = 0; i_failed_logged = 0; dia_frames = -1; dia_forget();
    pc_st = 0; pc_home = 0;
    my_ext_on = 0; dbl_on = 0; dbl_frames = 0; my_ext_start = 0; dbl_rem = 0;
    cx_reset();
    help_reset();
    ko_seen = 0; star_n = 0; star_dia = 0; memset(star_tg, 0, sizeof(star_tg));
    end_ok = 0; night_done = 0; summary_on = 0; pk_stage = 0;
}

static void start_session(int r) {
    role = r; phase = PH_LINK; peer_valid = 0; ver_bad = 0; night_vs = 0; last_rx = now_ms();
    session = r == ROLE_HOST ? (rnd32() | 1) : 0;
    start_rev = start_seen = pause_rev = pause_seen = cmd_rev = cmd_seen = req_rev = req_seen_rev = 0;
    host_mask = 0x0C; x_id = 0; x_state = XS_NONE; x_started = 0;
    night_songs = 0; night_mvp[0] = night_mvp[1] = 0; night_pts[0] = night_pts[1] = 0;
    pick_rev = pick_nack = pick_seen = nack_seen = 0; host_nav = 0;
    reset_song_sync();
    net_request(1);
    logf("mp: sesion como %s", r == ROLE_HOST ? "anfitrion" : "invitado");
}

static const Step mac_back_to_main[] = {
    {M_PRESS, PSP_CTRL_CIRCLE}, {M_WAIT_TOP, 300, "MainMenu"}, {M_DELAY, 30}, {M_END}
};
static const Step mac_abandon[] = {
    {M_SEL, 6}, {M_PRESS, PSP_CTRL_CROSS}, {M_WAIT_TOP, 200, "ConfirmationPopup"}, {M_DELAY, 20},
    {M_PRESS, PSP_CTRL_UP}, {M_PRESS, PSP_CTRL_CROSS}, {M_END}
};
static const Step mac_top[] = { {M_SEL, 0}, {M_END} };
static const Step mac_controls[] = { {M_SEL, 3}, {M_PRESS, PSP_CTRL_CROSS}, {M_WAIT_TOP, 120, "Controls"}, {M_DELAY, 6}, {M_END} };
static int load_stage;

static void begin_load(void) {
    memcpy(load_folder, my_folder, FP_NAME); load_custom = my_fp > FP_NONE;
    reset_song_sync();
    my_mask = role == ROLE_HOST ? host_mask : (u8)(~host_mask & 0x0F);
    g_versus = versus;
    apply_mode_flags();
    phase = PH_LOAD; load_stage = 0;
    g_block_input = 1;
    logf("mp: cargar cancion %08x dif=%d mis pistas=%x %s", song_hash, difficulty, my_mask, versus ? "VERSUS" : "COOP");
}

// ---- red ----
static u8 my_dead_mask(u32 g);
static void send_packet(void) {
    static Pkt p;
    u32 g = game_ptr();
    p.magic = MAGIC; p.ver = PLUGIN_VERSION; p.role = role; p.phase = phase; p.flags = (pc_st || pc_home ? PF_CONTROLS : 0) | (versus && !duel_mode && solo_trk >= 0 ? PF_SOLO : 0);
    p.session = session; p.tick = ++tx_tick;
    p.song_hash = song_hash; p.difficulty = difficulty; p.host_mask = host_mask; p.start_rev = start_rev;
    p.setup_open = phase == PH_SETUP;
    p.req_mask = req_mask; p.req_rev = req_rev; p.loaded = loaded; p.nosong = nosong;
    p.cmd = cmd; p.cmd_rev = cmd_rev; p.pause_rev = pause_rev;
    memcpy(p.song_name, song_name, sizeof(p.song_name));
    p.x_id = x_id; p.x_state = x_state;
    p.fp = my_fp; memcpy(p.folder, my_folder, FP_NAME);
    p.song_ms = (phase == PH_HOLD || phase == PH_PAUSE) ? hold_ms : (g ? (s32)GAME_TIME_MS(g) : 0);
    p.score = own_score;
    { u32 s = song_ptr(); p.active_trk = s ? (u8)R32(s + 0x19C + 0x8C) : 0; }   // pista en la que estoy
    for (int i = 0; i < 4; i++) p.energy[i] = g ? TRK_ENERGY(g, i) : 0;
    p.mult = g ? GAME_MULT(g) : 1.0f;
    p.ext_on = my_ext_on; p.ext_start_ms = my_ext_start;
    p.solo_hits = g ? R32(g + 0x6C8) : 0; p.solo_total = g ? R32(g + 0x6D0) : 0;
    p.duel = duel_mode; p.duel_id = duel_id; p.mode = game_mode; p.failed = i_failed;
    p.cx_level = chaos_level; p.cx_id = cx.id; p.cx_type = cx.type; p.cx_target = cx.target;
    p.cx_arg = cx.arg; p.cx_custom = (u32)cx_custom; p.cx_custom_hi = (u32)(cx_custom >> 32); p.cx_start = cx.start; p.cx_dur = (u16)cx.dur; p.cx_hits = (u16)cx_hits;
    p.nofail = nofail; p.dead_mask = g ? my_dead_mask(g) : 0; p.turns = turns; p.pick_rev = pick_rev; p.pick_diff = pick_diff; p.pick_nack = pick_nack; p.pick_hash = pick_hash;
    p.night_songs = (u16)night_songs; p.versus = versus;
    p.st_hits = st_hits; p.st_notes = st_notes; p.st_phrases = st_phrases; p.st_cx_pts = st_cx_pts;
    p.st_cx_wins = (u8)st_cx_wins; p.st_booms = (u8)st_booms; p.st_cx_seen = (u8)st_cx_seen; p.st_final = (u8)end_ok; p.snow = (u8)snow_mult;
    p.ext_pct = g ? (u8)(RF(g + 0x694) * 100.0f + 0.5f) : 0; p.streak = g ? (u16)GAME_STREAK(g) : 0;
    p.ev_ack = in_expect;
    p.ev_seq0 = peer_ack;
    int n = (u16)(out_head - peer_ack);
    if (n > MAX_EV) n = MAX_EV;
    for (int i = 0; i < n; i++) p.ev[i] = ring[(u16)(peer_ack + i) % EVRING];
    p.ev_n = n;
    net_send(&p, PKT_HEAD + n * (int)sizeof(Event));
}

static void handle_packet(Pkt *p, int len) {
    if (len < 8 || p->magic != MAGIC) return;
    if (p->ver != PLUGIN_VERSION) { if (p->role != role) ver_bad = 1; return; }
    if (len < PKT_HEAD) return;
    if (p->role == role || p->role == ROLE_NONE) return;
    if (role == ROLE_CLIENT) {
        if (!session) { session = p->session; logf("mp: encontrado anfitrion %08x", session); }
        else if (p->session != session) return;
    } else if (p->session != session) return;
    if (len < PKT_HEAD + p->ev_n * (int)sizeof(Event)) return;
    last_rx = now_ms();
    int first = !peer_valid;
    memcpy(&peer, p, PKT_HEAD);
    peer_valid = 1;
    if (first) { logf("mp: enlazado con el companero"); cmd_seen = p->cmd_rev; pause_seen = p->pause_rev; pick_seen = p->pick_rev; nack_seen = p->pick_nack; }
    // eventos fiables
    if ((u16)(p->ev_ack - peer_ack) <= (u16)(out_head - peer_ack)) peer_ack = p->ev_ack;
    if (phase == PH_PLAY && p->start_rev == start_rev) {
        for (int i = 0; i < p->ev_n; i++) {
            if ((u16)(p->ev_seq0 + i) != in_expect) continue;
            Event *e = &p->ev[i];
            if (e->slot == EV_MULT_UP || e->slot == EV_MULT_RESET) {
                u32 g = game_ptr();
                if (g && !versus) {
                    float m = e->slot == EV_MULT_UP ? (float)((int)GAME_MULT(g) + 1) : 1.0f;
                    GAME_MULT(g) = m > 5.0f ? 5.0f : m < 1.0f ? 1.0f : m;
                }
                n_mult_ev++;
            } else if (e->slot == EV_CLAIM) {
                peer_claimed(e->track);
            } else if (e->slot == EV_BOMB) {
                cx_on_bomb(e->a2, e->a3);
            } else if (e->slot == EV_RELEASE) {
                if (!(my_mask & (1 << e->track))) apply_peer_release(e->track);
            } else if (e->slot >= EV_SWAP_REQ && e->slot <= EV_SOS) {
                help_on_event(e->slot, e->track, e->a2, e->a3);
            } else if (!(my_mask & (1 << e->track)) && e->track != duel_track()) {
                if (e->slot == 0x24) n_phrases_applied++;
                if (e->slot == 0x10) { echo_frames = 14; echo_trk = e->track; }
                if (e->slot == 0x24) snow_phrase(0);
                if (g_log_sync) logf("inj %x t%d %d %d", e->slot, e->track, e->a2, e->a3);
                inject_event(e->slot, e->track, e->a2, e->a3, e->ms);
                if (g_log_sync) logf("inj ok");
                n_applied_ev++;
            }
            in_expect++;
        }
    }
}

int call16(void *fn, void *self, int a1, int a2, int a3, int t0, int t1, int t2, float f12, float f13);
static void push_event(int slot, int track, int a2, int a3, float ms) {
    if ((u16)(out_head - peer_ack) >= EVRING - 1) return;
    Event *e = &ring[out_head % EVRING];
    e->slot = slot; e->track = track; e->pad = 0; e->a2 = a2; e->a3 = a3; e->ms = ms;
    out_head++;
    n_sent_ev++;
}

// Llamado desde los hooks del sink/audio. Devuelve 1 si el evento local debe descartarse.
int mp_on_event(int which, int slot, int track, int a2, int a3, float ms) {
    if (!in_song_phase() || track < 0 || track > 3) return 0;
    if (which == 0 && phase == PH_PLAY && ((my_mask & (1 << track)) || track == duel_track())) {
        u32 s = song_ptr();
        int cur = s ? (int)R32(s + 0x19C + 0x8C) : -1;      // pista en la que estoy (las demás dejan pasar notas)
        if (slot == 0x24) { st_phrases++; cx_on_phrase(); }
        else if (track == cur && (slot == 0x10 || slot == 0x18)) {
            st_notes++;
            if (slot == 0x10) st_hits++;
            cx_on_note(slot == 0x10);
        }
    }
    if (track == duel_track()) return 0;      // duelo: cada uno toca el solo en su consola; ni se manda ni se descarta
    if (!(my_mask & (1 << track))) {
        { extern volatile int g_dbg_audio; if (which == 1 && (g_dbg_audio & 8)) return 0; }
        n_dropped_ev++; return 1;
    }   // pista del compañero: mandan sus eventos
    if (phase != PH_PLAY) return 0;
    if ((which == 0 && slot != 0x1C) || (which == 1 && slot == 0x1C)) {
        if (slot == 0x24) {   // frase completada: a2 apunta a la frase; se mandan sus 2 primeros campos
            // apunta a la pila del juego, que con «memory = 40» queda por encima de 0x0A000000
            if ((u32)a2 < 0x08800000u || (u32)a2 >= 0x0FC00000u || (a2 & 3)) return 0;
            a3 = (int)R32((u32)a2 + 4); a2 = (int)R32((u32)a2);
            n_phrases_sent++;
        }
        push_event(slot, track, a2, a3, ms);
    }
    return 0;
}

// Después del evento local original: si cambió el multiplicador por una pista mía, se lo cuento al compañero.
void mp_after_event(int which, int slot, int track, float m0) {
    u32 g = game_ptr();
    if (phase != PH_PLAY || !g || which != 0 || track < 0 || track > 3 || !(my_mask & (1 << track))) return;
    if (versus) return;                       // cada uno el suyo
    if (track == duel_track()) return;        // en el duelo el multiplicador del solo es de cada uno
    float m1 = GAME_MULT(g);
    if ((int)m1 > (int)m0) { push_event(EV_MULT_UP, track, 0, 0, 0); n_mult_ev++; }
    else if (m1 < m0 && (int)m1 <= 1) { push_event(EV_MULT_RESET, track, 0, 0, 0); n_mult_ev++; }
}

// Liberación de pistas capturadas. El juego la decide con las 4 pistas a la vez: si hay otra pista con frase
// disponible, las capturadas esperan ~8 compases (pensado para un jugador que va rotando por 4 pistas).
// Cada consola decide SOLO la de sus 2 pistas (las del compañero se ocultan marcándolas "sin notas", +0x78),
// con el estado real del juego, y avisa al compañero con EV_RELEASE. Las pistas del compañero no se liberan
// aquí nunca por su cuenta: solo cuando llega su EV_RELEASE (así las dos consolas ven lo mismo).
// (v7 hacía una 2.ª pasada local para las pistas del compañero con estado aparte: las dos consolas acababan en
// desacuerdo y las pistas de un jugador se quedaban capturadas muchos compases.)
void mp_release(int *q) {
    u32 g = game_ptr();
    if (!g || !in_song_phase() || popcount4(my_mask) < 1 || popcount4(my_mask) > 3 || !peer_valid || game_mode != MODE_NORMAL) { game_release(q); return; }
    u32 saved_b8[4], cap0 = 0;
    for (int t = 0; t < 4; t++) {
        saved_b8[t] = TRK_CLEAR_B(g, t);
        if (!(my_mask & (1 << t))) TRK_CLEAR_B(g, t) = 1;
        else if (TRK_CLEAR_A(g, t)) cap0 |= 1 << t;
    }
    game_release(q);
    for (int t = 0; t < 4; t++) {
        if (!(my_mask & (1 << t))) TRK_CLEAR_B(g, t) = saved_b8[t];
        else if ((cap0 & (1 << t)) && !TRK_CLEAR_A(g, t) && phase == PH_PLAY) push_event(EV_RELEASE, t, 0, 0, 0);
    }
    n_rel_passes++;
}

// El compañero ha liberado una de sus pistas: lo mismo que hace FN_RELEASE (sin el aviso del HUD).
static void apply_peer_release(int t) {
    u32 g = game_ptr();
    if (!g || t < 0 || t > 3) return;
    int *q = (int *)(g + 0x718);
    if (TRK_CLEAR_A(g, t)) {
        TRK_CLEAR_A(g, t) = 0;
        R32(g + 0xB4 + t * 0x130) = 1;
        R32(g + 0x148 + t * 0x130) = (u32)(q[9] - 1);
    }
    int n = q[8];
    if (n < 0 || n > 4) return;
    for (int i = 0; i < n; i++)
        if (q[2 * i] == t) {
            for (int j = i; j < n - 1; j++) { q[2 * j] = q[2 * j + 2]; q[2 * j + 1] = q[2 * j + 3]; }
            q[8] = n - 1;
            break;
        }
}

// Supervivencia: cada uno puede ir a cualquier instrumento que no esté tocando el otro; las pistas son del último
// que las tocó (sus eventos los manda él). Si los dos saltan a la vez a la misma, se la queda el anfitrión.
static int bm_track(void) { u32 s = song_ptr(); return s ? (int)R32(s + 0x19C + 0x8C) : -1; }
static int free_tracks(void) { return game_mode == MODE_SURVIVAL && phase == PH_PLAY && peer_valid && peer.start_rev == start_rev; }
static int peer_cur(void) { return peer_valid && peer.phase == PH_PLAY ? (int)peer.active_trk : -1; }
static void claim_track(int t) {
    if (my_mask & (1 << t)) return;
    my_mask |= (u8)(1 << t);
    push_event(EV_CLAIM, t, 0, 0, 0);
    logf("mp: me quedo la pista %d (mask %x)", t, my_mask);
}
static void peer_claimed(int t) {
    if (t < 0 || t > 3) return;
    int here = bm_track();
    if (role == ROLE_HOST && here == t) { push_event(EV_CLAIM, t, 0, 0, 0); return; }   // estoy en ella: me la quedo
    my_mask &= (u8)~(1 << t);
    logf("mp: el companero se queda la pista %d (mask %x)", t, my_mask);
    if (here == t) {   // estaba en ella: a otra (una mía si tengo, si no, cualquiera libre)
        int to = -1;
        for (int i = 3; i >= 0; i--) if (i != t && (my_mask & (1 << i))) { to = i; break; }
        if (to < 0) for (int i = 3; i >= 0; i--) if (i != t) { to = i; break; }
        bm_request_track(to);
    }
}

// Cambio de pista: solo entre mis instrumentos (en supervivencia, a cualquiera que no esté tocando el compañero).
int mp_filter_track(int cur, int want) {
    if (!in_song_phase() || !my_mask) return want;
    if (want < 0 || want > 3) return want;
    u32 g = game_ptr();
    if (free_tracks() && g && !(GAME_FLAGS(g) & 0x10)) {
        int pc = peer_cur();
        if (want != pc) { claim_track(want); return want; }
        int p0 = (int)R32(TRK_POS_TABLE + 4 * cur), pw = (int)R32(TRK_POS_TABLE + 4 * want);
        int dir = pw > p0 ? 1 : -1;
        if (pw - p0 == 3) dir = -1; else if (p0 - pw == 3) dir = 1;
        for (int i = 1; i < 4; i++) {
            int t = (int)R32(POS_TRK_TABLE + 4 * ((p0 + dir * i + 8) & 3));
            if (t != cur && t >= 0 && t < 4 && t != pc) { claim_track(t); return t; }
        }
        return -1;
    }
    if (my_mask & (1 << want)) return want;
    if (want == duel_track()) return want;
    if (g && (GAME_FLAGS(g) & 0x10)) return -1;                    // solo forzado en pista ajena: me quedo
    int pc = (int)R32(TRK_POS_TABLE + 4 * cur), pw = (int)R32(TRK_POS_TABLE + 4 * want);
    int dir = pw > pc ? 1 : -1;
    if (pw - pc == 3) dir = -1; else if (pc - pw == 3) dir = 1;    // dio la vuelta
    for (int i = 1; i < 4; i++) {
        int t = (int)R32(POS_TRK_TABLE + 4 * ((pc + dir * i + 8) & 3));
        if (t != cur && t >= 0 && t < 4 && (my_mask & (1 << t))) return t;
    }
    return -1;
}

static int first_own_track(void) {
    for (int t = 3; t >= 0; t--) if (my_mask & (1 << t)) return t;
    return 2;
}

#include "rbu_theme.inc"

// ---- dibujo (estilo oficial en vivo Rock Band Unplugged: texturas y fuentes reales del juego) ----
#define C_BG        0xF4180F07   // fondo damasco medianoche (#070F18)
#define C_TEAL      0xFFA8882C   // acero-petróleo RBU (#2C88A8)
#define C_TEAL_HI   0xFFD4BA50   // brillo petróleo claro (#50BAD4)
#define C_TEAL_DARK 0xFF4E3D12   // cabecera categoría RBU (#123D4E)
#define C_TEAL_DEEP 0xFF261C08   // degradado inferior cabecera (#081C26)
#define C_FRAME     0xFF987A2A   // marco ornamental RBU (#2A7A98)
#define C_TITLE     0xFF28D8EC   // ocre-oro RBU (#ECD828)
#define C_TEXT      0xFFDCDEDF
#define C_DIM       0xFF989A9C   // gris pizarra oficial de etiquetas secundarias
#define C_SEL       0xCC0D5A62   // cinta oliva-oro de selección RBU
#define C_OK        0xFF64E278
#define C_WARN      0xFF5266F0
#define C_GOLD      0xFF28D4E8   // amarillo-oro Rock Band (#E8D428)
#define C_CYAN      0xFFFFE630   // acento cian eléctrico Unplugged Deluxe (#30E6FF)
#define C_YOU       0xFF70E882
#define C_MATE      0xFFFFB858

static const char *instr_name[4] = {"BATERÍA", "BAJO", "GUITARRA", "VOZ"};
static const char *diff_name[4] = {"FÁCIL", "MEDIO", "DIFÍCIL", "EXPERTO"};
static const int instr_icon[4] = {ICON_DRUMS, ICON_BASS, ICON_GUITAR, ICON_MIC};
static const u32 instr_col[4] = {0xFF4848FF, 0xFFFF9848, 0xFF30D0FF, 0xFF60E070};   // rojo, azul, amarillo, verde

static void rb_text(int x, int y, u32 c, const char *s) {
    if (g_rf[RF_LIST].tab) rbu_ftext_sh(RF_LIST, x, y, c, s, 1, 1);
    else { ui_text(x + 1, y + 1, 0xB8000000, s); ui_text(x, y, c, s); }
}
static void rb_textc(int cx, int y, u32 c, const char *s) {
    if (g_rf[RF_LIST].tab) rbu_ftextc(RF_LIST, cx, y, c, s, 1, 1);
    else rb_text(cx - ui_text_w(s) / 2, y, c, s);
}

// Salto de línea por palabras usando la fuente oficial del juego (RF_LIST)
static int rbu_wrap_text(int fid, int x, int y, int w, int lh, u32 c, const char *s, int num, int den, int max_lines) {
    char line[96]; int nl = 0;
    while (*s && (max_lines <= 0 || nl < max_lines)) {
        int n = 0, last_sp = -1;
        while (s[n] && n < 92) {
            char tmp[96];
            for (int i = 0; i <= n; i++) tmp[i] = s[i];
            tmp[n + 1] = 0;
            if (rbu_fw(fid, tmp, num, den) > w) break;
            if (s[n] == ' ') last_sp = n;
            n++;
        }
        if (s[n] && last_sp > 0) n = last_sp;
        if (n == 0) n = 1;
        for (int i = 0; i < n; i++) line[i] = s[i];
        line[n] = 0;
        if (c) rbu_ftext_sh(fid, x, y + nl * lh, c, line, num, den);
        nl++;
        s += n; while (*s == ' ') s++;
    }
    return nl;
}

#include "flags.inc"

static int ol_one_way_ms(void) {
    if (!g_ol_mode || g_ol_peer_rtt_ms <= 0) return 0;
    int ow = g_ol_peer_rtt_ms / 2;
    return ow > 350 ? 350 : ow;
}
static u32 ol_ping_col(int ms) {
    if (ms < 0) return C_DIM;
    if (ms <= 70) return C_OK;
    if (ms <= 150) return C_GOLD;
    return 0xFF4898FFu;   // naranja cálido (>150 ms)
}

// ======== estilo nativo RBU: filigranas, damasco, barras horizontales oliva-oro ========
enum { T_GOLD, T_CHROME, T_RED, T_WHITE, T_GREEN, T_BLUE };       // estilos de la fuente de títulos (paletas de title.h)
static int tt(int x, int y, int st, u32 c, const char *s, int num, int den) { return ui_title(x, y, st, c, s, num, den); }
static void ttc(int cx, int y, int st, u32 c, const char *s, int num, int den) { ui_title(cx - ui_title_w(s, num, den) / 2, y, st, c, s, num, den); }
static int tty(int py, int ph, int num, int den) { return py + ph / 2 - 16 * num / den; }
static void slant(int x, int y, int w, int h, int k, u32 ctop, u32 cbot) {
    ui_quad(x + k, y, x, y + h, x + w - k, y + h, x + w, y, ctop, cbot);
}
static void slant_edge(int x, int y, int w, int h, int k, u32 edge, u32 ctop, u32 cbot) {
    (void)k;
    ui_rect(x - 1, y - 1, w + 2, h + 2, edge);
    ui_grad(x, y, w, h, ctop, cbot);
    ui_rect(x, y, w, 1, 0x48FFFFFF);
}
static void glint(int x, int y, int w, int h, int k, int per, int seed) {
    int f = (frame + seed) % per;
    if (f >= 18) return;
    int gx = x - 16 + (w + 32) * f / 18;
    if (gx < x || gx + 10 > x + w) return;
    slant(gx, y, 10, h, k > 4 ? 4 : k, 0x2CFFFFFF, 0x06FFFFFF);
}

// Cenefa de filigrana horizontal (mismo patrón repetido de los menús nativos de RBU, 1 orden GE)
static void rbu_filigree_h(int x, int y, int w, u32 col) {
    u32 dim = (col & 0x00FFFFFF) | 0x48000000;
    ui_rects_begin();
    ui_rects_add(x, y + 1, w, 1, dim);
    for (int xx = x + 3; xx < x + w - 4; xx += 12) {
        ui_rects_add(xx, y, 4, 3, dim);
        ui_rects_add(xx + 1, y + 1, 2, 1, col);
    }
    ui_rects_end();
}

// Textura damasco sutil dentro de paneles nativos (1 orden GE, ligero en vértices para PSP real)
static void rbu_damask(int x, int y, int w, int h) {
    ui_rects_begin();
    int row = 0;
    for (int yy = y + 12; yy < y + h - 10; yy += 28, row++) {
        int ox = (row & 1) ? 18 : 0;
        for (int xx = x + 14 + ox; xx < x + w - 12; xx += 36) {
            ui_rects_add(xx, yy - 3, 2, 7, 0x1668521A);
            ui_rects_add(xx - 3, yy, 8, 1, 0x1668521A);
        }
    }
    ui_rects_end();
}

// Esquinas ornamentales sutiles estilo RBU (en vez de remaches metálicos)
static void rbu_corners(int x, int y, int w, int h, u32 col) {
    ui_rects_begin();
    ui_rects_add(x, y, 10, 2, col); ui_rects_add(x, y, 2, 10, col);
    ui_rects_add(x + w - 10, y, 10, 2, col); ui_rects_add(x + w - 2, y, 2, 10, col);
    ui_rects_add(x, y + h - 2, 10, 2, col); ui_rects_add(x, y + h - 10, 2, 10, col);
    ui_rects_add(x + w - 10, y + h - 2, 10, 2, col); ui_rects_add(x + w - 2, y + h - 10, 2, 10, col);
    ui_rects_end();
}

// Barra inferior oficial HelpBar (y = 246..272) con cenefa y botones PlayStation oficiales del juego
static void rbu_footer(const char *left, const char *right) {
    rbu_draw_helpbar(left, 0, right);
}

// Fila seleccionada: barra oliva-oro oficial de QuickPlaySelect (highlightthingy)
static void rb_sel(int x, int y, int w, int h) {
    rbu_draw_highlight(x, y, w, h);
}

static int panel_x, panel_w, panel_bottom;   // geometría del panel actual
static const char *pa_title; static int pa_f;
static void panel_ico(int x, int y, int w, int h, int icon, const char *title) {
    (void)icon;
    if (title != pa_title) { pa_title = title; pa_f = 0; } else if (pa_f < 1000) pa_f++;
    int full = (w >= 476 && h >= 268);
    if (full) {
        rbu_draw_screen_bg();
        rbu_draw_header(title, "");
        panel_x = 0; panel_w = 480; panel_bottom = 247;
        return;
    }
    // Diálogo modal oficial estilo ConfirmationPopup ("GUARDADO AUTOMÁTICO")
    rbu_draw_popup_band(y, h, title);
    panel_x = 0; panel_w = 480; panel_bottom = y + h;
}
static void panel(int x, int y, int w, int h, const char *title) { panel_ico(x, y, w, h, -1, title); }

// pie de ayuda en la barra inferior oficial HelpBar del juego (como ConfirmationPopup)
static void help(int x, int y, const char *s) {
    (void)x; (void)y;
    rbu_draw_helpbar(s, 0, 0);
}

// barra superior sobre QuickPlaySelect: cinta petróleo oficial a juego con SELECCIONAR CANCIÓN
static void rb_topbar(int icon, u32 col, const char *s) {
    (void)col;
    ui_grad(0, 0, 480, 21, 0xF0281F06u, 0xF052420Du);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 0, 480, 21, 64, 32, 0x3080742Cu);
    if (g_rt[RT_HELP_TRIM].pix) rbu_trim_h(RT_HELP_TRIM, 0, 18, 480, 7, 0xD8A8ACB0u);
    else ui_rect(0, 20, 480, 1, C_TEAL_HI);
    int tw = rbu_fw(RF_LIST, s, 1, 1);
    int w = tw + (icon >= 0 ? 20 : 0);
    int x = 240 - w / 2;
    if (icon >= 0) { ui_icon(x, 2, 15, icon, C_CYAN); x += 20; }
    rbu_ftext_sh(RF_LIST, x, 2, 0xFFEAECEEu, s, 1, 1);
}


// ======== fondo de escenario nativo RBU (azul-petróleo medianoche y haces suaves) ========
static void stage_bg(int focus) {
    (void)focus;
    ui_grad(0, 0, 480, 145, 0xFF100905, 0xFF281B0B);              // azul medianoche → petróleo oscuro
    ui_grad(0, 145, 480, 127, 0xFF281B0B, 0xFF0B0704);
    // haces sutiles de escenario en tonos cian-petróleo y ámbar-oro (sin distraer detrás del texto)
    static const u32 lc[4] = {0x1E987A2A, 0x1A30C4D8, 0x1A30C4D8, 0x1E987A2A};
    for (int i = 0; i < 4; i++) {
        int ox = 60 + i * 120;
        int tx = ox + (int)(110 * fsin((float)frame * 0.014f + (float)i * 1.6f));
        ui_quad(ox - 5, 0, tx - 52, 250, tx + 52, 250, ox + 5, 0, lc[i], lc[i] & 0x00FFFFFF);
    }
}

// ======== logo «ROCK BAND · UNPLUGGED · MULTIPLAYER» con rayos ========
// Un rayo: zigzag de (x0,y0) a (x1,y1) en n tramos, con halo ancho azul y núcleo blanco; ramas cortas al azar.
// Todo en un lote de triángulos (una orden de dibujo). sd = semilla (cambia cada pocos fotogramas → el rayo «vive»).
static u32 bolt_rnd(u32 *sd) { *sd = *sd * 1664525u + 1013904223u; return *sd >> 8; }
static void bolt_seg(int ax, int ay, int bx, int by, int w, u32 c0, u32 c1) {
    int dx = bx - ax, dy = by - ay, px, py;
    if ((dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy)) { px = 0; py = w; } else { px = w; py = 0; }   // grosor perpendicular (aprox.)
    ui_tris_quad(ax - px, ay - py, bx - px, by - py, bx + px, by + py, ax + px, ay + py, c0, c1);
}
// Los codos se interpolan entre dos formas (semillas sd y sd+1) con t 0..255 → el rayo «repta» en vez de saltar.
static void bolt(int x0, int y0, int x1, int y1, int n, int jit, u32 sd, int t, int a, int branch) {
    short xs[10], ys[10];
    if (n > 9) n = 9;
    u32 s0 = sd * 2654435761u, s1 = (sd + 1) * 2654435761u;
    for (int i = 0; i <= n; i++) {
        xs[i] = (short)(x0 + (x1 - x0) * i / n); ys[i] = (short)(y0 + (y1 - y0) * i / n);
        int dx0 = (int)(bolt_rnd(&s0) % (u32)(2 * jit + 1)) - jit, dy0 = (int)(bolt_rnd(&s0) % (u32)(jit + 1)) - jit / 2;
        int dx1 = (int)(bolt_rnd(&s1) % (u32)(2 * jit + 1)) - jit, dy1 = (int)(bolt_rnd(&s1) % (u32)(jit + 1)) - jit / 2;
        if (i > 0 && i < n) { xs[i] += (short)(dx0 + (dx1 - dx0) * t / 255); ys[i] += (short)(dy0 + (dy1 - dy0) * t / 255); }
    }
    u32 halo = (u32)(a * 0x60 / 255) << 24 | 0xFFA040, core = (u32)a << 24 | 0xFFFFFF, mid = (u32)a << 24 | 0xFFE0A0;
    for (int i = 0; i < n; i++) bolt_seg(xs[i], ys[i], xs[i + 1], ys[i + 1], 3, halo, halo);
    for (int i = 0; i < n; i++) bolt_seg(xs[i], ys[i], xs[i + 1], ys[i + 1], 1, core, mid);
    if (branch) {                                                    // una rama corta desde un codo (fija)
        u32 sb = sd * 40503u + 7;
        int k = 1 + (int)(bolt_rnd(&sb) % (u32)(n - 1));
        int bx = xs[k] + (int)(bolt_rnd(&sb) % 31) - 15, by = ys[k] + 8 + (int)(bolt_rnd(&sb) % 12);
        bolt(xs[k], ys[k], bx, by, 3, 4, sd ^ 0x5A5A, t, a * 3 / 4, 0);
    }
}
// Arco eléctrico dentro de la rejilla, bajo las letras (x0..x1, a la altura y). Entra fundido; la forma repta despacio.
static void grille_bolts(int x0, int x1, int y, int f) {
    int T = 24, t = (f % T) * 255 / T; u32 sd = (u32)(f / T);
    int in = f < 30 ? f * 255 / 30 : 255;
    ui_tris_begin();
    bolt(x0, y, x1, y, 9, 4, sd ^ 0x77, t, in * (150 + wave8(90, 0) * 90 / 255) / 255, 0);
    bolt(x0 + 30, y + 3, x1 - 30, y + 3, 7, 3, sd ^ 0x1234, 255 - t, in * (60 + wave8(130, 40) * 60 / 255) / 255, 0);
    ui_tris_end();
}
// Golpe sin luz: desplazamiento que oscila y se apaga (g = fotogramas desde el golpe; ~3 Hz, dura 18 fotogramas).
static int slam_shake(int g, int amp) { return g < 0 || g >= 18 ? 0 : (int)((float)amp * (float)(18 - g) / 18.0f * fsin((float)g * 1.1f)); }
// ======== logo: PLACA DE AMPLIFICADOR (diseño elegido por el usuario, 2026-11-15) ========
// Rectángulo de esquinas redondeadas (r) de un color: centro + bandas + 4 círculos.
static void rrect(int x, int y, int w, int h, int r, u32 c) {
    ui_rect(x + r, y, w - 2 * r, h, c);
    ui_rect(x, y + r, r, h - 2 * r, c); ui_rect(x + w - r, y + r, r, h - 2 * r, c);
    ui_circle(x + r, y + r, r, c); ui_circle(x + w - r - 1, y + r, r, c);
    ui_circle(x + r, y + h - r - 1, r, c); ui_circle(x + w - r - 1, y + h - r - 1, r, c);
}
// Tornillo de estrella: cabeza metálica con brillo y ranura en cruz (girada un ángulo fijo por tornillo).
static void screw(int x, int y, int seed) {
    ui_circle(x + 1, y + 1, 5, 0x90000000);
    ui_circle(x, y, 5, 0xFF303034);
    ui_circle(x, y, 4, 0xFF9C9EA6);
    ui_circle(x - 1, y - 1, 2, 0xFFE4E6EE);
    float a = 0.4f + (float)seed * 0.9f, c = 3.2f * fcos(a), sn = 3.2f * fsin(a);
    ui_quad(x - (int)c, y - (int)sn, x - (int)c + 1, y - (int)sn + 1, x + (int)c + 1, y + (int)sn + 1, x + (int)c, y + (int)sn, 0xFF26262A, 0xFF26262A);
    ui_quad(x + (int)sn, y - (int)c, x + (int)sn + 1, y - (int)c + 1, x - (int)sn + 1, y + (int)c + 1, x - (int)sn, y + (int)c, 0xFF26262A, 0xFF26262A);
}
// Piloto tipo joya: bisel cromado, cristal rojo con brillo; on = 0..255 (encendido gradual, nunca de golpe).
static void jewel(int x, int y, int on) {
    if (on > 0) { u32 ga = (u32)(on * (0x30 + wave8(120, 0) * 0x18 / 255) / 255); ui_circle(x, y, 13, ga << 24 | 0x1828FF); ui_circle(x, y, 9, (ga * 3 / 2) << 24 | 0x2030FF); }
    ui_circle(x, y, 7, 0xFF202024);
    ui_circle(x, y, 6, 0xFFB8BAC2);
    ui_circle(x, y, 5, 0xFF505258);
    ui_circle(x, y, 4, mixc(0xFF10104A, 0xFF2020F0, on));
    ui_circle(x, y + 1, 2, mixc(0xFF181860, 0xFF6070FF, on));
    ui_circle(x - 1, y - 2, 1, mixc(0x80FFFFFF, 0xFFFFFFFF, on));
}
static void amp_plate(int x, int y, int f) {
    const int w = 324, h = 118, r = 9;
    // sombra proyectada y canto oscuro
    rrect(x + 4, y + 5, w, h, r, 0x90000000);
    rrect(x - 1, y - 1, w + 2, h + 2, r + 1, 0xFF1C1C20);
    // acero: degradado y vetas de cepillado (lote de rectángulos de 1 px)
    rrect(x, y, w, h, r, 0xFF8E9096);
    ui_grad(x + r, y + 1, w - 2 * r, h - 2, 0xFFB4B6BC, 0xFF6E7076);
    ui_grad(x + 1, y + r, r, h - 2 * r, 0xFFA8AAB0, 0xFF74767C); ui_grad(x + w - r - 1, y + r, r, h - 2 * r, 0xFFA8AAB0, 0xFF74767C);
    ui_rects_begin();
    for (int yy = y + 3; yy < y + h - 3; yy += 2) {
        u32 hsh = (u32)(yy * 2654435761u);
        int len = 60 + (int)(hsh % 200), xs = x + 4 + (int)((hsh >> 9) % (u32)(w - 8 - len));
        u32 col = (hsh >> 20) & 1 ? 0x22FFFFFF : 0x1C000000;
        ui_rects_add(xs, yy, len, 1, col);
        ui_rects_add(x + 4 + (int)((hsh >> 13) % (u32)(w - 40)), yy + 1, 30 + (int)((hsh >> 5) % 60), 1, (hsh >> 22) & 1 ? 0x16FFFFFF : 0x14000000);
    }
    ui_rects_end();
    // reflejo de los focos: franja diagonal ancha y suave (fija)
    ui_quad(x + 60, y + 1, x + 20, y + h - 1, x + 90, y + h - 1, x + 130, y + 1, 0x26FFFFFF, 0x06FFFFFF);
    ui_quad(x + 142, y + 1, x + 102, y + h - 1, x + 114, y + h - 1, x + 154, y + 1, 0x18FFFFFF, 0x04FFFFFF);
    // bisel: luz arriba/izquierda, sombra abajo/derecha
    ui_rect(x + r, y, w - 2 * r, 1, 0xC0FFFFFF); ui_rect(x + r, y + 1, w - 2 * r, 1, 0x50FFFFFF);
    ui_rect(x, y + r, 1, h - 2 * r, 0x80FFFFFF);
    ui_rect(x + r, y + h - 1, w - 2 * r, 1, 0xA0000000); ui_rect(x + w - 1, y + r, 1, h - 2 * r, 0x80000000);
    // texto grabado en el metal: filo de luz debajo, letra oscura encima
    {   const char *t = "ROCK BAND  ·  UNPLUGGED";                       // grabado: hueco oscuro con el filo de abajo iluminado
        int tw = ui_text_sc_w(t, 5, 4), tx = x + w / 2 - tw / 2, ty = y + 9;
        ui_text_sc(tx, ty + 1, 0x90FFFFFF, t, 5, 4);
        ui_text_sc(tx, ty, 0xFF34343A, t, 5, 4); }
    // rejilla del altavoz: marco cromado, tela negra con trama, sombra interior arriba
    int gx = x + 14, gy = y + 30, gw = w - 28, gh = 74;
    ui_rect(gx - 3, gy - 3, gw + 6, gh + 6, 0xFF2A2A2E);
    ui_grad(gx - 2, gy - 2, gw + 4, gh + 4, 0xFF5C5E64, 0xFFD0D2D8);           // cromo (sombra arriba, luz abajo: hundido)
    ui_rect(gx, gy, gw, gh, 0xFF0E0C0C);
    ui_rects_begin();
    for (int xx = gx + 1; xx < gx + gw; xx += 3) ui_rects_add(xx, gy, 1, gh, 0x30808080);
    for (int yy = gy + 1; yy < gy + gh; yy += 3) ui_rects_add(gx, yy, gw, 1, 0x26808080);
    ui_rects_end();
    // retroiluminación roja que se calienta (válvulas): sube en ~1,5 s y luego respira muy despacio
    int warm = f < 40 ? 0 : f < 130 ? (f - 40) * 255 / 90 : 255;
    if (warm > 0) {
        int br = warm * (200 + wave8(180, 0) * 55 / 255) / 255;
        u32 a1 = (u32)(br * 0x80 / 255) << 24, a0 = 0;
        int cy = gy + gh / 2, hh = gh / 2 - 4;
        ui_grad(gx + 20, cy - hh, gw - 40, hh, a0 | 0x1010E0, a1 | 0x1010E0);
        ui_grad(gx + 20, cy, gw - 40, hh, a1 | 0x1010E0, a0 | 0x1010E0);
    }
    ui_grad(gx, gy, gw, 8, 0xA0000000, 0x00000000);                        // sombra interior
    // MULTIPLAYER: rojo, sombra dura negra, centrado en la rejilla
    {   int n = 27, tw = ui_title_w("MULTIPLAYER", n, 16), tx = x + w / 2 - tw / 2, ty = tty(gy, gh - 10, n, 16);
        ui_title(tx + 3, ty + 3, T_WHITE, 0xFF000000, "MULTIPLAYER", n, 16);
        ui_title(tx, ty, T_RED, 0xFFFFFFFF, "MULTIPLAYER", n, 16);
        if (f >= 70) grille_bolts(gx + 14, gx + gw - 14, ty + 16 * n / 16 + 14, f - 70);
    }
    screw(x + 9, y + 9, 0); screw(x + w - 10, y + 9, 1); screw(x + 9, y + h - 10, 2); screw(x + w - 10, y + h - 10, 3);
    int on = f < 26 ? 0 : f < 56 ? (f - 26) * 255 / 30 : 255;               // el piloto se enciende al asentarse
    jewel(x + w - 30, y + 16, on);
}
static void draw_logo(int f) {
    // la placa cae desde arriba, rebota un poco y tiembla (sin luz)
    int y;
    if (f < 12) y = -130 + (f * f) * 138 / 144;                             // caída acelerada hasta y = 8
    else { int e = f - 12; y = 8 - (e < 14 ? (int)(7.0f * fsin((float)e * 0.45f) * (float)(14 - e) / 14.0f) : 0); if (y > 8) y = 8; }
    int x = 78 + slam_shake(f - 12, 3);
    amp_plate(x, y, f);
}

static const char *net_status(void) {
    switch (g_net_state) {
    case NET_NO_WLAN: return "Activa «WLAN» en Ajustes → Redes de PPSSPP";
    case NET_ERROR: return "Error de red (¿está la Wi-Fi conectada?)";
    case NET_READY: return 0;
    default: return "Conectando a la red de casa…";
    }
}

static void draw_menu(void) {
    static const char *opt[3] = {"CREAR PARTIDA", "UNIRSE A UNA PARTIDA", "SALIR"};
    static const char *sub[3] = {"Tú eliges las canciones (anfitrión)", "Busca la partida de tu compañero", "Volver al juego"};
    static const int ico[3] = {ICON_CROWN, ICON_LINK, ICON_SKULL};
    static int mf, last;
    if (frame - last > 3) mf = 0;                                  // se acaba de abrir: animación de entrada
    last = frame; mf++;
    stage_bg(-1);
    ui_rect(0, 0, 480, 272, 0x18000000);
    draw_logo(mf);
    for (int i = 0; i < 3; i++) {
        int y = 140 + i * 32, sel = i == cursor;
        int e = mf < 30 + i * 4 ? (30 + i * 4 - mf) * 24 : 0;      // las opciones entran desde la izquierda
        if (e > 480) continue;
        int x = 120 - e, w = 240;
        if (sel) rb_sel(x, y - 4, w, 28);
        else slant(x, y - 4, w, 28, 9, 0xC0100808, 0xC0040202);
        int bob = sel ? wave8(40, 0) / 128 : 0;
        ui_icon(x + 14, y - 1 - bob, 22, ico[i], sel ? 0xFFFFFFFF : 0xFF808080);
        tt(x + 44, tty(y - 4, 28, 5, 8), sel ? T_WHITE : T_CHROME, sel ? 0xFFFFFFFF : 0xFFC0C0C0, opt[i], 5, 8);
    }
    ui_textc(240, 238, 0xFFE0E0E0, sub[cursor % 3]);
    {   const char *h = "× Elegir   ○ Volver";
        int w = ui_text_w(h) + 22;
        slant(240 - w / 2, 252, w, 18, 5, 0xE0000000, 0xE0101010);
        ui_textc(240, 253, 0xFFE0E0E0, h); }
}

// ---- Selector LAN (Crear / Unirse en red local) y Lobby Online (Salas 4 dígitos + Relay Oracle Cloud) ----
static int lan_cur;
static int ol_cur, ol_sub;            // ol_sub: 0 = lobby principal, 1 = teclado código 4 dígitos, 2 = selector servidor oficial/privado
static u8  ol_digits[4] = {1, 0, 0, 0};
static int ol_dpos;
static u8  ol_ip[4];
static int ol_ipos;
static int ol_srv_mode;               // 0 = Servidor Oficial Deluxe Unplugged, 1 = Servidor Privado (IP personalizada)
static int ol_pub_created;

static void lan_open(void) {
    net_set_lan();
    lan_cur = 0;
    phase = PH_LAN_MENU;
    g_block_input = 1;
}

static void ol_open(void) {
    ol_cur = 0; ol_sub = 0; ol_dpos = 0;
    u32 rip = net_get_relay_ip();
    memcpy(ol_ip, &rip, 4);
    ol_ipos = 0;
    phase = PH_ONLINE;
    g_block_input = 1;
    net_online_browse();
}

static void lan_menu_tick(u32 pressed) {
    if (pressed & (PSP_CTRL_UP | PSP_CTRL_DOWN)) lan_cur ^= 1;
    if (pressed & PSP_CTRL_CIRCLE) {
        phase = PH_OFF; g_block_input = 0;
        rel_mask = PSP_CTRL_CIRCLE; g_mask_buttons |= rel_mask;
        return;
    }
    if (pressed & PSP_CTRL_CROSS) {
        net_set_lan();
        start_session(lan_cur == 0 ? ROLE_HOST : ROLE_CLIENT);
        return;
    }
    rbu_draw_popup_band(66, 146, "LOCAL (LAN)");
    static const char *const opts[2] = {"CREAR PARTIDA", "UNIRSE A UNA PARTIDA"};
    static const char *const subs[2] = {"Anfitrión · tú eliges las canciones", "Invitado · busca la partida en tu Wi-Fi"};
    static const int icos[2] = {ICON_CROWN, ICON_LINK};
    for (int i = 0; i < 2; i++) {
        int y = 112 + i * 32, sel = (i == lan_cur);
        if (sel) rbu_draw_highlight(96, y - 4, 288, 26);
        ui_icon(118, y - 1, 20, icos[i], sel ? C_CYAN : 0xFF88929Au);
        rbu_ftext_sh(RF_LARGE, 148, y - 2, sel ? 0xFFFFFFFFu : 0xFFD0D4D8u, opts[i], 19, 31);
    }
    rbu_ftextc(RF_LIST, 240, 182, C_DIM, subs[lan_cur & 1], 1, 1);
    rbu_draw_helpbar("○ VOLVER", "", "× ELEGIR");
}

static void online_tick(u32 pressed) {
    char b[96], cnt_s[24];
    int total_rows = 3 + g_ol_room_n;
    if (ol_cur >= total_rows) ol_cur = total_rows - 1;
    if (ol_cur < 0) ol_cur = 0;

    if (ol_sub == 1) {
        // Modal: ingresar código de sala de 4 dígitos
        if (pressed & PSP_CTRL_LEFT)  ol_dpos = (ol_dpos + 3) & 3;
        if (pressed & PSP_CTRL_RIGHT) ol_dpos = (ol_dpos + 1) & 3;
        if (pressed & PSP_CTRL_UP) {
            int mn = (ol_dpos == 0) ? 1 : 0;
            ol_digits[ol_dpos] = (u8)((ol_digits[ol_dpos] >= 9) ? mn : ol_digits[ol_dpos] + 1);
        }
        if (pressed & PSP_CTRL_DOWN) {
            int mn = (ol_dpos == 0) ? 1 : 0;
            ol_digits[ol_dpos] = (u8)((ol_digits[ol_dpos] <= mn) ? 9 : ol_digits[ol_dpos] - 1);
        }
        if (pressed & PSP_CTRL_CIRCLE) { ol_sub = 0; }
        else if (pressed & PSP_CTRL_CROSS) {
            u16 code = (u16)(ol_digits[0] * 1000 + ol_digits[1] * 100 + ol_digits[2] * 10 + ol_digits[3]);
            ol_sub = 0;
            net_online_join(code);
            start_session(ROLE_CLIENT);
            return;
        }
    } else if (ol_sub == 2) {
        // Modal: elegir entre Servidor Oficial Deluxe Unplugged o Servidor Privado (IP personalizada)
        if (pressed & PSP_CTRL_TRIANGLE) {
            ol_srv_mode ^= 1;
        } else if (ol_srv_mode == 0) {
            if (pressed & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) ol_srv_mode = 1;
        } else {
            if (pressed & PSP_CTRL_LEFT)     ol_ipos = (ol_ipos + 3) & 3;
            if (pressed & PSP_CTRL_RIGHT)    ol_ipos = (ol_ipos + 1) & 3;
            if (pressed & PSP_CTRL_UP)       ol_ip[ol_ipos] = (u8)((ol_ip[ol_ipos] + 1) & 0xFF);
            if (pressed & PSP_CTRL_DOWN)     ol_ip[ol_ipos] = (u8)((ol_ip[ol_ipos] + 255) & 0xFF);
            if (pressed & PSP_CTRL_RTRIGGER) ol_ip[ol_ipos] = (u8)((ol_ip[ol_ipos] + 10) & 0xFF);
            if (pressed & PSP_CTRL_LTRIGGER) ol_ip[ol_ipos] = (u8)((ol_ip[ol_ipos] + 246) & 0xFF);
        }
        if (pressed & PSP_CTRL_CIRCLE) { ol_sub = 0; }
        else if (pressed & PSP_CTRL_CROSS) {
            if (ol_srv_mode == 0) {
                net_online_set_official(1);
                ol_sub = 0;
                net_online_browse();
                set_toast("Servidor Oficial activado");
            } else {
                u32 nip = 0; memcpy(&nip, ol_ip, 4);
                net_online_set_relay(nip, net_get_relay_port(), 1);
                ol_sub = 0;
                net_online_browse();
                set_toast("Servidor privado guardado");
            }
        }
    } else {
        if (pressed & PSP_CTRL_UP)   ol_cur = (ol_cur + total_rows - 1) % total_rows;
        if (pressed & PSP_CTRL_DOWN) ol_cur = (ol_cur + 1) % total_rows;
        if (pressed & PSP_CTRL_SQUARE) {
            u32 rip = net_get_relay_ip();
            memcpy(ol_ip, &rip, 4);
            ol_srv_mode = net_is_official_relay() ? 0 : 1;
            ol_ipos = 0; ol_sub = 2;
        } else if (pressed & PSP_CTRL_CIRCLE) {
            net_online_leave();
            net_set_lan();
            net_request(0);
            phase = PH_OFF; g_block_input = 0;
            rel_mask = PSP_CTRL_CIRCLE; g_mask_buttons |= rel_mask;
            return;
        } else if (pressed & PSP_CTRL_CROSS) {
            if (ol_cur == 0 || ol_cur == 1) {
                ol_pub_created = (ol_cur == 0);
                net_online_create(ol_pub_created);
                start_session(ROLE_HOST);
                return;
            } else if (ol_cur == 2) {
                if (ol_digits[0] < 1) ol_digits[0] = 1;
                ol_dpos = 0; ol_sub = 1;
            } else if (ol_cur - 3 < g_ol_room_n) {
                u16 code = g_ol_rooms[ol_cur - 3].code;
                net_online_join(code);
                start_session(ROLE_CLIENT);
                return;
            }
        }
    }

    // ---- Dibujo oficial 2 paneles estilo QuickPlaySelect ----
    int is_off = net_is_official_relay();
    rbu_draw_screen_bg();
    if (is_off) {
        if (g_ol_srv_rtt_ms >= 0) mini_snprintf(b, sizeof(b), "SERVIDOR OFICIAL DELUXE UNPLUGGED  ·  %d ms", g_ol_srv_rtt_ms);
        else mini_snprintf(b, sizeof(b), "SERVIDOR OFICIAL DELUXE UNPLUGGED");
    } else {
        if (g_ol_srv_rtt_ms >= 0) mini_snprintf(b, sizeof(b), "SERVIDOR PRIVADO: %s  ·  %d ms", g_ol_server_str, g_ol_srv_rtt_ms);
        else mini_snprintf(b, sizeof(b), "SERVIDOR PRIVADO: %s", g_ol_server_str);
    }
    rbu_draw_header("MULTIJUGADOR ONLINE", b);

    // Panel izquierdo: estado de conexión + tipo de servidor + bandera propia + ayuda contextual
    rbu_draw_ornate_panel(24, 61, 146, 180, 0);
    if (g_net_state != NET_READY) mini_snprintf(cnt_s, sizeof(cnt_s), "CONECTANDO");
    else mini_snprintf(cnt_s, sizeof(cnt_s), "%d SALA%s", g_ol_room_n, g_ol_room_n == 1 ? "" : "S");
    rbu_draw_swirl_box(30, 79, 134, 22, cnt_s);
    {
        const char *ns = net_status();
        const char *st = ns ? ns : (g_ol_err == OL_ERR_NO_SERVER ? "Configura la IP con □" : "En línea · listo");
        u32 sc = ns ? C_GOLD : (g_ol_err == OL_ERR_NO_SERVER ? C_WARN : C_OK);
        rbu_ftext_sh(RF_LIST, 32, 108, 0xFF959595u, "Estado:", 7, 8);
        if (!ns && g_ol_err != OL_ERR_NO_SERVER && flag_valid(g_ol_my_cc)) {
            draw_flag(32, 123, 15, 10, g_ol_my_cc);
            if (g_ol_srv_rtt_ms >= 0) mini_snprintf(b, sizeof(b), "%s · %d ms", g_ol_my_cc, g_ol_srv_rtt_ms);
            else mini_snprintf(b, sizeof(b), "%s · En línea", g_ol_my_cc);
            rbu_ftext_sh(RF_LIST, 52, 120, g_ol_srv_rtt_ms >= 0 ? ol_ping_col(g_ol_srv_rtt_ms) : C_OK, b, 13, 16);
        } else {
            rbu_wrap_text(RF_LIST, 32, 120, 130, 12, sc, st, 13, 16, 2);
        }

        // Indicador claro: Servidor Oficial vs Servidor Privado
        ui_rect(32, 140, 130, 15, is_off ? 0xD016343Cu : 0xD0382A0Eu);
        ui_rect(32, 140, 130, 1, is_off ? C_CYAN : C_GOLD);
        rbu_ftextc(RF_LIST, 97, 139, is_off ? C_CYAN : C_GOLD, is_off ? "SERVIDOR OFICIAL" : "SERVIDOR PRIVADO", 12, 16);

        const char *tip = ol_cur == 0 ? "Crea una sala visible para todos y recibe un código de 4 dígitos."
                        : ol_cur == 1 ? "Crea una sala privada: solo puede entrar quien tenga el código."
                        : ol_cur == 2 ? "Escribe el código de 4 dígitos que te pasó tu amigo."
                        : "Pulsa × para unirte directo a esta sala pública.";
        rbu_wrap_text(RF_LIST, 32, 162, 130, 12, 0xFFC8D0D6u, tip, 13, 16, 4);
        rbu_ftext_sh(RF_LIST, 32, 220, C_DIM, "□ Cambiar servidor", 13, 16);
    }

    // Panel derecho: acciones + salas abiertas en vivo
    rbu_draw_ornate_panel(178, 61, 278, 180, 1);
    rbu_draw_scrollbar(446, 68, 164, ol_cur, 1, total_rows);
    rbu_draw_catbar(182, 63, 260, 15, "SALAS ONLINE", "");
    static const char *const act[3] = {"CREAR SALA PÚBLICA", "CREAR SALA PRIVADA", "UNIRSE POR CÓDIGO"};
    static const int aico[3] = {ICON_CROWN, ICON_STAR, ICON_LINK};
    for (int i = 0; i < 3; i++) {
        int y = 80 + i * 18, sel = (ol_cur == i && ol_sub == 0);
        if (sel) rbu_draw_highlight(182, y, 260, 17);
        ui_icon(188, y + 2, 13, aico[i], sel ? C_CYAN : 0xFF88929Au);
        rbu_ftext_sh(RF_LIST, 206, y, sel ? 0xFFFFFFFFu : 0xFFD8DCE0u, act[i], 1, 1);
    }
    rbu_draw_catbar(182, 138, 260, 15, "SALAS ABIERTAS", g_ol_room_n ? "(× UNIRSE)" : "(VACÍO)");
    if (g_ol_room_n == 0) {
        rbu_ftextc(RF_LIST, 312, 176, C_DIM, g_net_state == NET_READY ? "No hay salas públicas abiertas" : "Conectando al servidor...", 13, 16);
    } else {
        int maxv = g_ol_room_n > 5 ? 5 : g_ol_room_n;
        for (int i = 0; i < maxv; i++) {
            int r = 3 + i, y = 155 + i * 16, sel = (ol_cur == r && ol_sub == 0);
            if (sel) rbu_draw_highlight(182, y, 260, 16);
            int tx = draw_flag(188, y + 3, 15, 10, g_ol_rooms[i].cc) ? 208 : 190;
            mini_snprintf(b, sizeof(b), "#%04d  %s", (int)g_ol_rooms[i].code, g_ol_rooms[i].name[0] ? g_ol_rooms[i].name : "ROCKER");
            rbu_ftext_sh(RF_LIST, tx, y - 1, sel ? C_GOLD : 0xFFE0E4E8u, b, 1, 1);
            mini_snprintf(b, sizeof(b), "%ds", (int)g_ol_rooms[i].age_s);
            rbu_ftext_sh(RF_LIST, 434 - rbu_fw(RF_LIST, b, 13, 16), y - 1, C_DIM, b, 13, 16);
        }
    }

    // Sub-modales oficiales encima del lobby
    if (ol_sub == 1) {
        rbu_draw_popup_band(66, 144, "CÓDIGO DE SALA");
        rbu_ftextc(RF_LIST, 240, 106, C_DIM, "Introduce los 4 dígitos de tu amigo", 1, 1);
        for (int i = 0; i < 4; i++) {
            int bx = 148 + i * 48, by = 128, sel = (i == ol_dpos);
            ui_rect(bx, by, 38, 42, sel ? 0xE81C444Cu : 0xD00B0F14u);
            ui_rect(bx, by, 38, 2, sel ? C_GOLD : 0x80808890u);
            ui_rect(bx, by + 40, 38, 2, sel ? C_GOLD : 0x80808890u);
            char ds[4]; ds[0] = (char)('0' + ol_digits[i]); ds[1] = 0;
            if (g_rf[RF_TITLE].tab) rbu_ftextc(RF_TITLE, bx + 19, by + 6, sel ? C_GOLD : 0xFFFFFFFFu, ds, 28, 39);
            else rbu_ftextc(RF_LARGE, bx + 19, by + 8, sel ? C_GOLD : 0xFFFFFFFFu, ds, 24, 31);
        }
        rbu_ftextc(RF_LIST, 240, 180, C_DIM, "◄ ► DÍGITO    ▲ ▼ CAMBIAR", 13, 16);
        rbu_draw_helpbar("○ VOLVER", "", "× UNIRSE A SALA");
        return;
    }
    if (ol_sub == 2) {
        rbu_draw_popup_band(52, 170, "SERVIDOR ONLINE");
        // Selector de pestañas: SERVIDOR OFICIAL | SERVIDOR PRIVADO
        for (int t = 0; t < 2; t++) {
            int tx = (t == 0) ? 66 : 246, ty = 92, tw = 168, th = 22, act = (ol_srv_mode == t);
            if (act) {
                rbu_draw_highlight(tx, ty, tw, th);
                ui_rect(tx, ty, tw, 2, t == 0 ? C_CYAN : C_GOLD);
            } else {
                ui_rect(tx, ty, tw, th, 0xC80B0F14u);
                ui_rect(tx, ty, tw, 1, 0x60808890u);
            }
            rbu_ftextc(RF_LIST, tx + tw / 2, ty + 2, act ? 0xFFFFFFFFu : C_DIM,
                       t == 0 ? "SERVIDOR OFICIAL" : "SERVIDOR PRIVADO", 1, 1);
        }
        if (ol_srv_mode == 0) {
            rbu_ftextc(RF_LARGE, 240, 128, C_CYAN, "Servidor Oficial Deluxe Unplugged", 17, 31);
            rbu_ftextc(RF_LIST, 240, 158, 0xFFEAECEEu, "Santiago, Chile  ·  Activo 24/7  ·  Gratuito", 1, 1);
            rbu_ftextc(RF_LIST, 240, 178, C_DIM, "Recomendado · sin configurar IP ni puertos", 13, 16);
            rbu_draw_helpbar("○ CANCELAR", "◄► / △ PRIVADO", "× USAR OFICIAL");
        } else {
            rbu_ftextc(RF_LIST, 240, 120, C_DIM, "IP del servidor privado (propio / comunidad)", 13, 16);
            for (int i = 0; i < 4; i++) {
                int bx = 104 + i * 70, by = 138, sel = (i == ol_ipos);
                ui_rect(bx, by, 56, 36, sel ? 0xE81C444Cu : 0xD00B0F14u);
                ui_rect(bx, by, 56, 2, sel ? C_GOLD : 0x80808890u);
                ui_rect(bx, by + 34, 56, 2, sel ? C_GOLD : 0x80808890u);
                char os[8]; mini_snprintf(os, sizeof(os), "%d", (int)ol_ip[i]);
                rbu_ftextc(RF_LARGE, bx + 28, by + 7, sel ? C_GOLD : 0xFFFFFFFFu, os, 20, 31);
                if (i < 3) rbu_ftextc(RF_LARGE, bx + 63, by + 12, C_DIM, ".", 20, 31);
            }
            rbu_ftextc(RF_LIST, 240, 182, C_DIM, "◄ ► BLOQUE   ▲ ▼ ±1   " BTN_L " " BTN_R " ±10", 13, 16);
            rbu_draw_helpbar("○ CANCELAR", "△ VOLVER A OFICIAL", "× GUARDAR IP");
        }
        return;
    }

    rbu_draw_helpbar("○ VOLVER", "□ SERVIDOR", "× ELEGIR");
}

static void draw_link(void) {
    if (g_ol_mode) {
        char buf[80];
        rbu_draw_popup_band(62, 154, role == ROLE_HOST ? "SALA ONLINE" : "UNIENDO A SALA");
        const char *ns = net_status();
        if (ns) {
            rbu_ftextc(RF_MED, 240, 130, C_GOLD, ns, 7, 8);
            rbu_draw_helpbar("○ CANCELAR", "", "");
            return;
        }
        if (g_ol_state == OL_ERROR) {
            const char *em = g_ol_err == OL_ERR_NOT_FOUND ? "Esa sala no existe o ya se cerró"
                           : g_ol_err == OL_ERR_FULL      ? "Esa sala ya está llena"
                           : g_ol_err == OL_ERR_NO_SERVER ? "No hay IP de servidor configurada"
                           : "El servidor online no responde";
            rbu_ftextc(RF_MED, 240, 124, C_WARN, em, 7, 8);
            if (net_is_official_relay()) mini_snprintf(buf, sizeof(buf), "Servidor Oficial Deluxe Unplugged");
            else mini_snprintf(buf, sizeof(buf), "Servidor Privado: %s", g_ol_server_str);
            rbu_ftextc(RF_LIST, 240, 154, C_DIM, buf, 1, 1);
            rbu_draw_helpbar("○ VOLVER", "", "");
            return;
        }
        if (role == ROLE_HOST && g_ol_state == OL_WAITING && g_ol_code) {
            mini_snprintf(buf, sizeof(buf), "CÓDIGO: %04d", (int)g_ol_code);
            if (g_rf[RF_TITLE].tab) rbu_ftextc(RF_TITLE, 240, 108, C_GOLD, buf, 28, 39);
            else rbu_ftextc(RF_LARGE, 240, 110, C_GOLD, buf, 24, 31);
            static const char *dots[4] = {"", ".", "..", "..."};
            mini_snprintf(buf, sizeof(buf), "Esperando a tu compañero%s", dots[(link_dots / 20) & 3]);
            rbu_ftextc(RF_MED, 240, 148, 0xFFEAECEEu, buf, 7, 8);
            rbu_ftextc(RF_LIST, 240, 170, C_DIM, ol_pub_created ? "Sala pública · visible en la lista" : "Sala privada · comparte el código", 1, 1);
            if (flag_valid(g_ol_my_cc) || g_ol_srv_rtt_ms >= 0) {
                if (flag_valid(g_ol_my_cc) && g_ol_srv_rtt_ms >= 0)
                    mini_snprintf(buf, sizeof(buf), "%s  ·  %d ms", g_ol_my_cc, g_ol_srv_rtt_ms);
                else if (flag_valid(g_ol_my_cc))
                    mini_snprintf(buf, sizeof(buf), "Región: %s", g_ol_my_cc);
                else
                    mini_snprintf(buf, sizeof(buf), "Ping servidor: %d ms", g_ol_srv_rtt_ms);
                int tw = rbu_fw(RF_LIST, buf, 13, 16);
                int has_f = flag_valid(g_ol_my_cc);
                int total_w = tw + (has_f ? 21 : 0);
                int sx = 240 - total_w / 2;
                if (has_f) { draw_flag(sx, 193, 15, 10, g_ol_my_cc); sx += 21; }
                rbu_ftext_sh(RF_LIST, sx, 190, g_ol_srv_rtt_ms >= 0 ? ol_ping_col(g_ol_srv_rtt_ms) : C_DIM, buf, 13, 16);
            }
            rbu_draw_helpbar("○ CANCELAR", "", "");
            return;
        }
        static const char *dots[4] = {"", ".", "..", "..."};
        if (g_ol_state == OL_PAIRED) {
            mini_snprintf(buf, sizeof(buf), "Sala %04d emparejada · enlazando%s", (int)g_ol_code, dots[(link_dots / 15) & 3]);
        } else if (role == ROLE_HOST) {
            mini_snprintf(buf, sizeof(buf), "Creando sala en el servidor%s", dots[(link_dots / 18) & 3]);
        } else {
            mini_snprintf(buf, sizeof(buf), "Entrando en la sala %04d%s", (int)g_ol_code, dots[(link_dots / 18) & 3]);
        }
        rbu_ftextc(RF_MED, 240, 130, C_CYAN, buf, 7, 8);
        if (net_is_official_relay()) mini_snprintf(buf, sizeof(buf), "Servidor Oficial Deluxe Unplugged");
        else mini_snprintf(buf, sizeof(buf), "Servidor Privado: %s", g_ol_server_str);
        rbu_ftextc(RF_LIST, 240, 158, C_DIM, buf, 1, 1);
        rbu_draw_helpbar("○ CANCELAR", "", "");
        return;
    }
    panel_ico(0, 68, 480, 144, ICON_LINK, role == ROLE_HOST ? "ANFITRIÓN" : "INVITADO");
    const char *st = net_status();
    char buf[64];
    if (!st) {
        static const char *dots[4] = {"", ".", "..", "..."};
        mini_snprintf(buf, sizeof(buf), "%s%s", role == ROLE_HOST ? "Esperando a tu compañero" : "Buscando la partida",
                      dots[(link_dots / 20) & 3]);
        st = buf;
    }
    // radar: aros cian-petróleo suaves
    for (int i = 0; i < 3; i++) {
        int r = ((link_dots * 2 + i * 40) % 120) / 3;
        u32 a = (u32)(0xB0 - r * 3) << 24;
        ui_icon(240 - 11 - r, 134 - 11 - r, 22 + 2 * r, ICON_RIM, a | (C_CYAN & 0x00FFFFFF));
    }
    ui_circle(240, 134, 16, 0xFF1D140B);
    ui_icon(228, 122, 24, ICON_LINK, C_CYAN);
    if (ver_bad) rbu_ftextc(RF_LIST, 240, 188, C_WARN, "Tu compañero tiene otra versión: actualizad los dos", 1, 1);
    rb_textc(240, 158, 0xFFEAECEEu, st);
    if (g_net_state == NET_READY && g_net_peers == 0)
        rbu_ftextc(RF_LIST, 240, 176, C_DIM, "Nadie más en la red de casa todavía", 1, 1);
    help(0, 0, "○ CANCELAR");
}

// Telón oficial de transición (anfitrión al entrar a QuickPlaySelect y ambos jugadores durante PH_LOAD).
// Muestra al tigre/león oficial en primer plano cuando MainMenu está en RAM, y al pasar por la pantalla nativa Loading
// conserva el mismo damasco, cenefas y tipografías góticas oficiales sin parpadeos ni caídas a estilo simple.
static void draw_rbu_curtain(const char *heading, u32 hcol, const char *sub, const char *bar, int alpha) {
    if (alpha <= 0) return;
    if (alpha >= 250) {
        if (!g_rt[RT_HELP_PAT].pix && !g_rf[RF_LIST].tab) {
            ui_rect(0, 0, 480, 272, 0xFF050709u);
            return;
        }
        rbu_draw_screen_bg();
        if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 0, 480, 272, 64, 32, 0x1E605848u);
        if (g_rt[RT_TENTACLES].pix) {
            rbu_tex(RT_TENTACLES, 412, 0, 72, 272, 0xC8FFFFFFu, 1, 1);
        }
        if (g_rt[RT_WING].pix) {
            rbu_tex(RT_WING, 336, 10, 120, 56, 0x50D0E4ECu, 0, 0);
        }
        {
            const int by = 84, bh = 104;
            ui_rect(0, 0, 480, by, 0x44000000u);
            ui_rect(0, by + bh, 480, 272 - (by + bh), 0x44000000u);
            ui_rect(0, by, 480, bh, 0xF2080A0Du);
            if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, by, 480, bh, 64, 32, 0x30746C58u);
            ui_grad(0, by, 480, 14, 0x80000000u, 0x00000000u);
            ui_grad(0, by + bh - 14, 480, 14, 0x00000000u, 0x80000000u);
            int trim = g_rt[RT_POPUP_TRIM].pix ? RT_POPUP_TRIM : (g_rt[RT_TOP_PAT].pix ? RT_TOP_PAT : RT_HELP_TRIM);
            if (g_rt[trim].pix) {
                int th = (trim == RT_HELP_TRIM) ? 8 : 12;
                rbu_trim_h(trim, 0, by - th / 2, 480, th, 0xE8D0C8BCu);
                rbu_trim_h(trim, 0, by + bh - th / 2, 480, th, 0xE8D0C8BCu);
            }
        }
        int has_tiger = g_rt[RT_TIGER1].pix != 0;
        if (has_tiger) {
            rbu_tex(RT_TIGER1, -4, 4, 128, 256, 0xF8FFFFFFu, 0, 0);
            if (g_rt[RT_TIGER2].pix) rbu_tex(RT_TIGER2, 124, 4, 64, 128, 0xF8FFFFFFu, 0, 0);
            if (g_rt[RT_TIGER_EYE].pix) {
                u32 ea = (u32)(90 + (wave8(48, 0) * 165) / 255) << 24;
                rbu_tex(RT_TIGER_EYE, 74, 99, 14, 14, ea | 0x00FFFFFFu, 0, 0);
                rbu_tex(RT_TIGER_EYE, 100, 107, 14, 14, ea | 0x00FFFFFFu, 0, 0);
            }
        }
        int tx = has_tiger ? 196 : 168;
        if (!has_tiger) {
            int sp = wave8(48, 0) >> 5;
            ui_circle(136, 136, 20, 0xFF1D140Au);
            if (!rbu_icon_glyph(118, 118, 36, 0x043F, 0xFFFFFFFFu))
                ui_icon(118, 118, 36, ICON_DISC, mixc(C_TEAL, C_TEAL_HI, wave8(48, 0)));
            ui_rect(135 + (sp < 4 ? sp : 7 - sp) - 2, 118, 2, 8, 0xA0FFFFFFu);
        }
        if (g_rf[RF_TITLE].tab) {
            rbu_ftext_sh(RF_TITLE, tx, 108, hcol, heading, 24, 39);
        } else {
            rbu_ftext_sh(RF_LARGE, tx, 112, hcol, heading, 22, 31);
        }
        if (sub && sub[0]) {
            if (g_rf[RF_MED].tab) rbu_ftext_sh(RF_MED, tx + 2, 142, 0xFFEAECEEu, sub, 7, 8);
            else rb_text(tx + 2, 142, 0xFFEAECEEu, sub);
        }
        rbu_draw_helpbar("", bar ? bar : "", "");
    } else {
        u32 a = (u32)alpha << 24;
        ui_rect(0, 0, 480, 272, a | 0x000A0806u);
    }
}

static void draw_host_transition(int alpha) {
    static const char *dots[4] = {"", ".", "..", "..."};
    char msg[64];
    mini_snprintf(msg, sizeof(msg), "Abriendo selección de canciones%s", dots[(frame / 16) & 3]);
    draw_rbu_curtain(pick_linked ? "¡CONECTADO!" : "MULTIJUGADOR", C_OK, msg,
                     top_is("Loading") ? "CARGANDO LISTA DE CANCIONES..." : "PREPARANDO LISTA DE CANCIONES", alpha);
}

static const char *song_text_by_hash(u32 hash, int field);

static void draw_load_transition(void) {
    static const char *dots[4] = {"", ".", "..", "..."};
    const char *st = song_text_by_hash(song_hash, 0);
    if (!st || !st[0]) st = song_name[0] ? song_name : "Preparando partida";
    char sub[80], bar[64];
    mini_snprintf(sub, sizeof(sub), "%s", st);
    mini_snprintf(bar, sizeof(bar), "CARGANDO CANCIÓN%s  (%s)", dots[(frame / 16) & 3], diff_name[difficulty & 3]);
    draw_rbu_curtain("¡A TOCAR!", C_GOLD, sub, bar, 255);
}

static void draw_wait_host(void) {
    static const char *dots[4] = {"", ".", "..", "..."};
    char msg[64], b[96];
    panel_ico(0, 68, 480, 144, ICON_LINK, "INVITADO");
    int sp = wave8(48, 0) >> 5;
    ui_circle(116, 146, 22, 0xFF1D140Au);
    if (!rbu_icon_glyph(96, 126, 40, 0x043F, 0xFFFFFFFFu))
        ui_icon(96, 126, 40, ICON_DISC, mixc(C_TEAL, C_TEAL_HI, wave8(48, 0)));
    ui_rect(115 + (sp < 4 ? sp : 7 - sp) - 2, 126, 2, 8, 0xA0FFFFFFu);
    if (g_rf[RF_TITLE].tab) rbu_ftext_sh(RF_TITLE, 152, 114, C_OK, "¡CONECTADO!", 22, 39);
    else rbu_ftext_sh(RF_LARGE, 152, 118, C_OK, "¡CONECTADO!", 20, 31);
    mini_snprintf(msg, sizeof(msg), "El anfitrión está eligiendo canción%s", dots[(frame / 18) & 3]);
    if (g_rf[RF_MED].tab) rbu_ftext_sh(RF_MED, 154, 144, 0xFFEAECEEu, msg, 7, 8);
    else rb_text(154, 144, 0xFFEAECEEu, msg);
    night_line(b, sizeof(b));
    if (b[0]) { ui_icon(154, 168, 15, ICON_TROPHY, C_GOLD); rbu_ftext_sh(RF_LIST, 174, 168, C_GOLD, b, 1, 1); }
    rbu_draw_helpbar("○ SALIR DEL MULTIJUGADOR", "", "");
}

#define SETUP_GO 9                         // fila del botón «¡A TOCAR!» (solo anfitrión)
// ¿La canción elegida es una custom y la tenemos igual los dos? (en el reparto)
enum { SONG_OK, SONG_CHECKING, SONG_MISSING, SONG_DIFF };
static void fp_update(void) {                // en cada fotograma del reparto
    const char *f = role == ROLE_HOST ? song_short_name(song_hash) : (peer_valid ? peer.folder : 0);
    char tmp[FP_NAME]; strncpy(tmp, f ? f : "", FP_NAME); tmp[FP_NAME - 1] = 0;
    for (int i = 0; tmp[i]; i++) if (tmp[i] >= 'a' && tmp[i] <= 'z') tmp[i] -= 32;
    if (memcmp(tmp, my_folder, FP_NAME)) { memcpy(my_folder, tmp, FP_NAME); fp_reset(); }
    my_fp = my_folder[0] ? fp_get(my_folder) : FP_WAIT;
}
static int song_check(void) {
    if (!peer_valid || my_fp == FP_WAIT || peer.phase != PH_SETUP || peer.song_hash != song_hash
        || peer.fp == FP_WAIT || memcmp(peer.folder, my_folder, FP_NAME)) return SONG_CHECKING;
    u32 h = role == ROLE_HOST ? my_fp : peer.fp, c = role == ROLE_HOST ? peer.fp : my_fp;
    if (h == c) return SONG_OK;              // iguales, u oficial en los dos
    return c == FP_NONE ? SONG_MISSING : SONG_DIFF;
}
static int setup_can_go(void) { return popcount4(host_mask) >= 1 && popcount4(host_mask) <= 3 && peer_valid && song_check() == SONG_OK; }
static int x_can_send(void) { int c = song_check(); return !x_id && !g_x_busy && (c == SONG_MISSING || c == SONG_DIFF) && my_fp > FP_NONE; }
static int x_t;
// Envío en el reparto. Devuelve 1 si la pantalla la ocupa la pregunta del invitado.
static int x_tick(u32 *pressed) {
    if (role == ROLE_HOST) {
        if (!x_id) return 0;
        x_t++;
        int mine = peer_valid && peer.x_id == x_id;
        if (mine && peer.x_state == XS_RECV && !x_started) x_started = xfer_start(1, x_id, my_folder, my_fp);
        if (*pressed & PSP_CTRL_CIRCLE) { *pressed = 0; x_cancel(); set_toast("Envío cancelado"); return 0; }
        if (mine && peer.x_state == XS_DONE) { x_cancel(); set_toast("¡Canción enviada!"); }
        else if (mine && peer.x_state == XS_FAIL) { x_cancel(); set_toast("No se ha podido enviar la canción"); }
        else if (x_started && g_x_done && !g_x_ok && !g_x_busy) { x_cancel(); set_toast("No se ha podido enviar la canción"); }
        return 0;
    }
    if (!peer_valid) return 0;
    if (x_id != peer.x_id) {                       // el anfitrión empieza otro, o lo ha cancelado
        if (g_x_busy) { g_x_stop = 1; return 0; }
        if (!peer.x_id) { if (x_state == XS_RECV || x_state == XS_ASK) set_toast("Envío cancelado"); x_id = 0; if (x_state != XS_DONE) x_state = XS_NONE; return 0; }
        int c = song_check();
        if (c == SONG_CHECKING) return 0;
        x_id = peer.x_id; x_started = 0; x_state = XS_FAIL;
        if (!customs_ready()) set_toast("Actualiza el plugin rbcustoms para recibirla");
        else if (g_recv_n >= RECV_MAX) set_toast("Demasiadas canciones recibidas: revisa la lista");
        else if (c == SONG_DIFF) x_state = XS_ASK;
        else if (c == SONG_MISSING) x_state = XS_RECV;
    }
    if (x_id && x_state == XS_RECV) {
        if (*pressed & PSP_CTRL_CIRCLE) { *pressed = 0; g_x_stop = 1; x_state = XS_FAIL; set_toast("Envío cancelado"); return 0; }
        if (!x_started) { x_started = xfer_start(0, x_id, my_folder, peer.fp); if (!x_started && !g_x_busy) { x_state = XS_FAIL; set_toast("No se puede recibir la canción"); } }
        else if (g_x_done && !g_x_busy) {
            if (g_x_ok) { x_state = XS_DONE; customs_refresh(my_folder); set_toast("¡Canción recibida!"); }
            else { x_state = XS_FAIL; set_toast("No se ha podido recibir la canción"); }
        }
    }
    return x_id && x_state == XS_ASK;
}
static void draw_xask(void) {
    panel(0, 68, 480, 144, "VERSIÓN DISTINTA");
    const char *t = song_text_by_hash(song_hash, 0);
    rb_textc(240, 108, 0xFFFFFFFF, t ? t : song_name);
    rbu_ftextc(RF_LIST, 240, 130, C_DIM, "La tuya no es igual que la del anfitrión.", 1, 1);
    rbu_ftextc(RF_LIST, 240, 148, C_TEXT, "Usarás la suya solo en esta sesión.", 1, 1);
    rbu_ftextc(RF_LIST, 240, 166, C_OK, "La tuya se queda como está.", 1, 1);
    rbu_draw_helpbar("○ NO, GRACIAS", 0, "× VALE");
    if (g_pad.pressed & PSP_CTRL_CROSS) x_state = XS_RECV;
    else if (g_pad.pressed & PSP_CTRL_CIRCLE) x_state = XS_FAIL;
}
static int x_bar(void) { return x_id && (role == ROLE_HOST ? 1 : x_state == XS_RECV); }
static void draw_xbar(void) {                      // barra de transferencia en estética oficial RBU
    char b[64];
    int host = role == ROLE_HOST;
    u32 tot = g_x_total, cur = g_x_cur;
    int pm = (x_started && tot > 1000) ? (int)(cur / (tot / 1000)) : 0;
    if (pm > 1000) pm = 1000;
    ui_rect(0, 206, 480, 41, 0xF4080A0Du);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 206, 480, 41, 64, 32, 0x24606468u);
    if (g_rt[RT_HELP_TRIM].pix) rbu_trim_h(RT_HELP_TRIM, 0, 203, 480, 7, 0xD0A8ACB0u);
    rbu_ftext_sh(RF_LIST, 86, 210, C_CYAN, !x_started ? (host ? "Esperando a tu compañero…" : "Preparando…") : host ? "Enviando la canción…" : "Recibiendo la canción…", 1, 1);
    if (tot) {
        u32 a = cur / 104858, c = tot / 104858;
        mini_snprintf(b, sizeof(b), "%d,%d de %d,%d MB", a / 10, a % 10, c / 10, c % 10);
        rbu_ftext_sh(RF_LIST, 394 - rbu_fw(RF_LIST, b, 1, 1), 210, C_DIM, b, 1, 1);
    }
    ui_rect(85, 229, 310, 12, C_FRAME); ui_rect(86, 230, 308, 10, 0xFF0A1016);
    ui_grad(86, 230, 308 * pm / 1000, 10, C_CYAN, C_TEAL);
    mini_snprintf(b, sizeof(b), "%d %%", pm / 10);
    rbu_ftextc(RF_LIST, 240, 227, 0xFFFFFFFF, b, 1, 1);
    rbu_draw_helpbar("○ CANCELAR", 0, "Mientras, podéis elegir instrumentos");
}
static void draw_setup(void) {
    char sub[96], cbuf[24];
    int host = role == ROLE_HOST;
    rbu_draw_screen_bg();
    mini_snprintf(sub, sizeof(sub), "MODO %s  -  %s", versus ? "VERSUS" : "COOP", diff_name[difficulty & 3]);
    rbu_draw_header("REPARTO DE LA BANDA", sub);

    // ---- PANEL IZQUIERDO (idéntico a bannerLT de QuickPlaySelect / customs.jpg) ----
    rbu_draw_ornate_panel(24, 61, 118, 180, 0);
    rbu_draw_swirl_box(30, 79, 106, 22, versus ? "VERSUS" : "COOP");
    if (host) {
        rbu_ftextc(RF_LIST, 83, g_ol_mode ? 104 : 115, 0xFFAEB4B8u, BTN_L " " BTN_R " MODO", 7, 8);
    }
    if (g_ol_mode) {
        int fx = 32, fy = host ? 119 : 108;
        if (draw_flag(fx, fy, 14, 9, g_ol_my_cc)) fx += 18;
        if (draw_flag(fx, fy, 14, 9, g_ol_peer_cc)) fx += 18;
        char pbuf[24];
        if (g_ol_peer_rtt_ms >= 0) mini_snprintf(pbuf, sizeof(pbuf), "%s%d ms", g_ol_p2p ? "P2P " : "", g_ol_peer_rtt_ms);
        else mini_snprintf(pbuf, sizeof(pbuf), "ONLINE");
        rbu_ftext_sh(RF_LIST, fx, fy - 3, g_ol_peer_rtt_ms >= 0 ? ol_ping_col(g_ol_peer_rtt_ms) : C_CYAN, pbuf, 12, 16);
    }
    {
        const char *ti = song_text_by_hash(song_hash, 0), *ar = song_text_by_hash(song_hash, 1);
        int sy = g_ol_mode ? 132 : 130;
        rbu_ftext_sh(RF_LIST, 32, sy, 0xFF959595u, "Canción:", 7, 8);
        int nl = rbu_wrap_text(RF_LIST, 32, sy + 11, 102, 11, 0xFFE2E6E8u, ti ? ti : song_name, 7, 8, 2);
        int ay = sy + 13 + nl * 11;
        if (ti && ar && ar[0]) {
            rbu_ftext_sh(RF_LIST, 32, ay, 0xFF959595u, "Artista:", 7, 8);
            rbu_wrap_text(RF_LIST, 32, ay + 11, 102, 11, 0xFFD0D4D8u, ar, 7, 8, 2);
        }
    }

    // mensaje contextual en la parte baja del panel izquierdo
    const char *info = 0; u32 ic = 0xFFB8BEC2u;
    if (popcount4(host_mask) < 1 || popcount4(host_mask) > 3) { info = "Cada uno debe llevar al menos 1 instrumento"; ic = C_WARN; }
    else if (host && !peer_valid) { info = "Esperando a tu compañero…"; ic = C_WARN; }
    else if (song_check() == SONG_MISSING) { info = host ? "Tu compañero no tiene esta canción" : "No tienes esta canción: pídela al anfitrión"; ic = C_WARN; }
    else if (song_check() == SONG_DIFF) { info = "Versiones distintas de esta canción"; ic = C_WARN; }
    else if (song_check() == SONG_CHECKING) { info = "Comprobando canción…"; }
    else if (cursor == SETUP_GO) info = "Pulsa × para empezar";
    else if (cursor >= 4 && !host) info = "Lo elige el anfitrión";
    else if (cursor == 4 && versus) info = duel_mode ? "Duelo: ambos tocáis cada solo" : "Cada uno toca sus propios solos";
    else if (cursor == 7 && chaos_level == CHAOS_CUSTOM) info = host ? "× o □ para elegir efectos" : "Efectos elegidos por el anfitrión";
    else if (cursor == 7 && chaos_level) info = chaos_level == CHAOS_MAX ? "Descontrol total: apagones y bombas" :
                                                chaos_level == CHAOS_CRAZY ? "Efectos cada 15-20 s" : "Un efecto cada 25-35 s";
    else if (cursor == 8) info = "Anfitrión e invitado se turnan al elegir";
    else if (versus && game_mode == MODE_NORMAL && !nofail) { info = "Se puede caer: quien cae pierde"; ic = C_WARN; }
    else if (game_mode == MODE_NORMAL && !nofail) { info = "Pistas pueden fallar · éxtasis rescata"; ic = C_WARN; }
    else if (cursor == 6) info = "Sin fallo: ninguna pista puede caer";
    else if (game_mode == MODE_WARMUP) info = "Sin frases: tocáis todas las notas";
    else if (game_mode == MODE_SURVIVAL) { info = "Se puede fallar · instrumento libre"; ic = C_WARN; }
    else if (versus) info = "VERSUS: puntos y estrellas propios";
    else info = "COOP: combo y puntos compartidos";
    if (info) rbu_wrap_text(RF_LIST, 32, 194, 102, 11, ic, info, 13, 16, 3);

    // ---- PANEL DERECHO (idéntico a bannerRT de QuickPlaySelect / customs.jpg) ----
    rbu_draw_ornate_panel(152, 61, 304, 180, 1);
    rbu_draw_scrollbar(446, 68, 164, cursor, 1, 10);

    // Cabecera de categoría 1: INSTRUMENTOS (mismo estilo que "ÉXITOS DE LOS 70")
    rbu_draw_catbar(156, 63, 286, 15, "INSTRUMENTOS", host ? "(TÚ / COMPAÑERO)" : "(BANDA)");
    for (int i = 0; i < 4; i++) {
        int y = 79 + i * 14;
        int mine = host ? (host_mask >> i) & 1 : !((host_mask >> i) & 1);
        int sel = (i == cursor);
        if (sel) rbu_draw_highlight(156, y, 286, 14);
        instr_icon_draw(164, y - 1, 15, i, instr_col[i]);
        rbu_ftext_sh(RF_LIST, 184, y - 1, sel ? 0xFFFFFFFFu : 0xFFD7D7D7u, instr_name[i], 1, 1);
        const char *who = mine ? "TÚ" : "COMPAÑERO";
        if (host) {
            rbu_ftext(RF_LIST, 312, y - 1, sel ? 0xFFFFFFFFu : 0xFF889098u, "◄", 7, 8);
            rbu_ftext(RF_LIST, 426, y - 1, sel ? 0xFFFFFFFFu : 0xFF889098u, "►", 7, 8);
        }
        rbu_ftextc(RF_LIST, 376, y - 1, mine ? C_YOU : C_MATE, who, 1, 1);
    }

    // Cabecera de categoría 2: REGLAS Y CAOS
    rbu_draw_catbar(156, 136, 286, 15, "REGLAS Y MODOS", "");
    static const int oico[5] = {ICON_FLAME, ICON_SKULL, ICON_SKULL, ICON_BOMB, ICON_DISC};
    for (int r = 4; r < 9; r++) {
        int y = 152 + (r - 4) * 14;
        int sel = (cursor == r);
        if (sel) rbu_draw_highlight(156, y, 286, 14);
        const char *name, *val; u32 vc;
        int sub = r == 6;
        if (r == 4) { name = "DUELO DE SOLOS"; val = duel_mode ? "SÍ" : "NO"; vc = duel_mode ? C_GOLD : C_DIM; }
        else if (r == 5) { name = "MODO"; val = mode_name[game_mode % MODE_N]; vc = game_mode == MODE_SURVIVAL ? C_WARN : game_mode == MODE_WARMUP ? C_OK : 0xFFE6EAEEu; }
        else if (r == 6) {
            name = "SIN FALLO";
            if (game_mode == MODE_NORMAL) { val = nofail ? "SÍ" : "NO"; vc = nofail ? C_OK : C_WARN; }
            else { val = game_mode == MODE_WARMUP ? "SÍ" : "NO"; vc = 0xFF687078u; }
        }
        else if (r == 7) { name = "CAOS"; val = chaos_name[chaos_level % CHAOS_N]; vc = chaos_level == CHAOS_MAX ? C_WARN : chaos_level == CHAOS_CRAZY ? 0xFF4880FFu : chaos_level ? C_CYAN : C_DIM;
            if (chaos_level == CHAOS_CUSTOM) { int k = 0; for (int i = 1; i < CX_N; i++) k += (cx_custom >> i) & 1;
                mini_snprintf(cbuf, sizeof(cbuf), "PERSONAL. (%d)", k); val = cbuf; } }
        else { name = "SETLIST POR TURNOS"; val = turns ? "SÍ" : "NO"; vc = turns ? C_OK : C_DIM; }
        int on = !(vc == C_DIM);
        if (sub) {
            int en = game_mode == MODE_NORMAL, chk = en ? nofail : game_mode == MODE_WARMUP;
            ui_rect(167, y + 2, 10, 10, en ? 0xFFB0B8BEu : 0xFF545A60u);
            ui_rect(168, y + 3, 8, 8, 0xFF0A1016u);
            if (chk) ui_rect(170, y + 5, 4, 4, en ? C_OK : 0xFF687078u);
            rbu_ftext_sh(RF_LIST, 184, y - 1, en ? (sel ? 0xFFFFFFFFu : 0xFFD7D7D7u) : 0xFF707880u, name, 1, 1);
        } else {
            int ic = r == 5 && game_mode != MODE_SURVIVAL ? ICON_STAR : oico[r - 4];
            ui_icon(165, y + 1, 12, ic, on ? C_TEAL_HI : 0xFF6C747Cu);
            rbu_ftext_sh(RF_LIST, 184, y - 1, sel ? 0xFFFFFFFFu : 0xFFD7D7D7u, name, 1, 1);
        }
        rbu_ftextc(RF_LIST, 376, y - 1, vc, val, 1, 1);
        if (host && (!sub || game_mode == MODE_NORMAL)) {
            rbu_ftext(RF_LIST, 312, y - 1, sel ? 0xFFFFFFFFu : 0xFF889098u, "◄", 7, 8);
            rbu_ftext(RF_LIST, 426, y - 1, sel ? 0xFFFFFFFFu : 0xFF889098u, "►", 7, 8);
        }
    }

    if (x_bar()) { draw_xbar(); return; }

    // Botón "¡A TOCAR!" integrado en la parte inferior de la lista (fila 9)
    {
        int sel = host && cursor == SETUP_GO, snd = host && x_can_send(), ok = snd || (host && setup_can_go());
        const char *t = !host ? "ESPERANDO AL ANFITRIÓN" : snd ? "ENVIAR CANCIÓN" : "¡A TOCAR!";
        if (sel && ok) {
            rbu_draw_highlight(156, 222, 286, 17);
        } else if (ok) {
            rbu_draw_catbar(156, 222, 286, 17, "", "");
        } else {
            ui_rect(156, 222, 286, 17, 0x80181C20u);
        }
        rbu_ftextc(RF_LARGE, 299, 220, sel && ok ? 0xFF28EAFFu : ok ? 0xFFFFFFFFu : 0xFF707880u, t, 18, 31);
    }

    rbu_draw_helpbar(host ? "○ ATRÁS" : "○ SALIR",
                     host ? BTN_L " " BTN_R " MODO" : "",
                     host ? "◄► / × CAMBIAR" : "");
}

// ---- caos PERSONALIZADO: el anfitrión marca qué efectos pueden salir ----
// Lista de una columna con desplazamiento (los nombres caben enteros) y LEYENDA DESPLEGABLE a la derecha, pegada al efecto
// elegido: nombre, tipo y qué hace. ▲▼ mover, ◄► página, × marcar, △ todos/ninguno, ○/□ volver.
static const char *const cx_desc[CX_N] = {"",
    "Todos los puntos valen el doble mientras dura.",
    "Se te llena el medidor de éxtasis sin hacer nada.",
    "El multiplicador salta directamente a ×5.",
    "El multiplicador se queda clavado: no sube aunque aciertes.",
    "Una niebla tapa la autopista y cuesta ver las notas.",
    "Pantalla a oscuras, con vistazos de luz que nunca llegan igual.",
    "Los corazones de un fan tapan la pantalla del que va ganando.",
    "10 s: gana quien acierte más notas y se lleva puntos.",
    "Pásasela al otro completando una frase antes de que explote (20 s).",
    "Os cambiáis los instrumentos.",
    "Las notas bajan más rápido.",
    "10 s a ×3, pero si fallas una nota pierdes todo lo ganado.",
    "Con ×5, cada frase sube el multiplicador, hasta ×8.",
    "El éxtasis cuenta el doble.",
    "Lluvia de confeti sobre la autopista: no deja ver nada.",
    "15 s en los que todo lo que tocas te RESTA puntos.",
    "Rojo con azul y amarillo con verde cambiados. Bajo la línea de golpeo se ve qué color toca cada carril.",
    "La música suena bajita y con cortes.",
    "Ruedan dos dados: el multiplicador vale la suma (×2 a ×12), igual para los dos.",
    "Autopista de colores, focos y bola de espejos. Los puntos valen ×1,5.",
    "Vuestras rachas se suman. Al acabar, cada uno gana puntos según la mejor racha.",
    "Quien lo lleva puntúa ×2; al completar una frase se lo pasa al otro.",
    "Cada pulsación en el carril marcado te quita puntos.",
    "Los aciertos en el carril dorado valen ×3.",
    "La autopista desaparece a ratos.",
    "Toda la imagen del juego tiembla.",
    "Las notas se esconden justo antes de la línea de golpeo.",
    "Todo a oscuras salvo un círculo de luz que recorre la autopista.",
    "El próximo efecto malo os toca a los dos.",
    "8 s de botones del revés, niebla, turbo y terremoto a la vez.",
    "La cámara late como un corazón.",
    "La autopista se balancea de lado a lado.",
    "La autopista gira del revés; los botones siguen al carril que ves.",
};
static const char *const cx_kind_name[3] = {"BUENO", "MALO", "DUELO"};
// Texto con saltos de línea por palabras dentro de un ancho w. Devuelve el número de líneas.
static int wrap_text(int x, int y, int w, int lh, u32 c, const char *s) {   // c == 0: solo cuenta las líneas
    char line[96]; int nl = 0;
    while (*s) {
        int n = 0, last_sp = -1;
        while (s[n] && n < 94) {
            char tmp[96];
            for (int i = 0; i <= n; i++) tmp[i] = s[i];
            tmp[n + 1] = 0;
            if (ui_text_w(tmp) > w) break;
            if (s[n] == ' ') last_sp = n;
            n++;
        }
        if (s[n] && last_sp > 0) n = last_sp;
        for (int i = 0; i < n; i++) line[i] = s[i];
        line[n] = 0;
        if (c) ui_text(x, y + nl * lh, c, line);
        nl++;
        s += n; while (*s == ' ') s++;
    }
    return nl;
}
static int cx_edit, cx_ecur, cx_etop, cx_emoved;   // editor abierto / cursor (0..CX_N-2) / primera fila visible / cuándo se movió
#define CXE_VIS 9
static void cx_editor(u32 pressed) {
    int n = CX_N - 1, old = cx_ecur;
    if (pressed & PSP_CTRL_UP) cx_ecur = (cx_ecur + n - 1) % n;
    if (pressed & PSP_CTRL_DOWN) cx_ecur = (cx_ecur + 1) % n;
    if (pressed & PSP_CTRL_LEFT) cx_ecur = cx_ecur >= CXE_VIS ? cx_ecur - CXE_VIS : 0;
    if (pressed & PSP_CTRL_RIGHT) cx_ecur = cx_ecur + CXE_VIS < n ? cx_ecur + CXE_VIS : n - 1;
    if (cx_ecur != old || !cx_emoved) cx_emoved = frame;
    if (pressed & PSP_CTRL_CROSS) cx_custom ^= 1ull << (cx_ecur + 1);
    if (pressed & PSP_CTRL_TRIANGLE) {                       // todos / ninguno
        u64 all = 0; for (int k = 1; k < CX_N; k++) all |= 1ull << k;
        cx_custom = (cx_custom & all) == all ? 0 : all;
    }
    if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_SQUARE)) { cx_edit = 0; cx_emoved = 0; }
    if (cx_ecur < cx_etop) cx_etop = cx_ecur;
    if (cx_ecur >= cx_etop + CXE_VIS) cx_etop = cx_ecur - CXE_VIS + 1;

    int cnt = 0; for (int k = 1; k < CX_N; k++) cnt += (cx_custom >> k) & 1;
    char sub[64], cnt_s[24];
    mini_snprintf(sub, sizeof(sub), cnt ? "EFECTOS ACTIVOS: %d DE %d" : "NINGÚN EFECTO ACTIVO", cnt, n);
    mini_snprintf(cnt_s, sizeof(cnt_s), "%d / %d", cnt, n);

    rbu_draw_screen_bg();
    rbu_draw_header("EFECTOS DEL CAOS", sub);

    // ---- PANEL IZQUIERDO (contador + ficha del efecto seleccionado, estilo customs.jpg) ----
    rbu_draw_ornate_panel(24, 61, 134, 180, 0);
    rbu_draw_swirl_box(30, 79, 122, 22, cnt_s);
    {
        int k = cx_ecur + 1, kd = cx_kind[k];
        u32 kc = 0xFF000000u | cx_col[kd];
        rbu_ftext_sh(RF_LIST, 32, 118, 0xFF959595u, "Tipo:", 7, 8);
        int cw = rbu_fw(RF_LIST, cx_kind_name[kd], 7, 8) + 10;
        ui_rect(64, 118, cw, 13, kc);
        rbu_ftext(RF_LIST, 69, 117, 0xFF0A0C0Eu, cx_kind_name[kd], 7, 8);
        rbu_wrap_text(RF_LIST, 32, 136, 118, 12, 0xFFFFFFFFu, cx_name[k], 7, 8, 2);
        rbu_wrap_text(RF_LIST, 32, 162, 118, 12, 0xFFD0D6DAu, cx_desc[k], 13, 16, 6);
    }

    // ---- PANEL DERECHO (lista oficial desplazable estilo QuickPlaySelect) ----
    rbu_draw_ornate_panel(166, 61, 290, 180, 1);
    rbu_draw_scrollbar(446, 68, 164, cx_etop, CXE_VIS, n);
    rbu_draw_catbar(170, 63, 272, 15, "LISTA DE EFECTOS", cnt ? "(× ACTIVAR)" : "(VACÍO)");
    const int ly = 80, rh = 17;
    for (int r = 0; r < CXE_VIS && cx_etop + r < n; r++) {
        int i = cx_etop + r, k = i + 1, y = ly + r * rh, on = (cx_custom >> k) & 1;
        if (i == cx_ecur) rbu_draw_highlight(170, y, 272, rh);
        ui_rect(178, y + 3, 10, 10, on ? 0xFFE0E8ECu : 0xFF545A60u);
        ui_rect(179, y + 4, 8, 8, 0xFF0A1016u);
        if (on) ui_rect(181, y + 6, 4, 4, C_OK);
        ui_rect(194, y + 5, 6, 6, 0xFF000000u | cx_col[cx_kind[k]]);
        rbu_ftext_sh(RF_LIST, 206, y, i == cx_ecur ? 0xFFFFFFFFu : on ? 0xFFD7D7D7u : 0xFF707880u, cx_name[k], 1, 1);
    }

    rbu_draw_helpbar("○ VOLVER", "△ TODOS / NINGUNO", "× MARCAR");
}

static void draw_hold(void) {
    if (resume_frames >= 0) {                                          // 3, 2, 1 en estética oficial RBU
        int n = resume_frames / 40 + 1, f = 39 - resume_frames % 40;
        char buf[8]; mini_snprintf(buf, sizeof(buf), "%d", n);
        rbu_draw_popup_band(56, 162, "");
        for (int i = 0; i < 2; i++) {
            int r = 30 + ((f * 3 + i * 40) % 52);
            ui_icon(240 - r, 118 - r, 2 * r, ICON_RIM, ((u32)(0x98 - (r - 30) * 2) << 24) | (C_CYAN & 0x00FFFFFFu));
        }
        ui_circle(240, 118, 34, 0xF406080Au);
        ui_icon(204, 82, 72, ICON_RIM, 0xC8D0C8BCu);
        if (g_rf[RF_TITLE].tab) {
            int sc = f < 8 ? 50 - f * 2 : 36;
            rbu_ftextc(RF_TITLE, 240, 118 - sc / 2 + 2, C_GOLD, buf, sc, 39);
            rbu_ftextc(RF_TITLE, 240, 174, 0xFFEAECEEu, "¡PREPARADOS!", 22, 39);
        } else {
            int num = f < 8 ? 40 - f * 2 : 24;
            int w = ui_title_w(buf, num, 8), hh = 32 * num / 8;
            tt(240 - w / 2 + 2, 118 - hh / 2, T_GOLD, 0xFFFFFFFF, buf, num, 8);
            rbu_ftextc(RF_LARGE, 240, 176, 0xFFEAECEEu, "¡PREPARADOS!", 20, 31);
        }
        rbu_draw_helpbar("", "¡A PUNTO DE EMPEZAR!", "");
        return;
    }
    static const char *dots[4] = {"", ".", "..", "..."};
    const char *st = song_text_by_hash(song_hash, 0);
    if (!st || !st[0]) st = song_name;
    char msg[64];
    mini_snprintf(msg, sizeof(msg), "%s%s",
                  phase == PH_LOAD ? "Cargando la canción" : "Esperando al compañero", dots[(frame / 16) & 3]);
    rbu_draw_popup_band(78, 114, "PREPARADOS");
    int sp = wave8(48, 0) >> 5;
    ui_circle(122, 146, 20, 0xFF1D140Au);
    if (phase == PH_LOAD) {
        if (!rbu_icon_glyph(104, 128, 36, 0x043F, 0xFFFFFFFFu))
            ui_icon(104, 128, 36, ICON_DISC, mixc(C_TEAL, C_TEAL_HI, wave8(48, 0)));
        ui_rect(121 + (sp < 4 ? sp : 7 - sp) - 2, 128, 2, 8, 0xA0FFFFFFu);
    } else {
        ui_icon(106, 130, 32, ICON_LINK, mixc(C_TEAL, C_CYAN, wave8(48, 0)));
    }
    if (st && st[0]) rbu_ftext_sh(RF_LIST, 156, 124, C_GOLD, st, 1, 1);
    if (g_rf[RF_MED].tab) rbu_ftext_sh(RF_MED, 156, 146, 0xFFEAECEEu, msg, 7, 8);
    else rb_text(156, 146, 0xFFEAECEEu, msg);
    rbu_draw_helpbar("", "SINCRONIZANDO CON TU COMPAÑERO", "");
}

static u32 pm_menu;                  // PauseMenu nativo parcheado durante PH_PAUSE (0 si no activo)
static void draw_pause(void) {
    int wait = peer_valid && (peer.flags & PF_CONTROLS);              // el compañero está en CONTROLES: hay que esperarle
    if (top_is("PauseMenu") && pm_menu) {
        // Pausa nativa integrada: el propio PauseMenu del juego muestra EN PAUSA + 3 filas oficiales + HelpBar oficial
        if (resume_frames >= 0) {
            if (g_rf[RF_TITLE].tab) rbu_ftextc(RF_TITLE, 240, 180, C_OK, "REANUDANDO...", 22, 39);
            else rbu_ftextc(RF_LARGE, 240, 182, C_OK, "REANUDANDO...", 20, 31);
        } else if (wait) {
            const char *wmsg = role == ROLE_HOST ? "P2 está cambiando los controles..." : "P1 está cambiando los controles...";
            rbu_ftextc(RF_LIST, 240, 196, C_GOLD, wmsg, 1, 1);
        } else {
            char tag[64];
            if (g_ol_mode && g_ol_peer_rtt_ms >= 0)
                mini_snprintf(tag, sizeof(tag), "MULTIJUGADOR  ·  %s  ·  %d ms%s", versus ? "VERSUS" : "COOP",
                              g_ol_peer_rtt_ms, g_ol_p2p ? " (P2P)" : "");
            else
                mini_snprintf(tag, sizeof(tag), "MULTIJUGADOR  ·  %s", versus ? "VERSUS" : "COOP");
            rbu_ftextc(RF_LIST, 240, 198, 0xB89EB2BCu, tag, 13, 16);
            if (g_ol_mode) {
                int tw = rbu_fw(RF_LIST, tag, 13, 16);
                if (flag_valid(g_ol_my_cc))   draw_flag(240 - tw / 2 - 22, 200, 15, 10, g_ol_my_cc);
                if (flag_valid(g_ol_peer_cc)) draw_flag(240 + tw / 2 + 7,  200, 15, 10, g_ol_peer_cc);
            }
        }
        return;
    }
    // Breve espera antes de que aparezca PauseMenu en la pila (sin parpadear un popup ajeno)
    if (resume_frames >= 0) {
        rbu_draw_popup_band(84, 104, "PAUSA");
        rbu_ftextc(RF_LARGE, 240, 132, C_OK, "REANUDANDO...", 20, 31);
    }
}

// ---- HUD propio durante la canción: multiplicador x20 y estrellas de diamante ----
#define diamond ui_diamond

// Estrellas de diamante (solo en experto, donde existen las doradas): con DIAMOND_PCT % de la puntuación de las doradas
// (song+0x30C[5], puntos de los DOS) las 5 estrellas doradas del juego se vuelven de diamante. Solo en COOP.
#define DIAMOND_PCT 105
// reflejo irisado (cian → rosa → lavanda → menta) que va cambiando: t en 0..399
static u32 irid_col(int t) {
    static const u8 c[4][3] = {{140, 230, 250}, {250, 170, 220}, {190, 170, 250}, {160, 245, 200}};   // RGB
    t %= 400; if (t < 0) t += 400;
    int k = t / 100, f = t % 100, n = (k + 1) & 3;
    u32 r = (c[k][0] * (100 - f) + c[n][0] * f) / 100, g = (c[k][1] * (100 - f) + c[n][1] * f) / 100,
        b = (c[k][2] * (100 - f) + c[n][2] * f) / 100;
    return 0xFF000000 | (b << 16) | (g << 8) | r;
}
static int diamonds_reached(u32 score) {
    u32 s = song_ptr();
    if (!s || R32(s + 0x2F4) != 3) return 0;                 // solo en experto
    u32 tg = R32(s + SONG_STARS + 5 * 4);
    if (tg == 0 || tg > 100000000) return 0;
    return score >= tg / 100 * DIAMOND_PCT;
}

static const char *peer_name(void) { return role == ROLE_HOST ? "INVITADO" : "ANFITRIÓN"; }

// Resultado del duelo: barras que se llenan contando, ganador con destello. ~4 s.
#define DUEL_FILL 70
#define DUEL_LEN  250
static const char *duel_title = "DUELO DE SOLOS";
static int duel_is_pct = 1, duel_bonus;       // duelo relámpago: notas en vez de %, y puntos para el ganador
static void draw_duel_result(void) {
    int f = duel_anim;
    int a = f < 10 ? f * 25 : f > DUEL_LEN - 20 ? (DUEL_LEN - f) * 12 : 0xF0;   // aparecer / desvanecer
    if (a > 0xF0) a = 0xF0;
    if (a < 0) a = 0;
    u32 A = (u32)a << 24;
    // compacto, en la esquina superior derecha (encima de los diamantes de puntuación, y=59) en estética oficial RBU
    int w = 204, h = 56, x = 480 - 4 - w, y = 2;
    ui_rect(x - 1, y - 1, w + 2, h + 2, A | (C_TEAL_HI & 0x00FFFFFFu));
    ui_grad(x, y, w, h, A | 0x16120Au, A | 0x080A0Du);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, x, y, w, h, 64, 32, (((u32)a / 5) << 24) | 0x706854u);
    ui_rect(x, y, w, 17, A | 0x261E08u);
    const char *who[2] = {"TÚ", peer_name()};
    int pct[2] = {duel_my_pct, duel_peer_pct};
    int win = pct[0] > pct[1] ? 0 : pct[1] > pct[0] ? 1 : -1;
    int top = pct[0] > pct[1] ? pct[0] : pct[1]; if (top < 1) top = 1;
    int scale = duel_is_pct ? 100 : top;
    int done = f >= DUEL_FILL + 10;
    if (done) {
        char b[48];
        if (win < 0) mini_snprintf(b, sizeof(b), "¡EMPATE!");
        else if (win == 0) mini_snprintf(b, sizeof(b), duel_bonus ? "¡GANAS TÚ! +%d" : "¡GANAS TÚ!", duel_bonus);
        else mini_snprintf(b, sizeof(b), "¡GANA EL %s!", peer_name());
        rbu_ftextc(RF_LIST, x + w / 2, y + 1, A | (C_GOLD & 0x00FFFFFFu), b, 1, 1);
    } else rbu_ftextc(RF_LIST, x + w / 2, y + 1, A | (C_CYAN & 0x00FFFFFFu), duel_title, 1, 1);
    for (int i = 0; i < 2; i++) {
        int by = y + 20 + i * 17;
        int shown = f >= DUEL_FILL ? pct[i] : pct[i] * f / DUEL_FILL;
        u32 col = i == 0 ? (C_YOU & 0x00FFFFFFu) : (C_MATE & 0x00FFFFFFu);
        if (done && win >= 0 && i != win) col = 0x586068u;
        rbu_ftext(RF_LIST, x + 20, by - 1, A | 0xEAECEEu, who[i], 13, 16);
        ui_rect(x + 98, by + 3, 64, 10, A | 0x101418u);
        ui_rect(x + 98, by + 3, 64 * shown / scale, 10, A | col);
        char b[24]; mini_snprintf(b, sizeof(b), duel_is_pct ? "%d%%" : "%d", shown);
        rbu_ftext(RF_LIST, x + 166, by - 1, A | 0xFFFFFFu, b, 13, 16);
        if (done && i == win) {
            int pulse = (f / 6) & 1;
            int sz = pulse ? 17 : 15;
            ui_icon(x + 10 - sz / 2, by + 8 - sz / 2, sz, ICON_CROWN, A | (C_GOLD & 0x00FFFFFFu));
        }
    }
}

static int rnd_range(int a, int b) { return a + (int)(rnd32() % (u32)(b - a + 1)); }
static int cx_running(u32 g) {   // efecto en curso (no solo anunciado)
    if (!cx.type || !g) return 0;
    s32 t = (s32)GAME_TIME_MS(g);
    return t >= cx.start && t < cx.start + cx.dur;
}
static int cx_on(u32 g, int type) { return cx.type == type && cx_running(g); }
static int cx_targets_me(void) { return (cx.target & role) != 0; }

// anfitrión: ¿toca sortear otro efecto?
static void cx_host_tick(u32 g) {
    s32 t = (s32)GAME_TIME_MS(g);
    if (cx_next_at < 0) { cx_next_at = t + (chaos_level == CHAOS_MAX ? 8000 : chaos_crazy() ? 12000 : 22000); return; }
    if (cx.type && t < cx.start + cx.dur + 1500) return;          // anunciado o en curso
    if (t < cx_next_at || (GAME_FLAGS(g) & 0x90) || (peer_valid && (peer.flags & PF_SOLO))) return;   // ni durante un solo ni en el final
    int crazy = chaos_crazy(), maxl = chaos_level == CHAOS_MAX;
    const u8 *pool = crazy ? pool_crazy : pool_soft;
    int n = crazy ? (int)sizeof(pool_crazy) : (int)sizeof(pool_soft);
    // bolsa con pesos: en MAX según cx_wmax (prioriza los de juego); en PERSONALIZADO solo los marcados
    u8 bag[192]; int nb = 0;
    if (chaos_level == CHAOS_CUSTOM) { for (int k = 1; k < CX_N; k++) if (cx_custom & (1ull << k)) bag[nb++] = (u8)k; }
    else for (int i = 0; i < n; i++) {
        int w = maxl && cx_wmax[pool[i]] ? cx_wmax[pool[i]] : 1;
        while (w-- && nb < 192) bag[nb++] = pool[i];
    }
    if (versus) {                                              // VERSUS: nada de rachas comunes, ni intercambios si se puede caer
        int k = 0;
        for (int i = 0; i < nb; i++) if (bag[i] != CX_SHARE && !(bag[i] == CX_SWAP && can_fail())) bag[k++] = bag[i];
        nb = k;
    }
    if (!nb) { cx_next_at = t + 10000; return; }              // personalizado sin efectos
    int type, tries = 0;
    do type = bag[rnd32() % (u32)nb]; while (type == cx_last && nb > 1 && ++tries < 20);
    int cursed = 0;
    if (curse_pending) {                                       // maldición: un efecto malo (si hay en la bolsa), a los dos
        curse_pending = 0;
        int tt = type; tries = 0;
        while ((cx_kind[tt] != K_BAD || tt == CX_CURSE) && ++tries < 80) tt = bag[rnd32() % (u32)nb];
        if (cx_kind[tt] == K_BAD && tt != CX_CURSE) { type = tt; cursed = 1; }
    }
    int dur = crazy ? rnd_range(10000, 12000) : rnd_range(8000, 10000);
    int target = 3;
    if (type == CX_FOG || type == CX_BLACKOUT || type == CX_CONFETTI || type == CX_NEG || type == CX_MIRROR || type == CX_RADIO ||
        type == CX_BAN || type == CX_GHOST || type == CX_QUAKE || type == CX_SHY || type == CX_TORCH ||
        type == CX_HEART || type == CX_TILT || type == CX_FLIP)
        target = (crazy && rnd32() % (maxl ? 2 : 3) == 0) ? 3 : 1 + (int)(rnd32() & 1);
    else if (type == CX_FAN) target = (peer_valid && peer.score > own_score) ? ROLE_CLIENT : ROLE_HOST;   // al que va ganando
    else if (type == CX_BOMB) { target = 1 + (int)(rnd32() & 1); dur = BOMB_MS; }
    else if (type == CX_RELAY) { target = 1 + (int)(rnd32() & 1); dur = 16000; }   // target = quién empieza con el relevo
    else if (type == CX_CURSE) dur = 3000;
    else if (type == CX_APOC || type == CX_FLIP) dur = 8000;
    else if (type == CX_SHARE) dur = 12000;
    else if (type == CX_FLASH || type == CX_SWAP || type == CX_ALLIN) dur = 10000;
    else if (type == CX_SNOW) dur = crazy ? 20000 : 15000;           // da tiempo a completar frases
    else if (type == CX_NEG) dur = 15000;
    else if (type == CX_FREE_EXT || type == CX_MAX_MULT) dur = 2500;   // instantáneos: solo el cartel
    else if (type == CX_DICE) dur = 10000;
    if (cursed) target = 3;
    if (type == CX_CURSE) curse_pending = 1;
    cx.arg = type == CX_DICE ? (u8)(((1 + rnd32() % 6) << 3) | (1 + rnd32() % 6)) : (type == CX_BAN || type == CX_GOLD) ? (u8)(rnd32() & 3) : 0;
    cx.id++; cx.type = (u8)type; cx.target = (u8)target; cx.start = t + ROULETTE_MS; cx.dur = dur;
    cx_last = (u8)type;
    cx_next_at = cx.start + dur + (maxl ? rnd_range(9000, 14000) : crazy ? rnd_range(15000, 22000) : rnd_range(25000, 35000));
    logf("caos: efecto %d tipo %d objetivo %d en t=%d (%d ms)", cx.id, type, target, cx.start, dur);
}

static void cx_begin(u32 g) {
    int me = cx_targets_me();
    st_cx_seen++; cx_pts0 = own_score;
    switch (cx.type) {
    case CX_FREE_EXT: RF(g + 0x694) = 1.0f; break;
    case CX_MAX_MULT: GAME_MULT(g) = 5.0f; break;
    case CX_FREEZE: cx_freeze = GAME_MULT(g); break;
    case CX_FLASH: cx_hits = 0; break;
    case CX_TURBO: turbo_set(1); break;
    case CX_ALLIN: allin_gain = 0; allin_bust = 0; break;
    case CX_SNOW: snow_mult = 5; snow_rem = 0; break;
    case CX_NEG: neg_lost = 0; break;
    case CX_DICE: dice_rem = 0; break;
    case CX_BOMB: bomb_holder = cx.target; bomb_streak = 0; break;
    case CX_RELAY: bomb_holder = cx.target; break;
    case CX_APOC: turbo_set(1); break;
    case CX_BAN: ban_lost = 0; break;
    case CX_DISCO: disco_rem = 0; break;
    case CX_SHARE:
        share_me0 = share_me_last = GAME_STREAK(g); share_pe0 = share_pe_last = peer.streak; share_best = share_cur = 0;
        break;
    case CX_SWAP:
        my_mask ^= 0x0F;
        bm_set_track(first_own_track());
        break;
    }
    (void)me;
    logf("caos: empieza %d (tipo %d) mask=%x", cx.id, cx.type, my_mask);
}

static void cx_end(u32 g) {
    switch (cx.type) {
    case CX_FLASH: cx_res_wait = 30; break;        // esperar los últimos datos del compañero
    case CX_TURBO: case CX_APOC: turbo_set(0); g_shake_x = g_shake_y = 0; break;
    case CX_HEART: case CX_TILT: case CX_FLIP: g_cam_on = 0; g_mirror = 0; break;
    case CX_QUAKE: { extern int g_ge_found; g_shake_x = g_shake_y = 0; logf("caos: terremoto, offsets GE tocados %d", g_ge_found); break; }
    case CX_SNOW: snow_mult = 5; break;
    case CX_SHARE:
        if (share_best) {
            u32 bonus = share_best * 100;
            own_score += bonus; st_cx_wins++;
            char b[64]; mini_snprintf(b, sizeof(b), "¡RACHA COMPARTIDA de %u!  +%u", share_best, bonus);
            set_toast(b);
        }
        break;
    case CX_RELAY: {
        char b[64]; mini_snprintf(b, sizeof(b), bomb_holder == role ? "Fin del relevo: lo tenías tú" : "Fin del relevo");
        set_toast(b);
        break;
    }
    case CX_ALLIN:
        if (!allin_bust && allin_gain) {
            char b[64]; mini_snprintf(b, sizeof(b), "¡TODO O NADA superado! +%u", allin_gain);
            set_toast(b); st_cx_wins++;
        }
        break;
    case CX_BOMB: {
        char b[64];
        boom_frames = 60;
        if (bomb_holder == role) {
            for (int t = 0; t < 4; t++)
                if (my_mask & (1 << t)) { float e = TRK_ENERGY(g, t) - 0.5f; TRK_ENERGY(g, t) = e < 0.05f ? 0.05f : e; }
            u32 lost = own_score / 20;
            own_score -= lost;
            st_booms++;
            mini_snprintf(b, sizeof(b), "¡BOOM! Te ha explotado la bomba  -%u", lost);
        } else {
            st_cx_wins++;
            mini_snprintf(b, sizeof(b), "¡BOOM! Le ha explotado al %s", role == ROLE_HOST ? "INVITADO" : "ANFITRIÓN");
        }
        set_toast(b); toast_red = 1;
        break;
    }
    case CX_SWAP:
        my_mask ^= 0x0F;
        bm_set_track(first_own_track());
        break;
    }
    if (own_score > cx_pts0) st_cx_pts += own_score - cx_pts0;
    logf("caos: termina %d mask=%x", cx.id, my_mask);
}

// antes de sustituir el efecto: si el actual estaba en curso, se cierra (devuelve el intercambio, etc.)
static void cx_close(u32 g) {
    if (cx.type && cx_started == cx.id && cx_ended != cx.id) { cx_ended = cx.id; cx_end(g); }
}

// cada fotograma en PH_PLAY (las dos consolas)
static void cx_tick(u32 g) {
    if (!chaos_level || !g) return;
    if (role == ROLE_HOST) cx_host_tick(g);
    else if (peer_valid && peer.start_rev == start_rev && peer.cx_id != cx.id) {
        cx_close(g);
        cx.id = peer.cx_id; cx.type = peer.cx_type < CX_N ? peer.cx_type : 0; cx.target = peer.cx_target;
        cx.start = peer.cx_start; cx.dur = peer.cx_dur; cx.arg = peer.cx_arg;
    }
    if (cx.type) {
        s32 t = (s32)GAME_TIME_MS(g);
        if (t >= cx.start && cx_started != cx.id) { cx_started = cx.id; cx_begin(g); }
        if (cx_started == cx.id && cx_ended != cx.id && t >= cx.start + cx.dur) { cx_ended = cx.id; cx_end(g); }
        {   // éxtasis al doble: lo que suba la barra (solo la llena lo mío: lo del compañero se descarta al inyectar), otra vez
            float e = RF(g + 0x694);
            if (cx_on(g, CX_EXT2) && e > ext_last + 0.005f) { e += e - ext_last; if (e > 1.0f) e = 1.0f; RF(g + 0x694) = e; }
            ext_last = e;
        }
        if (cx_on(g, CX_SNOW)) {
            if (GAME_MULT(g) < 5.0f) snow_mult = 5;
            else if (!versus && role == ROLE_CLIENT && peer_valid && peer.snow >= 5 && peer.snow <= 8) snow_mult = peer.snow;
        }
        g_mirror = (cx_on(g, CX_MIRROR) || cx_on(g, CX_APOC)) && cx_targets_me();
        {   // cámara (ritmo cardíaco / autopista loca / invertido): giro y zoom de la proyección del juego
            int on = 0; float ca = 1.0f, cb = 0.0f;
            cam_k100 = 0;
            if (cx_running(g) && cx_targets_me() && (cx.type == CX_HEART || cx.type == CX_TILT || cx.type == CX_FLIP)) {
                s32 dt = t - cx.start, left = cx.start + cx.dur - t;
                float ramp = dt < 600 ? (float)dt / 600 : left < 600 ? (float)left / 600 : 1.0f;
                if (ramp < 0) ramp = 0;
                on = 1;
                if (cx.type == CX_HEART) {                    // doble latido: pum-pum… pausa
                    int ph = dt % 760;
                    float k = ph < 110 ? 1.0f - (float)ph / 110 : 0.0f;
                    if (ph >= 190 && ph < 300) k += 0.6f * (1.0f - (float)(ph - 190) / 110);
                    ca = 1.0f + 0.18f * k * ramp; cam_k100 = (int)(k * 100);
                } else if (cx.type == CX_TILT) {              // balanceo que nunca se repite igual
                    float ang = (0.36f * fsin((float)dt * 0.0013f) + 0.12f * fsin((float)dt * 0.0041f)) * ramp;
                    ca = fcos(ang); cb = fsin(ang);
                } else {                                      // invertido: gira 180° al empezar y vuelve al acabar
                    float ang = 3.14159265f * ramp;
                    ca = fcos(ang); cb = fsin(ang);
                    if (ramp >= 1.0f) g_mirror = 1;           // lo de la izquierda en pantalla sigue siendo el botón de la izquierda
                }
            }
            if (dbg_cam_on) { on = 1; ca = dbg_cam_a; cb = dbg_cam_b;
                if (frame % 60 == 0) { extern int g_cam_patched, g_cam_calls, g_cam_persp, g_cam_dist;
                    logf("cam: llamadas %d persp %d retocadas %d dist %d", g_cam_calls, g_cam_persp, g_cam_patched, g_cam_dist); } }
            g_cam_a = ca; g_cam_b = cb; g_cam_on = on;
        }
        if ((cx_on(g, CX_QUAKE) || cx_on(g, CX_APOC)) && cx_targets_me()) {   // terremoto: sacudidas a golpes
            int k = (frame / 2) % 7, big = ((frame / 40) % 3) == 0;
            static const s8 sx[7] = {0, 7, -5, 6, -7, 3, -2}, sy[7] = {3, -5, 6, -2, 5, -6, 1};
            g_shake_x = big ? sx[k] : sx[k] / 2; g_shake_y = big ? sy[k] : sy[k] / 2;
        } else g_shake_x = g_shake_y = 0;
        if (cx_on(g, CX_SHARE)) {                           // racha compartida: lo que suman las dos desde el último fallo de cualquiera
            u32 me = GAME_STREAK(g), pe = peer.streak;
            if (me < share_me_last || pe < share_pe_last) { share_me0 = me; share_pe0 = pe; }
            share_me_last = me; share_pe_last = pe;
            share_cur = (me - share_me0) + (pe - share_pe0);
            if (share_cur > share_best) share_best = share_cur;
        }
        if (gold_pend && frame - gold_pend_f > 8) gold_pend = 0;
        g_radio = cx_on(g, CX_RADIO) && cx_targets_me();
        if (cx_on(g, CX_FREEZE)) {     // el multiplicador no sube (si baja, se queda en lo nuevo)
            float m = GAME_MULT(g);
            if (m > cx_freeze) GAME_MULT(g) = cx_freeze; else cx_freeze = m;
        }
    }
    if (cx_res_wait > 0 && --cx_res_wait == 0) {   // resultado del duelo relámpago
        cx_res_wait = -1;
        int ph = peer_valid && peer.cx_id == cx.id ? (int)peer.cx_hits : 0;
        duel_title = "DUELO RELÁMPAGO"; duel_is_pct = 0; duel_bonus = 0;
        duel_my_pct = cx_hits; duel_peer_pct = ph;
        if (cx_hits > ph) { duel_bonus = cx_hits * FLASH_BONUS; own_score += (u32)duel_bonus; st_cx_wins++; }
        duel_anim = 0;
        logf("caos: duelo relampago yo %d companero %d", cx_hits, ph);
    }
}

// pulsación de carril en una pista mía (sink Swing). Llega antes que el Hit de esa misma nota.
static int last_lane = -1;
void mp_on_swing(int track, int lane) {
    if (phase != PH_PLAY || track < 0 || track > 3 || !(my_mask & (1 << track))) return;
    last_lane = lane;
    u32 g = game_ptr();
    if (g && cx_on(g, CX_BAN) && cx_targets_me() && lane == cx.arg) {      // carril prohibido: cada toque resta
        int m = (int)GAME_MULT(g); if (m < 1) m = 1;
        u32 lost = 250u * (u32)m; if (lost > own_score) lost = own_score;
        own_score -= lost; ban_lost += lost; lane_flash = 10; lane_flash_c = 1;
    }
}
// nota de una pista mía en la que estoy (hit = acierto; 0 = se me escapó)
static void cx_on_note(int hit) {
    u32 g = game_ptr();
    if (hit && cx_on(g, CX_FLASH)) cx_hits++;
    if (hit && cx_on(g, CX_GOLD) && last_lane == cx.arg) { gold_pend = 1; gold_pend_f = frame; lane_flash = 12; lane_flash_c = 0; }
    if (!hit && cx_on(g, CX_ALLIN) && !allin_bust) {
        u32 lost = allin_gain < own_score ? allin_gain : own_score;
        own_score -= lost; allin_bust = 1;
        char b[64]; mini_snprintf(b, sizeof(b), "¡Fallaste! Pierdes %u", lost);
        set_toast(b); toast_red = 1;
        logf("caos: todo o nada perdido (%u)", lost);
    }
}
// bola de nieve (anfitrión): una frase de cualquiera de los dos con el multiplicador ya a x5 lo sube uno más (máx. x8)
static void snow_phrase(int mine) {      // en VERSUS, cada uno la suya y solo con sus frases
    u32 g = game_ptr();
    if ((versus ? mine : role == ROLE_HOST) && cx_on(g, CX_SNOW) && GAME_MULT(g) >= 5.0f && snow_mult < 8) {
        snow_mult++;
        logf("caos: bola de nieve x%d", snow_mult);
    }
}
// frase completada en una pista mía: si tengo la bomba, se la paso al compañero
static void cx_on_phrase(void) {
    snow_phrase(1);
    if (cx_on(game_ptr(), CX_RELAY) && bomb_holder == role) {
        bomb_holder = 3 - role;
        push_event(EV_BOMB, 0, bomb_holder, cx.id, 0);
        set_toast("¡Relevo pasado!");
        logf("caos: relevo pasado al rol %d", bomb_holder);
    }
    else if (cx_on(game_ptr(), CX_BOMB) && bomb_holder == role) {
        bomb_holder = 3 - role;
        push_event(EV_BOMB, 0, bomb_holder, cx.id, 0);
        set_toast("¡Bomba pasada!");
        logf("caos: bomba pasada al rol %d", bomb_holder);
    }
}
static void cx_on_bomb(int holder, int id) {
    if (id != cx.id || holder < 1 || holder > 2) return;
    bomb_holder = holder; bomb_streak = 0;
    logf("caos: me llega la bomba (rol %d)", holder);
    if (holder == role && cx.type == CX_RELAY) set_toast("¡Te toca el relevo! Tus puntos ×2");
    else if (holder == role) { set_toast("¡Te han pasado la BOMBA!"); toast_red = 1; }
}

// ---- dibujo del caos ----
#define HWY_TOP 96            // donde aparecen las notas en la autopista
#define CX_CX 205             // centro de los carteles del caos (a la derecha está el marcador del juego, x ≥ 368)
static const int kind_icon[3] = {ICON_STAR, ICON_SKULL, ICON_BOLT};
static void cx_banner(int y, u32 col, const char *s) {
    static const int kst[3] = {T_GREEN, T_RED, T_GOLD};
    char name[48]; const char *info = 0; int k = 0;
    while (s[k] && k < 47) {                                   // nombre = hasta el primer « · »
        if (s[k] == ' ' && (u8)s[k + 1] == 0xC2 && (u8)s[k + 2] == 0xB7) { info = s + k + 4; break; }
        name[k] = s[k]; k++;
    }
    name[k] = 0;
    int nw = ui_title_w(name, 5, 8), iw = info ? ui_text_w(info) + 10 : 0;
    int w = nw + iw + 44;
    int x = CX_CX - w / 2;
    slant_edge(x, y, w, 24, 8, 0xFF000000 | col, 0xF8281418, 0xF80A0408);
    glint(x, y, w, 24, 8, 110, 23);
    ui_icon(x + 12, y + 4, 16, kind_icon[cx_kind[cx.type]], 0xFF000000 | col);
    tt(x + 32, tty(y, 24, 5, 8), kst[cx_kind[cx.type]], 0xFFFFFFFF, name, 5, 8);
    if (info) ui_text(x + 32 + nw + 8, y + 4, 0xFFE8E8E8, info);
}
static const char *who_name(int r) { return r == role ? "TÚ" : r == ROLE_HOST ? "ANFITRIÓN" : "INVITADO"; }

// Niebla: densa en la mitad de arriba (de donde vienen las notas) y degradado suave hacia abajo, sin bordes.
static void draw_fog(void) {
    ui_grad(0, 0, 480, 40, 0xD8C8C0B8, 0xF6C8C0B8);
    ui_rect(0, 40, 480, HWY_TOP + 30 - 40, 0xF6C8C0B8);
    ui_grad(0, HWY_TOP + 30, 480, 40, 0xF6C8C0B8, 0x90C8C0B8);
    ui_grad(0, HWY_TOP + 70, 480, 40, 0x90C8C0B8, 0x00C8C0B8);
    for (int i = 0; i < 6; i++) {      // jirones que se mueven por el borde del degradado
        int x = ((frame * (i + 2)) / 3 + i * 97) % 560 - 80;
        int y = HWY_TOP + 50 + (i % 3) * 14;
        ui_grad(x, y, 90, 12, 0x00D8D0C8, 0x90D8D0C8);
        ui_grad(x, y + 12, 90, 12, 0x90D8D0C8, 0x00D8D0C8);
    }
}
// Apagón IMPREVISIBLE (petición): vistazos con espera, subida, aguante, bajada y brillo al azar, a veces dos seguidos.
// Siempre fundidos (subida >= 200 ms, bajada >= 250 ms; como mucho ~1,4 vistazos por segundo) → sin parpadeo peligroso.
// La secuencia sale de una semilla distinta en cada apagón (cx.id + reloj al empezar).
static void draw_blackout(s32 dt) {
    static u32 seed_for = 0xFFFFFFFF, seed;
    if (seed_for != cx.id) { seed_for = cx.id; seed = cx.id * 2654435761u ^ (u32)sceKernelGetSystemTimeLow(); }
    u32 sd = seed;
    s32 t = 0; int a = 0xFA;
    for (int i = 0; i < 64; i++) {
        s32 gap = 300 + (s32)(bolt_rnd(&sd) % 900u);                    // a oscuras
        if (i > 0 && (bolt_rnd(&sd) % 3u) == 0) gap = 220 + (s32)(bolt_rnd(&sd) % 160u);   // a menudo, otro vistazo enseguida
        s32 up = 200 + (s32)(bolt_rnd(&sd) % 200u), hold = 60 + (s32)(bolt_rnd(&sd) % 260u), dn = 250 + (s32)(bolt_rnd(&sd) % 300u);
        // (mínimo por vistazo ~730 ms → como mucho ~1,4 por segundo, siempre fundido: lejos del umbral de 3 Hz)
        int lo = 0x40 + (int)(bolt_rnd(&sd) % 0x60u);                    // cuánto se llega a ver (alfa más bajo)
        if (dt < t + gap) break;
        s32 u = dt - (t + gap);
        if (u < up) { a = 0xFA - (0xFA - lo) * u / up; break; }
        u -= up;
        if (u < hold) { a = lo; break; }
        u -= hold;
        if (u < dn) { a = lo + (0xFA - lo) * u / dn; break; }
        t += gap + up + hold + dn;
    }
    if (dt < 400) a = a * dt / 400;                        // entrada fundida
    ui_rect(0, 0, 480, 272, (u32)a << 24);                  // pantalla entera (el cartel del caos va encima)
}
static void draw_fan(void) {
    for (int i = 0; i < 9; i++) {
        int cyc = 150 + i * 13;
        int f = (frame + i * 37) % cyc;
        int x = 70 + (i * 53) % 340 + (int)(4 * fsin((float)f * 0.12f));
        int y = 270 - f * 190 / cyc;
        int r = 18 + (i % 3) * 6 + wave8(50, i * 11) / 100;
        ui_heart(x, y, r, 0xE8A040FF);
        ui_heart(x - r / 4, y - r / 3, r / 4, 0x90FFD0FF);   // brillo
    }
}

// Bomba: cuerpo negro, brillo, boquilla, mecha (largo = tiempo que queda) y chispa si está encendida; segundos encima.
static void draw_bomb(int x, int y, int r, int lit, int secs, int pct) {
    int shake = lit && secs <= 3 ? ((frame / 2) & 1 ? 2 : -2) : 0;    // tiembla al final
    x += shake;
    u32 rim = lit ? mixc(0xFF2030C0, 0xFF3050FF, wave8(secs <= 3 ? 30 : 50, 0)) : 0xFF606060;
    ui_circle(x, y, r + 2, rim);
    ui_circle(x, y, r, lit ? 0xFF181818 : 0xFF303030);
    ui_circle(x - r / 3, y - r / 3, r / 4, lit ? 0xFF909090 : 0xFF606060);   // brillo
    int cap = r / 3 + 2;
    ui_rect(x + r / 2 - cap / 2, y - r - cap / 2, cap, cap, 0xFF505050);      // boquilla
    int fx = x + r / 2, fy = y - r - cap / 2;
    int len = (r + 4) * pct / 100;                                             // mecha que se acorta
    for (int i = 0; i < len; i += 2) ui_rect(fx + i / 2, fy - i, 2, 2, 0xFF70A0C0);
    if (lit) {
        int sx = fx + len / 2, sy = fy - len;
        int k = (frame / 6) & 3;
        ui_circle(sx, sy, 4 + (k & 1), 0xFF20C0FF);
        ui_circle(sx, sy, 2, 0xFFFFFFFF);
        for (int i = 0; i < 4; i++) {                                          // chispas
            static const s8 dx[4] = {6, -6, 5, -5}, dy[4] = {-5, -4, 4, 3};
            if (((frame / 6 + i)) & 1) ui_rect(sx + dx[(i + k) & 3], sy + dy[(i + k) & 3], 2, 2, 0xFF40E0FF);
        }
    }
    char b[8]; mini_snprintf(b, sizeof(b), "%d", secs);
    ui_textc(x, y - 8, lit ? 0xFFFFFFFF : 0xFFB0B0B0, b);
    if (!lit) {   // a salvo
        ui_circle(x + r + 10, y + 2, 9, 0xFF40A040);
        ui_textc(x + r + 10, y - 6, 0xFFFFFFFF, "✓");
    }
}

static void draw_confetti(s32 dt) {
    static const u32 pal[6] = {0xFF3030FF, 0xFF30D0FF, 0xFF40E040, 0xFFFF9030, 0xFFFF50E0, 0xFFFFFFFF};
    ui_rects_begin();
    for (int i = 0; i < 260; i++) {     // casi todo sobre la autopista (x 110-370)
        int sp = 2 + i % 4;
        int band = i % 5 ? 260 : 480, x0 = i % 5 ? 110 : 0;
        int x = x0 + (i * 53 + (frame * (1 + i % 3)) / 2 + ((frame / 7 + i) % 2) * 3) % band;
        int y = (i * 37 + frame * sp) % 300 - 20;       // cae de fuera de la pantalla a fuera (sin cortes)
        int big = i % 3 == 0;
        int w = (frame / 10 + i) % 3 ? (big ? 14 : 10) : 5, h = w == 5 ? (big ? 14 : 10) : (big ? 9 : 6);   // dan vueltas
        ui_rects_add(x, y, w, h, pal[i % 6]);
    }
    for (int i = 0; i < 8; i++) {       // serpentinas
        int x = 110 + (i * 97 + frame) % 260, y = (i * 61 + frame * 3) % 320 - 40;
        for (int k = 0; k < 8; k++) ui_rects_add(x + ((k + frame / 4) % 2) * 5, y + k * 7, 5, 7, pal[(i + 2) % 6]);
    }
    ui_rects_end();
    {   int k = (dt / 1500) % 6, m = (dt % 1500) * 255 / 1500;    // color que se funde despacio, texto fijo
        ui_rect(150, 120, 180, 26, 0xD0000000);
        ui_textc(240, 125, mixc(pal[k], pal[(k + 1) % 6], m), "¡¡ENHORABUENA!!"); }
}

// ---- dados en 3D: cubo girado (cabeceo p, guiñada w) visto desde arriba, caras con luz y puntos en su plano ----
static float fsin(float x) {
    const float PI = 3.14159265f;
    while (x > PI) x -= 2 * PI;
    while (x < -PI) x += 2 * PI;
    if (x > PI / 2) x = PI - x; else if (x < -PI / 2) x = -PI - x;
    float x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42)));
}
static float fcos(float x) { return fsin(x + 1.5707963f); }
static const s8 die_pip[6][6][2] = {
    {{0, 0}}, {{-1, -1}, {1, 1}}, {{-1, -1}, {0, 0}, {1, 1}}, {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}},
    {{-1, -1}, {1, -1}, {0, 0}, {-1, 1}, {1, 1}}, {{-1, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {1, 1}}};
// caras: 4 esquinas (±1) y normal; arriba (+Y) va el resultado
static const s8 die_face[6][4][3] = {
    {{-1, 1, -1}, {1, 1, -1}, {1, 1, 1}, {-1, 1, 1}},  {{-1, -1, 1}, {1, -1, 1}, {1, -1, -1}, {-1, -1, -1}},
    {{1, -1, -1}, {1, 1, -1}, {1, 1, 1}, {1, -1, 1}},  {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},
    {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},  {{-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}, {1, -1, -1}}};
static const s8 die_norm[6][3] = {{0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
static void die_xf(float p, float w, const float in[3], float out[3]) {
    const float T = 0.52f;                                       // inclinación de la vista (se ve la cara de arriba)
    float cp = fcos(p), sp = fsin(p), cw = fcos(w), sw = fsin(w), ct = fcos(T), st = fsin(T);
    float x = in[0], y = in[1] * cp - in[2] * sp, z = in[1] * sp + in[2] * cp;   // cabeceo (rodar)
    float x2 = x * cw + z * sw, z2 = -x * sw + z * cw;                         // guiñada
    out[0] = x2; out[1] = y * ct - z2 * st; out[2] = y * st + z2 * ct;         // vista
}
static void draw_die3d(int cx0, int cy0, float half, int v, float p, float w, u32 a, int pips_all) {
    if (v < 1 || v > 6 || half < 2) return;
    int val[6], k = 0, cand[4];
    val[0] = v; val[1] = 7 - v;
    for (int i = 1; i <= 6; i++) if (i != v && i != 7 - v && k < 4) cand[k++] = i;
    val[2] = cand[0]; val[3] = 7 - cand[0];
    int b2 = cand[1] == 7 - cand[0] ? cand[2] : cand[1];
    val[4] = b2; val[5] = 7 - b2;
    int ord[6], no = 0; float dz[6];
    for (int f = 0; f < 6; f++) {                                // caras visibles, de atrás adelante
        float n[3] = {die_norm[f][0], die_norm[f][1], die_norm[f][2]}, nt[3];
        die_xf(p, w, n, nt);
        if (nt[2] <= 0.02f) continue;
        dz[f] = nt[2]; int j = no++;
        while (j > 0 && dz[ord[j - 1]] > dz[f]) { ord[j] = ord[j - 1]; j--; }
        ord[j] = f;
    }
    for (int oi = 0; oi < no; oi++) {
        int f = ord[oi];
        float sx[4], sy[4], n[3] = {die_norm[f][0], die_norm[f][1], die_norm[f][2]}, nt[3];
        for (int c = 0; c < 4; c++) {
            float in[3] = {die_face[f][c][0], die_face[f][c][1], die_face[f][c][2]}, o[3];
            die_xf(p, w, in, o);
            sx[c] = cx0 + o[0] * half; sy[c] = cy0 - o[1] * half;
        }
        die_xf(p, w, n, nt);
        float l = nt[0] * -0.35f + nt[1] * 0.80f + nt[2] * 0.48f;   // luz arriba a la izquierda
        if (l < 0) l = 0;
        int br = (int)(150 + 105 * l);
        u32 fc = (a << 24) | ((u32)(br * 0.92f) << 16) | ((u32)(br * 0.97f) << 8) | (u32)br;   // marfil
        float mx = (sx[0] + sx[1] + sx[2] + sx[3]) / 4, my = (sy[0] + sy[1] + sy[2] + sy[3]) / 4;
        // borde: la misma cara un poco más grande en oscuro
        ui_quad((int)(mx + (sx[0] - mx) * 1.08f), (int)(my + (sy[0] - my) * 1.08f), (int)(mx + (sx[1] - mx) * 1.08f), (int)(my + (sy[1] - my) * 1.08f),
                (int)(mx + (sx[2] - mx) * 1.08f), (int)(my + (sy[2] - my) * 1.08f), (int)(mx + (sx[3] - mx) * 1.08f), (int)(my + (sy[3] - my) * 1.08f),
                (a << 24) | 0x303030, (a << 24) | 0x303030);
        ui_quad((int)sx[0], (int)sy[0], (int)sx[1], (int)sy[1], (int)sx[2], (int)sy[2], (int)sx[3], (int)sy[3], fc, fc);
        if (!pips_all && f != 0) continue;
        float ux = (sx[1] - sx[0]) / 2, uy = (sy[1] - sy[0]) / 2, vx = (sx[3] - sx[0]) / 2, vy = (sy[3] - sy[0]) / 2;
        int fv = val[f];
        u32 pc = (a << 24) | (fv == 1 ? 0x2020C8 : 0x181818);
        for (int i = 0; i < fv; i++) {
            float px = mx + die_pip[fv - 1][i][0] * 0.55f * ux + die_pip[fv - 1][i][1] * 0.55f * vx;
            float py = my + die_pip[fv - 1][i][0] * 0.55f * uy + die_pip[fv - 1][i][1] * 0.55f * vy;
            float r = fv == 1 ? 0.21f : 0.15f, q = r * 1.38f;      // cuadrado + rombo = punto redondo (octógono)
            ui_quad((int)(px - r * ux - r * vx), (int)(py - r * uy - r * vy), (int)(px + r * ux - r * vx), (int)(py + r * uy - r * vy),
                    (int)(px + r * ux + r * vx), (int)(py + r * uy + r * vy), (int)(px - r * ux + r * vx), (int)(py - r * uy + r * vy), pc, pc);
            if (half >= 8)
                ui_quad((int)(px - q * ux), (int)(py - q * uy), (int)(px - q * vx), (int)(py - q * vy),
                        (int)(px + q * ux), (int)(py + q * uy), (int)(px + q * vx), (int)(py + q * vy), pc, pc);
        }
    }
}
// dos dados: cx.arg = (d1 << 3) | d2; el multiplicador es la suma
static int dice_a(void) { return (cx.arg >> 3) & 7; }
static int dice_b(void) { return cx.arg & 7; }
static int dice_sum(void) { return dice_a() + dice_b(); }

// ---- autopista (medida en pantalla): arriba y=94 x 206..276, línea de golpeo y=214 x 152..330 ----
#define HW_Y0 94
#define HW_Y1 214
static int hw_x(int y, int f256) {                 // f256: 0 = borde izquierdo, 256 = borde derecho
    int l = 206 - (y - HW_Y0) * 54 / (HW_Y1 - HW_Y0), r = 276 + (y - HW_Y0) * 54 / (HW_Y1 - HW_Y0);
    return l + (r - l) * f256 / 256;
}
static void hw_quad(int y0, int y1, int f0, int f1, u32 ctop, u32 cbot) {
    ui_quad(hw_x(y0, f0), y0, hw_x(y1, f0), y1, hw_x(y1, f1), y1, hw_x(y0, f1), y0, ctop, cbot);
}
static int lane_f(int lane) { return 13 + lane * 58; }            // carril i: de lane_f(i) a lane_f(i) + 58
static const u32 party[6] = {0xFF3030FF, 0xFF20D0FF, 0xFF40E040, 0xFFFF9030, 0xFFFF40D0, 0xFFFFFFFF};

static void draw_disco(s32 dt) {
    int k = (dt / 900) % 6, m = (dt % 900) * 255 / 900;            // los colores se funden (antes, saltos cada 450 ms)
    hw_quad(HW_Y0, HW_Y1 + 6, 0, 256, (mixc(party[k], party[(k + 1) % 6], m) & 0xFFFFFF) | 0x38000000,
            (mixc(party[(k + 2) % 6], party[(k + 3) % 6], m) & 0xFFFFFF) | 0x58000000);
    for (int i = 0; i < 6; i++) {                                   // focos de colores bailando por el escenario
        float a = (float)dt * 0.0011f * (1 + i % 3) + (float)i;
        int x = 240 + (int)(200 * fsin(a)), y = 150 + (int)(90 * fcos(a * 1.3f));
        ui_circle(x, y, 22 + (i & 1) * 8, (party[(i + k) % 6] & 0xFFFFFF) | 0x30000000);
    }
    int bx = 241, by = 62;                                          // bola de espejos con rayos que giran
    for (int i = 0; i < 8; i++) {
        float a = (float)dt * 0.0015f + (float)i * 0.785f;
        int ex = bx + (int)(260 * fcos(a)), ey = by + (int)(260 * fsin(a));
        int px = (int)(10 * -fsin(a)), py = (int)(10 * fcos(a));
        ui_quad(bx, by, ex - px, ey - py, ex + px, ey + py, bx, by, (party[(i + k) % 6] & 0xFFFFFF) | 0x40000000, party[(i + k) % 6] & 0xFFFFFF);
    }
    ui_rect(bx - 1, by - 22, 2, 9, 0xFF909090);
    ui_circle(bx, by, 13, 0xFF707070);
    ui_circle(bx, by, 12, 0xFFC8C8C8);
    for (int i = 0; i < 10; i++) {                                  // espejitos que destellan
        int x = bx - 9 + (i * 7) % 18, y = by - 8 + (i * 5) % 16;
        ui_rect(x, y, 3, 3, mixc(0xFF909098, party[(i + k) % 6], wave8(45, i * 9)));
    }
}
static void draw_lane(int lane, u32 col, int flash) {               // carril marcado (prohibido / de oro)
    int f0 = lane_f(lane), f1 = f0 + 58;
    u32 c = col & 0xFFFFFF;
    hw_quad(HW_Y0, HW_Y1, f0, f1, c | 0x28000000, c | (flash ? 0xC0000000 : 0x70000000));
    hw_quad(HW_Y0, HW_Y1, f0, f0 + 3, c | 0x60000000, c | 0xF0000000);    // bordes
    hw_quad(HW_Y0, HW_Y1, f1 - 3, f1, c | 0x60000000, c | 0xF0000000);
}
static void draw_ghost(s32 dt) {                                    // la autopista desaparece a ratos (trozos de 300 ms al azar)
    // Trozos de 600 ms al azar, con fundido de 150 ms al entrar y salir (antes cortes secos cada 300 ms).
    s32 q = dt / 600, r = dt % 600;
    u32 h = (u32)(q + cx.id * 131) * 2654435761u, hp = (u32)(q - 1 + cx.id * 131) * 2654435761u, hn2 = (u32)(q + 1 + cx.id * 131) * 2654435761u;
    int on = (h >> 29) >= 4, onp = q > 0 && (hp >> 29) >= 4, onn = (hn2 >> 29) >= 4;
    int k = on ? 255 : 0;
    if (r < 150 && on != onp) k = on ? r * 255 / 150 : 255 - r * 255 / 150;
    else if (r >= 450 && on != onn) k = on ? (600 - r) * 255 / 150 : 0;
    if (k <= 0) return;
    u32 ca = (u32)(0xFA * k / 255) << 24 | 0x101418;
    hw_quad(HW_Y0 - 3, HW_Y1 - 6, 0, 256, ca, ca);
    int a = (0x50 + wave8(60, 0) / 4) * k / 255;
    ui_icon(225, 128, 32, ICON_SKULL, ((u32)a << 24) | 0xE0E0FF);
}
static void draw_shy(void) {                                        // las gemas solo se ven en el último tramo
    hw_quad(HW_Y0 - 3, 158, 0, 256, 0xFC0A0A0E, 0xFC0A0A0E);
    hw_quad(158, 178, 0, 256, 0xFC0A0A0E, 0x000A0A0E);
    ui_textc(241, 120, 0x90FFFFFF, "…");
}
static void draw_torch(s32 dt) {                                    // todo a oscuras salvo un círculo que barre la línea de golpeo
    int cx0 = 241 + (int)(55 * fsin((float)dt * 0.0016f)), cy0 = 172, r = 70, R = 104;  // más grande, más arriba y sin salirse de la autopista: se ve el carril (petición)
    const u32 D = 0xF8000000;
    ui_ring(cx0, cy0, r - 18, r, 32, 0x00000000, D);                // borde suave
    ui_ring(cx0, cy0, r, -R, 32, D, D);                              // hasta el cuadrado
    if (cy0 - R > 0) ui_rect(0, 0, 480, cy0 - R, D);
    if (cy0 + R < 272) ui_rect(0, cy0 + R, 480, 272 - (cy0 + R), D);
    ui_rect(0, cy0 - R, cx0 - R, 2 * R, D);
    ui_rect(cx0 + R, cy0 - R, 480 - (cx0 + R), 2 * R, D);
}
static void draw_curse(s32 dt) {
    int sz = 44 + (int)(6 * fsin((float)dt * 0.012f));
    u32 a = dt < 2400 ? 0xE0 : (u32)(0xE0 - (dt - 2400) * 0xE0 / 600);
    ui_circle(240, 120, sz, (a / 3) << 24 | 0x800060);
    ui_icon(240 - sz / 2, 120 - sz / 2, sz, ICON_SKULL, a << 24 | 0xFF60C0);
    ui_rect(110, 120 + sz / 2 + 4, 260, 20, (a * 3 / 4) << 24);
    ui_textc(240, 120 + sz / 2 + 6, a << 24 | 0xFFC0FF, "El próximo efecto malo os toca a los dos");
}
static void draw_share(void) {                                      // contador grande de la racha compartida
    char n[12]; mini_snprintf(n, sizeof(n), "%u", share_cur);
    int w = ui_text_sc_w(n, 2, 1);
    int x = 241 - w / 2, y = 34;
    ui_icon(x - 26, y + 6, 22, ICON_FLAME, share_cur ? 0xFF30A0FF : 0xFF707070);
    ui_text_sc(x + 2, y + 2, 0xC0000000, n, 2, 1);
    ui_text_sc(x, y, share_cur >= share_best && share_cur ? C_GOLD : C_TEXT, n, 2, 1);
}

static void cx_draw(u32 g) {
    if (boom_frames > 0) {   // destello de la explosión
        boom_frames--;
        if (bomb_holder == role) {   // onda expansiva (aro que crece y se desvanece), sin llenar la pantalla de luz
            int e = 60 - boom_frames, r1 = 20 + e * 6, r0 = r1 - 14;
            u32 a = (u32)(boom_frames * 3) << 24;
            ui_ring(240, 150, r0 > 0 ? r0 : 0, r1, 32, a | 0x2060FF, 0x002060FF);
            if (e < 30) ttc(240, 120 - (e < 6 ? (6 - e) * 3 : 0), T_RED, 0xFFFFFFFF, "¡BUM!", e < 6 ? 12 - e : 6, 8);
        }
    }
    if (!chaos_level || !cx.type) return;
    s32 t = (s32)GAME_TIME_MS(g);
    char b[96];
    int y = solo_trk >= 0 ? 29 : 5;
    int me = cx_targets_me();
    if (t >= cx.start - ROULETTE_MS && t < cx.start) {         // ruleta
        s32 left = cx.start - t;
        int k;
        if (left > 1700) k = 1 + (frame / 3) % (CX_N - 1);
        else if (left > 900) k = 1 + (frame / 8) % (CX_N - 1);
        else k = cx.type;
        u32 col = left > 900 ? 0xFFFFFF : cx_col[cx_kind[k]];
        static const int kst[3] = {T_GREEN, T_RED, T_GOLD};
        int locked = left <= 900;
        int num = locked ? (left > 750 ? 5 + (left - 750) / 50 : 5) : 5;     // al pararse, salta
        const char *who = locked && cx.target != 3 && cx.type != CX_BOMB && cx.type != CX_RELAY ? who_name(cx.target) : 0;
        int nw = ui_title_w(cx_name[k], num, 8), lw = ui_title_w("RULETA", 3, 8), ww = who ? ui_text_w(who) + 14 : 0;
        int w = lw + nw + ww + 56, x = CX_CX - w / 2;
        u32 fr = locked ? mixc(0xFFFFFFFF, 0xFF000000 | col, left > 750 ? (900 - left) * 255 / 150 : 255) : 0xFF000000 | col;
        slant_edge(x, y, w, 24, 8, fr, 0xF8401838, 0xF8100610);
        ui_icon(x + 10 + (locked ? 0 : (int)(2 * fsin((float)frame * 0.5f))), y + 3, 18, ICON_DISC, 0xFF000000 | col);   // ruleta que vibra
        tt(x + 32, tty(y, 24, 3, 8), T_CHROME, 0xFFFFFFFF, "RULETA", 3, 8);
        int jit = locked ? 0 : (frame % 3) - 1;                                // tiembla mientras gira
        tt(x + 38 + lw, tty(y, 24, num, 8) + jit, locked ? kst[cx_kind[k]] : T_WHITE, 0xFFFFFFFF, cx_name[k], num, 8);
        if (who) ui_text(x + 44 + lw + nw, y + 4, 0xFFFFFFFF, who);
        return;
    }
    if (!cx_running(g)) return;
    s32 dt = t - cx.start;
    int secs = (cx.start + cx.dur - t + 999) / 1000;
    u32 col = cx_col[cx_kind[cx.type]];
    // efectos en pantalla (solo al afectado)
    if (me && cx.type == CX_FOG) draw_fog();
    if (me && cx.type == CX_BLACKOUT) draw_blackout(dt);
    if (me && cx.type == CX_FAN) draw_fan();
    if (me && cx.type == CX_CONFETTI) draw_confetti(dt);
    if (cx.type == CX_DISCO) draw_disco(dt);
    if (me && cx.type == CX_GHOST) draw_ghost(dt);
    if (me && cx.type == CX_SHY) draw_shy();
    if (me && cx.type == CX_APOC) draw_fog();
    if (cx.type == CX_GOLD) draw_lane(cx.arg & 3, 0xFF30C8FF, lane_flash > 0 && !lane_flash_c);
    if (me && cx.type == CX_BAN) draw_lane(cx.arg & 3, 0xFF2020FF, lane_flash > 0 && lane_flash_c);
    if (lane_flash > 0) lane_flash--;
    if (cx.type == CX_SHARE) draw_share();
    if (cx.type == CX_CURSE) draw_curse(dt);
    if (cx.type == CX_APOC && me) {                                 // borde rojo que late
        u32 c = (u32)(0x60 + wave8(40, 0) * 0x60 / 255) << 24 | 0x1010FF;
        ui_rect(0, 0, 480, 5, c); ui_rect(0, 267, 480, 5, c); ui_rect(0, 5, 5, 262, c); ui_rect(475, 5, 5, 262, c);
    }
    if (me && cx.type == CX_TORCH) draw_torch(dt);
    if (me && cx.type == CX_HEART && cam_k100) {
        u32 a = (u32)(cam_k100 * 0x40 / 100) << 24;              // bordes rojos suaves (el pulso lo da el zoom de cámara)
        ui_grad(0, 0, 480, 26, a | 0x1010C0, 0x001010C0); ui_grad(0, 246, 480, 26, 0x001010C0, a | 0x1010C0);
        ui_heart(452, 56, 12 + cam_k100 / 12, 0xFF3030E8);
    }
    if (cx.type == CX_DICE && cx.arg) {      // dos dados 3D: ruedan arriba 1,5 s, botan y caen; luego pequeños junto al multiplicador
        const s32 ROLL = 1500;
        int rolling = dt < ROLL, sum = dice_sum();
        if (dt < ROLL + 700) {
            float t = dt < ROLL ? (float)dt / ROLL : 1.0f, e = 1 - (1 - t) * (1 - t) * (1 - t);
            for (int d = 0; d < 2; d++) {
                float sp = d ? -1.0f : 1.0f;
                float p = (1 - e) * 12.566f * sp, w = -0.6f + (1 - e) * (18.85f + d * 3.0f);
                int bounce = (int)(-(1 - t) * 26 * (fsin(t * 9.42f) < 0 ? -fsin(t * 9.42f) : fsin(t * 9.42f)));
                int cxp = 240 + (d ? 30 : -30) + (int)((1 - e) * (d ? 40 : -40));
                float half = dt < ROLL ? 17.0f : 17.0f - (float)(dt - ROLL) / 700 * 9;
                u32 al = dt < ROLL + 400 ? 0xFF : (u32)(0xFF - (dt - ROLL - 400) * 255 / 300);
                draw_die3d(cxp, 60 + bounce, half, d ? dice_b() : dice_a(), p, w, al, 1);
            }
        }
        char m[8];
        if (rolling) mini_snprintf(m, sizeof(m), "?"); else mini_snprintf(m, sizeof(m), "%d", sum);
        draw_mult_tab(m, 0x1890FF);                                  // naranja
        if (!rolling) { draw_die3d(301, 256, 6.5f, dice_a(), 0, -0.6f, 0xFF, 0); draw_die3d(318, 256, 6.5f, dice_b(), 0, -0.6f, 0xFF, 0); }
    }
    if (me && (cx.type == CX_MIRROR || cx.type == CX_APOC)) {        // recordatorio bajo la línea de golpeo: los colores cambiados de sitio
        static const u32 fc[4] = {0xFF3030E0, 0xFF20D0F0, 0xFF30C040, 0xFFE07020};   // rojo, amarillo, verde, azul
        for (int i = 0; i < 4; i++) {
            int x = 168 + i * 38, sw = 3 - i;                   // en el carril i suena el color 3-i
            int o = wave8(60, 0) / 128;
            ui_rect(x, 224 + o, 34, 6, fc[sw]);
            ui_rect(x, 224 + o, 34, 1, 0x80FFFFFF);
        }
    }
    if (me && cx.type == CX_RADIO) {         // ondas de radio a los lados del multiplicador
        for (int k = 0; k < 3; k++) {
            int r = 6 + k * 5 + (int)((frame / 4) % 5);
            u32 a = (u32)(0xC0 - k * 50) << 24;
            ui_icon(226 - r, 254 - r, r * 2, ICON_RIM, a | 0x40C0FF);
        }
    }
    if (cx.type == CX_SNOW && snow_mult > 5 && !dbl_on) {   // caja del multiplicador del juego con el x6..x8
        char m[8]; mini_snprintf(m, sizeof(m), "%d", snow_mult);
        draw_mult_tab(m, 0x30C0FF);                                  // naranja dorado
    }
    switch (cx.type) {
    case CX_DICE:
        if (dt < 1500) mini_snprintf(b, sizeof(b), "DADOS · ¡rodando!…");
        else mini_snprintf(b, sizeof(b), "DADOS · %d + %d · multiplicador ×%d · %d s", dice_a(), dice_b(), dice_sum(), secs);
        break;
    case CX_FLASH: {
        int ph = peer_valid && peer.cx_id == cx.id ? (int)peer.cx_hits : 0;
        mini_snprintf(b, sizeof(b), "RELÁMPAGO · TÚ %d - %d %s · %d s", cx_hits, ph, role == ROLE_HOST ? "INVITADO" : "ANFITRIÓN", secs);
        break;
    }
    case CX_BOMB: {   // sin cartel: icono (grande y encendido si la tengo yo; pequeño, apagado y con ✓ si la tiene el otro)
        int mine = bomb_holder == role;
        int left = cx.start + cx.dur - t; if (left < 0) left = 0;
        if (mine) {
            int a = secs <= 3 ? 0x50 + wave8(30, 0) * 0x60 / 255 : 0x60 + wave8(60, 0) * 0x30 / 255;   // borde que late suave (2 Hz al final)
            u32 c = ((u32)a << 24) | 0x1060F0;
            ui_rect(0, 0, 480, 4, c); ui_rect(0, 268, 480, 4, c); ui_rect(0, 4, 4, 264, c); ui_rect(476, 4, 4, 264, c);
        }
        draw_bomb(88, 44, mine ? 20 : 13, mine, secs, left * 100 / (cx.dur > 0 ? cx.dur : 1));   // arriba a la izquierda: los avisos van al centro
        return;
    }
    case CX_ALLIN:
        if (allin_bust) { mini_snprintf(b, sizeof(b), "TODO O NADA · ¡PERDIDO! · %d s", secs); col = 0x4848FF; }
        else mini_snprintf(b, sizeof(b), "TODO O NADA · ×3 · +%u · %d s", allin_gain, secs);
        break;
    case CX_SNOW:
        mini_snprintf(b, sizeof(b), "BOLA DE NIEVE · ×%d · %d s", snow_mult, secs);
        break;
    case CX_DISCO:
        mini_snprintf(b, sizeof(b), "DISCO · puntos ×1,5 · %d s", secs);
        break;
    case CX_SHARE:
        mini_snprintf(b, sizeof(b), "RACHA COMPARTIDA · mejor %u · %d s", share_best, secs);
        break;
    case CX_RELAY:
        if (bomb_holder == role) mini_snprintf(b, sizeof(b), "RELEVO · ¡LO LLEVAS TÚ! ×2 · %d s", secs);
        else mini_snprintf(b, sizeof(b), "RELEVO · lo lleva %s · %d s", role == ROLE_HOST ? "P2" : "P1", secs);
        break;
    case CX_BAN:
        if (me) mini_snprintf(b, sizeof(b), "CARRIL PROHIBIDO · ¡no lo toques! -%u · %d s", ban_lost, secs);
        else mini_snprintf(b, sizeof(b), "CARRIL PROHIBIDO · %s · %d s", who_name(cx.target), secs);
        break;
    case CX_GOLD:
        mini_snprintf(b, sizeof(b), "CARRIL DE ORO · ×3 · %d s", secs);
        break;
    case CX_NEG:
        if (me) {
            mini_snprintf(b, sizeof(b), "PUNTOS EN NEGATIVO · -%u · %d s", neg_lost, secs);
            char m[8]; mini_snprintf(m, sizeof(m), "-%d", GAME_EXT_ON(g) ? ((int)GAME_MULT(g) >= 5 ? EXT_MULT_X5 : (int)GAME_MULT(g) * 2) : (int)GAME_MULT(g));
            draw_mult_tab(m, mixc(0x1010B0, 0x2020FF, wave8(50, 0)));   // rojo que late (suave)
        } else mini_snprintf(b, sizeof(b), "PUNTOS EN NEGATIVO · %s · %d s", who_name(cx.target), secs);
        break;
    case CX_SWAP:
        {   // mis instrumentos durante el intercambio (1 a 3)
            char l[48]; int k = 0; l[0] = 0;
            for (int t = 0; t < 4; t++) if (my_mask & (1 << t)) {
                const char *n = instr_name[t];
                if (k && k < 44) { l[k++] = '+'; }
                while (*n && k < 46) l[k++] = *n++;
                l[k] = 0;
            }
            mini_snprintf(b, sizeof(b), "¡INTERCAMBIO! %s · %d s", l, secs);
        }
        break;
    default:
        if (cx.target != 3) mini_snprintf(b, sizeof(b), "%s · %s · %d s", cx_name[cx.type], who_name(cx.target), secs);
        else mini_snprintf(b, sizeof(b), "%s · %d s", cx_name[cx.type], secs);
    }
    cx_banner(y, col, b);
}

static const u32 ic[4] = {0x4040FF, 0xFF8040, 0x30D0FF, 0xFF60E0};   // color de instrumento: batería, bajo, guitarra, voz

// ---- nodos del HUD del juego, para que lo nuestro se mueva y se desvanezca con él ----
// Árbol (menú "HUD"): HUD_all > pauseGuard > … ScoreAndStars (468,33) > UIElement_2 (-468,-30) > scoreGroup > stars >
// goldStars (376,41) / whiteStars > starMeterGroup_i (376+21i, 41). Al acabar la canción ScoreAndStars se desliza a la
// derecha (468 → 610) y luego HUD_all pasa a alfa 0.
enum { HN_ALL, HN_GUARD, HN_SAS, HN_UI2, HN_SG, HN_STARS, HN_GOLD, HN_MULT, HN_N };
static const char *const hn_name[HN_N] = {"HUD_all", "pauseGuard", "ScoreAndStars", "UIElement_2", "scoreGroup", "stars", "goldStars", "MultiplierGroup"};
static u32 hn[HN_N], hn_menu;
static int hn_retry;
static u32 game_ico_pix[4], game_ico_pal[4];
static int gic_ok; static void gic_save(void);       // copia de los iconos (más abajo)
static u32 tab_pix, tab_pal;      // pestaña azul del multiplicador del juego (64x32 CLUT8 swizzled)
static int hud_nodes(void) {
    u32 m = ui_menu_ptr("HUD");
    if (!m) { hn_menu = 0; return 0; }
    int ok = m == hn_menu;
    for (int i = 0; ok && i < HN_N; i++) ok = valid_ptr(hn[i]) && streq((const char *)(hn[i] + 0x10), hn_name[i]);
    if (ok) return 1;
    if (frame < hn_retry) return 0;
    hn_menu = 0;
    for (int i = 0; i < HN_N; i++)
        if (!(hn[i] = ui_node_find(m, hn_name[i]))) { hn_retry = frame + 30; return 0; }
    hn_menu = m;
    // iconos de instrumento del propio HUD (los blancos del multiplicador): nodo → [+0x164] → textura
    // (+4 ancho, +6 alto, +0xC formato 0x01040400 = CLUT4, +0x18 píxeles, +0x1C paleta 16 × 8888)
    static const char *const in[4] = {"multiplier_drums", "multiplier_bass", "multiplier_guitar", "multiplier_vocal"};
    for (int i = 0; i < 4; i++) {
        game_ico_pix[i] = game_ico_pal[i] = 0;
        u32 n = ui_node_find(m, in[i]), r = n ? R32(n + 0x164) : 0, t = valid_ptr(r) ? R32(r) : 0;
        if (!valid_ptr(t) || R32(t + 4) != 0x00200020 || R32(t + 0xC) != 0x01040400) continue;
        if (valid_ptr(R32(t + 0x18)) && valid_ptr(R32(t + 0x1C))) { game_ico_pix[i] = R32(t + 0x18); game_ico_pal[i] = R32(t + 0x1C); }
    }
    if (gic_ok != 1 && game_ico_pix[0] && game_ico_pix[1] && game_ico_pix[2] && game_ico_pix[3]) gic_save();
    {   // pestaña del multiplicador (la azul del éxtasis): la redibujamos con la paleta recoloreada
        tab_pix = tab_pal = 0;
        u32 n = ui_node_find(m, "multiplier_bluetab"), r = n ? R32(n + 0x164) : 0, t = valid_ptr(r) ? R32(r) : 0;
        if (valid_ptr(t) && R32(t + 4) == 0x00200040 && R32(t + 0xC) == 0x01080500 && valid_ptr(R32(t + 0x18)) && valid_ptr(R32(t + 0x1C))) {
            tab_pix = R32(t + 0x18); tab_pal = R32(t + 0x1C);
        }
    }
    return 1;
}
// Copia de los iconos de instrumento del juego para usarlos FUERA de la canción (el HUD solo existe mientras suena).
// La primera canción los copia de la memoria del juego y los guarda en la tarjeta (icons.bin); luego se cargan de ahí.
// (No se lleva nada del juego dentro del plugin: cada consola los saca de su propio juego.)
#define GIC_MAGIC 0x31434952u          // "RIC1"
static u8 gic_pix[4][512] __attribute__((aligned(16)));
static u32 gic_pal[4][16] __attribute__((aligned(64)));
static int gic_ok = -1;                // -1 sin mirar, 0 no hay, 1 listos
static void gic_load(void) {
    gic_ok = 0;
    char ipath[192];
    plugin_path(ipath, sizeof(ipath), "icons.bin");
    int fd = sceIoOpen(ipath, PSP_O_RDONLY, 0);
    if (fd < 0) return;
    u32 m = 0;
    int ok = sceIoRead(fd, &m, 4) == 4 && m == GIC_MAGIC && sceIoRead(fd, gic_pix, sizeof(gic_pix)) == (int)sizeof(gic_pix) &&
             sceIoRead(fd, gic_pal, sizeof(gic_pal)) == (int)sizeof(gic_pal);
    sceIoClose(fd);
    if (ok) { sceKernelDcacheWritebackRange(gic_pix, sizeof(gic_pix)); sceKernelDcacheWritebackRange(gic_pal, sizeof(gic_pal)); gic_ok = 1; }
    logf("iconos del juego: %s", ok ? "cargados de icons.bin" : "icons.bin no válido");
}
static void gic_save(void) {
    for (int i = 0; i < 4; i++) {
        memcpy(gic_pix[i], (const void *)game_ico_pix[i], 512);
        memcpy(gic_pal[i], (const void *)game_ico_pal[i], 64);
    }
    sceKernelDcacheWritebackRange(gic_pix, sizeof(gic_pix)); sceKernelDcacheWritebackRange(gic_pal, sizeof(gic_pal));
    gic_ok = 1;
    char ipath[192];
    plugin_path(ipath, sizeof(ipath), "icons.bin");
    int fd = sceIoOpen(ipath, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return;
    u32 m = GIC_MAGIC;
    sceIoWrite(fd, &m, 4); sceIoWrite(fd, gic_pix, sizeof(gic_pix)); sceIoWrite(fd, gic_pal, sizeof(gic_pal));
    sceIoClose(fd);
    logf("iconos del juego: guardados en icons.bin");
}
// icono de instrumento: el del juego (del HUD en pantalla o de la copia), si no el nuestro
static void instr_icon_draw(int x, int y, int size, int trk, u32 c) {
    // OJO: fuera de la canción la memoria del HUD ya está liberada y el juego la reutiliza (iconos con «ruido» que
    // empeoraban canción tras canción). Siempre la copia; la memoria del juego, solo con el HUD de verdad en pantalla.
    trk &= 3;
    if (gic_ok < 0) gic_load();
    if (gic_ok == 1) ui_game_tex32(x, y, size, (u32)gic_pix[trk], (u32)gic_pal[trk], c);
    else if (hn_menu && game_ico_pix[trk] && top_is("HUD")) ui_game_tex32(x, y, size, game_ico_pix[trk], game_ico_pal[trk], c);
    else ui_icon(x, y, size, instr_icon[trk], c);
}
static float hn_alpha(int upto) {           // producto de los alfas de HN_ALL..upto (0..1)
    float a = 1.0f;
    for (int i = 0; i <= upto; i++) {
        float v = RF(hn[i] + 0x9C);
        if (!(v > 0.0f)) return 0.0f;      // también NaN
        if (v < 1.0f) a *= v;
    }
    return a;
}
static u32 amul(u32 c, u32 A) { return ((((c >> 24) * A) / 255) << 24) | (c & 0xFFFFFF); }
// ---- estrellas de diamante NATIVAS (2026-12-23) ----
// La estrella dorada del HUD es un carácter (U+0442) de la fuente de iconos del juego: nodos goldStar_1..5 (texto, vt 0x08B34F48)
// con la fuente en +0x180. Fuente: {vt, 1, tabla de caracteres…}; tabla: +3 = nº de páginas, +0xC índice (u16 por código & 63),
// +0x8C punteros a textura+4 (uno por página) y detrás los caracteres (16 bytes: código, u, v, … +0xC ancho, +0xD alto).
// Textura: +4 ancho, +6 alto, +0xC CLUT8, +0x18 píxeles, +0x1C paleta. OJO: el juego NO recarga la paleta si los píxeles
// son los mismos que los últimos usados. Por eso hay una textura propia de 128x32 con la estrella del juego 5 veces, cada una
// con sus 50 colores, y a cada nodo una fuente gemela que apunta a su copia. La dibuja, la mueve y la desvanece el juego.
static u32 dia_node[5], dia_font0[5];                    // nodos y su fuente de verdad
#define DIA_NC 50
#define DIA_TAB 0x270
static u32 dia_font[10][16] __attribute__((aligned(16))), dia_gly[10][DIA_TAB / 4] __attribute__((aligned(16))), dia_tex[20] __attribute__((aligned(16)));
static u32 dia_pal[256] __attribute__((aligned(64))), dia_src[DIA_NC];
static u8 dia_pix[128 * 32] __attribute__((aligned(64))); static int dia_w, dia_h;
static u32 dia_gold[256] __attribute__((aligned(64)));      // la misma textura con los colores dorados del juego (resumen)
static float dia_xy[5][3];                               // posición y tamaño de reposo
static int dia_popped;
static void dia_palette(int i, int ph) {
    static const short rl[6] = {0, 70, 130, 190, 235, 256};      // brillo del oro → tonos del disco de platino del juego
    static const u8 rc[6][3] = {{18, 26, 48}, {44, 62, 104}, {128, 160, 212}, {206, 224, 248}, {255, 255, 255}, {255, 255, 255}};
    for (int n = 0; n < dia_nc; n++) {
        u32 c = dia_src[n]; int L = (int)(((c & 0xFF) * 77 + ((c >> 8) & 0xFF) * 150 + ((c >> 16) & 0xFF) * 29) >> 8), k = 0;
        while (k < 4 && L >= rl[k + 1]) k++;
        int d = L > 150 ? L - 150 : 150 - L, m = d < 110 ? 45 * (110 - d) / 110 : 0;    // reflejo irisado en los tonos medios
        u32 ir = irid_col(L * 2 + ph), o = c & 0xFF000000;
        for (int q = 0; q < 3; q++) {
            int v = rc[k][q] + (rc[k + 1][q] - rc[k][q]) * (L - rl[k]) / (rl[k + 1] - rl[k]);
            v = (v * (100 - m) + (int)((ir >> (8 * q)) & 0xFF) * m) / 100;
            o |= (u32)v << (8 * q);
        }
        dia_pal[1 + i * DIA_NC + n] = o;
    }
    sceKernelDcacheWritebackRange(dia_pal, sizeof(dia_pal));
}
static int dia_near(u32 c, int tol) {                    // color ya apuntado que se le parece (o -1)
    int best = -1, bd = tol;
    for (int n = 0; n < dia_nc; n++) {
        int d = 0;
        for (int q = 0; q < 32; q += 8) { int e = (int)((c >> q) & 0xFF) - (int)((dia_src[n] >> q) & 0xFF); d += e < 0 ? -e : e; }
        if (d <= bd) { bd = d; best = n; }
    }
    return best;
}
// Monta la textura con la estrella dorada del juego (carácter g de la textura t) cinco veces.
static int dia_build(u32 t, const u8 *g) {
    const u8 *px = (const u8 *)R32(t + 0x18); const u32 *pal = (const u32 *)R32(t + 0x1C);
    int u = *(const u16 *)(g + 2), v = *(const u16 *)(g + 4), w = g[0xC], h = g[0xD];
    if (w < 8 || w > 22 || h < 8 || h > 28 || u < 1 || v < 1 || u + w > 126 || v + h > 126) return 0;
    dia_w = w; dia_h = h;
    #define DIA_AT(x, y) px[((y) >> 3) * 1024 + ((x) >> 4) * 128 + ((y) & 7) * 16 + ((x) & 15)]
    for (int tol = 0; ; tol += 6) {                      // junta colores casi iguales hasta que quepan
        int ok = 1; dia_nc = 0;
        for (int y = -1; ok && y <= h; y++) for (int x = -1; x <= w; x++) {
            u32 c = pal[DIA_AT(u + x, v + y)];
            if (!(c >> 24) || dia_near(c, tol) >= 0) continue;
            if (dia_nc == DIA_NC) { ok = 0; break; }
            dia_src[dia_nc++] = c;
        }
        if (ok) break;
        if (tol > 200) { dia_nc = 0; return 0; }
    }
    memset(dia_pix, 0, sizeof(dia_pix)); memset(dia_pal, 0, sizeof(dia_pal)); memset(dia_gold, 0, sizeof(dia_gold));
    for (int i = 0; i < 5; i++) for (int n = 0; n < dia_nc; n++) dia_gold[1 + i * DIA_NC + n] = dia_src[n];
    sceKernelDcacheWritebackRange(dia_gold, sizeof(dia_gold));
    for (int y = -1; y <= h; y++) for (int x = -1; x <= w; x++) {
        u32 c = pal[DIA_AT(u + x, v + y)]; int n = (c >> 24) ? dia_near(c, 1020) : -1;
        if (n >= 0) for (int i = 0; i < 5; i++) {
            int X = 1 + i * 25 + x, Y = 1 + y;
            dia_pix[(Y >> 3) * 1024 + (X >> 4) * 128 + (Y & 7) * 16 + (X & 15)] = (u8)(1 + i * DIA_NC + n);
        }
    }
    sceKernelDcacheWritebackRange(dia_pix, sizeof(dia_pix));
    for (int k = 0; k < 20; k++) dia_tex[k] = R32(t + 4 * k);
    dia_tex[1] = dia_tex[2] = 128 | (32 << 16); dia_tex[0x18 >> 2] = (u32)dia_pix; dia_tex[0x1C >> 2] = (u32)dia_pal;
    ((u8 *)dia_tex)[0x22] = 5;                           // alto 2^5
    return 1;
}
static u8 *dia_glyph(u32 tab) {                          // carácter U+0442 de una tabla (0 si no está)
    u32 o = 0x8C + R8(tab + 3) * 4 + (u32)R16(tab + 0xC + (0x442 & 63) * 2) * 16;
    for (int k = 0; k < 6 && o + 16 <= DIA_TAB; k++, o += 16) if (R16(tab + o) == 0x442) return (u8 *)(tab + o);
    return 0;
}
static int dia_ok(int i) {                               // ¿sigue siendo la misma estrella?
    char nm[12]; mini_snprintf(nm, sizeof(nm), "goldStar_%d", i + 1);
    return valid_ptr(dia_node[i]) && R32(dia_node[i]) == 0x08B34F48 && streq((const char *)(dia_node[i] + 0x10), nm);
}
static void dia_place(int i, float s) {                  // tamaño s alrededor del centro de la estrella
    u32 n = dia_node[i];
    RF(n + 0x80) = RF(n + 0x84) = dia_xy[i][2] * s;
    RF(n + 0x70) = dia_xy[i][0] + 9.0f * (1.0f - s); RF(n + 0x74) = dia_xy[i][1] + 12.5f * (1.0f - s);
    R32(n + 0x64) |= 0x10;                               // que el juego recalcule su matriz
}
static void dia_restore(void) {
    for (int i = 0; i < 5; i++) {
        if (dia_font0[i] && dia_ok(i) && R32(dia_node[i] + 0x180) == (u32)dia_font[i]) { R32(dia_node[i] + 0x180) = dia_font0[i]; dia_place(i, 1.0f); }
        dia_node[i] = dia_font0[i] = 0;
    }
    dia_popped = 0;
}
static void dia_forget(void) { for (int i = 0; i < 5; i++) dia_node[i] = dia_font0[i] = 0; dia_popped = 0; }   // canción nueva, HUD nuevo
static u32 dia_find(u32 fo, u32 *tab) {                  // textura de una fuente del juego (0 si algo no cuadra) y su tabla
    *tab = valid_ptr(fo) && R32(fo) == 0x08B34FE0 ? R32(fo + 8) : 0;
    u32 t = valid_ptr(*tab) && R8(*tab + 3) == 1 && valid_ptr(R32(*tab + 0x8C)) ? R32(*tab + 0x8C) - 4 : 0;
    if (!t || R32(t + 4) != 0x00800080 || R32(t + 0xC) != 0x01080500 || !valid_ptr(R32(t + 0x18)) || !valid_ptr(R32(t + 0x1C))) return 0;
    return dia_glyph(*tab) ? t : 0;
}
static void dia_clone(int j, u32 fo, u32 tab) {         // fuente gemela j (0-4 marcador, 5-9 lista) con la estrella j % 5 de nuestra textura
    for (int k = 0; k < 16; k++) dia_font[j][k] = R32(fo + 4 * k);
    for (int k = 0; k < DIA_TAB / 4; k++) dia_gly[j][k] = R32(tab + 4 * k);
    dia_font[j][2] = (u32)dia_gly[j]; dia_font[j][0x24 >> 2] = (u32)dia_tex; dia_gly[j][0x8C >> 2] = (u32)dia_tex + 4;
    u8 *gl = dia_glyph((u32)dia_gly[j]); *(u16 *)(gl + 2) = (u16)(1 + (j % 5) * 25); *(u16 *)(gl + 4) = 1;
}
static int dia_prepare(void) {                           // monta la textura al empezar la canción (el resumen también la usa)
    u32 m = ui_menu_ptr("HUD"), n = m ? ui_node_find(m, "goldStar_1") : 0, tab;
    if (!valid_ptr(n) || R32(n) != 0x08B34F48) return 0;
    u32 t = dia_find(R32(n + 0x180), &tab);
    return t && dia_build(t, dia_glyph(tab));
}
static void dia_shine(int f) { dia_palette(f % 5, f + (f % 5) * 80); }     // el reflejo gira despacio: una vuelta en ~7 s
static void dia_coin(int cx, int cy, int sz, int i, int dia) {             // la misma estrella del marcador, en nuestras pantallas
    ui_game_tex(cx - sz / 2, cy - sz / 2, sz, sz, i * 25, 0, i * 25 + dia_w + 2, dia_h + 2, (u32)dia_pix, (u32)(dia ? dia_pal : dia_gold), 7, 5, 8, 1, 0xFFFFFFFF);
}
static void dia_native(int f) {
    u32 m = ui_menu_ptr("HUD");
    if (!m) return;
    for (int i = 0; i < 5; i++) {
        if (dia_font0[i] && dia_ok(i)) continue;
        if (f % 30) return;                              // no están (o el HUD es otro): se vuelve a mirar cada medio segundo
        char nm[12]; mini_snprintf(nm, sizeof(nm), "goldStar_%d", i + 1);
        dia_font0[i] = 0; dia_node[i] = ui_node_find(m, nm);
        if (!dia_ok(i)) return;
        u32 n = dia_node[i], fo = R32(n + 0x180), tab, t = dia_find(fo, &tab);
        if (!t || (!dia_nc && !dia_build(t, dia_glyph(tab)))) return;
        dia_clone(i, fo, tab);
        dia_xy[i][0] = RF(n + 0x70); dia_xy[i][1] = RF(n + 0x74); dia_xy[i][2] = RF(n + 0x80);
        dia_font0[i] = fo;
        dia_palette(i, i * 80);
    }
    // cada una salta y cambia en lo alto del salto, casi a la vez (4 fotogramas entre una y otra)
    for (int i = 0; i < 5; i++) {
        int k = f - i * 4;
        if (k >= 0) R32(dia_node[i] + 0x180) = (u32)dia_font[i];
        if (dia_popped & (1 << i)) continue;
        if (k >= 22) { dia_place(i, 1.0f); dia_popped |= 1 << i; }
        else if (k >= 0) dia_place(i, k < 6 ? 1.0f + 0.12f * k : 1.0f + 0.72f * (1.0f - ease_out((float)(k - 6) / 16.0f)));
    }
    dia_shine(f);
}
// ---- lista de canciones: las que tienen diamante en COOP enseñan de diamante las 5 doradas de su récord ----
// El juego no sabe nada del diamante: se apunta aquí (diamantes.bin: marca, cuántas y sus hashes).
// Canción señalada en la lista = primer valor de *(0x08B5B10C). Nodos: QuickPlaySelect > … stats > stars > Star1_Gold..Star5_Gold (gold_stars no se usa).
#define DMAGIC 0x31414944
#define DMAX 512
static u32 dia_rec[2 + DMAX]; static int dia_rec_ok;
static void dia_rec_load(void) {
    if (dia_rec_ok) return;
    dia_rec_ok = 1;
    char dpath[192];
    plugin_path(dpath, sizeof(dpath), "diamantes.bin");
    int fd = sceIoOpen(dpath, PSP_O_RDONLY, 0), n = 0;
    if (fd >= 0) { n = sceIoRead(fd, dia_rec, sizeof(dia_rec)); sceIoClose(fd); }
    if (n < 8 || dia_rec[0] != DMAGIC || dia_rec[1] > DMAX || n < (int)(8 + dia_rec[1] * 4)) { dia_rec[0] = DMAGIC; dia_rec[1] = 0; }
    logf("mp: %d canciones con diamante", (int)dia_rec[1]);
}
static int dia_has(u32 h) {
    dia_rec_load();
    for (u32 i = 0; i < dia_rec[1]; i++) if (dia_rec[2 + i] == h) return 1;
    return 0;
}
static void dia_save(u32 h) {
    if (!h || dia_has(h) || dia_rec[1] >= DMAX) return;
    dia_rec[2 + dia_rec[1]++] = h;
    char dpath[192];
    plugin_path(dpath, sizeof(dpath), "diamantes.bin");
    int n = 8 + (int)dia_rec[1] * 4, fd = sceIoOpen(dpath, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777), w = -1;
    if (fd >= 0) { w = sceIoWrite(fd, dia_rec, n); sceIoClose(fd); }
    logf("mp: diamante apuntado en %08x (%s)", h, w == n ? "guardado" : "NO se pudo guardar");
}
static u32 li_node[5]; static int li_on;
static int li_ok(int i) {
    char nm[12]; mini_snprintf(nm, sizeof(nm), "Star%d_Gold", i + 1);
    return valid_ptr(li_node[i]) && R32(li_node[i]) == 0x08B34F48 && streq((const char *)(li_node[i] + 0x10), nm);
}
static void dia_list_tick(void) {
    static u32 li_font0[5]; static int f;
    if (!top_is("QuickPlaySelect")) return;
    u32 p = R32(0x08B5B10C), h = valid_ptr(p) ? R32(p) : 0;
    int want = h && role != ROLE_NONE && peer_valid && dia_has(h);          // solo conectados: el diamante es de COOP
    if (!want) {
        if (li_on) for (int i = 0; i < 5; i++) if (li_ok(i) && R32(li_node[i] + 0x180) == (u32)dia_font[5 + i]) R32(li_node[i] + 0x180) = li_font0[i];
        li_on = 0;
        return;
    }
    for (int i = 0; i < 5; i++) {
        if (!li_ok(i)) {
            if (frame % 15) return;
            char nm[12]; mini_snprintf(nm, sizeof(nm), "Star%d_Gold", i + 1);
            u32 m = ui_menu_ptr("QuickPlaySelect"), gs = m ? ui_node_find(m, "stats") : 0;
            li_node[i] = gs ? ui_node_find(gs, nm) : 0;
            if (!li_ok(i)) return;
        }
        u32 n = li_node[i], fo = R32(n + 0x180), tab;
        if (fo == (u32)dia_font[5 + i]) continue;
        u32 t = dia_find(fo, &tab);
        if (!t || (!dia_nc && !dia_build(t, dia_glyph(tab)))) return;
        dia_clone(5 + i, fo, tab); li_font0[i] = fo;
        dia_palette(i, f + i * 80);
        R32(n + 0x180) = (u32)dia_font[5 + i];
    }
    li_on = 1; dia_shine(f++);
}
static u32 hud_alpha(void) {               // alfa del HUD entero (para la etiqueta del compañero)
    if (!top_is("HUD") || !hud_nodes()) return 0;
    return (u32)(hn_alpha(HN_GUARD) * 255.0f);
}

// ---- multiplicador propio (×20, bola de nieve, negativo, dados) con la MISMA pestaña del juego en otro color ----
// La pestaña azul del éxtasis (CLUT8) se dibuja con una copia de su paleta recoloreada: lo azul pasa al color pedido y
// lo gris (borde, brillos) se queda; va en su sitio exacto (MultiplierGroup + (3,-7), 43×21; los primeros 9 px los tapa
// el círculo del instrumento) y la tapa por completo. El número, en grande como el del juego.
static u32 tabpal[256] __attribute__((aligned(16)));
static u32 tabpal_tint = 1;
static void tab_palette(u32 tint) {
    if (tint == tabpal_tint) return;
    const u32 *src = (const u32 *)tab_pal;
    int tr = tint & 0xFF, tg = (tint >> 8) & 0xFF, tb = (tint >> 16) & 0xFF;
    for (int i = 0; i < 256; i++) {
        u32 c = src[i];
        int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF, m = r < g ? r : g;
        int k = b - m; if (k < 0) k = 0;                        // «cuánto azul» tiene: eso se tiñe
        int nr = m + tr * k / 255, ng = m + tg * k / 255, nb = m + tb * k / 255;
        if (nr > 255) nr = 255;
        if (ng > 255) ng = 255;
        if (nb > 255) nb = 255;
        tabpal[i] = (c & 0xFF000000) | ((u32)nb << 16) | ((u32)ng << 8) | (u32)nr;
    }
    ui_flush(tabpal, sizeof(tabpal));
    tabpal_tint = tint;
}
static void draw_mult_tab(const char *num, u32 tint) {
    u32 A = hud_alpha();
    if (!A) return;
    int bx = 239, by = 254;
    if (hn_menu && hn[HN_MULT]) {
        float fx = RF(hn[HN_MULT] + 0x70), fy = RF(hn[HN_MULT] + 0x74);
        if (fx > -200 && fx < 700 && fy > -200 && fy < 500) { bx = (int)fx; by = (int)fy; }
    }
    int tx = bx + 3, ty = by - 7;
    if (tab_pix && tab_pal) {
        tab_palette(tint & 0xFFFFFF);
        ui_game_tex(tx + 9, ty, 34, 21, 13, 0, 64, 32, tab_pix, (u32)tabpal, 6, 5, 8, 1, amul(0xFFFFFFFF, A));
    } else {                                                   // sin la textura: caja de colores (como antes)
        ui_rect(tx + 10, ty + 1, 33, 19, amul(0xFFFFFFFF, A));
        ui_grad(tx + 11, ty + 2, 31, 17, amul(0xFF000000 | tint, A), amul(0xFF000000 | ((tint >> 1) & 0x7F7F7F), A));
    }
    int wn = ui_text_sc_w(num, 3, 2), wx = ui_text_w("×");
    int x0 = tx + 26 - (wn + wx) / 2;
    ui_text_sc(x0 + 1, ty - 1, amul(0x90000000, A), num, 3, 2);          // sombra
    ui_text_sc(x0, ty - 2, amul(0xFFFFFFFF, A), num, 3, 2);
    ui_text(x0 + wn, ty + 5, amul(0xFFFFFFFF, A), "×");
}

// ---- etiqueta P2/P1: hacia qué lado (y a cuántas pistas) está el compañero ----
// Va en la esquina de abajo de ese lado, encima del carril vecino. Flechas = pistas de distancia.
static int peer_tag_last = -1, peer_tag_flash;
static void draw_peer_tag(u32 g) {
    int pt = peer_cur(), mt = (int)GAME_TRACK(g);
    if (pt < 0 || pt > 3 || mt < 0 || mt > 3) { peer_tag_last = -1; return; }
    if (pt != peer_tag_last) { if (peer_tag_last >= 0) peer_tag_flash = 30; peer_tag_last = pt; }
    int rel = (int)R32(TRK_POS_TABLE + 4 * pt) - (int)R32(TRK_POS_TABLE + 4 * mt);
    if (rel == 0 || rel < -3 || rel > 3) return;
    u32 A = hud_alpha();
    if (!A) return;
    const char *lbl = role == ROLE_HOST ? "P2" : "P1";
    int n = rel < 0 ? -rel : rel;
    char arr[16]; int k = 0;
    for (int i = 0; i < n; i++) { const char *s = rel < 0 ? "◄" : "►"; while (*s) arr[k++] = *s++; }
    arr[k] = 0;
    int tw = ui_text_w(lbl), aw = ui_text_w(arr);
    int w = 6 + aw + 4 + 18 + 3 + tw + 6, h = 22;
    int x = rel < 0 ? 4 : 480 - 4 - w, y = 196;
    int bob = (frame / 5) % 4; if (bob == 3) bob = 1;           // las flechas empujan hacia el lado
    u32 c = 0xFF000000 | ic[pt];
    if (peer_tag_flash > 0) {                                   // destello al cambiar de pista
        u32 fa = (u32)peer_tag_flash * 8;
        ui_rect(x - 3, y - 3, w + 6, h + 6, amul((fa << 24) | 0xFFFFFF, A));
        peer_tag_flash--;
    }
    ui_rect(x - 1, y - 1, w + 2, h + 2, amul(c, A));
    ui_grad(x, y, w, h, amul(0xE0302820, A), amul(0xE0100C08, A));
    ui_rect(x, y, w, 2, amul((0x90u << 24) | ic[pt], A));
    int cx = x + 6;
    if (rel < 0) { ui_text(cx - bob, y + 3, amul(c, A), arr); cx += aw + 4; }
    instr_icon_draw(cx - 1, y + 1, 20, pt, amul(0xFFFFFFFF, A)); cx += 18 + 3;
    ui_text(cx, y + 3, amul(0xFFFFFFFF, A), lbl); cx += tw + 4;
    if (rel > 0) ui_text(cx + bob, y + 3, amul(c, A), arr);
}

// ======================= AYUDA ENTRE JUGADORES: rescates, intercambio y dar éxtasis =======================

// ---- muertes y rescates (cuando se puede fallar) ----
// Reglas del juego (FUN_08A17384 / bucle FUN_08AF6330): una pista con energía 0 muere (+0x78 = 1); mientras haya
// alguna muerta, el medidor de banda baja; si el medidor de éxtasis llega a 0,5, el juego gasta 0,5, revive TODAS las
// muertas (FN_REVIVE) y activa el éxtasis. Cada consola corre esas reglas con su éxtasis: si yo rescato una pista del
// compañero con el mío, se lo digo (EV_REVIVE) y su consola la revive (su energía manda). Mis pistas muertas viajan
// en Pkt.dead_mask; si el dueño la ha rescatado, aquí se revive.
static u8 dead_here;                 // pistas del compañero que he visto morir aquí
static u8 revive_grace[4];           // fotogramas en que no copio la energía de esa pista (la he rescatado yo)
static int trk_dead(u32 g, int t) { return TRK_CLEAR_B(g, t) && TRK_ENERGY(g, t) <= 0.0f; }
static u8 my_dead_mask(u32 g) {
    u8 m = 0;
    for (int t = 0; t < 4; t++) if ((my_mask & (1 << t)) && trk_dead(g, t)) m |= 1 << t;
    return m;
}
static void revive_track(u32 g, int t) {
    call16((void *)FN_REVIVE, (void *)g, t, 1, 0, 0, 0, 0, 0, 0);
}
static void sync_dead(u32 g) {
    if (versus || !can_fail() || !peer_valid || peer.start_rev != start_rev) return;
    for (int t = 0; t < 4; t++) {
        if (revive_grace[t]) revive_grace[t]--;
        if (my_mask & (1 << t)) continue;
        int dead = TRK_CLEAR_B(g, t) != 0;
        if ((dead_here & (1 << t)) && !dead) {                  // la he rescatado yo (mi éxtasis): que la reviva su dueño
            dead_here &= ~(1 << t);
            if (peer.dead_mask & (1 << t)) {
                push_event(EV_REVIVE, t, 0, 0, 0); revive_grace[t] = 90; st_resc[0]++;
                logf("mp: rescato la pista %d del companero", t);
            }
        } else if (dead && TRK_ENERGY(g, t) <= 0.0f) dead_here |= 1 << t;
        if ((dead_here & (1 << t)) && !(peer.dead_mask & (1 << t)) && peer.energy[t] > 0.0f && !revive_grace[t]) {
            revive_track(g, t); dead_here &= ~(1 << t);          // su dueño la ha rescatado: aquí también
            logf("mp: el companero ha rescatado su pista %d", t);
        }
    }
}

// VERSUS con caídas: las pistas del compañero no me afectan. El medidor de banda del juego suma las 4 energías, así que a las
// suyas les pongo la media de las mías (nunca 0: no deben morir aquí). Si caen todas las mías, el medidor se vacía y fallo yo.
static void versus_fail_tick(u32 g) {
    float sum = 0; int n = 0, dead = 0;
    for (int t = 0; t < 4; t++) if (my_mask & (1 << t)) {
        float e = TRK_ENERGY(g, t); if (e > 0) sum += e;
        n++; dead += trk_dead(g, t);
    }
    if (!n) return;
    float m = sum / (float)n; if (m < 0.02f) m = 0.02f;
    for (int t = 0; t < 4; t++) if (!(my_mask & (1 << t))) TRK_ENERGY(g, t) = m;
    if (dead && !i_failed && (frame % 20) == 0) {
        if (dead == n) { RF(g + 0x69C) = 1.0e9f; if ((int)R32(g + 0x690) < 3) R32(g + 0x690) = 3; }
        game_fail_check();
    }
}

static void help_reset_dead(void) { dead_here = 0; for (int t = 0; t < 4; t++) revive_grace[t] = 0; }

// ---- botones (SELECT + …) ----
#define SWAP_WAIT 240                // 4 s para aceptar
#define FLY_LEN   48
static int swap_out_a = -1, swap_out_b = -1, swap_out_t;     // mi propuesta: mi pista a por su pista b
static int swap_in_a = -1, swap_in_b = -1, swap_in_t;        // su propuesta: su pista a por mi pista b
static int swap_fx = -1, swap_fx_mine, swap_fx_theirs;       // animación del cruce
static int give_fx = -1, give_in;                            // estrella de éxtasis volando (give_in: hacia mí)
static int give_pct;
static u32 dbg_combo;                // pruebas: combinación simulada (un fotograma)
static int acc_pct(u32 hits, u32 notes);
static s32 cd_target = -1;           // ¡éxtasis a la de 3!: ms de canción del «¡YA!» (-1 = nada)
static int sos_frames, sos_trk, sos_pct, sos_dead, sos_cool;   // ¡socorro! recibido / espera para volver a pedirlo
#define CD_MS   3000
#define SOS_LEN 210
static void help_reset(void) {
    help_reset_dead();
    swap_out_a = swap_in_a = -1; swap_out_t = swap_in_t = 0; swap_fx = -1; give_fx = -1;
    cd_target = -1; sos_frames = 0; sos_cool = 0;
}
static int help_ok(u32 g) {          // ¿se puede intercambiar ahora?
    return phase == PH_PLAY && peer_valid && peer.phase == PH_PLAY && peer.start_rev == start_rev &&
           !(GAME_FLAGS(g) & 0x10) && !(GAME_FLAGS(g) & 0x80) && !cx_on(g, CX_SWAP);
}
static void swap_apply(int lose, int gain) {      // dejo la pista lose y me quedo la gain
    my_mask = (u8)((my_mask & ~(1 << lose)) | (1 << gain));
    bm_set_track(gain);
    swap_fx = 0; swap_fx_mine = lose; swap_fx_theirs = gain;
    logf("mp: intercambio: dejo %d, me quedo %d (mask %x)", lose, gain, my_mask);
}
// Panel de ayuda: un toque de SELECT lo abre (o lo cierra) PANEL_LEN fotogramas; se elige SOLO con la cruceta
// (→ intercambio, ↓ dar éxtasis, ← a la de 3, ↑ socorro); △○×□ siguen siendo del juego. Sin combos: con una mano basta, y no choca
// con los atajos SELECT+botón de PPSSPP. Mientras está abierto (y hasta soltar el botón elegido) el juego no ve esos botones.
#define PANEL_LEN 180
#define ACT_BTNS (PSP_CTRL_RIGHT | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_UP)
static int panel_t, panel_rel;     // fotogramas que le quedan al panel / esperando a soltar el botón elegido
static void help_tick(u32 g, u32 held, u32 pressed) {
    if (phase != PH_PLAY || !g) { panel_t = 0; panel_rel = 0; g_combo_ok = 0; return; }
    if (pressed & PSP_CTRL_SELECT) panel_t = panel_t ? 0 : PANEL_LEN;
    else if (panel_t > 0) panel_t--;
    if (versus) { panel_rel = 0; return; }                        // VERSUS: solo el marcador; la cruceta sigue siendo del juego
    if (panel_rel && !(held & ACT_BTNS)) panel_rel = 0;
    u32 act = panel_t ? pressed & ACT_BTNS : 0;
    if (act) { panel_t = 0; panel_rel = 1; }
    g_combo_ok = panel_t > 0 || panel_rel;
    pressed = act;
    if (swap_out_t > 0 && --swap_out_t == 0) { swap_out_a = -1; set_toast("Tu compañero no ha aceptado el intercambio"); }
    if (swap_in_t > 0 && --swap_in_t == 0) swap_in_a = -1;
    if (sos_cool > 0) sos_cool--;
    if (sos_frames > 0) sos_frames--;
    if (cd_target >= 0 && g && (s32)GAME_TIME_MS(g) > cd_target + 2500) cd_target = -1;   // la cuenta ya pasó
    if (!act) return;
    // ¡éxtasis a la de 3!: cuenta atrás en las dos pantallas; cada uno pulsa su éxtasis al «¡YA!» (el plugin no lo activa)
    if (pressed & PSP_CTRL_LEFT) {
        char b[64];
        int mine = (int)(RF(g + 0x694) * 100.0f + 0.5f);
        if (!peer_valid || peer.phase != PH_PLAY || peer.start_rev != start_rev) return;
        if (cd_target >= 0) return;
        if (GAME_EXT_ON(g) || peer.ext_on) { set_toast("Hay un éxtasis en marcha"); return; }
        if (mine < 50 || peer.ext_pct < 50) {
            mini_snprintf(b, sizeof(b), "Necesitáis los dos medio éxtasis (tú %d%%, %s %d%%)", mine,
                          role == ROLE_HOST ? "P2" : "P1", peer.ext_pct);
            set_toast(b); return;
        }
        cd_target = (s32)GAME_TIME_MS(g) + CD_MS;
        push_event(EV_EXT_COUNT, 0, cd_target, 0, 0);
        logf("mp: extasis a la de 3 (ya en %d ms)", (int)cd_target);
    }
    // ¡socorro!: aviso al compañero con mi pista más apurada (o la que ha caído)
    if ((pressed & PSP_CTRL_UP) && !sos_cool) {
        if (!peer_valid || peer.phase != PH_PLAY) return;
        int best = -1, dead = 0; float be = 2.0f;
        for (int t = 0; t < 4; t++) if (my_mask & (1 << t)) {
            int d = trk_dead(g, t); float e = TRK_ENERGY(g, t);
            if ((d && !dead) || (d == dead && e < be)) { best = t; be = e; dead = d; }
        }
        if (best < 0) return;
        int pct = be < 0 ? 0 : (int)(be * 100.0f + 0.5f);
        push_event(EV_SOS, best, pct, dead, 0); st_sos[0]++;
        sos_cool = 120;
        set_toast("Has pedido ayuda a tu compañero");
    }
    if (pressed & PSP_CTRL_RIGHT) {
        if (!help_ok(g)) { set_toast("Ahora no se puede intercambiar"); return; }
        if (swap_in_a >= 0) {                                    // aceptar la suya
            int a = swap_in_a, b = swap_in_b;
            swap_in_a = -1; swap_in_t = 0;
            if (!(my_mask & (1 << b)) || (my_mask & (1 << a))) return;
            push_event(EV_SWAP_OK, b, a, 0, 0);                  // track = la que era mía, a2 = la que era suya
            swap_apply(b, a);
            set_toast("¡INTERCAMBIO!");
        } else if (swap_out_a < 0) {                            // proponer la mía
            int a = bm_track(), b = peer_cur();
            if (a < 0 || b < 0 || a == b || !(my_mask & (1 << a)) || (my_mask & (1 << b))) { set_toast("Ahora no se puede intercambiar"); return; }
            swap_out_a = a; swap_out_b = b; swap_out_t = SWAP_WAIT;
            push_event(EV_SWAP_REQ, a, b, 0, 0);
            logf("mp: propongo intercambio %d por %d", a, b);
        }
    }
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_DOWN)) {
        float e = RF(g + 0x694);
        if (!peer_valid || peer.phase != PH_PLAY || peer.start_rev != start_rev) return;
        if (GAME_EXT_ON(g)) { set_toast("No puedes dar éxtasis mientras lo usas"); return; }
        float amt = e < 0.5f ? e : 0.5f;
        if (amt < 0.05f) { set_toast("No tienes éxtasis que dar"); return; }
        RF(g + 0x694) = e - amt; ext_last = e - amt;
        give_pct = (int)(amt * 100.0f + 0.5f);
        push_event(EV_GIVE_EXT, 0, (int)(amt * 1000.0f + 0.5f), 0, 0); st_give[0] += (u32)give_pct;
        give_fx = 0; give_in = 0;
        logf("mp: doy %d%% de extasis", give_pct);
    }
}
static void help_on_event(int slot, int track, int a2, int a3) {
    u32 g = game_ptr();
    if (!g || versus) return;
    if (slot == EV_SWAP_REQ) {                                    // track = su pista, a2 = la mía
        if (swap_out_a >= 0) {
            if (role == ROLE_HOST) return;                        // los dos a la vez: gana la propuesta del anfitrión
            swap_out_a = -1; swap_out_t = 0;
        }
        if (track < 0 || track > 3 || a2 < 0 || a2 > 3 || !(my_mask & (1 << a2))) return;
        swap_in_a = track; swap_in_b = a2; swap_in_t = SWAP_WAIT;
    } else if (slot == EV_SWAP_OK) {                              // track = la que era suya, a2 = la que era mía
        if (swap_out_a != a2 || swap_out_b != track) return;
        swap_out_a = -1; swap_out_t = 0;
        swap_apply(a2, track);
        set_toast("¡INTERCAMBIO!");
    } else if (slot == EV_GIVE_EXT) {
        float add = (float)a2 / 1000.0f, e = RF(g + 0x694) + add;
        if (e > 1.0f) e = 1.0f;
        RF(g + 0x694) = e; ext_last = e;
        give_pct = (int)(add * 100.0f + 0.5f); st_give[1] += (u32)give_pct;
        give_fx = 0; give_in = 1;
        logf("mp: recibo %d%% de extasis", give_pct);
    } else if (slot == EV_EXT_COUNT) {
        if (cd_target < 0) cd_target = a2;
    } else if (slot == EV_SOS) {
        if (track >= 0 && track < 4) { st_sos[1]++; sos_trk = track; sos_pct = a2; sos_dead = a3; sos_frames = SOS_LEN; }
    } else if (slot == EV_REVIVE) {
        if (track >= 0 && track < 4 && (my_mask & (1 << track)) && trk_dead(g, track)) {
            revive_track(g, track); st_resc[1]++;
            set_toast("¡Tu compañero te ha rescatado una pista!");
            logf("mp: el companero me rescata la pista %d", track);
        }
    }
}

// ---- dibujo ----
// lado de la pantalla en el que está la pista t respecto a la mía (-1 izquierda, +1 derecha)
static int side_of(u32 g, int t) {
    int mt = (int)GAME_TRACK(g);
    if (t < 0 || t > 3 || mt < 0 || mt > 3) return 1;
    return (int)R32(TRK_POS_TABLE + 4 * t) < (int)R32(TRK_POS_TABLE + 4 * mt) ? -1 : 1;
}
static int ease(int f, int len, int a, int b) {             // suavizado (sale rápido, llega despacio)
    int x = f * 256 / len; if (x > 256) x = 256;
    int k = 256 - (256 - x) * (256 - x) / 256;
    return a + (b - a) * k / 256;
}
#define OD_X 240                        // centro del medidor de éxtasis del juego (MultiplierGroup + ODMeter)
#define OD_Y 242
static void draw_star(int cx, int cy, int sz, u32 A, u32 col) {
    ui_icon(cx - sz, cy - sz, sz * 2, ICON_STAR, amul((0x50u << 24) | (col & 0xFFFFFF), A));   // halo
    ui_icon(cx - sz / 2, cy - sz / 2, sz, ICON_STAR, amul(0xFFFFFFFF, A));
}
static void draw_help(u32 g) {
    u32 A = hud_alpha();
    char b[64];
    const u32 EXT = 0xFFFFD060;                                   // azul éxtasis
    // Todo va en el lado del compañero, encima de su etiqueta P2/P1 (esquina de abajo): nada tapa la autopista.
    int pt = peer_cur(), psd = pt >= 0 ? side_of(g, pt) : 1;
    // propuesta recibida: tarjeta compacta con los dos iconos y cuenta atrás
    if (swap_in_a >= 0 && A) {
        int w = 132, h = 76, x = psd < 0 ? 4 : 480 - 4 - w, y = 116;
        ui_rect(x - 2, y - 2, w + 4, h + 4, amul(mixc(0xFF2090D0, 0xFF30C8FF, wave8(40, 0)), A));
        ui_grad(x, y, w, h, amul(0xF0302018, A), amul(0xF0100808, A));
        ui_textc(x + w / 2, y + 2, amul(C_GOLD, A), "¿INTERCAMBIO?");
        int o = (frame / 3) % 6;                                  // flechas que van y vienen
        instr_icon_draw(x + 8, y + 18, 30, swap_in_b, amul(0xFF000000 | ic[swap_in_b], A));
        ui_text(x + 50 + (o < 3 ? o : 6 - o), y + 26, amul(0xFFFFFFFF, A), "►◄");
        instr_icon_draw(x + w - 38, y + 18, 30, swap_in_a, amul(0xFF000000 | ic[swap_in_a], A));
        ui_textc(x + w / 2, y + 50, amul(0xFFFFFFFF, A), "SELECT y ►");
        ui_rect(x + 4, y + h - 5, (w - 8) * swap_in_t / SWAP_WAIT, 3, amul(C_GOLD, A));
    }
    // propuesta enviada: aviso pequeño con cuenta atrás, en el mismo sitio
    if (swap_out_a >= 0 && A) {
        int w = 132, h = 38, x = psd < 0 ? 4 : 480 - 4 - w, y = 154;
        ui_rect(x - 1, y - 1, w + 2, h + 2, amul(C_FRAME, A));
        ui_grad(x, y, w, h, amul(0xF01B1108, A), amul(0xF00B0704, A));
        instr_icon_draw(x + 4, y + 3, 22, swap_out_a, amul(0xFF000000 | ic[swap_out_a], A));
        ui_text(x + 30, y + 7, amul(0xFFFFFFFF, A), "►◄");
        instr_icon_draw(x + 52, y + 3, 22, swap_out_b, amul(0xFF000000 | ic[swap_out_b], A));
        ui_text(x + 80, y + 7, amul(C_DIM, A), "¿…?");
        ui_textc(x + w / 2, y + 22, amul(C_DIM, A), "Esperando…");
        ui_rect(x, y + h - 2, w * swap_out_t / SWAP_WAIT, 2, amul(C_GOLD, A));
    }
    // ayuda de SELECT: etiqueta pequeña siempre; al mantener SELECT, mini-marcador y lo que se puede hacer (en el lado
    // contrario al del compañero, para no tapar su etiqueta ni sus avisos; fuera de la autopista)
    if (A) {
        int hx = psd < 0 ? 480 - 4 : 4;                           // borde de la esquina libre
        int held = panel_t > 0;
        char vl[40]; const char *lab = "SELECT · ayuda";
        if (versus) {                                             // VERSUS: cuánto le saco (o me saca) siempre a la vista
            int up = own_score >= peer.score; char d[16];
            fmt_pts(d, sizeof(d), up ? own_score - peer.score : peer.score - own_score);
            mini_snprintf(vl, sizeof(vl), "%s %s", up ? "▲ +" : "▼ -", d); lab = vl;
        }
        int lw = ui_text_w(lab) + 12, lx = psd < 0 ? hx - lw : hx;
        ui_rect(lx, 250, lw, 18, amul(held ? 0xE0302018 : 0x80000000, A));
        ui_text(lx + 6, 251, amul(versus ? (own_score >= peer.score ? C_OK : 0xFF5060FF) : held ? C_GOLD : 0xB0FFFFFF, A), lab);
        if (held) {
            // mini-marcador: puntos, % de acierto y racha de cada uno
            {
                int w = 176, h = 40, x = psd < 0 ? hx - w : hx, y = versus ? 206 : 104;
                ui_rect(x - 1, y - 1, w + 2, h + 2, amul(C_FRAME, A));
                ui_grad(x, y, w, h, amul(0xF21B1108, A), amul(0xF20B0704, A));
                for (int r = 0; r < 2; r++) {
                    int yy = y + 3 + r * 18;
                    u32 sc = r ? peer.score : own_score;
                    int pc = r ? acc_pct(peer.st_hits, peer.st_notes) : acc_pct(st_hits, st_notes);
                    int rk = r ? (int)peer.streak : (int)GAME_STREAK(g);
                    u32 nc = r ? C_MATE : C_YOU;
                    ui_text(x + 5, yy, amul(nc, A), r ? (role == ROLE_HOST ? "P2" : "P1") : "TÚ");
                    mini_snprintf(b, sizeof(b), "%u", sc);
                    ui_text(x + 92 - ui_text_w(b), yy, amul(0xFFFFFFFF, A), b);
                    mini_snprintf(b, sizeof(b), "%d%%", pc);
                    ui_text(x + 132 - ui_text_w(b), yy, amul(C_DIM, A), b);
                    ui_icon(x + 135, yy + 1, 13, ICON_FLAME, amul(rk >= 50 ? 0xFF2080FF : 0xFF5090C0, A));
                    mini_snprintf(b, sizeof(b), "%d", rk);
                    ui_text(x + w - 4 - ui_text_w(b), yy, amul(0xFFFFFFFF, A), b);
                }
            }
            if (versus) return;                                   // sin acciones
            // acciones
            float e = RF(g + 0x694);
            int pct = (int)((e < 0.5f ? e : 0.5f) * 100.0f + 0.5f), mine = (int)(e * 100.0f + 0.5f);
            int on = peer_valid && peer.phase == PH_PLAY && peer.start_rev == start_rev;
            int ok_swap = help_ok(g) && (swap_in_a >= 0 || (bm_track() >= 0 && peer_cur() >= 0 && bm_track() != peer_cur()));
            int ok_give = on && !GAME_EXT_ON(g) && pct >= 5;
            int ok_cd = on && cd_target < 0 && !GAME_EXT_ON(g) && !peer.ext_on && mine >= 50 && peer.ext_pct >= 50;
            int ok_sos = on && !sos_cool;
            int w = 150, h = 98, x = psd < 0 ? hx - w : hx, y = 148;
            ui_rect(x - 1, y - 1, w + 2, h + 2, amul(C_FRAME, A));
            ui_grad(x, y, w, h, amul(0xF21B1108, A), amul(0xF20B0704, A));
            ui_text(x + 6, y + 2, amul(C_GOLD, A), "ELIGE");
            int mt = bm_track(), pt2 = peer_cur();
            if (ok_swap && swap_in_a < 0 && mt >= 0 && pt2 >= 0) {   // mi instrumento y el suyo, en pequeño
                instr_icon_draw(x + w - 38, y + 2, 16, mt, amul(0xFF000000 | ic[mt], A));
                ui_text(x + w - 23, y + 2, amul(0xFFFFFFFF, A), "►");
                instr_icon_draw(x + w - 16, y + 2, 16, pt2, amul(0xFF000000 | ic[pt2], A));
            }
            static const char *const key[4] = {"►", "▼", "◄", "▲"};
            char t3[32];
            if (GAME_EXT_ON(g)) mini_snprintf(t3, sizeof(t3), "Éxtasis en uso");
            else if (pct < 5) mini_snprintf(t3, sizeof(t3), "Sin éxtasis");
            else mini_snprintf(t3, sizeof(t3), "Dar %d%%", pct);
            const char *txt[4] = {swap_in_a >= 0 ? "Aceptar" : "Intercambio", t3,
                                  cd_target >= 0 ? "¡En marcha!" : "A la de 3",
                                  sos_cool ? "Pedida…" : "¡Socorro!"};
            if (cd_target < 0 && mine >= 50 && on && peer.ext_pct < 50) txt[2] = role == ROLE_HOST ? "A la de 3 (P2 no)" : "A la de 3 (P1 no)";
            int ok[4] = {ok_swap, ok_give, ok_cd, ok_sos};
            for (int r = 0; r < 4; r++) {
                int yy = y + 20 + r * 19;
                ui_rect(x + 5, yy, 34, 16, amul(ok[r] ? (r == 3 ? 0xFF2020B0 : 0xFF2060A0) : 0xFF404040, A));
                ui_textc(x + 22, yy, amul(0xFFFFFFFF, A), key[r]);
                ui_text(x + 44, yy, amul(ok[r] ? 0xFFFFFFFF : 0xFF707070, A), txt[r]);
            }
            if (ok_give) ui_icon(x + w - 20, y + 39, 16, ICON_STAR, amul(0xFFFFD060, A));
            ui_rect(x, y + h - 2, w * panel_t / PANEL_LEN, 2, amul(C_GOLD, A));   // tiempo que le queda al panel
        }
    }
    // ¡éxtasis a la de 3!: cuenta atrás arriba en el centro (por encima del final de la autopista)
    if (cd_target >= 0 && A) {
        s32 dt = cd_target - (s32)GAME_TIME_MS(g);
        const u32 EXT = 0xFFFFD060;
        if (dt > 0) {
            int n = (dt + 999) / 1000, fr = (int)(dt % 1000);         // 3, 2, 1 (late al cambiar)
            int r = 16 + fr / 120;
            rb_textc(240, 4, amul(EXT, A), "¡ÉXTASIS A LA DE 3!");
            ui_circle(240, 42, r + 3, amul(0xFFFFFFFF, A));
            ui_circle(240, 42, r, amul(0xFFA06020, A));
            mini_snprintf(b, sizeof(b), "%d", n);
            rb_textc(240, 34, amul(0xFFFFFFFF, A), b);
        } else {
            int k = (int)(-dt / 60);                                  // «¡YA!» con quién lo ha activado
            u32 fa = dt > -2000 ? 0xFF : (u32)(0xFF - (-dt - 2000) / 2);
            (void)k; ui_circle(240, 42, 24 + wave8(36, 0) / 85, amul(EXT, (A * fa) >> 8));
            ui_circle(240, 42, 22, amul(0xFFA06020, (A * fa) >> 8));
            rb_textc(240, 34, amul(0xFFFFFFFF, (A * fa) >> 8), "¡YA!");
            int me = GAME_EXT_ON(g) != 0, he = peer.ext_on != 0;
            mini_snprintf(b, sizeof(b), "TÚ %s", me ? "✓" : "…");
            ui_text(240 - 70 - ui_text_w(b) / 2, 36, amul(me ? C_OK : C_DIM, (A * fa) >> 8), b);
            mini_snprintf(b, sizeof(b), "%s %s", role == ROLE_HOST ? "P2" : "P1", he ? "✓" : "…");
            ui_text(240 + 70 - ui_text_w(b) / 2, 36, amul(he ? C_OK : C_DIM, (A * fa) >> 8), b);
        }
    }
    // ¡socorro! del compañero: tarjeta roja que late en su esquina, con su instrumento y su energía
    if (sos_frames > 0 && A) {
        int w = 136, h = 38, x = psd < 0 ? 4 : 480 - 4 - w, y = 72;
        int k = SOS_LEN - sos_frames, pulse = wave8(40, 0);
        if (k < 8) { x += (psd < 0 ? -1 : 1) * (8 - k) * 6; }    // entra deslizándose desde el borde
        ui_rect(x - 2, y - 2, w + 4, h + 4, amul(mixc(0xFF101090, 0xFF2020FF, pulse), A));
        ui_grad(x, y, w, h, amul(0xF02020A0, A), amul(0xF0080840, A));
        ui_icon(x + 3, y + 3, 16, ICON_BOLT, amul(0xFF40E0FF, A));
        ui_text(x + 22, y + 2, amul(0xFFFFFFFF, A), "¡SOCORRO!");
        instr_icon_draw(x + w - 34, y + 3, 30, sos_trk, amul(0xFF000000 | ic[sos_trk], A));
        if (sos_dead) ui_text(x + 22, y + 19, amul(0xFF40E0FF, A), "¡HA CAÍDO!");
        else {
            int bw = 68 * sos_pct / 100;
            ui_rect(x + 22, y + 22, 70, 9, amul(0xFF000000, A));
            ui_rect(x + 23, y + 23, bw, 7, amul(sos_pct < 25 ? 0xFF2020FF : sos_pct < 50 ? 0xFF20C0FF : 0xFF40E040, A));
        }
    }
    // cruce por abajo: el que dejo va del icono del multiplicador (240,254) a la esquina del compañero, y el nuevo
    // hace el camino contrario (por debajo de la línea de golpeo, sin pasar por las notas)
    if (swap_fx >= 0) {
        int f = swap_fx++, sd = side_of(g, swap_fx_mine);
        int ex = sd < 0 ? 30 : 450, ey = 207, mx = 240, my = 254;
        if (f < FLY_LEN) {
            int x1 = ease(f, FLY_LEN, mx, ex), y1 = ease(f, FLY_LEN, my, ey) + (f * (FLY_LEN - f)) / 60;
            int x2 = ease(f, FLY_LEN, ex, mx), y2 = ease(f, FLY_LEN, ey, my) + (f * (FLY_LEN - f)) / 60;
            int sz = 24 + (f < FLY_LEN / 2 ? f : FLY_LEN - f) / 3;
            for (int k = 3; k >= 1; k--) {                        // estela
                int fk = f - k * 2; if (fk < 0) continue;
                int tx = ease(fk, FLY_LEN, ex, mx), ty = ease(fk, FLY_LEN, ey, my) + (fk * (FLY_LEN - fk)) / 60;
                instr_icon_draw(tx - sz / 2, ty - sz / 2, sz, swap_fx_theirs, ((u32)(0x60 - k * 16) << 24) | ic[swap_fx_theirs]);
            }
            instr_icon_draw(x1 - sz / 2, y1 - sz / 2, sz, swap_fx_mine, 0xC0000000 | ic[swap_fx_mine]);
            instr_icon_draw(x2 - sz / 2, y2 - sz / 2, sz, swap_fx_theirs, 0xFF000000 | ic[swap_fx_theirs]);
        } else if (f < FLY_LEN + 24) {                            // llega: aro que se expande alrededor del icono de abajo
            int k = f - FLY_LEN, r = 16 + k * 2;
            ui_icon(mx - r, my - r, r * 2, ICON_RIM, ((u32)(0xF0 - k * 10) << 24) | ic[swap_fx_theirs]);
        } else swap_fx = -1;
    }
    // dar éxtasis: estrella con estela desde mi medidor hacia el compañero, o desde él hasta mi medidor
    if (give_fx >= 0) {
        int f = give_fx++;
        int ex = psd < 0 ? 30 : 450, ey = 207;
        int sx = give_in ? ex : OD_X, sy = give_in ? ey : OD_Y, tx = give_in ? OD_X : ex, ty = give_in ? OD_Y : ey;
        if (f < FLY_LEN) {
            for (int k = 7; k >= 1; k--) {                        // estela de estrellitas que se apagan
                int fk = f - k * 2; if (fk < 0) continue;
                int x = ease(fk, FLY_LEN, sx, tx), y = ease(fk, FLY_LEN, sy, ty) + (fk * (FLY_LEN - fk)) / 60;
                int sz = 22 - k * 2;
                ui_icon(x - sz / 2, y - sz / 2, sz, ICON_STAR, ((u32)(0xD0 - k * 22) << 24) | (EXT & 0xFFFFFF));
            }
            int x = ease(f, FLY_LEN, sx, tx), y = ease(f, FLY_LEN, sy, ty) + (f * (FLY_LEN - f)) / 60;
            draw_star(x, y, 26 + ((f / 2) & 1) * 4, 0xFF, EXT);
        } else if (f < FLY_LEN + 70) {
            int k = f - FLY_LEN;
            u32 fa = k < 50 ? 0xFF : (u32)(0xFF - (k - 50) * 12);
            if (give_in) {                                        // llega a mi medidor: destello azul y aro
                if (k < 24) {
                    u32 a = (u32)(0xD0 - k * 8);
                    ui_grad(OD_X - 96, OD_Y - 9, 192, 16, (a << 24) | 0xFFFFFF, (a << 24) | (EXT & 0xFFFFFF));
                    int r = 12 + k * 4;
                    ui_icon(OD_X - r, OD_Y - r, r * 2, ICON_RIM, ((u32)(0xF0 - k * 9) << 24) | (EXT & 0xFFFFFF));
                }
                mini_snprintf(b, sizeof(b), "+%d%% ÉXTASIS DE %s", give_pct, role == ROLE_HOST ? "P2" : "P1");
            } else mini_snprintf(b, sizeof(b), "%d%% ÉXTASIS PARA %s", give_pct, role == ROLE_HOST ? "P2" : "P1");
            int w = ui_text_w(b) + 28, y = 170 - (k < 10 ? k : 10);
            int x = psd < 0 ? 4 : 480 - 4 - w;                    // en la esquina del compañero, encima de su etiqueta
            ui_rect(x - 1, y - 1, w + 2, 22, amul(EXT, fa));
            ui_grad(x, y, w, 20, amul(0xF0503818, fa), amul(0xF0201008, fa));
            ui_icon(x + 4, y + 2, 16, ICON_STAR, amul(0xFFFFFFFF, fa));
            ui_text(x + 24, y + 3, amul(0xFFFFFFFF, fa), b);
        } else give_fx = -1;
    }
}

// ---- ecos: un destello en mi pista con cada acierto del compañero ----
static void draw_echo(void) {
    if (echo_frames <= 0) return;
    echo_frames--;
    u32 a = (u32)echo_frames * 9;
    u32 c = ic[echo_trk & 3];
    ui_grad(150, 190, 180, 24, c, (a << 24) | c);
    ui_rect(150, 214, 180, 2, (a << 24) | 0xFFFFFF);
}

static void draw_play_hud(u32 g) {
    draw_echo();
    cx_draw(g);
    if (duel_anim >= 0) { draw_duel_result(); if (++duel_anim >= DUEL_LEN) duel_anim = -1; }
    // duelo en curso: los dos porcentajes en directo
    if (duel_mode && solo_trk >= 0) {
        int t = (int)R32(g + 0x6D0); if (t < 1) t = 1;
        int pt = (int)peer.solo_total; if (pt < 1) pt = 1;
        char b[64];
        mini_snprintf(b, sizeof(b), "DUELO · TÚ %d%%   %s %d%%", (int)R32(g + 0x6C8) * 100 / t, peer_name(),
                      peer_valid && peer.duel_id == duel_id ? (int)peer.solo_hits * 100 / pt : 0);
        int w = ui_text_w(b) + 20;
        ui_rect(240 - w / 2 - 1, 5, w + 2, 22, 0xFF2020E0);
        ui_grad(240 - w / 2, 6, w, 20, 0xF0201040, 0xF0100820);
        ui_textc(240, 8, 0xFFFFFFFF, b);
    }
    // cartel fijo en la consola que NO toca el solo
    else if (solo_trk >= 0 && !(my_mask & (1 << solo_trk))) {
        char b[64];
        mini_snprintf(b, sizeof(b), "%s EN SOLO · %s", role == ROLE_HOST ? "INVITADO" : "ANFITRIÓN", instr_name[solo_trk]);
        int w = ui_text_w(b) + 20;
        ui_rect(240 - w / 2 - 1, 5, w + 2, 22, 0xFF30B8FF);
        ui_grad(240 - w / 2, 6, w, 20, 0xF0503010, 0xF0201008);
        ui_textc(240, 8, 0xFFFFFFFF, b);
    }
    if (dbl_on) {
        dbl_frames++;
        // borde rojo que late
        int a = 0x50 + ((dbl_frames * 6) & 0x3F);
        if ((dbl_frames / 11) & 1) a = 0x8F - ((dbl_frames * 6) & 0x3F);
        u32 c = ((u32)a << 24) | 0x1010D0;
        ui_rect(0, 0, 480, 4, c); ui_rect(0, 268, 480, 4, c);
        ui_rect(0, 4, 4, 264, c); ui_rect(476, 4, 4, 264, c);
        // caja del multiplicador del juego (abajo, a la derecha del icono) en rojo con x20
        draw_mult_tab("20", 0x2828FF);                               // rojo
    }
    // estrellas de diamante: son las doradas del propio juego con otra paleta (aquí no se dibuja nada)
    if (!versus && diamonds_reached(GAME_SCORE(g))) {
        if (dia_frames < 0) { dia_frames = 0; set_toast("¡¡ESTRELLAS DE DIAMANTE!!"); logf("mp: estrellas de diamante (%u)", GAME_SCORE(g)); }
        dia_native(dia_frames++);
    } else { if (dia_frames >= 0) dia_restore(); dia_frames = -1; }
    draw_peer_tag(g);
    draw_help(g);
}

// ======================= RESUMEN, MARCADOR DE LA NOCHE Y TURNOS =======================

static int acc_pct(u32 hits, u32 notes) { if (!notes) return 0; u32 p = hits * 100 / notes; return p > 100 ? 100 : (int)p; }

static void night_line(char *b, int n) {
    if (!night_songs) { b[0] = 0; return; }
    if (!night_vs) {                                              // solo COOP: lo que lleváis entre los dos
        char t[16]; fmt_pts(t, sizeof(t), night_pts[0] + night_pts[1]);
        mini_snprintf(b, n, "NOCHE · %d %s · %s puntos", night_songs, night_songs == 1 ? "canción" : "canciones", t);
        return;
    }
    mini_snprintf(b, n, "NOCHE · %d %s · VERSUS: TÚ %d - %d %s", night_songs, night_songs == 1 ? "canción" : "canciones",
                  night_mvp[0], night_mvp[1], role == ROLE_HOST ? "INVITADO" : "ANFITRIÓN");
}

static int song_winner(void) {   // 0 = yo, 1 = compañero, -1 = empate
    u32 a = own_score, b = peer.score;
    if (versus && i_failed != (peer.failed != 0)) return i_failed ? 1 : 0;   // quien cae, pierde
    if (a != b) return a > b ? 0 : 1;
    int pa = acc_pct(st_hits, st_notes), pb = acc_pct(peer.st_hits, peer.st_notes);
    return pa > pb ? 0 : pb > pa ? 1 : -1;
}

// VERSUS: yo he acabado (he caído) y el compañero sigue tocando: no se puede salir del resumen hasta que termine
static int peer_still(void) { return versus && peer_valid && peer.start_rev == start_rev && peer.phase >= PH_HOLD && peer.phase <= PH_PAUSE; }

// VERSUS: final animado (telón, quién gana y por qué) cuando ya se sabe el resultado; luego el telón se abre sobre el resumen
#define FIN_SKIP 60                                 // desde aquí se puede saltar con un botón
#define FIN_HOLD 220                                // empieza a abrirse el telón
#define FIN_END  (FIN_HOLD + 24)
static int fin_ready(void) { return versus && peer_valid && end_ok && peer.st_final && peer.start_rev == start_rev && !peer_still(); }

static void end_tick(u32 pressed) {
    if (!night_done && end_ok && peer_valid && peer.st_final && peer.start_rev == start_rev) {
        night_done = 1; night_songs++;
        night_pts[0] += own_score; night_pts[1] += peer.score;
        int w = song_winner();
        if (versus) { night_vs++; if (w >= 0) night_mvp[w]++; }
        logf("mp: noche %d canciones, mvp %d-%d (yo %u, companero %u)", night_songs, night_mvp[0], night_mvp[1], own_score, peer.score);
    }
    if (summary_on && fin_ready() && fin_f < FIN_END) {          // el final manda: un botón lo adelanta, no cierra el resumen
        if (fin_f >= FIN_SKIP && fin_f < FIN_HOLD && (pressed & SUM_BTNS)) fin_f = FIN_HOLD;
        return;
    }
    if (summary_on && peer_valid && !peer_still() && sum_f > 45 && (pressed & SUM_BTNS)) { summary_on = 0; sum_rel = 1; }
}

// ---- estadísticas ampliadas: muestreo durante la canción ----
static void st_tick(u32 g) {
    if (!g) return;
    {   // estrellas del equipo (los umbrales se pierden al acabar la canción)
        u32 so = song_ptr();
        if (so && !star_tg[4]) {
            for (int i = 0; i < 6; i++) star_tg[i] = R32(so + SONG_STARS + 4 * i);
            if (R32(so + 0x2F4) != 3 || star_tg[5] > 100000000) star_tg[5] = 0;      // doradas: solo en experto
        }
        if (dia_frames >= 0) star_dia = 1;
        if (!versus && star_tg[5] && !dia_nc && frame % 30 == 0) dia_prepare();      // la estrella del juego, lista para el resumen
    }
    int pv = peer_valid && peer.start_rev == start_rev;
    u32 sk = GAME_STREAK(g);
    if (sk > st_best[0] && sk < 100000) st_best[0] = sk;
    if (pv && peer.streak > st_best[1]) st_best[1] = peer.streak;
    int e0 = GAME_EXT_ON(g) != 0, e1 = pv && peer.ext_on;
    if (e0 && !st_ext_prev[0]) st_ext_uses[0]++;
    if (e1 && !st_ext_prev[1]) st_ext_uses[1]++;
    st_ext_prev[0] = e0; st_ext_prev[1] = e1;
    s32 t = (s32)GAME_TIME_MS(g);
    if (t <= 0) return;
    gr_end_ms = t;
    { int sm = pa_ok ? pa_song_samples() : 0; sum_secs = sm > 0 ? sm / 44100 : t / 1000; }
    // muestra i = puntos al llegar a (i+1)·gr_step ms; si se llena, junto de dos en dos y doblo el paso
    while (t >= (gr_n + 1) * gr_step) {
        if (gr_n == GR_MAX) {
            for (int i = 0; i < GR_MAX / 2; i++) { gr_me[i] = gr_me[2 * i + 1]; gr_pe[i] = gr_pe[2 * i + 1]; }
            gr_n = GR_MAX / 2; gr_step *= 2;
            continue;
        }
        gr_me[gr_n] = own_score;
        gr_pe[gr_n] = pv ? peer.score : (gr_n ? gr_pe[gr_n - 1] : 0);
        gr_n++;
    }
}

// ---- resumen a pantalla completa, estilo nativo Rock Band Unplugged ----
static void rock_banner(int x, int y, int w, int h, u32 ctop, u32 cbot, u32 edge) {
    ui_rect(x - 1, y - 1, w + 2, h + 2, edge);
    ui_grad(x, y, w, h, ctop, cbot);
    ui_rect(x, y, w, 1, 0x48FFFFFF);
}
static void rock_bg(void) {
    ui_grad(0, 0, 480, 145, 0xFF100905, 0xFF281B0B);
    ui_grad(0, 145, 480, 127, 0xFF281B0B, 0xFF0B0704);
    rbu_damask(0, 0, 480, 250);
    static const u32 beam[4] = {0x22987A2A, 0x1E30C4D8, 0x1E30C4D8, 0x22987A2A};
    for (int i = 0; i < 4; i++) {
        int ox = 50 + i * 127;
        float a = 0.40f * fsin((float)frame * 0.016f + (float)i * 1.9f);
        int bx = ox + (int)(260.0f * a);
        ui_quad(ox - 4, -6, bx - 56, 250, bx + 56, 250, ox + 4, -6, beam[i], beam[i] & 0x00FFFFFF);
    }
}
static int fmt_pts(char *b, int n, u32 v) {         // 123456 → «123.456»
    char t[16]; int k = 0, o = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 15);
    for (int i = k - 1; i >= 0 && o < n - 2; i--) { b[o++] = t[i]; if (i && i % 3 == 0) b[o++] = '.'; }
    b[o] = 0; return o;
}

#define SUM_GX0 22
#define SUM_GX1 458
#define SUM_GY0 130
#define SUM_GY1 172
static void draw_summary_coop(void);
static float ease_out(float t) { if (t <= 0) return 0; if (t >= 1) return 1; t = 1 - t; return 1 - t * t * t; }
static float ease_back(float t) { if (t <= 0) return 0; if (t >= 1) return 1; t -= 1; return 1 + 2.7f * t * t * t + 1.7f * t * t; }   // se pasa un poco y vuelve
// Sin destellos (fotosensibilidad): la fuerza la ponen el movimiento, el rebote y la onda.
static void draw_finale(int f) {
    int win = song_winner(), host = role == ROLE_HOST, me = win == 0;
    const char *pn = host ? "P2" : "P1";
    int surv = i_failed != (peer.failed != 0), out = f - FIN_HOLD;
    char b[96], n1[16];
    // ---- telón: dos paneles inclinados que se cierran y al final se abren ----
    int d = out >= 0 ? (int)(330.0f * ((float)out / 24.0f) * ((float)out / 24.0f)) : (int)(330.0f * (1.0f - ease_out((float)f / 18.0f)));
    u32 top = win < 0 ? 0xFF502848 : me ? 0xFF186028 : 0xFF6C3014, bot = win < 0 ? 0xFF180818 : me ? 0xFF041404 : 0xFF1C0804;
    u32 col = win < 0 ? C_TEXT : me ? C_YOU : C_MATE;
    ui_quad(-90 - d, 0, -90 - d, 272, 200 - d, 272, 280 - d, 0, top, bot);
    ui_quad(280 + d, 0, 200 + d, 272, 570 + d, 272, 570 + d, 0, top, bot);
    if (d > 0) {                                             // canto dorado mientras se mueve
        ui_quad(276 - d, 0, 196 - d, 272, 202 - d, 272, 282 - d, 0, C_GOLD, C_GOLD);
        ui_quad(278 + d, 0, 198 + d, 272, 204 + d, 272, 284 + d, 0, C_GOLD, C_GOLD);
    }
    // ---- rayos que giran despacio detrás del título ----
    if (f > 16 && out < 0) {
        u32 a = (u32)(f < 46 ? (f - 16) * 2 : 60) << 24;
        ui_tris_begin();
        for (int i = 0; i < 12; i++) {
            float an = (float)i * 0.5235988f + (float)f * 0.006f;
            ui_tris_quad(240, 92, 240 + (int)(330.0f * fcos(an)), 92 + (int)(330.0f * fsin(an)),
                         240 + (int)(330.0f * fcos(an + 0.24f)), 92 + (int)(330.0f * fsin(an + 0.24f)), 240, 92,
                         a | (col & 0xFFFFFF), col & 0xFFFFFF);
        }
        ui_tris_end();
    }
    // ---- confeti si gano yo ----
    if (me && f > 28 && out < 0) {
        static const u32 cc[5] = {0xFF30C8FF, 0xFF50D850, 0xFFFFA040, 0xFF8060FF, 0xFFFFFFFF};
        ui_rects_begin();
        for (int i = 0; i < 44; i++) {
            u32 h = (u32)(i + 3) * 2654435761u;
            int y = (f - 28) * (int)(2 + (h >> 28) % 3) - (int)((h >> 12) % 200);
            if (y < -6 || y > 272) continue;
            ui_rects_add((int)(h % 470) + (int)(8.0f * fsin((float)(f + i * 9) * 0.07f)), y, 3 + (i & 1) * 2, 5 - (i & 1) * 2, cc[i % 5]);
        }
        ui_rects_end();
    }
    // ---- onda del golpe ----
    if (f >= 27 && f < 57) {
        int k = f - 27, r0 = 20 + k * 11;
        u32 a = (u32)(150 - k * 5) << 24;
        ui_ring(240, 92, r0, r0 + 14, 40, 0x00FFFFFF, a | 0xFFFFFF);
    }
    // ---- quién gana: cae desde muy grande, rebota y sacude ----
    if (f > 14) {
        const char *t = b;
        if (win < 0) t = "¡EMPATE!"; else if (me) t = "¡GANASTE!"; else mini_snprintf(b, sizeof(b), "¡GANÓ %s!", pn);
        int num = (int)(64.0f * (4.2f - 2.4f * ease_back((float)(f - 14) / 16.0f))), A = f < 22 ? (f - 14) * 32 : 255;
        int sy = f >= 27 && f < 41 ? (int)((float)(41 - f) * 0.5f * fsin((float)(f - 27) * 1.3f)) : 0, y = 92 + sy;
        if (out >= 0) { num -= num * out / 48; y -= out * out / 4; }      // sale hacia arriba, a su sitio en el resumen
        if (A > 255) A = 255;
        ttc(240, y - 16 * num / 64, win < 0 ? T_CHROME : me ? T_GOLD : T_BLUE, (u32)A << 24 | 0xFFFFFF, t, num, 64);
        if (win >= 0 && f > 30 && out < 0) {
            int c = (int)(40.0f * ease_back((float)(f - 30) / 14.0f)); if (c > 0) ui_icon(240 - c / 2, 38 - c / 2, c, ICON_CROWN, C_GOLD);
        }
    }
    // ---- por qué: placa que entra deslizándose ----
    if (f > 38) {
        const char *t = win < 0 ? "NI UN PUNTO DE DIFERENCIA" : surv ? (me ? (host ? "P2 PALMÓ" : "P1 PALMÓ") : "HAS PALMADO") : own_score != peer.score ? "POR PUNTOS" : "POR PRECISIÓN";
        int num = 60, w = ui_title_w(t, num, 64) + 60, x = 240 - w / 2 - (int)(420.0f * (1.0f - ease_out((float)(f - 38) / 16.0f)));
        if (out >= 0) x += out * out;
        rock_banner(x, 128, w, 36, surv ? 0xFF2424E8 : 0xFF20A0E8, surv ? 0xFF0A0880 : 0xFF0A4880, C_GOLD);
        tt(x + 30, tty(128, 36, num, 64), T_WHITE, 0xFFFFFFFF, t, num, 64);
    }
    // ---- los puntos de los dos, contando, y la explicación ----
    if (f > 56 && out < 0) {
        int k = f - 56, A = k < 16 ? k * 16 : 255, up = k < 16 ? (16 - k) : 0;
        float e = ease_out((float)k / 40.0f);
        for (int p = 0; p < 2; p++) {
            int x = 40 + p * 206, y = 178 + up, fell = p ? peer.failed != 0 : i_failed;
            u32 sc = p ? peer.score : own_score;
            ui_rect(x, y, 194, 34, amul(0xB0000000, (u32)A)); ui_rect(x, y, 4, 34, amul(p ? C_MATE : C_YOU, (u32)A));
            ui_text(x + 12, y + 2, amul(p ? C_MATE : C_YOU, (u32)A), p ? pn : "TÚ");
            if (fell) ui_text(x + 12, y + 16, amul(0xFF6070FF, (u32)A), "CAÍDO");
            fmt_pts(b, sizeof(b), k >= 40 ? sc : (u32)((float)sc * e));
            ui_title(x + 184 - ui_title_w(b, 44, 64), tty(y, 34, 44, 64), win == p ? T_GOLD : T_CHROME, (u32)A << 24 | 0xFFFFFF, b, 44, 64);
        }
        if (k > 24) {
            int A2 = k < 40 ? (k - 24) * 16 : 255;
            fmt_pts(n1, sizeof(n1), own_score > peer.score ? own_score - peer.score : peer.score - own_score);
            if (win < 0) mini_snprintf(b, sizeof(b), "Mismos puntos y mismo acierto");
            else if (surv) mini_snprintf(b, sizeof(b), "Quien cae, pierde: aquí no cuentan los puntos");
            else if (own_score == peer.score) mini_snprintf(b, sizeof(b), "Mismos puntos: decide el acierto");
            else mini_snprintf(b, sizeof(b), i_failed ? "Caísteis los dos: %s puntos de diferencia" : "%s puntos de diferencia", n1);
            ui_textc(240, 222, amul(C_TEXT, (u32)A2), b);
        }
        if (f >= FIN_SKIP + 20) { const char *c = "× Seguir"; ui_text(468 - ui_text_w(c), 250, C_DIM, c); }
    }
}
static void draw_summary_vs(void);
static void draw_summary(void) {
    if (!summary_on || !peer_valid) return;
    if (!versus) { draw_summary_coop(); return; }
    int fin = fin_ready() && fin_f < FIN_END;
    if (fin && fin_f == FIN_HOLD) sum_f = 0;                 // las tarjetas entran mientras se abre el telón
    if (!fin || fin_f < 18 || fin_f >= FIN_HOLD) draw_summary_vs();   // con el telón cerrado no se ve
    if (fin) draw_finale(fin_f++);
}
static void draw_summary_card(int x, int y, int w, int h, u32 edge) {
    ui_rect(x, y, w, h, 0xEB070A0Du);
    if (g_rt[RT_BANNER_PAT].pix) rbu_tile(RT_BANNER_PAT, x, y, w, h, 64, 64, 0x2C544C3Cu);
    else if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, x, y, w, h, 64, 32, 0x28544C3Cu);
    ui_grad(x, y, w, 10, 0x68000000u, 0x00000000u);
    ui_rect(x, y, w, 2, edge);
    ui_rect(x, y + h - 1, w, 1, 0x90808890u);
    ui_rect(x, y, 1, h, 0x70808890u);
    ui_rect(x + w - 1, y, 1, h, 0x70808890u);
}

static void draw_summary_vs(void) {
    int f = sum_f++;
    int pf = peer.st_final && peer.start_rev == start_rev;
    int host = role == ROLE_HOST;
    const char *pn = host ? "P2" : "P1";
    char b[96], sub[128];
    rbu_draw_screen_bg();
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 48, 480, 224, 64, 32, 0x16585040u);
    int win = pf ? song_winner() : -2;
    const char *title = win == -2 ? "RESULTADOS" : win < 0 ? "¡EMPATE!" : win == 0 ? "¡GANASTE!" : host ? "¡GANÓ P2!" : "¡GANÓ P1!";
    if (i_failed) title = peer.failed ? "¡HABÉIS CAÍDO!" : "¡HAS CAÍDO!";
    const char *st = song_text_by_hash(song_hash, 0);
    if (!st || !st[0]) st = song_name;
    const char *md = game_mode == MODE_SURVIVAL ? "SUPERVIVENCIA" : game_mode == MODE_WARMUP ? "CALENTAMIENTO" : chaos_level ? "CAOS" : "VERSUS";
    mini_snprintf(sub, sizeof(sub), "%s  -  %s  -  %s", st, diff_name[difficulty & 3], md);
    rbu_draw_header(title, sub);
    // ---- tarjetas de los dos jugadores ----
    for (int p = 0; p < 2; p++) {
        int x = 12 + p * 234, y = 65, w = 222, h = 46;
        int slide = f < 16 ? (16 - f) * 14 : 0;
        x += p ? slide : -slide;
        int mvp = win == p;
        u32 pc = p ? C_MATE : C_YOU;
        u32 edge = mvp ? mixc(C_GOLD, 0xFFFFFFFFu, wave8(60, 0)) : pc;
        draw_summary_card(x, y, w, h, edge);
        int nx = x + 10;
        if (g_ol_mode && draw_flag(x + 10, y + 8, 15, 10, p ? g_ol_peer_cc : g_ol_my_cc)) nx = x + 30;
        rbu_ftext_sh(RF_LARGE, nx, y + 3, pc, p ? pn : "TÚ", 20, 31);
        int nw = rbu_fw(RF_LARGE, p ? pn : "TÚ", 20, 31);
        u32 hits = p ? peer.st_hits : st_hits, notes = p ? peer.st_notes : st_notes;
        mini_snprintf(b, sizeof(b), "%d%% acierto", acc_pct(hits, notes));
        rbu_ftext_sh(RF_LIST, x + 10, y + 26, p && !pf ? 0xFF808890u : C_DIM, b, 13, 16);
        u32 sc = p ? peer.score : own_score;
        if (f < 50) sc = (u32)((unsigned long long)sc * (u32)f / 50u);
        fmt_pts(b, sizeof(b), sc);
        int sw = rbu_fw(RF_LARGE, b, 22, 31);
        rbu_ftext_sh(RF_LARGE, x + w - 10 - sw, y + 12, mvp ? C_GOLD : 0xFFEAECEEu, b, 22, 31);
        if (mvp) {
            int cs = (f / 10) & 1 ? 20 : 18;
            ui_icon(nx + 6 + nw, y + 4 - (cs - 18) / 2, cs, ICON_CROWN, C_GOLD);
        }
    }
    if (f >= 16) for (int p = 0; p < 2; p++) {
        int x = 12 + p * 234 + 216;
        for (int k = 0; k < 2; k++) {
            if (k ? !(p ? peer.failed != 0 : i_failed) : win != p) continue;
            const char *t = k ? "CAÍDO" : "GANADOR";
            int w = rbu_fw(RF_LIST, t, 11, 16) + 10; x -= w;
            ui_rect(x, 60, w, 12, k ? C_WARN : C_GOLD);
            rbu_ftext(RF_LIST, x + 5, 59, k ? 0xFFFFFFFFu : 0xFF0A0C0Eu, t, 11, 16);
            x -= 4;
        }
    }
    // ---- la carrera: puntos de los dos a lo largo de la canción ----
    draw_summary_card(12, 115, 456, 63, 0x9098A4AEu);
    for (int i = 1; i < 4; i++) ui_rect(SUM_GX0, 132 + 42 * i / 4, SUM_GX1 - SUM_GX0, 1, 0x20FFFFFFu);
    rbu_ftext_sh(RF_LIST, 18, 116, C_GOLD, "LA CARRERA", 13, 16);
    {
        int n = gr_n + 2;
        short xs[GR_MAX + 2], ym[GR_MAX + 2], yp[GR_MAX + 2], yt[GR_MAX + 2], yb[GR_MAX + 2], base[GR_MAX + 2];
        u32 vm[GR_MAX + 2], vp[GR_MAX + 2];
        s32 T = gr_end_ms > gr_n * gr_step ? gr_end_ms : gr_n * gr_step; if (T <= 0) T = 1;
        vm[0] = vp[0] = 0;
        for (int i = 0; i < gr_n; i++) { vm[i + 1] = gr_me[i]; vp[i + 1] = gr_pe[i]; }
        vm[n - 1] = own_score; vp[n - 1] = peer.score;
        u32 mx = 1;
        for (int i = 0; i < n; i++) { if (vm[i] > mx) mx = vm[i]; if (vp[i] > mx) mx = vp[i]; }
        int changes = 0, lead = 0;
        for (int i = 0; i < n; i++) {
            s32 tm = i == 0 ? 0 : i == n - 1 ? T : i * gr_step;
            xs[i] = (short)(SUM_GX0 + (int)((long long)(SUM_GX1 - SUM_GX0) * tm / T));
            ym[i] = (short)(174 - (int)((unsigned long long)42u * vm[i] / mx));
            yp[i] = (short)(174 - (int)((unsigned long long)42u * vp[i] / mx));
            base[i] = 174;
            int l = vm[i] > vp[i] ? 1 : vp[i] > vm[i] ? -1 : 0;
            if (l && lead && l != lead) changes++;
            if (l) lead = l;
        }
        int k = f < 15 ? 1 : 1 + (f - 15) * (n - 1) / 45; if (k > n) k = n;
        if (k >= 2) {
            for (int p = 1; p >= 0; p--) {
                short *yy = p ? yp : ym; u32 c = p ? C_MATE : C_YOU;
                ui_band(xs, yy, base, k, (c & 0x00FFFFFFu) | 0x48000000u, c & 0x00FFFFFFu);
                for (int i = 0; i < k; i++) { yt[i] = (short)(yy[i] - 1); yb[i] = (short)(yy[i] + 2); }
                ui_band(xs, yt, yb, k, c, c);
            }
            for (int p = 1; p >= 0; p--) {
                short *yy = p ? yp : ym; u32 c = p ? C_MATE : C_YOU;
                ui_circle(xs[k - 1], yy[k - 1], 3, 0xFFFFFFFFu); ui_circle(xs[k - 1], yy[k - 1], 2, c);
            }
        }
        int sec = sum_secs;
        mini_snprintf(b, sizeof(b), "%d:%02d · %d cambio%s de líder", sec / 60, sec % 60, changes, changes == 1 ? "" : "s");
        rbu_ftext_sh(RF_LIST, 462 - rbu_fw(RF_LIST, b, 13, 16), 116, C_DIM, b, 13, 16);
    }
    // ---- duelo de cifras ----
    {
        static const char *lab[8] = {"FRASES", "RACHA MÁX.", "ÉXTASIS USADOS", "", "NOTAS", "DUELOS GANADOS", "", ""};
        u32 v[8][2] = {
            {st_phrases, peer.st_phrases}, {st_best[0], st_best[1]}, {st_ext_uses[0], st_ext_uses[1]}, {0, 0}, {st_hits, peer.st_hits},
            {st_cx_wins, peer.st_cx_wins}, {0, 0}, {0, 0}};
        for (int r = 0; r < 8; r++) {
            int col = r / 4, row = r % 4;
            int x = 12 + col * 234, y = 183 + row * 15, w = 222;
            if (f < 28 + r * 3) continue;
            ui_rect(x, y, w, 14, row & 1 ? 0x4406080Au : 0x800B0E12u);
            if (!lab[r][0]) continue;
            char v1[16], v2[16];
            mini_snprintf(v1, 16, "%u", v[r][0]); mini_snprintf(v2, 16, "%u", v[r][1]);
            u32 c1 = v[r][0] > v[r][1] ? C_GOLD : 0xFFEAECEEu, c2 = v[r][1] > v[r][0] ? C_GOLD : 0xFFEAECEEu;
            if (!pf && r != 1 && r != 2) c2 = 0xFF788088u;
            rbu_ftext_sh(RF_LIST, x + 8, y - 1, c1, v1, 13, 16);
            rbu_ftextc(RF_LIST, x + w / 2, y - 1, C_DIM, lab[r], 13, 16);
            rbu_ftext_sh(RF_LIST, x + w - 8 - rbu_fw(RF_LIST, v2, 13, 16), y - 1, c2, v2, 13, 16);
            if (r == 5 && v[5][0] != v[5][1]) ui_icon(v[5][0] > v[5][1] ? x + 14 + rbu_fw(RF_LIST, v1, 13, 16) : x + w - 28 - rbu_fw(RF_LIST, v2, 13, 16), y, 13, ICON_CROWN, C_GOLD);
        }
    }
    night_line(b, sizeof(b));
    const char *fl = peer_still() ? (host ? "P2 sigue tocando..." : "P1 sigue tocando...")
                   : !pf ? "Esperando datos del compañero..."
                   : b[0] ? b : "";
    rbu_draw_helpbar(fl, "", (f > 45 && !peer_still()) ? "× CONTINUAR" : "");
}

// ---- resumen de COOP: un solo resultado (puntos y estrellas del equipo) y qué ha puesto cada uno ----
static void draw_summary_coop(void) {
    int f = sum_f++;
    int pf = peer.st_final && peer.start_rev == start_rev;
    int host = role == ROLE_HOST;
    const char *pn = host ? "P2" : "P1";
    char b[96], sub[128];
    u32 me = own_score, pe = peer.score, tot = me + pe;
    star_n = 0;
    while (star_n < 5 && star_tg[star_n] && tot >= star_tg[star_n]) star_n++;
    if (star_tg[5] && tot >= star_tg[5] / 100 * DIAMOND_PCT) star_dia = 1;
    if (star_dia && !i_failed && pf) dia_save(song_hash);
    int gold = dia_nc && (star_dia || (star_tg[5] && tot >= star_tg[5]));
    if (gold && star_dia) { if (f == 1) for (int i = 0; i < 5; i++) dia_palette(i, i * 80); dia_shine(f); }
    rbu_draw_screen_bg();
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 48, 480, 224, 64, 32, 0x16585040u);
    const char *title = i_failed ? "¡OS HAN ABUCHEADO!" : star_n >= 5 ? "¡MENUDO EQUIPO!" : star_n >= 3 ? "¡BIEN HECHO!" : "¡CANCIÓN SUPERADA!";
    const char *st = song_text_by_hash(song_hash, 0);
    if (!st || !st[0]) st = song_name;
    const char *md = game_mode == MODE_SURVIVAL ? "SUPERVIVENCIA" : game_mode == MODE_WARMUP ? "CALENTAMIENTO" : chaos_level ? "CAOS" : "COOP";
    mini_snprintf(sub, sizeof(sub), "%s  -  %s  -  %s", st, diff_name[difficulty & 3], md);
    rbu_draw_header(title, sub);
    // ---- el equipo: puntos y estrellas ----
    {
        int x = 12, y = 65, w = 456, h = 44;
        draw_summary_card(x, y, w, h, C_GOLD);
        rbu_ftext_sh(RF_LIST, x + 14, y + 3, C_DIM, "PUNTOS DEL EQUIPO", 13, 16);
        u32 sc = f < 50 ? (u32)((unsigned long long)tot * (u32)f / 50u) : tot;
        fmt_pts(b, sizeof(b), sc);
        rbu_ftext_sh(RF_LARGE, x + 14, y + 17, C_GOLD, b, 24, 31);
        for (int i = 0; i < 5; i++) {
            int sx = 288 + i * 34, on = i < star_n && f > 50 + i * 6, sz = on && f < 58 + i * 6 ? 34 : 26;
            if (on && gold) {
                int k = f - 104 - i * 4, d = star_dia && k >= 0;
                if (d && k < 22) sz = (int)(28.0f * (k < 6 ? 1.0f + 0.12f * k : 1.0f + 0.72f * (1.0f - ease_out((float)(k - 6) / 16.0f))));
                else if (sz == 26) sz = 28;
                dia_coin(sx + 14, y + 22, sz, i, d);
                continue;
            }
            u32 c = !on ? 0xFF383C40u : star_dia ? irid_col(f * 3 + i * 80) : C_GOLD;
            ui_icon(sx - sz / 2 + 14, y + 22 - sz / 2, sz, ICON_STAR, c);
        }
    }
    // ---- qué ha puesto cada uno ----
    int pm = tot ? (int)(((unsigned long long)me * 100u + tot / 2) / tot) : 50;
    {
        int x = 12, y = 113, w = 456, h = 22;
        int k = f < 20 ? 0 : f < 60 ? (f - 20) * 256 / 40 : 256;
        int cut = w / 2 + (w * pm / 100 - w / 2) * k / 256;
        ui_rect(x - 1, y - 1, w + 2, h + 2, 0xFF0A0D10u);
        ui_grad(x, y, cut, h, 0xFF58D058u, 0xFF186818u);
        ui_grad(x + cut, y, w - cut, h, 0xFFFFB050u, 0xFF804010u);
        ui_rect(x + cut - 1, y - 2, 3, h + 4, 0xFFFFFFFFu);
        char t[16];
        int lx = x + 8;
        if (g_ol_mode && cut > 76 && draw_flag(x + 6, y + 6, 15, 10, g_ol_my_cc)) lx = x + 26;
        fmt_pts(t, sizeof(t), me); mini_snprintf(b, sizeof(b), "TÚ %d%%", pm);
        if (cut > 56) rbu_ftext_sh(RF_LIST, lx, y + 3, 0xFFFFFFFFu, b, 13, 16);
        if (cut > 158) rbu_ftext_sh(RF_LIST, lx + 6 + rbu_fw(RF_LIST, b, 13, 16), y + 3, 0xD0FFFFFFu, t, 13, 16);
        int rx = x + w - 8;
        if (g_ol_mode && w - cut > 76 && draw_flag(x + w - 21, y + 6, 15, 10, g_ol_peer_cc)) rx = x + w - 26;
        fmt_pts(t, sizeof(t), pe); mini_snprintf(b, sizeof(b), "%d%% %s", 100 - pm, pn);
        int bw = rbu_fw(RF_LIST, b, 13, 16);
        if (w - cut > 56) rbu_ftext_sh(RF_LIST, rx - bw, y + 3, 0xFFFFFFFFu, b, 13, 16);
        if (w - cut > 158) rbu_ftext_sh(RF_LIST, rx - 6 - bw - rbu_fw(RF_LIST, t, 13, 16), y + 3, 0xD0FFFFFFu, t, 13, 16);
    }
    // ---- la canción, entre los dos ----
    draw_summary_card(12, 139, 456, 40, 0x80909CA6u);
    {
        int n = gr_n + 2;
        short xs[GR_MAX + 2], ym[GR_MAX + 2], yt[GR_MAX + 2], base[GR_MAX + 2];
        s32 T = gr_end_ms > gr_n * gr_step ? gr_end_ms : gr_n * gr_step; if (T <= 0) T = 1;
        u32 mx = tot ? tot : 1;
        for (int i = 0; i < gr_n; i++) if (gr_me[i] + gr_pe[i] > mx) mx = gr_me[i] + gr_pe[i];
        for (int i = 0; i < n; i++) {
            u32 vm = i == 0 ? 0 : i == n - 1 ? me : gr_me[i - 1], vp = i == 0 ? 0 : i == n - 1 ? pe : gr_pe[i - 1];
            s32 tm = i == 0 ? 0 : i == n - 1 ? T : i * gr_step;
            xs[i] = (short)(14 + (int)(452LL * tm / T));
            ym[i] = (short)(177 - (int)(34ull * vm / mx)); yt[i] = (short)(177 - (int)(34ull * (vm + vp) / mx)); base[i] = 177;
        }
        int k = f < 15 ? 1 : 1 + (f - 15) * (n - 1) / 45; if (k > n) k = n;
        if (k >= 2) { ui_band(xs, yt, ym, k, 0xE0FFA040u, 0xA0804010u); ui_band(xs, ym, base, k, 0xE050D850u, 0xA0186818u); }
        int sec = sum_secs;
        rbu_ftext_sh(RF_LIST, 18, 140, C_GOLD, "LA CANCIÓN, ENTRE LOS DOS", 13, 16);
        mini_snprintf(b, sizeof(b), "%d:%02d", sec / 60, sec % 60);
        rbu_ftext_sh(RF_LIST, 462 - rbu_fw(RF_LIST, b, 13, 16), 140, C_DIM, b, 13, 16);
    }
    // ---- cifras de cada uno ----
    {
        static const char *lab[8] = {"ACIERTO", "NOTAS", "FRASES", "RACHA MÁX.", "ÉXTASIS USADOS", "ÉXTASIS DADO", "RESCATES", "SOCORROS"};
        u32 v[8][2] = {
            {(u32)acc_pct(st_hits, st_notes), (u32)acc_pct(peer.st_hits, peer.st_notes)}, {st_hits, peer.st_hits}, {st_phrases, peer.st_phrases},
            {st_best[0], st_best[1]}, {st_ext_uses[0], st_ext_uses[1]}, {st_give[0], st_give[1]}, {st_resc[0], st_resc[1]}, {st_sos[0], st_sos[1]}};
        for (int r = 0; r < 8; r++) {
            int x = 12 + (r / 4) * 234, y = 183 + (r % 4) * 15, w = 222;
            if (f < 28 + r * 3) continue;
            ui_rect(x, y, w, 14, r & 1 ? 0x4406080Au : 0x800B0E12u);
            const char *u = r == 0 || r == 5 ? "%" : "";
            mini_snprintf(b, sizeof(b), "%u%s", v[r][0], u); rbu_ftext_sh(RF_LIST, x + 8, y - 1, C_YOU, b, 13, 16);
            rbu_ftextc(RF_LIST, x + w / 2, y - 1, C_DIM, lab[r], 13, 16);
            mini_snprintf(b, sizeof(b), "%u%s", v[r][1], u);
            rbu_ftext_sh(RF_LIST, x + w - 8 - rbu_fw(RF_LIST, b, 13, 16), y - 1, !pf && r < 3 ? 0xFF788088u : C_MATE, b, 13, 16);
        }
    }
    night_line(b, sizeof(b));
    rbu_draw_helpbar(!pf ? "Esperando datos del compañero..." : (b[0] ? b : ""), "", f > 45 ? "× CONTINUAR" : "");
}

static const char *song_name_at(u32 t, int i) {
    u32 s = R32(t + 0x3C + i * 0x114);
    return valid_ptr(s & ~3) ? (const char *)s : "?";
}
// Textos de la canción como los muestra el juego: objeto de textos = [tabla + 0x1D56C]; texto = [[obj + idioma·4] + índice·4]
// con índice < [obj + 0x94]; DAT_08b88f98 = idioma (así lo lee el propio juego, p. ej. game.c línea ~47413).
// Índices en la entrada: +0x10 título, +0x14 artista, +0x18 disco. Si no hay texto, el nombre corto.
static const char *song_text(u32 t, int i, int field) {
    u32 o = R32(t + 0x1D56C), lang = R32(0x08B88D18);
    if (valid_ptr(o) && lang < 16) {
        u32 arr = R32(o + lang * 4), idx = R32(t + 0x34 + i * 0x114 + 0x10 + field * 4);
        if (valid_ptr(arr) && idx < R32(o + 0x94) && idx < 4096) {
            u32 str = R32(arr + idx * 4);
            if (valid_ptr(str & ~3) && *(const char *)str) return (const char *)str;
        }
    }
    return field ? "" : song_name_at(t, i);
}
static const char *song_text_by_hash(u32 hash, int field) {
    u32 t = R32(SONGTAB_PTR);
    if (!valid_ptr(t)) return 0;
    int n = (int)R32(t + 0x30);
    for (int i = 0; i < n && i < 400; i++)
        if (R32(t + 0x34 + i * 0x114) == hash) return song_text(t, i, field);
    return 0;
}
// Nombre que manda el anfitrión (Pkt.song_name, 28 bytes): el título bonito si lo hay, recortado sin partir letras UTF-8.
static void set_song_name(u32 hash, const char *fallback) {
    const char *t = song_text_by_hash(hash, 0);
    if (!t) t = fallback;
    int k = 0;
    while (t[k] && k < (int)sizeof(song_name) - 1) k++;
    while (k > 0 && ((u8)t[k] & 0xC0) == 0x80) k--;          // no cortar a mitad de un carácter
    memcpy(song_name, t, k); song_name[k] = 0;
}
#define song_title(t, i)  song_text(t, i, 0)
#define song_artist(t, i) song_text(t, i, 1)
// Lecciones del tutorial (nombre corto «t01»…«t15»): no son canciones de partida rápida y cuelgan el juego si se cargan.
static int song_is_lesson(u32 t, int i) {
    const char *s = song_name_at(t, i);
    return s[0] == 't' && s[1] >= '0' && s[1] <= '9' && (!s[2] || (s[2] >= '0' && s[2] <= '9' && !s[3]));
}
static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int name_lt(const char *a, const char *b) {          // sin distinguir mayúsculas
    while (*a && lc((u8)*a) == lc((u8)*b)) { a++; b++; }
    return lc((u8)*a) < lc((u8)*b);
}

static void guest_picker(u32 pressed) {
    u32 t = R32(SONGTAB_PTR);
    int nt = valid_ptr(t) ? (int)R32(t + 0x30) : 0;
    if (nt > 400) nt = 400;
    if (nt != pk_nt) {    // lista sin lecciones, ordenada por título
        pk_nt = nt; pk_n = 0;
        for (int i = 0; i < nt; i++) {
            if (song_is_lesson(t, i)) continue;
            int j = pk_n++;
            while (j > 0 && name_lt(song_title(t, i), song_title(t, pk_order[j - 1]))) { pk_order[j] = pk_order[j - 1]; j--; }
            pk_order[j] = (u16)i;
        }
        if (pk_sel >= pk_n) pk_sel = 0;
    }
    int n = pk_n;
    if (peer.pick_nack != nack_seen) { nack_seen = peer.pick_nack; set_toast("Tu compañero no tiene esa canción"); pk_stage = 0; }
    if (pressed & PSP_CTRL_SELECT) { leave("salir"); return; }
    if (pk_stage == 0 && n > 0) {
        if (pressed & PSP_CTRL_UP) pk_sel = (pk_sel + n - 1) % n;
        if (pressed & PSP_CTRL_DOWN) pk_sel = (pk_sel + 1) % n;
        if (pressed & PSP_CTRL_LEFT) pk_sel = pk_sel >= 8 ? pk_sel - 8 : 0;
        if (pressed & PSP_CTRL_RIGHT) pk_sel = pk_sel + 8 < n ? pk_sel + 8 : n - 1;
        if (pressed & PSP_CTRL_CROSS) pk_stage = 1;
    } else if (pk_stage == 1) {
        if (pressed & PSP_CTRL_UP) pick_diff = (pick_diff + 3) & 3;
        if (pressed & PSP_CTRL_DOWN) pick_diff = (pick_diff + 1) & 3;
        if (pressed & PSP_CTRL_CIRCLE) pk_stage = 0;
        if (pressed & PSP_CTRL_CROSS) {
            pick_hash = R32(t + 0x34 + pk_order[pk_sel] * 0x114); pick_rev++; pk_stage = 2;
            logf("mp: propongo %08x dif=%d", pick_hash, pick_diff);
        }
    } else if (pk_stage == 2 && (pressed & PSP_CTRL_CIRCLE)) pk_stage = 0;
    // dibujo en estilo oficial QuickPlaySelect (dos paneles ornamentales + cabecera gótica + barra de ayuda)
    char b[96], cnt_s[24];
    rbu_draw_screen_bg();
    rbu_draw_header("SETLIST POR TURNOS", pk_stage == 0 ? "TE TOCA ELEGIR CANCIÓN" : "ELIGE LA DIFICULTAD");
    if (!n) {
        rbu_draw_popup_band(84, 104, "SETLIST POR TURNOS");
        rbu_ftextc(RF_MED, 240, 134, C_DIM, "Cargando la lista de canciones...", 7, 8);
        rbu_draw_helpbar("", "", "SELECT SALIR");
        return;
    }
    mini_snprintf(cnt_s, sizeof(cnt_s), "%d / %d", pk_sel + 1, n);
    rbu_draw_ornate_panel(24, 61, 134, 180, 0);
    rbu_draw_swirl_box(30, 79, 122, 22, cnt_s);
    {
        const char *ti = song_title(t, pk_order[pk_sel]), *ar = song_artist(t, pk_order[pk_sel]);
        rbu_ftext_sh(RF_LIST, 32, 114, 0xFF959595u, "Canción:", 7, 8);
        int nl = rbu_wrap_text(RF_LIST, 32, 126, 118, 12, 0xFFE8ECEEu, ti, 7, 8, 2);
        if (ar && ar[0]) {
            rbu_ftext_sh(RF_LIST, 32, 130 + nl * 12, 0xFF959595u, "Artista:", 7, 8);
            rbu_wrap_text(RF_LIST, 32, 142 + nl * 12, 118, 12, C_GOLD, ar, 7, 8, 2);
        }
        night_line(b, sizeof(b));
        if (b[0]) rbu_wrap_text(RF_LIST, 32, 198, 118, 12, C_OK, b, 13, 16, 3);
    }
    rbu_draw_ornate_panel(166, 61, 290, 180, 1);
    if (pk_stage == 0) {
        int first = pk_sel - 4; if (first > n - 9) first = n - 9; if (first < 0) first = 0;
        rbu_draw_scrollbar(446, 68, 164, first, 9, n);
        rbu_draw_catbar(170, 63, 272, 15, "CANCIONES", "◄► PÁGINA");
        for (int r = 0; r < 9 && first + r < n; r++) {
            int i = first + r, yy = 80 + r * 17;
            if (i == pk_sel) rbu_draw_highlight(170, yy, 272, 17);
            const char *ti = song_title(t, pk_order[i]);
            rbu_ftext_sh(RF_LIST, 178, yy, i == pk_sel ? 0xFFFFFFFFu : 0xFFD0D4D8u, ti, 1, 1);
        }
        rbu_draw_helpbar("SELECT SALIR", "◄► SALTAR", "× ELEGIR");
    } else {
        rbu_draw_catbar(170, 63, 272, 15, "DIFICULTAD", pk_stage == 2 ? "(ENVIADA)" : "");
        for (int d = 0; d < 4; d++) {
            int yy = 92 + d * 26;
            if (d == pick_diff && pk_stage == 1) rbu_draw_highlight(170, yy - 3, 272, 24);
            rbu_ftextc(RF_LARGE, 306, yy - 2, d == pick_diff ? 0xFFFFFFFFu : 0xFFB0B6BCu, diff_name[d], 19, 31);
        }
        if (pk_stage == 2) rbu_ftextc(RF_LIST, 306, 206, C_OK, "Enviada · esperando al anfitrión...", 1, 1);
        rbu_draw_helpbar(pk_stage == 1 ? "○ VOLVER" : "○ CAMBIAR", "", pk_stage == 1 ? "× CONFIRMAR" : "");
    }
}

// ---- canciones recibidas: quedárselas o borrarlas (siempre en el menú principal) ----
static const char *keep_label(Recv *r) { return r->had_own ? (r->keep ? "SUSTITUIR LA MÍA" : "DEJAR LA MÍA") : (r->keep ? "QUEDÁRMELA" : "BORRAR"); }
static void keep_tick(u32 pressed) {
    char b[96];
    g_block_input = 1; keep_t++;
    if (keep_stage == 0) {                       // llegar al menú principal
        if (top_is("MainMenu")) { if (!macro_busy()) { keep_stage = 1; keep_sel = 0; } }
        else if (!macro_busy() && top_is("QuickPlaySelect")) macro_run(mac_back_to_main);
        else if (keep_t > 1200 || ui_stack_has("HUD")) { phase = PH_OFF; g_block_input = 0; }
        return;
    }
    if (keep_stage == 3) {                       // aplicando (hilo de red)
        if (g_recv_apply) {
            rbu_draw_popup_band(84, 104, "CANCIONES RECIBIDAS");
            rbu_ftextc(RF_MED, 240, 136, 0xFFEAECEEu, "Guardando los cambios...", 7, 8);
            rbu_draw_helpbar("", "NO APAGUES LA CONSOLA", "");
            return;
        }
        for (int i = 0; i < g_recv_done_n; i++) customs_refresh(g_recv_done[i].folder);
        g_recv_done_n = 0;
        if (g_recv_fail) { keep_stage = 4; } else { phase = PH_OFF; g_block_input = 0; }
        return;
    }
    if (keep_stage == 4) {
        rbu_draw_popup_band(76, 120, "CANCIONES RECIBIDAS");
        rbu_ftextc(RF_LIST, 240, 124, C_WARN, "Alguna canción no se ha podido cambiar.", 1, 1);
        rbu_ftextc(RF_LIST, 240, 146, C_DIM, "No se ha perdido nada: se preguntará otra vez.", 1, 1);
        rbu_draw_helpbar("", "", "× VALE");
        if (pressed & PSP_CTRL_CROSS) { phase = PH_OFF; g_block_input = 0; keep_later = 1; }
        return;
    }
    int n = g_recv_n, repl = 0;
    if (n <= 0) { phase = PH_OFF; g_block_input = 0; return; }
    for (int i = 0; i < n; i++) if (g_recv[i].had_own && g_recv[i].keep) repl++;
    if (keep_stage == 2) {
        rbu_draw_popup_band(76, 124, "¿SUSTITUIR LA TUYA?");
        mini_snprintf(b, sizeof(b), repl == 1 ? "Tu versión de 1 canción se borrará" : "Tus versiones de %d canciones se borrarán", repl);
        rbu_ftextc(RF_LIST, 240, 124, C_WARN, b, 1, 1);
        rbu_ftextc(RF_LIST, 240, 144, C_WARN, "y no se podrá recuperar.", 1, 1);
        rbu_draw_helpbar("○ VOLVER", "", "× SÍ, SUSTITUIR");
        if (pressed & PSP_CTRL_CIRCLE) keep_stage = 1;
        else if (pressed & PSP_CTRL_CROSS) { keep_stage = 3; g_recv_apply = 1; }
        return;
    }
    if (pressed & PSP_CTRL_UP) keep_sel = (keep_sel + n) % (n + 1);
    if (pressed & PSP_CTRL_DOWN) keep_sel = (keep_sel + 1) % (n + 1);
    if (keep_sel < n && (pressed & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT | PSP_CTRL_CROSS))) g_recv[keep_sel].keep ^= 1;
    else if (keep_sel == n && (pressed & PSP_CTRL_CROSS)) {
        if (repl) keep_stage = 2; else { keep_stage = 3; g_recv_apply = 1; }
        return;
    }
    if (pressed & PSP_CTRL_START) keep_sel = n;
    rbu_draw_screen_bg();
    rbu_draw_header("CANCIONES RECIBIDAS", "¿CUÁLES QUIERES QUEDARTE?");
    rbu_draw_ornate_panel(28, 61, 424, 180, 1);
    int first = keep_sel - 2; if (first > n - 4) first = n - 4; if (first < 0) first = 0;
    if (n > 4) rbu_draw_scrollbar(442, 68, 164, first, 4, n);
    rbu_draw_catbar(32, 63, 404, 15, "CUSTOMS DE LA SESIÓN", "");
    for (int r = 0; r < 4 && first + r < n; r++) {
        Recv *q = &g_recv[first + r]; int y = 82 + r * 32;
        if (first + r == keep_sel) rbu_draw_highlight(32, y - 2, 404, 30);
        rbu_ftext_sh(RF_LIST, 42, y - 1, first + r == keep_sel ? 0xFFFFFFFFu : 0xFFE0E4E8u, q->title[0] ? q->title : q->folder, 1, 1);
        mini_snprintf(b, sizeof(b), "%s · %d MB%s", q->artist, (q->size + 524288) / 1048576, q->had_own ? " · Ya tenías otra" : "");
        rbu_ftext_sh(RF_LIST, 42, y + 13, first + r == keep_sel ? 0xFFE6EAEEu : C_DIM, b, 13, 16);
        u32 bc = q->keep ? (q->had_own ? 0xFF1A5898u : 0xFF1E7A2Cu) : 0xFF28245Cu;
        ui_rect(314, y + 4, 114, 18, bc);
        rbu_ftextc(RF_LIST, 371, y + 5, 0xFFFFFFFFu, keep_label(q), 13, 16);
    }
    int s = keep_sel == n;
    if (s) rbu_draw_highlight(32, 214, 404, 22);
    else rbu_draw_catbar(32, 214, 404, 22, "", "");
    rbu_ftextc(RF_LARGE, 234, 214, s ? C_CYAN : 0xFFFFFFFFu, "ACEPTAR", 19, 31);
    rbu_draw_helpbar("◄► / × CAMBIAR", BTN_START " IR A ACEPTAR", "▲▼ MOVER");
}

// ---- lógica por fotograma ----
// CONTROLES en la pausa. Devuelve 1 mientras esté abierta la pantalla del juego (nuestro panel no se dibuja).
static void do_cmd(int c, int is_sender);
static int pause_controls_tick(void) {
    if (pc_home && !macro_busy()) pc_home = 0;
    if (!pc_st) return 0;
    if (peer_valid && peer.cmd_rev != cmd_seen) {     // REANUDAR no vale (el otro lo anula al ver la marca); ABANDONAR sí
        cmd_seen = peer.cmd_rev;
        if (peer.cmd == CMD_ABANDON) pc_st = 3;
    }
    if (macro_busy()) return 1;
    if (pc_st == 1) {
        if (!ui_stack_has("Controls")) { logf("mp: no se ha abierto CONTROLES (%s)", ui_top_menu()); pc_st = 0; return 0; }
        pc_st = 2;
        rel_mask |= g_pad.buttons & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE);   // la × con la que se eligió la fila no confirma nada
        g_mask_buttons |= rel_mask;
        logf("mp: pausa, pantalla de controles");
    }
    if (top_is("PauseMenu")) {                        // ya ha salido (× o ○)
        int ab = pc_st == 3;
        pc_st = 0;
        logf("mp: pausa, fin de controles%s", ab ? " (abandona el companero)" : "");
        if (ab) { do_cmd(CMD_ABANDON, 0); return 1; }
        // el cursor del juego está en CONTROLES: se sube ya a REANUDAR (si no, esta consola reanudaría 0,6 s tarde) y
        // hasta que llegue nadie puede reanudar
        pc_home = 1; macro_run(mac_top);
        return 0;
    }
    if (pc_st == 2) { if (ui_stack_has("Controls")) g_block_input = 0; }
    else if (ui_stack_has("Controls") && frame % 30 == 0) g_inject_make = PSP_CTRL_CIRCLE;
    return 1;
}

static void do_cmd(int c, int is_sender) {
    if (c == CMD_RESUME && (phase == PH_PAUSE || phase == PH_HOLD)) {
        int extra = 0;
        if (peer_valid && peer.phase != PH_END && hold_ms > peer.song_ms) extra = (hold_ms - peer.song_ms) * 60 / 1000;   // voy adelantado: espero más
        if (is_sender && g_ol_mode) extra += (ol_one_way_ms() * 60 + 500) / 1000;   // compensar el vuelo de ida del CMD_RESUME
        if (extra > 600) extra = 600;
        resume_frames = (phase == PH_HOLD ? 120 : 30) + extra;
    } else if (c == CMD_ABANDON && (phase == PH_PAUSE || phase == PH_HOLD)) {
        macro_run(mac_abandon);
        turbo_set(0);
        phase = PH_END;
    }
}

static void dismiss_tutorial_popup(void) {
    // En ConfirmationPopup del juego, índice 0 = NO (abajo) e índice 1 = SÍ (arriba).
    int cur = ui_menu_sel();
    if (cur == 1) {
        static const Step m_dn[] = { {M_DELAY, 14}, {M_PRESS, PSP_CTRL_DOWN}, {M_DELAY, 10}, {M_PRESS, PSP_CTRL_CROSS}, {M_DELAY, 30}, {M_END} };
        macro_run(m_dn);
    } else {
        static const Step m_ok[] = { {M_DELAY, 14}, {M_PRESS, PSP_CTRL_CROSS}, {M_DELAY, 30}, {M_END} };
        macro_run(m_ok);
    }
    logf("mp: descartando popup de tutorial (cur=%d -> NO)", cur);
}

static void tick_load(void) {
    u32 g = game_ptr();
    switch (load_stage) {
    case 0:   // llegar a la pantalla de dificultad (el invitado entra por PARTIDA RÁPIDA → canción aleatoria)
        if (role == ROLE_HOST && !host_nav) { load_stage = 2; break; }
        if (macro_busy()) break;
        if (top_is("Difficulty")) { load_stage = 2; mac_timeout = 0; break; }
        if (top_is("ConfirmationPopup")) { dismiss_tutorial_popup(); break; }
        if (top_is("MainMenu")) { static const Step m[] = { {M_SEL, 0}, {M_PRESS, PSP_CTRL_CROSS}, {M_DELAY, 45}, {M_END} }; macro_run(m); }
        else if (top_is("QuickPlaySelect")) {
            if (ui_stack_has("Extras")) macro_run(mac_back_to_main);
            else { static const Step m[] = { {M_DELAY, 35}, {M_PRESS, PSP_CTRL_CROSS}, {M_DELAY, 45}, {M_END} }; macro_run(m); }
        }
        break;
    case 2: {  // confirmar la dificultad (espera breve si Difficulty acaba de abrirse en el invitado)
        static const Step conf[] = { {M_DELAY, 24}, {M_SEL, 0}, {M_PRESS, PSP_CTRL_CROSS}, {M_END} };
        static Step conf_rw[4];
        memcpy(conf_rw, conf, sizeof(conf));
        conf_rw[0].arg = (role == ROLE_HOST && !host_nav) ? 4 : 24;
        conf_rw[1].arg = difficulty;
        if (load_custom && role == ROLE_CLIENT) { int r = customs_refresh(load_folder); logf("mp: rbcustoms %s = %d", load_folder, r); }
        if (!song_short_name(song_hash)) {      // no la tengo (DLC que falta)
            logf("mp: no tengo la cancion %08x", song_hash);
            nosong = 1; phase = PH_END; my_mask = 0;
            set_toast("No tienes esta canción");
            macro_run(mac_back_to_main);
            break;
        }
        setlist_force(song_hash);
        macro_run(conf_rw);
        load_stage = 3; mac_timeout = 0;
        break;
    }
    case 3:   // esperar a que arranque la canción y pausarla enseguida
        if (macro_busy()) break;
        if (top_is("Difficulty") && ++mac_timeout > 60) { load_stage = 2; mac_timeout = 0; break; }
        apply_mode_flags();
        if (g && top_is("HUD") && R32(G_SONG_STARTED) && GAME_TIME_MS(g) > 1.0f) {
            if ((int)GAME_TRACK(g) != first_own_track() && !(my_mask & (1 << GAME_TRACK(g)))) bm_set_track(first_own_track());
            g_inject_make = PSP_CTRL_START;
            load_stage = 4; mac_timeout = 0;
        }
        break;
    case 4:
        if (top_is("PauseMenu") && g) {
            hold_ms = (s32)GAME_TIME_MS(g);
            loaded = 1; phase = PH_HOLD;
            logf("mp: cargada y en espera, t=%d ms", hold_ms);
        } else if (++mac_timeout > 90) load_stage = 3;
        break;
    }
}

static void tick_resume(void) {
    if (resume_frames < 0) return;
    if (resume_frames > 0) { resume_frames--; return; }
    if (!macro_busy() && top_is("PauseMenu")) macro_run(mac_resume);
    if (top_is("HUD")) {
        resume_frames = -1;
        phase = PH_PLAY;
        g_block_input = 0;
        logf("mp: en marcha (modo %d, sin fallo %d, puede fallar %d, cfg %x)", game_mode, nofail, can_fail(), R32(G_CFG));
    }
}

void mp_debug_poll(void) {
    g_dbg.phase = phase; g_dbg.role = role; g_dbg.my_mask = my_mask; g_dbg.host_mask = host_mask; g_dbg.frame = frame;
    g_dbg.net_state = g_net_state; g_dbg.net_peers = g_net_peers;
    g_dbg.n_sent = n_sent_ev; g_dbg.n_applied = n_applied_ev; g_dbg.n_dropped = n_dropped_ev;
    g_dbg.out_head = out_head; g_dbg.peer_ack = peer_ack; g_dbg.in_expect = in_expect; g_dbg.last_rx = last_rx;
    g_dbg.song_hash = song_hash;
    g_dbg.n_stalls = n_stalls;
    g_dbg.n_phrases_sent = n_phrases_sent; g_dbg.n_phrases_applied = n_phrases_applied;
    g_dbg.n_mult_ev = n_mult_ev; g_dbg.n_rel_passes = n_rel_passes; g_dbg.dbl = dbl_on; g_dbg.ext = my_ext_on; g_dbg.raw_dbl = raw_dbl; g_dbg.own_dbl = own_dbl;
    { u32 g = game_ptr(); g_dbg.mult100 = g ? (u32)(GAME_MULT(g) * 100) : 0;
      g_dbg.captured = 0; if (g) for (int t = 0; t < 4; t++) if (TRK_CLEAR_A(g, t)) g_dbg.captured |= 1 << t; }
    strncpy(g_dbg.top, ui_top_menu(), 31);
    g_dbg.versus = versus; g_dbg.own_score = own_score; g_dbg.peer_score = peer.score; g_dbg.failed = (u32)i_failed; g_dbg.ph_peer = peer.phase;
    u32 c = g_dbg.cmd;
    if (!c) return;
    g_dbg.cmd = 0;
    logf("dbg: cmd %d (%d %d %d %d)", c, g_dbg.arg[0], g_dbg.arg[1], g_dbg.arg[2], g_dbg.arg[3]);
    switch (c) {
    case 1: my_mask = g_dbg.arg[0]; phase = g_dbg.arg[0] ? PH_PLAY : PH_OFF; break;        // prueba local sin red
    case 2: { float ms; memcpy(&ms, &g_dbg.arg[4], 4); inject_event(g_dbg.arg[0], g_dbg.arg[1], g_dbg.arg[2], g_dbg.arg[3], ms); break; }
    case 3: bm_set_track(g_dbg.arg[0]); break;
    case 20: bm_request_track(g_dbg.arg[0]); break;                                        // pruebas: cambio de pista del jugador
    case 4: start_session(g_dbg.arg[0]); g_block_input = 1; break;                         // 1 anfitrión, 2 invitado
    case 5: g_inject_make = g_dbg.arg[0]; break;
    case 6: leave("dbg"); break;
    case 7: g_log_sync = g_dbg.arg[0]; break;
    case 8: g_audio_stall_ms = g_dbg.arg[0]; break;
    case 9: { u32 g = game_ptr(); if (g) { RF(g + 0x694) = g_dbg.arg[0] / 100.0f; GAME_FLAGS(g) |= 8; } break; }   // forzar éxtasis
    case 15: host_mask = (u8)g_dbg.arg[0] & 0x0F; break;                                   // pruebas: reparto
    case 14: game_mode = (u8)g_dbg.arg[0] % MODE_N; break;                                  // pruebas: modo
    case 13: duel_mode = (u8)g_dbg.arg[0]; break;                                           // pruebas: duelo de solos
    case 16: duel_my_pct = g_dbg.arg[0]; duel_peer_pct = g_dbg.arg[1]; duel_anim = 0; break;          // pruebas: panel del duelo
    case 17: chaos_level = (u8)g_dbg.arg[0] % CHAOS_N; break;                               // pruebas: nivel de caos
    case 18: if (role == ROLE_HOST && game_ptr()) {                                         // pruebas: efecto ya (tipo, objetivo)
                 s32 t = (s32)GAME_TIME_MS(game_ptr());
                 cx_close(game_ptr());
                 cx.id++; cx.type = (u8)(g_dbg.arg[0] % CX_N); cx.target = (u8)(g_dbg.arg[1] ? g_dbg.arg[1] : 3);
                 cx.start = t + ROULETTE_MS; cx.dur = g_dbg.arg[2] ? g_dbg.arg[2] : 10000; cx_next_at = cx.start + cx.dur + 60000;
                 cx.arg = cx.type == CX_DICE ? (u8)(((1 + rnd32() % 6) << 3) | (1 + rnd32() % 6)) : (u8)g_dbg.arg[3];
                 if (cx.type == CX_CURSE) curse_pending = 1;
             } break;
    case 19: turns = (u8)g_dbg.arg[0]; break;
    case 29: dbg_cam_on = g_dbg.arg[2]; dbg_cam_a = g_dbg.arg[0] / 1000.0f; dbg_cam_b = g_dbg.arg[1] / 1000.0f; break;   // pruebas: cámara a mano (a, b, on)                                               // pruebas: setlist por turnos
    case 30: g_x_drop = g_dbg.arg[0]; break;                                               // pruebas: perder 1 de cada N trozos al enviar
    case 31: if (g_x_busy) g_x_stop = 1; break;                                            // pruebas: cortar el envío
    case 12: g_dbg_force_song = (u32)g_dbg.arg[0]; break;
    case 22: { extern volatile int g_dbg_audio; g_dbg_audio = g_dbg.arg[0]; break; }   // pruebas: audio
    case 28: { u32 g = game_ptr(); if (g) { RF(g + 0x69C) = 1.0e9f; game_fail_check(); } break; }   // pruebas: fallar aquí
    case 23: nofail = (u8)g_dbg.arg[0]; break;                                             // pruebas: casilla SIN FALLO
    case 24: dbg_combo = PSP_CTRL_SELECT | PSP_CTRL_RIGHT; break;                           // pruebas: SELECT + ► (intercambio)
    case 25: dbg_combo = PSP_CTRL_SELECT | PSP_CTRL_DOWN; break;                            // pruebas: SELECT + ▼ (dar éxtasis)
    case 26: dbg_combo = PSP_CTRL_SELECT | PSP_CTRL_LEFT; break;                            // pruebas: SELECT + ◄ (a la de 3)
    case 27: dbg_combo = PSP_CTRL_SELECT | PSP_CTRL_UP; break;                              // pruebas: SELECT + ▲ (socorro)
    case 21: { extern volatile int g_ov_off; g_ov_off = g_dbg.arg[0]; break; }   // pruebas: overlay apagado
    case 32: versus = (u8)(g_dbg.arg[0] != 0); break;                                      // pruebas: COOP / VERSUS
    case 11: own_score += g_dbg.arg[0]; break;                                             // sumar puntos (pruebas)
    case 10: { u32 g = game_ptr(); if (g) GAME_MULT(g) = (float)g_dbg.arg[0]; break; }
    }
}

// Chivato de cuelgues: si en mitad de una canción el juego deja de presentar fotogramas más de 3 s, se apunta
// en el log el estado (el hilo de red tiene más prioridad que el del juego, así que sigue vivo).
volatile int g_wd_where;
void mp_watchdog(void) {
    static int last_frame, still, reported;
    if (frame != last_frame || !in_song_phase()) { last_frame = frame; still = 0; reported = 0; return; }
    if (++still < 30 || reported) return;
    reported = 1;
    u32 g = game_ptr();
    logf("WD: sin fotogramas %d s fase=%d donde=%x top=%s modo=%d mask=%x t=%d fl=%x trk=%d q=%d ev out=%d ack=%d in=%d",
         still / 10, phase, g_wd_where, ui_top_menu(), game_mode, my_mask, g ? (int)GAME_TIME_MS(g) : -1,
         g ? GAME_FLAGS(g) : 0, g ? (int)GAME_TRACK(g) : -1, g ? (int)R32(g + 0x738) : -1, out_head, peer_ack, in_expect);
}

#include "practice.inc"
#include "native_menu.inc"
#include "neon.inc"
#include "intro.inc"

// ---- Integración nativa del PauseMenu oficial del juego durante PH_PAUSE ----
// Sustituye en vivo las 7 filas del menú de pausa del juego por las 3 filas del multijugador
// (REANUDAR / CONTROLES / ABANDONAR usando los textos localizados oficiales del juego), oculta las 4 sobrantes
// y aplica el resaltado amarillo oficial (#FFE401) al cursor sin tapar EN PAUSA ni sus tentáculos.
static const char *const PM_NODES[7] = {
    "resume", "restart", "changeDifficulty",
    "controls", "audioSetting", "otherOptions", "quit"
};
static const u32 PM_ORIG_TXT[7] = { 0x291, 0x292, 0x298, 0x26C, 0x26D, 0x26E, 0x297 };
static const u32 PM_MP_TXT[3]   = { 0x291, 0x26C, 0x297 };   // REANUDAR, CONTROLES, ABANDONAR
static u32 pm_lbl[7];
static int pm_k;

static void pm_native_restore(u32 cur_pm) {
    if (!pm_menu) return;
    if (cur_pm == pm_menu) {
        for (int i = 0; i < 7; i++) {
            if (!pm_lbl[i]) continue;
            const char *orig = (const char *)nm_txt(PM_ORIG_TXT[i]);
            if (orig) nm_set(pm_lbl[i], orig);
            RF(pm_lbl[i] + 0x9C) = 1.0f;
        }
    }
    pm_menu = 0; pm_k = 0;
    for (int i = 0; i < 7; i++) pm_lbl[i] = 0;
}

static void pm_native_tick(void) {
    u32 pm = ui_menu_ptr("PauseMenu");
    if (pm_menu && pm != pm_menu) {
        pm_menu = 0; pm_k = 0;
        for (int i = 0; i < 7; i++) pm_lbl[i] = 0;
    }
    int active = (phase == PH_PAUSE && !pc_st && top_is("PauseMenu") && pm != 0);
    if (!active) {
        // Al entrar en CONTROLES, volver a jugar o salir a solitario restauramos los 7 textos originales.
        // En PH_END mientras mac_abandon camina a la fila 6 dejamos ocultas las filas sobrantes para evitar parpadeos.
        if (pm_menu && (phase == PH_OFF || phase == PH_PLAY || pc_st != 0)) pm_native_restore(pm);
        return;
    }
    if (pm != pm_menu) {
        pm_menu = pm; pm_k = 0;
        for (int i = 0; i < 7; i++) pm_lbl[i] = nm_label("PauseMenu", PM_NODES[i]);
    }
    int k = pm_k++;
    if (k == 0 || k == 1 || k == 5 || k == 15 || k == 30) {
        for (int i = 0; i < 3; i++) {
            const char *txt = (const char *)nm_txt(PM_MP_TXT[i]);
            if (pm_lbl[i] && txt) nm_set(pm_lbl[i], txt);
        }
        for (int i = 3; i < 7; i++) {
            if (pm_lbl[i]) nm_set(pm_lbl[i], "");
        }
    }
    int wait = peer_valid && (peer.flags & PF_CONTROLS);
    for (int i = 0; i < 3; i++) {
        u32 n = pm_lbl[i];
        if (!n) continue;
        int off = (i == 0 && wait);
        int sel = (resume_frames < 0 && i == cursor && !off);
        RF(n + 0x90) = sel ? 1.0f : off ? 0.44f : 0.839f;
        RF(n + 0x94) = sel ? 0.894f : off ? 0.46f : 0.839f;
        RF(n + 0x98) = sel ? 0.004f : off ? 0.49f : 0.839f;
        RF(n + 0x9C) = off ? 0.55f : 1.0f;
    }
    for (int i = 3; i < 7; i++) {
        if (pm_lbl[i]) RF(pm_lbl[i] + 0x9C) = 0.0f;
    }
}

void mp_frame(void) {
    frame++;
    mp_debug_poll();
    u32 pressed = g_pad.pressed;
    g_combo_ok = 0; g_mirror = 0; g_radio = 0;
    ui_begin();
    rbu_theme_sync();
    neon_frame();
    intro_frame();
    menu_native_tick();
    dia_list_tick();
    pr_text_tick(phase == PH_OFF && pa_ok);    // «PRÁCTICA» en la pantalla de canción fallada
    pm_native_tick();

    // red (señalización online + tráfico de partida)
    net_online_poll();
    if (role != ROLE_NONE && g_net_state == NET_READY) {
        static Pkt rx;
        static u16 last_tx_head;
        int len, guard = 0;
        while ((len = net_recv(&rx, sizeof(rx))) > 0 && guard++ < 16) handle_packet(&rx, len);
        if ((frame & 1) || out_head != last_tx_head) { last_tx_head = out_head; send_packet(); }
        if (peer_valid && now_ms() - last_rx > (g_ol_mode ? 12000u : 8000u)) {
            set_toast("Se ha perdido la conexión con tu compañero");
            leave("sin conexion");
        }
    }
    macro_tick();
    g_mask_buttons = 0;
    // Botones con los que se cerró una pantalla nuestra: el juego no los ve hasta que se sueltan
    // (si no, el ○ de «Volver» llegaba al menú principal como ATRÁS y volvía a la pantalla de título).
    rel_mask &= g_pad.buttons;
    g_mask_buttons |= rel_mask;
    int prev_ph = phase;
    nm_frame(pressed);                          // menú del multijugador = pantalla OPCIONES del juego
    if (phase != prev_ph) pressed = 0;          // la × que abrió PH_ONLINE / PH_LAN_MENU no debe activar su fila 0 en el mismo fotograma
    if (phase != PH_PLAY) { g_shake_x = g_shake_y = 0; g_cam_on = 0; }

    switch (phase) {
    case PH_KEEP:
        keep_tick(pressed);
        break;

    case PH_OFF:
        pr_frame(pressed);
        if (pr_state != PR_OFF || pr_ui) break;                      // modo práctica en marcha: nada más
        if (g_recv_n && !keep_later && top_is("MainMenu")) { phase = PH_KEEP; keep_stage = 0; keep_t = 0; g_block_input = 1; break; }
        if (restore_later && !ui_stack_has("HUD") && !ui_stack_has("PauseMenu")) { restore_mode_flags(); restore_later = 0; }
        if (top_is("MainMenu") && menu_native_ok()) {
            // Fila nativa «MULTIJUGADOR» (en lugar de la tienda): la × sobre ella es nuestra, el juego no la ve.
            if (ui_menu_sel() == MM_ROW_STORE) {
                g_mask_buttons |= PSP_CTRL_CROSS;
                if ((pressed & PSP_CTRL_CROSS) && !nm_on) nm_open();
            }
        } else if (top_is("MainMenu")) {
            int w = ui_text_w("SELECT  Multijugador") + 32;
            ui_grad(4, 232, w, 22, 0xE02020C8, 0xE0080860);
            ui_rect(4, 252, w, 2, C_GOLD);
            ui_icon(8, 234, 18, ICON_PAD, 0xFFFFFFFF);
            rb_text(30, 235, 0xFFFFFFFF, "SELECT  Multijugador");
            if (pressed & PSP_CTRL_SELECT) { phase = PH_MENU; cursor = 0; g_block_input = 1; }
        }
        break;

    case PH_MENU:
        if (pressed & PSP_CTRL_UP) cursor = (cursor + 2) % 3;
        if (pressed & PSP_CTRL_DOWN) cursor = (cursor + 1) % 3;
        if (pressed & PSP_CTRL_CIRCLE || ((pressed & PSP_CTRL_CROSS) && cursor == 2)) {
            phase = PH_OFF; g_block_input = 0; rel_mask = PSP_CTRL_CIRCLE | PSP_CTRL_CROSS; g_mask_buttons |= rel_mask; break;
        }
        if (pressed & PSP_CTRL_CROSS) start_session(cursor == 0 ? ROLE_HOST : ROLE_CLIENT);
        draw_menu();
        break;

    case PH_LAN_MENU:
        lan_menu_tick(pressed);
        break;

    case PH_ONLINE:
        online_tick(pressed);
        break;

    case PH_LINK:
        link_dots++;
        if (pressed & PSP_CTRL_CIRCLE) {
            if (g_ol_mode) {
                role = ROLE_NONE; session = 0; peer_valid = 0;
                net_online_leave();
                ol_open();
            } else {
                leave("cancelado");
            }
            break;
        }
        if (peer_valid) {
            phase = PH_PICK;
            if (role == ROLE_HOST) {
                pick_curtain = 1; pick_hold = 0; pick_fade = 0; pick_linked = 1;
                g_block_input = 1;
                draw_host_transition(255);
            } else {
                draw_wait_host();
            }
            break;
        }
        draw_link();
        break;

    case PH_PICK:
        if (role == ROLE_HOST && turns && (night_songs & 1)) {   // le toca al invitado
            g_block_input = 1;
            if (peer_valid && peer.pick_rev != pick_seen) {
                pick_seen = peer.pick_rev;
                const char *n = song_short_name(peer.pick_hash);
                if (!n) { pick_nack++; set_toast("Tu compañero ha elegido una canción que no tienes"); }
                else {
                    song_hash = peer.pick_hash; difficulty = peer.pick_diff & 3;
                    set_song_name(song_hash, n);
                    host_nav = 1; phase = PH_SETUP; cursor = 0;
                    logf("mp: el invitado elige %08x (%s) dif=%d", song_hash, song_name, difficulty);
                    break;
                }
            }
            char b[96];
            rb_topbar(ICON_DISC, 0xFFFFFFFF, "Le toca elegir al INVITADO  (SELECT: salir)");
            night_line(b, sizeof(b));
            if (b[0]) { ui_rect(0, 22, 480, 18, 0xC0000000); ui_icon(10, 23, 16, ICON_TROPHY, C_GOLD); ui_textc(240, 23, C_GOLD, b); }
            if (pressed & PSP_CTRL_SELECT) leave("salir");
        } else if (role == ROLE_HOST) {
            int at_diff = top_is("Difficulty") && ui_stack_has("QuickPlaySelect") && !ui_stack_has("Extras");
            int in_qp = top_is("QuickPlaySelect") || at_diff;
            int nav_wait = !in_qp || nm_on || macro_busy();
            if (nav_wait) {
                if (!pick_curtain) { pick_curtain = 1; pick_linked = 0; }
                pick_hold = 0; pick_fade = 0;
            }
            g_block_input = at_diff || nav_wait || (pick_curtain && pick_hold < 8);
            if (at_diff && !nav_wait) {
                // el cursor de dificultad lo muevo yo a mano reenviando arriba/abajo
                if (pressed & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_CIRCLE)) g_inject_make = pressed & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_CIRCLE);
                if (pressed & PSP_CTRL_CROSS) {
                    host_nav = 0;
                    song_hash = g_dbg_force_song ? g_dbg_force_song : setlist_current();
                    difficulty = (u8)ui_menu_sel();
                    const char *n = song_short_name(song_hash);
                    set_song_name(song_hash, n ? n : "?");
                    setlist_force(song_hash);
                    pick_curtain = 0; pick_hold = 0; pick_fade = 0;
                    phase = PH_SETUP; cursor = 0;
                    logf("mp: elegida %08x (%s) dif=%d", song_hash, song_name, difficulty);
                }
            }
            // Con sesión abierta el anfitrión solo puede estar eligiendo canción: espera a que nm_frame termine de
            // cerrar Options antes de lanzar la macro a PARTIDA RÁPIDA (evita ciclos perdidos y saltos visibles).
            if (!macro_busy() && !nm_on && top_is("MainMenu")) {
                static const Step m[] = { {M_SEL, 0}, {M_PRESS, PSP_CTRL_CROSS}, {M_DELAY, 30}, {M_END} };
                macro_run(m);
            } else if (!macro_busy() && !nm_on && top_is("ConfirmationPopup")) {
                dismiss_tutorial_popup();
            }
            if (top_is("QuickPlaySelect")) g_mask_buttons |= PSP_CTRL_CIRCLE | PSP_CTRL_TRIANGLE;
            if (in_qp) {
                rb_topbar(ICON_DISC, 0xFFFFFFFF, "Elige canción y dificultad  (SELECT: salir)");
            }
            if (pick_curtain) {
                if (nav_wait) {
                    draw_host_transition(255);
                } else if (pick_hold < 8) {
                    pick_hold++;
                    draw_host_transition(255);
                } else if (pick_fade < 14) {
                    pick_fade++;
                    draw_host_transition(255 * (14 - pick_fade) / 14);
                } else {
                    pick_curtain = 0; pick_hold = 0; pick_fade = 0; pick_linked = 0;
                }
            }
            if (!nav_wait && (pressed & PSP_CTRL_SELECT)) leave("salir");
        } else {
            g_block_input = 1;
            if (peer_valid && peer.start_rev != start_seen && (peer.phase == PH_LOAD || peer.phase == PH_HOLD)) {
                start_seen = peer.start_rev; start_rev = peer.start_rev;
                song_hash = peer.song_hash; difficulty = peer.difficulty; host_mask = peer.host_mask; duel_mode = peer.duel; game_mode = peer.mode % MODE_N; nofail = peer.nofail; chaos_level = peer.cx_level % CHAOS_N; cx_custom = peer.cx_custom | ((u64)peer.cx_custom_hi << 32); turns = peer.turns; versus = peer.versus;
                memcpy(song_name, peer.song_name, sizeof(song_name));
                begin_load(); break;
            }
            if (peer_valid && peer.setup_open) {
                song_hash = peer.song_hash; difficulty = peer.difficulty; host_mask = peer.host_mask;
                memcpy(song_name, peer.song_name, sizeof(song_name));
                phase = PH_SETUP; cursor = 0;
                break;
            }
            if (peer_valid && peer.turns && (peer.night_songs & 1)) { guest_picker(pressed); break; }
            if (pressed & PSP_CTRL_CIRCLE) { leave("salir"); break; }
            draw_wait_host();
        }
        break;

    case PH_SETUP: {
        g_block_input = 1;
        fp_update();
        if (cx_edit) {
            if (role != ROLE_HOST || chaos_level != CHAOS_CUSTOM) cx_edit = 0;
            else { cx_editor(pressed); break; }
        }
        if (role == ROLE_HOST && cursor == 7 && chaos_level == CHAOS_CUSTOM && (pressed & (PSP_CTRL_SQUARE | PSP_CTRL_CROSS))) { cx_edit = 1; break; }
        int nrows = role == ROLE_HOST ? SETUP_GO + 1 : SETUP_GO;   // el invitado no tiene botón de empezar
        if (cursor >= nrows) cursor = 0;
        if (x_tick(&pressed)) { draw_setup(); draw_xask(); break; }
        if (pressed & PSP_CTRL_UP) cursor = (cursor + nrows - 1) % nrows;
        if (pressed & PSP_CTRL_DOWN) cursor = (cursor + 1) % nrows;
        if ((pressed & PSP_CTRL_START) && role == ROLE_HOST) cursor = SETUP_GO;   // START salta al botón (no empieza)
        if ((pressed & PSP_CTRL_CROSS) && cursor < SETUP_GO) pressed |= PSP_CTRL_RIGHT;   // × en una opción = cambiarla
        if (role == ROLE_HOST && (pressed & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER))) {   // L = COOP, R = VERSUS
            versus = (pressed & PSP_CTRL_RTRIGGER) != 0;
            if (versus && game_mode == MODE_SURVIVAL) game_mode = MODE_NORMAL;
        }
        int toggle = pressed & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT);
        if (cursor == 4) { if (toggle && role == ROLE_HOST) duel_mode ^= 1; toggle = 0; }
        if (cursor == 5) {
            if (toggle && role == ROLE_HOST) {
                int d = (pressed & PSP_CTRL_LEFT) ? MODE_N - 1 : 1;
                game_mode = (game_mode + d) % MODE_N;
                if (versus && game_mode == MODE_SURVIVAL) game_mode = (game_mode + d) % MODE_N;   // saltar a lo del otro: solo COOP
            }
            toggle = 0;
        }
        if (cursor == 6) { if (toggle && role == ROLE_HOST && game_mode == MODE_NORMAL) nofail ^= 1; toggle = 0; }
        if (cursor == 7) {
            if (toggle && role == ROLE_HOST) chaos_level = (chaos_level + ((pressed & PSP_CTRL_LEFT) ? CHAOS_N - 1 : 1)) % CHAOS_N;
            toggle = 0;
        }
        if (cursor == 8) { if (toggle && role == ROLE_HOST) turns ^= 1; toggle = 0; }
        if (cursor >= SETUP_GO) toggle = 0;
        if (role == ROLE_HOST) {
            if (toggle) host_mask ^= 1 << cursor;
            if (peer_valid && peer.req_rev != req_seen_rev) { req_seen_rev = peer.req_rev; host_mask = peer.req_mask & 0x0F; }
            if (pressed & PSP_CTRL_CIRCLE) { phase = PH_PICK; break; }
            if ((pressed & PSP_CTRL_CROSS) && cursor == SETUP_GO && x_can_send()) {
                if (!++x_seq) x_seq = 1;
                x_id = x_seq; x_started = 0; x_t = 0;
                logf("mp: ofrezco %s (envio %d)", my_folder, x_id);
                draw_setup(); break;
            }
            if ((pressed & PSP_CTRL_CROSS) && cursor == SETUP_GO && setup_can_go()) {
                start_rev++;
                begin_load();
                break;
            }
        } else {
            if (peer_valid) {
                if (toggle) { req_mask = (peer.host_mask ^ (1 << cursor)) & 0x0F; req_rev++; }
                host_mask = peer.host_mask; duel_mode = peer.duel; game_mode = peer.mode % MODE_N; nofail = peer.nofail; chaos_level = peer.cx_level % CHAOS_N; cx_custom = peer.cx_custom | ((u64)peer.cx_custom_hi << 32); turns = peer.turns; versus = peer.versus;
                if (peer.start_rev != start_seen) {
                    start_seen = peer.start_rev;
                    song_hash = peer.song_hash; difficulty = peer.difficulty;
                    start_rev = peer.start_rev;
                    begin_load();
                    break;
                }
                if (!peer.setup_open && peer.phase == PH_PICK) { phase = PH_PICK; break; }
            }
        }
        draw_setup();
        break;
    }

    case PH_LOAD:
        g_block_input = 1;
        tick_load();
        if (top_is("PauseMenu")) draw_hold();
        else draw_load_transition();
        break;

    case PH_HOLD:
        g_block_input = 1;
        if (role == ROLE_HOST && resume_frames < 0 && peer_valid && peer.nosong && peer.start_rev == start_rev) {
            set_toast("Tu compañero no tiene esta canción");
            do_cmd(CMD_ABANDON, 1);
            break;
        }
        if (role == ROLE_HOST && resume_frames < 0 && peer_valid && peer.loaded && peer.start_rev == start_rev && peer.phase == PH_HOLD) {
            cmd = CMD_RESUME; cmd_rev++; cmd_seen = peer.cmd_rev;
            do_cmd(CMD_RESUME, 1);
        }
        if (role == ROLE_CLIENT && peer_valid && peer.cmd_rev != cmd_seen) { cmd_seen = peer.cmd_rev; do_cmd(peer.cmd, 0); }
        if (role == ROLE_CLIENT && resume_frames < 0 && peer_valid && peer.nosong && peer.start_rev == start_rev) {
            set_toast("El anfitrión no tiene esta canción");
            do_cmd(CMD_ABANDON, 0);
            break;
        }
        tick_resume();
        draw_hold();
        break;

    case PH_PLAY: {
        u32 g = game_ptr();
        sus_sweep();
        g_block_input = 0;
        g_mask_buttons = PSP_CTRL_START | PSP_CTRL_SELECT;   // SELECT es nuestro (panel de ayuda)
        // fin de canción: pantalla de resultado encima del HUD, o el HUD desaparece (durante la canción pueden
        // aparecer otras pantallas pasajeras, p. ej. StillShot_back)
        if (top_is("Success") || top_is("PostSuccess") || top_is("Failed_QP") || !ui_stack_has("HUD")) {
            if (top_is("Failed_QP")) i_failed = 1;
            end_ok = top_is("Success") || top_is("PostSuccess") || top_is("Failed_QP");
            summary_on = end_ok; sum_f = 0; sum_rel = 0; fin_f = 0;
            turbo_set(0);
            phase = PH_END; logf("mp: fin de cancion (%s) sus=%d", ui_top_menu(), g_sus_fixes); break;
        }
        if (g && !(GAME_FLAGS(g) & 0x10) && GAME_TRACK(g) < 4 && !(my_mask & (1 << GAME_TRACK(g))))
            bm_set_track(first_own_track());
        if (g && peer_valid) {
            for (int t = 0; t < 4; t++)
                if (!(versus && can_fail()) && !(my_mask & (1 << t)) && !revive_grace[t]) TRK_ENERGY(g, t) = peer.energy[t];
            if (versus && can_fail()) versus_fail_tick(g);
            sync_dead(g);
            st_tick(g);
            // he empezado a fallar (bandera 0x200 del juego): aviso ya, sin esperar a la pantalla de fallo (~5 s)
            if (can_fail() && !i_failed && (GAME_FLAGS(g) & 0x200)) { i_failed = 1; logf("mp: fallo la cancion, aviso al companero"); }
            help_tick(g, g_pad.buttons | dbg_combo, pressed | dbg_combo);
            dbg_combo = 0;
            // supervivencia. La comprobación de fallo del juego (pista a 0 → muerta; falla con 3 muertas o si el medidor de
            // banda = Σenergías·k − game+0x69C·f baja de 0) solo salta con penalizaciones locales, y las pistas del
            // compañero aquí solo reciben eventos inyectados: se llama a mano.
            if (!versus && can_fail() && peer.start_rev == start_rev && (frame % 20) == 0) {
                if (peer.failed) {                      // el compañero ha fallado: fallo yo también
                    RF(g + 0x69C) = 1.0e9f;             // medidor de banda por debajo de 0
                    if ((int)R32(g + 0x690) < 3) R32(g + 0x690) = 3;   // y «3 pistas caídas»: así falla también en un solo
                    if (GAME_FLAGS(g) & 0x10) GAME_FLAGS(g) &= ~0x10u;  // (en un solo el juego solo mira la pista del solo)
                    if (!i_failed_logged) { i_failed_logged = 1; logf("mp: el companero ha fallado, fallo yo tambien"); }
                    game_fail_check();
                } else {
                    for (int t = 0; t < 4; t++)
                        if (!(my_mask & (1 << t)) && !revive_grace[t] && TRK_ENERGY(g, t) <= 0.0f && !TRK_CLEAR_B(g, t)) { game_fail_check(); break; }
                }
            }
            if (versus && peer.failed && peer.start_rev == start_rev && !ko_seen) {
                ko_seen = 1; toast_red = 0;
                set_toast(role == ROLE_HOST ? "¡P2 HA CAÍDO!" : "¡P1 HA CAÍDO!");
                logf("mp: versus, el companero ha caido; sigo");
            }
            // doble éxtasis
            int ext = GAME_EXT_ON(g) != 0;
            if (ext && !my_ext_on) my_ext_start = (s32)GAME_TIME_MS(g);
            my_ext_on = ext;
            int dt = my_ext_start - peer.ext_start_ms; if (dt < 0) dt = -dt;
            int dbl = !versus && ext && peer.ext_on && peer.phase == PH_PLAY && dt <= DBL_WINDOW_MS && (int)GAME_MULT(g) >= 5;
            if (dbl && !dbl_on) { set_toast("¡DOBLE ÉXTASIS!  ×20"); toast_red = 1; logf("mp: doble extasis (dt=%d ms)", dt); }
            dbl_on = dbl;
            // puntuación conjunta (en doble éxtasis lo que el juego cuenta a x11 pasa a contar x20)
            u32 cur = GAME_SCORE(g);
            if (cur >= score_written) {
                u32 d = cur - score_written;
                // acaba de terminar el solo del compañero: mi consola ha sumado su bonus con los aciertos copiados;
                // ese bonus ya lo cuenta la suya, así que lo quito de mi parte
                if (!versus && !duel_mode && solo_trk >= 0 && !(my_mask & (1 << solo_trk)) && !(GAME_FLAGS(g) & 0x10)) {
                    int t = (int)R32(g + 0x6D0); if (t < 1) t = 1;
                    float h = (float)(int)R32(g + 0x6C8), r = h / (float)t;
                    u32 bonus = (u32)(int)(h * r * r * (float)(int)R32(0x08B5B3D8));
                    d = d > bonus ? d - bonus : 0;
                    logf("mp: fin del solo del companero, bonus %u descontado", bonus);
                }
                { u32 n = d * SCORE_GAIN_PCT + gain_rem; d = n / 100; gain_rem = n % 100; }
                if (cx_on(g, CX_POINTS2)) d *= 2;
                if (cx_on(g, CX_DISCO)) { u32 n = d * 3 + disco_rem; d = n / 2; disco_rem = n % 2; }        // fiesta: ×1,5
                if (gold_pend && d) { if (cx_on(g, CX_GOLD)) d *= 3; gold_pend = 0; }                       // nota del carril de oro
                if (cx_on(g, CX_RELAY) && bomb_holder == role) d *= 2;                                        // llevo el relevo
                if (cx_on(g, CX_DICE) && cx.arg) {      // dados: el multiplicador pasa a valer la suma de los dos
                    int m = (int)GAME_MULT(g); if (m < 1) m = 1;
                    u32 n = d * (u32)dice_sum() + dice_rem; d = n / (u32)m; dice_rem = n % (u32)m;
                }
                if (cx_on(g, CX_ALLIN) && !allin_bust) { d *= 3; allin_gain += d; }
                if (cx_on(g, CX_SNOW) && snow_mult > 5 && GAME_MULT(g) >= 5.0f) {
                    u32 n = d * (u32)snow_mult + snow_rem; d = n / 5; snow_rem = n % 5;
                }
                if (dbl_on) { raw_dbl += d; u32 n = d * DBL_MULT + dbl_rem; d = n / EXT_MULT_X5; dbl_rem = n % EXT_MULT_X5; own_dbl += d; }
                if (cx_on(g, CX_NEG) && cx_targets_me()) {   // puntos en negativo: lo que ganaría, lo pierdo
                    u32 sub = d < own_score ? d : own_score;
                    own_score -= sub; neg_lost += sub; d = 0;
                }
                own_score += d;
            }
            score_written = own_score + (!versus && peer.phase >= PH_PLAY && peer.phase <= PH_END && peer.start_rev == start_rev ? peer.score : 0);
            GAME_SCORE(g) = score_written;
            // multiplicador compartido: si sigue distinto 1,5 s seguidos (no es un evento en camino), el invitado toma el del anfitrión
            if (!versus && role == ROLE_CLIENT && peer.phase == PH_PLAY && (int)peer.mult != (int)GAME_MULT(g)) {
                if (++mult_mismatch > 90) { GAME_MULT(g) = peer.mult; mult_mismatch = 0; }
            } else mult_mismatch = 0;
            // deriva entre los dos relojes de canción: el que va adelantado frena su audio
            // si el reloj del compañero avanza menos de 500 ms por segundo (colgado o canción cortada), no le espero
            if (now_ms() - peer_ms_t >= 1000) {
                peer_frozen = peer.phase == PH_PLAY && peer_ms_seen >= 0 && peer.song_ms - peer_ms_seen < 500;
                peer_ms_seen = peer.phase == PH_PLAY ? peer.song_ms : -1; peer_ms_t = now_ms();
            }
            if (peer_frozen) drift_avg = 0;
            else if (peer.phase == PH_PLAY && peer.start_rev == start_rev) {
                int one_way = ol_one_way_ms();
                int d = (s32)GAME_TIME_MS(g) - (peer.song_ms + one_way + (int)(now_ms() - last_rx));
                drift_avg += (d - drift_avg) / 8;
                g_dbg.offset_ms = drift_avg;
                int stall_th = 60;
                if (g_ol_mode) {
                    stall_th = 85 + g_ol_peer_jit_ms + one_way / 5;
                    if (stall_th > 180) stall_th = 180;
                }
                if (drift_cool > 0) drift_cool--;
                else if (drift_avg > stall_th) {
                    g_audio_stall_ms = drift_avg > 800 ? 800 : drift_avg;
                    drift_cool = 60 + g_audio_stall_ms * 60 / 1000; drift_avg = 0; n_stalls++;
                }
            }
        }
        // solos. Normal: los toca el dueño del instrumento; el otro sigue con los suyos viendo el progreso del solo
        // (aciertos copiados) y el bonus se descuenta en su consola (ver arriba). Duelo: los dos tocan el solo.
        {
            int st = (g && (GAME_FLAGS(g) & 0x10)) ? (int)R32(g + 0x678) : -1;
            if (st > 3) st = -1;
            if (phase == PH_PLAY) solo_windows_update();
            if (st >= 0 && mp_hide_solo(st)) { GAME_FLAGS(g) &= ~0x10u; st = -1; }   // la pista ha cambiado de dueño en pleno solo (caos)
            if (st >= 0) {
                if (st != solo_trk) {   // empieza un solo
                    char b[64];
                    duel_id++; duel_anim = -1; duel_wait = -1; duel_trk_shown = st;
                    if (duel_mode) mini_snprintf(b, sizeof(b), "¡DUELO DE SOLOS! · %s", instr_name[st]);
                    else mini_snprintf(b, sizeof(b), "¡Tu solo de %s!", instr_name[st]);
                    if (duel_mode || (my_mask & (1 << st))) { set_toast(b); toast_red = duel_mode; }
                    logf("mp: solo %d pista %d (%s)", duel_id, st, duel_mode ? "duelo" : (my_mask & (1 << st)) ? "mio" : "companero");
                }
                u32 bt = R32(song_ptr() + 0x19C + 0x8C);
                if (duel_mode) {
                    if ((int)bt != st && (frame & 15) == 0) bm_set_track(st);   // al solo, aunque el juego no me llevara
                } else if (!(my_mask & (1 << st))) {
                    if (peer_valid) R32(g + 0x6C8) = peer.solo_hits;            // su progreso real
                    if (GAME_TRACK(g) != bt && bt < 4 && (my_mask & (1 << bt))) sink_set_active((int)bt);   // sigo viendo lo mío
                } else if ((int)GAME_TRACK(g) != st || (int)bt != st) {   // mi solo y no estoy en él (el juego me lleva; por si se pierde el salto)
                    if (++solo_lost > 30) { solo_lost = 0; bm_set_track(st); if ((int)GAME_TRACK(g) != st) sink_set_active(st); logf("mp: llevado a mi solo"); }
                } else solo_lost = 0;
            } else if (solo_trk >= 0 && duel_mode && g) {   // acaba un solo en duelo: esperar a los últimos datos del otro
                int t = (int)R32(g + 0x6D0); if (t < 1) t = 1;
                duel_my_hits = (int)R32(g + 0x6C8);
                duel_my_pct = duel_my_hits * 100 / t;
                duel_wait = 30;
            }
            solo_trk = st;
            if (duel_wait > 0 && --duel_wait == 0) {
                duel_wait = -1;
                if (peer_valid && peer.duel_id == duel_id) {
                    int t = (int)peer.solo_total; if (t < 1) t = 1;
                    duel_peer_hits = (int)peer.solo_hits;
                    duel_peer_pct = duel_peer_hits * 100 / t;
                    duel_title = "DUELO DE SOLOS"; duel_is_pct = 1; duel_bonus = 0;
                    if (duel_my_pct > duel_peer_pct) st_cx_wins++;
                    duel_anim = 0;
                    logf("mp: duelo %d: yo %d%% companero %d%%", duel_id, duel_my_pct, duel_peer_pct);
                }
            }
        }
        cx_tick(g);
        if (g) draw_play_hud(g);
        int want_pause = 0;
        if (pressed & PSP_CTRL_START) { want_pause = 1; pause_rev++; }
        if (peer_valid && peer.pause_rev != pause_seen) { pause_seen = peer.pause_rev; want_pause = 1; }
        if (top_is("PauseMenu")) want_pause = 1;
        if (peer_valid && peer.phase == PH_PAUSE && (peer.flags & PF_CONTROLS)) want_pause = 1;   // sigue en CONTROLES: le espero
        if (want_pause) {
            if (top_is("HUD")) g_inject_make = PSP_CTRL_START;
            phase = PH_PAUSE; cursor = 0; resume_frames = -1; pc_st = 0; pc_home = 0;
            hold_ms = g ? (s32)GAME_TIME_MS(g) : 0;
            if (peer_valid) cmd_seen = peer.cmd_rev;
            g_block_input = 1;
        }
        break;
    }

    case PH_PAUSE: {
        u32 g = game_ptr();
        g_block_input = 1;
        if (peer_valid) pause_seen = peer.pause_rev;
        if (pause_controls_tick()) break;
        int wait = peer_valid && (peer.flags & PF_CONTROLS);
        if (wait && resume_frames >= 0 && !macro_busy()) resume_frames = -1;   // entró en CONTROLES a la vez que yo reanudaba
        if (top_is("PauseMenu") && g) hold_ms = (s32)GAME_TIME_MS(g);
        else if (top_is("HUD") && resume_frames < 0 && !macro_busy() && (frame % 30) == 0) g_inject_make = PSP_CTRL_START;
        if (resume_frames < 0) {
            if (pressed & PSP_CTRL_UP) cursor = (cursor + 2) % 3;
            if (pressed & PSP_CTRL_DOWN) cursor = (cursor + 1) % 3;
            if ((pressed & PSP_CTRL_CIRCLE) && !(wait || pc_home)) {
                cmd = CMD_RESUME; cmd_rev++; do_cmd(cmd, 1);
            } else if ((pressed & PSP_CTRL_CROSS) && cursor == 1) {
                if (top_is("PauseMenu") && !macro_busy()) { pc_st = 1; macro_run(mac_controls); break; }
            } else if ((pressed & PSP_CTRL_CROSS) && !(cursor == 0 && (wait || pc_home))) { cmd = cursor ? CMD_ABANDON : CMD_RESUME; cmd_rev++; do_cmd(cmd, 1); }
            else if (peer_valid && peer.cmd_rev != cmd_seen) { cmd_seen = peer.cmd_rev; do_cmd(peer.cmd, 0); }
        }
        if (phase == PH_PAUSE) { pm_native_tick(); tick_resume(); draw_pause(); }
        break;
    }

    case PH_END:
        // resultados y vuelta a los menús: cada uno pasa sus pantallas; luego el anfitrión elige otra
        if (sum_rel && !(g_pad.buttons & SUM_BTNS)) sum_rel = 0;
        g_block_input = macro_busy() || (summary_on && peer_valid) || sum_rel;   // el resumen tapa la pantalla: el juego no ve nada
        my_mask = 0;
        if (peer_valid) { pause_seen = peer.pause_rev; cmd_seen = peer.cmd_rev; }   // VERSUS: las pausas del que sigue tocando no son para mí
        if (!macro_busy() && (top_is("MainMenu") || top_is("QuickPlaySelect"))) { phase = PH_PICK; summary_on = 0; }
        // Tras los resultados el juego ofrece NUEVA CANCIÓN / REPETIR / ABANDONAR (o, si se falla, REINTENTAR … NUEVA
        // CANCIÓN …): repetir o abandonar por libre deja al compañero colgado, así que se elige NUEVA CANCIÓN sola.
        if (!macro_busy() && peer_valid && !summary_on && !sum_rel && (top_is("PostSuccess") || top_is("Failed_QP"))) {   // antes, que se vea el resumen
            static Step m[] = { {M_SEL, 0}, {M_PRESS, PSP_CTRL_CROSS}, {M_DELAY, 60}, {M_END} };
            m[0].arg = top_is("Failed_QP") ? FAILED_NEW_SONG : 0;
            macro_run(m);
            logf("mp: fin -> NUEVA CANCION (%s)", ui_top_menu());
        }
        end_tick(pressed);
        draw_summary();
        break;
    }

    if (toast_frames > 0) {                       // aviso superior con texturas y fuente oficiales
        toast_frames--;
        int age = 240 - toast_frames;
        int tw = rbu_fw(RF_LIST, toast, 1, 1);
        int w = tw + 44; if (w < 160) w = 160; if (w > 440) w = 440;
        int dy = age < 8 ? -(8 - age) * 4 : toast_frames < 10 ? -(10 - toast_frames) * 4 : 0;
        int sx = toast_red && age < 24 ? ((age / 2) & 1 ? 3 : -3) : 0;
        int x = 240 - w / 2 + sx, y = 24 + dy;
        ui_rect(x - 1, y - 1, w + 2, 24, toast_red ? C_WARN : 0xFFA8ACB0u);
        ui_grad(x, y, w, 22, toast_red ? 0xF41E1248u : 0xF4281F06u, toast_red ? 0xF40C0820u : 0xF44C3B11u);
        if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, x, y, w, 22, 64, 32, 0x2C808080u);
        ui_icon(x + 10, y + 3, 16, toast_red ? ICON_BOLT : ICON_NOTE, toast_red ? C_WARN : C_CYAN);
        rbu_ftext_sh(RF_LIST, x + 32, y + 3, toast_red ? 0xFFFFFFFFu : 0xFFEAECEEu, toast, 1, 1);
    }
    ui_end();
}
