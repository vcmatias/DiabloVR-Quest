#!/usr/bin/env python3
"""Kit 3D das masmorras do Diablo para o diorama (Quest VR), modelado no Blender (bpy).

Cada peca do jogo (megatile, 2x2 ladrilhos) aponta para uma forma. As formas nao
levam arte: o jogo pinta tudo com os ladrilhos do DIABDAT.MPQ ao carregar o nivel
(Source/engine/render/town_bake.cpp).

Coordenadas: X, Y em ladrilhos dentro da peca (0..2), H em pixels de tela.
Uso: dungeon_kit.py PASTA_TILESETS SAIDA.inc [SAIDA.blend]
     PASTA_TILESETS tem l1.amp..l4.amp e l1.til..l4.til (so para saber as pecas).
"""
import sys, math, struct
import bpy, bmesh
import numpy as np

WALL, ROOF, FRAME, OPENING, OTHER = 0, 1, 2, 3, 4
PY, PX, DONOR, WALLFIRST, NEAR, CENTRE, GHOST, SLIDE = 1, 2, 4, 8, 16, 32, 64, 128
HS = 39.19

# ---------------------------------------------------------------- geometria
def tris_of(bm, smooth=False):
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    T = np.array([[list(v.co) for v in f.verts] for f in bm.faces], float).reshape(-1, 3, 3)
    bm.free()
    return T

def drop_ground(T):
    """Sem faces apoiadas no chao (nunca aparecem)."""
    return T[~(np.abs(T[..., 2]) < 0.01).all(1)]

def box(x0, x1, y0, y1, z0, z1):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1)
    for v in bm.verts:
        v.co = ((x0 + x1) / 2 + v.co.x * (x1 - x0), (y0 + y1) / 2 + v.co.y * (y1 - y0), (z0 + z1) / 2 + v.co.z * (z1 - z0))
    return drop_ground(tris_of(bm))

def loft(rings, cap0=True, cap1=True):
    bm = bmesh.new()
    R = [[bm.verts.new(p) for p in r] for r in rings]
    n = len(R[0])
    for a, b in zip(R, R[1:]):
        for i in range(n):
            bm.faces.new((a[i], a[(i + 1) % n], b[(i + 1) % n], b[i]))
    if cap0: bm.faces.new(R[0][::-1])
    if cap1: bm.faces.new(R[-1])
    return drop_ground(tris_of(bm))

def top_face(h): return Part(np.array([[[0, 0, h], [2, 0, h], [2, 2, h]], [[0, 0, h], [2, 2, h], [0, 2, h]]], float), OTHER)
def sq(cx, cy, a, h): return [(cx - a, cy - a, h), (cx + a, cy - a, h), (cx + a, cy + a, h), (cx - a, cy + a, h)]
def circ(cx, cy, r, h, n=12): return [(cx + r * math.cos(2 * math.pi * (i + .5) / n), cy + r * math.sin(2 * math.pi * (i + .5) / n), h) for i in range(n)]
def lathe(cx, cy, prof, n=12): return loft([circ(cx, cy, r, h, n) for r, h in prof])

def profile(pts, x0, x1):
    """Poligono (Y, H) com espessura em X."""
    bm = bmesh.new()
    f = bm.faces.new([bm.verts.new((x0, y, h)) for y, h in pts])
    r = bmesh.ops.extrude_face_region(bm, geom=[f])
    bmesh.ops.translate(bm, vec=(x1 - x0, 0, 0), verts=[v for v in r['geom'] if isinstance(v, bmesh.types.BMVert)])
    return drop_ground(tris_of(bm))

def tube(pts, radii, n=6):
    """Tubo por pontos (X, Y, H px), raio em ladrilhos."""
    P = np.array(pts, float); P[:, 2] /= HS
    if np.isscalar(radii): radii = [radii] * len(P)
    rings = []
    prev = None
    for i in range(len(P)):
        d = P[min(i + 1, len(P) - 1)] - P[max(i - 1, 0)]
        d /= np.linalg.norm(d)
        ref = prev if prev is not None else (np.array([0, 0, 1.]) if abs(d[2]) < .9 else np.array([1., 0, 0]))
        u = ref - d * (ref @ d); u /= np.linalg.norm(u); prev = u
        w = np.cross(d, u)
        ring = []
        for k in range(n):
            a = 2 * math.pi * k / n
            q = P[i] + (u * math.cos(a) + w * math.sin(a)) * radii[i]
            ring.append((q[0], q[1], max(0.0, q[2] * HS)))
        rings.append(ring)
    return loft(rings)

def scr(points, s):
    """Pontos de tela (coluna, altura na folha) no plano X + Y = s, de frente para a camera."""
    return [((s + c / 32) / 2, (s - c / 32) / 2, r + 16 * s) for c, r in points]

def swap(T):
    """Espelha X <-> Y (parede NW vira NE)."""
    return T[..., [1, 0, 2]][:, ::-1].copy()

