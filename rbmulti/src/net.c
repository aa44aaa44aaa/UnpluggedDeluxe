// Red local (LAN UDP) + Multijugador Online por Salas y Relay UDP (Oracle Cloud / servidor propio).
// - Modo LAN (g_ol_mode == 0): 100% compatible con rbmulti v12 (difusión 255.255.255.255 en UDP 19733/19734).
// - Modo Online (g_ol_mode == 1): salas de 4 dígitos, lista de salas públicas, UDP hole punching P2P con
//   fallback transparente a relay UDP en 19733 (partida) y 19734 (envío de canciones custom).
// Un hilo propio levanta Wi-Fi/sceNetInet (bloqueante); todo el envío/recepción de partida y señalización
// ocurre en sockets no bloqueantes desde el hilo principal (cero contención en sceNetInet de PSP real).
#include "common.h"
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psputility_netmodules.h>
#include <psputility_netparam.h>
#include <pspwlan.h>
#include <sys/socket.h>
#include <netinet/in.h>

#define MP_PORT 19733          // partida; la descarga de canciones va en NET_XPORT (19734)
#define DEFAULT_RELAY_IP   "155.181.159.83"   // Servidor oficial UnpluggedDeluxe (Oracle Cloud Santiago)
#define DEFAULT_RELAY_PORT 19733

#define RBMO_MAGIC 0x4F4D4252u // "RBMO" little-endian
enum {
    OP_CREATE = 1, OP_CREATED = 2, OP_LIST = 3, OP_LIST_R = 4,
    OP_JOIN = 5, OP_PAIRED = 6, OP_KEEP = 7, OP_LEAVE = 8,
    OP_XPAIR = 9, OP_ERROR = 10, OP_PUNCH = 11,
    OP_PING = 12, OP_PONG = 13, OP_SRV_PING = 14
};

volatile int g_net_state = NET_OFF;
volatile int g_net_peers;
volatile u32 g_net_my_ip, g_net_peer_ip;   // en orden de red; 0 = sin saber
static volatile int want_on;
static int sock = -1, inet_ready;
static volatile u32 peer_seen;
static u32 cfg_peer_ip;        // opcional desde rbmulti.ini (peer_ip = X.X.X.X para VPN/localhost)
static int cfg_port_off;       // opcional desde rbmulti.ini (port_offset / peer_port_offset para 2 PPSSPP LAN en 1 PC)
static int cfg_peer_off;
static int cfg_apctl_slot;     // opcional desde rbmulti.ini (1..5; 0 = autodetectar perfil Wi-Fi en PSP real)
static u32 cfg_relay_ip;       // servidor online de salas/relay (Oracle Cloud o local)
static u16 cfg_relay_port = DEFAULT_RELAY_PORT;
static int cfg_loaded;
static SceUID g_net_rsv_uid = -1;

// Estado Online
volatile int g_ol_mode;
volatile int g_ol_state = OL_IDLE;
volatile int g_ol_err = OL_ERR_NONE;
volatile u16 g_ol_code;
volatile int g_ol_p2p;
volatile int g_ol_room_n;
OnlineRoom   g_ol_rooms[RBMO_MAX_ROOMS];
char         g_ol_server_str[48];
char         g_ol_player_name[13] = "ROCKER";
char         g_ol_my_cc[3] = "--";
char         g_ol_peer_cc[3] = "--";
volatile int g_ol_srv_rtt_ms = -1;
volatile int g_ol_peer_rtt_ms = -1;
volatile int g_ol_peer_jit_ms = 0;

static char cfg_my_cc[3];      // override opcional en rbmulti.ini (country = CL)
static int ol_want_public = 1;
static u16 ol_join_code;
static u8  ol_role;            // 1 = host, 2 = guest
static u32 ol_p2p_ip;          // en orden de red
static u16 ol_p2p_port;        // en orden de red (big-endian)
static u32 ol_last_tx_us;
static u32 ol_last_ping_us;
static u32 ol_state_t0_us;
static int ol_punch_left;
static int ol_need_reopen;

static int cc_valid(const u8 *p) {
    return p[0] >= 'A' && p[0] <= 'Z' && p[1] >= 'A' && p[1] <= 'Z';
}
static void cc_copy(char dst[3], const u8 *src) {
    if (cc_valid(src)) { dst[0] = (char)src[0]; dst[1] = (char)src[1]; dst[2] = 0; }
}
static void cc_set_mine(const u8 *src) {
    if (cfg_my_cc[0]) { g_ol_my_cc[0] = cfg_my_cc[0]; g_ol_my_cc[1] = cfg_my_cc[1]; g_ol_my_cc[2] = 0; return; }
    cc_copy(g_ol_my_cc, src);
}

