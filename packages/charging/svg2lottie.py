#!/usr/bin/env python3
"""chutney-pot.svg as a Lottie animation, for lv_lottie.
usage: svg2lottie.py <chutney-pot.svg> <out.json> [drain]

The player redraws every frame of the file, so FPS is as low as the wave's
few pixels a frame allow."""
import json
import math
import re
import sys
import xml.etree.ElementTree as ET

LOOP_S = 7.68
FPS = 10
FLAME_FLICKER = 0.12
FLAME_CYCLES = [4, 6, 4, 6]
DRAIN_S = 2.0
NS = "{http://www.w3.org/2000/svg}"


def numbers(s):
    return [float(n) for n in re.findall(r"-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", s)]


def arc_to_cubics(p0, rx, ry, phi, large, sweep, p1):
    """An SVG arc as cubic segments (W3C's endpoint to centre conversion)"""
    x0, y0 = p0
    x1, y1 = p1
    if (x0, y0) == (x1, y1):
        return []
    if rx == 0 or ry == 0:
        return [((x0, y0), (x1, y1), (x1, y1))]
    phi = math.radians(phi)
    cp, sp = math.cos(phi), math.sin(phi)
    dx, dy = (x0 - x1) / 2, (y0 - y1) / 2
    xp, yp = cp * dx + sp * dy, -sp * dx + cp * dy
    rx, ry = abs(rx), abs(ry)
    lam = xp * xp / (rx * rx) + yp * yp / (ry * ry)
    if lam > 1:
        rx, ry = rx * math.sqrt(lam), ry * math.sqrt(lam)
    num = rx * rx * ry * ry - rx * rx * yp * yp - ry * ry * xp * xp
    den = rx * rx * yp * yp + ry * ry * xp * xp
    coef = math.sqrt(max(num / den, 0)) * (-1 if large == sweep else 1)
    cxp, cyp = coef * rx * yp / ry, -coef * ry * xp / rx
    cx = cp * cxp - sp * cyp + (x0 + x1) / 2
    cy = sp * cxp + cp * cyp + (y0 + y1) / 2

    def angle(ux, uy, vx, vy):
        a = math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)
        return a

    t1 = angle(1, 0, (xp - cxp) / rx, (yp - cyp) / ry)
    dt = angle((xp - cxp) / rx, (yp - cyp) / ry, (-xp - cxp) / rx, (-yp - cyp) / ry)
    if not sweep and dt > 0:
        dt -= 2 * math.pi
    elif sweep and dt < 0:
        dt += 2 * math.pi
    n = max(1, math.ceil(abs(dt) / (math.pi / 2)))
    out = []
    for k in range(n):
        a1, a2 = t1 + dt * k / n, t1 + dt * (k + 1) / n
        kappa = 4 / 3 * math.tan((a2 - a1) / 4)

        def pt(a):
            return (cx + rx * math.cos(a) * cp - ry * math.sin(a) * sp, cy + rx * math.cos(a) * sp + ry * math.sin(a) * cp)

        def tangent(a):
            return (-rx * math.sin(a) * cp - ry * math.cos(a) * sp, -rx * math.sin(a) * sp + ry * math.cos(a) * cp)

        s, e = pt(a1), pt(a2)
        ts, te = tangent(a1), tangent(a2)
        out.append(((s[0] + kappa * ts[0], s[1] + kappa * ts[1]), (e[0] - kappa * te[0], e[1] - kappa * te[1]), e))
    return out