# ---------------------------------------------------------------- partes
class Part:
    __slots__ = ('T', 'cls', 'flags', 'group', 'open')
    def __init__(s, T, cls, flags=0, group=0, open_=None):
        s.T, s.cls, s.flags, s.group, s.open = T, cls, flags, group, open_

def swapped(parts):
    out = []
    for p in parts:
        fl = (p.flags & ~3) | (PX if p.flags & PY else 0) | (PY if p.flags & PX else 0)
        out.append(Part(swap(p.T), p.cls, fl, 2 if p.group == 1 else p.group, None if p.open is None else swap(p.open)))
    return out

def hinge(T, hx, hy, angle):
    """Folha girada em torno da dobradica vertical (hx, hy)."""
    c, s = math.cos(angle), math.sin(angle)
    Q = T.copy(); x, y = T[..., 0] - hx, T[..., 1] - hy
    Q[..., 0] = hx + c * x - s * y; Q[..., 1] = hy + s * x + c * y
    return Q

# -------- catedral (L1)
H1 = 90
def arch_pts(top=H1, spring=49, apex=74, n=10):
    P = [(.5, top), (.5, spring), (.75, spring)]
    P += [(1.5 - .75 * math.cos(math.pi * i / n), spring + (apex - spring) * math.sin(math.pi * i / n)) for i in range(1, n)]
    return P + [(2.25, spring), (2.5, spring), (2.5, top)]

def door_gap(y0, y1, h, shoulder, w0=.5, w1=2.5, top=80):
    m = (y0 + y1) / 2
    P = [(w0, 0), (y0, 0), (y0, shoulder)]
    P += [(m - (y1 - y0) / 2 * math.cos(math.pi * i / 6), shoulder + (h - shoulder) * math.sin(math.pi * i / 6)) for i in range(1, 6)]
    return P + [(y1, shoulder), (y1, 0), (w1, 0), (w1, top), (w0, top)]

def leaf1():
    y0, y1 = .76, 1.72; m = (y0 + y1) / 2
    P = [(y0, 0), (y1, 0), (y1, 50)] + [(m + (y1 - y0) / 2 * math.cos(math.pi * i / 6), 50 + 20 * math.sin(math.pi * i / 6)) for i in range(1, 6)] + [(y0, 50)]
    T = profile(P, .27, .33)
    return Part(T, OPENING, 0, 1, hinge(T, .30, .76, math.pi / 2))

def wall1(fill):
    if fill == 'plain':
        return [Part(box(.29, .71, .5, 2.5, 0, H1), WALL, PY), Part(box(.24, .77, .5, 2.5, 0, 6), WALL, PY), Part(box(.27, .74, .5, 2.5, 38, 44), WALL, PY)]
    if fill == 'low':
        return [Part(box(.29, .71, .5, 2.5, 0, 54), WALL, PY)]
    if fill == 'broken':
        P = [(.5, 0), (2.5, 0), (2.5, H1), (1.9, H1), (1.86, 70), (1.7, 52), (1.62, 30), (1.45, 14), (1.1, 10), (.95, 26), (.8, 32), (.74, 60), (.66, H1), (.5, H1)]
        return [Part(profile(P, .29, .71), WALL, PY)]
    P = [Part(profile(arch_pts(), .28, .72), WALL, PY | (WALLFIRST if fill == 'open' else 0))]
    if fill == 'blind': P.append(Part(box(.46, .53, .5, 2.5, 0, 80), WALL, PY))
    if fill == 'door': P += [Part(profile(door_gap(.76, 1.72, 70, 50), .28, .36), WALL, PY), leaf1()]
    if fill == 'grate':
        for i in range(8):
            y = .72 + i * .223
            P.append(Part(box(.485, .515, y - .02, y + .02, 0, 49 + 25 * math.sqrt(max(0, 1 - ((y - 1.5) / .8) ** 2))), FRAME, 0))
        for h in (12, 30, 48): P.append(Part(box(.48, .52, .6, 2.4, h - 1.2, h + 1.2), FRAME, 0))
    return P

def column1(cap=False, top=H1):
    if top < H1:
        return [Part(box(.235, .765, .235, .765, 0, 8), FRAME, 0), Part(lathe(.5, .5, [(.2, 8), (.2, top - 14)], 10), FRAME, 0),
                Part(loft([sq(.5, .5, .24, top - 14), sq(.5, .5, .3, top - 8), sq(.5, .5, .3, top - .4)]), WALL, 0)]
    P = [Part(box(.235, .765, .235, .765, 0, 8), FRAME, DONOR), Part(lathe(.5, .5, [(.2, 8), (.2, 43)], 10), FRAME, DONOR), Part(box(.225, .775, .225, .775, 43, 49), WALL, DONOR)]
    if cap: P.append(Part(loft([sq(.5, .5, .25, 49), sq(.5, .5, .27, 58), sq(.5, .5, .34, 72), sq(.5, .5, .46, 83), sq(.5, .5, .6, H1)]), WALL, 0))
    else: P.append(Part(box(.285, .715, .285, .715, 49, H1 - .4), WALL, DONOR))
    return P