void net_reserve_mem(void) {
    SceSize free_b = sceKernelMaxFreeMemSize();
    u32 rsv = (free_b >= 24u * 1024u * 1024u) ? (1280u * 1024u) :
              (free_b >= 4u * 1024u * 1024u)  ? (896u * 1024u)  : 0;
    if (rsv) {
        g_net_rsv_uid = sceKernelAllocPartitionMemory(2, "RBM_NET_RSV", PSP_SMEM_High, rsv, NULL);
        logf("net: reserva RAM %u KB uid=%08x (libre=%u KB)",
             rsv / 1024u, (u32)g_net_rsv_uid, (u32)(sceKernelMaxFreeMemSize() / 1024u));
    } else {
        logf("net: sin reserva RAM (libre=%u KB)", (u32)(free_b / 1024u));
    }
}

void net_request(int on) { want_on = on; }

static u16 hs(u16 v) { return (u16)((v >> 8) | (v << 8)); }
static u32 parse_ip(const char *s) {        // "192.168.1.5" -> orden de red
    u32 r = 0; int part = 0, n = 0, any = 0;
    for (;; s++) {
        if (*s >= '0' && *s <= '9') { part = part * 10 + (*s - '0'); any = 1; if (part > 255) return 0; }
        else if (*s == '.' || !*s) {
            if (!any) return 0;
            ((u8 *)&r)[n++] = (u8)part; part = 0; any = 0;
            if (!*s || n == 4) break;
        } else return 0;
    }
    return n == 4 ? r : 0;
}

static int parse_int_s(const char *s) {
    int neg = 0, v = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return neg ? -v : v;
}

static int is_official_cfg(void) {
    return cfg_relay_ip == parse_ip(DEFAULT_RELAY_IP) && cfg_relay_port == DEFAULT_RELAY_PORT;
}

static void fmt_relay_str(void) {
    if (!cfg_relay_ip) { strncpy(g_ol_server_str, "SIN CONFIGURAR", sizeof(g_ol_server_str) - 1); return; }
    if (is_official_cfg()) { strncpy(g_ol_server_str, "Servidor Oficial Deluxe Unplugged", sizeof(g_ol_server_str) - 1); return; }
    const u8 *b = (const u8 *)&cfg_relay_ip;
    mini_snprintf(g_ol_server_str, sizeof(g_ol_server_str), "%d.%d.%d.%d:%d", b[0], b[1], b[2], b[3], (int)cfg_relay_port);
}

static void load_net_ini(void) {
    if (cfg_loaded) return;
    cfg_loaded = 1;
    cfg_relay_ip = parse_ip(DEFAULT_RELAY_IP);
    cfg_relay_port = DEFAULT_RELAY_PORT;
    fmt_relay_str();

    char ipath[192];
    plugin_path(ipath, sizeof(ipath), "rbmulti.ini");
    int fd = sceIoOpen(ipath, PSP_O_RDONLY, 0);
    if (fd < 0) return;
    char txt[512];
    int n = sceIoRead(fd, txt, sizeof(txt) - 1);
    sceIoClose(fd);
    if (n <= 0) return;
    txt[n] = 0;
    char *p = txt;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char *eol = p;
        while (*eol && *eol != '\r' && *eol != '\n') eol++;
        if (*eol) *eol++ = 0;
        if (*p == '#' || *p == ';') { p = eol; continue; }
        char *eq = p;
        while (*eq && *eq != '=') eq++;
        if (!*eq) { p = eol; continue; }
        *eq++ = 0;
        while (*eq == ' ' || *eq == '\t') eq++;
        for (char *e = eq + strlen(eq); e > eq && (e[-1] == ' ' || e[-1] == '\t'); e--) e[-1] = 0;
        for (char *e = p + strlen(p); e > p && (e[-1] == ' ' || e[-1] == '\t'); e--) e[-1] = 0;
        if (!memcmp(p, "peer_ip", 8)) cfg_peer_ip = parse_ip(eq);
        else if (!memcmp(p, "port_offset", 12)) cfg_port_off = parse_int_s(eq);
        else if (!memcmp(p, "peer_port_offset", 17)) cfg_peer_off = parse_int_s(eq);
        else if (!memcmp(p, "apctl_slot", 11)) cfg_apctl_slot = parse_int_s(eq);
        else if (!memcmp(p, "relay_ip", 9)) { u32 rip = parse_ip(eq); if (rip) cfg_relay_ip = rip; }
        else if (!memcmp(p, "relay_port", 11)) { int rp = parse_int_s(eq); if (rp > 0 && rp < 65535) cfg_relay_port = (u16)rp; }
        else if (!memcmp(p, "player_name", 12)) { strncpy(g_ol_player_name, eq, 12); g_ol_player_name[12] = 0; }
        else if (!memcmp(p, "country", 8)) {
            u8 c0 = (u8)eq[0], c1 = (u8)eq[1];
            if (c0 >= 'a' && c0 <= 'z') c0 -= 32;
            if (c1 >= 'a' && c1 <= 'z') c1 -= 32;
            u8 tmp[2] = { c0, c1 };
            if (cc_valid(tmp)) {
                cfg_my_cc[0] = (char)c0; cfg_my_cc[1] = (char)c1; cfg_my_cc[2] = 0;
                g_ol_my_cc[0] = (char)c0; g_ol_my_cc[1] = (char)c1; g_ol_my_cc[2] = 0;
            }
        }
        p = eol;
    }
    fmt_relay_str();
    if (cfg_peer_ip || cfg_port_off || cfg_peer_off || cfg_apctl_slot || cfg_relay_ip) {
        const u8 *b = (const u8 *)&cfg_peer_ip;
        logf("net: rbmulti.ini peer=%d.%d.%d.%d off=%d peer_off=%d slot=%d relay=%s",
             b[0], b[1], b[2], b[3], cfg_port_off, cfg_peer_off, cfg_apctl_slot, g_ol_server_str);
    }
}

