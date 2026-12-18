"""Genera el icono de Pachiri (opcion 8C: guiño con el ojo abierto en coral).

Solo usa la biblioteca estandar de Python. Una sola geometria produce:
  - res/pachiri.ico                      icono de Windows (16 a 256 px)
  - res/pachiri.svg                      dibujo para tamaños grandes (web, Linux, README)
  - res/pachiri-pequeno.svg              dibujo para tamaños pequeños
  - res/icons/hicolor/<N>x<N>/apps/pachiri.png y scalable/apps/pachiri.svg (Linux)

En tamaños pequeños el guiño se dibuja mas grande y con el trazo mas grueso,
como hacen los iconos de sistema, para que se lea en la barra de tareas y en
el explorador.

Uso:  python res/make_icon.py
"""
import math
import os
import struct
import zlib

# ---------------------------------------------------------------- geometria
# Lienzo de 256 x 256 unidades.
BG = (0x1A, 0x1A, 0x1A)
BORDER = (0x44, 0x44, 0x44)
FG = (0xEC, 0xEC, 0xEC)
CORAL = (0xFF, 0x6B, 0x4A)

RECT_C = 128.0      # centro del cuadrado
RECT_HALF = 118.0   # de 10 a 246
RECT_R = 36.0       # radio de las esquinas
BORDER_W = 6.0      # borde centrado en el contorno

# Ojo cerrado: curva cuadratica (en unidades del dibujo)
LID = ((56.0, 138.0), (82.0, 110.0), (108.0, 138.0))
LID_W = 12.0
# Ojo abierto
EYE_C = (168.0, 128.0)
EYE_R = 30.0
SHINE_C = (178.0, 117.0)
SHINE_R = 9.0
# Centro del guiño, sobre el que se escala en tamaños pequeños
GLYPH_C = (124.0, 128.0)


def glyph_params(size):
    """(escala del guiño, grosor del parpado) segun el tamaño final en px."""
    if size <= 20:
        return 1.42, 14.0
    if size <= 48:
        return 1.30, 12.0
    if size <= 64:
        return 1.15, 12.0
    return 1.0, 12.0


# ----------------------------------------------------------------- distancias
def sd_round_rect(px, py):
    qx = abs(px - RECT_C) - RECT_HALF + RECT_R
    qy = abs(py - RECT_C) - RECT_HALF + RECT_R
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - RECT_R


def _bezier_points(n=64):
    (x0, y0), (x1, y1), (x2, y2) = LID
    pts = []
    for i in range(n + 1):
        t = i / n
        a, b, c = (1 - t) ** 2, 2 * (1 - t) * t, t * t
        pts.append((a * x0 + b * x1 + c * x2, a * y0 + b * y1 + c * y2))
    return pts


LID_PTS = _bezier_points()
LID_BOX = (min(p[0] for p in LID_PTS), min(p[1] for p in LID_PTS),
           max(p[0] for p in LID_PTS), max(p[1] for p in LID_PTS))


def dist_lid(qx, qy, margin):
    if (qx < LID_BOX[0] - margin or qx > LID_BOX[2] + margin or
            qy < LID_BOX[1] - margin or qy > LID_BOX[3] + margin):
        return 1e9
    best = 1e9
    for (ax, ay), (bx, by) in zip(LID_PTS, LID_PTS[1:]):
        vx, vy = bx - ax, by - ay
        wx, wy = qx - ax, qy - ay
        t = max(0.0, min(1.0, (wx * vx + wy * vy) / (vx * vx + vy * vy)))
        d = math.hypot(qx - (ax + t * vx), qy - (ay + t * vy))
        if d < best:
            best = d
    return best


def clamp01(v):
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)


def mix(c0, c1, t):
    return (c0[0] + (c1[0] - c0[0]) * t, c0[1] + (c1[1] - c0[1]) * t, c0[2] + (c1[2] - c0[2]) * t)


