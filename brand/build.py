#!/usr/bin/env python3
"""Draws the Ondra logo and the Ondra Ring typeface.

    pip install fonttools shapely brotli
    python3 brand/build.py

One idea runs through everything: a ring whose stroke grows from thin to heavy,
like strictness from script to app to system. Every round letter is that ring.
Units are font units: 1000 per em, x-height 500.
"""
import math, os
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from shapely.affinity import rotate, scale, translate
from shapely.geometry import LineString, MultiPolygon, Point, Polygon, box
from shapely.geometry.polygon import orient
from shapely.ops import unary_union as union

HERE = os.path.dirname(os.path.abspath(__file__))
DOCS = os.path.join(HERE, "..", "docs")
INK, SUN = "#1d1238", "#ffb81c"
W = 100          # stem width
ASC, X, DESC = 740, 500, -210

def ring(cx=250, cy=250, r=250, flip=1):
    """Thin at the upper left, heavy at the lower right."""
    hole = r * 0.63
    shift = (r - hole) * 0.42 * math.sqrt(0.5) * 1.15
    return Point(cx, cy).buffer(r, 48) - Point(cx - shift * flip, cy + shift).buffer(hole, 48)

def line(*pts, w=W, cap="flat"):
    return LineString(pts).buffer(w / 2, cap_style=cap, join_style="mitre", mitre_limit=8)

def arc(cx, cy, rx, ry, a, b, w=W):
    n = 48
    pts = [(cx + rx * math.cos(math.radians(a + (b - a) * i / n)),
            cy + ry * math.sin(math.radians(a + (b - a) * i / n))) for i in range(n + 1)]
    return LineString(pts).buffer(w / 2, cap_style="flat", join_style="round", quad_segs=16)

def stem(x, y0, y1, w=W):
    return box(x, y0, x + w, y1)

def wedge(cx, cy, a, b, r=900):
    return Polygon([(cx, cy)] + [(cx + r * math.cos(math.radians(a + (b - a) * i / 8)),
                                  cy + r * math.sin(math.radians(a + (b - a) * i / 8))) for i in range(9)])

def dot(x, y, r=68):
    return Point(x, y).buffer(r, 24)

def clip(shape, y0, y1):
    return shape & box(-500, y0, 2000, y1)

O = ring()
ARCH = O & box(-10, 250, 510, 510)                     # top half of the ring
CUP = rotate(ARCH, 180, origin=(250, 250))             # the same half, turned over
FOOT = 500 - ARCH.intersection(box(250, 250, 500, 252)).bounds[0]  # arch width where it lands
n_ = union([stem(0, 0, 500), ARCH, stem(500 - FOOT, 0, 251, FOOT)])
m_arch = union([ring(215, 285, 215) & box(-10, 285, 440, 510)])
MF = 430 - m_arch.intersection(box(215, 285, 430, 287)).bounds[0]
m_leg = union([m_arch, stem(430 - MF, 0, 286, MF)])

HOLE = Polygon(ring(235, 235, 235).interiors[0])
TAIL = (line((72, 330), (300, 720)) & box(0, 235, 500, 700)) - HOLE