static void save_net_ini(void) {
    char ipath[192], buf[512];
    plugin_path(ipath, sizeof(ipath), "rbmulti.ini");
    int len = 0;
    if (cfg_relay_ip && !is_official_cfg()) {
        const u8 *r = (const u8 *)&cfg_relay_ip;
        len += mini_snprintf(buf + len, sizeof(buf) - len, "relay_ip = %d.%d.%d.%d\r\nrelay_port = %d\r\n",
                             r[0], r[1], r[2], r[3], (int)cfg_relay_port);
    }
    if (g_ol_player_name[0])
        len += mini_snprintf(buf + len, sizeof(buf) - len, "player_name = %s\r\n", g_ol_player_name);
    if (cfg_my_cc[0])
        len += mini_snprintf(buf + len, sizeof(buf) - len, "country = %s\r\n", cfg_my_cc);
    if (cfg_peer_ip) {
        const u8 *b = (const u8 *)&cfg_peer_ip;
        len += mini_snprintf(buf + len, sizeof(buf) - len, "peer_ip = %d.%d.%d.%d\r\n", b[0], b[1], b[2], b[3]);
    }
    if (cfg_port_off) len += mini_snprintf(buf + len, sizeof(buf) - len, "port_offset = %d\r\n", cfg_port_off);
    if (cfg_peer_off) len += mini_snprintf(buf + len, sizeof(buf) - len, "peer_port_offset = %d\r\n", cfg_peer_off);
    if (cfg_apctl_slot) len += mini_snprintf(buf + len, sizeof(buf) - len, "apctl_slot = %d\r\n", cfg_apctl_slot);
    int fd = sceIoOpen(ipath, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd >= 0) { sceIoWrite(fd, buf, len); sceIoClose(fd); }
}

u32 net_get_relay_ip(void) { load_net_ini(); return cfg_relay_ip; }
u16 net_get_relay_port(void) { load_net_ini(); return cfg_relay_port; }
int net_is_official_relay(void) { load_net_ini(); return is_official_cfg(); }

void net_online_set_relay(u32 ip_be, u16 port, int save_ini) {
    load_net_ini();
    cfg_relay_ip = ip_be;
    if (port > 0) cfg_relay_port = port;
    g_ol_srv_rtt_ms = -1;
    fmt_relay_str();
    if (save_ini) save_net_ini();
    logf("net: servidor online -> %s", g_ol_server_str);
}

void net_online_set_official(int save_ini) {
    net_online_set_relay(parse_ip(DEFAULT_RELAY_IP), DEFAULT_RELAY_PORT, save_ini);
}

static void ol_send_raw(int s, u32 ip_be, u16 port_be, const void *data, int len) {
    if (s < 0 || !ip_be || !port_be) return;
    struct sockaddr_in d;
    memset(&d, 0, sizeof(d));
    d.sin_len = sizeof(d); d.sin_family = AF_INET; d.sin_port = port_be;
    d.sin_addr.s_addr = ip_be;
    sceNetInetSendto(s, data, len, 0, (struct sockaddr *)&d, sizeof(d));
}

static void ol_send_sig(u8 op, u8 arg1, u16 arg2, const void *extra, int extra_len) {
    if (sock < 0 || !cfg_relay_ip) return;
    u8 pkt[32];
    u32 mag = RBMO_MAGIC;
    memcpy(pkt, &mag, 4);
    pkt[4] = op; pkt[5] = arg1;
    pkt[6] = (u8)(arg2 & 0xFF); pkt[7] = (u8)(arg2 >> 8);
    if (extra && extra_len > 0 && extra_len <= 24) memcpy(pkt + 8, extra, extra_len);
    ol_send_raw(sock, cfg_relay_ip, hs(cfg_relay_port), pkt, 8 + (extra ? extra_len : 0));
}