# Escada que sobe (conjunto 66 6 / 63 64 65 / 13 67 68): a forma inteira fica na peca 64;
# o jogo a pinta com a arte do conjunto todo (kSets em dungeon_kit.cpp).
def flight(steps, oy, ox):
    """Lance reto entre os parapeitos, do patamar (34 px) ao topo do muro. Y do conjunto menos oy."""
    return [Part(box(2.71 - ox, 4.29 - ox, 2.63 - .156 * (i + 1) - oy, 2.63 - .156 * i - oy, 0, 34 + (i + 1) * (H1 - .2 - 34) / 11), OTHER, SLIDE | PX) for i in steps]
def round_steps():
    """Seis degraus redondos em volta de (3.5, 2.7) do conjunto = (1.5, .7) na peca 64."""
    P = []
    for i in range(6):
        r, a0 = 1.69 - i * .158, math.asin(.2 / (1.69 - i * .158)); n = 18
        ring = [(1.5 + r * math.cos(t), .7 + r * math.sin(t)) for t in (-a0 + (math.pi + 2 * a0) * j / n for j in range(n + 1))]
        P.append(Part(loft([[(x, y, h) for x, y in ring] for h in (i * 34 / 6 - (i > 0) * .5, (i + 1) * 34 / 6)], cap0=False), OTHER, SLIDE))
    return P

PLAIN_V = {79, 82, 83, 84, 89, 90, 93, 94, 155, 160, 161, 165, 188}
PLAIN_H = {80, 82, 85, 88, 91, 92, 95, 96, 156, 157, 158, 159, 164, 187}
def l1(k, a):
    if k in (71, 72): return None
    if k == 131: return [Part(box(.12, .86, .04, 1.82, 0, 32), WALL), Part(box(.08, .9, 0, 1.86, 32, 38), ROOF)]
    if k == 128: return [Part(loft([sq(.45, .45, .12, 0), sq(.45, .45, .03, 8)]), FRAME), Part(lathe(.45, .45, [(.025, 8), (.025, 50)], 6), FRAME), Part(lathe(.45, .45, [(.05, 50), (.2, 54), (.26, 62)], 10), FRAME)]
    if k == 57: return wall1('low') + swapped(wall1('low')) + column1(top=54)
    if k in (58, 59, 60): return (wall1('low') if k == 58 else []) + column1(top=54)
    if k == 66:
        P = wall1('plain') + swapped(wall1('plain')) + [Part(box(.285, .715, .285, .715, 0, H1 - .4), WALL)]
        return P + [Part(q.T, q.cls, GHOST) for q in flight(range(11), 0, 2)]
    if k == 64:
        # As paredes vizinhas entram so como sombra na pintura (GHOST): o que elas tapam na arte nao vira degrau.
        ghost = lambda ps, x, y: [Part(q.T + [x, y, 0], q.cls, q.flags | GHOST) for q in ps]
        return round_steps() + flight(range(11), 2, 2) + [Part(box(.7, 2.3, .4, .72, 0, 34), OTHER), Part(box(.7, 2.3, -1.4, .63 - 11 * .156, 0, H1 - .2), OTHER)] + ghost(l1(6, 0x5), 2, -2) + ghost(l1(65, 0x6), 2, 0) + ghost(l1(63, 0x3), -2, 0) + ghost(wall1('plain'), 0, -2)
    t = a & 15
    if not t and not a & 0x4000: return None
    V, H = t in (2, 4, 5), t in (3, 4, 6)
    P = []
    def fill(plain, broken, door, arch, grate):
        if k in broken: return 'broken'
        if k in plain: return 'plain'
        return 'door' if a & door else 'open' if a & arch or k in (193, 194, 197, 198) else 'grate' if a & grate else 'blind'
    if V: P += wall1(fill(PLAIN_V, {127}, 0x100 if k < 191 else 0, 0x400, 0x1000))
    if H: P += swapped(wall1(fill(PLAIN_H, {119, 206}, 0x200 if k < 191 else 0, 0x800, 0x2000)))
    if a & 0x4000:   # terra macica atras das paredes
        for_solid = lambda ps: [Part(q.T, q.cls, q.flags | WALLFIRST) for q in ps]
        if t: P = (for_solid(wall1('plain')[:1]) if V else []) + (swapped(for_solid(wall1('plain')[:1])) if H else []) + [Part(box(.285, .715, .285, .715, 0, H1 - .4), WALL)]
        return P + [top_face(64)]
    if not ((k in PLAIN_V or not V) and (k in PLAIN_H or not H) and (V or H)) or k in (84, 85): P += column1(cap=t == 1)
    elif V and H: P.append(Part(box(.285, .715, .285, .715, 0, H1 - .4), WALL))
    return P

# -------- catacumbas (L2)
H2 = 94
def leaf2():
    T = box(.2, .27, .8, 1.55, 0, 62)
    return Part(T, OPENING, 0, 1, hinge(T, .235, .8, math.pi / 2))
