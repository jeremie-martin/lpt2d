"""Stress the tracer on random scenes and check every path it returns.

    python tools/stress.py --scenes 200 --seed 1 --out /tmp/stress

Not part of the test suite. Each scene is a random mix of every kind of shape
(with every kind of corner), material and light, nested, overlapping, and
touching along a line. The
tracer's paths (`RenderSession.trace_paths`) are then checked, piece by piece,
against a second model of the same scene written here in double precision:

  ends       every piece that stops inside the scene stops on a surface
  through    no piece passes through a surface on its way
  events     where one piece follows another, the turn is one the surface's
             material allows: a mirror reflection, Snell's law between the two
             media the pieces are actually in (straight on, if they are one),
             or any direction off a rough or matte surface but never through
             it; an absorber gives back nothing. A block of glass can have
             another surface, all round or along some edges, and round a
             corner between two the turn is one that either allows. Where
             bodies touch it is one that the surface shown there allows
             (docs/OUTLINES.md, "Where Bodies Touch"), between what is on
             the two sides
  energy     a scene that absorbs nothing gives back all the light it was sent
  images     the image is finite and non-negative, and holds the light of the
             pieces that were traced for it: their lengths inside the frame

A scene that fails any check is saved under --out with what failed, and can be
rendered with `lpt2d-cli --scene <file>`. `--images` also saves a picture of
every scene, for looking at.

With --sampling ears the undrawn paths and image use the same plan. The
turn check skips ambiguous junctions, including splits. The crossing and
end checks still apply to every piece.
"""

from __future__ import annotations

import argparse
import itertools
import json
import math
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

import _lpt2d
from anim import Circle, save_image, tube

ROOT = Path(__file__).resolve().parents[1]
VIEW = 1.6  # the camera sees [-VIEW, VIEW] squared; shapes stay inside [-1.1, 1.1]
ON = 3e-5  # how near a surface an end must be, and how near the ends of a piece a crossing does not count
TURN = 5e-4  # how far a direction may be from the law, as a sine
ROUNDING = 1e-6  # how well single precision places a point: what the two conditions above must allow for

WHITE = [1.0, 1.0, 1.0]


# ── Random scenes ────────────────────────────────────────────────────────


def random_materials(rng) -> dict:
    also = {"emission": 0.0, "fill": 0.0}
    out = {}
    for i in range(3):
        m = {"type": "glass", "ior": float(rng.uniform(1.2, 2.0)), "dispersion": 0.0, "absorption": 0.0,
             "color": WHITE, "roughness": 0.0, **also}  # fmt: skip
        if rng.random() < 0.3:
            m["absorption"] = float(rng.uniform(0.2, 3.0))
            if rng.random() < 0.5:
                m["color"] = [float(c) for c in rng.uniform(0.2, 1.0, 3)]
        if rng.random() < 0.3:
            m["dispersion"] = float(rng.uniform(0.006, 0.04))
        elif rng.random() < 0.3:  # a real glass, by its name in place of its two numbers
            del m["ior"], m["dispersion"]
            m["glass"] = str(rng.choice(list(_lpt2d.glasses())))
        out[f"glass{i}"] = m
    mirror = {"type": "mirror", "color": WHITE, **also}
    out["mirror"] = dict(mirror, reflectance=float(rng.uniform(0.85, 1.0)), roughness=0.0)
    out["rough"] = dict(mirror, reflectance=0.9, roughness=float(rng.uniform(0.05, 0.4)))
    out["matte"] = {"type": "diffuse", "reflectance": float(rng.uniform(0.3, 0.9)), "color": WHITE, **also}
    out["black"] = {"type": "absorber", "color": WHITE, **also}
    out["glow"] = {"type": "absorber", "color": WHITE, "emission": 1.0, "fill": 0.0}
    out["half"] = {"type": "splitter", "reflectance": float(rng.uniform(0.3, 0.7)), "color": WHITE,
                   "roughness": 0.0, **also}  # fmt: skip
    return out


def ring(rng, centre, radius, count, spread=(0.55, 1.0)) -> list:
    # Kept apart, so that the outline cannot fold over itself.
    angles = np.linspace(0.0, 2.0 * math.pi, count, endpoint=False) + rng.uniform(-0.3, 0.3, count) * (
        2.0 * math.pi / count
    )
    angles += rng.uniform(0.0, 2.0 * math.pi)
    radii = radius * rng.uniform(*spread, count)
    return [[centre[0] + r * math.cos(a), centre[1] + r * math.sin(a)] for r, a in zip(radii, angles, strict=True)]


SURFACES = ["mirror", "half", "matte", "black", "rough", "glass0"]


def bar(rng, line, thickness, material_id, **corners) -> dict:
    """A bar along a line, of glass perhaps with other surfaces on its two sides."""
    sides = {}
    if material_id.startswith("glass"):
        sides = {side: str(rng.choice(SURFACES)) for side in ("left", "right") if rng.random() < 0.4}
    made = tube(line, thickness, material_id, **corners, **sides)
    return {"type": "path", "closed": True, "material_id": material_id, "vertices": [list(v) for v in made.vertices]}


