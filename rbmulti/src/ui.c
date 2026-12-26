// Overlay: una lista GE propia (rectángulos y texto) que se encola justo antes de sceDisplaySetFrameBuf.
#include "common.h"
#include "font.h"
#include "icons.h"
#include "title.h"
#include "neon.h"
#include "intro_tex.h"

typedef struct {
    u16 u, v;
    u32 color;
    s16 x, y, z, pad;
} Vtx;   // GE_VTYPE: tex 16 bit | color 8888 | pos 16 bit | through

#define MAX_VTX  3000
#define MAX_CMD  1600
// La lista se construye en el hilo principal (ui_begin…ui_end) y se encola en ui_flip, que corre dentro de la
// interrupción de vblank / con interrupciones desactivadas (ahí NO se puede esperar a la GPU ni usar Save/RestoreContext).
// Triple búfer: el que construyo, el publicado y el que puede estar ejecutando la GPU. Cada lista lleva su contexto
// (la GPU guarda el estado al empezarla y lo restaura al acabar, sin carreras con las listas del juego).
#define NBUF 3
#define LIST_MAX (64 + MAX_CMD)
typedef struct {
    Vtx vtx[MAX_VTX];
    u32 list[LIST_MAX];
    PspGeContext ctx;
} OvBuf;
static OvBuf ovb[NBUF] __attribute__((aligned(64)));
static volatile int ov_pub = -1, ov_fly = -1;    // publicado (listo para encolar) / último encolado
static int ov_build;
static Vtx *vtx = ovb[0].vtx;
static u32 cmd[MAX_CMD] __attribute__((aligned(16)));
static u32 clut[16] __attribute__((aligned(16)));
static int nvtx, ncmd, overflow;
static int tex_on = -1, shade = -1, tex_cur;   // tex_cur: 0 = fuente, 1 = iconos, 2 = textura del juego, 3 = títulos
static int title_style = -1;                   // paleta de títulos cargada (tex_cur == 3)
static u32 ext_pix, ext_pal;                   // textura y paleta del juego activas (tex_cur == 2)
static int ext_lin = -1, gspr0 = -1;

#define GE(op, arg) do { if (ncmd < MAX_CMD - 8) cmd[ncmd++] = ((u32)(op) << 24) | ((u32)(arg) & 0xFFFFFF); else overflow = 1; } while (0)

static void set_mode(int tex, int gouraud) {
    if (tex != tex_on) { GE(0x1E, tex); tex_on = tex; }
    if (gouraud != shade) { GE(0x50, gouraud); shade = gouraud; }
}

static void draw(int prim, Vtx *v, int n) {
    if (ncmd + 3 > MAX_CMD - 8) { overflow = 1; return; }   // la orden entera o nada (nunca media)
    GE(0x10, ((u32)v >> 8) & 0xF0000);   // BASE
    GE(0x01, (u32)v);                    // VADDR
    GE(0x04, (prim << 16) | n);          // PRIM
}

void ui_begin(void) {
    int pub = ov_pub, fly = ov_fly;
    ov_build = 0;
    while (ov_build == pub || ov_build == fly) ov_build++;
    vtx = ovb[ov_build].vtx;
    nvtx = 0; ncmd = 0; overflow = 0; tex_on = -1; shade = -1; tex_cur = 0; ext_pix = 0; ext_pal = 0; ext_lin = -1; gspr0 = -1;
}

// Cambia la textura activa dentro de la lista (la lista empieza con la fuente).
static void use_tex(int t) {
    if (t == tex_cur) return;
    if (tex_cur == 2 || tex_cur == 3) {                // venía de otra paleta/formato: vuelve la nuestra
        GE(0xB0, (u32)clut); GE(0xB1, ((u32)clut >> 8) & 0xF0000); GE(0xC4, 2);
        GE(0xC3, 4); GE(0xC2, 0);
    }
    const unsigned char *p = t ? icon_tex : font_tex;
    GE(0xA0, (u32)p);
    GE(0xA8, (((u32)p >> 8) & 0xF0000) | 256);
    GE(0xB8, (7 << 8) | 8);                            // los dos atlas son de 256x128
    GE(0xC6, t ? 0x0101 : 0);                          // iconos con filtro lineal (se escalan)
    GE(0xCB, 0);
    tex_cur = t;
}

// Icono id (32x32 en el atlas) en x,y con tamaño size, teñido con el color c.
void ui_icon(int x, int y, int size, int id, u32 c) {
    if (nvtx + 2 > MAX_VTX || id < 0 || id > 31) return;
    use_tex(1);
    Vtx *v = &vtx[nvtx];
    int tu = (id & 7) * 32, tv = (id >> 3) * 32;
    v[0].u = tu; v[0].v = tv; v[0].color = c; v[0].x = x; v[0].y = y; v[0].z = 0;
    v[1].u = tu + 32; v[1].v = tv + 32; v[1].color = c; v[1].x = x + size; v[1].y = y + size; v[1].z = 0;
    nvtx += 2;
    set_mode(1, 0);
    draw(6, v, 2);
}