static void ol_reset_peer_stats(void) {
    g_ol_peer_rtt_ms = -1; g_ol_peer_jit_ms = 0;
    g_ol_peer_cc[0] = '-'; g_ol_peer_cc[1] = '-'; g_ol_peer_cc[2] = 0;
    ol_last_ping_us = 0;
}

void net_set_lan(void) {
    if (g_ol_mode && sock >= 0 && g_ol_code) ol_send_sig(OP_LEAVE, 0, g_ol_code, 0, 0);
    int was_ol = g_ol_mode;
    g_ol_mode = 0; g_ol_state = OL_IDLE; g_ol_err = OL_ERR_NONE;
    g_ol_code = 0; g_ol_p2p = 0; ol_p2p_ip = 0; ol_p2p_port = 0; ol_role = 0;
    g_ol_srv_rtt_ms = -1;
    ol_reset_peer_stats();
    if (was_ol && sock >= 0) ol_need_reopen = 1;
}

void net_online_browse(void) {
    load_net_ini();
    if (!g_ol_mode && sock >= 0) ol_need_reopen = 1;
    g_ol_mode = 1; g_ol_err = OL_ERR_NONE; g_ol_code = 0; g_ol_p2p = 0;
    ol_p2p_ip = 0; ol_p2p_port = 0; ol_role = 0; g_ol_room_n = 0;
    g_net_peer_ip = 0; peer_seen = 0;
    ol_reset_peer_stats();
    if (!cfg_relay_ip) { g_ol_state = OL_ERROR; g_ol_err = OL_ERR_NO_SERVER; return; }
    g_ol_state = OL_LISTING;
    ol_state_t0_us = sceKernelGetSystemTimeLow();
    ol_last_tx_us = 0;
    want_on = 1;
}

void net_online_create(int is_public) {
    load_net_ini();
    if (!g_ol_mode && sock >= 0) ol_need_reopen = 1;
    g_ol_mode = 1; ol_want_public = is_public ? 1 : 0; ol_role = 1;
    g_ol_err = OL_ERR_NONE; g_ol_code = 0; g_ol_p2p = 0;
    ol_p2p_ip = 0; ol_p2p_port = 0;
    g_net_peer_ip = 0; peer_seen = 0;
    ol_reset_peer_stats();
    if (!cfg_relay_ip) { g_ol_state = OL_ERROR; g_ol_err = OL_ERR_NO_SERVER; return; }
    g_ol_state = OL_CREATING;
    ol_state_t0_us = sceKernelGetSystemTimeLow();
    ol_last_tx_us = 0;
    want_on = 1;
}

void net_online_join(u16 code) {
    load_net_ini();
    if (!g_ol_mode && sock >= 0) ol_need_reopen = 1;
    g_ol_mode = 1; ol_join_code = code; ol_role = 2;
    g_ol_err = OL_ERR_NONE; g_ol_code = code; g_ol_p2p = 0;
    ol_p2p_ip = 0; ol_p2p_port = 0;
    g_net_peer_ip = 0; peer_seen = 0;
    ol_reset_peer_stats();
    if (!cfg_relay_ip) { g_ol_state = OL_ERROR; g_ol_err = OL_ERR_NO_SERVER; return; }
    g_ol_state = OL_JOINING;
    ol_state_t0_us = sceKernelGetSystemTimeLow();
    ol_last_tx_us = 0;
    want_on = 1;
}

void net_online_leave(void) {
    if (g_ol_mode && sock >= 0 && g_ol_code) ol_send_sig(OP_LEAVE, 0, g_ol_code, 0, 0);
    g_ol_state = OL_IDLE; g_ol_err = OL_ERR_NONE; g_ol_code = 0;
    g_ol_p2p = 0; ol_p2p_ip = 0; ol_p2p_port = 0; ol_role = 0;
    g_net_peer_ip = 0; peer_seen = 0;
    ol_reset_peer_stats();
}