def closed_shape(rng, centre, radius, material_id) -> dict:
    kind = rng.choice(["circle", "ellipse", "path", "path", "path", "curves", "bar", "ring"])
    if kind == "ring":
        thickness = float(rng.uniform(0.1, 0.8) * radius)
        line = Circle(material_id="line", center=[float(c) for c in centre], radius=radius - 0.5 * thickness)
        return bar(rng, line, thickness, material_id)
    if kind == "bar":
        thickness = float(rng.uniform(0.1, 0.35) * radius)
        for _ in range(20):
            line = (centre + rng.uniform(-0.55, 0.55, (3, 2)) * radius).tolist()
            try:
                return bar(rng, line, thickness, material_id, smooth=bool(rng.random() < 0.3))
            except ValueError:  # it bends too tightly for so thick a bar
                continue
        kind = "path"
    if kind == "circle":
        return {"type": "circle", "center": list(centre), "radius": radius, "material_id": material_id}
    if kind == "ellipse":
        return {"type": "ellipse", "center": list(centre), "semi_a": radius,
                "semi_b": radius * float(rng.uniform(0.3, 1.0)), "rotation": float(rng.uniform(0.0, math.pi)),
                "material_id": material_id}  # fmt: skip
    path = {"type": "path", "closed": True, "material_id": material_id}
    if kind == "curves":  # through every other point, curving past those between
        count = int(rng.integers(3, 7))
        points = ring(rng, centre, radius, 2 * count, spread=(0.6, 1.0))
        path["vertices"] = [p + ["smooth"] if i % 2 else p for i, p in enumerate(points)]
        return path
    count = int(rng.integers(3, 10))
    vertices = ring(rng, centre, radius, count)
    corners = rng.choice(["sharp", "round", "round each", "smooth", "mixed"])
    if corners == "round":
        vertices = [v + [float(rng.uniform(0.01, 0.4) * radius)] for v in vertices]
    elif corners == "round each":
        vertices = [v + [float(r)] if r > 0.0 else v
                    for v, r in zip(vertices, rng.uniform(0.0, 0.4, count) * radius * (rng.random(count) < 0.7), strict=True)]  # fmt: skip
    elif corners == "smooth":
        vertices = [v + ["smooth"] for v in vertices]
    elif corners == "mixed":
        vertices = [v + random_corner(rng, 0.3 * radius) for v in vertices]
    if rng.random() < 0.3:
        vertices.reverse()  # winding must not matter
    path["vertices"] = vertices
    path["polygon"] = True  # read by random_scene and removed
    return path


def random_corner(rng, most: float) -> list:
    kind = rng.choice(["sharp", "round", "smooth"])
    return [] if kind == "sharp" else ["smooth"] if kind == "smooth" else [float(rng.uniform(0.05, 1.0) * most)]


def coat(rng, shape: dict) -> None:
    """Give some blocks of glass a surface that is not their own, and some edges one of theirs."""
    if rng.random() < 0.25:
        shape["surface_id"] = str(rng.choice(SURFACES))
    if shape["type"] == "path" and rng.random() < 0.4:
        shape["vertices"] = [
            v[:3] + ([] if len(v) >= 3 else [0.0]) + [str(rng.choice(SURFACES))] if rng.random() < 0.5 else v
            for v in shape["vertices"]
        ]


def touching_shapes(rng, centre, radius, solids) -> list:
    """Bodies that lie against one another, turned any way, in any order and with any surfaces."""
    angle = float(rng.uniform(0.0, 2.0 * math.pi))
    turn = np.array([[math.cos(angle), math.sin(angle)], [-math.sin(angle), math.cos(angle)]])

    def at(x, y) -> list:
        return (centre + radius * (np.array([x, y]) @ turn)).tolist()

    def material() -> str:
        return str(rng.choice(solids))

    def body(vertices) -> dict:
        return {"type": "path", "closed": True, "material_id": material(), "vertices": vertices}

    def block(x0, y0, x1, y1) -> dict:
        return body([at(x0, y0), at(x1, y0), at(x1, y1), at(x0, y1)])

    def arc(half) -> list:  # of the circle of 0.6 about the centre, as a smooth corner
        end = (0.6 * math.cos(half), 0.6 * math.sin(half))
        return [at(end[0], -end[1]), [*at(0.6 / math.cos(half), 0.0), "smooth"], at(*end)]

    kind = rng.choice(["blocks", "let in", "lens", "rings", "bars"])
    if kind == "blocks":  # in broken bond: a side against two shorter ones
        x, y = rng.uniform(-0.3, 0.3, 2)
        shapes = [block(-0.7, -0.6, x, 0.6), block(x, -0.6, 0.7, y), block(x, y, 0.7, 0.6)]
    elif kind == "let in":  # flush with a side
        shapes = [block(-0.6, -0.6, 0.6, 0.6), block(rng.uniform(-0.3, 0.3), -0.3, 0.6, 0.3)]
    elif kind == "lens":  # along all of an arc, or part of one
        inner, outer = arc(0.6), arc(float(rng.choice([0.6, rng.uniform(0.3, 0.8)])))
        shapes = [body([*inner, at(-0.4, 0.4), at(-0.4, -0.4)]), body([*outer, at(0.85, 0.45), at(0.85, -0.45)])]
    elif kind == "rings":  # one round the other, and a disc in the hole
        middle = [float(c) for c in centre]
        hole, first, second = radius * rng.uniform((0.2, 0.15, 0.15), (0.5, 0.25, 0.25))
        shapes = [bar(rng, Circle(material_id="line", center=middle, radius=float(hole + 0.5 * first)), float(first), material()),
                  bar(rng, Circle(material_id="line", center=middle, radius=float(hole + first + 0.5 * second)), float(second), material()),
                  {"type": "circle", "center": middle, "radius": float(hole), "material_id": material()}]  # fmt: skip
    else:  # side by side, one farther on than the other
        y, x = float(rng.uniform(0.1, 0.35)), float(rng.uniform(-0.3, 0.3))
        shapes = [bar(rng, [at(-0.7, -0.5 * y), at(0.4, -0.5 * y)], y * radius, material()),
                  bar(rng, [at(x - 0.3, 0.5 * y), at(x + 0.4, 0.5 * y)], y * radius, material())]  # fmt: skip
    for shape in shapes:
        if shape["material_id"].startswith("glass") and rng.random() < 0.5:
            coat(rng, shape)
    return [shapes[i] for i in rng.permutation(len(shapes))]


