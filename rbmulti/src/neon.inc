// ---- «UNPLUGGED ⚡ DELUXE»: logo de neón-cian eléctrico en el menú principal ----
// (incluido en mp.c) Borra el garabato rojo «UNPLUGGED» de rbu_logo01sm..03sm EN MEMORIA
// (oscureciendo los tonos rojos de su paleta CLUT sin modificar ni redistribuir archivos del juego)
// y dibuja encima nuestro letrero «UNPLUGGED» + «⚡ DELUXE» sincronizado con posición y alfa.
static u32 nl_menu, nl_node[4], nl_retry;
static int nl_ok, nl_logged;
static float nl_lv[7], nl_unp;              // brillo de ⚡ D E L U X E (7 piezas) y de UNPLUGGED
static const u8 *nl_q[7];
static u8 nl_qn[7], nl_wait[7];             // patrón de parpadeo en curso por pieza (en centésimas, a 25 Hz)
static u32 nl_t, nl_step;
static int nl_next_l, nl_next_w, nl_next_s, nl_boom;
typedef struct { float x, y, vx, vy, age, life, len; u8 col; } Chispa;
#define NCH 60
static Chispa nl_ch[NCH];
static int nl_chi;

// Geometría de la fila ⚡ DELUXE para origen de chispas (MainMenu / StartScreen)
typedef struct { float x, y, co, si, w, h, v0, v1; } Sitio;
static const Sitio NL_MENU = {279.0f, 77.6f, 0.971549f, 0.236838f, 60.0f, 9.2f, 3.2f, 7.6f};
static const Sitio *nl_s = &NL_MENU;

static const u8 NLP_TEMBLOR[]  = {55, 72, 55};
static const u8 NLP_CORTE[]    = {32, 14, 12, 12, 65, 50, 112};
static const u8 NLP_APAGON[]   = {30, 12, 10, 14, 10, 12, 48};
static const u8 NLP_FOGONAZO[] = {148, 128, 114};
static const u8 NLP_L1[]       = {24, 12, 74, 22, 98};
static const u8 NLP_L2[]       = {28, 72, 18, 92};
static const u8 NLP_L3[]       = {12, 10, 54, 12, 12, 84, 34, 110};
static const u8 NLP_INICIO[]   = {0, 0, 0, 0, 0, 58, 14, 8, 8, 84, 34, 112};

static float nl_r(float a, float b) { return a + (b - a) * (float)(rnd32() >> 16) * (1.0f / 65535.0f); }
static void nl_put(int l, const u8 *p, int n, int wait) { nl_q[l] = p; nl_qn[l] = (u8)n; nl_wait[l] = (u8)wait; }
#define NL_WORD(p, lag) do { for (int l_ = 0; l_ < 7; l_++) nl_put(l_, p, sizeof(p), (lag) && (rnd32() % 3 == 0)); } while (0)

// Borra los rojos del garabato «UNPLUGGED» en las 3 texturas pequeñas del MainMenu.
static int nl_erase(void) {
    static const char *const nm[3] = {"rbu_logo01sm", "rbu_logo02sm", "rbu_logo03sm"};
    for (int i = 0; i < 3; i++) {
        u32 n = ui_node_find(nl_node[3], nm[i]);
        u32 r = n ? R32(n + 0x164) : 0;
        u32 t = valid_ptr(r) ? R32(r) : 0;
        if (!valid_ptr(t) || R32(t + 4) != (i == 1 ? 0x00400020u : 0x00400040u) || R32(t + 0xC) != 0x01080500) {
            if (!nl_logged) {
                nl_logged = 1;
                logf("neon: MainMenu tex %s inesperado (n=%x t=%x d4=%x dc=%x)",
                     nm[i], n, t, valid_ptr(t) ? R32(t + 4) : 0, valid_ptr(t) ? R32(t + 0xC) : 0);
            }
            return 0;
        }
        u32 pal = R32(t + 0x1C);
        int ch = 0;
        if (!valid_ptr(pal)) return 0;
        for (int k = 0; k < 256; k++) {
            u32 c = R32(pal + 4 * k);
            int cr = c & 255, cg = (c >> 8) & 255, cb = (c >> 16) & 255;
            if (cr > cg + 6 && cr > cb + 6) { R32(pal + 4 * k) = c & 0xFF000000; ch = 1; }
        }
        if (ch) ui_flush((void *)pal, 1024);
    }
    if (!nl_logged) { nl_logged = 1; logf("neon: MainMenu logo parcheado OK"); }
    return 1;
}

static int nl_find(void) {
    u32 m = ui_menu_ptr("MainMenu");
    if (m == nl_menu && nl_ok && nl_retry % 30) { nl_retry++; return 1; }
    if (m != nl_menu) { nl_menu = m; nl_ok = 0; nl_retry = 0; }
    if (nl_retry++ % 30 && !nl_ok) return 0;
    static const char *const nm[4] = {"front_black", "MainMenu_all", "RB2logo_reposition", "UIElement_1"};
    for (int i = 0; i < 4; i++) {
        if (!valid_ptr(nl_node[i] = ui_node_find(i == 3 ? nl_node[2] : m, nm[i]))) return nl_ok = 0;
    }
    return nl_ok = nl_erase();
}

