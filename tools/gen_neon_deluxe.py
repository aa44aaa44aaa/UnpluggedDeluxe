#!/usr/bin/env python3
"""Genera rbmulti/src/neon.h y rbmulti/src/intro_tex.h:
Letrero de neon electrico «UNPLUGGED» + «⚡ DELUXE» en estilo neón-cian con rayo,
100% trazos propios en SDF (atlas 256x256 CLUT4, nada del juego redistribuido).

Uso:
  python tools/gen_neon_deluxe.py [--preview-menu ref_menu.jpg --preview-out preview.png]
"""
import argparse
import math
import random
import re
from pathlib import Path
import numpy as np

# Trazos vectoriales propios (coordenadas 0..60 x 0..80) con estética de tubo de neón rock/hand-drawn
GLYPHS = {
    'U': 'M4,2 C2,58 6,80 28,80 C53,80 54,48 54,0',
    'N': 'M5,80 L5,2 L52,79 L52,1',
    'P': 'M6,81 L6,2 C62,-6 60,46 8,45',
    'L': 'M7,1 L5,78 L52,75',
    'G': 'M53,16 C40,-8 3,0 3,42 C3,86 55,84 55,47 L31,48',
    'E': 'M52,2 L6,3 L4,79 L54,76 M6,40 L42,37',
    'D': 'M7,2 L5,80 C68,78 68,-3 2,3',
    'X': 'M4,2 L53,79 M53,2 L4,79',
    # Rayo electrico afilado estilo UnpluggedDeluxe
    'Z': 'M38,0 L10,43 L30,43 L16,84 L50,36 L29,36 L44,0',
}


def parse_strokes(path_d: str):
    p = None
    out = []
    for op, args in re.findall(r'([MLC])([^MLC]*)', path_d):
        nums = [float(v) for v in re.findall(r'-?\d+\.?\d*', args)]
        if op == 'M':
            p = nums
        elif op == 'L':
            out.append((p, nums))
            p = nums
        else:
            for i in range(0, len(nums), 6):
                b, c, e = nums[i:i+2], nums[i+2:i+4], nums[i+4:i+6]
                q = p
                for step in range(1, 13):
                    t = step / 12.0
                    w = [
                        (1-t)**3 * p[k] + 3*t*(1-t)**2 * b[k] + 3*t*t*(1-t) * c[k] + t**3 * e[k]
                        for k in (0, 1)
                    ]
                    out.append((q, w))
                    q = w
                p = e
    return out


def build_word_letters(word, x0, y0, ang, height, step_x, seed=7, jitter=True, width_scale=1.0):
    """Construye lista de segmentos en coordenadas de pantalla PSP (480x272) para cada carácter."""
    rnd = random.Random(seed)
    co, si = math.cos(ang), math.sin(ang)
    letters = []
    for i, ch in enumerate(word):
        a = math.radians(rnd.uniform(-4.0, 4.0)) if (jitter and ch != 'Z') else 0.0
        dy = rnd.uniform(-0.35, 0.35) if (jitter and ch != 'Z') else 0.0
        ca, sa = math.cos(a), math.sin(a)
        sy = height / 80.0
        sx = (step_x / 68.0) * width_scale
        if ch == 'Z':
            sx *= 1.08
            sy *= 1.18

        def pt(q):
            lx = (q[0] - 28.0) * sx
            ly = (q[1] - 40.0) * sy
            rx = lx * ca - ly * sa + (i + 0.5) * step_x
            ry = lx * sa + ly * ca + dy - height * 0.5
            return (x0 + rx * co - ry * si, y0 + rx * si + ry * co)

        letters.append([(pt(p), pt(q)) for p, q in parse_strokes(GLYPHS[ch])])
    return letters