def open_shape(rng, material_id) -> dict:
    kind = rng.choice(["segment", "arc", "curve", "line"])
    p = rng.uniform(-1.0, 1.0, (5, 2))
    if kind == "segment":
        return {"type": "segment", "a": p[0].tolist(), "b": (p[0] + rng.uniform(-0.5, 0.5, 2)).tolist(),
                "material_id": material_id}  # fmt: skip
    if kind == "arc":
        return {"type": "arc", "center": p[0].tolist(), "radius": float(rng.uniform(0.1, 0.5)),
                "angle_start": float(rng.uniform(0.0, 2.0 * math.pi)), "sweep": float(rng.uniform(0.3, 2.0 * math.pi)),
                "material_id": material_id}  # fmt: skip
    if kind == "curve":
        q = p[0] + rng.uniform(-0.4, 0.4, (2, 2))
        return {"type": "path", "vertices": [p[0].tolist(), q[0].tolist() + ["smooth"], q[1].tolist()],
                "closed": False, "material_id": material_id}  # fmt: skip
    # Lines joined end to end, with every kind of corner between them.
    points = np.cumsum(np.concatenate([p[:1], rng.uniform(-0.25, 0.25, (4, 2))]), axis=0).tolist()
    vertices = [points[0]] + [v + random_corner(rng, 0.15) for v in points[1:-1]] + [points[-1]]
    return {"type": "path", "vertices": vertices, "closed": False, "material_id": material_id}


def random_scene(seed: int) -> dict:
    rng = np.random.default_rng(seed)
    materials = random_materials(rng)
    solids = ["glass0", "glass1", "glass2", "glass0", "glass1", "mirror", "matte", "black", "rough", "half"]
    shapes, placed, hosts = [], [], []
    glowing = rng.random() < 0.25
    for _ in range(int(rng.integers(1, 7))):
        for _attempt in range(30):
            radius = float(rng.uniform(0.12, 0.38))
            centre = rng.uniform(-1.0 + radius, 1.0 - radius, 2)
            reach = 1.6 * radius
            if all(np.hypot(*(centre - c)) > reach + r + 0.04 for c, r in placed):
                break
        else:
            continue
        placed.append((centre, reach))
        if rng.random() < 0.3:
            shapes.extend(touching_shapes(rng, centre, radius, solids))
            continue
        material_id = str(rng.choice(solids))
        if glowing:
            material_id, glowing = "glow", False
        shape = closed_shape(rng, centre, radius, material_id)
        if material_id.startswith("glass"):
            coat(rng, shape)
        shapes.append(shape)
        if material_id.startswith("glass"):
            hosts.append((centre, radius, shape, material_id))
            extra = rng.random()
            if extra < 0.2 and (shape["type"] == "circle" or shape.get("polygon")):
                # Something inside it. The vertices of such a path are at least 0.55 of its radius out.
                inner = radius * (0.5 if shape["type"] == "circle" else 0.25)
                shapes.append(closed_shape(rng, centre, inner, str(rng.choice(solids))))
            elif extra < 0.35:
                # More of the same glass, overlapping it: the two are one piece of glass.
                offset = rng.uniform(-1.0, 1.0, 2)
                offset *= 0.6 * radius / np.hypot(*offset)
                shapes.append({"type": "circle", "center": (centre + offset).tolist(), "radius": 0.6 * radius,
                               "material_id": material_id})  # fmt: skip
    for _ in range(int(rng.integers(0, 4))):
        shapes.append(open_shape(rng, str(rng.choice(["mirror", "mirror", "matte", "black", "rough", "half"]))))
    for i, s in enumerate(shapes):
        s["id"] = f"shape_{i}"
        s.pop("polygon", None)

    white = {"type": "range", "wavelength_min": 380.0, "wavelength_max": 780.0}
    lights = []
    for i in range(int(rng.integers(1, 4))):
        kind = rng.choice(["point", "point inside", "beam", "fan", "line"])
        if kind == "point inside" and hosts:
            centre, radius, shape, _ = hosts[int(rng.integers(len(hosts)))]
            # A polygon's centre is inside it only if the polygon is star-shaped about it, which these are.
            lights.append({"type": "point", "position": (centre + rng.uniform(-0.1, 0.1, 2) * radius).tolist()})
        elif kind in ("point", "point inside"):
            lights.append({"type": "point", "position": rng.uniform(-1.3, 1.3, 2).tolist()})
        elif kind == "line":
            a = rng.uniform(-1.3, 1.3, 2)
            lights.append({"type": "segment", "a": a.tolist(), "b": (a + rng.uniform(-0.4, 0.4, 2)).tolist()})
        else:
            angle = rng.uniform(0.0, 2.0 * math.pi)
            position = 1.4 * np.array([math.cos(angle), math.sin(angle)])
            aim = rng.uniform(-0.6, 0.6, 2) - position
            lights.append({"type": "projector", "position": position.tolist(),
                           "direction": (aim / np.hypot(*aim)).tolist(),
                           "source_radius": 0.0 if kind == "fan" else float(rng.uniform(0.02, 0.4)),
                           "spread": float(rng.uniform(0.1, 0.8)) if kind == "fan" else 0.0,
                           "source": "line", "softness": 0.0})  # fmt: skip
        lights[-1].update(id=f"light_{i}", intensity=float(rng.uniform(0.5, 2.0)), spectrum=white)

    doc = json.loads((ROOT / "scenes" / "prism.json").read_text())
    doc.update(materials=materials, shapes=shapes, lights=lights, groups=[])
    doc["camera"] = {"bounds": [-VIEW, -VIEW, VIEW, VIEW]}
    doc["canvas"] = {"width": 256, "height": 256}
    return doc


# ── The scene again, in double precision ─────────────────────────────────


def cross(a, b):
    return a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]


