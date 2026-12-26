// ---- Integración, fase 3: el menú del multijugador es la pantalla OPCIONES del propio juego ----
// (incluido en mp.c después de practice.inc: usa FUN_SETTEXT y VT_LABEL)
//
// Cómo lo hace el juego (RE 2026-12-11, ver MODLOG): cada fila del menú principal tiene un guion de «activar». El de
// OPCIONES hace f606(8518ee33) —un evento para la máquina de estados del flujo de menús, que pasa al estado «Opciones»
// y empuja la pantalla— y f418(db23fc22) —evento de UI que hace subir la etiqueta de OPCIONES a cabecera; al acabar,
// esa animación avisa a la pantalla nueva para que aparezca—. La fila 5 (tienda) está desactivada.
// Al pulsar × en MULTIJUGADOR el plugin manda esos dos mismos eventos sin mover el cursor. Como la animación es de la
// etiqueta de OPCIONES, durante el viaje esa etiqueta se pone en la fila 5 diciendo MULTIJUGADOR (con las claves de
// la animación desplazadas y la escala de cabecera ajustada a la palabra) y la de la fila 5 hace de OPCIONES en la
// fila 3. En Options las filas dicen CREAR PARTIDA / UNIRSE A UNA PARTIDA / SALIR y la × es nuestra; ○ la hace el juego,
// que baja la etiqueta a la fila 5. Al terminar se repone todo.
static const char *const NM_ROWS[] = {"Controls", "AudioSettings", "OtherOptions"};
static const u32 NM_ROW_TXT[] = {0x26C, 0x26D, 0x26E};
static const char *const NM_ES[] = {"ONLINE (INTERNET)", "LOCAL (LAN)", "SALIR"};
static const char *const NM_EN[] = {"ONLINE (ROOMS)", "LOCAL (LAN)", "EXIT"};
#define TXT_OPTIONS 0x1CC
#define TXT_STORE 0x1CE
static int nm_on, nm_k, nm_leaving, nm_wait;
static u32 nm_title, nm_lbl[3];          // etiquetas que hemos cambiado (para reponerlas)

static u32 nm_txt(u32 id) {               // puntero al texto del juego con ese número (idioma activo)
    u32 o = R32(UI_TXT_OBJ), lang = R32(UI_TXT_LANG);
    if (!valid_ptr(o) || lang >= 8) return 0;
    u32 t = R32(o + lang * 4);
    return valid_ptr(t) ? R32(t + id * 4) : 0;
}
static int nm_es(void) { return R32(UI_TXT_LANG) == 4; }
static void nm_set(u32 n, const char *s) {
    u32 p = (u32)s;                       // los textos del juego no siempre están alineados a 4: no vale valid_ptr()
    if (n && R32(n) == VT_LABEL && p >= 0x08800000u && p < 0x0FC00000u) call16((void *)FUN_SETTEXT, (void *)n, (int)s, 0, 0, 0, 0, 0, 0, 0);
}
static u32 nm_label(const char *menu, const char *node) {
    u32 m = ui_menu_ptr(menu), n = m ? ui_node_find(m, node) : 0;
    return n && R32(n) == VT_LABEL ? n : 0;
}

static const u32 NM_YOFF[3] = {0x74, 0xC4, 0x144};   // posición vertical de una etiqueta (las tres copias)
#define LBL_SCREEN_Y 0x1E4                // posición en pantalla ya calculada (no se recalcula sola)
#define LBL_COLOR    0x90                 // r, g, b, a (la animación la deja del color de cabecera)
#define LBL_WIDTH    0x194                // ancho del texto en píxeles
static u32 nm_store, nm_y[3], nm_sy, nm_col[4];   // etiqueta de la fila 5; lo que hay que devolver a la de OPCIONES
static u32 nm_sy5[3], nm_ssy5, nm_col5[4];         // y lo que hay que devolver a la de la fila 5
static int nm_back;                       // fotogramas de espera en el menú principal antes de reponer