def sdf_grid(segs, x0, y0, tw, th, esc):
    xs = x0 + (np.arange(tw) + 0.5) / esc
    ys = y0 + (np.arange(th) + 0.5) / esc
    X, Y = np.meshgrid(xs, ys)
    D = np.full((th, tw), 99.0, dtype=np.float32)
    for (ax, ay), (bx, by) in segs:
        dx, dy = bx - ax, by - ay
        denom = max(1e-9, dx * dx + dy * dy)
        t = np.clip(((X - ax) * dx + (Y - ay) * dy) / denom, 0.0, 1.0)
        D = np.minimum(D, np.hypot(X - ax - t * dx, Y - ay - t * dy))
    return D


def pack_atlas(piece_segs, esc, margin_r):
    """Empaqueta piezas en un atlas 256x256 CLUT4 (dejando 224..256 x 224..256 para la mancha de luz)."""
    atlas = np.zeros((256, 256), dtype=np.uint8)
    piezas = []
    ax = ay = row_h = 0
    for idx, segs in enumerate(piece_segs):
        pts = [p for s in segs for p in s]
        x0 = math.floor(min(p[0] for p in pts) - margin_r)
        y0 = math.floor(min(p[1] for p in pts) - margin_r)
        w = math.ceil(max(p[0] for p in pts) + margin_r) - x0
        h = math.ceil(max(p[1] for p in pts) + margin_r) - y0
        tw = math.ceil(w * esc)
        th = math.ceil(h * esc)
        if ax + tw > 256:
            ax = 0
            ay += row_h + 1
            row_h = 0
        # Evitar solapar con la mancha radial en (224..256, 224..256)
        if ay + th > 224 and ax + tw > 224:
            raise AssertionError(f"Piece {idx} overlaps radial glow corner: ax={ax}, ay={ay}, tw={tw}, th={th}")
        assert ax + tw <= 256 and ay + th <= 256, f"Atlas overflow on piece {idx}: ax={ax}, ay={ay}, tw={tw}, th={th}"
        dist = sdf_grid(segs, x0, y0, tw, th, esc)
        atlas[ay:ay+th, ax:ax+tw] = np.clip(np.rint(15.0 * (1.0 - dist / margin_r)), 0, 15).astype(np.uint8)
        piezas.append((x0, y0, w, h, ax, ay, round(w * esc), round(h * esc)))
        ax += tw + 1
        row_h = max(row_h, th)

    # Mancha de luz radial 32x32 en esquina inferior derecha (224..256, 224..256)
    gx, gy = np.meshgrid(np.arange(32) - 15.5, np.arange(32) - 15.5)
    g = np.hypot(gx, gy) / 15.5
    spot = (np.exp(-(g * 1.75) ** 2) - math.exp(-1.75 ** 2)) / (1.0 - math.exp(-1.75 ** 2))
    atlas[224:256, 224:256] = np.rint(15.0 * np.clip(spot, 0.0, 1.0)).astype(np.uint8)
    return atlas, piezas


def smoothstep(a, b, d):
    t = min(1.0, max(0.0, (d - a) / (b - a)))
    return t * t * (3.0 - 2.0 * t)


def make_pal(fn, margin_r):
    vals = []
    for i in range(16):
        d = margin_r * (1.0 - i / 15.0)
        rgba = [int(min(1.0, max(0.0, v)) * 255.0 + 0.5) for v in fn(d)]
        vals.append(rgba[3] << 24 | rgba[2] << 16 | rgba[1] << 8 | rgba[0])
    return vals


def pal_on(col, core, margin_r, tube_r=0.98):
    def f(d):
        if d >= margin_r:
            return (0.0, 0.0, 0.0, 1.0)
        tube = smoothstep(tube_r, tube_r * 0.60, d)
        center = smoothstep(tube_r * 0.50, tube_r * 0.08, d)
        halo = (0.44 * math.exp(-(d / (margin_r * 0.44)) ** 2 / 2.0) +
                0.22 * math.exp(-(d / (margin_r * 0.68)) ** 2 / 2.0)) * (1.0 - (d / margin_r) ** 3)
        return tuple(c * (tube * 0.96 + halo) + n * center * 0.82 for c, n in zip(col, core)) + (1.0,)
    return f