def conic_roots(a, b, c):
    """Where a (1-u)^2 + 2 b u (1-u) + c u^2 is zero for u in [0, 1]: two roots and whether each counts.

    The rule is the tracer's: the ends decide how many there are.
    """
    once = (a < 0.0) != (c < 0.0)
    disc = b * b - a * c
    twice = ~once & np.where(a < 0.0, b > 0.0, b < 0.0) & (disc > 0.0)
    qa, h = a - 2.0 * b + c, b - a
    q = -(h + np.where(h < 0.0, -1.0, 1.0) * np.sqrt(np.maximum(disc, 0.0)))
    with np.errstate(divide="ignore", invalid="ignore"):
        u1 = np.where(qa != 0.0, q / qa, 2.0)
        u2 = np.where(q != 0.0, a / q, 2.0)
    deeper = np.minimum(u1, 1.0 - u1) >= np.minimum(u2, 1.0 - u2)
    return np.clip(u1, 0.0, 1.0), np.clip(u2, 0.0, 1.0), twice | (once & deeper), twice | (once & ~deeper)


@dataclass
class Primitive:
    kind: str  # circle, ellipse, line, conic
    shape: int
    data: tuple
    surfaces: tuple  # the materials' fields: one, or the two it goes between along a corner

    def conic_point(self, u):
        p0, p1, p2, w = self.data
        b0, b1, b2 = (1.0 - u) ** 2, 2.0 * w * u * (1.0 - u), u * u
        return (b0[..., None] * p0 + b1[..., None] * p1 + b2[..., None] * p2) / (b0 + b1 + b2)[..., None]

    def conic_tangent(self, u):
        p0, p1, p2, w = self.data
        v = 1.0 - u
        return (w * v * v)[..., None] * (p1 - p0) + (u * v)[..., None] * (p2 - p0) + (w * u * u)[..., None] * (p2 - p1)

    def nearest(self, x):
        """Distance from each point to the primitive, and the unit normal there."""
        if self.kind == "circle":
            c, r = self.data
            d = x - c
            dist = np.hypot(d[:, 0], d[:, 1])
            return np.abs(dist - r), d / np.maximum(dist, 1e-300)[:, None]
        if self.kind == "ellipse":
            c, a, b, rot = self.data
            cr, sr = math.cos(rot), math.sin(rot)
            d = x - c
            local = np.stack([d[:, 0] * cr + d[:, 1] * sr, -d[:, 0] * sr + d[:, 1] * cr], axis=1)
            f = (local[:, 0] / a) ** 2 + (local[:, 1] / b) ** 2 - 1.0
            g = np.stack([2.0 * local[:, 0] / a**2, 2.0 * local[:, 1] / b**2], axis=1)
            norm = np.maximum(np.hypot(g[:, 0], g[:, 1]), 1e-300)
            n = g / norm[:, None]
            return np.abs(f) / norm, np.stack([n[:, 0] * cr - n[:, 1] * sr, n[:, 0] * sr + n[:, 1] * cr], axis=1)
        if self.kind == "line":
            a, b = self.data
            d = b - a
            u = np.clip(((x - a) @ d) / (d @ d), 0.0, 1.0)
            off = x - (a + u[:, None] * d)
            n = np.array([-d[1], d[0]]) / np.hypot(*d)
            return np.hypot(off[:, 0], off[:, 1]), np.broadcast_to(n, x.shape)
        # The parameter of the nearest point: the best of many samples, then narrowed down
        # between its neighbours (the distance has one minimum there).
        grid = np.linspace(0.0, 1.0, 257)
        samples = self.conic_point(grid)
        best = ((x[:, None, :] - samples[None, :, :]) ** 2).sum(axis=2).argmin(axis=1)
        lo, hi = grid[np.maximum(best - 1, 0)], grid[np.minimum(best + 1, len(grid) - 1)]
        golden = (math.sqrt(5.0) - 1.0) / 2.0
        for _ in range(50):
            a, b = hi - golden * (hi - lo), lo + golden * (hi - lo)
            left = ((x - self.conic_point(a)) ** 2).sum(axis=1) < ((x - self.conic_point(b)) ** 2).sum(axis=1)
            lo, hi = np.where(left, lo, a), np.where(left, b, hi)
        u = 0.5 * (lo + hi)
        off = x - self.conic_point(u)
        t = self.conic_tangent(u)
        n = np.stack([-t[:, 1], t[:, 0]], axis=1)
        return np.hypot(off[:, 0], off[:, 1]), n / np.hypot(n[:, 0], n[:, 1])[:, None]

    def crossings(self, p, d):
        """Up to two distances along each ray p + t d (d unit) at which it crosses, nan where it does not,
        with how steeply (the cosine to the normal) it crosses there."""
        nan = np.full(len(p), np.nan)
        if self.kind in ("circle", "ellipse"):
            if self.kind == "circle":
                c, r = self.data
                o, e = (p - c) / r, d / r
            else:
                c, a, b, rot = self.data
                cr, sr = math.cos(rot), math.sin(rot)
                turn = np.array([[cr, sr], [-sr, cr]])
                o, e = ((p - c) @ turn.T) / (a, b), (d @ turn.T) / (a, b)
            ee, oe, oo = (e * e).sum(axis=1), (o * e).sum(axis=1), (o * o).sum(axis=1)
            disc = oe * oe - ee * (oo - 1.0)
            root = np.sqrt(np.maximum(disc, 0.0))
            t1, t2 = np.where(disc > 0.0, (-oe - root) / ee, np.nan), np.where(disc > 0.0, (-oe + root) / ee, np.nan)
            steep = np.sqrt(np.maximum(disc, 0.0) / np.maximum(ee, 1e-300))  # sine of the angle to the tangent, about
            return (t1, t2), (steep, steep)
        if self.kind == "line":
            a, b = self.data
            sa, sb = cross(d, a - p), cross(d, b - p)
            hit = (sa < 0.0) != (sb < 0.0)
            with np.errstate(divide="ignore", invalid="ignore"):
                x = a + (sa / (sa - sb))[:, None] * (b - a)
            n = np.array([-(b - a)[1], (b - a)[0]]) / np.hypot(*(b - a))
            return (np.where(hit, ((x - p) * d).sum(axis=1), np.nan), nan), (np.abs(d @ n), nan)
        p0, p1, p2, w = self.data
        u1, u2, ok1, ok2 = conic_roots(cross(d, p0 - p), w * cross(d, p1 - p), cross(d, p2 - p))
        out_t, out_s = [], []
        for u, ok in ((u1, ok1), (u2, ok2)):
            t = self.conic_tangent(u)
            n = np.stack([-t[:, 1], t[:, 0]], axis=1)
            n /= np.maximum(np.hypot(n[:, 0], n[:, 1]), 1e-300)[:, None]
            out_t.append(np.where(ok, ((self.conic_point(u) - p) * d).sum(axis=1), np.nan))
            out_s.append(np.abs((d * n).sum(axis=1)))
        return tuple(out_t), tuple(out_s)


