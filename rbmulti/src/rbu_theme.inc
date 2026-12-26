// ---- Motor de tema oficial en vivo de Rock Band Unplugged (rbu_theme.inc) ----
// Lee DIRECTAMENTE de la RAM del juego en ejecución las texturas oficiales (tentáculos, damasco, esquinas florales,
// cenefas de encaje, barra de desplazamiento, cintas del encabezado) y las fuentes tipográficas oficiales (título gótico
// Rock Band, lista condensada, cuerpo medio, barra de ayuda e iconos oficiales de botones PlayStation ○ × □ △ L R).
// Cero activos del juego redistribuidos en el plugin y cero consumo extra de RAM estática en PSP real.

typedef struct {
    u32 pix, pal;
    u16 w, h;
    u8 l2w, l2h, bits, swz;
} RbuTex;

typedef struct {
    u32 tab, pix, pal;
    u16 nglyph, base_off;
    u8 l2w, l2h, bits, swz, line_h;
} RbuFont;

enum {
    RT_HELP_PAT = 0, RT_HELP_TRIM, RT_SMOOTH,
    RT_TENTACLES, RT_TOP_PAT, RT_MAIN_HL, RT_BACKROW,
    RT_BANNER_PAT, RT_CORNER_R, RT_CORNER_L, RT_BANNER_TRIM,
    RT_SWIRL, RT_SB_END, RT_SB_MID, RT_WT_TOP1, RT_WT_TOP2,
    RT_B0001, RT_B002, RT_SPIT2, RT_DIRT, RT_FINELINES,
    RT_POPUP_TRIM,
    RT_TIGER1, RT_TIGER2, RT_TIGER_EYE, RT_WING,
    RT_N
};

enum {
    RF_TITLE = 0,   // Fuente gótica oficial de encabezados ("SELECCIONAR CANCIÓN")
    RF_LARGE,       // Fuente condensada grande oficial ("ÉXITOS DE LOS 60", menú principal)
    RF_MED,         // Fuente media oficial ("2 CANCIONES", subtítulos)
    RF_LIST,        // Fuente condensada oficial de listas y barra de ayuda ("ATRÁS", canciones)
    RF_BTN,         // Iconos oficiales de botones PlayStation (× ○ □ △ ▲ ▼ ◀ ▶ L R START)
    RF_ICON,        // Iconos oficiales Rock Band (estrellas, discos, personas, etc.)
    RF_N
};

// Tokens especiales para botones L / R / START dentro de cadenas UTF-8 de interfaz
#define BTN_L     "\x01"
#define BTN_R     "\x02"
#define BTN_START "\x03"

static RbuTex  g_rt[RT_N];
static RbuFont g_rf[RF_N];
static u32 rbu_stack_sig = 0xFFFFFFFFu;

static const u8 *rbu_glyph_find(const RbuFont *f, u32 code);

static int rbu_read_tex(u32 t, RbuTex *out) {
    memset(out, 0, sizeof(*out));
    if (!valid_ptr(t)) return 0;
    u32 w = R16(t + 4), h = R16(t + 6), fmt = R32(t + 0xC);
    u32 pix = R32(t + 0x18), pal = R32(t + 0x1C);
    u8 l2w = R8(t + 0x21), l2h = R8(t + 0x22);
    if (w < 4 || w > 512 || h < 4 || h > 512 || !valid_ptr(pix) || !valid_ptr(pal)) return 0;
    if ((fmt & 0xFF0000FFu) != 0x01000000u) return 0;
    if (l2w < 2 || l2w > 9 || l2h < 2 || l2h > 9) return 0;
    out->pix = pix; out->pal = pal;
    out->w = (u16)w; out->h = (u16)h;
    out->l2w = l2w; out->l2h = l2h;
    out->bits = (((fmt >> 8) & 0xFF) == 5 || ((fmt >> 16) & 0xFF) == 8) ? 8 : 4;
    out->swz = ((fmt >> 24) == 1) ? 1 : 0;
    return 1;
}

static int rbu_node_tex(u32 screen, const char *node_name, RbuTex *out) {
    memset(out, 0, sizeof(*out));
    if (!valid_ptr(screen)) return 0;
    u32 n = ui_node_find(screen, node_name);
    u32 r = n ? R32(n + 0x164) : 0;
    u32 t = valid_ptr(r) ? R32(r) : 0;
    return rbu_read_tex(t, out);
}

static int rbu_read_label_font(u32 n, RbuFont *out) {
    memset(out, 0, sizeof(*out));
    if (!valid_ptr(n) || R32(n) != 0x08B34F48u) return 0;
    u32 fo = R32(n + 0x180);
    if (!valid_ptr(fo) || R32(fo) != 0x08B34FE0u) return 0;
    u32 tab = R32(fo + 8);
    if (!valid_ptr(tab)) return 0;
    u32 np = R8(tab + 3);
    if (np < 1 || np > 4) return 0;
    u32 tp = R32(tab + 0x8C);
    if (!valid_ptr(tp)) return 0;
    RbuTex tx;
    if (!rbu_read_tex(tp - 4, &tx)) return 0;
    u16 ng = R16(tab + 8);
    if (ng < 4 || ng > 1024) return 0;
    out->tab = tab; out->pix = tx.pix; out->pal = tx.pal;
    out->nglyph = ng; out->base_off = (u16)(0x8C + np * 4);
    out->l2w = tx.l2w; out->l2h = tx.l2h; out->bits = tx.bits; out->swz = tx.swz;
    out->line_h = R8(tab + 2);
    if (out->line_h < 8) out->line_h = 16;
    return 1;
}

static int rbu_node_font(u32 screen, const char *node_name, RbuFont *out) {
    memset(out, 0, sizeof(*out));
    if (!valid_ptr(screen)) return 0;
    return rbu_read_label_font(ui_node_find(screen, node_name), out);
}