static void ol_handle_sig(const u8 *d, int n, u32 from_ip, u16 from_port_be) {
    if (n < 8) return;
    u8 op = d[4], a1 = d[5];
    u16 a2 = (u16)(d[6] | ((u16)d[7] << 8));
    if (op == OP_PUNCH) {
        if (g_ol_state == OL_PAIRED && from_ip != cfg_relay_ip) {
            ol_p2p_ip = from_ip; ol_p2p_port = from_port_be;
            if (!g_ol_p2p) { g_ol_p2p = 1; logf("online: enlace directo P2P activado"); }
        }
        return;
    }
    if (op == OP_PING && n >= 12 && g_ol_state == OL_PAIRED && (from_ip == cfg_relay_ip || from_ip == ol_p2p_ip)) {
        u8 pong[12];
        memcpy(pong, d, 12);
        pong[4] = OP_PONG;
        ol_send_raw(sock, from_ip, from_port_be, pong, 12);
        return;
    }
    if (op == OP_PONG && n >= 12 && g_ol_state == OL_PAIRED && (from_ip == cfg_relay_ip || from_ip == ol_p2p_ip)) {
        u32 ts = 0; memcpy(&ts, d + 8, 4);
        u32 diff_us = sceKernelGetSystemTimeLow() - ts;
        if (diff_us <= 2000000u) {
            int rtt = (int)(diff_us / 1000u);
            if (g_ol_peer_rtt_ms < 0) {
                g_ol_peer_rtt_ms = rtt;
                g_ol_peer_jit_ms = 0;
            } else {
                int j = rtt - g_ol_peer_rtt_ms; if (j < 0) j = -j;
                g_ol_peer_rtt_ms = (g_ol_peer_rtt_ms * 3 + rtt) / 4;
                g_ol_peer_jit_ms = (g_ol_peer_jit_ms * 3 + j) / 4;
            }
        }
        return;
    }
    if (from_ip != cfg_relay_ip) return;
    if (op == OP_SRV_PING && n >= 12) {
        cc_set_mine(d + 6);
        u32 ts = 0; memcpy(&ts, d + 8, 4);
        u32 diff_us = sceKernelGetSystemTimeLow() - ts;
        if (diff_us <= 2000000u) {
            int rtt = (int)(diff_us / 1000u);
            g_ol_srv_rtt_ms = g_ol_srv_rtt_ms < 0 ? rtt : (g_ol_srv_rtt_ms * 3 + rtt) / 4;
        }
        return;
    }
    if (op == OP_CREATED && g_ol_state == OL_CREATING) {
        if (a1 == 0 && a2 >= 1000) {
            g_ol_code = a2; g_ol_state = OL_WAITING; g_ol_err = OL_ERR_NONE;
            ol_last_tx_us = sceKernelGetSystemTimeLow();
            if (n >= 14) cc_set_mine(d + 12);
            logf("online: sala %04d creada [%s] (%s)", (int)a2, g_ol_my_cc, ol_want_public ? "publica" : "privada");
        } else {
            g_ol_state = OL_ERROR; g_ol_err = OL_ERR_TIMEOUT;
        }
    } else if (op == OP_LIST_R && g_ol_state == OL_LISTING) {
        cc_set_mine(d + 6);
        int cnt = a1; if (cnt > RBMO_MAX_ROOMS) cnt = RBMO_MAX_ROOMS;
        int valid = 0;
        for (int i = 0; i < cnt && 8 + (i + 1) * 18 <= n; i++) {
            const u8 *e = d + 8 + i * 18;
            g_ol_rooms[valid].code  = (u16)(e[0] | ((u16)e[1] << 8));
            g_ol_rooms[valid].age_s = (u16)(e[2] | ((u16)e[3] << 8));
            memcpy(g_ol_rooms[valid].name, e + 4, 12);
            g_ol_rooms[valid].name[12] = 0;
            g_ol_rooms[valid].cc[0] = '-'; g_ol_rooms[valid].cc[1] = '-'; g_ol_rooms[valid].cc[2] = 0;
            cc_copy(g_ol_rooms[valid].cc, e + 16);
            valid++;
        }
        g_ol_room_n = valid;
    } else if (op == OP_PAIRED && n >= 14) {
        g_ol_code = a2;
        memcpy(&ol_p2p_ip, d + 8, 4);
        memcpy(&ol_p2p_port, d + 12, 2);
        if (n >= 16) cc_copy(g_ol_peer_cc, d + 14);
        if (n >= 18) cc_set_mine(d + 16);
        g_ol_state = OL_PAIRED; g_ol_err = OL_ERR_NONE;
        g_net_peer_ip = cfg_relay_ip;
        peer_seen = sceKernelGetSystemTimeLow();
        ol_punch_left = 6;
        ol_last_ping_us = 0;
        logf("online: emparejado en sala %04d [%s <-> %s] (relay %s)", (int)a2, g_ol_my_cc, g_ol_peer_cc, g_ol_server_str);
    } else if (op == OP_ERROR && (g_ol_state == OL_JOINING || g_ol_state == OL_CREATING)) {
        g_ol_state = OL_ERROR;
        g_ol_err = a1 ? a1 : OL_ERR_NOT_FOUND;
        logf("online: error servidor %d (sala %04d)", (int)g_ol_err, (int)a2);
    }
}