G = {
    "a": union([O, stem(500 - W, 0, 500)]),
    "b": union([O, stem(0, 0, ASC)]),
    "c": O - wedge(250, 250, -42, 42),
    "d": union([O, stem(500 - W, 0, ASC)]),
    "e": union([O - wedge(250, 214, -38, 0), box(60, 214, 470, 294) & Point(250, 250).buffer(249)]),
    "f": union([stem(70, 0, 560), arc(250, 560, 130, 130, 180, 90), box(250, 640, 330, 740), box(0, 400, 300, 490)]),
    "g": union([O, stem(500 - W, -10, 500), clip(translate(rotate(O, 0), 0, DESC), DESC - 5, -10) & box(40, -500, 510, 500)]),
    "h": union([n_, stem(0, 0, ASC)]),
    "i": union([stem(18, 0, 500), dot(68, 660)]),
    "j": union([stem(118, -80, 500), dot(168, 660), arc(38, -80, 130, 80, 0, -90), box(-20, -210, 40, -110)]),
    "k": union([stem(0, 0, ASC), clip(line((40, 190), (430, 580)), 0, 500), clip(line((190, 330), (470, -60)), 0, 500)]),
    "l": stem(0, 0, ASC),
    "m": union([stem(0, 0, 500), m_leg, translate(m_leg, 430 - MF, 0)]),
    "n": n_,
    "o": O,
    "p": union([O, stem(0, DESC, 500)]),
    "q": union([O, stem(500 - W, DESC, 500)]),
    "r": union([stem(0, 0, 500), O & box(-10, 330, 385, 510) & (wedge(250, 250, 50, 180))]),
    "s": union([arc(180, 362, 118, 92, 32, 270), arc(180, 138, 138, 92, 90, -148), ]),
    "t": union([stem(70, 150, 660), arc(220, 150, 100, 100, 180, 270), box(219, 0, 310, 100), box(0, 400, 310, 490)]),
    "u": union([stem(500 - W, 0, 500), CUP, stem(0, 249, 500, FOOT)]),
    "v": clip(line((40, 540), (235, 20), (430, 540)), 0, 500),
    "w": clip(line((40, 540), (200, 40), (355, 500), (510, 40), (670, 540)), 0, 500),
    "x": clip(union([line((30, 540), (420, -40)), line((420, 540), (30, -40))]), 0, 500),
    "y": union([clip(line((40, 540), (240, 30)), 0, 500) - Polygon([(262, 0), (600, 0), (600, 300)]), clip(line((470, 540), (180, -230)), DESC, 500)]),
    "z": union([box(10, 410, 410, 500), box(10, 0, 410, 90), clip(line((40, 40), (370, 460), w=108), 0, 500) & box(10, 0, 410, 500)]),
    "0": scale(ring(250, 250, 250), 1.0, 1.4, origin=(250, 0)),
    "1": union([stem(150, 0, 700), clip(line((200, 650), (10, 520)), 0, 700)]),
    "2": union([arc(225, 490, 160, 160, 165, -38), line((375, 420), (55, 55)), box(10, 0, 420, 95)]),
    "3": union([arc(215, 520, 145, 132, 150, -90), arc(215, 212, 172, 164, 90, -150)]),
    "4": union([stem(300, 0, 700), box(0, 140, 480, 235), clip(line((345, 720), (35, 170)), 140, 700)]),
    "5": union([box(50, 605, 410, 700), stem(50, 340, 700, 95), arc(205, 232, 185, 184, 128, -150)]),
    "6": union([ring(235, 235, 235), TAIL]),
    "7": union([box(0, 605, 430, 700), clip(line((390, 720), (130, -40), w=104), 0, 700) ]),
    "8": union([ring(235, 215, 215), ring(235, 530, 170)]),
    "9": rotate(union([ring(235, 235, 235), TAIL]), 180, origin=(235, 350)),
    ".": dot(68, 68), ",": union([dot(68, 68), line((95, 60), (40, -90), w=62)]),
    ":": union([dot(68, 68), dot(68, 400)]), "-": box(0, 210, 280, 300), "'": stem(0, 520, 740, 86),
    "!": union([dot(68, 68), stem(18, 210, 740)]),
    "?": union([dot(190, 68), arc(190, 560, 140, 130, 165, -70), stem(145, 200, 445, 92)]),
    "/": clip(line((20, -120), (330, 820), w=88), -60, 740),
    "+": union([box(0, 205, 400, 295), stem(155, 50, 450, 90)]),
    "=": union([box(0, 120, 380, 205), box(0, 295, 380, 380)]),
    "(": arc(260, 270, 215, 480, 118, 242, 88), ")": arc(-20, 270, 215, 480, 62, -62, 88),
}
ROUND_L, ROUND_R = set("acdegoqs069"), set("bceops0368")
OPEN = set("vwxykrftz7/")

def polys(shape):
    shape = shape.buffer(1.2).buffer(-1.2).simplify(0.15)
    parts = shape.geoms if isinstance(shape, MultiPolygon) else [shape]
    return [orient(p, -1) for p in parts if p.area > 60]

def bearings(ch):
    left = 26 if ch in ROUND_L else 14 if ch in OPEN else 46
    right = 26 if ch in ROUND_R else 14 if ch in OPEN else 46
    return left, right