def parse_path(d):
    """Subpaths of the path data: (closed, vertices), a vertex being
    (point, in tangent, out tangent), absolute, and the command that led
    to it"""
    tokens = re.findall(r"[MmLlHhVvCcSsAaZz]|-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", d)
    subpaths, verts = [], []
    cur = start = (0.0, 0.0)
    last_ctrl = None
    cmd = None
    closed = False
    i = 0

    def add(point, in_t=(0.0, 0.0), out_t=(0.0, 0.0), via=None):
        verts.append([list(point), list(in_t), list(out_t), via])

    def set_out(t):
        verts[-1][2] = list(t)

    while i < len(tokens):
        if tokens[i].isalpha():
            cmd = tokens[i]
            i += 1
            if cmd in "Zz":
                closed = True
                if verts:
                    subpaths.append((True, verts))
                verts = []
                cur = start
                continue
        rel = cmd.islower()
        c = cmd.upper()

        def num():
            nonlocal i
            v = float(tokens[i])
            i += 1
            return v

        if c == "M":
            x, y = num(), num()
            if rel:
                x, y = cur[0] + x, cur[1] + y
            if verts:
                subpaths.append((False, verts))
            verts = []
            cur = start = (x, y)
            add(cur, via="M")
            cmd = "l" if rel else "L"
            last_ctrl = None
        elif c in "LHV":
            if c == "L":
                x, y = num(), num()
                if rel:
                    x, y = cur[0] + x, cur[1] + y
            elif c == "H":
                x = num()
                x = cur[0] + x if rel else x
                y = cur[1]
            else:
                y = num()
                y = cur[1] + y if rel else y
                x = cur[0]
            cur = (x, y)
            add(cur, via=c)
            last_ctrl = None
        elif c in "CS":
            if c == "C":
                c1 = (num(), num())
                if rel:
                    c1 = (cur[0] + c1[0], cur[1] + c1[1])
            else:
                c1 = (2 * cur[0] - last_ctrl[0], 2 * cur[1] - last_ctrl[1]) if last_ctrl else cur
            c2 = (num(), num())
            p = (num(), num())
            if rel:
                c2 = (cur[0] + c2[0], cur[1] + c2[1])
                p = (cur[0] + p[0], cur[1] + p[1])
            set_out((c1[0] - cur[0], c1[1] - cur[1]))
            add(p, in_t=(c2[0] - p[0], c2[1] - p[1]), via="C")
            last_ctrl = c2
            cur = p
        elif c == "A":
            rx, ry, phi, large, sweep = num(), num(), num(), num(), num()
            p = (num(), num())
            if rel:
                p = (cur[0] + p[0], cur[1] + p[1])
            for c1, c2, e in arc_to_cubics(cur, rx, ry, phi, large != 0, sweep != 0, p):
                set_out((c1[0] - cur[0], c1[1] - cur[1]))
                add(e, in_t=(c2[0] - e[0], c2[1] - e[1]), via="A")
                cur = e
            cur = p
            last_ctrl = None
        else:
            raise ValueError("path command %s" % cmd)
    if verts:
        subpaths.append((False, verts))
    return subpaths


def static(v):
    return {"a": 0, "k": v}


def colour(s):
    s = s.strip()
    if not s.startswith("#") or len(s) != 7:
        raise ValueError("colour %s" % s)
    return [int(s[1:3], 16) / 255, int(s[3:5], 16) / 255, int(s[5:7], 16) / 255, 1]


def shape(verts, closed):
    return {"ty": "sh", "ks": static({"c": closed, "v": [v[0] for v in verts], "i": [v[1] for v in verts], "o": [v[2] for v in verts]})}


def rect(x, y, w, h, rx):
    return {"ty": "rc", "d": 1, "p": static([x + w / 2, y + h / 2]), "s": static([w, h]), "r": static(rx)}


def paint(style):
    items = []
    fill = style.get("fill", "#000000")
    if fill != "none":
        items.append({"ty": "fl", "c": static(colour(fill)), "o": static(100), "r": 1})
    stroke = style.get("stroke", "none")
    if stroke != "none":
        caps = {"butt": 1, "round": 2, "square": 3}
        joins = {"miter": 1, "round": 2, "bevel": 3}
        items.append({"ty": "st", "c": static(colour(stroke)), "o": static(100), "w": static(float(style.get("stroke-width", "1"))),
                      "lc": caps[style.get("stroke-linecap", "butt")], "lj": joins[style.get("stroke-linejoin", "miter")], "ml": 4})
    return items


def transform(pos=None):
    return {"ty": "tr", "p": pos or static([0, 0]), "a": static([0, 0]), "s": static([100, 100]), "r": static(0), "o": static(100)}