// Escaneo de respaldo en cualquier pantalla activa de la pila (PauseMenu, Failed_QP, Success, PostSuccess, HUD, etc.)
// Solo se ejecuta cuando cambia la pila de menús (~1 vez por cambio de pantalla) y rellena huecos de texturas/fuentes.
static void rbu_scan_screen_fallback(u32 root) {
    u32 stack[48]; int sp = 0, budget = 1400;
    if (valid_ptr(root)) stack[sp++] = root;
    while (sp > 0 && budget-- > 0) {
        u32 a = stack[--sp];
        u32 vt = R32(a);
        const char *nm = (const char *)(a + 0x10);
        if (vt == 0x08B34F48u) {
            RbuFont f;
            if (rbu_read_label_font(a, &f)) {
                int has_btn = rbu_glyph_find(&f, 0x0400) != 0 || rbu_glyph_find(&f, 0x0401) != 0;
                int has_az  = rbu_glyph_find(&f, 'A') != 0 && rbu_glyph_find(&f, 'E') != 0;
                if (has_btn) {
                    if (!g_rf[RF_BTN].tab) g_rf[RF_BTN] = f;
                } else if (has_az) {
                    if (f.line_h >= 36 && !g_rf[RF_TITLE].tab) g_rf[RF_TITLE] = f;
                    else if (f.line_h >= 24 && f.line_h < 36 && !g_rf[RF_LARGE].tab) g_rf[RF_LARGE] = f;
                    else if (f.line_h >= 12 && f.line_h < 24) {
                        if (!g_rf[RF_LIST].tab) g_rf[RF_LIST] = f;
                        if (!g_rf[RF_MED].tab)  g_rf[RF_MED] = f;
                    }
                } else if (rbu_glyph_find(&f, 0x043F) != 0 && !g_rf[RF_ICON].tab) {
                    g_rf[RF_ICON] = f;
                }
            }
        } else if (vt == 0x08B34CA0u) {
            u32 r = R32(a + 0x164), t = valid_ptr(r) ? R32(r) : 0;
            if (t) {
                if (!g_rt[RT_HELP_PAT].pix && streq(nm, "help_pattern")) rbu_read_tex(t, &g_rt[RT_HELP_PAT]);
                else if (!g_rt[RT_POPUP_TRIM].pix && streq(nm, "popup_trim")) rbu_read_tex(t, &g_rt[RT_POPUP_TRIM]);
                else if (!g_rt[RT_HELP_TRIM].pix && streq(nm, "help_trim")) rbu_read_tex(t, &g_rt[RT_HELP_TRIM]);
                else if (!g_rt[RT_SMOOTH].pix && (streq(nm, "smoothBorder") || streq(nm, "smoothBorder_2"))) rbu_read_tex(t, &g_rt[RT_SMOOTH]);
                else if (!g_rt[RT_BANNER_PAT].pix && streq(nm, "quick_bannerPattern")) rbu_read_tex(t, &g_rt[RT_BANNER_PAT]);
                else if (!g_rt[RT_BANNER_TRIM].pix && streq(nm, "quick_bannerTrim_1")) rbu_read_tex(t, &g_rt[RT_BANNER_TRIM]);
                else if (!g_rt[RT_CORNER_R].pix && streq(nm, "quick_bannerCorner_2")) rbu_read_tex(t, &g_rt[RT_CORNER_R]);
                else if (!g_rt[RT_CORNER_L].pix && streq(nm, "quick_bannercorner02")) rbu_read_tex(t, &g_rt[RT_CORNER_L]);
                else if (!g_rt[RT_TOP_PAT].pix && streq(nm, "main_topPattern")) rbu_read_tex(t, &g_rt[RT_TOP_PAT]);
                else if (!g_rt[RT_TENTACLES].pix && streq(nm, "start_tentacles")) rbu_read_tex(t, &g_rt[RT_TENTACLES]);
            }
        }
        u32 nx = R32(a + 0x158), ch = R32(a + 0x154);
        if (valid_ptr(nx) && sp < 48) stack[sp++] = nx;
        if (valid_ptr(ch) && sp < 48) stack[sp++] = ch;
    }
}