void net_online_poll(void) {
    if (!g_ol_mode || g_net_state != NET_READY || sock < 0) return;
    u32 now = sceKernelGetSystemTimeLow();
    // Si aún no estamos emparejados (o en pantalla de lobby), vaciamos aquí las respuestas RBMO del servidor
    if (g_ol_state != OL_PAIRED) {
        u8 buf[256];
        for (int i = 0; i < 8; i++) {
            struct sockaddr_in f; socklen_t fl = sizeof(f);
            memset(&f, 0, sizeof(f));
            int n = (int)sceNetInetRecvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&f, &fl);
            if (n <= 0) break;
            u32 mag = 0;
            if (n >= 8) memcpy(&mag, buf, 4);
            if (mag == RBMO_MAGIC) ol_handle_sig(buf, n, f.sin_addr.s_addr, f.sin_port);
        }
    }
    if (g_ol_state == OL_CREATING) {
        if (!ol_last_tx_us || now - ol_last_tx_us > 1200000u) {
            char nm[12]; memset(nm, 0, sizeof(nm)); strncpy(nm, g_ol_player_name, 12);
            ol_send_sig(OP_CREATE, (u8)(ol_want_public ? 1 : 0), PLUGIN_VERSION, nm, 12);
            ol_last_tx_us = now;
        }
        if (now - ol_state_t0_us > 6000000u) { g_ol_state = OL_ERROR; g_ol_err = OL_ERR_TIMEOUT; }
    } else if (g_ol_state == OL_WAITING) {
        if (!ol_last_tx_us || now - ol_last_tx_us > 2000000u) {
            ol_send_sig(OP_KEEP, 0, g_ol_code, 0, 0);
            ol_last_tx_us = now;
        }
        if (!ol_last_ping_us || now - ol_last_ping_us > 2500000u) {
            ol_send_sig(OP_SRV_PING, 0, 0, &now, 4);
            ol_last_ping_us = now;
        }
    } else if (g_ol_state == OL_LISTING) {
        if (!ol_last_tx_us || now - ol_last_tx_us > 2000000u) {
            ol_send_sig(OP_LIST, 0, PLUGIN_VERSION, 0, 0);
            ol_last_tx_us = now;
        }
        if (!ol_last_ping_us || now - ol_last_ping_us > 2500000u) {
            ol_send_sig(OP_SRV_PING, 0, 0, &now, 4);
            ol_last_ping_us = now;
        }
    } else if (g_ol_state == OL_JOINING) {
        if (!ol_last_tx_us || now - ol_last_tx_us > 700000u) {
            ol_send_sig(OP_JOIN, 0, ol_join_code, 0, 0);
            ol_last_tx_us = now;
        }
        if (now - ol_state_t0_us > 5500000u) { g_ol_state = OL_ERROR; g_ol_err = OL_ERR_TIMEOUT; }
    } else if (g_ol_state == OL_PAIRED) {
        if (ol_punch_left > 0 && ol_p2p_ip && ol_p2p_port && ol_p2p_ip != cfg_relay_ip) {
            if (!ol_last_tx_us || now - ol_last_tx_us > 250000u) {
                u8 pkt[8]; u32 mag = RBMO_MAGIC;
                memcpy(pkt, &mag, 4); pkt[4] = OP_PUNCH; pkt[5] = ol_role;
                pkt[6] = (u8)(g_ol_code & 0xFF); pkt[7] = (u8)(g_ol_code >> 8);
                ol_send_raw(sock, ol_p2p_ip, ol_p2p_port, pkt, 8);
                ol_last_tx_us = now; ol_punch_left--;
            }
        }
        if (!ol_last_ping_us || now - ol_last_ping_us > 1200000u) {
            u8 ping[12]; u32 mag = RBMO_MAGIC;
            memcpy(ping, &mag, 4); ping[4] = OP_PING; ping[5] = 0;
            ping[6] = (u8)(g_ol_code & 0xFF); ping[7] = (u8)(g_ol_code >> 8);
            memcpy(ping + 8, &now, 4);
            if (g_ol_p2p && ol_p2p_ip && ol_p2p_port)
                ol_send_raw(sock, ol_p2p_ip, ol_p2p_port, ping, 12);
            else
                ol_send_raw(sock, cfg_relay_ip, hs(cfg_relay_port), ping, 12);
            ol_last_ping_us = now;
        }
    }
}

static int pick_apctl_slot(void) {
    if (cfg_apctl_slot >= 1 && cfg_apctl_slot <= 10) return cfg_apctl_slot;
    for (int s = 1; s <= 5; s++) {
        if (sceUtilityCheckNetParam(s) == 0) return s;
    }
    return 1;
}