def index_of(material: dict, nm: float) -> float:
    """The index of a glass as authored: a real one by name, or one of its own, whose `ior` is
    the index at 587.6 nm and `dispersion` how much more it is at 486.1 than at 656.3 nm."""
    if "glass" in material:
        return _lpt2d.Material(kind="glass", glass=material["glass"]).index(nm)
    through = (nm**-2 - 587.5618**-2) / (486.1327**-2 - 656.2725**-2)
    return material["ior"] + material["dispersion"] * through


@dataclass
class Model:
    primitives: list = field(default_factory=list)
    materials: list = field(default_factory=list)  # per shape: its material's fields
    closed: list = field(default_factory=list)  # per shape: whether it encloses an area
    area: list = field(default_factory=list)

    def contains(self, shape: int, x):
        """Whether each point is inside a closed shape: an odd number of crossings to its right."""
        ray = np.broadcast_to(np.array([1.0, 0.0]), x.shape)
        count = np.zeros(len(x), dtype=int)
        for prim in self.primitives:
            if prim.shape != shape:
                continue
            ts, _ = prim.crossings(x, ray)
            for t in ts:
                count += np.nan_to_num(t, nan=-1.0) > 0.0
        return count % 2 == 1

    def index_at(self, x, wavelengths):
        """The refractive index of the medium each point is in, for light of each wavelength: that
        of the smallest glass shape around it."""
        best_area = np.full(len(x), np.inf)
        ior = np.ones((len(wavelengths), len(x)))
        for shape, material in enumerate(self.materials):
            if not self.closed[shape] or material["type"] != "glass":
                continue
            inside = self.contains(shape, x) & (self.area[shape] < best_area)
            best_area = np.where(inside, self.area[shape], best_area)
            ior = np.where(inside, np.array([[index_of(material, nm)] for nm in wavelengths]), ior)
        return ior


def build_model(doc: dict, shot) -> Model:
    model = Model()
    for index, shape in enumerate(shot.scene.shapes):
        authored = doc["shapes"][index]
        model.materials.append(doc["materials"][authored["material_id"]])
        own = authored.get("surface_id", authored["material_id"])
        surface = (doc["materials"][own],)
        if authored["type"] == "circle":
            model.primitives.append(Primitive("circle", index, (np.array(authored["center"]), authored["radius"]), surface))
            model.closed.append(True)
            model.area.append(math.pi * authored["radius"] ** 2)
            continue
        if authored["type"] == "ellipse":
            model.primitives.append(Primitive("ellipse", index, (np.array(authored["center"]), authored["semi_a"],
                                                                 authored["semi_b"], authored["rotation"]), surface))  # fmt: skip
            model.closed.append(True)
            model.area.append(math.pi * authored["semi_a"] * authored["semi_b"])
            continue
        pieces, closed = _lpt2d.trace_outline(shape)
        twice_area = 0.0
        for (x0, y0, x1, y1, x2, y2, w), ends in zip(pieces, _lpt2d.outline_surfaces(shape), strict=True):
            surface = tuple(doc["materials"][name] for name in sorted({end or own for end in ends}))
            p0, p1, p2 = np.array([x0, y0]), np.array([x1, y1]), np.array([x2, y2])
            data = (p0, p2) if w == 0.0 else (p0, p1, p2, w)
            prim = Primitive("line" if w == 0.0 else "conic", index, data, surface)
            model.primitives.append(prim)
            along = np.stack([p0, p2]) if w == 0.0 else prim.conic_point(np.linspace(0.0, 1.0, 513))
            twice_area += float(np.sum(along[:-1, 0] * along[1:, 1] - along[1:, 0] * along[:-1, 1]))
        model.closed.append(closed)
        model.area.append(abs(twice_area) / 2.0)
    return model


# ── Checks ───────────────────────────────────────────────────────────────


def kind_of(material: dict) -> str:
    if material["emission"] > 0.0:
        return "glow"  # rays start on it as well as end on it; nothing is said about a turn there
    if material["type"] == "absorber":
        return "black"
    if material["type"] == "diffuse":
        return "matte"
    if material["type"] == "glass":
        return "glass"
    if material["type"] == "splitter":
        return "half"
    return "rough" if material["roughness"] > 0.0 else "mirror"


def shown_kinds(layers) -> set:
    """What a ray can meet where bodies touch, each a (surfaces, whether the ray comes through that
    body): what nothing goes through before a splitter and that before glass, and of several of
    the first the ray's own body's."""
    can_be = set()
    for met in itertools.product(*[surfaces for surfaces, _ in layers]):
        kinds = [kind_of(m) for m in met]
        if "glow" in kinds:
            return {"glow"}
        opaque = [i for i, kind in enumerate(kinds) if kind not in ("glass", "half")]
        own = [i for i in opaque if layers[i][1]]
        can_be |= {kinds[i] for i in own or opaque} or ({"half"} if "half" in kinds else {"glass"})
    return can_be