static void rbu_theme_sync(void) {
    u32 ui = R32(G_UI_PTR);
    u32 st = valid_ptr(ui) ? R32(ui + 0x1E0) : 0;
    u32 n = valid_ptr(st) ? R32(st + 0x88) : 0;
    if (n > 16) n = 0;
    u32 sig = n * 2654435761u;
    for (u32 i = 1; i <= n; i++) sig = (sig * 131u) ^ R32(st + 0x44 + 4 * i);
    if (sig == rbu_stack_sig) return;
    rbu_stack_sig = sig;

    memset(g_rt, 0, sizeof(g_rt));
    memset(g_rf, 0, sizeof(g_rf));
    if (!n) return;

    u32 hb = ui_menu_ptr("HelpBar");
    u32 mm = ui_menu_ptr("MainMenu");
    u32 qp = ui_menu_ptr("QuickPlaySelect");
    u32 df = ui_menu_ptr("Difficulty");
    u32 cp = ui_menu_ptr("ConfirmationPopup");
    u32 ld = ui_menu_ptr("Loading");

    if (hb) {
        rbu_node_tex(hb, "help_pattern", &g_rt[RT_HELP_PAT]);
        rbu_node_tex(hb, "help_trim", &g_rt[RT_HELP_TRIM]);
        rbu_node_tex(hb, "smoothBorder", &g_rt[RT_SMOOTH]);
        rbu_node_font(hb, "helpText1_C", &g_rf[RF_LIST]);
        rbu_node_font(hb, "dotdotdot", &g_rf[RF_BTN]);
    }
    if (mm) {
        rbu_node_tex(mm, "start_tentacles", &g_rt[RT_TENTACLES]);
        rbu_node_tex(mm, "main_topPattern", &g_rt[RT_TOP_PAT]);
        rbu_node_tex(mm, "main_highlight", &g_rt[RT_MAIN_HL]);
        rbu_node_tex(mm, "main_backrow01", &g_rt[RT_BACKROW]);
        rbu_node_tex(mm, "main_tiger1", &g_rt[RT_TIGER1]);
        rbu_node_tex(mm, "main_tiger2", &g_rt[RT_TIGER2]);
        rbu_node_tex(mm, "main_tigerEyeLT", &g_rt[RT_TIGER_EYE]);
        rbu_node_tex(mm, "main_logoWing", &g_rt[RT_WING]);
        rbu_node_font(mm, "QuickPlay", &g_rf[RF_LARGE]);
    }
    if (qp) {
        rbu_node_tex(qp, "quick_bannerPattern", &g_rt[RT_BANNER_PAT]);
        rbu_node_tex(qp, "quick_bannerCorner_2", &g_rt[RT_CORNER_R]);
        rbu_node_tex(qp, "quick_bannercorner02", &g_rt[RT_CORNER_L]);
        rbu_node_tex(qp, "quick_bannerTrim_1", &g_rt[RT_BANNER_TRIM]);
        rbu_node_tex(qp, "quick_newBorder_4", &g_rt[RT_SWIRL]);
        rbu_node_tex(qp, "sidebar_end_2", &g_rt[RT_SB_END]);
        rbu_node_tex(qp, "sidebar_middle_2", &g_rt[RT_SB_MID]);
        rbu_node_tex(qp, "wt_top01", &g_rt[RT_WT_TOP1]);
        rbu_node_tex(qp, "wt_top02", &g_rt[RT_WT_TOP2]);
        rbu_node_tex(qp, "quick_b0001", &g_rt[RT_B0001]);
        rbu_node_tex(qp, "quick_b002", &g_rt[RT_B002]);
        rbu_node_tex(qp, "quick_spit2", &g_rt[RT_SPIT2]);
        rbu_node_tex(qp, "wt_SongSelectDirt04", &g_rt[RT_DIRT]);
        rbu_node_tex(qp, "quick_finelines", &g_rt[RT_FINELINES]);
        rbu_node_font(qp, "Title_SelectSong", &g_rf[RF_TITLE]);
        rbu_node_font(qp, "SelectedSongName2", &g_rf[RF_MED]);
        rbu_node_font(qp, "Star1", &g_rf[RF_ICON]);
    }
    if (cp) {
        rbu_node_tex(cp, "popup_trim", &g_rt[RT_POPUP_TRIM]);
        if (!g_rf[RF_TITLE].tab) rbu_node_font(cp, "popup_title", &g_rf[RF_TITLE]);
    }
    if (df && !g_rf[RF_TITLE].tab) rbu_node_font(df, "Title_Difficulty", &g_rf[RF_TITLE]);
    if (ld) {
        if (!g_rt[RT_HELP_PAT].pix) rbu_node_tex(ld, "help_pattern", &g_rt[RT_HELP_PAT]);
        if (!g_rt[RT_POPUP_TRIM].pix) rbu_node_tex(ld, "popup_trim", &g_rt[RT_POPUP_TRIM]);
        if (!g_rt[RT_HELP_TRIM].pix) rbu_node_tex(ld, "popup_trim", &g_rt[RT_HELP_TRIM]);
        if (!g_rt[RT_SMOOTH].pix) rbu_node_tex(ld, "smoothBorder_2", &g_rt[RT_SMOOTH]);
        if (!g_rf[RF_TITLE].tab) rbu_node_font(ld, "Loading", &g_rf[RF_TITLE]);
        if (!g_rf[RF_LARGE].tab) rbu_node_font(ld, "Loading", &g_rf[RF_LARGE]);
        if (!g_rf[RF_LIST].tab)  rbu_node_font(ld, "please_wait", &g_rf[RF_LIST]);
        if (!g_rf[RF_MED].tab)   rbu_node_font(ld, "please_wait", &g_rf[RF_MED]);
    }

    // Relleno automático desde cualquier otra pantalla activa (PauseMenu, Failed_QP, Success, PostSuccess, HUD, Controls…)
    if (!g_rf[RF_TITLE].tab || !g_rf[RF_LARGE].tab || !g_rf[RF_LIST].tab || !g_rf[RF_BTN].tab ||
        !g_rt[RT_HELP_PAT].pix || !g_rt[RT_POPUP_TRIM].pix || !g_rt[RT_HELP_TRIM].pix) {
        for (u32 i = n; i >= 1; i--) {
            u32 m = R32(st + 0x44 + 4 * i);
            if (!valid_ptr(m) || m == hb || m == mm || m == qp || m == df || m == cp || m == ld) continue;
            rbu_scan_screen_fallback(m);
        }
    }
    if (!g_rt[RT_HELP_TRIM].pix && g_rt[RT_POPUP_TRIM].pix) g_rt[RT_HELP_TRIM] = g_rt[RT_POPUP_TRIM];
    if (!g_rf[RF_MED].tab && g_rf[RF_LIST].tab) g_rf[RF_MED] = g_rf[RF_LIST];
    if (!g_rf[RF_LARGE].tab && g_rf[RF_TITLE].tab) g_rf[RF_LARGE] = g_rf[RF_TITLE];
}

// ---- Primitivas de texturas oficiales ----
static void rbu_tex(int id, int x, int y, int w, int h, u32 col, int flipx, int flipy) {
    const RbuTex *t = &g_rt[id];
    if (!t->pix) return;
    ui_game_tex_bind(t->pix, t->pal, t->l2w, t->l2h, t->bits, t->swz, 1);
    if (!flipx && !flipy) {
        ui_game_tex_spr(x, y, w, h, 0, 0, t->w, t->h, col);
    } else {
        short u0 = flipx ? (short)t->w : 0, u1 = flipx ? 0 : (short)t->w;
        short v0 = flipy ? (short)t->h : 0, v1 = flipy ? 0 : (short)t->h;
        short xy[8] = {(short)x, (short)y, (short)(x + w), (short)y, (short)x, (short)(y + h), (short)(x + w), (short)(y + h)};
        short uv[8] = {u0, v0, u1, v0, u0, v1, u1, v1};
        ui_game_tex_quad(xy, uv, col);
    }
}