def pal_off(border, inner, tube_r=0.98):
    def f(d):
        t = smoothstep(tube_r * 0.46, tube_r * 0.18, d)
        return tuple(b * (1.0 - t) + q * t for b, q in zip(border, inner)) + (smoothstep(tube_r, tube_r * 0.60, d),)
    return f


def pack_nibbles(atlas: np.ndarray):
    # CLUT4: par de píxeles por byte (low nibble = x par, high nibble = x impar)
    return [int(atlas[y, x]) | (int(atlas[y, x + 1]) << 4) for y in range(256) for x in range(0, 256, 2)]


def build_palettes(margin_r=3.4):
    # Paletas en orden NP_*:
    # 0: NP_CYAN       (UNPLUGGED encendido: neón cian eléctrico + núcleo blanco hielo)
    # 1: NP_DELUXE     (DELUXE encendido: blanco-cian brillante de alto voltaje)
    # 2: NP_BOLT       (Rayo ⚡ encendido: núcleo blanco incandescente + halo cian eléctrico)
    # 3: NP_OFF_CYAN   (tubo apagado cian)
    # 4: NP_OFF_DELUXE (tubo apagado deluxe/rayo)
    # 5: NP_LUZ        (mancha radial en escala de grises)
    # 6: NP_BLA        (fogonazo eléctrico blanco-cian)
    return [
        make_pal(pal_on((0.08, 0.90, 1.00), (0.72, 1.00, 1.00), margin_r), margin_r),
        make_pal(pal_on((0.35, 0.97, 1.00), (1.00, 1.00, 1.00), margin_r), margin_r),
        make_pal(pal_on((0.55, 0.98, 1.00), (1.00, 1.00, 0.95), margin_r, tube_r=1.08), margin_r),
        make_pal(pal_off((0.10, 0.28, 0.34), (0.04, 0.10, 0.13)), margin_r),
        make_pal(pal_off((0.16, 0.34, 0.40), (0.06, 0.13, 0.17)), margin_r),
        [0xFF000000 | ((i * 17) * 0x010101) for i in range(16)],
        make_pal(lambda d: tuple(min(1.0, max(0.0, 1.30 - d / 1.15)) * c for c in (0.72, 0.96, 1.00)) + (1.0,), margin_r),
    ]


def build_mainmenu_pieces():
    # MainMenu (480x272):
    # Caja negra bajo ROCK BAND: origen aprox (270, 62.4), ángulo +13.7°, ancho ~88 px, alto ~10.5 px
    ang = math.radians(13.7)
    co, si = math.cos(ang), math.sin(ang)

    # Fila 1: UNPLUGGED centrado dentro de la caja negra (9 letras x 9.0 px = 81.0 px)
    u_x0, u_y0 = 269.8, 62.3
    u_letters = build_word_letters('UNPLUGGED', u_x0, u_y0, ang, height=9.8, step_x=9.0, seed=11, width_scale=1.00)

    # Fila 2: ⚡ DELUXE centrado justo debajo con respiro limpio sobre PARTIDA RÁPIDA
    u_off, v_off = 12.0, 12.8
    d_x0 = u_x0 + u_off * co - v_off * si
    d_y0 = u_y0 + u_off * si + v_off * co
    d_letters = build_word_letters('ZDELUXE', d_x0, d_y0, ang, height=9.2, step_x=8.5, seed=23, width_scale=0.98)
    # Pequeño aire extra entre el rayo ⚡ y la D
    d_letters[0] = [((p[0] - 1.3 * co, p[1] - 1.3 * si), (q[0] - 1.3 * co, q[1] - 1.3 * si)) for p, q in d_letters[0]]

    # 9 piezas:
    #   0: UNPLU
    #   1: GGED
    #   2: ⚡ (bolt)
    #   3..8: D, E, L, U, X, E
    return [
        sum(u_letters[:5], []),
        sum(u_letters[5:], []),
        d_letters[0],
        d_letters[1],
        d_letters[2],
        d_letters[3],
        d_letters[4],
        d_letters[5],
        d_letters[6],
    ], (d_x0, d_y0, co, si, 8.7 * 7.0, 9.6)