def check_paths(doc: dict, shot, pieces: np.ndarray) -> dict:
    """Counts of what is wrong with the traced pieces, and a few measures of them."""
    model = build_model(doc, shot)
    result = {"pieces": len(pieces), "bad": {}, "examples": {}}
    if not np.isfinite(pieces).all():
        result["bad"]["not finite"] = int((~np.isfinite(pieces).all(axis=1)).sum())
        return result

    # Light whose wavelengths fade differently is recorded once per wavelength along the same
    # piece of the same ray; here they are one piece again, carrying the sum.
    ray = pieces[:, 11:12]
    whole = np.concatenate([pieces[:, 0:4], ray], axis=1)
    _, keep, group = np.unique(whole.view("V20").ravel(), return_index=True, return_inverse=True)
    ray = ray[keep]
    colours = np.zeros((len(keep), 6))
    np.add.at(colours, group, np.abs(pieces[:, 4:10]))
    pieces = np.concatenate([pieces[keep, 0:4], colours.astype(np.float32)], axis=1)
    result["pieces"] = len(pieces)

    start, end = pieces[:, 0:2].astype(np.float64), pieces[:, 2:4].astype(np.float64)
    run = end - start
    length = np.hypot(run[:, 0], run[:, 1])
    heading = run / np.maximum(length, 1e-300)[:, None]
    leaving = length > 50.0
    flux_start, flux_end = np.abs(pieces[:, 4:7]).mean(axis=1), np.abs(pieces[:, 7:10]).mean(axis=1)
    result["zero length"] = int((length < 1e-6).sum())

    # Which piece follows which: the one of the same ray that starts on the very point this one ends
    # on. A ray that comes back to a point, to the last bit, links nothing there, and is counted.
    n = len(pieces)
    places = np.concatenate([np.concatenate([pieces[:, at], ray], axis=1) for at in (slice(0, 2), slice(2, 4))])
    _, place = np.unique((places + np.float32(0.0)).view("V12").ravel(), return_inverse=True)  # minus zero is zero
    from_place, to_place = place[:n], place[n:]
    starting = np.bincount(from_place, minlength=2 * n)
    ending = np.bincount(to_place, minlength=2 * n)
    first_index = np.zeros(2 * n, dtype=np.int64)
    first_index[from_place] = np.arange(n)
    goes_on = ~leaving & (starting[to_place] > 0)
    linked = goes_on & (starting[to_place] == 1) & (ending[to_place] == 1)
    result["unlinked"] = int((goes_on & ~linked).sum())
    before, after = np.nonzero(linked)[0], first_index[to_place[linked]]

    # ends: on a surface.
    stops = ~leaving
    nearest = np.full(len(pieces), np.inf)
    normal = np.zeros((len(pieces), 2))
    owner = np.full(len(pieces), -1)
    idx = np.nonzero(stops)[0]
    for number, prim in enumerate(model.primitives):
        dist, n = prim.nearest(end[idx])
        closer = dist < nearest[idx]
        nearest[idx[closer]] = dist[closer]
        normal[idx[closer]] = n[closer]
        owner[idx[closer]] = number
    off = stops & (nearest > ON)
    if off.any():
        result["bad"]["end off every surface"] = int(off.sum())
        result["examples"]["end off every surface"] = pieces[off][:5, :4]
    result["worst end"] = float(nearest[stops].max()) if stops.any() else 0.0

    # through: nothing crossed on the way. A piece that only grazes a surface is let off, and so
    # is one shorter than the margin at its ends; the shallower a crossing, the farther along
    # the piece the rounding of an end moves it.
    body = length > 4.0 * ON
    through = np.zeros(len(pieces), dtype=bool)
    for prim in model.primitives:
        ts, steeps = prim.crossings(start[body], heading[body])
        for t, steep in zip(ts, steeps, strict=True):
            margin = ON + ROUNDING / np.maximum(steep, 1e-300)
            inside = (np.nan_to_num(t, nan=-1.0) > margin) & (t < length[body] - margin) & (steep > 2e-3)
            through[np.nonzero(body)[0][inside]] = True
    if through.any():
        result["bad"]["passes through a surface"] = int(through.sum())
        result["examples"]["passes through a surface"] = pieces[through][:5, :4]

    # events: the turn from one piece to the next.
    usable = (length[before] > 1e-3) & (length[after] > 1e-3) & (nearest[before] <= ON)
    b, a = before[usable], after[usable]
    # Where a surface turns so sharply that the rounding of the point turns its normal as far
    # as the law is checked to, the turn says nothing.
    sharp = np.zeros(len(b), dtype=bool)
    along = np.stack([-normal[b][:, 1], normal[b][:, 0]], axis=1) * ROUNDING
    for number in np.unique(owner[b]):
        at = owner[b] == number
        prim = model.primitives[number]
        _, ahead = prim.nearest(end[b][at] + along[at])
        _, behind = prim.nearest(end[b][at] - along[at])
        sharp[at] = np.abs(cross(ahead, behind)) > 0.25 * TURN
    # Where the outlines of two shapes cross, the ray meets one of them and has the other, by
    # rounding, just behind it or just ahead: it is turned by the one as if the other were not
    # there, and which is right at a point both pass through is not for this check to say. Where
    # they run along one another on both sides of the point they touch, and that is checked.
    shape_met = np.array([model.primitives[o].shape for o in owner[b]])
    own_off = np.zeros((2, len(b)))  # how far the surface met bends away a hundredth on, either way
    beside = [end[b] + 0.01 / ROUNDING * along, end[b] - 0.01 / ROUNDING * along]
    for number in np.unique(owner[b]):
        at = owner[b] == number
        for way in (0, 1):
            own_off[way, at], _ = model.primitives[number].nearest(beside[way][at])
    against = [[] for _ in b]  # the primitives of other bodies that touch there
    for number, prim in enumerate(model.primitives):
        other = np.nonzero(prim.shape != shape_met)[0]
        if len(other) == 0:
            continue
        dist, _ = prim.nearest(end[b][other])
        near = other[dist < ON]
        if len(near) == 0:
            continue
        touch = np.ones(len(near), dtype=bool)
        for way in (0, 1):
            off_there, _ = prim.nearest(beside[way][near])
            touch &= np.abs(off_there - own_off[way, near]) < 1e-5
        sharp[near[~touch]] = True
        for i in near[touch]:
            against[i].append(number)
    result["sharp"] = int(sharp.sum())
    kept = np.nonzero(~sharp)[0]
    against = [against[i] for i in kept]
    b, a = b[~sharp], a[~sharp]
    n, d_in, d_out = normal[b], heading[b], heading[a]
    # The kinds of surface each turn may be the work of: two, along a corner between two.
    found = [{kind_of(m) for m in prim.surfaces} for prim in model.primitives]
    found = [found[o] for o in owner[b]]
    contacts = [i for i, numbers in enumerate(against) if numbers]
    result["contacts"] = len(contacts)
    if contacts:
        middle = 0.5 * (start[b[contacts]] + end[b[contacts]])
        within = {shape: model.contains(shape, middle) if closed else np.zeros(len(contacts), dtype=bool)
                  for shape, closed in enumerate(model.closed)}  # fmt: skip
        for place, i in enumerate(contacts):
            layers = [model.primitives[o] for o in (owner[b[i]], *against[i])]
            found[i] = shown_kinds([(prim.surfaces, bool(within[prim.shape][place])) for prim in layers])
    kinds = {
        kind: np.array([kind in here for here in found], dtype=bool)
        for kind in ("glow", "black", "matte", "glass", "half", "rough", "mirror")
    }
    cos_in, cos_out = (d_in * n).sum(axis=1), (d_out * n).sum(axis=1)
    reflected = cos_in * cos_out < 0.0
    mirrored = d_in - 2.0 * cos_in[:, None] * n
    specular = np.abs(cross(mirrored, d_out)) < TURN
    bad = result["bad"]

    def count(name, mask, among=None):
        if mask.any():
            bad[name] = int(mask.sum())
            which = np.nonzero(mask)[0][:5] if among is None else among[mask][:5]
            # The piece that arrives, then where the one that follows it goes.
            result["examples"][name] = np.concatenate([pieces[b[which], :4], pieces[a[which], 2:4]], axis=1)

    # A turn is wrong when none of the surfaces it can have met makes it.
    any_way = kinds["glow"]
    back_any_way = any_way | kinds["matte"] | kinds["rough"]
    count("reflection off the law", reflected & ~specular & ~back_any_way)
    returning = kinds["mirror"] | kinds["glass"] | kinds["half"]
    count("leaves an absorber", reflected & specular & ~returning & ~back_any_way)
    count("passes through an opaque surface", ~reflected & ~(any_way | kinds["glass"] | kinds["half"]))
    refracted = ~reflected & (kinds["glass"] | kinds["half"]) & ~any_way
    if refracted.any():
        r = np.nonzero(refracted)[0]
        mid_in, mid_out = 0.5 * (start[b[r]] + end[b[r]]), 0.5 * (start[a[r]] + end[a[r]])
        sin_in, sin_out = cross(n[r], d_in[r]), cross(n[r], d_out[r])
        # For light of some wavelength. Between two glasses that both disperse the law need not be
        # furthest off at the ends of the spectrum.
        nm = np.linspace(380.0, 780.0, 17)
        off = model.index_at(mid_in, nm) * sin_in - model.index_at(mid_out, nm) * sin_out
        count("refraction off Snell's law", (off.min(axis=0) > TURN) | (off.max(axis=0) < -TURN), r)
        result["refractions"] = int(len(r))
    result["events"] = int(len(b))

    # energy: of what was sent, how much left the scene.
    is_first = ending[from_place] == 0
    sent = flux_start[is_first].sum()
    result["left"] = float(flux_end[leaving].sum() / sent) if sent > 0.0 else 0.0
    result["sent"] = float(sent)
    return result