// Dibuja una textura oficial rotada 90° (cw = 1: horario, cw = 0: antihorario) dentro de [x,y,w,h].
static void rbu_tex_rot90(int id, int x, int y, int w, int h, u32 col, int cw) {
    const RbuTex *t = &g_rt[id];
    if (!t->pix) return;
    ui_game_tex_bind(t->pix, t->pal, t->l2w, t->l2h, t->bits, t->swz, 1);
    short xy[8] = {(short)x, (short)y, (short)(x + w), (short)y, (short)x, (short)(y + h), (short)(x + w), (short)(y + h)};
    short tw = (short)t->w, th = (short)t->h;
    short uv[8];
    if (cw) {
        uv[0] = 0;  uv[1] = th;  uv[2] = 0;  uv[3] = 0;
        uv[4] = tw; uv[5] = th;  uv[6] = tw; uv[7] = 0;
    } else {
        uv[0] = tw; uv[1] = 0;   uv[2] = tw; uv[3] = th;
        uv[4] = 0;  uv[5] = 0;   uv[6] = 0;  uv[7] = th;
    }
    ui_game_tex_quad(xy, uv, col);
}

// Rellena un rectángulo con mosaico de una textura oficial (un único lote GE).
static void rbu_tile(int id, int x, int y, int w, int h, int tw, int th, u32 col) {
    const RbuTex *t = &g_rt[id];
    if (!t->pix || w <= 0 || h <= 0 || tw <= 0 || th <= 0) return;
    ui_game_tex_bind(t->pix, t->pal, t->l2w, t->l2h, t->bits, t->swz, 1);
    ui_game_tex_spr_begin();
    for (int py = y; py < y + h; py += th) {
        int dh = (py + th <= y + h) ? th : (y + h - py);
        int v1 = (dh * t->h) / th;
        for (int px = x; px < x + w; px += tw) {
            int dw = (px + tw <= x + w) ? tw : (x + w - px);
            int u1 = (dw * t->w) / tw;
            ui_game_tex_spr_add(px, py, dw, dh, 0, 0, u1, v1, col);
        }
    }
    ui_game_tex_spr_end();
}

// Cenefa horizontal de encaje repetida en [x, x+w].
static void rbu_trim_h(int id, int x, int y, int w, int h, u32 col) {
    const RbuTex *t = &g_rt[id];
    if (!t->pix || w <= 0) return;
    int tw = t->w;
    ui_game_tex_bind(t->pix, t->pal, t->l2w, t->l2h, t->bits, t->swz, 1);
    ui_game_tex_spr_begin();
    for (int px = x; px < x + w; px += tw) {
        int dw = (px + tw <= x + w) ? tw : (x + w - px);
        ui_game_tex_spr_add(px, y, dw, h, 0, 0, dw, t->h, col);
    }
    ui_game_tex_spr_end();
}

// Cenefa vertical de encaje repetida en [y, y+h] (rota 90° la cenefa horizontal).
static void rbu_trim_v(int id, int x, int y, int w, int h, u32 col, int cw) {
    const RbuTex *t = &g_rt[id];
    if (!t->pix || h <= 0) return;
    int step = t->w;
    for (int py = y; py < y + h; py += step) {
        int dh = (py + step <= y + h) ? step : (y + h - py);
        rbu_tex_rot90(id, x, py, w, dh, col, cw);
    }
}

// ---- Motor tipográfico oficial (con botones PlayStation oficiales incrustados) ----
static u32 rbu_utf8(const u8 **ps) {
    const u8 *s = *ps;
    u32 c = *s++;
    if (c >= 0x80) {
        if ((c & 0xE0) == 0xC0 && s[0]) { c = ((c & 0x1F) << 6) | (s[0] & 0x3F); s += 1; }
        else if ((c & 0xF0) == 0xE0 && s[0] && s[1]) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
        else c = '?';
    }
    *ps = s;
    return c;
}

static u32 rbu_upper(u32 c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    return c;
}

static const u8 *rbu_glyph_find(const RbuFont *f, u32 code) {
    if (!f->tab) return 0;
    u32 b = code & 63u;
    u32 idx = R16(f->tab + 0x0C + b * 2);
    for (u32 k = idx; k < f->nglyph && k < idx + 24; k++) {
        u32 g = f->tab + f->base_off + k * 16;
        u32 gc = R16(g);
        if (gc == code) return (const u8 *)g;
        if ((gc & 63u) != b) break;
    }
    return 0;
}

// Convierte símbolos de botones en la cadena al código Unicode oficial de dotdotdot (0 si no es botón).
static u32 rbu_btn_code(u32 cp, u32 prev_cp, u32 next_cp) {
    if (cp == 0x01) return 0x0418;   // L
    if (cp == 0x02) return 0x0419;   // R
    if (cp == 0x03) return 0x041A;   // START
    if (cp == 0x25CB) return 0x0411; // ○
    if (cp == 0x25A1) return 0x0412; // □
    if (cp == 0x25B3) return 0x0413; // △
    if (cp == 0x25B2) return 0x0414; // ▲
    if (cp == 0x25BC) return 0x0415; // ▼
    if (cp == 0x25C4) return 0x0416; // ◄
    if (cp == 0x25BA) return 0x0417; // ►
    if (cp == 0x00D7) {              // × : botón Cruz si no va pegado a un número (p.ej. ×2, 2×)
        int dprev = (prev_cp >= '0' && prev_cp <= '9');
        int dnext = (next_cp >= '0' && next_cp <= '9');
        if (!dprev && !dnext) return 0x0410;
    }
    return 0;
}

static const RbuFont *rbu_pick_font(int fid, int *out_fid) {
    if (fid >= 0 && fid < RF_N && g_rf[fid].tab) { *out_fid = fid; return &g_rf[fid]; }
    if (fid == RF_TITLE && g_rf[RF_LARGE].tab) { *out_fid = RF_LARGE; return &g_rf[RF_LARGE]; }
    if (g_rf[RF_LIST].tab) { *out_fid = RF_LIST; return &g_rf[RF_LIST]; }
    if (g_rf[RF_LARGE].tab) { *out_fid = RF_LARGE; return &g_rf[RF_LARGE]; }
    *out_fid = -1;
    return 0;
}