def build_startscreen_pieces():
    # StartScreen (480x272):
    # Caja negra grande bajo ROCK BAND: origen (140, 172.5), ángulo -3.1° (cos=0.9985, sin=-0.05408), ancho 188 px, alto 22.5 px
    ang = math.atan2(-0.05408, 0.9985)
    co, si = math.cos(ang), math.sin(ang)

    # Fila 1: UNPLUGGED (9 letras x 19.6 px = 176.4 px, centrado en 188 px)
    u_x0, u_y0 = 145.5, 171.8
    u_letters = build_word_letters('UNPLUGGED', u_x0, u_y0, ang, height=20.6, step_x=19.6, seed=11, width_scale=1.00)

    # Fila 2: ⚡ DELUXE centrado debajo con aire limpio (7 glifos x 18.0 px = 126 px), v_off = +26.5 px
    u_off, v_off = 25.0, 26.5
    d_x0 = u_x0 + u_off * co - v_off * si
    d_y0 = u_y0 + u_off * si + v_off * co
    d_letters = build_word_letters('ZDELUXE', d_x0, d_y0, ang, height=19.2, step_x=18.0, seed=23, width_scale=0.98)
    d_letters[0] = [((p[0] - 3.0 * co, p[1] - 3.0 * si), (q[0] - 3.0 * co, q[1] - 3.0 * si)) for p, q in d_letters[0]]

    return [
        sum(u_letters[:5], []),
        sum(u_letters[5:], []),
        d_letters[0],
        d_letters[1],
        d_letters[2],
        d_letters[3],
        d_letters[4],
        d_letters[5],
        d_letters[6],
    ], (u_x0, u_y0, d_x0, d_y0, co, si, 18.2 * 7.0, 19.8)


def write_neon_h(out_path: Path, atlas, piezas, pals):
    data = pack_nibbles(atlas)
    with out_path.open('w', newline='\n', encoding='utf-8') as f:
        f.write('// Generado por tools/gen_neon_deluxe.py (UNPLUGGED DELUXE neón-cian + rayo). No editar.\n')
        f.write('#ifndef NEON_N\n#define NEON_N 9\n#endif\n')
        f.write('static const short neon_pz[NEON_N][8] = {   // UNPLU, GGED, BOLT, D, E, L, U, X, E\n')
        for p in piezas:
            f.write('    {%s},\n' % ','.join(map(str, p)))
        f.write('};\n')
        f.write('static const unsigned int neon_pal[7][16] __attribute__((aligned(64))) = {\n')
        for pal in pals:
            f.write('    {%s},\n' % ','.join(f'0x{c:08x}' for c in pal))
        f.write('};\n')
        f.write(f'static const unsigned char neon_tex[{len(data)}] __attribute__((aligned(16))) = {{\n')
        for i in range(0, len(data), 64):
            f.write(','.join(map(str, data[i:i+64])) + ',\n')
        f.write('};\n')


