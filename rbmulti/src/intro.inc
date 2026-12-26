// ---- Pantalla de inicio (StartScreen): rayo eléctrico neón-cian enciende «UNPLUGGED ⚡ DELUXE» ----
// (incluido en mp.c, detrás de neon.inc) Borra el garabato rojo de RBU_logo01/RBU_logo02 en memoria,
// anima la caída del rayo una vez por arranque (sin requerir archivos externos) y deja el neón vivo.

#define IT_DX0 171.897f
#define IT_DY0 196.909f
#define IT_CO  0.998536f
#define IT_SI  -0.054082f
#define IT_DW  127.400f
#define IT_DH  19.800f

static u32 it_sd;
static float it_rnd(float a, float b) {
    it_sd = it_sd * 1664525u + 1013904223u;
    return a + (b - a) * (float)(it_sd >> 16) * (1.0f / 65535.0f);
}
static float cl1(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float it_sqrt(float v) {
    float r;
    if (v <= 0) return 0;
    __asm__("sqrt.s %0, %1" : "=f"(r) : "f"(v));
    return r;
}
static float it_exp(float v) {
    if (v > 0) v = 0;
    v = 1.0f + v * (1.0f / 64.0f);
    if (v < 0) return 0;
    for (int i = 0; i < 6; i++) v *= v;
    return v;
}

#define IT_PTS 33
static float qx[IT_PTS], qy[IT_PTS], qa[IT_PTS], qb[IT_PTS];
static void it_perp(int n) {
    for (int i = 0; i < n; i++) {
        int a = i ? i - 1 : 0, b = i < n - 1 ? i + 1 : i;
        float x = qx[b] - qx[a], y = qy[b] - qy[a], l = it_sqrt(x * x + y * y);
        if (l < 0.001f) l = 0.001f;
        qa[i] = -y / l; qb[i] = x / l;
    }
}
static void it_side(int n, const float *w0, const float *w1, float m, u32 c0, u32 c1) {
    for (int i = 0; i < n; i++) {
        float a = w0[i] * m, b = w1[i] * m;
        ui_fx_v(qx[i] + qa[i] * a, qy[i] + qb[i] * a, c0);
        ui_fx_v(qx[i] + qa[i] * b, qy[i] + qb[i] * b, c1);
    }
    ui_fx_cut();
}
static void it_line(int n, float w, float w_end, float g, u32 c, u32 cg) {
    float a[IT_PTS] = {0}, b[IT_PTS] = {0}, z[IT_PTS] = {0};
    for (int i = 0; i < n; i++) {
        a[i] = (w + (w_end - w) * (float)i / (float)(n - 1)) * 0.5f;
        b[i] = a[i] + g;
        z[i] = 0;
    }
    if (g > 0) {
        it_side(n, z, b,  1, cg, 0xFF000000);
        it_side(n, z, b, -1, cg, 0xFF000000);
    }
    if (w <= 0) return;
    for (int i = 0; i < n; i++) z[i] = -a[i];
    it_side(n, z, a, 1, c, c);
}
static int it_jag(float ax, float ay, float bx, float by, float am, int lv) {
    int n = 1 << lv;
    qx[0] = ax; qy[0] = ay; qx[n] = bx; qy[n] = by;
    for (int s = n; s > 1; s >>= 1) {
        for (int i = 0; i < n; i += s) {
            float x = qx[i + s] - qx[i], y = qy[i + s] - qy[i], k = it_rnd(-am, am);
            int m = i + s / 2;
            qx[m] = (qx[i] + qx[i + s]) * 0.5f - y * k;
            qy[m] = (qy[i] + qy[i + s]) * 0.5f + x * k;
        }
    }
    it_perp(n + 1);
    return n + 1;
}

#define IT_T_UNP  0.55f   // arranca UNPLUGGED parpadeando
#define IT_T_STRK 1.15f   // cae el rayo eléctrico neón-cian y enciende ⚡ DELUXE
#define IT_IMPX   180.0f  // centro del rayo ⚡ en StartScreen
#define IT_IMPY   185.0f

static const struct { short a, b, k; u8 s; } it_ray[7] = {
    {0, 50, 130, 0}, {50, 110, 95, 0}, {110, 170, 42, 1},
    {190, 250, 125, 2}, {250, 330, 75, 2}, {330, 400, 40, 3}, {400, 480, 18, 3}
};
static const u8 it_unp_seq[14] = {0, 45, 0, 15, 75, 20, 0, 55, 92, 25, 18, 88, 108, 95};
static u32 it_seed;

static int it_branch(float x, float y, float dx, float dy, float am) {
    return it_jag(x, y, x + dx, y + dy, am, 3);
}

static void it_bolt(int s, float k, float vis) {
    it_sd = it_seed + (u32)s * 7919u;
    u32 c  = k < 0.6f ? ui_lum(0.35f, 0.90f, 1.0f, k * vis) : ui_lum(0.95f, 1.0f, 1.0f, k * vis);
    u32 g1 = ui_lum(0.15f, 0.88f, 1.0f, k * vis * 0.85f);
    u32 g2 = ui_lum(0.08f, 0.78f, 1.0f, k * vis * 0.34f);
    u32 c2 = ui_lum(0.55f, 0.95f, 1.0f, k * vis * 0.65f);
    u32 g3 = ui_lum(0.10f, 0.82f, 1.0f, k * vis * 0.32f);
    ui_fx_begin(1);
    for (int q = 0; q < 3; q++) {
        float bx[12], by[12], x0 = q == 0 ? 220.0f : q == 1 ? 105.0f : 340.0f;
        int nb = q ? 3 : 8;
        int n = it_jag(x0 + it_rnd(-20, 20), -6, IT_IMPX, IT_IMPY, 0.22f, 5);
        for (int i = 0; i < nb; i++) { int j = 2 + (int)it_rnd(0, 24); bx[i] = qx[j]; by[i] = qy[j]; }
        it_line(n, q ? 2.2f : 5.0f, q ? 1.5f : 3.4f, q ? 6 : 9, c, g1);
        for (int i = 0; i <= n / 2; i++) { qx[i] = qx[2 * i]; qy[i] = qy[2 * i]; }
        it_perp(n / 2 + 1);
        it_line(n / 2 + 1, 0, 0, q ? 16 : 30, 0, g2);
        for (int i = 0; i < nb; i++) {
            float l = it_rnd(q ? 22 : 32, q ? 56 : 88);
            float sx = it_rnd(-1, 1) < 0 ? -1.0f : 1.0f;
            n = it_branch(bx[i], by[i], sx * l * it_rnd(0.5f, 1.0f), l * it_rnd(0.4f, 1.0f), 0.23f);
            it_line(n, 1.4f, 0.3f, 4, c2, g3);
        }
    }
    for (int i = 0; i < 6; i++) {
        float sx = it_rnd(-1, 1) < 0 ? -1.0f : 1.0f;
        int n = it_branch(IT_IMPX, IT_IMPY, sx * it_rnd(24, 90), it_rnd(-16, 28), 0.25f);
        it_line(n, 1.5f, 0.4f, 4, c2, g3);
    }
    ui_fx_end();
}

static void it_wave(float t, float vis) {
    float u = (t - IT_T_STRK) / 0.38f;
    if (u <= 0 || u >= 1) return;
    float q = 1.0f - (1.0f - u) * (1.0f - u), w = 2.0f + 5.0f * (1.0f - u);
    u32 c = ui_lum(0.28f, 0.94f, 1.0f, 0.55f * (1.0f - u) * vis);
    ui_fx_begin(1);
    for (int m = -1; m <= 1; m += 2) {
        for (int i = 0; i <= 32; i++) {
            float a = i * 0.19634954f;
            float x = fsin(a + 1.5707963f), y = fsin(a);
            float rx = 4 + 120 * q, ry = 2.5f + 62 * q;
            ui_fx_v(IT_IMPX + x * rx, IT_IMPY + y * ry, c);
            ui_fx_v(IT_IMPX + x * (rx + m * w), IT_IMPY + y * (ry + m * w), 0xFF000000);
        }
        ui_fx_cut();
    }
    ui_fx_end();
}

static void it_arcs(float t, float vis) {
    float u = t - IT_T_STRK - 0.28f;
    if (u <= 0 || u >= 1.20f) return;
    it_sd = it_seed + 991u * (u32)(u / 0.07f);
    for (int i = 0; i < 4; i++) it_rnd(0, 1);
    if (it_rnd(0, 1) < 0.25f + u * 0.4f) return;
    float k = vis * (1.0f - u / 1.5f);
    ui_fx_begin(1);
    for (int i = u < 0.6f ? 3 : 1; i > 0; i--) {
        float a = it_rnd(-6, IT_DW - 12);
        float v = it_rnd(-IT_DH - 2, 3);
        float l = it_rnd(22, 46), h = it_rnd(-8, 8);
        float ax = IT_DX0 + a * IT_CO - v * IT_SI, ay = IT_DY0 + a * IT_SI + v * IT_CO;
        float bx = IT_DX0 + (a + l) * IT_CO - (v + h) * IT_SI, by = IT_DY0 + (a + l) * IT_SI + (v + h) * IT_CO;
        int n = it_jag(ax, ay, bx, by, 0.30f, 4);
        it_line(n, 1.0f, 0.5f, 4.5f, ui_lum(0.75f, 0.98f, 1.0f, k), ui_lum(0.15f, 0.85f, 1.0f, k * 0.55f));
    }
    ui_fx_end();
}

static void it_full(int m, u32 c) {
    ui_fx_begin(m);
    ui_fx_v(0, 0, c); ui_fx_v(480, 0, c); ui_fx_v(0, 272, c); ui_fx_v(480, 272, c);
    ui_fx_cut();
    ui_fx_end();
}

static const Sitio IT_SITIO = {IT_DX0, IT_DY0, IT_CO, IT_SI, IT_DW, IT_DH, 4.0f, 9.2f};
static u32 it_black, it_all, it_logo[2], it_last;
static int it_on, it_done, it_ev, it_frames, it_logged;
static float it_t;

static int it_erase(void) {
    u32 m = ui_menu_ptr("StartScreen"), lg = m ? ui_node_find(m, "RB2logo_reposition") : 0;
    if (!valid_ptr(lg)) return 0;
    for (int i = 0; i < 2; i++) {
        u32 n = ui_node_find(lg, i ? "RBU_logo02" : "RBU_logo01");
        u32 r = n ? R32(n + 0x164) : 0;
        u32 t = valid_ptr(r) ? R32(r) : 0;
        if (!valid_ptr(t) || R32(t + 4) != (i ? 0x00800040u : 0x00800100u) || R32(t + 0xC) != 0x01080500) {
            if (!it_logged) {
                it_logged = 1;
                logf("intro: StartScreen tex %d inesperado (n=%x t=%x d4=%x dc=%x)",
                     i, n, t, valid_ptr(t) ? R32(t + 4) : 0, valid_ptr(t) ? R32(t + 0xC) : 0);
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
    if (!it_logged) { it_logged = 1; logf("intro: StartScreen logo parcheado OK"); }
    return 1;
}

static void intro_frame(void) {
    u32 now = sceKernelGetSystemTimeLow();
    u32 m = top_is("StartScreen") ? ui_menu_ptr("StartScreen") : 0;
    if (!m) {
        if (it_on) {
            if (valid_ptr(it_all)) { RF(it_all + 0x70) = 0; RF(it_all + 0x74) = 0; }
            it_on = 0;
            it_done = 1;
        }
        return;
    }
    if (!it_on) {
        it_black = ui_node_find(m, "front_black");
        it_all   = ui_node_find(m, "startScrene_all");
        if (!valid_ptr(it_black) || !valid_ptr(it_all) || !it_erase()) return;
        it_logo[0] = ui_node_find(m, "RB2logo_reposition");
        it_logo[1] = valid_ptr(it_logo[0]) ? ui_node_find(it_logo[0], "RBU_logo01") : 0;
        if (!valid_ptr(it_logo[1])) return;
        it_on = 1; it_ev = 0; it_frames = 0;
        it_t = it_done ? IT_T_STRK + 3.0f : 0.0f;
        it_last = now; it_seed = rnd32();
        nl_acc = 0; nl_boom = 0; nl_s = &IT_SITIO;
        for (int i = 0; i < NCH; i++) nl_ch[i].life = 0;
        for (int l = 0; l < 7; l++) { nl_lv[l] = 0; nl_qn[l] = 0; }
        nl_next_s = 95; nl_next_w = 55; nl_next_l = 30; nl_unp = 1.0f;
        if (it_done) { NL_WORD(NLP_INICIO, 1); it_ev = 1; }
    }
    if (++it_frames % 30 == 0) it_erase();

    float dt = (now - it_last) * 0.000001f;
    it_last = now;
    if (dt > 0.1f) dt = 0.1f;
    it_t += dt;
    float t = it_t;
    if (t > 60.0f) it_t = t = 30.0f;

    float vis = cl1(1.0f - RF(it_black + 0x9C)) * cl1(RF(it_all + 0x9C))
              * cl1(RF(it_logo[0] + 0x9C)) * cl1(RF(it_logo[1] + 0x9C));

    // Temblor cinético al caer el rayo
    int sx = 0, sy = 0;
    {
        float u = (t - (IT_T_STRK - 0.02f)) / 0.65f;
        if (u >= 0 && u < 1.0f) {
            it_sd = it_seed + (u32)(t * 30.0f) * 7717u; it_rnd(0, 1); it_rnd(0, 1);
            float k = 7.5f * (1.0f - u) * it_sqrt(1.0f - u);
            sx = (int)it_rnd(-k - 0.5f, k + 0.5f);
            sy = (int)it_rnd(-k - 0.5f, k + 0.5f);
        }
    }
    RF(it_all + 0x70) = (float)sx;
    RF(it_all + 0x74) = (float)sy;

    if (!(it_ev & 1) && t > IT_T_STRK + 0.02f) {
        it_ev |= 1;
        nl_burst2(34, -1.35f, 0.55f, 5.5f, 14.0f);
    }
    if (t > IT_T_STRK) {
        nl_acc += dt * 25.0f;
        while (nl_acc >= 1.0f) { nl_acc -= 1.0f; nl_tick(); }
    }
    if (vis < 0.02f) return;

    ui_neon_begin(0, 0, 1);

    // Oscurecimiento breve antes del rayo + fogonazo eléctrico cian-blanco
    float u = t - IT_T_STRK;
    float osc = 0.35f * cl1((t - 0.20f) / 0.45f) * (1.0f - cl1(u / 0.08f));
    if (osc > 0) it_full(0, (u32)(int)(osc * vis * 255.0f) << 24);

    float ca = 0, fl = 0;
    int ry = -1;
    if (u >= 0) {
        ca = u < 0.12f ? 1.0f : it_exp(-(u - 0.12f) * 4.2f);
        if (u > 0.10f) fl = 0.42f * cl1(1.0f - (u - 0.12f) / 0.75f);
    }
    for (int i = 0; i < 7; i++) {
        if (u * 1000.0f >= it_ray[i].a && u * 1000.0f < it_ray[i].b) ry = i;
    }
    if (ry >= 0) fl += it_ray[ry].k * 0.01f;
    if (fl > 0) {
        fl *= vis;
        u32 c = ui_lum(it_sqrt(1 + 0.9f * fl) - 1, it_sqrt(1 + 1.8f * fl) - 1, it_sqrt(1 + 2.3f * fl) - 1, 1);
        it_full(2, c);
        float w = u >= 0 ? cl1(1.0f - u / 0.05f) * 0.50f * vis : 0;
        it_full(1, ui_lum(0.06f * fl + 0.35f * w, 0.15f * fl + 0.48f * w, 0.20f * fl + 0.55f * w, 1));
    }

    // Letrero UNPLUGGED + ⚡ DELUXE
    ui_neon_move(sx, sy);
    nl_backing(IT_DX0, IT_DY0, IT_CO, IT_SI, -8.0f, IT_DW + 6.0f, -IT_DH - 4.0f, 5.0f, 0.35f * (1.0f - cl1(fl * 2.0f)) * vis);
    for (int i = 0; i < NEON_N; i++) ui_neon_off(i, vis);

    float unp = 0;
    if (t >= IT_T_UNP) {
        int k = (int)((t - IT_T_UNP) * 25.0f);
        unp = k < (int)sizeof(it_unp_seq) ? it_unp_seq[k] * 0.01f : 1.0f;
    }
    if (u > 0.02f) unp = nl_unp;

    if (unp > 0) {
        for (int q = 0; q < 3; q++) {
            ui_neon_light(175 + q * 62, 156 - q * 3, 66, 46, 0.08f, 0.86f, 1.0f, 0.48f * unp * vis);
        }
        ui_neon_on(0, unp * vis);
        ui_neon_on(1, unp * vis);
        if (ca > 0.02f) {
            ui_neon_on(0, 0.85f * ca * vis);
            ui_neon_on(1, 0.85f * ca * vis);
        }
    }
    if (u > 0.02f) {
        float avg = 0;
        for (int l = 0; l < 7; l++) avg += nl_lv[l];
        avg *= (1.0f / 7.0f);
        for (int q = 0; q < 3; q++) {
            ui_neon_light(192 + q * 44, 185 - q * 2, 54, 40, 0.25f, 0.95f, 1.0f, 0.42f * avg * (1 + 1.2f * ca) * vis);
        }
        for (int l = 0; l < 7; l++) {
            ui_neon_on(2 + l, nl_lv[l] * (1.0f + 0.45f * ca) * vis);
            if (ca > 0.02f) ui_neon_add(2 + l, NP_BLA, ca * vis);
        }
    }

    it_wave(t, vis);
    if (ry >= 0) it_bolt(it_ray[ry].s, it_ray[ry].k * 0.01f, vis);
    it_arcs(t, vis);

    ui_neon_begin(sx, sy, 1);
    if (ry >= 0) {
        float k = it_ray[ry].k * 0.01f * vis;
        ui_neon_glow((int)IT_IMPX, (int)IT_IMPY, 76, 0.25f, 0.88f, 1.0f, 0.78f * k);
        ui_neon_glow((int)IT_IMPX, (int)IT_IMPY, 36, 0.80f, 0.98f, 1.0f, 0.92f * k);
    }
    nl_chispas(dt * 25.0f, vis);
    ui_neon_end();
}
