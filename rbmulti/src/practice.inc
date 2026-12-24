// MODO PRÁCTICA (antes el plugin aparte rbpractice; integrado aquí 2026-12-10 a petición del usuario).
// Se incluye dentro de mp.c (usa sus macros de botones y su estilo de dibujo). Solo funciona SIN sesión de multijugador.
//
//   Canción fallada → ENTRENAMIENTO (×) → panel «MODO PRÁCTICA» con un tramo propuesto alrededor de donde se falló →
//   ◄► mover, ▲▼ duración, L/R ajuste fino, × empezar. La canción se reinicia, salta al tramo y lo repite en bucle
//   (sin fallos, energía llena). Durante la práctica, SELECT abre el panel (× aplicar, ○ seguir, START salir).
//
// Mecanismos: salto de audio en practice_audio.c; reinicio con el menú de pausa del juego (REINICIAR → SÍ) por macro;
// cortina mientras se reinicia; silencio (g_mute) mientras tanto.

#define PR_RATE        44100
#define PR_LEADIN_S    3            // segundos antes de A para ver venir las notas
#define COUNTIN_TIMER  0x08B50488   // float: cuenta previa antes de arrancar el audio tras reiniciar
#define FAILED_TRAINING 1           // Failed_QP: REINTENTAR, ENTRENAMIENTO, …
enum { PR_OFF, PR_RESTART, PR_WAIT_START, PR_SKIP, PR_PLAY };
static int pr_state, pr_a, pr_b, pr_loops, pr_t, pr_gone, pr_last_s = -1;
static u32 pr_saved_nofail;
static int pr_ui, pr_ui_f, pr_from_fail;             // panel abierto / fotogramas desde que se abrió / se abrió al fallar
static int pk_a, pk_len = 15, pk_fail = -1, pk_songlen;

// Texto nativo: en la pantalla de canción fallada la opción ENTRENAMIENTO (etiqueta «Training», texto 0x1CB, el mismo que
// el del menú principal) pasa a decir «PRÁCTICA». Se cambia solo esa etiqueta, con la función del propio juego
// (FUN_089fd5bc(etiqueta, texto), la que usan sus guiones de interfaz); el menú principal no se toca.
#define FUN_SETTEXT   0x089FD5BC
#define VT_LABEL      0x08B34F48
#define TXT_TRAINING  0x1CB
static const char TXT_PRACT_ES[] = "PRÁCTICA", TXT_PRACT_EN[] = "PRACTICE";
static u32 tr_done;                      // etiqueta ya cambiada (se repite si la pantalla se vuelve a mostrar)
static int tr_top_prev;
static void pr_text_tick(int on) {
    int top = top_is("Failed_QP");
    if (!on || !top) { tr_top_prev = 0; return; }
    // al aparecer la pantalla y un par de veces más (por si su guion de entrada vuelve a copiar el texto de la tabla)
    int k = tr_top_prev++;
    if (k != 0 && k != 10 && k != 40) return;
    u32 m = ui_menu_ptr("Failed_QP"), n = m ? ui_node_find(m, "Training") : 0;
    if (n && R32(n) == VT_LABEL && R32(n + 0x190) == 0xFFFFFFFF && n == tr_done) return;   // ya tiene nuestro texto
    if (!n || R32(n) != VT_LABEL || R32(n + 0x190) != TXT_TRAINING) { logf("practica: etiqueta Training no encontrada (%08x)", n); return; }
    u32 lang = R32(UI_TXT_LANG);
    call16((void *)FUN_SETTEXT, (void *)n, (int)(lang == 4 ? TXT_PRACT_ES : TXT_PRACT_EN), 0, 0, 0, 0, 0, 0, 0);
    if (tr_done != n) { tr_done = n; logf("practica: «PRACTICA» en la pantalla de fallo (idx ahora %x)", R32(n + 0x190)); }
}