// Animaciones de la etiqueta de OPCIONES (ida: sube a cabecera; vuelta: baja a su fila). Sus claves de traslación son
// relativas a la fila 3; mientras dura lo nuestro se desplazan para que salgan de la fila 5 y acaben en el mismo sitio.
#define ANIM_UP      0xF2EE9143
#define ANIM_DOWN    0x59E2C38C
static u32 nm_kaddr[16], nm_kval[16]; static int nm_kn;
static int nm_is_anim(u32 a, u32 hash) {
    u32 vt = R32(a);
    if (vt < 0x08B00000u || vt >= 0x08D50000u || (vt & 3)) return 0;
    if (R32(a + 4) != hash) return 0;
    u32 tr = R32(a + 8), kd = valid_ptr(tr) ? R32(tr + 4) : 0;
    if (!valid_ptr(kd)) return 0;
    u32 n = R32(kd), kp = R32(kd + 0xC);
    return n >= 1 && n <= 6 && valid_ptr(kp);
}
static u32 nm_anim_find(u32 hash) {      // los objetos de animación viven en el montón; se buscan y se recuerdan
    static u32 cache[2], cache_h[2];
    for (int i = 0; i < 2; i++)
        if (cache_h[i] == hash && valid_ptr(cache[i]) && nm_is_anim(cache[i], hash)) return cache[i];
    for (u32 a = 0x09000000; a < 0x0A200000; a += 4)
        if (R32(a + 4) == hash && nm_is_anim(a, hash)) {
            int i = cache_h[0] == hash || !cache_h[0] ? 0 : 1;
            cache[i] = a; cache_h[i] = hash;
            logf("menu: anim %08x @ %08x (vt=%08x)", hash, a, R32(a));
            return a;
        }
    return 0;
}
static void nm_anim_shift(u32 anim, float dy) {   // pista 0 (traslación): y de cada clave que no esté en reposo
    if (!anim) return;
    u32 tr = R32(anim + 8), kd = valid_ptr(tr) ? R32(tr + 4) : 0;
    if (!valid_ptr(kd)) return;
    u32 n = R32(kd), kp = R32(kd + 0xC);
    if (n > 6 || !valid_ptr(kp)) return;
    for (u32 k = 0; k < n && nm_kn < 8; k++) {
        u32 key = R32(kp + 4 * k);
        if (!valid_ptr(key)) continue;
        float y = *(float *)(key + 0x14);
        if (y < -1.0f) {
            nm_kaddr[nm_kn] = key + 0x14; nm_kval[nm_kn] = R32(key + 0x14); nm_kn++;
            *(float *)(key + 0x14) = y + dy;
        }
    }
}
static void nm_anim_scale(u32 anim, float sc) {   // pista 1 (escala): la de cabecera (1,3) pasa a sc
    if (!anim) return;
    u32 tr = R32(anim + 0xC), kd = valid_ptr(tr) ? R32(tr + 4) : 0;
    if (!valid_ptr(kd)) return;
    u32 n = R32(kd), kp = R32(kd + 0xC);
    if (n > 6 || !valid_ptr(kp)) return;
    for (u32 k = 0; k < n && nm_kn < 14; k++) {
        u32 key = R32(kp + 4 * k);
        if (!valid_ptr(key) || R32(key + 0x10) != 0x3FA66666) continue;   // 1,3
        for (int j = 0; j < 2 && nm_kn < 16; j++) {
            nm_kaddr[nm_kn] = key + 0x10 + 4 * j; nm_kval[nm_kn] = R32(key + 0x10 + 4 * j); nm_kn++;
            *(float *)(key + 0x10 + 4 * j) = sc;
        }
    }
}
// La franja de la fila de OPCIONES («highlight4») se enciende al acabar las animaciones (eventos de fin de subida y de
// bajada). Mientras dura lo nuestro esas dos entradas de sus listas de reacciones dejan de coincidir con ningún evento.
#define EV_UP_DONE   0x56ED8841
#define EV_DOWN_DONE 0x123251C6
#define EV_NADA      0x4E4D4F46u
static u32 nm_mute_at[6], nm_mute_ev[6]; static int nm_mute_n;
static void nm_kval_mute(u32 ev) { nm_mute_ev[nm_mute_n++] = ev; }
static void nm_mute(u32 node, u32 ev) {
    if (!node) return;
    for (u32 off = 0x54; off <= 0x5C; off += 4)
        for (u32 e = R32(node + off), g = 0; valid_ptr(e) && g < 64 && nm_mute_n < 6; e = R32(e), g++)
            if (R32(e + 4) == ev) { R32(e + 4) = EV_NADA; nm_mute_at[nm_mute_n] = e + 4; nm_kval_mute(ev); }
}
static void nm_restore(void) {
    while (nm_mute_n > 0) { nm_mute_n--; R32(nm_mute_at[nm_mute_n]) = nm_mute_ev[nm_mute_n]; }
    while (nm_kn > 0) { nm_kn--; R32(nm_kaddr[nm_kn]) = nm_kval[nm_kn]; }
    if (nm_title && nm_y[0]) {
        for (int i = 0; i < 3; i++) R32(nm_title + NM_YOFF[i]) = nm_y[i];
        R32(nm_title + LBL_SCREEN_Y) = nm_sy;
        for (int i = 0; i < 4; i++) R32(nm_title + LBL_COLOR + 4 * i) = nm_col[i];
    }
    if (nm_store && nm_sy5[0]) {
        for (int i = 0; i < 3; i++) R32(nm_store + NM_YOFF[i]) = nm_sy5[i];
        R32(nm_store + LBL_SCREEN_Y) = nm_ssy5;
        for (int i = 0; i < 4; i++) R32(nm_store + LBL_COLOR + 4 * i) = nm_col5[i];
    }
    if (nm_store) nm_set(nm_store, (const char *)nm_txt(TXT_STORE));
    nm_store = 0; nm_y[0] = 0; nm_sy5[0] = 0;
    if (nm_title) nm_set(nm_title, (const char *)nm_txt(TXT_OPTIONS));
    for (int i = 0; i < 3; i++) if (nm_lbl[i]) nm_set(nm_lbl[i], (const char *)nm_txt(NM_ROW_TXT[i]));
    nm_title = 0; nm_lbl[0] = nm_lbl[1] = nm_lbl[2] = 0;
}