def group(shapes, style, pos=None):
    return {"ty": "gr", "it": shapes + paint(style) + [transform(pos)]}


def layer(ind, name, shapes, op, anchor=(0, 0), scale=None, masks=None):
    lay = {"ddd": 0, "ind": ind, "ty": 4, "nm": name, "sr": 1, "ao": 0, "ip": 0, "op": op, "st": 0, "bm": 0,
           "ks": {"o": static(100), "r": static(0), "p": static([anchor[0], anchor[1], 0]), "a": static([anchor[0], anchor[1], 0]),
                  "s": scale or static([100, 100, 100])},
           "shapes": shapes}
    if masks:
        lay["hasMask"] = True
        lay["masksProperties"] = masks
    return lay


def keyframe(t, value, ease=True):
    if ease:
        return {"t": t, "s": value, "o": {"x": [0.42], "y": [0]}, "i": {"x": [0.58], "y": [1]}}
    return {"t": t, "s": value, "o": {"x": [0], "y": [0]}, "i": {"x": [1], "y": [1]}}


def style_of(el, inherited):
    s = dict(inherited)
    for k in ("fill", "stroke", "stroke-width", "stroke-linecap", "stroke-linejoin"):
        if k in el.attrib:
            s[k] = el.attrib[k]
    return s


def shapes_of(el, style, offset):
    """An element's shapes, offset into the composition; groups recurse.
    Lottie draws a group's items last to first, so the file's order is
    reversed."""
    ox, oy = offset
    out = []
    for child in el:
        tag = child.tag.replace(NS, "")
        st = style_of(child, style)
        if tag == "g":
            out.append({"ty": "gr", "it": shapes_of(child, st, offset) + [transform()]})
        elif tag == "rect":
            a = child.attrib
            out.append(group([rect(float(a["x"]) + ox, float(a["y"]) + oy, float(a["width"]), float(a["height"]), float(a.get("rx", 0)))], st))
        elif tag == "path":
            subs = []
            for closed, verts in parse_path(child.attrib["d"]):
                subs.append(shape([[[v[0][0] + ox, v[0][1] + oy], v[1], v[2]] for v in verts], closed))
            out.append(group(subs, st))
        elif tag in ("title", "metadata", "defs"):
            pass
        else:
            raise ValueError("element %s" % tag)
    return out[::-1]