// Pausa → REINICIAR (1) → «¿Seguro?» NO (0, por defecto) / SÍ (1, con ARRIBA) → ×
static const Step mac_pr_restart[] = {
    {M_PRESS, PSP_CTRL_START}, {M_WAIT_TOP, 150, "PauseMenu"}, {M_DELAY, 8},
    {M_SEL, 1}, {M_PRESS, PSP_CTRL_CROSS}, {M_WAIT_TOP, 150, "ConfirmationPopup"}, {M_DELAY, 8},
    {M_PRESS, PSP_CTRL_UP}, {M_SEL, 1}, {M_PRESS, PSP_CTRL_CROSS}, {M_END}
};
static const Step mac_pr_retry[] = { {M_SEL, 0}, {M_PRESS, PSP_CTRL_CROSS}, {M_END} };   // pantalla de fallo → REINTENTAR

static char *pr_mmss(char *d, int sec) {
    if (sec < 0) sec = 0;
    mini_snprintf(d, 8, "%d:%02d", sec / 60, sec % 60);
    return d;
}

static void pr_pin(void) {
    u32 g = game_ptr();
    R32(G_CFG) |= CFG_NOFAIL;
    if (g) for (int i = 0; i < 4; i++) TRK_ENERGY(g, i) = 1.0f;
}

static void pr_stop(const char *why) {
    if (pr_state == PR_OFF) return;
    logf("practica: fin (%s), %d vueltas", why, pr_loops);
    pr_state = PR_OFF; g_mute = 0;
    if (!pr_saved_nofail) R32(G_CFG) &= ~CFG_NOFAIL;
    pa_abort = 1;
    if (macro_busy()) mac = 0;
    g_block_input = 0;
}

static void pr_start(int a, int b, int from_fail) {
    if (pr_state == PR_OFF) pr_saved_nofail = R32(G_CFG) & CFG_NOFAIL;
    pr_a = a; pr_b = b; pr_loops = 0; pr_gone = 0; pr_t = 0;
    pr_pin();
    macro_run(from_fail ? mac_pr_retry : mac_pr_restart);
    pr_state = PR_RESTART;
    logf("practica: tramo %d-%d s (%s)", a, b, from_fail ? "desde el fallo" : "reinicio");
}

static void pk_clamp(void) {
    if (pk_len < 5) pk_len = 5;
    if (pk_songlen > 0 && pk_len > pk_songlen) pk_len = pk_songlen;
    if (pk_a < 0) pk_a = 0;
    if (pk_songlen > 0 && pk_a + pk_len > pk_songlen) pk_a = pk_songlen - pk_len;
    if (pk_a < 0) pk_a = 0;
}

static void pr_open(int from_fail) {
    pk_songlen = pa_song_len_s();
    if (pr_state != PR_OFF) { pk_a = pr_a; pk_len = pr_b - pr_a; pk_fail = -1; }
    else { pk_fail = pr_last_s; pk_a = ((pk_fail - 10) / 5) * 5; pk_len = 15; }
    pk_clamp();
    pr_ui = 1; pr_ui_f = 0; pr_from_fail = from_fail;
    logf("practica: panel (fallo en %d s, cancion %d s)", pk_fail, pk_songlen);
}
static void pr_close(u32 btn) { pr_ui = 0; rel_mask |= btn | PSP_CTRL_CROSS | PSP_CTRL_CIRCLE; g_mask_buttons |= rel_mask; }