static int inet_up(void) {                  // una vez por arranque del juego; no se apaga al salir de la sesión
    if (inet_ready) return 1;
    load_net_ini();
    if (g_net_rsv_uid >= 0) {
        sceKernelFreePartitionMemory(g_net_rsv_uid);
        g_net_rsv_uid = -1;
        logf("net: liberada reserva (libre=%u KB)", (u32)(sceKernelMaxFreeMemSize() / 1024u));
    }
    int r = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    logf("net: modulo COMMON %08x", r);
    r = sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
    logf("net: modulo INET %08x", r);
    r = sceNetInit(0x40000, 0x20, 0x1000, 0x20, 0x1000);
    if (r < 0) r = sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000);
    logf("net: sceNetInit %08x", r);
    r = sceNetInetInit();
    logf("net: sceNetInetInit %08x", r);
    r = sceNetApctlInit(0x1600, 0x30);
    logf("net: sceNetApctlInit %08x", r);
    int slot = pick_apctl_slot();
    r = sceNetApctlConnect(slot);
    logf("net: sceNetApctlConnect(%d) %08x", slot, r);
    int st = 0;
    for (int i = 0; i < 150 && want_on; i++) {          // PPSSPP tarda ~6 s; PSP real WPA2 hasta ~12 s
        sceNetApctlGetState(&st);
        if (st == 4) break;
        sceKernelDelayThread(100 * 1000);
    }
    if (st != 4) { logf("net: sin IP (estado %d)", st); return 0; }
    SceNetApctlInfo inf;
    memset(&inf, 0, sizeof(inf));
    if (sceNetApctlGetInfo(8, &inf) == 0) g_net_my_ip = parse_ip(inf.ip);   // 8 = PSP_NET_APCTL_INFO_IP
    logf("net: mi IP %s", inf.ip);
    inet_ready = 1;
    return 1;
}

int net_sock_open(int port) {
    load_net_ini();
    int bind_port = g_ol_mode ? 0 : (port + cfg_port_off);
    int s = sceNetInetSocket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { logf("net: socket %08x", s); return -1; }
    int uno = 1, buf = 0x40000;
    sceNetInetSetsockopt(s, SOL_SOCKET, SO_BROADCAST, &uno, sizeof(uno));
    sceNetInetSetsockopt(s, SOL_SOCKET, SO_REUSEADDR, &uno, sizeof(uno));
    sceNetInetSetsockopt(s, SOL_SOCKET, SO_NONBLOCK, &uno, sizeof(uno));
    if (sceNetInetSetsockopt(s, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf)) < 0) {
        buf = 0x10000;
        sceNetInetSetsockopt(s, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a); a.sin_family = AF_INET; a.sin_port = hs((u16)bind_port);
    int r = sceNetInetBind(s, (struct sockaddr *)&a, sizeof(a));
    if (r < 0) { logf("net: bind %d %08x errno %d", bind_port, r, sceNetInetGetErrno()); sceNetInetClose(s); return -1; }
    // Si abrimos el socket de transferencia de customs en modo Online, emparejamos el canal 19734 en el relay
    if (g_ol_mode && port == NET_XPORT && g_ol_code && cfg_relay_ip) {
        u8 xp[8]; u32 mag = RBMO_MAGIC;
        memcpy(xp, &mag, 4); xp[4] = OP_XPAIR; xp[5] = ol_role ? ol_role : 1;
        xp[6] = (u8)(g_ol_code & 0xFF); xp[7] = (u8)(g_ol_code >> 8);
        u16 xport = hs((u16)(cfg_relay_port + 1));
        ol_send_raw(s, cfg_relay_ip, xport, xp, 8);
        ol_send_raw(s, cfg_relay_ip, xport, xp, 8);
    }
    return s;
}

void net_sock_close(int s) { if (s >= 0) sceNetInetClose(s); }

int net_sock_send(int s, int port, const void *data, int len) {
    struct sockaddr_in d;
    memset(&d, 0, sizeof(d));
    d.sin_len = sizeof(d); d.sin_family = AF_INET;
    if (g_ol_mode) {
        if (port == NET_XPORT) {
            if (!cfg_relay_ip) return -1;
            d.sin_addr.s_addr = cfg_relay_ip;
            d.sin_port = hs((u16)(cfg_relay_port + 1));
        } else {
            if (g_ol_state != OL_PAIRED) return 0;
            if (g_ol_p2p && ol_p2p_ip && ol_p2p_port) {
                d.sin_addr.s_addr = ol_p2p_ip;
                d.sin_port = ol_p2p_port;
            } else {
                d.sin_addr.s_addr = cfg_relay_ip;
                d.sin_port = hs(cfg_relay_port);
            }
        }
        return sceNetInetSendto(s, data, len, 0, (struct sockaddr *)&d, sizeof(d));
    }
    d.sin_port = hs((u16)(port + cfg_peer_off));
    u32 dst_ip = g_net_peer_ip ? g_net_peer_ip : (cfg_peer_ip ? cfg_peer_ip : 0xFFFFFFFFu);
    d.sin_addr.s_addr = dst_ip;
    return sceNetInetSendto(s, data, len, 0, (struct sockaddr *)&d, sizeof(d));
}