def write_intro_tex_h(out_path: Path, atlas, piezas, geom):
    data = pack_nibbles(atlas)
    u_x0, u_y0, d_x0, d_y0, co, si, dw, dh = geom
    with out_path.open('w', newline='\n', encoding='utf-8') as f:
        f.write('// Generado por tools/gen_neon_deluxe.py (StartScreen UNPLUGGED DELUXE neón-cian + rayo). No editar.\n')
        f.write(f'#define IT_UX0 {u_x0:.3f}f\n')
        f.write(f'#define IT_UY0 {u_y0:.3f}f\n')
        f.write(f'#define IT_DX0 {d_x0:.3f}f\n')
        f.write(f'#define IT_DY0 {d_y0:.3f}f\n')
        f.write(f'#define IT_CO  {co:.6f}f\n')
        f.write(f'#define IT_SI  {si:.6f}f\n')
        f.write(f'#define IT_DW  {dw:.3f}f\n')
        f.write(f'#define IT_DH  {dh:.3f}f\n')
        f.write('static const short intro_pz[NEON_N][8] = {   // UNPLU, GGED, BOLT, D, E, L, U, X, E\n')
        for p in piezas:
            f.write('    {%s},\n' % ','.join(map(str, p)))
        f.write('};\n')
        f.write(f'static const unsigned char intro_tex[{len(data)}] __attribute__((aligned(16))) = {{\n')
        for i in range(0, len(data), 64):
            f.write(','.join(map(str, data[i:i+64])) + ',\n')
        f.write('};\n')