static int rbu_fw(int fid, const char *str, int num, int den) {
    int af = -1;
    const RbuFont *f = rbu_pick_font(fid, &af);
    if (!f) return ui_text_sc_w(str, num, den);
    // Ajusta la escala si cayó de RF_TITLE (39px) a RF_LARGE (31px) o RF_LIST (16px)
    if (fid == RF_TITLE && af == RF_LARGE) { num = num * 39; den = den * 31; }
    else if (fid == RF_TITLE && af == RF_LIST) { num = num * 39; den = den * 16; }
    else if (fid == RF_LARGE && af == RF_LIST) { num = num * 31; den = den * 16; }
    int th = (f->line_h * num) / den;
    int bnum = th < 14 ? 13 : (th > 18 ? 17 : th), bden = 16;

    const u8 *s = (const u8 *)str;
    u32 prev = 0;
    int w = 0;
    while (*s) {
        u32 cp = rbu_utf8(&s);
        u32 next = *s ? (u32)*s : 0;
        u32 bc = g_rf[RF_BTN].tab ? rbu_btn_code(cp, prev, next) : 0;
        prev = cp;
        if (bc) {
            const u8 *bg = rbu_glyph_find(&g_rf[RF_BTN], bc);
            if (bg) { w += (bg[8] * bnum) / bden + 1; continue; }
        }
        if (fid == RF_TITLE) cp = rbu_upper(cp);
        if (cp == ' ') { w += (f->line_h * 3 * num) / (10 * den); continue; }
        if (cp == 0x2713) cp = 'X';
        const u8 *g = rbu_glyph_find(f, cp);
        if (!g) g = rbu_glyph_find(f, rbu_upper(cp));
        if (!g) g = rbu_glyph_find(f, '?');
        if (g) w += (g[8] * num + den / 2) / den;
    }
    return w;
}

static int rbu_ftext(int fid, int x, int y, u32 col, const char *str, int num, int den) {
    int af = -1;
    const RbuFont *f = rbu_pick_font(fid, &af);
    if (!f) return ui_text_sc(x, y, col, str, num, den);
    if (fid == RF_TITLE && af == RF_LARGE) { num = num * 39; den = den * 31; }
    else if (fid == RF_TITLE && af == RF_LIST) { num = num * 39; den = den * 16; }
    else if (fid == RF_LARGE && af == RF_LIST) { num = num * 31; den = den * 16; }

    int lin = (num != den) ? 1 : 0;
    int th = (f->line_h * num) / den;
    int bnum = th < 14 ? 13 : (th > 18 ? 17 : th), bden = 16;
    int x0 = x, cx = x;
    int batch_on = 0;

    const u8 *s = (const u8 *)str;
    u32 prev = 0;
    while (*s) {
        u32 cp = rbu_utf8(&s);
        u32 next = *s ? (u32)*s : 0;
        u32 bc = g_rf[RF_BTN].tab ? rbu_btn_code(cp, prev, next) : 0;
        prev = cp;
        if (bc) {
            const u8 *bg = rbu_glyph_find(&g_rf[RF_BTN], bc);
            if (bg) {
                if (batch_on) { ui_game_tex_spr_end(); batch_on = 0; }
                const RbuFont *bf = &g_rf[RF_BTN];
                int u = *(const u16 *)(bg + 2), v = *(const u16 *)(bg + 4);
                int gw = bg[12], gh = bg[13];
                int dw = (gw * bnum + bden / 2) / bden;
                int dh = (gh * bnum + bden / 2) / bden;
                int dy = y + (th - dh) / 2;
                // Los iconos de botón oficiales llevan su propio sombreado gris-blanco: solo heredan el alfa de col
                u32 bcol = (col & 0xFF000000u) | 0x00FFFFFFu;
                ui_game_tex_bind(bf->pix, bf->pal, bf->l2w, bf->l2h, bf->bits, bf->swz, 1);
                ui_game_tex_spr(cx, dy, dw, dh, u, v, u + gw, v + gh, bcol);
                cx += (bg[8] * bnum) / bden + 1;
                continue;
            }
        }
        if (fid == RF_TITLE) cp = rbu_upper(cp);
        if (cp == ' ') { cx += (f->line_h * 3 * num) / (10 * den); continue; }
        if (cp == 0x2713) cp = 'X';
        const u8 *g = rbu_glyph_find(f, cp);
        if (!g) g = rbu_glyph_find(f, rbu_upper(cp));
        if (!g) g = rbu_glyph_find(f, '?');
        if (!g) continue;
        int gw = g[12], gh = g[13];
        if (gw > 0 && gh > 0) {
            if (!batch_on) {
                ui_game_tex_bind(f->pix, f->pal, f->l2w, f->l2h, f->bits, f->swz, lin);
                ui_game_tex_spr_begin();
                batch_on = 1;
            }
            int u = *(const u16 *)(g + 2), v = *(const u16 *)(g + 4);
            int ox = (int)(s8)g[10], oy = (int)(s8)g[11];
            int dx = cx + (ox * num) / den;
            int dy = y + (oy * num) / den;
            int dw = (gw * num + den / 2) / den;
            int dh = (gh * num + den / 2) / den;
            if (dw < 1) dw = 1;
            if (dh < 1) dh = 1;
            ui_game_tex_spr_add(dx, dy, dw, dh, u, v, u + gw, v + gh, col);
        }
        cx += (g[8] * num + den / 2) / den;
    }
    if (batch_on) ui_game_tex_spr_end();
    return cx - x0;
}

static int rbu_ftext_sh(int fid, int x, int y, u32 col, const char *str, int num, int den) {
    u32 sh = (((col >> 24) * 185 / 255) << 24);
    rbu_ftext(fid, x + 1, y + 1, sh, str, num, den);
    return rbu_ftext(fid, x, y, col, str, num, den);
}

static void rbu_ftextc(int fid, int cx, int y, u32 col, const char *str, int num, int den) {
    rbu_ftext_sh(fid, cx - rbu_fw(fid, str, num, den) / 2, y, col, str, num, den);
}