// Textura del propio juego, 32x32 CLUT4 con su paleta (16 colores 8888), en x,y con tamaño size, teñida con c.
// (A 32 px de ancho y 4 bits por píxel la disposición "swizzled" del PSP es igual que la lineal.)
void ui_game_tex32(int x, int y, int size, u32 pix, u32 pal, u32 c) {
    if (nvtx + 2 > MAX_VTX || !valid_ptr(pix) || !valid_ptr(pal)) return;
    if (tex_cur != 2 || ext_pix != pix || ext_pal != pal || ext_lin != 1) {
        GE(0xC3, 4); GE(0xC2, 0);
        GE(0xA0, pix);
        GE(0xA8, ((pix >> 8) & 0xF0000) | 32);
        GE(0xB8, (5 << 8) | 5);                        // 32 x 32
        GE(0xC6, 0x0101);                              // filtro lineal
        GE(0xB0, pal); GE(0xB1, (pal >> 8) & 0xF0000); GE(0xC4, 2);
        GE(0xCB, 0);
        tex_cur = 2; ext_pix = pix; ext_pal = pal; ext_lin = 1;
    }
    Vtx *v = &vtx[nvtx];
    v[0].u = 0; v[0].v = 0; v[0].color = c; v[0].x = x; v[0].y = y; v[0].z = 0;
    v[1].u = 32; v[1].v = 32; v[1].color = c; v[1].x = x + size; v[1].y = y + size; v[1].z = 0;
    nvtx += 2;
    set_mode(1, 0);
    draw(6, v, 2);
}