def main():
    src, dst = sys.argv[1:3]
    drain = sys.argv[3:] == ["drain"]
    root = ET.parse(src).getroot()
    vb = numbers(root.attrib["viewBox"])
    offset = (-vb[0], -vb[1])
    ox, oy = offset
    op = round((DRAIN_S if drain else LOOP_S) * FPS)
    by_id = {el.attrib["id"]: el for el in root.iter() if "id" in el.attrib}
    style0 = {}
    layers = []

    # the pot, the burner bar: static, on top
    pot = by_id["pot"]
    layers.append(layer(len(layers) + 1, "pot", shapes_of(pot, style_of(pot, style0), offset), op))
    burner = by_id["burner"]
    burner_style = style_of(burner, style0)
    bar = by_id["burner-bar"]
    if not drain:
        layers.append(layer(len(layers) + 1, "burner-bar", shapes_of(_wrap(bar), burner_style, offset), op))

    # the flames: each about its base (the lowest point of its outline), the
    # scale a whole number of cycles per loop, from rest, the odd ones up first
    flames = [] if drain else [el for el in burner if el.attrib.get("id", "").startswith("flame")]
    for n, flame in enumerate(flames):
        verts = [v for _, vs in parse_path(flame[0].attrib["d"]) for v in vs]
        xs = [v[0][0] for v in verts]
        base = ((min(xs) + max(xs)) / 2 + ox, max(v[0][1] for v in verts) + oy)
        cycles = FLAME_CYCLES[n % len(FLAME_CYCLES)]
        up, down = 100 * (1 + FLAME_FLICKER), 100 * (1 - FLAME_FLICKER)
        first = up if n % 2 == 0 else down
        keys = [keyframe(0, [100, 100, 100])]
        for k in range(2 * cycles):
            t = op * (2 * k + 1) / (4 * cycles)
            keys.append(keyframe(round(t), [100, first if k % 2 == 0 else (down if first == up else up), 100]))
        keys.append({"t": op, "s": [100, 100, 100]})
        layers.append(layer(len(layers) + 1, flame.attrib["id"], shapes_of(flame, style_of(flame, burner_style), offset), op,
                            anchor=base, scale={"a": 1, "k": keys}))

    liquid = by_id["liquid"]
    closed, verts = parse_path(liquid.attrib["d"])[0]
    surface = [verts[0]] + [v for v in verts[1:] if v[3] == "C"]
    body = verts[len(surface):]
    x0, y0 = surface[0][0]
    ex, ey = surface[-1][0]
    width = ex - x0
    # the wave: the surface, then its point reflection about (ex, ey): the
    # segments backwards, each point reversed and turned; at the joins a
    # vertex leaves with the tangent it came in on
    reflected = []
    for v in reversed(surface):
        reflected.append([[2 * ex - v[0][0], 2 * ey - v[0][1]], [-v[2][0], -v[2][1]], [-v[1][0], -v[1][1]], "C"])
    start = [surface[0][0], reflected[-1][1], surface[0][2], "C"]
    join = [surface[-1][0], surface[-1][1], reflected[0][2], "C"]
    period_verts = [start] + surface[1:-1] + [join] + reflected[1:-1]   # one period, open at the far end
    period = 2 * width
    wave = []
    for tile in (-1, 0):
        for v in period_verts:
            wave.append([[v[0][0] + tile * period + ox, v[0][1] + oy], v[1], v[2]])
    wave.append([[x0 + period + ox, y0 + oy], reflected[-1][1], [0, 0]])   # the strip's right end
    top = min(min(v[0][1], v[0][1] + v[1][1], v[0][1] + v[2][1]) for v in wave) - oy - 1
    bottom = max(v[0][1] for v in body) + 1
    wave.append([[x0 + period + ox, bottom + oy], [0, 0], [0, 0]])
    wave.append([[x0 - period + ox, bottom + oy], [0, 0], [0, 0]])
    slide_to = period * DRAIN_S / LOOP_S if drain else period   # the loop's speed either way
    slide = {"a": 1, "k": [keyframe(0, [0, 0], ease=False), {"t": op, "s": [slide_to, 0]}]}
    wave_group = {"ty": "gr", "it": [shape(wave, True)] + paint(style_of(liquid, style0)) + [transform(slide)]}
    if drain:   # the strip sunk until its surface is under the mask's bottom
        drop = {"a": 1, "k": [keyframe(0, [0, 0]), {"t": op, "s": [0, bottom - top]}]}
        wave_group = {"ty": "gr", "it": [wave_group, transform(drop)]}
    mask_verts = [[[x0 + ox, top + oy], [0, 0], [0, 0]], [[ex + ox, top + oy], [0, 0], [0, 0]]] + \
                 [[[v[0][0] + ox, v[0][1] + oy], v[1], v[2]] for v in body]
    mask = {"inv": False, "mode": "a", "o": static(100), "x": static(0), "nm": "interior",
            "pt": static({"c": True, "v": [v[0] for v in mask_verts], "i": [v[1] for v in mask_verts], "o": [v[2] for v in mask_verts]})}
    layers.append(layer(len(layers) + 1, "liquid", [wave_group], op, masks=[mask]))

    # the background, underneath
    background = by_id["background"]
    layers.append(layer(len(layers) + 1, "background", shapes_of(background, style_of(background, style0), offset), op))

    doc = {"v": "5.7.4", "fr": FPS, "ip": 0, "op": op, "w": round(vb[2]), "h": round(vb[3]), "nm": "chutney-drain" if drain else "chutney", "ddd": 0,
           "assets": [], "layers": layers}
    with open(dst, "w") as f:
        json.dump(doc, f, separators=(",", ":"))


def _wrap(el):
    """An element as the only child of a nameless group, for shapes_of"""
    g = ET.Element(NS + "g")
    g.append(el)
    return g


if __name__ == "__main__":
    main()