// × sobre MULTIJUGADOR en el menú principal
#define FUN_FLOW_EVENT  0x089D9B9C   // encola un evento para el estado actual del flujo de menús (función de guion 606)
#define EV_FLOW_OPTIONS 0x8518EE33   // el que manda la fila OPCIONES: el flujo pasa al estado «Opciones» y la abre
#define FUN_UI_EVENT    0x08A08E10   // UIEvent_SendToAllScreens (función de guion 418)
#define EV_UI_OPTIONS   0xDB23FC22   // la etiqueta de OPCIONES sube a cabecera (y al acabar avisa a la pantalla nueva)
static void nm_open(void) {
    u32 t = nm_label("MainMenu", "Option"), m = nm_label("MainMenu", "MusicStore");
    if (!t || !m) { logf("menu: Options no disponible (%08x %08x), menu propio", t, m); phase = PH_MENU; cursor = 0; g_block_input = 1; return; }
    // La animación de subir es de la etiqueta de OPCIONES: se pone en el sitio de la fila 5 diciendo MULTIJUGADOR,
    // y la de la fila 5 ocupa mientras tanto el sitio de OPCIONES. El cursor no se mueve.
    nm_title = t; nm_store = m;
    for (int i = 0; i < 3; i++) { nm_y[i] = R32(t + NM_YOFF[i]); R32(t + NM_YOFF[i]) = R32(m + NM_YOFF[i]); }
    nm_sy = R32(t + LBL_SCREEN_Y);
    for (int i = 0; i < 4; i++) nm_col[i] = R32(t + LBL_COLOR + 4 * i);
    // la de la fila 5 hace de OPCIONES en la fila 3 (posición, color y texto), para que el menú se vea igual
    for (int i = 0; i < 3; i++) { nm_sy5[i] = R32(m + NM_YOFF[i]); R32(m + NM_YOFF[i]) = nm_y[i]; }
    nm_ssy5 = R32(m + LBL_SCREEN_Y); R32(m + LBL_SCREEN_Y) = nm_sy;
    for (int i = 0; i < 4; i++) { nm_col5[i] = R32(m + LBL_COLOR + 4 * i); R32(m + LBL_COLOR + 4 * i) = nm_col[i]; }
    float dy = *(float *)&nm_y[0] - *(float *)&nm_sy5[0];      // negativo: de la fila 5 a la 3
    u32 up = nm_anim_find(ANIM_UP), down = nm_anim_find(ANIM_DOWN);
    nm_kn = 0;
    nm_anim_shift(up, dy);
    nm_anim_shift(down, dy);
    nm_set(t, nm_es() ? TXT_MULTI_ES : TXT_MULTI_EN);
    nm_set(m, (const char *)nm_txt(TXT_OPTIONS));
    // cabecera: la palabra es más larga que OPCIONES y la tapaba el grifo; se encoge lo justo
    float w = *(float *)(t + LBL_WIDTH), sc = w > 150.0f ? 1.3f * 150.0f / w : 1.3f;
    if (sc < 1.3f) { nm_anim_scale(up, sc); nm_anim_scale(down, sc); }
    u32 hl = ui_node_find(ui_menu_ptr("MainMenu"), "highlight4");
    nm_mute_n = 0;
    nm_mute(hl, EV_UP_DONE); nm_mute(hl, EV_DOWN_DONE);
    call16((void *)FUN_UI_EVENT, (void *)EV_UI_OPTIONS, 0, 0, 0, 0, 0, 0, 0, 0);
    call16((void *)FUN_FLOW_EVENT, (void *)EV_FLOW_OPTIONS, 0, 0, 0, 0, 0, 0, 0, 0);
    nm_on = 1; nm_k = 0; nm_leaving = 0; nm_back = 0; nm_wait = 0;
    logf("menu: MULTIJUGADOR -> pantalla Options nativa (anim %08x %08x, dy %d, ancho %d, escala x100 %d, %d claves, franja %08x %d)",
         up, down, (int)dy, (int)w, (int)(sc * 100), nm_kn, hl, nm_mute_n);
}