def wall2(fill):
    if fill == 'plain':
        return [Part(box(.22, .78, .5, 2.5, 0, H2), WALL, PY), Part(box(.16, .84, .5, 2.5, 0, 5), WALL, PY)]
    if fill == 'open': return [Part(box(.22, .78, .5, 2.5, 70, H2), WALL, PY | WALLFIRST)]
    P = [(.5, 0), (.8, 0), (.8, 64), (1.55, 64), (1.55, 0), (2.5, 0), (2.5, H2), (.5, H2)]
    return [Part(profile(P, .22, .78), WALL, PY | WALLFIRST)] + ([leaf2()] if fill == 'door' else [])
def column2(): return [Part(lathe(.5, .5, [(.72, 0), (.72, 14), (.62, 22), (.6, 30), (.6, 80), (.66, 84), (.66, H2 + .3)], 14), WALL, DONOR)]
def spiral():
    """Escada em caracol em volta da coluna (.5, .5): comeca na frente (+Y) e sobe pela esquerda ate as costas."""
    P = []
    for i in range(10):
        a = [math.radians(84 + 15 * (i + j / 2)) for j in range(3)]
        ring = [(.5 + r * math.cos(t), .5 + r * math.sin(t)) for r, t in [(.5, a[0]), (1.5, a[0]), (1.5, a[1]), (1.5, a[2]), (.5, a[2])]]
        P.append(Part(loft([[(x, y, h) for x, y in ring] for h in (0, 7 * (i + 1))], cap0=False), OTHER))
    return P
def l2(k, a):
    if k == 78: return column2()
    if k in (77, 160): return column2() + spiral()
    if k == 95: return [Part(tube([(1.16, .9, 0), (1.16, .9, 57)], .05), FRAME, NEAR), Part(tube([(1.16, .9, 55), (.32, 1.9, 27)], .06), FRAME, NEAR), Part(tube([(.32, 1.9, 27), (.05, 1.9, 0)], .05), FRAME, NEAR),
                        Part(tube([(1.16, .9, 30), (1.2, 1.4, 0)], .05), FRAME, NEAR), Part(tube([(1.16, .9, 30), (1.6, .9, 0)], .05), FRAME, NEAR)]
    if k == 99: return None
    if k == 102: return [Part(lathe(.45, .45, [(.62, 0), (.62, 8), (.5, 8.5), (.48, 1)], 14), WALL)]
    if k == 104: return [Part(box(.04, .74, .04, .74, 0, 14), WALL), Part(box(.09, .69, .09, .69, 14, 60), WALL)]
    if k == 101:
        return [Part(box(.57, .69, .93, 1.05, 0, 84), FRAME, NEAR), Part(box(.57, .69, .93, 2.4, 78, 85), FRAME, NEAR), Part(box(.2, 1.1, .95, 1.04, 0, 7), FRAME, NEAR), Part(box(.58, .68, .5, 1.4, 0, 7), FRAME, NEAR),
                Part(tube([(.63, 1.4, 80), (.63, 1.02, 58)], .04), FRAME, NEAR)]
    t = a & 15
    if a & 0x4000:
        P = [top_face(86)]
        if t in (2, 4, 5): P += wall2('plain')[:1]
        if t in (3, 4, 6): P += swapped(wall2('plain')[:1])
        if t in (4, 5, 6, 7): P += column2()
        return P
    if not t: return None
    V, H = t in (2, 4, 5), t in (3, 4, 6)
    solid = k in (150, 151, 154, 155)
    P = []
    if V: P += wall2('plain' if solid else 'gap' if a & 0x100 and k >= 150 else 'door' if a & 0x100 else 'open' if a & 0x400 else 'plain')
    if H: P += swapped(wall2('plain' if solid else 'gap' if a & 0x200 and k >= 150 else 'door' if a & 0x200 else 'open' if a & 0x800 else 'plain'))
    if t in (4, 5, 6, 7): P += column2()
    elif t == 4: P += column2()
    return P

# -------- cavernas (L3)
CAVE = [(0, 88), (.17, 87), (.23, 72), (.31, 55), (.47, 37), (.62, 22), (.94, 10), (1.4, 2.5), (1.6, 0)]
CD = [d for d, _ in CAVE]
def cf(d): return float(np.interp(d, CD, [h for _, h in CAVE]))
def height_grid(xs, ys, f):
    bm = bmesh.new()
    V = [[bm.verts.new((x, y, f(x, y))) for y in ys] for x in xs]
    for i in range(len(xs) - 1):
        for j in range(len(ys) - 1):
            q = [V[i][j], V[i + 1][j], V[i + 1][j + 1], V[i][j + 1]]
            if max(v.co.z for v in q) > .5: bm.faces.new(q)
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    T = np.array([[list(v.co) for v in f.verts] for f in bm.faces], float); bm.free()
    N = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]); T[N[:, 2] < 0] = T[N[:, 2] < 0][:, ::-1]
    return T