def placed(ch):
    """The glyph moved to its left bearing, and its advance width."""
    x0, _, x1, _ = G[ch].bounds
    left, right = bearings(ch)
    return translate(G[ch], left - x0, 0), round(x1 - x0 + left + right)

def build_font():
    names = {ch: "g%04X" % ord(ch) for ch in G}
    order = [".notdef", "space"] + list(names.values())
    pen = TTGlyphPen(None)
    glyphs, metrics = {}, {}
    glyphs[".notdef"] = glyphs["space"] = pen.glyph()
    metrics[".notdef"] = metrics["space"] = (230, 0)
    for ch, name in names.items():
        shape, adv = placed(ch)
        pen = TTGlyphPen(None)
        for p in polys(shape):
            for loop in [p.exterior, *p.interiors]:
                pts = [(round(x), round(y)) for x, y in loop.coords[:-1]]
                pen.moveTo(pts[0])
                for pt in pts[1:]:
                    pen.lineTo(pt)
                pen.closePath()
        glyphs[name] = pen.glyph()
        metrics[name] = (adv, bearings(ch)[0])
    cmap = {32: "space"}
    for ch, name in names.items():
        cmap[ord(ch)] = name
        if ch.isalpha():
            cmap[ord(ch.upper())] = name  # one case, like one language
    cmap[0x2019] = names["'"]
    cmap[0x2013] = cmap[0x2014] = names["-"]
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)
    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=820, descent=-240)
    fb.setupNameTable({"familyName": "Ondra Ring", "styleName": "Regular"})
    fb.setupOS2(sTypoAscender=820, sTypoDescender=-240, usWinAscent=820, usWinDescent=240, sxHeight=500, sCapHeight=500)
    fb.setupPost()
    fb.font["head"].created = fb.font["head"].modified = 3850000000  # same bytes every build
    fb.font.recalcTimestamp = False
    fb.save(os.path.join(HERE, "OndraRing.ttf"))
    fb.font.flavor = "woff2"
    fb.font.save(os.path.join(DOCS, "OndraRing.woff2"))

def path(shape, s=1.0, dx=0.0, dy=0.0):
    out = []
    for p in polys(shape):
        for loop in [p.exterior, *p.interiors]:
            pts = [f"{x * s + dx:.1f} {dy - y * s:.1f}" for x, y in loop.coords[:-1]]
            out.append("M" + "L".join(pts) + "Z")
    return "".join(out)

def mark(cx, cy, r):
    """The ring as exact circles, matching ring() above."""
    hole = r * 0.63
    d = (r - hole) * 0.42 * math.sqrt(0.5) * 1.15
    circle = lambda x, y, q: f"M{x - q:.2f} {y:.2f}a{q:.2f} {q:.2f} 0 1 0 {2 * q:.2f} 0a{q:.2f} {q:.2f} 0 1 0 {-2 * q:.2f} 0Z"
    return circle(cx, cy, r) + circle(cx - d, cy - d, hole)

def word(text, s, dx, dy):
    out, x = "", dx
    for ch in text:
        shape, adv = placed(ch)
        out += path(shape, s, x, dy)
        x += adv * s
    return out, x

def svg(name, w, h, body, title, folder=HERE):
    with open(os.path.join(folder, name), "w") as f:
        f.write(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w:g} {h:g}" role="img" aria-label="{title}">{body}</svg>\n')

def build_logo():
    m = mark(50, 50, 46)
    svg("mark.svg", 100, 100, f'<path fill="{INK}" fill-rule="evenodd" d="{m}"/>', "Ondra")
    tile = f'<rect width="100" height="100" rx="22" fill="{SUN}"/><path fill="{INK}" fill-rule="evenodd" d="{mark(50, 50, 31)}"/>'
    svg("icon.svg", 100, 100, tile, "Ondra")
    svg("icon.svg", 100, 100, tile, "Ondra", DOCS)
    for name, color in (("logo.svg", INK), ("logo-dark.svg", SUN)):
        d, end = word("ondra", 0.16, 0, 122)
        svg(name, math.ceil(end), 126, f'<path fill="{color}" fill-rule="evenodd" d="{d}"/>', "Ondra")

if __name__ == "__main__":
    build_font()
    build_logo()
    print(f"{len(G)} glyphs drawn")