static void nm_close(void) {
    nm_restore(); nm_on = 0;
    rel_mask |= g_pad.buttons & PSP_CTRL_CROSS;   // si sigue pulsada, el juego no la ve hasta que se suelte
}

// cada fotograma, en cualquier fase
static void nm_frame(u32 pressed) {
    if (!nm_on) return;
    // La × no llega NUNCA al juego mientras esto dure, en ninguna fase: debajo de CREAR PARTIDA está la fila CONTROLES
    // de verdad. (Antes solo se tapaba en PH_OFF: al enlazarse se soltaba el bloqueo con Options aún delante y una ×
    // mantenida o repetida abría la pantalla de controles y dejaba la partida atascada.)
    g_mask_buttons |= PSP_CTRL_CROSS;
    if (nm_k == 0 && !top_is("Options") && ++nm_wait > 240) {   // no se ha abierto: se repone todo
        logf("menu: Options no se ha abierto, textos repuestos");
        nm_close(); return;
    }
    if (top_is("Options")) {
        int k = nm_k++;
        if (k == 0 || k == 10 || k == 40) {      // al entrar y un par de veces más, por si su guion vuelve a poner los textos
            for (int i = 0; i < 3; i++) {
                u32 n = nm_label("Options", NM_ROWS[i]);
                if (n) { nm_lbl[i] = n; nm_set(n, nm_es() ? NM_ES[i] : NM_EN[i]); }
            }
            if (k == 0) logf("menu: filas de Options cambiadas (%08x %08x %08x)", nm_lbl[0], nm_lbl[1], nm_lbl[2]);
        }
        if (phase == PH_OFF) {                   // la × es nuestra; ○ (ATRÁS) lo hace el juego
            if (pressed & PSP_CTRL_CROSS) {
                int s = ui_menu_sel();
                if (s == 0) { ol_open(); }
                else if (s == 1) { lan_open(); }
                else if (s == 2) { g_inject_make = PSP_CTRL_CIRCLE; nm_leaving = 1; }
            }
        } else if (phase != PH_LINK && phase != PH_ONLINE && phase != PH_LAN_MENU && !nm_leaving && !macro_busy()) {
            g_inject_make = PSP_CTRL_CIRCLE; nm_leaving = 1;     // enlazados: de vuelta al menú principal (allí sigue el flujo)
        }
    } else if (top_is("MainMenu") && nm_k > 0) {
        if (++nm_back < 54) {                    // la etiqueta está bajando a su sitio (0,8 s; el juego tampoco atiende)
            g_mask_buttons |= PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_UP | PSP_CTRL_DOWN;
            return;
        }
        nm_close();
        logf("menu: vuelta al menu principal, textos repuestos");
    } else if (!ui_stack_has("Options") && nm_k > 0) {
        nm_close();                               // otra salida (no debería pasar)
    }
}