// ---- dibujo ----
static void pr_draw_panel(void) {
    char b[48], ta[8], tb[8];
    int x = 52, y = 40, w = 376, h = 196, cx = 240;
    panel_ico(x, y, w, h, ICON_CLOCK, "MODO PRÁCTICA");
    pr_ui_f++;
    // subtítulo
    if (pk_fail >= 0) {
        mini_snprintf(b, sizeof(b), "Fallaste en el %s", pr_mmss(ta, pk_fail));
        int tw = ui_text_w(b) + 16;
        ui_text(cx - tw / 2, y + 38, 0xFF4040FF, "●");
        rb_text(cx - tw / 2 + 16, y + 38, C_DIM, b);
    } else rb_textc(cx, y + 38, C_DIM, pr_state != PR_OFF ? "Cambia el tramo que repites" : "Elige el tramo a repetir");
    // tiempos grandes (fuente de títulos) con flecha
    pr_mmss(ta, pk_a); pr_mmss(tb, pk_a + pk_len);
    int wa = ui_title_w(ta, 1, 1), wb = ui_title_w(tb, 1, 1), gap = 34;
    int tx = cx - (wa + gap + wb) / 2, ty = y + 54;
    tt(tx, ty, T_GOLD, 0xFFFFFFFF, ta, 1, 1);
    tt(tx + wa + gap, ty, T_GOLD, 0xFFFFFFFF, tb, 1, 1);
    {   int ax = tx + wa + 8, ay = ty + 16, bob = wave8(50, 0) * 3 / 255;     // flecha: placa inclinada que respira
        slant(ax + bob, ay - 4, 18, 8, 3, 0xFF30C8FF, 0xFF1060C0);
        ui_quad(ax + 16 + bob, ay - 9, ax + 16 + bob, ay + 9, ax + 26 + bob, ay, ax + 26 + bob, ay, 0xFF30C8FF, 0xFF1060C0); }
    mini_snprintf(b, sizeof(b), "%d segundos", pk_len);
    {   int dw = ui_text_w(b) + 24;
        slant(cx - dw / 2, y + 92, dw, 18, 5, 0xC0000000, 0xC0101010);
        ui_textc(cx, y + 93, 0xFFE0E0E0, b); }
    // línea de tiempo de la canción: carril oscuro, marcas cada 30 s, tramo dorado, fallo en rojo
    int bx = x + 26, bw = w - 52, by = y + 124;
    ui_rect(bx - 2, by - 2, bw + 4, 14, 0xFF0A0A0A);
    ui_grad(bx, by, bw, 10, 0xFF282028, 0xFF141014);
    if (pk_songlen > 0) {
        for (int t = 30; t < pk_songlen; t += 30) ui_rect(bx + bw * t / pk_songlen, by + 2, 1, 6, 0x40FFFFFF);
        int sx = bx + bw * pk_a / pk_songlen, sw = bw * pk_len / pk_songlen;
        if (sw < 4) sw = 4;
        ui_grad(sx, by - 2, sw, 14, 0xFF60E8FF, 0xFF1878E0);
        ui_rect(sx, by - 2, sw, 1, 0xC0FFFFFF);
        ui_rect(sx - 1, by - 5, 2, 20, 0xFFFFFFFF); ui_rect(sx + sw - 1, by - 5, 2, 20, 0xFFFFFFFF);
        if (pk_fail >= 0 && pk_fail <= pk_songlen) {
            int fx = bx + bw * pk_fail / pk_songlen;
            ui_rect(fx, by - 3, 2, 16, 0xFF4040FF);
            ui_text(fx - 5, by - 20, 0xFF4040FF, "▼");
        }
        ui_text(bx, by + 14, C_DIM, "0:00");
        pr_mmss(ta, pk_songlen);
        ui_text(bx + bw - ui_text_w(ta), by + 14, C_DIM, ta);
    }
    // controles
    {   const char *c = "◄ ► Mover     ▲ ▼ Duración     L R Ajuste fino";
        rb_textc(cx, y + 158, 0xFFE0E0E0, c); }
    help(x + 20, 0, pr_state != PR_OFF ? "× Aplicar   ○ Seguir   START Salir de la práctica" : "× Empezar a practicar   ○ Volver");
}