def rock(corners):
    """corners: subconjunto de N (0,0), E (2,0), S (2,2), W (0,2) com rocha."""
    C = set(corners)
    if len(C) == 4: return [Part(np.array([[[0, 0, 88], [2, 0, 88], [2, 2, 88]], [[0, 0, 88], [2, 2, 88], [0, 2, 88]]], float), ROOF)]
    lo = CD; hi = [2 - d for d in reversed(CD)]
    if len(C) == 1:
        cx, cy, a0 = {'N': (0, 0, 0), 'E': (2, 0, 90), 'S': (2, 2, 180), 'W': (0, 2, 270)}[next(iter(C))]
        T = []; n = 6
        for i in range(n):
            for (d0, h0), (d1, h1) in zip(CAVE, CAVE[1:]):
                a, b = (math.radians(a0 + 90 * q / n) for q in (i, i + 1))
                p = lambda d, h, an: (cx + d * math.cos(an), cy + d * math.sin(an), h)
                T.append([p(d0, h0, a), p(d1, h1, a), p(d1, h1, b)])
                if d0 > 0: T.append([p(d0, h0, a), p(d1, h1, b), p(d0, h0, b)])
        return [Part(np.array(T, float), WALL, 0 if C == {'N'} else NEAR if C != {'S'} else CENTRE | WALLFIRST)]
    E = [e for e in ('NW', 'NE', 'ES', 'WS') if set(e) <= C]   # lados com rocha: X=0, Y=0, X=2, Y=2
    dist = {'NW': lambda x, y: x, 'NE': lambda x, y: y, 'ES': lambda x, y: 2 - x, 'WS': lambda x, y: 2 - y}
    if not E:  # cantos opostos
        return sum((rock(c) for c in C), [])
    f = lambda x, y: max(cf(dist[e](x, y)) for e in E)
    xs = lo if 'NW' in E else hi if 'ES' in E else [0, 1, 2]
    ys = lo if 'NE' in E else hi if 'WS' in E else [0, 1, 2]
    if len(E) == 2:
        xs = sorted(set(list(xs) + [0, 2])); ys = sorted(set(list(ys) + [0, 2]))
    elif len(xs) > 3: xs = sorted(set(xs + ([0, 2])))
    elif len(ys) > 3: ys = sorted(set(ys + ([0, 2])))
    T = height_grid(xs, ys, f); N = normals(T); back = (N[:, 0] < -.02) | (N[:, 1] < -.02)
    return [Part(T[m], WALL, fl) for m, fl in ((~back, CENTRE), (back, CENTRE | WALLFIRST)) if m.any()]
SET = {2: 'NW', 3: 'NE', 4: 'NEW', 7: 'N', 8: 'NWS', 9: 'NES', 10: 'WS', 11: 'ES', 12: 'WES'}
def cone(c, r, top, rad, s=None):
    """Estalagmite: base na coluna c, linha r da folha (negativa), ponta em 'top' (altura px)."""
    X, Y = (-r / 16 + c / 32) / 2, (-r / 16 - c / 32) / 2
    return Part(lathe(X, Y, [(rad, 0), (rad * .55, top * .2), (rad * .3, top * .5), (.02, top)], 7), WALL, NEAR)
def table(cx=1.0, cy=1.0, legs=((-26, -26), (-6, -34), (24, -28)), r=1.05):
    P = [Part(lathe(cx, cy, [(r * .35, 66), (r * .8, 76), (r, 82), (r, 88)], 14), ROOF, NEAR)]
    for c, w in legs:
        X, Y = (-w / 16 + c / 32) / 2, (-w / 16 - c / 32) / 2
        P.append(Part(lathe(X, Y, [(.34, 0), (.16, 18), (.09, 36), (.12, 54), (.26, 74)], 7), WALL, NEAR))
    return P
def fence(gate=False, x1=2.04):
    """Cerca ao longo de X em Y = 1.6."""
    P = [Part(box(.25, .37, 1.54, 1.66, 0, 84), FRAME, NEAR), Part(box(1.09, 1.21, 1.54, 1.66, 0, 83), FRAME, NEAR)]
    seg = [(0, .34), (1.12, x1)] if gate else [(0, x1)]
    for a, b in seg:
        for h in (33, 73): P.append(Part(box(a, b, 1.62, 1.7, h - 4, h + 4), FRAME, NEAR))
    if gate:
        L = [box(.38, .48, 1.55, 1.62, 4, 74), box(1.0, 1.08, 1.55, 1.62, 4, 74)] + [box(.38, 1.08, 1.55, 1.62, h - 3, h + 3) for h in (8, 28, 48, 70)]
        T = np.concatenate(L)
        P.append(Part(T, FRAME, 0, 1, hinge(T, .38, 1.585, -math.pi / 2)))
    return P
