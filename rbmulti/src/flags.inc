// Banderas procedurales GPU (cero RAM de texturas, 100% nativas con primitivas GU de ui.c).
// Recibe código ISO-3166-1 alfa-2 en mayúsculas ("CL", "MX", "AR", "ES", "US", etc.).
// Devuelve 1 si dibujó la bandera (o insignia de 2 letras para países no listados), 0 si el código no es válido ("--").

#define FL_RGB(r, g, b) (0xFF000000u | ((u32)(b) << 16) | ((u32)(g) << 8) | (u32)(r))
#define FL_CC(a, b)     (((u16)(u8)(a) << 8) | (u16)(u8)(b))

static int flag_valid(const char *cc) {
    return cc && cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z';
}

static void fl_h3(int x, int y, int w, int h, u32 c0, u32 c1, u32 c2) {
    int h0 = h / 3, h1 = (h * 2) / 3 - h0, h2 = h - h0 - h1;
    ui_rect(x, y, w, h0, c0);
    ui_rect(x, y + h0, w, h1, c1);
    ui_rect(x, y + h0 + h1, w, h2, c2);
}

static void fl_v3(int x, int y, int w, int h, u32 c0, u32 c1, u32 c2) {
    int w0 = w / 3, w1 = (w * 2) / 3 - w0, w2 = w - w0 - w1;
    ui_rect(x, y, w0, h, c0);
    ui_rect(x + w0, y, w1, h, c1);
    ui_rect(x + w0 + w1, y, w2, h, c2);
}

static void fl_h2(int x, int y, int w, int h, u32 c0, u32 c1) {
    int h0 = h / 2;
    ui_rect(x, y, w, h0, c0);
    ui_rect(x, y + h0, w, h - h0, c1);
}

static void fl_tri_left(int x, int y, int w, int h, u32 col) {
    int tw = (w * 5) / 11;
    ui_quad(x, y, x, y + h, x + tw, y + h / 2, x + tw, y + h / 2, col, col);
}

