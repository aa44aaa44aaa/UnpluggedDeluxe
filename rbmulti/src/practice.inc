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

// ---- dibujo (estética oficial Rock Band Unplugged en vivo) ----
static void pr_draw_panel(void) {
    char b[64], ta[8], tb[8];
    int cx = 240, y = 34;
    rbu_draw_popup_band(y, 204, "MODO PRÁCTICA");
    pr_ui_f++;
    // subtítulo
    if (pk_fail >= 0) {
        mini_snprintf(b, sizeof(b), "Fallaste en el %s", pr_mmss(ta, pk_fail));
        int tw = rbu_fw(RF_LIST, b, 1, 1) + 14;
        ui_circle(cx - tw / 2 + 4, y + 48, 4, C_WARN);
        rbu_ftext_sh(RF_LIST, cx - tw / 2 + 14, y + 40, C_DIM, b, 1, 1);
    } else {
        rbu_ftextc(RF_LIST, cx, y + 40, C_DIM, pr_state != PR_OFF ? "Cambia el tramo que repites" : "Elige el tramo a repetir", 1, 1);
    }
    // tiempos grandes en tipografía oficial con flecha cian animada
    pr_mmss(ta, pk_a); pr_mmss(tb, pk_a + pk_len);
    int use_t = g_rf[RF_TITLE].tab != 0;
    int wa = use_t ? rbu_fw(RF_TITLE, ta, 30, 39) : rbu_fw(RF_LARGE, ta, 26, 31);
    int wb = use_t ? rbu_fw(RF_TITLE, tb, 30, 39) : rbu_fw(RF_LARGE, tb, 26, 31);
    int gap = 36, tx = cx - (wa + gap + wb) / 2, ty = y + 60;
    if (use_t) {
        rbu_ftext_sh(RF_TITLE, tx, ty, C_GOLD, ta, 30, 39);
        rbu_ftext_sh(RF_TITLE, tx + wa + gap, ty, C_GOLD, tb, 30, 39);
    } else {
        rbu_ftext_sh(RF_LARGE, tx, ty + 2, C_GOLD, ta, 26, 31);
        rbu_ftext_sh(RF_LARGE, tx + wa + gap, ty + 2, C_GOLD, tb, 26, 31);
    }
    {
        int ax = tx + wa + 6, ay = ty + 14, bob = wave8(50, 0) * 3 / 255;
        ui_grad(ax + bob, ay - 3, 16, 6, C_CYAN, C_TEAL);
        ui_quad(ax + 15 + bob, ay - 8, ax + 15 + bob, ay + 8, ax + 24 + bob, ay, ax + 24 + bob, ay, C_CYAN, C_TEAL);
    }
    mini_snprintf(b, sizeof(b), "%d SEGUNDOS", pk_len);
    rbu_draw_swirl_box(cx - 64, y + 96, 128, 18, b);
    // línea de tiempo de la canción
    int bx = 76, bw = 328, by = y + 132;
    ui_rect(bx - 2, by - 2, bw + 4, 14, 0xFF06080Au);
    ui_grad(bx, by, bw, 10, 0xFF22282Eu, 0xFF101418u);
    ui_rect(bx - 2, by - 2, bw + 4, 1, 0x7098A0A8u);
    ui_rect(bx - 2, by + 11, bw + 4, 1, 0x7098A0A8u);
    if (pk_songlen > 0) {
        for (int t = 30; t < pk_songlen; t += 30) ui_rect(bx + bw * t / pk_songlen, by + 2, 1, 6, 0x48FFFFFFu);
        int sx = bx + bw * pk_a / pk_songlen, sw = bw * pk_len / pk_songlen;
        if (sw < 4) sw = 4;
        ui_grad(sx, by - 2, sw, 14, C_CYAN, C_TEAL);
        ui_rect(sx, by - 2, sw, 1, 0xD0FFFFFFu);
        ui_rect(sx - 1, by - 5, 2, 20, 0xFFFFFFFFu); ui_rect(sx + sw - 1, by - 5, 2, 20, 0xFFFFFFFFu);
        if (pk_fail >= 0 && pk_fail <= pk_songlen) {
            int fx = bx + bw * pk_fail / pk_songlen;
            ui_rect(fx, by - 3, 2, 16, C_WARN);
            rbu_ftextc(RF_LIST, fx + 1, by - 18, C_WARN, "▼", 12, 16);
        }
        rbu_ftext_sh(RF_LIST, bx, by + 14, C_DIM, "0:00", 13, 16);
        pr_mmss(ta, pk_songlen);
        rbu_ftext_sh(RF_LIST, bx + bw - rbu_fw(RF_LIST, ta, 13, 16), by + 14, C_DIM, ta, 13, 16);
    }
    // controles con iconos oficiales PlayStation
    rbu_ftextc(RF_LIST, cx, y + 170, 0xFFDCE2E6u, "◄ ► MOVER     ▲ ▼ DURACIÓN     " BTN_L " " BTN_R " AJUSTE FINO", 7, 8);
    rbu_draw_helpbar("○ VOLVER",
                     pr_state != PR_OFF ? BTN_START " SALIR DE PRÁCTICA" : "",
                     pr_state != PR_OFF ? "× APLICAR" : "× PRACTICAR");
}