def corner_post(): return [Part(box(1.54, 1.66, 1.54, 1.66, 0, 84), FRAME, NEAR), Part(box(1.3, 1.9, 1.62, 1.7, 29, 37), FRAME, NEAR), Part(box(1.62, 1.7, 1.3, 1.9, 29, 37), FRAME, NEAR), Part(box(1.3, 1.9, 1.62, 1.7, 68, 76), FRAME, NEAR), Part(box(1.62, 1.7, 1.3, 1.9, 68, 76), FRAME, NEAR),
    Part(tube([(1.6, 1.6, 60), (1.05, 1.5, 0)], .05), FRAME, NEAR), Part(tube([(1.6, 1.6, 60), (1.5, 1.05, 0)], .05), FRAME, NEAR)]
# Escada que sobe (51 50 / 48 49) e a que vai para a cidade (156 155 / 153 154): canal aberto na rocha, X .95 a 2.5,
# dez degraus de Y 2.21 (18 px) ate o topo (88 px). Cada peca leva a sua parte; o resto entra como GHOST.
CAVE_UP = {51: (0, 0), 50: (1, 0), 48: (0, 1), 49: (1, 1), 156: (0, 0), 155: (1, 0), 153: (0, 1), 154: (1, 1)}
def cave_up(cx, cy):
    slope = lambda y: 88. if y <= 2 else cf(y - 2)
    ylo = [0, 1, 2] + [2 + d for d in CD if 0 < d < 2] + [4]
    P = []   # (celula, Part) em coordenadas do conjunto
    def field(x0, x1, ys, f, cell):
        P.append((cell, Part(height_grid([x0, (x0 + x1) / 2, x1], ys, f), WALL, CENTRE)))
    for j in (0, 1):
        ys = [y for y in ylo if 2 * j <= y <= 2 * j + 2]
        field(0, .95, ys, lambda x, y: slope(y), (0, j)); field(2.5, 4, ys, lambda x, y: slope(y), (1, j))
        for x0, x1, c in ((.95, 2, 0), (2, 2.5, 1)):
            if j: field(x0, x1, [2.1, 2.45, 2.72] + [y for y in ylo if y > 2.72], lambda x, y: min(18., slope(y)), (c, 1))
            else: field(x0, x1, [0, .22], lambda x, y: 88., (c, 0))
        side = [y for y in ys + ([.21] if not j else [2.72]) if .21 <= y <= 2.72]; side = sorted(set(side + [2]))
        pts = [(y, slope(y)) for y in side] + [(y, 10.) for y in reversed(side)]
        w = np.concatenate([profile(pts, .93, .95), profile(pts, 2.5, 2.52)])
        P.append(((0, j), Part(w, WALL, 0)))
    for i in range(10):
        for x0, x1, c in ((.95, 2, 0), (2, 2.5, 1)):
            y0, y1 = 2.21 - .2 * (i + 1), 2.21 - .2 * i
            P.append(((c, 1 if y1 > 2.1 else 0), Part(box(x0, x1, y0, y1, 0, 18 + 7 * (i + 1)), OTHER, SLIDE | PX)))
    return [Part(q.T - [2 * cx, 2 * cy, 0], q.cls, q.flags if c == (cx, cy) else GHOST) for c, q in P]
def l3(k, a):
    t = a & 15
    if k == 5: return rock('S')
    if k == 13: return rock('E')
    if k == 14: return rock('W')
    if k in (47, 153): return rock('NE') if k == 153 else rock('NW')
    if k in CAVE_UP: return cave_up(*CAVE_UP[k])
    if k == 52: return [cone(-32, -26, 58, .22), cone(-2, -26, 74, .26), cone(18, -26, 48, .22), cone(-15, -34, 44, .14)]
    if k == 53: return [cone(-8, -26, 82, .4), cone(20, -26, 62, .34), cone(-24, -34, 40, .22), cone(6, -36, 50, .3)]
    if k == 54: return [cone(-34, -28, 40, .2), cone(4, -28, 82, .45), cone(28, -30, 58, .24), cone(-14, -28, 66, .24)]
    if k == 67: return [cone(4, -30, 82, .3), cone(20, -30, 72, .26), cone(-6, -34, 56, .22)]
    if k in (55, 59, 63): return table(*{55: (1, 1), 59: (.9, .9), 63: (1.05, .75)}[k])
    if k in (68, 69): return rock(SET[a & 15]) + table(1.05, .95 if k == 68 else 1.15, ((6, -26), (18, -34)), .7) if k == 68 else rock(SET[a & 15]) + table(.95, 1.05, ((-6, -26), (-18, -34)), .7)
    if k in (70, 71, 72, 73, 74, 75, 79, 80): return None
    if a & 0x4000 and t == 0: return rock('NESW')
    if k in (134, 136): return fence()
    if k in (135, 137): return swapped(fence())
    if k in (138, 141, 142, 143): return fence(x1=1.6) + swapped(fence(x1=1.6)) + corner_post()
    if k == 139: return rock('WS') + swapped(fence())
    if k == 140: return rock('ES') + fence()
    if k == 144: return swapped([Part(box(.25, .37, 1.54, 1.66, 0, 84), FRAME, NEAR), Part(box(0, .6, 1.62, 1.7, 29, 37), FRAME, NEAR), Part(box(0, .6, 1.62, 1.7, 69, 77), FRAME, NEAR)])
    if k == 145: return [Part(box(.25, .37, 1.54, 1.66, 0, 84), FRAME, NEAR), Part(box(0, .6, 1.62, 1.7, 29, 37), FRAME, NEAR), Part(box(0, .6, 1.62, 1.7, 69, 77), FRAME, NEAR)]
    if k in (146, 148): return fence(True)
    if k in (147, 149): return swapped(fence(True))
    if k == 150: return corner_post()
    if k == 151: return fence(x1=1.6) + corner_post()
    if k == 152: return swapped(fence(x1=1.6)) + corner_post()
    if k in (130, 132): return rock(SET[2])
    if k in (131, 133): return rock(SET[3])
    if t in SET: return rock(SET[t])
    return None