// Dibuja un icono de la fuente oficial de iconos Rock Band (RF_ICON: 0x0440..0x044A, 0x0430..0x043F).
static int rbu_icon_glyph(int x, int y, int sz, u32 code, u32 col) {
    const RbuFont *f = &g_rf[RF_ICON];
    if (!f->tab) return 0;
    const u8 *g = rbu_glyph_find(f, code);
    if (!g) return 0;
    int u = *(const u16 *)(g + 2), v = *(const u16 *)(g + 4), gw = g[12], gh = g[13];
    if (!gw || !gh) return 0;
    ui_game_tex_bind(f->pix, f->pal, f->l2w, f->l2h, f->bits, f->swz, 1);
    ui_game_tex_spr(x, y, sz, sz, u, v, u + gw, v + gh, col);
    return 1;
}

// ---- Componentes oficiales 1:1 de Rock Band Unplugged (estilo QuickPlaySelect / ConfirmationPopup / HelpBar) ----

// Tentáculos azul-petróleo oficiales (de MainMenu > start_tentacles) desplegados en la cabecera superior.
static void rbu_draw_tentacles_top(void) {
    const RbuTex *t = &g_rt[RT_TENTACLES];
    if (!t->pix) return;
    ui_game_tex_bind(t->pix, t->pal, t->l2w, t->l2h, t->bits, t->swz, 1);
    // Tentáculo izquierdo en arco desde la esquina superior izquierda (borde recto fuera de pantalla)
    {
        short xy[8] = {-18, -14,  172, -26,  -12, 56,  148, 30};
        short uv[8] = {0, 0,  0, 256,  64, 0,  64, 256};
        ui_game_tex_quad(xy, uv, 0xEEFFFFFFu);
    }
    // Tentáculo derecho entrando en arco desde la esquina superior derecha
    {
        short xy[8] = {308, -26,  498, -14,  332, 30,  492, 58};
        short uv[8] = {0, 256,  0, 0,  64, 256,  64, 0};
        ui_game_tex_quad(xy, uv, 0xEEFFFFFFu);
    }
    // Oscurece suavemente el borde superior para fundir las raíces de los tentáculos
    ui_grad(0, 0, 480, 12, 0x90000000u, 0x00000000u);
}

// Cabecera oficial estilo QuickPlaySelect (customs.jpg): fondo petróleo + ornamentos + tentáculos + título gótico + grayBar.
static void rbu_draw_header(const char *title, const char *subtitle) {
    // 1. Fondo superior petróleo oscuro (y = 0..47)
    ui_grad(0, 0, 480, 47, 0xFF281F06u, 0xFF5A480Eu);
    // Textura grunge + damasco sutil de cabecera
    if (g_rt[RT_DIRT].pix) rbu_tex(RT_DIRT, 0, 0, 480, 47, 0x44604E18u, 0, 0);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 2, 480, 45, 64, 32, 0x38908030u);
    // Ornamentos barrocos de QuickPlaySelect en verde-petróleo
    if (g_rt[RT_SPIT2].pix) {
        rbu_tex(RT_SPIT2, 108, -14, 92, 74, 0x6088741Eu, 0, 0);
        rbu_tex(RT_SPIT2, 260, -24, 96, 74, 0x5888741Eu, 1, 0);
    }
    if (g_rt[RT_B0001].pix) rbu_tex(RT_B0001, 344, -20, 96, 72, 0x688C7820u, 0, 0);
    if (g_rt[RT_B002].pix)  rbu_tex(RT_B002, 24, -10, 64, 62, 0x6088741Eu, 0, 0);
    // Cintas oficiales wt_top01 + wt_top02
    if (g_rt[RT_WT_TOP1].pix) rbu_tex(RT_WT_TOP1, 95, 0, 128, 30, 0xD8FFFFFFu, 0, 0);
    if (g_rt[RT_WT_TOP2].pix) rbu_tex(RT_WT_TOP2, 223, 0, 257, 16, 0xD8FFFFFFu, 0, 0);
    // Tentáculos oficiales azul-petróleo por encima del fondo
    rbu_draw_tentacles_top();
    // Viñetas laterales suaves en la cabecera
    if (g_rt[RT_SMOOTH].pix) {
        rbu_tex_rot90(RT_SMOOTH, 0, 0, 48, 47, 0xB0000000u, 1);
        rbu_tex_rot90(RT_SMOOTH, 432, 0, 48, 47, 0xC8000000u, 0);
    }
    // 2. Título oficial en fuente gótica Rock Band (como "SELECCIONAR CANCIÓN")
    if (title && title[0]) {
        if (g_rf[RF_TITLE].tab) {
            rbu_ftext(RF_TITLE, 98, 22, 0xD8000000u, title, 25, 39);
            rbu_ftext(RF_TITLE, 97, 21, 0xFFE4ECEEu, title, 25, 39);
        } else {
            rbu_ftext(RF_LARGE, 98, 22, 0xD8000000u, title, 22, 31);
            rbu_ftext(RF_LARGE, 97, 21, 0xFFE4ECEEu, title, 22, 31);
        }
    }
    // 3. Barra gris metálica oficial (grayBar, y = 47..60, como "ORDENADO POR DÉCADA")
    ui_grad(0, 47, 480, 14, 0xFFA6AAA8u, 0xFF727678u);
    ui_rect(0, 47, 480, 1, 0x80FFFFFFu);
    ui_rect(0, 60, 480, 1, 0xD0000000u);
    // Desvanecido oscuro en ambos extremos de grayBar (como smoothBorder en QuickPlaySelect)
    ui_quad(0, 47, 92, 47, 92, 61, 0, 61, 0xE8000000u, 0x00000000u);
    ui_quad(336, 47, 480, 47, 480, 61, 336, 61, 0x00000000u, 0xE8000000u);
    if (subtitle && subtitle[0]) {
        rbu_ftext(RF_LIST, 98, 46, 0xFF141618u, subtitle, 1, 1);
    }
}