static int next_glyph(const u8 **ps);
// Textura del juego de cualquier tamaño (potencias de 2): bits 4 (CLUT4) u 8 (CLUT8), swz = disposición «swizzled»;
// pal = paleta 8888 (la del juego o una nuestra, ya escrita en memoria). Se dibuja el trozo u0..u1 × v0..v1.
// Enlaza una textura del juego en la GE (con caché para no repetir comandos al dibujar azulejos o glifos).
void ui_game_tex_bind(u32 pix, u32 pal, int tw_log2, int th_log2, int bits, int swz, int linear) {
    if (!valid_ptr(pix) || !valid_ptr(pal)) return;
    if (tex_cur == 2 && ext_pix == pix && ext_pal == pal && ext_lin == linear) return;
    GE(0xC3, bits == 8 ? 5 : 4);
    GE(0xC2, swz ? 1 : 0);
    GE(0xA0, pix);
    GE(0xA8, ((pix >> 8) & 0xF0000) | (1 << tw_log2));
    GE(0xB8, (th_log2 << 8) | tw_log2);
    GE(0xC6, linear ? 0x0101 : 0x0000);
    GE(0xB0, pal); GE(0xB1, (pal >> 8) & 0xF0000); GE(0xC4, bits == 8 ? 32 : 2);
    GE(0xCB, 0);
    tex_cur = 2; ext_pix = pix; ext_pal = pal; ext_lin = linear;
}
void ui_game_tex_spr(int x, int y, int w, int h, int u0, int v0, int u1, int v1, u32 c) {
    if (nvtx + 2 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    v[0].u = (u16)u0; v[0].v = (u16)v0; v[0].color = c; v[0].x = (s16)x; v[0].y = (s16)y; v[0].z = 0;
    v[1].u = (u16)u1; v[1].v = (u16)v1; v[1].color = c; v[1].x = (s16)(x + w); v[1].y = (s16)(y + h); v[1].z = 0;
    nvtx += 2;
    set_mode(1, 0);
    draw(6, v, 2);
}
void ui_game_tex_spr_begin(void) { gspr0 = nvtx; }
void ui_game_tex_spr_add(int x, int y, int w, int h, int u0, int v0, int u1, int v1, u32 c) {
    if (gspr0 < 0 || nvtx + 2 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    v[0].u = (u16)u0; v[0].v = (u16)v0; v[0].color = c; v[0].x = (s16)x; v[0].y = (s16)y; v[0].z = 0;
    v[1].u = (u16)u1; v[1].v = (u16)v1; v[1].color = c; v[1].x = (s16)(x + w); v[1].y = (s16)(y + h); v[1].z = 0;
    nvtx += 2;
}
void ui_game_tex_spr_end(void) {
    if (gspr0 < 0) return;
    int n = nvtx - gspr0;
    if (n > 0) { set_mode(1, 0); draw(6, &vtx[gspr0], n); }
    gspr0 = -1;
}
// Cuadrilátero texturizado arbitrario (esquinas TL, TR, BL, BR en tira de triángulos: soporta volteos, giros y curvas).
void ui_game_tex_quad(const short xy[8], const short uv[8], u32 c) {
    if (nvtx + 4 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    for (int i = 0; i < 4; i++) {
        v[i].u = (u16)uv[i * 2]; v[i].v = (u16)uv[i * 2 + 1];
        v[i].color = c; v[i].x = xy[i * 2]; v[i].y = xy[i * 2 + 1]; v[i].z = 0;
    }
    nvtx += 4;
    set_mode(1, 0);
    draw(4, v, 4);
}
void ui_game_tex(int x, int y, int w, int h, int u0, int v0, int u1, int v1, u32 pix, u32 pal, int tw_log2, int th_log2,
                 int bits, int swz, u32 c) {
    if (!valid_ptr(pix) || !valid_ptr(pal)) return;
    ui_game_tex_bind(pix, pal, tw_log2, th_log2, bits, swz, 1);
    ui_game_tex_spr(x, y, w, h, u0, v0, u1, v1, c);
}
void ui_flush(const void *p, int n) { sceKernelDcacheWritebackRange(p, n); }

// Texto escalado (num/den) con filtro lineal (para números grandes como los del juego). Devuelve el ancho.
int ui_text_sc(int x, int y, u32 c, const char *str, int num, int den) {
    const u8 *s = (const u8 *)str;
    Vtx *first = &vtx[nvtx];
    int n = 0, x0 = x * den, cs = FONT_CELL * num / den;
    int xf = x * den;
    while (*s && nvtx + 2 <= MAX_VTX) {
        int g = next_glyph(&s);
        int xi = xf / den;
        if (g != 0) {
            Vtx *v = &vtx[nvtx];
            int tu = (g & 15) * FONT_CELL, tv = (g >> 4) * FONT_CELL;
            v[0].u = tu; v[0].v = tv; v[0].color = c; v[0].x = xi; v[0].y = y; v[0].z = 0;
            v[1].u = tu + FONT_CELL; v[1].v = tv + FONT_CELL; v[1].color = c;
            v[1].x = xi + cs; v[1].y = y + cs; v[1].z = 0;
            nvtx += 2; n += 2;
        }
        xf += font_adv[g] * num;
    }
    if (n) {
        use_tex(0);
        GE(0xC6, 0x0101);                               // lineal solo para este texto
        set_mode(1, 0);
        draw(6, first, n);
        GE(0xC6, 0);
    }
    return (xf - x0) / den;
}
int ui_text_sc_w(const char *str, int num, int den) {
    const u8 *s = (const u8 *)str; int w = 0;
    while (*s) w += font_adv[next_glyph(&s)] * num;
    return w / den;
}

int ui_used(void) { return nvtx > 0; }

void ui_rect(int x, int y, int w, int h, u32 c) {
    if (nvtx + 2 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    v[0].u = 0; v[0].v = 0; v[0].color = c; v[0].x = x; v[0].y = y; v[0].z = 0;
    v[1].u = 0; v[1].v = 0; v[1].color = c; v[1].x = x + w; v[1].y = y + h; v[1].z = 0;
    nvtx += 2;
    set_mode(0, 0);
    draw(6, v, 2);                       // sprites
}

void ui_grad(int x, int y, int w, int h, u32 top, u32 bottom) {
    if (nvtx + 4 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    for (int i = 0; i < 4; i++) {
        v[i].u = 0; v[i].v = 0; v[i].z = 0;
        v[i].x = x + ((i & 1) ? w : 0);
        v[i].y = y + ((i & 2) ? h : 0);
        v[i].color = (i & 2) ? bottom : top;
    }
    nvtx += 4;
    set_mode(0, 1);
    draw(4, v, 4);                       // triangle strip
}

// Rombo (2 triángulos en tira: arriba, izquierda, derecha, abajo) con degradado vertical.
void ui_diamond(int cx, int cy, int h, u32 top, u32 bottom) {
    if (nvtx + 4 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    static const s8 dx[4] = {0, -1, 1, 0}, dy[4] = {-1, 0, 0, 1};
    for (int i = 0; i < 4; i++) {
        v[i].u = 0; v[i].v = 0; v[i].z = 0;
        v[i].x = cx + dx[i] * h; v[i].y = cy + dy[i] * h;
        v[i].color = i == 0 ? top : i == 3 ? bottom : (top & 0xFF000000) | ((((top & 0xFEFEFE) >> 1) + ((bottom & 0xFEFEFE) >> 1)));
    }
    nvtx += 4;
    set_mode(0, 1);
    draw(4, v, 4);
}

// Cuadrilátero libre (esquinas en orden: 0-1-2-3 alrededor), de un color o con degradado entre c0 y c1 (0-1 / 3-2).
void ui_quad(int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3, u32 c0, u32 c1) {
    if (nvtx + 4 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    int xs[4] = {x0, x1, x3, x2}, ys[4] = {y0, y1, y3, y2};   // tira de triángulos: 0, 1, 3, 2
    for (int i = 0; i < 4; i++) {
        v[i].u = 0; v[i].v = 0; v[i].z = 0; v[i].x = xs[i]; v[i].y = ys[i];
        v[i].color = (i == 1 || i == 3) ? c1 : c0;
    }
    nvtx += 4;
    set_mode(0, c0 != c1);
    draw(4, v, 4);
}

// Corona circular entre r0 (color cin) y r1 (cout) en n segmentos, una orden. r1 < 0: el borde de fuera es el
// cuadrado de lado 2·|r1| (para tapar todo menos un círculo); n múltiplo de 8 para que las esquinas caigan en un vértice.
void ui_ring(int cx, int cy, int r0, int r1, int n, u32 cin, u32 cout) {
    if (n < 8 || nvtx + 2 * (n + 1) > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    int sq = r1 < 0; if (sq) r1 = -r1;
    for (int i = 0; i <= n; i++) {
        float a = 6.2831853f * (float)i / (float)n;
        // seno/coseno por serie (sin libm): reducción a [-pi, pi]
        float x = a > 3.14159265f ? a - 6.2831853f : a;
        float x2 = x * x, s = x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
        float c = 1 - x2 / 2 * (1 - x2 / 12 * (1 - x2 / 30 * (1 - x2 / 56 * (1 - x2 / 90))));
        float m = 1.0f;
        if (sq) { float ax = c < 0 ? -c : c, ay = s < 0 ? -s : s; m = 1.0f / (ax > ay ? ax : ay); }
        Vtx *p = &v[2 * i], *q = p + 1;
        p->u = p->v = 0; p->z = 0; p->x = (short)(cx + c * r0); p->y = (short)(cy + s * r0); p->color = cin;
        q->u = q->v = 0; q->z = 0; q->x = (short)(cx + c * r1 * m); q->y = (short)(cy + s * r1 * m); q->color = cout;
    }
    nvtx += 2 * (n + 1);
    set_mode(0, cin != cout);
    draw(4, v, 2 * (n + 1));
}

// Banda: tira de triángulos con un punto arriba (yt) y otro abajo (yb) por cada x; una sola orden de dibujo.
// Sirve para líneas gruesas (yt = y-1, yb = y+2) y para rellenos bajo una curva (yb = base).
void ui_band(const short *xs, const short *yt, const short *yb, int n, u32 ctop, u32 cbot) {
    if (n < 2 || nvtx + 2 * n > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    for (int i = 0; i < n; i++) {
        Vtx *a = &v[2 * i], *b = a + 1;
        a->u = a->v = 0; a->z = 0; a->x = xs[i]; a->y = yt[i]; a->color = ctop;
        b->u = b->v = 0; b->z = 0; b->x = xs[i]; b->y = yb[i]; b->color = cbot;
    }
    nvtx += 2 * n;
    set_mode(0, ctop != cbot);
    draw(4, v, 2 * n);
}

// Muchos rectángulos en una sola orden de dibujo (para el confeti): begin, add…, end.
static int batch0 = -1;
void ui_rects_begin(void) { batch0 = nvtx; }
void ui_rects_add(int x, int y, int w, int h, u32 c) {
    if (batch0 < 0 || nvtx + 2 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    v[0].u = 0; v[0].v = 0; v[0].color = c; v[0].x = x; v[0].y = y; v[0].z = 0;
    v[1].u = 0; v[1].v = 0; v[1].color = c; v[1].x = x + w; v[1].y = y + h; v[1].z = 0;
    nvtx += 2;
}
void ui_rects_end(void) {
    if (batch0 < 0) return;
    int n = nvtx - batch0;
    if (n > 0) { set_mode(0, 0); draw(6, &vtx[batch0], n); }
    batch0 = -1;
}

// Muchos cuadriláteros libres (trazos de rayo) en una sola orden: lista de triángulos con degradado.
static int tbatch0 = -1;
void ui_tris_begin(void) { tbatch0 = nvtx; }
void ui_tris_quad(int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3, u32 c0, u32 c1) {
    if (tbatch0 < 0 || nvtx + 6 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    int xs[6] = {x0, x1, x2, x0, x2, x3}, ys[6] = {y0, y1, y2, y0, y2, y3};
    for (int i = 0; i < 6; i++) {
        v[i].u = 0; v[i].v = 0; v[i].z = 0; v[i].x = xs[i]; v[i].y = ys[i];
        int k = i < 3 ? i : (i == 3 ? 0 : i - 2);      // índice de esquina 0..3
        v[i].color = (k == 1 || k == 2) ? c1 : c0;
    }
    nvtx += 6;
}
void ui_tris_end(void) {
    if (tbatch0 < 0) return;
    int n = nvtx - tbatch0;
    if (n > 0) { set_mode(0, 1); draw(3, &vtx[tbatch0], n); }
    tbatch0 = -1;
}

// Corazón (abanico de triángulos sobre la curva clásica) de alto ~2·r.
void ui_heart(int cx, int cy, int r, u32 c) {
    static const s8 hx[17] = {0, 6, 15, 23, 26, 24, 17, 8, 0, -8, -17, -24, -26, -23, -15, -6, 0};
    static const s8 hy[17] = {-14, -24, -27, -21, -10, 2, 13, 21, 28, 21, 13, 2, -10, -21, -27, -24, -14};
    if (nvtx + 18 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    v[0].u = 0; v[0].v = 0; v[0].z = 0; v[0].x = cx; v[0].y = cy; v[0].color = c;
    for (int i = 0; i < 17; i++) {
        Vtx *w = &v[i + 1];
        w->u = 0; w->v = 0; w->z = 0; w->color = c;
        w->x = cx + hx[i] * r / 26; w->y = cy + hy[i] * r / 28;
    }
    nvtx += 18;
    set_mode(0, 0);
    draw(5, v, 18);                      // triangle fan
}

// Círculo relleno (abanico de 16 lados).
void ui_circle(int cx, int cy, int r, u32 c) {
    static const s8 ct[17] = {64, 59, 45, 24, 0, -24, -45, -59, -64, -59, -45, -24, 0, 24, 45, 59, 64};
    if (nvtx + 18 > MAX_VTX) return;
    Vtx *v = &vtx[nvtx];
    v[0].u = 0; v[0].v = 0; v[0].z = 0; v[0].x = cx; v[0].y = cy; v[0].color = c;
    for (int i = 0; i < 17; i++) {
        Vtx *w = &v[i + 1];
        w->u = 0; w->v = 0; w->z = 0; w->color = c;
        w->x = cx + ct[i] * r / 64; w->y = cy + ct[(i + 4) % 16] * r / 64;
    }
    nvtx += 18;
    set_mode(0, 0);
    draw(5, v, 18);
}

static int next_glyph(const u8 **ps) {
    const u8 *s = *ps;
    u32 c = *s++;
    if (c >= 0x80) {                     // UTF-8 de 2 o 3 bytes
        if ((c & 0xE0) == 0xC0 && s[0]) { c = ((c & 0x1F) << 6) | (s[0] & 0x3F); s += 1; }
        else if ((c & 0xF0) == 0xE0 && s[0] && s[1]) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
        else c = '?';
    }
    *ps = s;
    if (c >= 32 && c < 127) return (int)c - 32;
    for (int i = 0; i < FONT_NEXTRA; i++)
        if (font_extra[i] == c) return 95 + i;
    if (c >= 0xC0 && c <= 0xFF) {        // letra acentuada que no está en la fuente: su letra base (ö → o, ß → s…)
        static const char base[65] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
        return base[c - 0xC0] - 32;
    }
    return '?' - 32;
}

// ---- fuente de TÍTULOS (title.h): mayúsculas gruesas en cursiva con contorno y degradado; estilo = paleta TS_* ----
static int title_glyph(const u8 **ps) {
    const u8 *s = *ps;
    u32 c = *s++;
    if (c >= 0x80) {
        if ((c & 0xE0) == 0xC0 && s[0]) { c = ((c & 0x1F) << 6) | (s[0] & 0x3F); s += 1; }
        else if ((c & 0xF0) == 0xE0 && s[0] && s[1]) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
        else c = '?';
    }
    *ps = s;
    if (c >= 'a' && c <= 'z') c -= 32;
    else if (c >= 0xE0 && c <= 0xFE && c != 0xF7) c -= 32;          // á → Á, ñ → Ñ…
    for (int i = 0; i < 64; i++) if (title_map[i] == c) return i;
    if (c >= 0xC0 && c <= 0xDE) {                                   // otra letra acentuada: su base
        static const char base[31] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYT";
        c = (u8)base[c - 0xC0];
        for (int i = 0; i < 64; i++) if (title_map[i] == c) return i;
    }
    return '?' - 32;
}
int ui_title_w(const char *str, int num, int den) {
    const u8 *s = (const u8 *)str; int w = 0;
    while (*s) w += title_adv[title_glyph(&s)] * num;
    return w / den;
}
int ui_title(int x, int y, int style, u32 c, const char *str, int num, int den) {
    if (style < 0 || style >= TS_N) style = 0;
    const u8 *s = (const u8 *)str;
    Vtx *first = &vtx[nvtx];
    int n = 0, x0 = x * den, xf = x * den, cs = TITLE_CELL * num / den;
    while (*s && nvtx + 2 <= MAX_VTX) {
        int g = title_glyph(&s);
        int xi = xf / den;
        if (g != 0) {
            Vtx *v = &vtx[nvtx];
            int tu = (g & 15) * TITLE_CELL, tv = (g >> 4) * TITLE_CELL;
            v[0].u = tu; v[0].v = tv; v[0].color = c; v[0].x = xi; v[0].y = y; v[0].z = 0;
            v[1].u = tu + TITLE_CELL; v[1].v = tv + TITLE_CELL; v[1].color = c; v[1].x = xi + cs; v[1].y = y + cs; v[1].z = 0;
            nvtx += 2; n += 2;
        }
        xf += title_adv[g] * num;
    }
    if (n) {
        if (tex_cur == 2) { GE(0xC3, 4); GE(0xC2, 0); }
        if (tex_cur != 3) {
            GE(0xA0, (u32)title_tex);
            GE(0xA8, (((u32)title_tex >> 8) & 0xF0000) | 512);
            GE(0xB8, (7 << 8) | 9);                                 // 512 x 128
            GE(0xCB, 0);
            tex_cur = 3; title_style = -1;
        }
        if (style != title_style) {
            const u32 *p = (const u32 *)title_pal[style];
            GE(0xB0, (u32)p); GE(0xB1, ((u32)p >> 8) & 0xF0000); GE(0xC4, 2);
            title_style = style;
        }
        GE(0xC6, (num != den) ? 0x0101 : 0);                        // lineal si se escala
        set_mode(1, 0);
        draw(6, first, n);
    }
    return (xf - x0) / den;
}

int ui_text_w(const char *str) {
    const u8 *s = (const u8 *)str;
    int w = 0;
    while (*s) w += font_adv[next_glyph(&s)];
    return w;
}

int ui_text(int x, int y, u32 c, const char *str) {
    const u8 *s = (const u8 *)str;
    Vtx *first = &vtx[nvtx];
    int n = 0, x0 = x;
    while (*s && nvtx + 2 <= MAX_VTX) {
        int g = next_glyph(&s);
        if (g != 0) {
            Vtx *v = &vtx[nvtx];
            int tu = (g & 15) * FONT_CELL, tv = (g >> 4) * FONT_CELL;
            v[0].u = tu; v[0].v = tv; v[0].color = c; v[0].x = x; v[0].y = y; v[0].z = 0;
            v[1].u = tu + FONT_CELL; v[1].v = tv + FONT_CELL; v[1].color = c;
            v[1].x = x + FONT_CELL; v[1].y = y + FONT_CELL; v[1].z = 0;
            nvtx += 2; n += 2;
        }
        x += font_adv[g];
    }
    if (n) {
        use_tex(0);
        set_mode(1, 0);
        draw(6, first, n);
    }
    return x - x0;
}

void ui_textc(int cx, int y, u32 c, const char *str) {
    ui_text(cx - ui_text_w(str) / 2, y, c, str);
}

void ui_textf(int x, int y, u32 c, const char *fmt, ...) {
    char buf[128];
    va_list ap; va_start(ap, fmt);
    mini_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ui_text(x, y, c, buf);
}

// ---- letrero de neón UNPLUGGED DELUXE (neon.inc / intro.inc): mezcla aditiva y rayos en GPU ----
static int nx, ny, neon_p, neon_set, spk0 = -1, fx0;
static u32 lum(float r, float g, float b, float k) {
    int c[3] = {(int)(r * k * 255.0f), (int)(g * k * 255.0f), (int)(b * k * 255.0f)};
    for (int i = 0; i < 3; i++) c[i] = c[i] < 0 ? 0 : c[i] > 255 ? 255 : c[i];
    return 0xFF000000u | ((u32)c[2] << 16) | ((u32)c[1] << 8) | (u32)c[0];
}
static void neon_spr(int pal, int x, int y, int w, int h, int u, int v0, int uw, int vh, u32 c) {
    if (nvtx + 2 > MAX_VTX) return;
    if (pal != neon_p) {
        GE(0xB0, (u32)neon_pal[pal]);
        GE(0xB1, ((u32)neon_pal[pal] >> 8) & 0xF0000);
        GE(0xC4, 2);
        neon_p = pal;
    }
    Vtx *v = &vtx[nvtx];
    v[0].u = u; v[0].v = v0; v[0].color = c; v[0].x = x + nx; v[0].y = y + ny; v[0].z = 0;
    v[1].u = u + uw; v[1].v = v0 + vh; v[1].color = c; v[1].x = x + w + nx; v[1].y = y + h + ny; v[1].z = 0;
    nvtx += 2;
    set_mode(1, 0);
    draw(6, v, 2);
}
void ui_neon_begin(int dx, int dy, int set) {   // set: 0 = MainMenu, 1 = StartScreen
    const unsigned char *tx = set ? intro_tex : neon_tex;
    neon_set = set; nx = dx; ny = dy; neon_p = -1; spk0 = -1;
    tex_cur = 2; ext_pix = 0; ext_pal = 0; ext_lin = -1;
    GE(0xC3, 4); GE(0xC2, 0);
    GE(0xA0, (u32)tx); GE(0xA8, (((u32)tx >> 8) & 0xF0000) | 256);
    GE(0xB8, (8 << 8) | 8); GE(0xC6, 0x0101); GE(0xCB, 0);
    GE(0xE0, 0xFFFFFF); GE(0xE1, 0xFFFFFF);
}
void ui_neon_move(int dx, int dy) { nx = dx; ny = dy; }
static void neon_pz_draw(int i, int pal, u32 c) {
    if (i < 0 || i >= NEON_N) return;
    const short *p = neon_set ? intro_pz[i] : neon_pz[i];
    neon_spr(pal, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], c);
}
void ui_neon_off(int i, float a) {
    int pal = i < 2 ? NP_OFF_CYAN : NP_OFF_DELUXE;
    int ai = (int)(a * 255.0f); if (ai < 0) ai = 0; else if (ai > 255) ai = 255;
    GE(0xDF, 0x32);
    neon_pz_draw(i, pal, ((u32)ai << 24) | 0xFFFFFF);
}
void ui_neon_on(int i, float k) {
    if (k <= 0.01f) return;
    int pal = i < 2 ? NP_CYAN : (i == 2 ? NP_BOLT : NP_DELUXE);
    GE(0xDF, 0x0000AA);
    neon_pz_draw(i, pal, lum(1, 1, 1, k));
    if (k > 1.05f) neon_pz_draw(i, pal, lum(1, 1, 1, k - 1.0f));
}
void ui_neon_add(int i, int pal, float k) {
    if (k <= 0.01f) return;
    GE(0xDF, 0x0000AA);
    neon_pz_draw(i, pal, lum(1, 1, 1, k));
}
void ui_neon_light(int cx, int cy, int rx, int ry, float r, float g, float b, float k) {
    if (k <= 0.005f) return;
    GE(0xDF, 0x0000A0);
    neon_spr(NP_LUZ, cx - rx, cy - ry, 2 * rx, 2 * ry, 224, 224, 32, 32, lum(r, g, b, k));
}
void ui_neon_glow(int cx, int cy, int r, float cr, float g, float b, float k) {
    if (k <= 0.005f) return;
    GE(0xDF, 0x0000AA);
    neon_spr(NP_LUZ, cx - r, cy - r, 2 * r, 2 * r, 224, 224, 32, 32, lum(cr, g, b, k));
}
typedef struct { u32 color; float x, y, z; } FVtx;
void ui_neon_sparks_begin(void) { spk0 = nvtx; }
void ui_neon_spark(float x, float y, float tx, float ty, float w, float r, float g, float b) {
    if (spk0 < 0 || nvtx + 6 > MAX_VTX) return;
    float ddx = x - tx, ddy = y - ty;
    float m = ddx < 0 ? -ddx : ddx, n = ddy < 0 ? -ddy : ddy;
    float l = m > n ? m + 0.4f * n : n + 0.4f * m;
    if (l < 0.6f) return;
    float px = -ddy / l * w, py = ddx / l * w;
    FVtx *v = (FVtx *)&vtx[nvtx];
    u32 c = lum(r, g, b, 1), c2 = lum(r * 0.65f, g * 0.92f, b, 0.55f), z = 0xFF000000;
    float hx = x - ddx * 0.35f, hy = y - ddy * 0.35f;
    const float xy[6][2] = {{hx + px, hy + py}, {hx - px, hy - py}, {x, y}, {hx + px, hy + py}, {hx - px, hy - py}, {tx, ty}};
    const u32 cc[6] = {c, c, c, c2, c2, z};
    for (int i = 0; i < 6; i++) { v[i].color = cc[i]; v[i].x = xy[i][0] + nx; v[i].y = xy[i][1] + ny; v[i].z = 0; }
    nvtx += 6;
}
u32 ui_lum(float r, float g, float b, float k) { return lum(r, g, b, k); }
void ui_fx_begin(int m) { set_mode(0, 1); GE(0xDF, m == 1 ? 0xAA : m == 2 ? 0xA0 : 0x32); GE(0x12, 0x80019C); fx0 = nvtx; }
void ui_fx_v(float x, float y, u32 c) {
    if (nvtx >= MAX_VTX) return;
    FVtx *v = (FVtx *)&vtx[nvtx++]; v->color = c; v->x = x + nx; v->y = y + ny; v->z = 0;
}
void ui_fx_cut(void) { int n = nvtx - fx0; if (n > 2) draw(4, &vtx[fx0], n); fx0 = nvtx; }
void ui_fx_end(void) { GE(0x12, 0x80011E); GE(0xDF, 0x32); }
void ui_neon_end(void) {
    if (spk0 >= 0) {
        int n = nvtx - spk0;
        if (n > 0) {
            set_mode(0, 1);
            GE(0xDF, 0x0000AA);
            GE(0x12, 0x80019C);
            draw(3, &vtx[spk0], n);
            GE(0x12, 0x80011E);
        }
        spk0 = -1;
    }
    GE(0xDF, 0x000032);
}

void ui_end(void) {
    if (!nvtx) { ov_pub = -1; return; }
    // Lista llena: se publica lo que cabe (antes se tiraba el fotograma entero y el menú parpadeaba).
    static int nover;
    if ((overflow || nvtx >= MAX_VTX - 4) && nover < 5) { nover++; logf("ui: lista llena (vtx %d cmd %d)", nvtx, ncmd); }
    u32 *list = ovb[ov_build].list;
    if (!clut[15]) {
        for (int i = 0; i < 16; i++) clut[i] = 0x00FFFFFF | ((u32)(i * 17) << 24);
        sceKernelDcacheWritebackRange(clut, sizeof(clut));
    }
    int n = 0;
#define L(op, arg) list[n++] = ((u32)(op) << 24) | ((u32)(arg) & 0xFFFFFF)
    L(0x9C, 0); L(0x9D, 0); L(0xD2, 0);            // FRAMEBUFPTR/WIDTH/PIXFORMAT: los rellena ui_flip
    L(0x15, 0); L(0x16, (271 << 10) | 479);        // REGION
    L(0xD4, 0); L(0xD5, (271 << 10) | 479);        // SCISSOR
    L(0x17, 0); L(0x1D, 0); L(0x1F, 0); L(0x20, 0); L(0x22, 0); L(0x23, 0); L(0x24, 0); L(0x25, 0);
    L(0x27, 0); L(0x28, 0);
    L(0xD3, 0);                                    // CLEARMODE off
    L(0xE7, 1);                                    // sin escritura de Z
    L(0xE8, 0); L(0xE9, 0);                        // sin máscaras de color
    L(0x21, 1); L(0xDF, 0x000032);                 // blend: src_alpha, 1 - src_alpha
    L(0x12, 0x80011E);                             // VTYPE
    L(0xC6, 0); L(0xC7, 0x0101); L(0xC9, 0x000100); L(0xC0, 0); L(0xC8, 0); L(0xC2, 0);
    L(0xC3, 4);                                    // TEXFORMAT CLUT4
    L(0xB0, (u32)clut); L(0xB1, ((u32)clut >> 8) & 0xF0000);
    L(0xC5, 0xFF03); L(0xC4, 2);                   // CLUT 8888, 16 colores
    L(0xA0, (u32)font_tex);
    L(0xA8, (((u32)font_tex >> 8) & 0xF0000) | FONT_TEX_W);
    L(0xB8, (7 << 8) | 8);                         // 256 x 128
    L(0xCB, 0);                                    // TEXFLUSH
    for (int i = 0; i < ncmd; i++) list[n++] = cmd[i];
    L(0x50, 0);
    L(0x0F, 0);                                    // FINISH
    L(0x0C, 0);                                    // END
#undef L
    sceKernelDcacheWritebackRange(vtx, nvtx * sizeof(Vtx));
    sceKernelDcacheWritebackRange(list, n * 4);
    ov_pub = ov_build;
}

// Desde sceDisplaySetFrameBuf (interrupción / interrupciones desactivadas): solo encolar, nunca esperar.
volatile int g_ov_off;   // pruebas: no encolar el overlay
void ui_flip(void *fb, int bufw, int pixfmt) {
    int b = ov_pub;
    if (b < 0 || !fb || g_ov_off) return;
    u32 *list = ovb[b].list;
    list[0] = (0x9Cu << 24) | ((u32)fb & 0xFFFFFF);
    list[1] = (0x9Du << 24) | (((u32)fb >> 8) & 0xFF0000) | (bufw & 0x7FF);
    list[2] = (0xD2u << 24) | (pixfmt & 3);
    sceKernelDcacheWritebackRange(list, 16);
    static PspGeListArgs args __attribute__((aligned(16)));
    args.size = sizeof(args);
    args.context = &ovb[b].ctx;
    args.numStacks = 0; args.stacks = 0;
    sceKernelDcacheWritebackRange(&args, sizeof(args));
    ov_fly = b;
    static int nerr;
    int id = sceGeListEnQueue(list, 0, -1, &args);
    if (id < 0 && nerr < 20) { nerr++; logf("GE: enqueue %x", id); }
}