static void pr_draw_curtain(void) {
    char b[32], t[8];
    rbu_draw_screen_bg();
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, 0, 0, 480, 272, 64, 32, 0x1E605848u);
    rbu_draw_popup_band(76, 120, "MODO PRÁCTICA");
    rbu_ftextc(RF_LIST, 240, 118, C_DIM, "Volviendo al tramo", 1, 1);
    pr_mmss(t, pr_a);
    if (g_rf[RF_TITLE].tab) rbu_ftextc(RF_TITLE, 240, 134, C_GOLD, t, 30, 39);
    else rbu_ftextc(RF_LARGE, 240, 136, C_GOLD, t, 26, 31);
    mini_snprintf(b, sizeof(b), "Vuelta %d", pr_loops + 1);
    rbu_ftextc(RF_LIST, 240, 170, 0xFFDCE2E6u, b, 1, 1);
    rbu_draw_helpbar("", "PREPARANDO TRAMO DE PRÁCTICA...", "");
}

static void pr_draw_hud(void) {
    char seg[24], ta[8], tb[8], lp[16];
    mini_snprintf(seg, sizeof(seg), "%s - %s", pr_mmss(ta, pr_a), pr_mmss(tb, pr_b));
    mini_snprintf(lp, sizeof(lp), "Vuelta %d", pr_loops + 1);
    int w2 = rbu_fw(RF_LIST, seg, 13, 16), w3 = rbu_fw(RF_LIST, lp, 13, 16), wk = rbu_fw(RF_LIST, "SELECT", 13, 16);
    int w = 28 + w2 + 12 + w3 + 12 + wk + 16;
    int x = 240 - w / 2, y = 4;
    ui_rect(x, y, w, 22, 0xE6070A0Du);
    if (g_rt[RT_HELP_PAT].pix) rbu_tile(RT_HELP_PAT, x, y, w, 22, 64, 32, 0x26686050u);
    ui_rect(x, y, w, 1, 0x90A8B0B8u);
    ui_rect(x, y + 21, w, 1, 0x70606870u);
    ui_icon(x + 6, y + 3, 15, ICON_CLOCK, C_CYAN);
    int tx = x + 25;
    rbu_ftext_sh(RF_LIST, tx, y + 2, C_GOLD, seg, 13, 16); tx += w2 + 12;
    rbu_ftext_sh(RF_LIST, tx, y + 2, C_DIM, lp, 13, 16); tx += w3 + 12;
    ui_rect(tx - 4, y + 3, wk + 8, 14, C_TEAL_DARK);
    rbu_ftext(RF_LIST, tx, y + 2, 0xFFFFFFFFu, "SELECT", 13, 16);
    int s = pa_song_samples() / (PR_RATE / 10), a10 = pr_a * 10, b10 = pr_b * 10, pw = w - 16, done = 0;
    if (b10 > a10 && s > a10) done = (s - a10) * pw / (b10 - a10);
    if (done > pw) done = pw;
    ui_rect(x + 8, y + 20, pw, 2, 0x40FFFFFFu);
    if (done > 0) ui_rect(x + 8, y + 20, done, 2, C_GOLD);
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