# -------- inferno (L4)
def horn(points, s, r0, r1=.012, n=6, fl=NEAR):
    P = scr(points, s); m = len(P)
    return Part(tube(P, [r0 + (r1 - r0) * i / (m - 1) for i in range(m)], n), FRAME, fl)
def mir(points): return [(-c, r) for c, r in points]
def rail(): return Part(tube([(.5, .1, 74), (.5, .6, 74), (.5, 1.2, 77), (.5, 1.9, 77), (.5, 2.5, 76)], [.16, .2, .2, .2, .2], 8), FRAME, PY)
def wall4(horns=True, top=False):
    P = [rail()]
    if not top:
        P += [Part(box(.36, .64, .5, 2.5, 0, 72), WALL, PY),
              Part(loft([[(.16, .5, 0), (.84, .5, 0), (.84, 2.5, 0), (.16, 2.5, 0)], [(.24, .5, 9), (.76, .5, 9), (.76, 2.5, 9), (.24, 2.5, 9)], [(.36, .5, 15), (.64, .5, 15), (.64, 2.5, 15), (.36, 2.5, 15)]]), FRAME, PY)]
    if horns:
        P += [horn([(-18, 58), (-26, 76), (-33, 92), (-36, 106)], 1.0, .15), horn([(6, 52), (22, 46), (32, 52), (36, 70)], 1.0, .13)]
    return P
def pillar4(top=False):
    P = []
    if not top:
        P += [Part(lathe(.5, .5, [(.5, 0), (.52, 8), (.42, 18), (.22, 24)], 10), FRAME, DONOR), Part(lathe(.5, .5, [(.17, 18), (.17, 44), (.28, 60)], 8), FRAME, DONOR)]
    P += [Part(lathe(.5, .5, [(.2, 56), (.42, 62), (.42, 72), (.25, 79)], 10), FRAME, DONOR)]
    A = [(14, 58), (23, 74), (25, 92), (20, 108), (13, 113)]
    B = [(18, 66), (18, 84), (12, 100)]
    for f in (lambda p: p, mir):
        P += [horn(f(A), 1.0, .14, fl=NEAR | DONOR), horn(f(B), .8, .09, fl=NEAR | DONOR), horn(f([(26, 70), (36, 70), (47, 64)]), 1.0, .06, fl=NEAR | DONOR), horn(f([(26, 52), (38, 52), (47, 56)]), 1.0, .06, fl=NEAR | DONOR), horn(f([(20, 46), (28, 34), (30, 18)]), 1.1, .07, fl=NEAR | DONOR)]
    return P
def l4(k, a):
    t = a & 15
    if k in (52, 53, 56, 57, 32, 34, 35, 42, 44, 45, 46, 54, 95, 96, 97, 130, 132, 133): 
        if k in (52, 56):
            P = wall4(False) + [Part(lathe(.5, .5, [(.34, 0), (.24, 12), (.2, 50), (.3, 66)], 8), FRAME, NEAR), horn([(16, 52), (25, 72), (37, 98), (49, 121)], 1.0, .2)]
            return P if k == 52 else swapped(P)
        return None
    top = bool(a & 0x4000) or k == 137
    slab = [top_face(64)] if top else []
    if not t: return slab or None
    V, H = t in (2, 4, 5), t in (3, 4, 6)
    # As pecas com chifres de pilar trazem a cabeca do pilar na frente.
    head = t in (7, 1) or k in (7, 8, 9, 10, 11, 13, 14, 15, 16, 21, 22, 23, 25, 26, 27, 28, 77, 78, 79, 83, 119, 120, 121, 123, 124, 125, 126)
    P = list(slab)
    if V: P += wall4(not head and not H, top)
    if H: P += swapped(wall4(not head and not V, top))
    if head: P += pillar4(top)
    return P

# numero, funcao, peca com a coluna inteira, peca com as duas paredes
KITS = [(1, l1, 3, 4), (2, l2, 6, 8), (3, l3, 0, 11), (4, l4, 3, 9)]