static void pr_draw_curtain(void) {
    char b[32], t[8];
    ui_grad(0, 0, 480, 272, 0xFF140A10, 0xFF040204);                  // fondo vino casi negro, como los paneles
    ui_rects_begin();
    for (int yy = 0; yy < 272; yy += 3) ui_rects_add(0, yy, 480, 1, ((yy * 7) & 8) ? 0x0AFFFFFF : 0x05FFFFFF);
    ui_rects_end();
    int w = 260, x = 240 - w / 2, y = 84;
    slant_edge(x, y, w, 30, 10, C_GOLD, 0xFF2830E8, 0xFF080878);
    glint(x, y, w, 30, 10, 120, 0);
    ui_icon(x + 16, y + 4, 22, ICON_CLOCK, 0xFFFFFFFF);
    tt(x + 44, tty(y, 30, 3, 4), T_CHROME, 0xFFFFFFFF, "MODO PRÁCTICA", 3, 4);
    rb_textc(240, 128, C_DIM, "Volviendo a");
    pr_mmss(t, pr_a);
    ttc(240, 142, T_GOLD, 0xFFFFFFFF, t, 1, 1);
    mini_snprintf(b, sizeof(b), "Vuelta %d", pr_loops + 1);
    rb_textc(240, 184, C_DIM, b);
    for (int i = 0; i < 3; i++)                                       // puntos que se encienden por turnos (suave)
        ui_circle(228 + i * 12, 212, 3, mixc(0x40FFFFFF, 0xFF30C8FF, wave8(45, -i * 15)));
}

static void pr_draw_hud(void) {
    char seg[24], ta[8], tb[8], lp[16];
    mini_snprintf(seg, sizeof(seg), "%s - %s", pr_mmss(ta, pr_a), pr_mmss(tb, pr_b));
    mini_snprintf(lp, sizeof(lp), "Vuelta %d", pr_loops + 1);
    int w2 = ui_text_w(seg), w3 = ui_text_w(lp), wk = ui_text_w("SELECT");
    int w = 30 + w2 + 14 + w3 + 14 + wk + 16;
    int x = 240 - w / 2, y = 4;
    slant_edge(x, y, w, 22, 7, C_GOLD, 0xE0181010, 0xE0060404);
    ui_icon(x + 10, y + 3, 16, ICON_CLOCK, 0xFF30C8FF);
    int tx = x + 30;
    rb_text(tx, y + 3, C_GOLD, seg); tx += w2 + 14;
    rb_text(tx, y + 3, C_DIM, lp); tx += w3 + 14;
    slant(tx - 4, y + 3, wk + 8, 16, 4, 0xFF505060, 0xFF202028);
    ui_text(tx, y + 3, 0xFFFFFFFF, "SELECT");
    // progreso dentro del tramo
    int s = pa_song_samples() / (PR_RATE / 10), a10 = pr_a * 10, b10 = pr_b * 10, pw = w - 20, done = 0;
    if (b10 > a10 && s > a10) done = (s - a10) * pw / (b10 - a10);
    if (done > pw) done = pw;
    ui_rect(x + 10, y + 21, pw, 2, 0x40FFFFFF);
    if (done > 0) ui_rect(x + 10, y + 21, done, 2, C_GOLD);
}