static void nl_spark(float x, float y, int side, float an, float sp, int col) {
    Chispa *c = &nl_ch[nl_chi]; nl_chi = (nl_chi + 1) % NCH;
    c->x = x; c->y = y;
    c->vx = side * sp * fsin(an + 1.5708f);
    c->vy = sp * fsin(an);
    c->age = -nl_r(0, 1.5f);
    c->life = nl_r(13, 28);
    c->len = 0;
    c->col = (u8)col;
}

// Chispas eléctricas cian/blancas saliendo del rayo ⚡ y de los bordes de DELUXE
static void nl_burst2(int n, float a0, float a1, float v0, float v1) {
    const Sitio *s = nl_s;
    float h = s->h;
    for (int i = 0; i < n; i++) {
        float u, v;
        int side, k = i % 6, r = rnd32() % 100;
        if (k == 0 || r < 42) { u = 2.0f; v = nl_r(-1.05f * h, 0.5f); side = -1; }            // desde el rayo ⚡
        else if (k == 1 || r < 74) { u = s->w; v = nl_r(-0.95f * h, -0.5f); side = 1; }       // extremo derecho
        else { u = nl_r(0, s->w - 2.0f); v = (rnd32() & 1) ? 1.5f : -h - 1.5f; side = (rnd32() & 1) ? 1 : -1; }
        nl_spark(s->x + u * s->co - v * s->si, s->y + u * s->si + v * s->co, side, nl_r(a0, a1), nl_r(v0, v1), 0);
    }
}
static void nl_burst(int n) { nl_burst2(n, -0.90f, 0.28f, nl_s->v0, nl_s->v1); }

static float nl_acc;
static void nl_chispas(float dt, float vis) {
    for (int i = 0; i < NCH; i++) {
        Chispa *c = &nl_ch[i];
        if (c->life <= 0) continue;
        float d = dt;
        if (c->age < 0) { c->age += dt; if (c->age <= 0) continue; d = c->age; } else c->age += dt;
        if (c->age >= c->life) { c->life = 0; continue; }
        c->x += c->vx * d; c->y += c->vy * d; c->len += d;
        float f = 1.0f - 0.085f * d; if (f < 0) f = 0;
        c->vx *= f; c->vy = c->vy * f + 0.10f * d;
        float k = c->age / c->life;
        // Resplandor neón-cian eléctrico
        ui_neon_glow((int)c->x, (int)c->y, 6, 0.20f * (1.0f - k), 0.90f - 0.30f * k, 1.0f, 0.36f * vis * (1.0f - k));
    }
    ui_neon_sparks_begin();
    for (int i = 0; i < NCH; i++) {
        Chispa *c = &nl_ch[i];
        if (c->life <= 0 || c->age <= 0) continue;
        float k = c->age / c->life;
        float q = 0.80f * vis * (1.0f - k * k);
        float l = c->len < 2.8f ? c->len : 2.8f;
        // Núcleo blanco-hielo que enfría hacia cian eléctrico puro
        float rr = q * (c->col ? 0.95f * (1.0f - k) : 0.72f * (1.0f - k) * (1.0f - k));
        float gg = q * (0.98f - 0.18f * k);
        float bb = q;
        ui_neon_spark(c->x, c->y, c->x - c->vx * l, c->y - c->vy * l + 0.05f * l * l, 0.85f - 0.3f * k, rr, gg, bb);
    }
}

// Banda oscura translúcida detrás de «⚡ DELUXE» para que destaque nítidamente sobre las alas del logo
static void nl_backing(float x0, float y0, float co, float si, float u0, float u1, float v0, float v1, float alpha) {
    int a = (int)(alpha * 255.0f);
    if (a <= 2) return;
    if (a > 230) a = 230;
    u32 c = (u32)a << 24;
    ui_fx_begin(0);
    ui_fx_v(x0 + u0 * co - v0 * si, y0 + u0 * si + v0 * co, c);
    ui_fx_v(x0 + u1 * co - v0 * si, y0 + u1 * si + v0 * co, c);
    ui_fx_v(x0 + u0 * co - v1 * si, y0 + u0 * si + v1 * co, c);
    ui_fx_v(x0 + u1 * co - v1 * si, y0 + u1 * si + v1 * co, c);
    ui_fx_cut();
    ui_fx_end();
}