def build(folder):
    out = []
    for n, fn, donor, wall in KITS:
        amp = np.frombuffer(open(f'{folder}/l{n}.amp', 'rb').read(), '<u2'); count = len(open(f'{folder}/l{n}.til', 'rb').read()) // 8
        shapes, index, table_ = [], {}, []
        for k in range(1, count + 1):
            parts = fn(k, int(amp[k - 1]))
            if not parts: table_.append(-1); continue
            key = b''.join(np.round(p.T, 3).tobytes() + bytes([p.cls, p.flags, p.group]) for p in parts)
            if key not in index: index[key] = len(shapes); shapes.append(parts)
            table_.append(index[key])
        out.append((n, (donor, wall), shapes, table_))
        print(f'l{n}: {count} pecas, {sum(s >= 0 for s in table_)} com forma, {len(shapes)} formas, {sum(len(p.T) for s in shapes for p in s)} triangulos')
    return out

def normals(T):
    W = T.copy(); W[..., 2] /= HS
    N = np.cross(W[:, 1] - W[:, 0], W[:, 2] - W[:, 0])
    return N / np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-9)

def write_inc(kits, path):
    f3 = lambda a: ', '.join(('%.3f' % x).rstrip('0').rstrip('.') + ('.f' if '.' not in ('%.3f' % x).rstrip('0').rstrip('.') else 'f') for x in a)
    L = ['// Gerado por tools/dungeonkit/dungeon_kit.py (Blender). Nao editar a mao.',
         '// Kit 3D das masmorras: X, Y em ladrilhos dentro da peca de 2x2, H em pixels de tela.',
         'struct DungeonTri { float v[3][3]; uint8_t part, cls, flags, group; };',
         '// group 1 / 2: folha da porta NW / NE; open = as mesmas faces com a porta aberta.',
         'struct DungeonShape { const DungeonTri *tris; int count; const float (*open)[3][3]; int openFirst; };',
         'struct DungeonKit { const DungeonShape *shapes; int shapeCount; const int16_t *pieces; int pieceCount; int donor, wall; };']
    for n, donor, shapes, table_ in kits:
        for i, parts in enumerate(shapes):
            parts = sorted(parts, key=lambda p: p.group)
            L.append(f'static const DungeonTri kL{n}S{i}[] = {{')
            op = []; first = 0
            for pi, p in enumerate(parts):
                for q, t in enumerate(p.T):
                    L.append('\t{ { %s }, %d, %d, %d, %d },' % (', '.join('{ ' + f3(v) + ' }' for v in t), pi, p.cls, p.flags, p.group))
                    if p.group: op.append(p.open[q])
                    else: first += 1
            L.append('};')
            if op:
                L.append(f'static const float kL{n}S{i}Open[][3][3] = {{')
                L += ['\t{ %s },' % ', '.join('{ ' + f3(v) + ' }' for v in t) for t in op]; L.append('};')
            parts_open = f'kL{n}S{i}Open' if op else 'nullptr'
            shapes[i] = (sum(len(p.T) for p in parts), parts_open, first)
        L.append(f'static const DungeonShape kL{n}Shapes[] = {{')
        L += [f'\t{{ kL{n}S{i}, {c}, {o}, {f} }},' for i, (c, o, f) in enumerate(shapes)]; L.append('};')
        L.append(f'static const int16_t kL{n}Pieces[] = {{ ' + ', '.join(map(str, table_)) + ' };')
    L.append('static const DungeonKit kDungeonKits[] = {')
    L += [f'\t{{ kL{n}Shapes, {len(s)}, kL{n}Pieces, {len(t)}, {d[0]}, {d[1]} }},' for n, d, s, t in kits]; L.append('};')
    open(path, 'w').write('\n'.join(L) + '\n')

def write_blend(kits, path):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    for n, _, shapes, table_ in kits:
        col = bpy.data.collections.new({1: 'Catedral', 2: 'Catacumbas', 3: 'Cavernas', 4: 'Inferno'}[n]); bpy.context.scene.collection.children.link(col)
        for i, parts in enumerate(shapes):
            T = np.concatenate([p.T for p in parts]).copy(); T[..., 2] /= HS; T[..., 1] *= -1
            me = bpy.data.meshes.new(f'L{n}_{i:03d}'); me.from_pydata(T.reshape(-1, 3).tolist(), [], np.arange(len(T) * 3).reshape(-1, 3)[:, ::-1].tolist())
            bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-4); bm.to_mesh(me); bm.free()
            ob = bpy.data.objects.new(me.name, me); ob['pecas'] = str([k + 1 for k, s in enumerate(table_) if s == i]); ob.location = ((i % 12) * 3.2, -(n - 1) * 26 - (i // 12) * 3.2, 0); col.objects.link(ob)
    bpy.ops.wm.save_as_mainfile(filepath=path)

if __name__ == '__main__':
    kits = build(sys.argv[1])
    if len(sys.argv) > 3: write_blend(kits, sys.argv[3])
    write_inc(kits, sys.argv[2])