// Panel damasco enmarcado idéntico a bannerLT / bannerRT de QuickPlaySelect (customs.jpg).
// floral_right = 1 usa quick_bannerCorner_2 (flores, panel derecho); 0 usa quick_bannercorner02 (panel izquierdo).
static void rbu_draw_ornate_panel(int x, int y, int w, int h, int floral_right) {
    // 1. Fondo negro translúcido + mosaico damasco oficial (quick_bannerPattern o help_pattern)
    ui_rect(x, y, w, h, 0xDE06080Au);
    if (g_rt[RT_BANNER_PAT].pix) {
        rbu_tile(RT_BANNER_PAT, x, y, w, h, 64, 64, 0x3650483Cu);
    } else if (g_rt[RT_HELP_PAT].pix) {
        rbu_tile(RT_HELP_PAT, x, y, w, h, 64, 32, 0x2E50483Cu);
    }
    // Sombra interior superior bajo grayBar
    ui_grad(x, y, w, 10, 0x90000000u, 0x00000000u);
    // 2. Cenefas de encaje oficiales en izquierda, derecha y abajo (quick_bannerTrim_1 o help_trim)
    int tid = g_rt[RT_BANNER_TRIM].pix ? RT_BANNER_TRIM : RT_HELP_TRIM;
    u32 trim_col = 0xE0C8A070u;   // gris-azulado metálico exacto de customs.jpg (ABGR)
    if (g_rt[tid].pix) {
        rbu_trim_v(tid, x - 3, y, 7, h, trim_col, 1);
        rbu_trim_v(tid, x + w - 4, y, 7, h, trim_col, 0);
        rbu_trim_h(tid, x, y + h - 4, w, 7, trim_col);
    } else {
        ui_rect(x, y, 1, h, 0xFF6E5B40u);
        ui_rect(x + w - 1, y, 1, h, 0xFF6E5B40u);
        ui_rect(x, y + h - 1, w, 1, 0xFF6E5B40u);
    }
    // 3. Esquinas ornamentales azules oficiales en abajo-izquierda y abajo-derecha
    int cid = floral_right ? (g_rt[RT_CORNER_R].pix ? RT_CORNER_R : RT_CORNER_L)
                           : (g_rt[RT_CORNER_L].pix ? RT_CORNER_L : RT_CORNER_R);
    if (g_rt[cid].pix) {
        int cs = 46;
        u32 ccol = 0xFFE8A438u;   // azul-cian eléctrico del adorno floral de customs.jpg (ABGR: R=38, G=A4, B=E8)
        rbu_tex(cid, x - 10, y + h - cs + 8, cs, cs, ccol, 0, 1);
        rbu_tex(cid, x + w - cs + 10, y + h - cs + 8, cs, cs, ccol, 1, 1);
    }
}

// Caja de contador ornamental dentro del panel izquierdo (idéntica a "2 CANCIONES" en customs.jpg).
static void rbu_draw_swirl_box(int x, int y, int w, int h, const char *text) {
    // Fondo semitransparente con degradado lateral
    ui_rect(x + 12, y, w - 24, h, 0x42D0DCE0u);
    ui_quad(x, y, x + 12, y, x + 12, y + h, x, y + h, 0x00D0DCE0u, 0x42D0DCE0u);
    ui_quad(x + w - 12, y, x + w, y, x + w, y + h, x + w - 12, y + h, 0x42D0DCE0u, 0x00D0DCE0u);
    // Líneas finas superior e inferior
    ui_rect(x + 10, y, w - 20, 1, 0x68FFFFFFu);
    ui_rect(x + 10, y + h - 1, w - 20, 1, 0x68FFFFFFu);
    // Filigranas espejadas arriba y abajo (quick_newBorder_4)
    if (g_rt[RT_SWIRL].pix) {
        int mx = x + w / 2;
        u32 sc = 0x80E0E8ECu;
        rbu_tex(RT_SWIRL, mx - 30, y - 13, 30, 13, sc, 1, 0);
        rbu_tex(RT_SWIRL, mx,      y - 13, 30, 13, sc, 0, 0);
        rbu_tex(RT_SWIRL, mx - 30, y + h,  30, 13, sc, 1, 1);
        rbu_tex(RT_SWIRL, mx,      y + h,  30, 13, sc, 0, 1);
    }
    if (text && text[0]) {
        rbu_ftextc(RF_MED, x + w / 2, y + (h - 17) / 2, 0xFFE6ECEEu, text, 9, 10);
    }
}

// Barra de desplazamiento oficial de QuickPlaySelect (columna metálica con remates + pulgar azul acero).
static void rbu_draw_scrollbar(int x, int y, int h, int pos, int vis, int total) {
    if (g_rt[RT_SB_MID].pix && g_rt[RT_SB_END].pix) {
        rbu_tex(RT_SB_MID, x, y + 8, 8, h - 16, 0xE8FFFFFFu, 0, 0);
        rbu_tex(RT_SB_END, x - 4, y - 2, 16, 12, 0xF0FFFFFFu, 0, 1);
        rbu_tex(RT_SB_END, x - 4, y + h - 10, 16, 12, 0xF0FFFFFFu, 0, 0);
    } else {
        ui_rect(x, y, 6, h, 0xFF182026u);
    }
    int inner_y = y + 8, inner_h = h - 16;
    if (inner_h < 16) inner_h = 16;
    int th = total > vis ? (inner_h * vis) / total : inner_h;
    if (th < 18) th = 18;
    int maxp = total > vis ? (total - vis) : 1;
    if (pos < 0) pos = 0; else if (pos > maxp) pos = maxp;
    int ty = inner_y + (total > vis ? ((inner_h - th) * pos) / maxp : 0);
    ui_rect(x + 2, ty, 4, th, 0xFF9C7E52u);   // azul acero oficial de sliderBar_1 (customs.jpg)
    ui_rect(x + 2, ty, 4, 2,  0xFFD4BA88u);
}

