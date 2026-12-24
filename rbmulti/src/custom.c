// Canciones custom: huella (partitura + audio) para comprobar que las dos consolas tienen LA MISMA canción,
// envío de la canción al invitado y lista de canciones recibidas (quedárselas o borrarlas).
#include "common.h"
#include <pspiofilemgr.h>
#include <pspwlan.h>

#define MUSIC "ms0:/PSP/GAME/ULUS10418/CUSTOMS/"
#define LEGACY_MUSIC "ms0:/PSP/GAME/ULUS10418/MUSIC/"
static u32 tab[256];
static u32 crc_add(u32 c, const u8 *p, int n) {
    if (!tab[1]) for (u32 i = 0; i < 256; i++) {
        u32 x = i;
        for (int k = 0; k < 8; k++) x = x & 1 ? 0xEDB88320u ^ (x >> 1) : x >> 1;
        tab[i] = x;
    }
    while (n--) c = tab[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c;
}

// ---- huella: la pide el hilo del juego y la calcula el de red (leer ficheros no puede frenar la imagen) ----
static char want[FP_NAME], work[FP_NAME];
static volatile u32 result, want_rev, done_rev;
static u8 buf[4096] __attribute__((aligned(64)));

static int name_ok(const char *s) {        // solo un nombre de carpeta: llega por la red
    int n = 0;
    for (; s[n]; n++) {
        char c = s[n];
        if (n >= FP_NAME - 1) return 0;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return n > 0;
}
u32 fp_get(const char *folder) {           // FP_WAIT mientras se calcula
    if (!name_ok(folder)) return FP_NONE;   // así no es una custom
    if (memcmp(folder, want, strlen(folder) + 1)) {
        int it = sceKernelCpuSuspendIntr();
        strncpy(want, folder, FP_NAME); want_rev++;
        sceKernelCpuResumeIntr(it);
        return FP_WAIT;
    }
    return done_rev == want_rev ? result : FP_WAIT;
}
void fp_reset(void) { want_rev++; }        // volver a leer (la canción puede haber cambiado)

#define NFILES 4
static const char *const f_suf[NFILES] = {".rbu", ".ATM", "_PREVIEW.AT3", 0};   // el 3 es BEATMATCH.STR.EDAT (sin prefijo)

static u16 fnv1a_16_ci(const char *s) {
    u32 h = 2166136261u;
    for (; *s; s++) {
        u8 c = (u8)*s;
        if (c >= 'A' && c <= 'Z') c += 32;
        h ^= c; h *= 16777619u;
    }
    return (u16)((h >> 16) ^ (h & 0xFFFFu));
}

// Reproduces UnpluggedDeluxe's deterministic 18-char uppercase virtual ID for long CUSTOMS/ folder names
static void folder_to_vid_upper(const char *folder, char *out, int out_sz) {
    char full[64];
    int pos = 0;
    if (!folder || !folder[0] || out_sz < 8) { out[0] = 0; return; }
    if (folder[0] != 'z' && folder[0] != 'Z') full[pos++] = 'Z';
    for (int i = 0; folder[i] && pos < (int)sizeof(full) - 1; i++) {
        char c = folder[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) full[pos++] = c;
    }
    full[pos] = 0;
    int cap = out_sz - 1 < 18 ? out_sz - 1 : 18;
    if (pos <= cap) { memcpy(out, full, pos + 1); return; }
    static const char HEX[] = "0123456789ABCDEF";
    u16 h16 = fnv1a_16_ci(folder);
    int pre = cap - 4;
    memcpy(out, full, pre);
    out[pre + 0] = HEX[(h16 >> 12) & 0xF];
    out[pre + 1] = HEX[(h16 >> 8) & 0xF];
    out[pre + 2] = HEX[(h16 >> 4) & 0xF];
    out[pre + 3] = HEX[h16 & 0xF];
    out[pre + 4] = 0;
}

static int streq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

static int open_in_folder(const char *base, const char *pre, const char *dir_nm, int k, char *out_path, int out_sz) {
    static const char *const suf_hi[NFILES] = {".RBU", ".ATM", "_PREVIEW.AT3", 0};
    for (int si = 0; si < (k == 0 ? 2 : 1); si++) {
        const char *sf = (si == 1) ? suf_hi[k] : f_suf[k];
        if (sf) mini_snprintf(out_path, out_sz, "%s%s%s/%s%s", base, pre, dir_nm, dir_nm, sf);
        else    mini_snprintf(out_path, out_sz, "%s%s%s/BEATMATCH.STR.EDAT", base, pre, dir_nm);
        int fd = sceIoOpen(out_path, PSP_O_RDONLY, 0);
        if (fd >= 0) return fd;
    }
    return -1;
}

static int open_custom_file(const char *pre, const char *f, int k, char *out_path, int out_sz) {
    // 1. Direct lookup: CUSTOMS/<pre><f>/, CUSTOMS/<pre><f_without_Z>/, and legacy MUSIC/
    const char *bases[2] = { MUSIC, LEGACY_MUSIC };
    const char *f_noz = (pre[0] == 0 && (f[0] == 'Z' || f[0] == 'z') && f[1]) ? (f + 1) : 0;
    const char *names[2] = { f, f_noz };
    for (int bi = 0; bi < (pre[0] ? 1 : 2); bi++) {
        for (int ni = 0; ni < (f_noz ? 2 : 1); ni++) {
            int fd = open_in_folder(bases[bi], pre, names[ni], k, out_path, out_sz);
            if (fd >= 0) return fd;
        }
    }
    // 2. Fallback for UnpluggedDeluxe shortened 18-char virtual IDs (e.g. Z21STCENTURYSC7403 -> 21STCENTURYSCHIZOIDMAN)
    if (pre[0] == 0) {
        static SceIoDirent de;
        int d = sceIoDopen(MUSIC);
        if (d >= 0) {
            int fd = -1;
            memset(&de, 0, sizeof(de));
            while (sceIoDread(d, &de) > 0) {
                if (de.d_name[0] != '.' && memcmp(de.d_name, "TMP_", 4) != 0 && memcmp(de.d_name, "COPIA_", 6) != 0) {
                    char vid[24];
                    folder_to_vid_upper(de.d_name, vid, sizeof(vid));
                    if (streq_ci(vid, f)) {
                        fd = open_in_folder(MUSIC, "", de.d_name, k, out_path, out_sz);
                        break;
                    }
                }
                memset(&de, 0, sizeof(de));
            }
            sceIoDclose(d);
            if (fd >= 0) return fd;
        }
    }
    return -1;
}

static u32 compute_in(const char *pre, const char *f) {
    char path[192]; u8 buf[1024]; u32 c = 0xFFFFFFFFu; int n;
    int fd = open_custom_file(pre, f, 0, path, sizeof(path));
    if (fd < 0) return FP_NONE;            // oficial, o no está
    while ((n = sceIoRead(fd, buf, sizeof(buf))) > 0) c = crc_add(c, buf, n);
    sceIoClose(fd);
    fd = open_custom_file(pre, f, 1, path, sizeof(path));
    if (fd < 0) return FP_NONE;
    u32 size = (u32)sceIoLseek32(fd, 0, PSP_SEEK_END);
    c = crc_add(c, (u8 *)&size, 4);
    for (u32 i = 0; i < 64; i++) {         // 64 trozos repartidos por todo el audio
        u32 off = size > sizeof(buf) ? (size - sizeof(buf)) / 63 * i : 0;
        sceIoLseek32(fd, off, PSP_SEEK_SET);
        n = sceIoRead(fd, buf, sizeof(buf));
        if (n > 0) c = crc_add(c, buf, n);
    }
    sceIoClose(fd);
    c = ~c;
    return c <= FP_NONE ? c + 16 : c;
}
static u32 compute(const char *f) { return compute_in("", f); }
static void apply_tick(void);
void fp_tick(void) {                       // hilo de red
    apply_tick();
    if (done_rev == want_rev || !want[0]) return;
    int it = sceKernelCpuSuspendIntr();
    u32 r = want_rev; memcpy(work, want, FP_NAME);
    sceKernelCpuResumeIntr(it);
    u32 t = sceKernelGetSystemTimeLow(), v = compute(work);
    logf("huella %s = %08x (%d ms)", work, v, (sceKernelGetSystemTimeLow() - t) / 1000);
    result = v; done_rev = r;
}

// ---- rutas ----
// Carpetas dentro de CUSTOMS (UnpluggedDeluxe ignora TMP_ y COPIA_):
//   TMP_X   = lo que se está recibiendo     COPIA_X = la versión que ya tenía el jugador     X = la que se usa
static void p_dir(char *o, const char *pre, const char *x) { mini_snprintf(o, 192, MUSIC "%s%s", pre, x); }
static void p_file(char *o, const char *pre, const char *x, int k) {
    if (f_suf[k]) mini_snprintf(o, 192, MUSIC "%s%s/%s%s", pre, x, x, f_suf[k]);
    else mini_snprintf(o, 192, MUSIC "%s%s/BEATMATCH.STR.EDAT", pre, x);
}
static int exists(const char *pre, const char *x) {
    static SceIoStat st; char p[192]; p_dir(p, pre, x);
    memset(&st, 0, sizeof(st));
    return sceIoGetstat(p, &st) >= 0;
}
static int ren(const char *pa, const char *x, const char *pb) {     // sceIoRename: el destino es solo el nombre nuevo
    char a[192], b[192]; p_dir(a, pa, x); mini_snprintf(b, sizeof(b), "%s%s", pb, x);
    int r = sceIoRename(a, b);
    logf("custom: %s%s -> %s : %08x", pa, x, b, r);
    return r >= 0;
}
static void rm_dir(const char *pre, const char *x) {                // solo sus ficheros y la carpeta vacía
    char p[192], d[192];
    if (!name_ok(x)) return;
    for (int k = 0; k < NFILES; k++) { p_file(p, pre, x, k); sceIoRemove(p); }
    p_dir(d, pre, x);
    int r = sceIoRmdir(d);
    logf("custom: borrada %s%s : %08x", pre, x, r);
}

// ---- lista de recibidas (en disco: sobrevive a un corte) ----
Recv g_recv[RECV_MAX]; volatile int g_recv_n;
#define RMAGIC 0x31564352
static int rec_save(void) {
    char rpath[192];
    plugin_path(rpath, sizeof(rpath), "recibidas.bin");
    int fd = sceIoOpen(rpath, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return 0;
    u32 h[2] = {RMAGIC, g_recv_n};
    int n = g_recv_n * (int)sizeof(Recv), ok = sceIoWrite(fd, h, 8) == 8 && sceIoWrite(fd, g_recv, n) == n;
    sceIoClose(fd);
    return ok;
}
static void rec_drop(int i) {
    for (; i + 1 < g_recv_n; i++) g_recv[i] = g_recv[i + 1];
    g_recv_n--;
    rec_save();
}
// Al arrancar: cargar la lista y deshacer un cambio a medias (si falta X y está COPIA_X, la del jugador vuelve a su sitio).
void recv_boot(void) {
    u32 h[2];
    char rpath[192];
    plugin_path(rpath, sizeof(rpath), "recibidas.bin");
    int fd = sceIoOpen(rpath, PSP_O_RDONLY, 0);
    if (fd >= 0) {
        if (sceIoRead(fd, h, 8) == 8 && h[0] == RMAGIC && h[1] <= RECV_MAX &&
            sceIoRead(fd, g_recv, h[1] * sizeof(Recv)) == (int)(h[1] * sizeof(Recv))) g_recv_n = (int)h[1];
        sceIoClose(fd);
    }
    crc_add(0, buf, 0);                               // la tabla, antes de que la usen dos hilos
    for (int pass = 0; pass < 8; pass++) {            // restos de una descarga cortada (TMP_*)
        static SceIoDirent de; char x[FP_NAME]; int found = 0;
        int d = sceIoDopen(MUSIC);
        if (d < 0) break;
        memset(&de, 0, sizeof(de));
        while (!found && sceIoDread(d, &de) > 0) {
            if (!memcmp(de.d_name, "TMP_", 4) && strlen(de.d_name) < FP_NAME) { strncpy(x, de.d_name + 4, FP_NAME); found = 1; }
            memset(&de, 0, sizeof(de));
        }
        sceIoDclose(d);
        if (!found) break;
        rm_dir("TMP_", x);
    }
    for (int i = g_recv_n - 1; i >= 0; i--) {
        Recv *r = &g_recv[i];
        r->folder[FP_NAME - 1] = r->title[FP_NAME - 1] = r->artist[FP_NAME - 1] = 0;
        if (!name_ok(r->folder)) { rec_drop(i); continue; }
        if (exists("TMP_", r->folder)) rm_dir("TMP_", r->folder);
        if (!exists("", r->folder)) {
            if (r->had_own && exists("COPIA_", r->folder)) ren("COPIA_", r->folder, "");
            rec_drop(i);
        }
    }
}
static Recv *rec_find(const char *x) {
    for (int i = 0; i < g_recv_n; i++) if (!memcmp(g_recv[i].folder, x, strlen(x) + 1)) return &g_recv[i];
    return 0;
}
// TMP_X está completa y comprobada: ponerla en su sitio sin perder nunca la del jugador.
static int commit(const char *x, u32 fp, u32 size) {
    Recv *r = rec_find(x);
    if (r && exists("", x)) {
        if (compute(x) != r->fp) return 0;            // la ha cambiado él: no la tocamos
        rm_dir("", x);
        if (exists("", x)) return 0;                  // no se pudo borrar del todo
        r->fp = fp; r->size = size;
        if (!rec_save()) return 0;
        return ren("TMP_", x, "");
    }
    if (r) rec_drop((int)(r - g_recv));
    if (g_recv_n >= RECV_MAX) return 0;
    int own = exists("", x);
    if (own && exists("COPIA_", x)) return 0;         // hay una copia de antes: mejor no seguir
    r = &g_recv[g_recv_n];
    memset(r, 0, sizeof(*r));
    strncpy(r->folder, x, FP_NAME - 1);
    char p[192]; p_file(p, "TMP_", x, 0);
    int fd = sceIoOpen(p, PSP_O_RDONLY, 0);
    if (fd >= 0) {
        if (sceIoRead(fd, buf, 100) == 100) { memcpy(r->title, buf + 4, FP_NAME - 1); memcpy(r->artist, buf + 52, FP_NAME - 1); }
        sceIoClose(fd);
    }
    r->fp = fp; r->size = size; r->had_own = own; r->keep = !own;
    g_recv_n++;
    if (!rec_save()) { g_recv_n--; return 0; }        // sin apuntarla no se toca nada
    if (own && !ren("", x, "COPIA_")) { rec_drop(g_recv_n - 1); return 0; }
    if (!ren("TMP_", x, "")) { if (own) ren("COPIA_", x, ""); rec_drop(g_recv_n - 1); return 0; }
    return 1;
}
// Aplicar lo elegido. La recibida solo se borra si sigue siendo exactamente la recibida.
volatile int g_recv_apply, g_recv_fail;
Recv g_recv_done[RECV_MAX]; volatile int g_recv_done_n;
static void apply_tick(void) {
    if (!g_recv_apply) return;
    g_recv_fail = 0; g_recv_done_n = 0;
    for (int i = g_recv_n - 1; i >= 0; i--) {
        Recv *r = &g_recv[i];
        int ok = 1;
        if (r->keep) { if (r->had_own && exists("COPIA_", r->folder)) { rm_dir("COPIA_", r->folder); ok = !exists("COPIA_", r->folder); } }
        else if (r->had_own && !exists("COPIA_", r->folder)) ok = 1;                         // X es la del jugador
        else if (exists("", r->folder) && compute(r->folder) != r->fp) { logf("custom: %s ha cambiado; no se borra", r->folder); }
        else {
            rm_dir("", r->folder);
            ok = !exists("", r->folder);
            if (ok && r->had_own) ok = ren("COPIA_", r->folder, "");
        }
        if (!ok) { g_recv_fail++; continue; }
        g_recv_done[g_recv_done_n++] = *r;
        rec_drop(i);
    }
    fp_reset();
    g_recv_apply = 0;
}

// ---- envío: ventana deslizante con acuses por trozo; cada fichero va en trozos de CH bytes ----
#define XPORT NET_XPORT
#define XMAG  0x32504D42
#define CH    1200
#define WIN   64
#define RTO   80000
#define XMAXF (64 * 1024 * 1024)
enum { XT_DATA, XT_ACK, XT_META, XT_HELLO };   // HELLO: el que recibe saluda primero (los v11 de antes lo ignoran)
typedef struct { u32 magic; u8 type, id, p0, p1; u32 seq, len, crc; u8 d[CH]; } XP;
#define XH ((int)(sizeof(XP) - CH))
static XP xp, xr;
static u32 fsize[NFILES], ffirst[NFILES + 1];
static char xfolder[FP_NAME];
static u32 xfp;
static u8 xid, xsend;
volatile int g_x_busy, g_x_stop, g_x_ok, g_x_done; volatile u32 g_x_cur, g_x_total;
int g_x_drop;                              // pruebas: perder 1 de cada N

static u32 layout(void) {                  // nº total de trozos; bytes totales en g_x_total
    u32 n = 0, b = 0;
    for (int k = 0; k < NFILES; k++) { ffirst[k] = n; n += (fsize[k] + CH - 1) / CH; b += fsize[k]; }
    ffirst[NFILES] = n; g_x_total = b;
    return n;
}
static int which(u32 seq) { int k = 0; while (k < NFILES - 1 && seq >= ffirst[k + 1]) k++; return k; }
static u32 clen(u32 seq, int k) { u32 o = (seq - ffirst[k]) * CH; return fsize[k] - o < CH ? fsize[k] - o : CH; }
static int fd_[NFILES];

static void xp_head(int type, u32 seq, u32 len) { xp.magic = XMAG; xp.type = type; xp.id = xid; xp.p0 = xp.p1 = 0; xp.seq = seq; xp.len = len; xp.crc = 0; }
static void send_ack(int s, u32 base, const u8 *got) {             // base + mapa de los 64 siguientes
    xp_head(XT_ACK, base, 8);
    memset(xp.d, 0, 8);
    for (int i = 0; i < WIN; i++) if (got[(base + i) % WIN]) xp.d[i >> 3] |= 1 << (i & 7);
    net_sock_send(s, XPORT, &xp, XH + 8);
}
static int recv_one(int s) {
    int len = net_sock_recv(s, &xr, sizeof(XP));
    if (len <= 0) return 0;
    if (len < XH || xr.magic != XMAG || xr.id != xid || xr.len > CH || len < XH + (int)xr.len) return -1;
    return 1;
}

static int do_send(int s) {
    char p[192];
    for (int k = 0; k < NFILES; k++) {
        fd_[k] = open_custom_file("", xfolder, k, p, sizeof(p));
        fsize[k] = fd_[k] >= 0 ? (u32)sceIoLseek32(fd_[k], 0, PSP_SEEK_END) : 0;
    }
    u32 total = layout(), base = 0, next = 0, sent = 0, resent = 0;
    static u32 when[WIN]; static u8 okc[WIN];
    memset(okc, 0, sizeof(okc));
    u32 t0 = sceKernelGetSystemTimeLow(), last = t0, lmeta = 0; int started = 0;
    while (!g_x_stop) {
        u32 now = sceKernelGetSystemTimeLow(); int got = 0, r;
        for (int i = 0; i < 64 && (r = recv_one(s)); i++) {
            if (r < 0 || xr.type != XT_ACK || xr.seq > total || xr.seq < base || xr.len < 8) continue;
            started = 1; got = 1; last = now;
            while (base < xr.seq) { okc[base % WIN] = 0; base++; }
            if (next < base) next = base;
            for (int b = 0; b < WIN; b++) if (xr.d[b >> 3] & (1 << (b & 7))) okc[(base + b) % WIN] = 1;
        }
        if (base == total && started) break;
        if (now - last > 10000000) { logf("envio: sin respuesta"); return 0; }
        if (!started) {
            if (now - lmeta > 100000) { lmeta = now; xp_head(XT_META, total, 16); memcpy(xp.d, fsize, 16); net_sock_send(s, XPORT, &xp, XH + 16); }
        } else {
            int room = 24;
            for (u32 q = base; q < base + WIN && q < total && room; q++) {
                if (q < next ? (okc[q % WIN] || now - when[q % WIN] < RTO) : 0) continue;
                int k = which(q); u32 n = clen(q, k);
                sceIoLseek32(fd_[k], (q - ffirst[k]) * CH, PSP_SEEK_SET);
                xp_head(XT_DATA, q, n);
                if (sceIoRead(fd_[k], xp.d, n) != (int)n) { logf("envio: no se puede leer"); return 0; }
                xp.crc = crc_add(0xFFFFFFFFu, xp.d, n);
                if (q >= next) { next = q + 1; okc[q % WIN] = 0; } else resent++;
                when[q % WIN] = now; sent++; room--;
                if (g_x_drop && sent % g_x_drop == 0) continue;
                if (net_sock_send(s, XPORT, &xp, XH + n) < 0) { when[q % WIN] = now - RTO; break; }
            }
        }
        g_x_cur = (u32)((u64)g_x_total * base / (total ? total : 1));
        if (!got) sceKernelDelayThread(1000);
    }
    u32 ms = (sceKernelGetSystemTimeLow() - t0) / 1000 + 1;
    logf("envio: %s %d/%d trozos, %d bytes en %d ms, %d KB/s, repetidos %d", base == total ? "completo" : "cortado", base, total, g_x_total, ms, g_x_total / ms, resent);
    return base == total;
}
static int do_recv(int s) {
    char p[192]; static u8 got_[WIN];
    memset(got_, 0, sizeof(got_));
    if (exists("TMP_", xfolder)) rm_dir("TMP_", xfolder);
    u32 total = 0, base = 0, t0 = sceKernelGetSystemTimeLow(), last = t0, lack = t0, lhello = t0 - 250000; int begun = 0, dirty = 0, r;
    while (!g_x_stop) {
        u32 now = sceKernelGetSystemTimeLow(); int any = 0;
        // Hasta que llega la cabecera hay que hablar primero: el cortafuegos de Windows solo deja entrar en este puerto
        // las respuestas a algo que haya salido de él.
        if (!begun && now - lhello >= 250000) { lhello = now; xp_head(XT_HELLO, 0, 0); net_sock_send(s, XPORT, &xp, XH); }
        for (int i = 0; i < 64 && (r = recv_one(s)); i++) {
            if (r < 0) continue;
            any = 1;
            if (xr.type == XT_META && !begun && xr.len == 16) {
                memcpy(fsize, xr.d, 16);
                for (int k = 0; k < NFILES; k++) if (fsize[k] > XMAXF) return 0;
                if (!fsize[0] || !fsize[1]) return 0;    // 0-DLC: solo partitura (.rbu) y audio (.ATM) son obligatorios
                total = layout();
                if (total != xr.seq) return 0;
                sceIoMkdir("ms0:/PSP/GAME/ULUS10418", 0777);
                sceIoMkdir("ms0:/PSP/GAME/ULUS10418/CUSTOMS", 0777);
                p_dir(p, "TMP_", xfolder);
                if (sceIoMkdir(p, 0777) < 0) { logf("recibo: no se puede crear la carpeta"); return 0; }
                for (int k = 0; k < NFILES; k++) if (fsize[k]) {
                    if (k == 3) { fd_[k] = -1; continue; } // 0-DLC: omitir escritura de BEATMATCH.STR.EDAT (ahorra 6 MB)
                    p_file(p, "TMP_", xfolder, k);
                    fd_[k] = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
                    if (fd_[k] < 0) return 0;
                }
                begun = 1; t0 = last = now; send_ack(s, 0, got_); lack = now;
            } else if (xr.type == XT_DATA && begun) {
                dirty++;
                if (xr.seq < base || xr.seq >= base + WIN || xr.seq >= total || got_[xr.seq % WIN]) continue;
                int k = which(xr.seq); u32 n = clen(xr.seq, k);
                if (xr.len != n || crc_add(0xFFFFFFFFu, xr.d, n) != xr.crc) continue;
                if (fd_[k] >= 0) {
                    sceIoLseek32(fd_[k], (xr.seq - ffirst[k]) * CH, PSP_SEEK_SET);
                    if (sceIoWrite(fd_[k], xr.d, n) != (int)n) { logf("recibo: no se puede escribir (sin sitio?)"); return 0; }
                }
                got_[xr.seq % WIN] = 1; last = now;
                while (base < total && got_[base % WIN]) { got_[base % WIN] = 0; base++; }
            }
        }
        if (begun && (dirty >= 6 || (dirty && !any) || now - lack > 30000)) { send_ack(s, base, got_); lack = now; dirty = 0; }
        if (begun) g_x_cur = (u32)((u64)g_x_total * base / total);
        if (begun && base == total) break;
        if (now - last > 10000000) { logf("recibo: sin datos"); return 0; }
        if (!any) sceKernelDelayThread(1000);
    }
    if (g_x_stop || base != total || !begun) return 0;
    for (int i = 0; i < 8; i++) { send_ack(s, total, got_); sceKernelDelayThread(20000); }   // por si se pierde el último
    for (int k = 0; k < NFILES; k++) if (fd_[k] >= 0) { sceIoClose(fd_[k]); fd_[k] = -1; }
    u32 fp = compute_in("TMP_", xfolder);
    u32 ms = (sceKernelGetSystemTimeLow() - t0) / 1000 + 1;
    logf("recibo: %d bytes en %d ms, huella %08x (esperada %08x)", g_x_total, ms, fp, xfp);
    if (fp != xfp) return 0;
    return commit(xfolder, fp, g_x_total);
}
static int xfer_thread(SceSize a, void *arg) {
    for (int k = 0; k < NFILES; k++) fd_[k] = -1;
    int s = net_sock_open(XPORT), ok = 0;
    if (s >= 0) ok = xsend ? do_send(s) : do_recv(s);
    else logf("envio: sin socket %08x", s);
    for (int k = 0; k < NFILES; k++) if (fd_[k] >= 0) sceIoClose(fd_[k]);
    net_sock_close(s);
    if (!xsend && !ok) { if (exists("TMP_", xfolder)) rm_dir("TMP_", xfolder); }
    fp_reset();
    g_x_ok = ok; g_x_done = 1; g_x_busy = 0;
    return sceKernelExitDeleteThread(0);
}
int xfer_start(int send, int id, const char *folder, u32 fp) {
    if (g_x_busy || g_net_state != NET_READY || !name_ok(folder) || strlen(folder) > 40 || (folder[0] != 'Z' && folder[0] != 'z')) return 0;
    g_x_busy = 1; g_x_stop = 0; g_x_ok = 0; g_x_done = 0; g_x_cur = 0; g_x_total = 0;
    xsend = send; xid = (u8)id; xfp = fp;
    strncpy(xfolder, folder, FP_NAME);
    int th = sceKernelCreateThread("rbmulti_xfer", xfer_thread, 0x28, 0x4000, 0, 0);
    if (th < 0 || sceKernelStartThread(th, 0, 0) < 0) { g_x_busy = 0; return 0; }
    return 1;
}

// ---- puerta a rbcustoms (hook.S de rbcustoms): que vuelva a leer una carpeta ----
int call16(void *fn, void *self, int a1, int a2, int a3, int t0, int t1, int t2, float f12, float f13);
static u32 api(void) {
    u32 ins = R32(0x08A2E7C4);
    if ((ins >> 26) != 3) return 0;
    u32 t = 0x08000000u | ((ins & 0x03FFFFFFu) << 2);
    if (t < 0x08800000u || t >= 0x0FC00000u || R32(t - 8) != 0x41434252u) return 0;
    return R32(t - 4);
}
int customs_ready(void) { return api() != 0; }
int customs_refresh(const char *folder) {      // hilo del juego. 1 = lista, 2 = apuntada, 0 = no
    u32 f = api();
    return f ? call16((void *)f, (void *)folder, 0, 0, 0, 0, 0, 0, 0, 0) : 0;
}