def used_materials(doc: dict) -> set:
    edges = [v[3] for s in doc["shapes"] for v in s.get("vertices", []) if len(v) == 4]
    return {s[key] for s in doc["shapes"] for key in ("material_id", "surface_id") if key in s} | set(edges)


def lossless(doc: dict) -> bool:
    return all(
        (m["type"] == "glass" and m["absorption"] == 0.0)
        or (m["type"] == "mirror" and m["reflectance"] >= 1.0)
        or m["type"] == "splitter"
        for name, m in doc["materials"].items()
        if name in used_materials(doc)
    )


def check_images(doc, shot, sampling) -> dict:
    out = {"bad": {}}
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, sampling=sampling)
    try:
        session.render_shot(shot)
        light = np.array(session.read_light(), dtype=np.float64)
        pieces = np.array(session.trace_paths(shot, shot.trace.rays), dtype=np.float64)
    finally:
        session.close()
    if not np.isfinite(light).all():
        out["bad"]["light not finite"] = int((~np.isfinite(light)).sum())
    # A pure colour is outside sRGB and has a negative channel there; in XYZ, where light is
    # accumulated, nothing is below zero.
    xyz_light = np.nan_to_num(light) @ np.linalg.inv(np.array(_lpt2d.wxyz_to_rgb())).T
    if xyz_light.min() < -1e-4 * xyz_light.max():
        out["bad"]["light below nothing"] = float(xyz_light.min())
    # What the pieces amount to: each gives its colour times its length inside the frame, per
    # unit of area and per ray, times the light of all the lamps. A shape that shines adds light
    # by its length, which is not worked out here: such scenes are not compared.
    if any(doc["materials"][name]["emission"] > 0.0 for name in used_materials(doc)):
        return out
    start, step = pieces[:, 0:2], pieces[:, 2:4] - pieces[:, 0:2]
    low, high = np.zeros(len(pieces)), np.ones(len(pieces))
    with np.errstate(divide="ignore", invalid="ignore"):
        for axis in (0, 1):
            a, b = (-VIEW - start[:, axis]) / step[:, axis], (VIEW - start[:, axis]) / step[:, axis]
            still = step[:, axis] == 0.0
            inside = np.abs(start[:, axis]) <= VIEW
            low = np.maximum(low, np.where(still, np.where(inside, 0.0, 2.0), np.minimum(a, b)))
            high = np.minimum(high, np.where(still, 1.0, np.maximum(a, b)))
    part = np.clip(high - low, 0.0, None)
    # In a medium that absorbs, light falls along a piece as exp(rate t) from its first colour
    # to its last, every channel alike: what is left on average over the part inside the frame.
    first, last = pieces[:, 4:7].sum(axis=1), pieces[:, 7:10].sum(axis=1)
    fades = (last < first) & (first > 0.0)
    rate = np.where(fades, np.log(np.maximum(last, 1e-30 * first) / np.where(fades, first, 1.0)), 0.0)
    with np.errstate(divide="ignore", invalid="ignore"):
        left = np.exp(rate * low) * np.where(np.abs(rate * part) > 1e-12, np.expm1(rate * part) / (rate * part), 1.0)
    xyz = (pieces[:, 4:7] * (left * part * np.linalg.norm(step, axis=1))[:, None]).sum(axis=0)
    scale = shot.canvas.width / (2.0 * VIEW)
    lamps = sum(light["intensity"] for light in doc["lights"])
    exact = float((np.array(_lpt2d.wxyz_to_rgb()) @ xyz).sum()) * scale * scale * lamps / shot.trace.rays
    if exact > 0.0:
        out["image / pieces"] = float(np.nan_to_num(light).sum()) / exact
        # A line is a pixel wide, so a little of what lies along the frame's edge falls outside.
        if abs(out["image / pieces"] - 1.0) > 0.005:
            out["bad"]["the image does not hold the light of its pieces"] = round(out["image / pieces"], 4)
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scenes", type=int, default=100)
    parser.add_argument("--seed", type=int, default=1, help="the first scene's seed; the rest follow it")
    parser.add_argument("--rays", type=int, default=20_000)
    parser.add_argument("--sampling", choices=("weighted", "standard", "ears"), default="weighted")
    parser.add_argument("--depth", type=int, default=40)
    parser.add_argument("--out", type=Path, default=ROOT / ".scratch" / "stress")
    parser.add_argument("--images", action="store_true", help="save a picture of every scene")
    parser.add_argument("--explain", action="store_true", help="print a few of the offending pieces")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)

    ears = args.sampling == "ears"
    session = _lpt2d.RenderSession(64, 64, sampling="weighted" if ears else args.sampling)
    failed, totals, began = [], {"pieces": 0, "events": 0, "refractions": 0, "zero length": 0, "sharp": 0, "contacts": 0, "unlinked": 0}, time.time()
    worst_end, balance = 0.0, []
    for seed in range(args.seed, args.seed + args.scenes):
        doc = random_scene(seed)
        doc["trace"].update(rays=args.rays, depth=args.depth)
        shot = _lpt2d.load_shot_json_string(json.dumps(doc))
        sampling = session.train_ears(shot) if ears else args.sampling
        pieces = np.array(session.trace_paths(shot, args.rays))
        result = check_paths(doc, shot, pieces)
        # Every ray sets out with the same light: that of white, 1.0025 a channel.
        if "sent" in result and abs(result["sent"] / (1.0025 * args.rays) - 1.0) > 0.01:
            result["bad"]["light sent, per ray"] = round(result["sent"] / args.rays, 4)
        if lossless(doc) and "left" in result:
            balance.append(result["left"])
            if not 0.97 < result["left"] < 1.03:
                result["bad"]["light lost or made in a scene that absorbs nothing"] = round(result["left"], 4)
        doc["trace"].update(rays=200_000, depth=12)
        picture = _lpt2d.load_shot_json_string(json.dumps(doc))
        images = check_images(doc, picture, sampling)
        result["bad"].update(images["bad"])
        result["image / pieces"] = images.get("image / pieces")
        for name in totals:
            totals[name] += result.get(name, 0)
        worst_end = max(worst_end, result.get("worst end", 0.0))
        if args.images:
            big = _lpt2d.RenderSession(512, 512, sampling=sampling)
            doc["canvas"] = {"width": 512, "height": 512}
            doc["trace"].update(rays=1_000_000)
            rendered = big.render_shot(_lpt2d.load_shot_json_string(json.dumps(doc)))
            big.close()
            save_image(str(args.out / f"scene_{seed}.png"), rendered.pixels, 512, 512)
        if result["bad"]:
            failed.append(seed)
            _lpt2d.write_bytes(str(args.out / f"failed_{seed}.json"), json.dumps(doc, indent=1).encode())
            print(f"scene {seed}: {result['bad']}", flush=True)
            if args.explain:
                with np.printoptions(precision=7, suppress=True, linewidth=200):
                    for name, rows in result["examples"].items():
                        print(f"  {name}:\n{rows}")
    session.close()

    print(f"\n{args.scenes} scenes, {totals['pieces']:,} pieces, {totals['events']:,} turns checked "
          f"({totals['refractions']:,} refractions, {totals['contacts']:,} where bodies touch), in {time.time() - began:.0f} s")  # fmt: skip
    print(f"farthest end from its surface: {worst_end:.1e}; pieces of no length: {totals['zero length']}; "
          f"turns left unjudged, at a sharp bend or where two shapes cross: {totals['sharp']}, "
          f"at a repeated point or split: {totals['unlinked']}")  # fmt: skip
    if balance:
        print(f"light given back by the {len(balance)} scenes that absorb nothing: "
              f"{min(balance):.4f} to {max(balance):.4f}")  # fmt: skip
    print(f"failed: {len(failed)} {failed if failed else ''}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