int net_sock_recv(int s, void *data, int maxlen) {   // >0 = bytes del compañero; 0 = nada
    for (int i = 0; i < 8; i++) {
        struct sockaddr_in f;
        socklen_t fl = sizeof(f);
        memset(&f, 0, sizeof(f));
        int n = (int)sceNetInetRecvfrom(s, data, maxlen, 0, (struct sockaddr *)&f, &fl);
        if (n <= 0) return 0;
        u32 ip = f.sin_addr.s_addr;
        if (g_ol_mode) {
            u32 mag = 0;
            if (n >= 8) memcpy(&mag, data, 4);
            if (mag == RBMO_MAGIC) { ol_handle_sig((const u8 *)data, n, ip, f.sin_port); continue; }
            if (g_ol_state != OL_PAIRED) continue;
            if (ip != cfg_relay_ip && ip != ol_p2p_ip) continue;
            if (ip == ol_p2p_ip && ip != cfg_relay_ip && f.sin_port == ol_p2p_port && !g_ol_p2p) {
                g_ol_p2p = 1; logf("online: paquete directo P2P recibido");
            }
            g_net_peer_ip = ip;
            peer_seen = sceKernelGetSystemTimeLow();
            return n;
        }
        // LAN: omitir nuestra propia difusión salvo 2 instancias locales con puertos distintos
        if (ip == g_net_my_ip && cfg_port_off == cfg_peer_off) continue;
        if (!g_net_peer_ip) {
            g_net_peer_ip = ip;
            const u8 *b = (const u8 *)&ip;
            logf("net: compañero en %d.%d.%d.%d", b[0], b[1], b[2], b[3]);
        } else if (ip != g_net_peer_ip) continue;
        peer_seen = sceKernelGetSystemTimeLow();
        return n;
    }
    return 0;
}

int net_send(const void *data, int len) {
    if (g_net_state != NET_READY || sock < 0) return -1;
    if (g_ol_mode && g_ol_state != OL_PAIRED) return 0;
    static u32 backoff_until;
    u32 now_us = sceKernelGetSystemTimeLow();
    if (backoff_until && (s32)(backoff_until - now_us) > 0) return 0;
    backoff_until = 0;
    int r = net_sock_send(sock, MP_PORT, data, len);
    static u32 last_log;
    if (r < 0) {
        int err = sceNetInetGetErrno();
        if (err == 105) backoff_until = now_us + 150000u;   // ENOBUFS: pausar 150 ms para vaciar mbufs en PSP real
        u32 now = now_us / 1000000;
        if (now != last_log) { last_log = now; logf("net: error al enviar %08x errno %d (len %d)", r, err, len); }
    }
    return r;
}

int net_recv(void *data, int maxlen) {
    if (g_net_state != NET_READY || sock < 0) return 0;
    return net_sock_recv(sock, data, maxlen);
}

static void do_connect(void) {
    g_net_state = NET_STARTING;
    if (!sceWlanGetSwitchState()) {
        g_net_state = NET_NO_WLAN;
        return;
    }
    g_net_state = NET_CONNECTING;
    if (!inet_up()) { g_net_state = NET_ERROR; return; }
    g_net_peer_ip = 0; peer_seen = 0;
    ol_need_reopen = 0;
    sock = net_sock_open(MP_PORT);
    logf("net: socket partida %d (modo %s)", sock, g_ol_mode ? "ONLINE" : "LAN");
    g_net_state = sock >= 0 ? NET_READY : NET_ERROR;
}

static void do_disconnect(void) {
    if (g_ol_mode && sock >= 0 && g_ol_code) ol_send_sig(OP_LEAVE, 0, g_ol_code, 0, 0);
    g_net_state = NET_OFF;
    g_net_peers = 0;
    net_sock_close(sock); sock = -1;
    g_net_peer_ip = 0;
    g_ol_state = OL_IDLE; g_ol_code = 0; g_ol_p2p = 0; ol_p2p_ip = 0; ol_p2p_port = 0;
    logf("net: desconectado");
}

static int net_thread(SceSize args, void *argp) {
    int tick = 0;
    sceKernelDelayThread(3000 * 1000);
    hooks_install_stubs();
    for (;;) {
        mp_watchdog();
        log_flush();
        fp_tick();
        if (want_on && ol_need_reopen && g_net_state == NET_READY) {
            ol_need_reopen = 0;
            net_sock_close(sock);
            sock = net_sock_open(MP_PORT);
            logf("net: socket reabierto %d (modo %s)", sock, g_ol_mode ? "ONLINE" : "LAN");
            if (sock < 0) g_net_state = NET_ERROR;
        }
        if (want_on && (g_net_state == NET_OFF || ((g_net_state == NET_NO_WLAN || g_net_state == NET_ERROR) && (tick % 30) == 0)))
            do_connect();
        if (!want_on && g_net_state != NET_OFF) do_disconnect();
        if (g_net_state == NET_READY)
            g_net_peers = g_net_peer_ip && sceKernelGetSystemTimeLow() - peer_seen < 3000000;
        tick++;
        sceKernelDelayThread(100 * 1000);
    }
    return 0;
}

int net_start(void) {
    SceUID th = sceKernelCreateThread("rbmulti_net", net_thread, 0x18, 0x4000, 0, 0);
    if (th < 0) return th;
    return sceKernelStartThread(th, 0, 0);
}