// Barra de selección oliva-dorado oficial de QuickPlaySelect (highlightthingy).
static void rbu_draw_highlight(int x, int y, int w, int h) {
    // Relleno oliva-dorado semitransparente con bordes desvanecidos
    ui_rect(x + 14, y, w - 28, h, 0xCC0D5A62u);
    ui_quad(x, y, x + 14, y, x + 14, y + h, x, y + h, 0x000D5A62u, 0xCC0D5A62u);
    ui_quad(x + w - 14, y, x + w, y, x + w, y + h, x + w - 14, y + h, 0xCC0D5A62u, 0x000D5A62u);
    // Líneas blancas finas arriba y abajo desvanecidas en los extremos
    ui_rect(x + 14, y, w - 28, 1, 0xE8FFFFFFu);
    ui_quad(x, y, x + 14, y, x + 14, y + 1, x, y + 1, 0x00FFFFFFu, 0xE8FFFFFFu);
    ui_quad(x + w - 14, y, x + w, y, x + w, y + 1, x + w - 14, y + 1, 0xE8FFFFFFu, 0x00FFFFFFu);
    ui_rect(x + 14, y + h - 1, w - 28, 1, 0xD8FFFFFFu);
    ui_quad(x, y + h - 1, x + 14, y + h - 1, x + 14, y + h, x, y + h, 0x00FFFFFFu, 0xD8FFFFFFu);
    ui_quad(x + w - 14, y + h - 1, x + w, y + h - 1, x + w, y + h, x + w - 14, y + h, 0xD8FFFFFFu, 0x00FFFFFFu);
}

// Franja de categoría verde-petróleo (idéntica a "ÉXITOS DE LOS 70 (3 CANCIONES)" en customs.jpg).
static void rbu_draw_catbar(int x, int y, int w, int h, const char *left, const char *right) {
    ui_grad(x, y, w, h, 0xE05E500Eu, 0xE83A3008u);
    if (g_rt[RT_BANNER_PAT].pix) rbu_tile(RT_BANNER_PAT, x, y, w, h, 48, 48, 0x30C0B040u);
    ui_rect(x, y, w, 1, 0x90B8A848u);
    ui_rect(x, y + h - 1, w, 1, 0x90101010u);
    if (left && left[0]) rbu_ftext_sh(RF_LARGE, x + 8, y - 1, 0xFFFFFFFFu, left, h - 2, 26);
    if (right && right[0]) {
        int rw = rbu_fw(RF_LARGE, right, h - 3, 28);
        rbu_ftext_sh(RF_LARGE, x + w - rw - 6, y, 0xFFE0ECEEu, right, h - 3, 28);
    }
}

// Barra inferior oficial HelpBar (y = 246..272, idéntica a customs.jpg con botones PlayStation oficiales).
static void rbu_draw_helpbar(const char *left, const char *center, const char *right) {
    ui_rect(0, 247, 480, 25, 0xF8040507u);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 248, 480, 24, 64, 32, 0x26606468u);
    if (g_rt[RT_HELP_TRIM].pix) rbu_trim_h(RT_HELP_TRIM, 0, 245, 480, 7, 0xD8A8ACB0u);
    else ui_rect(0, 247, 480, 1, 0xFF707880u);
    u32 col = 0xFFD8D8D8u;
    int ty = 252;
    if (left && left[0])   rbu_ftext_sh(RF_LIST, 8, ty, col, left, 1, 1);
    if (center && center[0]) rbu_ftextc(RF_LIST, 240, ty, col, center, 1, 1);
    if (right && right[0]) rbu_ftext_sh(RF_LIST, 472 - rbu_fw(RF_LIST, right, 1, 1), ty, col, right, 1, 1);
}

// Fondo completo oscuro con ornamentos finos laterales (para pantallas completas tipo QuickPlaySelect).
static void rbu_draw_screen_bg(void) {
    ui_grad(0, 0, 480, 272, 0xFF141008u, 0xFF060708u);
    if (g_rt[RT_FINELINES].pix) {
        rbu_tex(RT_FINELINES, -18, 60, 64, 150, 0x70504420u, 0, 0);
        rbu_tex(RT_FINELINES, 434, 60, 64, 150, 0x70504420u, 1, 0);
    }
}

// Diálogo oficial estilo ConfirmationPopup ("GUARDADO AUTOMÁTICO"): banda horizontal damasco con cenefa barroca.
static void rbu_draw_popup_band(int y, int h, const char *title) {
    // Oscurece el resto de la pantalla dejando ver el fondo animado del juego arriba y abajo
    ui_rect(0, 0, 480, y, 0xBC000000u);
    ui_rect(0, y + h, 480, 272 - (y + h), 0xBC000000u);
    // Banda principal damasco oscuro a todo lo ancho (idéntica a ConfirmationPopup)
    ui_rect(0, y, 480, h, 0xF6080A0Du);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, y, 480, h, 64, 32, 0x2E746C58u);
    // Suave sombra interior en los extremos
    ui_grad(0, y, 480, 14, 0x80000000u, 0x00000000u);
    ui_grad(0, y + h - 14, 480, 14, 0x00000000u, 0x80000000u);
    // Cenefa barroca oficial superior e inferior
    int trim = g_rt[RT_POPUP_TRIM].pix ? RT_POPUP_TRIM : (g_rt[RT_TOP_PAT].pix ? RT_TOP_PAT : RT_HELP_TRIM);
    if (g_rt[trim].pix) {
        int th = (trim == RT_HELP_TRIM) ? 8 : 12;
        rbu_trim_h(trim, 0, y - th / 2, 480, th, 0xE0C8C0B4u);
        rbu_trim_h(trim, 0, y + h - th / 2, 480, th, 0xE0C8C0B4u);
    } else {
        ui_rect(0, y, 480, 1, 0xFF9098A0u);
        ui_rect(0, y + h - 1, 480, 1, 0xFF9098A0u);
    }
    // Título oficial centrado arriba de la banda
    if (title && title[0]) {
        if (g_rf[RF_TITLE].tab) {
            rbu_ftextc(RF_TITLE, 240, y + 6, 0xFFE8ECEEu, title, 22, 39);
        } else {
            rbu_ftextc(RF_LARGE, 240, y + 6, 0xFFE8ECEEu, title, 20, 31);
        }
        // Separador sutil con degradado horizontal bajo el título
        ui_rect(120, y + 32, 240, 1, 0x50FFFFFFu);
        ui_quad(48, y + 32, 120, y + 32, 120, y + 33, 48, y + 33, 0x00FFFFFFu, 0x50FFFFFFu);
        ui_quad(360, y + 32, 432, y + 32, 432, y + 33, 360, y + 33, 0x50FFFFFFu, 0x00FFFFFFu);
    }
}