# ------------------------------------------------------------------ dibujo
def render(size):
    """Devuelve una lista de filas RGBA (bytes) del icono a `size` px."""
    scale, lid_w = glyph_params(size)
    ss = 3 if size <= 64 else 2           # submuestras por eje
    unit = 256.0 / size                   # unidades por pixel
    aa = 1.0 / (unit / ss)                # factor para pasar unidades a submuestras
    gx, gy = GLYPH_C
    rows = []
    for y in range(size):
        row = bytearray()
        for x in range(size):
            ra = ga = ba = aa_acc = 0.0
            for sy in range(ss):
                for sx in range(ss):
                    px = (x + (sx + 0.5) / ss) * unit
                    py = (y + (sy + 0.5) / ss) * unit
                    d = sd_round_rect(px, py)
                    alpha = clamp01(0.5 - (d - BORDER_W / 2) * aa)
                    if alpha <= 0.0:
                        continue
                    col = mix(BG, BORDER, clamp01(0.5 + (d + BORDER_W / 2) * aa))
                    # coordenadas del guiño (escalado alrededor de su centro)
                    qx = (px - 128.0) / scale + gx
                    qy = (py - 128.0) / scale + gy
                    margin = lid_w
                    dl = (dist_lid(qx, qy, margin) - lid_w / 2) * scale
                    col = mix(col, FG, clamp01(0.5 - dl * aa))
                    de = (math.hypot(qx - EYE_C[0], qy - EYE_C[1]) - EYE_R) * scale
                    col = mix(col, CORAL, clamp01(0.5 - de * aa))
                    ds = (math.hypot(qx - SHINE_C[0], qy - SHINE_C[1]) - SHINE_R) * scale
                    col = mix(col, BG, clamp01(0.5 - ds * aa))
                    ra += col[0] * alpha
                    ga += col[1] * alpha
                    ba += col[2] * alpha
                    aa_acc += alpha
            n = ss * ss
            a = aa_acc / n
            if a > 0.0:
                row.extend((int(round(ra / aa_acc)), int(round(ga / aa_acc)),
                            int(round(ba / aa_acc)), int(round(a * 255))))
            else:
                row.extend((0, 0, 0, 0))
        rows.append(bytes(row))
    return rows


def png_bytes(size):
    raw = b"".join(b"\x00" + r for r in render(size))

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def write_ico(path, sizes, cache):
    header = struct.pack("<HHH", 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    entries = bytearray()
    blobs = []
    for s in sizes:
        data = cache[s]
        dim = 0 if s >= 256 else s
        entries.extend(struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset))
        offset += len(data)
        blobs.append(data)
    with open(path, "wb") as f:
        f.write(header)
        f.write(entries)
        for b in blobs:
            f.write(b)


def svg_text(size_hint):
    scale, lid_w = glyph_params(size_hint)
    gx, gy = GLYPH_C
    hexc = lambda c: "#%02X%02X%02X" % c
    (x0, y0), (x1, y1), (x2, y2) = LID
    glyph = (f'<path d="M{x0:g} {y0:g} Q{x1:g} {y1:g} {x2:g} {y2:g}" fill="none" stroke="{hexc(FG)}" '
             f'stroke-width="{lid_w:g}" stroke-linecap="round"/>'
             f'<circle cx="{EYE_C[0]:g}" cy="{EYE_C[1]:g}" r="{EYE_R:g}" fill="{hexc(CORAL)}"/>'
             f'<circle cx="{SHINE_C[0]:g}" cy="{SHINE_C[1]:g}" r="{SHINE_R:g}" fill="{hexc(BG)}"/>')
    if scale != 1.0:
        glyph = f'<g transform="translate(128 128) scale({scale:g}) translate({-gx:g} {-gy:g})">{glyph}</g>'
    x = RECT_C - RECT_HALF
    w = RECT_HALF * 2
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">'
            f'<title>Pachiri</title>'
            f'<rect x="{x:g}" y="{x:g}" width="{w:g}" height="{w:g}" rx="{RECT_R:g}" fill="{hexc(BG)}" '
            f'stroke="{hexc(BORDER)}" stroke-width="{BORDER_W:g}"/>{glyph}</svg>\n')


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ico_sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
    linux_sizes = [16, 24, 32, 48, 64, 128, 256, 512]
    cache = {}
    for s in sorted(set(ico_sizes + linux_sizes)):
        cache[s] = png_bytes(s)
        print(f"  {s} px")
    write_ico(os.path.join(here, "pachiri.ico"), ico_sizes, cache)
    with open(os.path.join(here, "pachiri.svg"), "w", encoding="utf-8") as f:
        f.write(svg_text(256))
    with open(os.path.join(here, "pachiri-pequeno.svg"), "w", encoding="utf-8") as f:
        f.write(svg_text(32))
    for s in linux_sizes:
        d = os.path.join(here, "icons", "hicolor", f"{s}x{s}", "apps")
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "pachiri.png"), "wb") as f:
            f.write(cache[s])
    d = os.path.join(here, "icons", "hicolor", "scalable", "apps")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "pachiri.svg"), "w", encoding="utf-8") as f:
        f.write(svg_text(256))
    print("Listo: pachiri.ico, pachiri.svg, pachiri-pequeno.svg e icons/hicolor/")


if __name__ == "__main__":
    main()