static void nl_tick(void) {                 // un paso de 40 ms (25 Hz)
    float s = 0;
    for (int l = 0; l < 7; l++) {
        float v = 1.0f + 0.045f * fsin(nl_step * (0.44f + 0.05f * l) + l) - (rnd32() % 100 < 12 ? 0.12f : 0);
        if (nl_qn[l]) {
            if (nl_wait[l]) nl_wait[l]--;
            else { v = *nl_q[l]++ * 0.01f * nl_r(0.92f, 1.08f); nl_qn[l]--; }
        }
        nl_lv[l] = v;
        s += v;
    }
    nl_unp = s < 3.6f ? 0.90f : 1.0f + 0.025f * fsin(nl_step * 0.33f);
    nl_step = (nl_step + 1) & 1023;
    if (nl_boom && --nl_boom == 0) { NL_WORD(NLP_FOGONAZO, 0); nl_burst(7 + rnd32() % 5); return; }
    if (nl_boom) return;
    if (--nl_next_s <= 0) {
        NL_WORD(NLP_APAGON, 0);
        nl_boom = sizeof(NLP_APAGON) + 1;
        nl_next_s = 95 + rnd32() % 80;
        nl_next_w = 32 + rnd32() % 30;
        nl_next_l = 12 + rnd32() % 12;
        return;
    }
    if (--nl_next_w <= 0) {
        if (rnd32() % 5 < 3) NL_WORD(NLP_TEMBLOR, 1); else NL_WORD(NLP_CORTE, 1);
        nl_next_w = 35 + rnd32() % 45;
    }
    if (--nl_next_l <= 0) {
        int l = rnd32() % 7, k = rnd32() % 3;
        if (!nl_qn[l]) {
            if (k == 0) nl_put(l, NLP_L1, sizeof(NLP_L1), 0);
            else if (k == 1) nl_put(l, NLP_L2, sizeof(NLP_L2), 0);
            else nl_put(l, NLP_L3, sizeof(NLP_L3), 0);
        }
        nl_next_l = 10 + rnd32() % 15;
    }
}

static void neon_frame(void) {
    static int was;
    u32 now = sceKernelGetSystemTimeLow();
    if (!top_is("MainMenu") || !nl_find()) { was = 0; return; }
    if (!was) {
        was = 1; nl_t = now; nl_boom = 0; nl_acc = 0;
        nl_next_s = 70 + rnd32() % 45; nl_next_w = 45; nl_next_l = 25;
        nl_s = &NL_MENU;
        NL_WORD(NLP_INICIO, 1);
        for (int i = 0; i < NCH; i++) nl_ch[i].life = 0;
        for (int l = 0; l < 7; l++) nl_lv[l] = 0;
        nl_unp = 0.90f;
    }
    float dt = (now - nl_t) * (1.0f / 40000.0f);
    if (dt > 5.0f) dt = 5.0f;
    nl_t = now; nl_acc += dt;
    while (nl_acc >= 1.0f) { nl_acc -= 1.0f; nl_tick(); }

    float vis = (1.0f - RF(nl_node[0] + 0x9C)) * RF(nl_node[1] + 0x9C) * RF(nl_node[2] + 0x9C) * RF(nl_node[3] + 0x9C);
    if (!(vis > 0.02f)) return;
    if (vis > 1.0f) vis = 1.0f;

    int dx = (int)(RF(nl_node[1] + 0x70) + RF(nl_node[2] + 0x70) + RF(nl_node[3] + 0x70) + 1000.5f) - 1249;
    int dy = (int)(RF(nl_node[1] + 0x74) + RF(nl_node[2] + 0x74) + RF(nl_node[3] + 0x74) + 1000.5f) - 1014;

    ui_neon_begin(dx, dy, 0);
    // Sombra oscura sutil bajo ⚡ DELUXE
    nl_backing(279.0f, 77.6f, 0.971549f, 0.236838f, -4.0f, 62.0f, -11.0f, 2.0f, 0.68f * vis);
    for (int i = 0; i < NEON_N; i++) ui_neon_off(i, vis);

    float avg = 0;
    for (int l = 0; l < 7; l++) avg += nl_lv[l];
    avg *= (1.0f / 7.0f);

    // Resplandor ambiental neón-cian sobre UNPLUGGED y ⚡ DELUXE
    for (int k = 0; k < 3; k++) {
        ui_neon_light(282 + k * 24, 60 + k * 6, 40, 26, 0.08f, 0.85f, 1.0f, 0.40f * nl_unp * vis);
    }
    for (int k = 0; k < 3; k++) {
        ui_neon_light(285 + k * 20, 74 + k * 5, 34, 22, 0.25f, 0.94f, 1.0f, 0.34f * avg * vis);
    }
    if (avg > 1.12f) {
        ui_neon_light(308, 76, 76, 50, 0.55f, 0.96f, 1.0f, (avg - 1.0f) * 0.85f * vis);
    }

    // Tubos encendidos: 0..1 = UNPLUGGED, 2 = ⚡, 3..8 = DELUXE
    ui_neon_on(0, nl_unp * vis);
    ui_neon_on(1, nl_unp * vis);
    for (int l = 0; l < 7; l++) ui_neon_on(2 + l, nl_lv[l] * vis);

    nl_chispas(dt, vis);
    ui_neon_end();
}