// ---- una vez por fotograma, solo sin sesión (phase == PH_OFF) ----
static void pr_frame(u32 pressed) {
    g_dbg.pr_state = pr_state; g_dbg.pr_a = pr_a; g_dbg.pr_b = pr_b; g_dbg.pr_loops = pr_loops; g_dbg.pr_ui = pr_ui; g_dbg.pr_last = (u32)pr_last_s;
    if (!pa_ok) return;
    int in_song = ui_stack_has("HUD");
    if (pr_state == PR_OFF && !pr_ui) {
        // donde iba la canción (para proponer el tramo al fallar)
        if (in_song && !top_is("Failed_QP") && pa_player()) { int s = pa_song_samples() / PR_RATE; if (s > 0) pr_last_s = s; }
        if (top_is("MainMenu") || top_is("QuickPlaySelect")) pr_last_s = -1;
        // pantalla de canción fallada: la × sobre ENTRENAMIENTO es nuestra
        if (top_is("Failed_QP") && ui_menu_sel() == FAILED_TRAINING && pr_last_s >= 0) {
            g_mask_buttons |= PSP_CTRL_CROSS;
            if (pressed & PSP_CTRL_CROSS) pr_open(1);
        }
        if (!pr_ui) return;
        pressed = 0;                                                   // la × que lo abrió no cuenta dentro
    }

    if (pr_ui) {
        g_block_input = 1;
        if (pressed & PSP_CTRL_LEFT) pk_a -= 5;
        if (pressed & PSP_CTRL_RIGHT) pk_a += 5;
        if (pressed & PSP_CTRL_LTRIGGER) pk_a -= 1;
        if (pressed & PSP_CTRL_RTRIGGER) pk_a += 1;
        if (pressed & PSP_CTRL_UP) pk_len += 5;
        if (pressed & PSP_CTRL_DOWN) pk_len -= 5;
        pk_clamp();
        if (pressed & PSP_CTRL_CROSS) { pr_close(PSP_CTRL_CROSS); pr_start(pk_a, pk_a + pk_len, pr_from_fail); }
        else if (pressed & PSP_CTRL_CIRCLE) { pr_close(PSP_CTRL_CIRCLE); if (pr_state == PR_OFF) g_block_input = 0; }
        else if ((pressed & PSP_CTRL_START) && pr_state != PR_OFF) { pr_close(PSP_CTRL_START); pr_stop("salir"); }
        if (pr_ui) { pr_draw_panel(); return; }
    }
    if (pr_state == PR_OFF) return;

    // ¿se ha salido de la canción (abandonar, nueva canción, cambiar dificultad)?
    // (solo en PR_PLAY: al reintentar desde la pantalla de fallo la canción se vuelve a cargar y el HUD tarda en volver)
    if (pr_state == PR_PLAY && !in_song) { if (++pr_gone > 20) { pr_stop("salida de la cancion"); return; } }
    else pr_gone = 0;
    pr_pin();
    g_mute = pr_state == PR_RESTART || pr_state == PR_WAIT_START || pr_state == PR_SKIP;
    int s = pa_song_samples();
    pr_t++;
    switch (pr_state) {
    case PR_RESTART:
        g_block_input = 1;
        if (!macro_busy()) {
            if (mac_failed) { set_toast("No he podido reiniciar la canción"); pr_stop("macro fallida"); return; }
            pr_state = PR_WAIT_START; pr_t = 0;
        }
        break;
    case PR_WAIT_START: {
        g_block_input = 1;
        volatile float *cnt = (volatile float *)COUNTIN_TIMER;       // la cortina tapa la cuenta previa: se acorta
        if (*cnt > 0.3f && *cnt < 10.0f) *cnt = 0.3f;
        if (pr_t > 15 * 60) { set_toast("La canción no arranca"); pr_stop("no arranca"); return; }
        if (pa_player() && s > PR_RATE / 2 && s < PR_RATE * 3) {
            int target = (pr_a - PR_LEADIN_S) * PR_RATE;
            if (target > s + PR_RATE) { pa_req_target = target; pr_state = PR_SKIP; }
            else pr_state = PR_PLAY;
            pr_t = 0;
        }
        break;
    }
    case PR_SKIP:
        g_block_input = 1;
        if (pa_req_target < 0 && pa_clock_pending == 0) { pr_state = PR_PLAY; pr_t = 0; if (pa_dbg_jump) { logf("practica: salto rapido %d B", pa_dbg_jump); pa_dbg_jump = 0; } }
        else if (pr_t > 20 * 60) { set_toast("No he podido saltar al tramo"); pr_stop("salto atascado"); return; }
        break;
    case PR_PLAY:
        g_block_input = 0;
        g_mask_buttons |= PSP_CTRL_SELECT;                             // SELECT es nuestro: abre el panel
        if (top_is("HUD") && (pressed & PSP_CTRL_SELECT)) { pr_open(0); return; }
        if (s >= pr_b * PR_RATE) { pr_loops++; macro_run(mac_pr_restart); pr_state = PR_RESTART; pr_t = 0; }
        else if (s > PR_RATE / 2 && s < (pr_a - PR_LEADIN_S - 2) * PR_RATE) { pr_state = PR_WAIT_START; pr_t = 0; }   // REINICIAR a mano
        break;
    }
    if (pr_state == PR_RESTART || pr_state == PR_WAIT_START || pr_state == PR_SKIP) pr_draw_curtain();
    else if (pr_state == PR_PLAY && top_is("HUD")) pr_draw_hud();
}