def render_preview(atlas, piezas, pals, bg_img_path, out_path: Path, erase_box=False, dx=0, dy=0):
    from PIL import Image
    if bg_img_path and Path(bg_img_path).exists():
        bg = Image.open(bg_img_path).convert('RGB').resize((480, 272), Image.Resampling.LANCZOS)
        canvas = np.array(bg, dtype=np.float32) / 255.0
        if erase_box:
            # Simula el borrado del letrero previo en la caja negra de MainMenu
            yy, xx = np.mgrid[0:272, 0:480]
            ang = math.radians(13.7)
            u = (xx - 268.0) * math.cos(ang) + (yy - 63.0) * math.sin(ang)
            v = -(xx - 268.0) * math.sin(ang) + (yy - 63.0) * math.cos(ang)
            mask = (u >= -2) & (u <= 92) & (v >= -13.5) & (v <= 2.5)
            # Oscurecer tonos cálidos (rojo/amarillo) igual que la paleta
            warm = (canvas[:, :, 0] > canvas[:, :, 2] + 0.08)
            canvas[mask & warm] *= 0.08
    else:
        canvas = np.full((272, 480, 3), 0.05, dtype=np.float32)
        # Dibujar caja de referencia para StartScreen
        yy, xx = np.mgrid[0:272, 0:480]
        ang = math.atan2(-0.05408, 0.9985)
        u = (xx - 140.0) * math.cos(ang) + (yy - 172.5) * math.sin(ang)
        v = -(xx - 140.0) * math.sin(ang) + (yy - 172.5) * math.cos(ang)
        box = (u >= -4) & (u <= 192) & (v >= -25) & (v <= 3)
        canvas[box] = 0.01

    # Dibujar banda oscura sutil detrás de ⚡ DELUXE para contraste
    if erase_box:
        yy, xx = np.mgrid[0:272, 0:480]
        ang = math.radians(13.7)
        u = (xx - 280.0) * math.cos(ang) + (yy - 76.5) * math.sin(ang)
        v = -(xx - 280.0) * math.sin(ang) + (yy - 76.5) * math.cos(ang)
        pill = np.clip(1.0 - np.maximum(np.abs(u - 30.0) - 31.0, 0.0) / 7.0, 0.0, 1.0) * \
               np.clip(1.0 - np.maximum(np.abs(v + 4.5) - 5.2, 0.0) / 3.5, 0.0, 1.0)
        canvas *= (1.0 - 0.72 * pill[:, :, None])
    else:
        yy, xx = np.mgrid[0:272, 0:480]
        ang = math.atan2(-0.05408, 0.9985)
        u = (xx - 168.0) * math.cos(ang) + (yy - 194.5) * math.sin(ang)
        v = -(xx - 168.0) * math.sin(ang) + (yy - 194.5) * math.cos(ang)
        pill = np.clip(1.0 - np.maximum(np.abs(u - 64.0) - 66.0, 0.0) / 10.0, 0.0, 1.0) * \
               np.clip(1.0 - np.maximum(np.abs(v + 9.5) - 10.0, 0.0) / 5.0, 0.0, 1.0)
        canvas *= (1.0 - 0.72 * pill[:, :, None])

    def decode_pal(pal_list):
        arr = np.zeros((16, 4), dtype=np.float32)
        for i, c in enumerate(pal_list):
            arr[i, 0] = (c & 255) / 255.0
            arr[i, 1] = ((c >> 8) & 255) / 255.0
            arr[i, 2] = ((c >> 16) & 255) / 255.0
            arr[i, 3] = ((c >> 24) & 255) / 255.0
        return arr

    # Additive glow + neon tubes
    for idx, (x0, y0, w, h, u0, v0, uw, vh) in enumerate(piezas):
        patch_idx = atlas[v0:v0+vh, u0:u0+uw]
        patch_img = Image.fromarray(patch_idx, mode='L').resize((w, h), Image.Resampling.BILINEAR)
        # Remuestreo continuo en paleta ON
        pal_id = 0 if idx < 2 else (2 if idx == 2 else 1)
        off_id = 3 if idx < 2 else 4
        pal_on_arr = decode_pal(pals[pal_id])
        pal_off_arr = decode_pal(pals[off_id])
        idx_f = np.array(patch_img, dtype=np.float32)
        idx_i = np.clip(np.rint(idx_f).astype(np.int32), 0, 15)

        px0, py0 = x0 + dx, y0 + dy
        x1, y1 = min(480, px0 + w), min(272, py0 + h)
        sx0, sy0 = max(0, -px0), max(0, -py0)
        px0, py0 = max(0, px0), max(0, py0)
        sub = idx_i[sy0:sy0+(y1-py0), sx0:sx0+(x1-px0)]

        # OFF pass (alpha blend)
        off_rgba = pal_off_arr[sub]
        a = off_rgba[:, :, 3:4]
        canvas[py0:y1, px0:x1] = canvas[py0:y1, px0:x1] * (1.0 - a) + off_rgba[:, :, :3] * a

        # ON pass (additive)
        on_rgb = pal_on_arr[sub][:, :, :3]
        canvas[py0:y1, px0:x1] = np.clip(canvas[py0:y1, px0:x1] + on_rgb, 0.0, 1.0)

    out_img = Image.fromarray((canvas * 255.0).astype(np.uint8)).resize((960, 544), Image.Resampling.NEAREST)
    out_img.save(out_path)
    print(f"Saved preview: {out_path}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out-dir', default=str(Path(__file__).resolve().parent.parent / 'rbmulti' / 'src'))
    ap.add_argument('--preview-menu', default='')
    ap.add_argument('--preview-dir', default='')
    args = ap.parse_args()

    out_dir = Path(args.out_dir)
    pals = build_palettes(margin_r=3.4)

    mm_segs, mm_geom = build_mainmenu_pieces()
    mm_atlas, mm_piezas = pack_atlas(mm_segs, esc=2.8, margin_r=3.4)
    write_neon_h(out_dir / 'neon.h', mm_atlas, mm_piezas, pals)
    print('MainMenu neon.h piezas:', mm_piezas)

    ss_segs, ss_geom = build_startscreen_pieces()
    ss_atlas, ss_piezas = pack_atlas(ss_segs, esc=1.75, margin_r=5.2)
    write_intro_tex_h(out_dir / 'intro_tex.h', ss_atlas, ss_piezas, ss_geom)
    print('StartScreen intro_tex.h piezas:', ss_piezas)

    if args.preview_dir:
        pdir = Path(args.preview_dir)
        pdir.mkdir(parents=True, exist_ok=True)
        render_preview(mm_atlas, mm_piezas, pals, args.preview_menu, pdir / 'preview_mainmenu.png', erase_box=True)
        render_preview(ss_atlas, ss_piezas, pals, '', pdir / 'preview_startscreen.png', erase_box=False)


if __name__ == '__main__':
    main()
