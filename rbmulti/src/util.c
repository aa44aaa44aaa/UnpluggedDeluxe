#include "common.h"

void *memcpy(void *dst, const void *src, unsigned int n) {
    u8 *d = dst; const u8 *s = src;
    while (n--) *d++ = *s++;
    return dst;
}
void *memset(void *dst, int c, unsigned int n) {
    u8 *d = dst;
    while (n--) *d++ = (u8)c;
    return dst;
}
int memcmp(const void *a, const void *b, unsigned int n) {
    const u8 *p = a, *q = b;
    for (; n--; p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
unsigned int strlen(const char *s) {
    unsigned int n = 0;
    while (s[n]) n++;
    return n;
}
char *strncpy(char *dst, const char *src, unsigned int n) {
    unsigned int i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

// printf mínimo: %d %u %x %08x %s %c %% (con ancho y relleno de ceros)
int mini_vsnprintf(char *buf, int size, const char *fmt, va_list ap) {
    int n = 0;
#define PUT(ch) do { if (n < size - 1) buf[n] = (ch); n++; } while (0)
    for (; *fmt; fmt++) {
        if (*fmt != '%') { PUT(*fmt); continue; }
        fmt++;
        int zero = 0, width = 0;
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        char tmp[16]; int len = 0;
        switch (*fmt) {
        case 'd': case 'u': {
            int v = va_arg(ap, int); unsigned int u = (unsigned int)v; int neg = 0;
            if (*fmt == 'd' && v < 0) { neg = 1; u = (unsigned int)(-v); }
            do { tmp[len++] = '0' + (u % 10); u /= 10; } while (u);
            if (neg) tmp[len++] = '-';
            break;
        }
        case 'x': case 'X': {
            unsigned int u = va_arg(ap, unsigned int);
            do { tmp[len++] = "0123456789abcdef"[u & 15]; u >>= 4; } while (u);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int l = (int)strlen(s);
            for (int i = l; i < width; i++) PUT(' ');
            while (*s) PUT(*s++);
            continue;
        }
        case 'c': PUT((char)va_arg(ap, int)); continue;
        case '%': PUT('%'); continue;
        default: PUT('?'); continue;
        }
        for (int i = len; i < width; i++) PUT(zero ? '0' : ' ');
        while (len) PUT(tmp[--len]);
    }
#undef PUT
    if (size > 0) buf[n < size ? n : size - 1] = 0;
    return n;
}

int mini_snprintf(char *buf, int size, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = mini_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

// ---- log: anillo en memoria que el hilo de red vuelca a fichero ----
#define LOGBUF 2048
char g_logbuf[LOGBUF];
volatile u32 g_log_w, g_log_r;
static int log_first = 1;

volatile int g_log_sync;
static void log_flush_now(void);

void logf(const char *fmt, ...) {
    char line[200];
    int n = mini_snprintf(line, sizeof(line), "[%6u] ", sceKernelGetSystemTimeLow() / 1000);
    va_list ap; va_start(ap, fmt);
    n += mini_vsnprintf(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
    line[n++] = '\n';
    int intr = sceKernelCpuSuspendIntr();
    for (int i = 0; i < n; i++) g_logbuf[(g_log_w + i) % LOGBUF] = line[i];
    g_log_w += n;
    sceKernelCpuResumeIntr(intr);
    if (g_log_sync) log_flush_now();
}

void log_flush(void) { if (!g_log_sync) log_flush_now(); }   // desde el hilo de red

char g_plugin_dir[160] = PLUGIN_DIR_DEFAULT;

void plugin_dir_init(SceSize args, void *argp) {
    if (args > 0 && argp) {
        const char *s = (const char *)argp;
        int len = 0, last_slash = -1;
        while (len < (int)sizeof(g_plugin_dir) - 2 && s[len] && s[len] != '|') {
            g_plugin_dir[len] = s[len];
            if (s[len] == '/') last_slash = len;
            len++;
        }
        g_plugin_dir[len] = 0;
        if (last_slash >= 0) {
            g_plugin_dir[last_slash + 1] = 0;
            return;
        }
    }
    strncpy(g_plugin_dir, PLUGIN_DIR_DEFAULT, sizeof(g_plugin_dir) - 1);
    g_plugin_dir[sizeof(g_plugin_dir) - 1] = 0;
}

void plugin_path(char *out, int out_sz, const char *file) {
    mini_snprintf(out, out_sz, "%s%s", g_plugin_dir, file);
}

static void log_flush_now(void) {
    u32 w = g_log_w, r = g_log_r;
    if (w == r) return;
    if (w - r > LOGBUF) r = w - LOGBUF;
    char lpath[192];
    plugin_path(lpath, sizeof(lpath), "log.txt");
    int fd = sceIoOpen(lpath, PSP_O_WRONLY | PSP_O_CREAT | (log_first ? PSP_O_TRUNC : PSP_O_APPEND), 0777);
    log_first = 0;
    g_log_r = w;
    if (fd < 0) return;
    while ((s32)(w - r) > 0) {
        u32 off = r % LOGBUF;
        u32 n = w - r;
        if (n > LOGBUF - off) n = LOGBUF - off;
        sceIoWrite(fd, g_logbuf + off, n);
        r += n;
    }
    sceIoClose(fd);
}

u32 rnd32(void) {
    static u32 s;
    if (!s) s = sceKernelGetSystemTimeLow() | 1;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s ^ sceKernelGetSystemTimeLow();
}