static int draw_flag(int x, int y, int w, int h, const char *cc) {
    if (!flag_valid(cc) || w < 9 || h < 6) return 0;

    // Paleta de banderas (RGB -> PSP ABGR)
    const u32 RED   = FL_RGB(214,  38,  44);
    const u32 DRED  = FL_RGB(178,  22,  36);
    const u32 WHT   = FL_RGB(246, 248, 250);
    const u32 BLU   = FL_RGB( 18,  72, 168);
    const u32 DBLU  = FL_RGB( 14,  44, 118);
    const u32 SKY   = FL_RGB(108, 184, 236);
    const u32 YEL   = FL_RGB(244, 206,  28);
    const u32 GOLD  = FL_RGB(236, 178,  24);
    const u32 GRN   = FL_RGB( 20, 138,  64);
    const u32 DGRN  = FL_RGB( 14, 108,  52);
    const u32 ORG   = FL_RGB(236, 124,  24);
    const u32 BLK   = FL_RGB( 22,  24,  28);
    const u32 BRN   = FL_RGB(122,  76,  38);

    // Marco oscuro nítido de 1 px
    ui_rect(x - 1, y - 1, w + 2, h + 2, 0xE8101418u);

    u16 id = FL_CC(cc[0], cc[1]);
    int known = 1;
    switch (id) {
    // ---- LATINOAMÉRICA Y CARIBE ----
    case FL_CC('C','L'): { // Chile
        int hh = h / 2, cw = (w * 2) / 5;
        ui_rect(x, y, cw, hh, DBLU);
        ui_rect(x + cw, y, w - cw, hh, WHT);
        ui_rect(x, y + hh, w, h - hh, RED);
        // Estrella blanca en el cantón azul
        int sx = x + cw / 2, sy = y + hh / 2;
        ui_rect(sx - 1, sy, 3, 1, WHT);
        ui_rect(sx, sy - 1, 1, 3, WHT);
        break;
    }
    case FL_CC('A','R'): { // Argentina
        fl_h3(x, y, w, h, SKY, WHT, SKY);
        ui_rect(x + w / 2 - 1, y + h / 2 - 1, 2, 2, GOLD);
        break;
    }
    case FL_CC('P','E'): { // Perú
        fl_v3(x, y, w, h, RED, WHT, RED);
        break;
    }
    case FL_CC('M','X'): { // México
        fl_v3(x, y, w, h, DGRN, WHT, RED);
        ui_rect(x + w / 2 - 1, y + h / 2 - 1, 2, 2, BRN);
        break;
    }
    case FL_CC('B','R'): { // Brasil
        ui_rect(x, y, w, h, GRN);
        int cx = x + w / 2, cy = y + h / 2;
        ui_quad(cx, y + 1, x + 2, cy, cx, y + h - 1, x + w - 2, cy, YEL, YEL);
        ui_circle(cx, cy, (h >= 12) ? 2 : 1, DBLU);
        ui_rect(cx - 1, cy, 3, 1, WHT);
        break;
    }
    case FL_CC('C','O'): { // Colombia
        int h0 = h / 2, h1 = (h - h0) / 2;
        ui_rect(x, y, w, h0, YEL);
        ui_rect(x, y + h0, w, h1, DBLU);
        ui_rect(x, y + h0 + h1, w, h - h0 - h1, RED);
        break;
    }
    case FL_CC('E','C'): { // Ecuador
        int h0 = h / 2, h1 = (h - h0) / 2;
        ui_rect(x, y, w, h0, YEL);
        ui_rect(x, y + h0, w, h1, BLU);
        ui_rect(x, y + h0 + h1, w, h - h0 - h1, RED);
        ui_rect(x + w / 2 - 1, y + h0 - 1, 2, 2, BRN);
        break;
    }
    case FL_CC('V','E'): { // Venezuela
        fl_h3(x, y, w, h, YEL, DBLU, RED);
        ui_rect(x + w / 2 - 2, y + h / 2, 1, 1, WHT);
        ui_rect(x + w / 2,     y + h / 2 - 1, 1, 1, WHT);
        ui_rect(x + w / 2 + 2, y + h / 2, 1, 1, WHT);
        break;
    }
    case FL_CC('U','Y'): { // Uruguay
        ui_rect(x, y, w, h, WHT);
        for (int s = 1; s < h; s += 2) ui_rect(x, y + s, w, 1, BLU);
        int cw = (w * 5) / 12, ch = (h * 5) / 9;
        ui_rect(x, y, cw, ch, WHT);
        ui_rect(x + cw / 2 - 1, y + ch / 2 - 1, 2, 2, GOLD);
        break;
    }
    case FL_CC('B','O'): { // Bolivia
        fl_h3(x, y, w, h, RED, YEL, DGRN);
        break;
    }
    case FL_CC('P','Y'): { // Paraguay
        fl_h3(x, y, w, h, RED, WHT, DBLU);
        ui_rect(x + w / 2 - 1, y + h / 2 - 1, 2, 2, GOLD);
        break;
    }
    case FL_CC('C','R'): { // Costa Rica
        int b = h / 6; if (b < 1) b = 1;
        ui_rect(x, y, w, h, DBLU);
        ui_rect(x, y + b, w, h - 2 * b, WHT);
        ui_rect(x, y + 2 * b, w, h - 4 * b, RED);
        break;
    }
    case FL_CC('P','A'): { // Panamá
        int hw = w / 2, hh = h / 2;
        ui_rect(x, y, hw, hh, WHT);
        ui_rect(x + hw, y, w - hw, hh, RED);
        ui_rect(x, y + hh, hw, h - hh, BLU);
        ui_rect(x + hw, y + hh, w - hw, h - hh, WHT);
        ui_rect(x + hw / 2 - 1, y + hh / 2, 2, 2, BLU);
        ui_rect(x + hw + (w - hw) / 2 - 1, y + hh + (h - hh) / 2 - 1, 2, 2, RED);
        break;
    }
    case FL_CC('D','O'): { // República Dominicana
        int hw = w / 2, hh = h / 2;
        ui_rect(x, y, hw, hh, DBLU);
        ui_rect(x + hw, y, w - hw, hh, RED);
        ui_rect(x, y + hh, hw, h - hh, RED);
        ui_rect(x + hw, y + hh, w - hw, h - hh, DBLU);
        ui_rect(x, y + hh - 1, w, 2, WHT);
        ui_rect(x + hw - 1, y, 2, h, WHT);
        break;
    }
    case FL_CC('C','U'): { // Cuba
        ui_rect(x, y, w, h, DBLU);
        ui_rect(x, y + h / 5, w, h / 5, WHT);
        ui_rect(x, y + (h * 3) / 5, w, h / 5, WHT);
        fl_tri_left(x, y, w, h, RED);
        ui_rect(x + 2, y + h / 2 - 1, 2, 2, WHT);
        break;
    }
    case FL_CC('P','R'): { // Puerto Rico
        ui_rect(x, y, w, h, RED);
        ui_rect(x, y + h / 5, w, h / 5, WHT);
        ui_rect(x, y + (h * 3) / 5, w, h / 5, WHT);
        fl_tri_left(x, y, w, h, DBLU);
        ui_rect(x + 2, y + h / 2 - 1, 2, 2, WHT);
        break;
    }
    case FL_CC('G','T'): { // Guatemala
        fl_v3(x, y, w, h, SKY, WHT, SKY);
        ui_rect(x + w / 2 - 1, y + h / 2 - 1, 2, 2, GRN);
        break;
    }
    case FL_CC('H','N'): { // Honduras
        fl_h3(x, y, w, h, SKY, WHT, SKY);
        ui_rect(x + w / 2 - 2, y + h / 2, 1, 1, SKY);
        ui_rect(x + w / 2,     y + h / 2, 1, 1, SKY);
        ui_rect(x + w / 2 + 2, y + h / 2, 1, 1, SKY);
        break;
    }
    case FL_CC('S','V'): // El Salvador
    case FL_CC('N','I'): { // Nicaragua
        fl_h3(x, y, w, h, BLU, WHT, BLU);
        ui_rect(x + w / 2 - 1, y + h / 2 - 1, 2, 2, GOLD);
        break;
    }

    // ---- NORTEAMÉRICA ----
    case FL_CC('U','S'): { // Estados Unidos
        ui_rect(x, y, w, h, RED);
        for (int s = 1; s < h; s += 2) ui_rect(x, y + s, w, 1, WHT);
        int cw = (w * 5) / 11, ch = (h + 1) / 2;
        ui_rect(x, y, cw, ch, DBLU);
        ui_rect(x + 1, y + 1, 1, 1, WHT);
        ui_rect(x + cw - 2, y + 1, 1, 1, WHT);
        ui_rect(x + cw / 2, y + ch / 2, 1, 1, WHT);
        ui_rect(x + 1, y + ch - 2, 1, 1, WHT);
        ui_rect(x + cw - 2, y + ch - 2, 1, 1, WHT);
        break;
    }
    case FL_CC('C','A'): { // Canadá
        int sw = w / 4;
        ui_rect(x, y, sw, h, RED);
        ui_rect(x + sw, y, w - 2 * sw, h, WHT);
        ui_rect(x + w - sw, y, sw, h, RED);
        int cx = x + w / 2, cy = y + h / 2;
        ui_rect(cx - 2, cy - 1, 4, 2, RED);
        ui_rect(cx - 1, cy - 2, 2, 5, RED);
        break;
    }

    // ---- EUROPA ----
    case FL_CC('E','S'): { // España
        int b = h / 4; if (b < 2) b = 2;
        ui_rect(x, y, w, b, RED);
        ui_rect(x, y + b, w, h - 2 * b, YEL);
        ui_rect(x, y + h - b, w, b, RED);
        ui_rect(x + w / 3 - 1, y + h / 2 - 1, 2, 3, DRED);
        break;
    }
    case FL_CC('P','T'): { // Portugal
        int gw = (w * 2) / 5;
        ui_rect(x, y, gw, h, DGRN);
        ui_rect(x + gw, y, w - gw, h, RED);
        ui_rect(x + gw - 1, y + h / 2 - 1, 3, 3, YEL);
        break;
    }
    case FL_CC('F','R'): fl_v3(x, y, w, h, DBLU, WHT, RED); break;
    case FL_CC('D','E'): fl_h3(x, y, w, h, BLK, RED, YEL); break;
    case FL_CC('I','T'): fl_v3(x, y, w, h, GRN, WHT, RED); break;
    case FL_CC('I','E'): fl_v3(x, y, w, h, GRN, WHT, ORG); break;
    case FL_CC('B','E'): fl_v3(x, y, w, h, BLK, YEL, RED); break;
    case FL_CC('N','L'): fl_h3(x, y, w, h, DRED, WHT, DBLU); break;
    case FL_CC('R','U'): fl_h3(x, y, w, h, WHT, BLU, RED); break;
    case FL_CC('P','L'): fl_h2(x, y, w, h, WHT, RED); break;
    case FL_CC('U','A'): fl_h2(x, y, w, h, BLU, YEL); break;
    case FL_CC('A','T'): fl_h3(x, y, w, h, RED, WHT, RED); break;
    case FL_CC('C','H'): { // Suiza
        ui_rect(x, y, w, h, RED);
        int cx = x + w / 2, cy = y + h / 2;
        ui_rect(cx - 3, cy - 1, 6, 2, WHT);
        ui_rect(cx - 1, cy - 3, 2, 6, WHT);
        break;
    }
    case FL_CC('S','E'): { // Suecia
        ui_rect(x, y, w, h, BLU);
        ui_rect(x, y + h / 2 - 1, w, 2, YEL);
        ui_rect(x + w / 3, y, 2, h, YEL);
        break;
    }
    case FL_CC('N','O'): { // Noruega
        ui_rect(x, y, w, h, DRED);
        ui_rect(x, y + h / 2 - 2, w, 4, WHT);
        ui_rect(x + w / 3 - 1, y, 4, h, WHT);
        ui_rect(x, y + h / 2 - 1, w, 2, DBLU);
        ui_rect(x + w / 3, y, 2, h, DBLU);
        break;
    }
    case FL_CC('D','K'): { // Dinamarca
        ui_rect(x, y, w, h, DRED);
        ui_rect(x, y + h / 2 - 1, w, 2, WHT);
        ui_rect(x + w / 3, y, 2, h, WHT);
        break;
    }
    case FL_CC('F','I'): { // Finlandia
        ui_rect(x, y, w, h, WHT);
        ui_rect(x, y + h / 2 - 1, w, 2, DBLU);
        ui_rect(x + w / 3, y, 2, h, DBLU);
        break;
    }
    case FL_CC('G','B'): { // Reino Unido
        ui_rect(x, y, w, h, DBLU);
        // Diagonales blancas de San Andrés
        ui_quad(x, y, x + 2, y, x + w, y + h, x + w - 2, y + h, WHT, WHT);
        ui_quad(x + w - 2, y, x + w, y, x + 2, y + h, x, y + h, WHT, WHT);
        // Cruz de San Jorge
        ui_rect(x, y + h / 2 - 2, w, 4, WHT);
        ui_rect(x + w / 2 - 2, y, 4, h, WHT);
        ui_rect(x, y + h / 2 - 1, w, 2, RED);
        ui_rect(x + w / 2 - 1, y, 2, h, RED);
        break;
    }

    // ---- ASIA Y OCEANÍA ----
    case FL_CC('J','P'): { // Japón
        ui_rect(x, y, w, h, WHT);
        ui_circle(x + w / 2, y + h / 2, (h >= 11) ? 3 : 2, DRED);
        break;
    }
    case FL_CC('K','R'): { // Corea del Sur
        ui_rect(x, y, w, h, WHT);
        int cx = x + w / 2, cy = y + h / 2;
        ui_rect(cx - 2, cy - 2, 4, 2, RED);
        ui_rect(cx - 2, cy,     4, 2, DBLU);
        ui_rect(x + 2, y + 2, 2, 1, BLK);
        ui_rect(x + w - 4, y + 2, 2, 1, BLK);
        ui_rect(x + 2, y + h - 3, 2, 1, BLK);
        ui_rect(x + w - 4, y + h - 3, 2, 1, BLK);
        break;
    }
    case FL_CC('C','N'): { // China
        ui_rect(x, y, w, h, RED);
        ui_rect(x + 2, y + 2, 2, 2, YEL);
        ui_rect(x + 5, y + 1, 1, 1, YEL);
        ui_rect(x + 6, y + 3, 1, 1, YEL);
        ui_rect(x + 5, y + 5, 1, 1, YEL);
        break;
    }
    case FL_CC('A','U'): { // Australia
        ui_rect(x, y, w, h, DBLU);
        int cw = w / 2, ch = h / 2;
        ui_rect(x, y + ch / 2, cw, 1, RED);
        ui_rect(x + cw / 2, y, 1, ch, RED);
        ui_rect(x + cw + 2, y + 2, 1, 1, WHT);
        ui_rect(x + w - 3,  y + ch, 1, 1, WHT);
        ui_rect(x + cw + 3, y + h - 3, 1, 1, WHT);
        ui_rect(x + cw / 2, y + ch + 2, 2, 2, WHT);
        break;
    }
    case FL_CC('P','H'): { // Filipinas
        fl_h2(x, y, w, h, BLU, RED);
        fl_tri_left(x, y, w, h, WHT);
        ui_rect(x + 2, y + h / 2 - 1, 2, 2, YEL);
        break;
    }
    default:
        known = 0;
        break;
    }

    if (!known) {
        // Insignia elegante con el código de 2 letras para cualquier otro país ISO-2
        ui_grad(x, y, w, h, 0xFF28343Cu, 0xFF141A20u);
        char s[3]; s[0] = cc[0]; s[1] = cc[1]; s[2] = 0;
        rbu_ftextc(RF_LIST, x + w / 2, y - 2, 0xFFE8ECEEu, s, 9, 16);
    } else {
        // Brillo superior sutil de 1 px para integrar la bandera con el estilo Rock Band
        ui_rect(x, y, w, 1, 0x26FFFFFFu);
    }
    return 1;
}
