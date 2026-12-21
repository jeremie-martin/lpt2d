"""Drawing line segments through the HRC ray hierarchy (NumPy model of
src/core/linespace.cpp, without its fixed-point rounding).

lpt2d spends nearly all of its time drawing traced ray segments as blended
quads: cost grows with rays x segment length. Here a segment is instead
deposited onto O(log length) rays of the HRC hierarchy, and one downward pass
(the transpose of the HRC merge, with nothing in the way) turns all deposits
into pixels. That pass costs O(pixels x log) no matter how many segments
there are.

Lines within 45 degrees of vertical go to the hierarchy that runs along rows,
the others to the one that runs along columns. A ray of level L (a power of
two up to `lmax`) and offset D starts at row j * L in column x and ends L rows
later in column x + D.
"""

from __future__ import annotations

import math

import numpy as np

HALF_WIDTH = 1.5  # lpt2d quad half-width in pixels (uThickness)


def quad_profile(d):
    """lpt2d's line cross-section: 1 - smoothstep(0.5, 1, |d| / HALF_WIDTH)."""
    t = np.clip((np.abs(d) / HALF_WIDTH - 0.5) / 0.5, 0, 1)
    return 1 - t * t * (3 - 2 * t)


PROFILE_AREA = 2 * HALF_WIDTH * 0.75  # integral of quad_profile


def reference(segments, height, width):
    """What lpt2d's rasteriser draws: the profile sampled at pixel centres."""
    ys, xs = np.mgrid[0:height, 0:width] + 0.5
    out = np.zeros((height, width))
    for x0, y0, x1, y1, w in segments:
        dx, dy = x1 - x0, y1 - y0
        length = math.hypot(dx, dy)
        if length < 1e-3:
            continue
        t = ((xs - x0) * dx + (ys - y0) * dy) / length
        d = ((xs - x0) * dy - (ys - y0) * dx) / length
        out += w * quad_profile(d) * ((t >= 0) & (t <= length))
    return out


class Hierarchy:
    """Deposits and downward pass for lines running along axis 0."""

    def __init__(self, rows, cols, lmax):
        self.lmax = lmax
        self.rows = -(-rows // lmax) * lmax  # whole top-level blocks
        self.cols = cols
        self.levels = {}
        L = 1
        while L <= lmax:
            self.levels[L] = np.zeros((2 * L + 1, self.rows // L, cols))
            L *= 2

    def _put(self, L, r, xs, xe, w):
        """Ray from column xs at row r to column xe at row r + L, each end
        going to the nearest column."""
        x = min(max(math.floor(xs + 0.5), 0), self.cols - 1)
        e = min(max(math.floor(xe + 0.5), 0), self.cols - 1)
        self.levels[L][min(max(e - x, -L), L) + L, r // L, x] += w

    def deposit(self, x0, y0, x1, y1, w):
        """Segment with |dx| <= |dy|, in pixel coordinates (axis 0 is y).

        Rows are covered whole, and only those whose centre the segment
        reaches: segments end as hard as lpt2d's quads, which are sampled at
        pixel centres.
        """
        if y0 > y1:
            x0, y0, x1, y1 = x1, y1, x0, y0
        s = (x1 - x0) / (y1 - y0)
        w = w * math.sqrt(1 + s * s)  # line length per row

        def col(y):  # column index at row boundary y
            return x0 + s * (y - y0) - 0.5

        r, end = math.ceil(y0 - 0.5), math.floor(y1 - 0.5) + 1
        while r < end:
            L = self.lmax
            while r % L or r + L > end:
                L //= 2
            self._put(L, r, col(r), col(r + L), w)
            r += L

    def pixels(self, centre):
        """Downward pass: every ray hands its weight to its two halves. The
        single-row rays are then widened, each at right angles to itself."""
        L = self.lmax
        g = self.levels[L]
        while L > 1:
            c = L // 2
            below = self.levels[c].copy()
            for D in range(-L, L + 1):
                for a in (D // 2, (D + 1) // 2):
                    first = 0.5 * g[D + L]
                    below[a + c, 0::2] += first
                    # second half starts `a` columns over
                    below[D - a + c, 1::2] += _shift(first, 0, a)
            g, L = below, c
        out = np.zeros((self.rows, self.cols))
        for D in (-1, 0, 1):
            # A ray of offset D covers half of its start cell and half of the
            # cell D columns over.
            cells = 0.5 * (g[D + 1] + _shift(g[D + 1], 0, D))
            # It runs along (D, 1), so its neighbours sit along (1, -D): twice
            # as far (squared) for a diagonal ray, which gets half the weight.
            edge = (1 - centre) / 2 * (1 if D == 0 else 0.5)
            out += (1 - 2 * edge) * cells
            out += edge * (_shift(cells, -D, 1) + _shift(cells, D, -1))
        return out


def _shift(a, rows, cols):
    """`a` moved by (rows, cols), zero where nothing moves in."""
    out = np.zeros_like(a)
    h, w = a.shape
    src_r = slice(max(0, -rows), h - max(0, rows))
    dst_r = slice(max(0, rows), h - max(0, -rows))
    src_c = slice(max(0, -cols), w - max(0, cols))
    dst_c = slice(max(0, cols), w - max(0, -cols))
    out[dst_r, dst_c] = a[src_r, src_c]
    return out


CENTRE = 0.6  # kKernelCentre in src/core/linespace.cpp


def draw(segments, height, width, lmax=16, centre=CENTRE):
    """Image of unit-area lines through both hierarchies."""
    along_y = Hierarchy(height, width, lmax)
    along_x = Hierarchy(width, height, lmax)
    for x0, y0, x1, y1, w in segments:
        if abs(x1 - x0) <= abs(y1 - y0):
            if y0 != y1:
                along_y.deposit(x0, y0, x1, y1, w)
        else:
            along_x.deposit(y0, x0, y1, x1, w)
    return along_y.pixels(centre)[:height] + along_x.pixels(centre)[:width].T


def psnr(a, b):
    peak = b.max()
    return 10 * math.log10(peak * peak / ((a - b) ** 2).mean())


if __name__ == "__main__":
    # The centre weight was chosen on the authored scenes (compare_linespace.py).
    # Random segments in linear light, as here, prefer more widening.
    rng = np.random.default_rng(1)
    H, W = 192, 256
    for count in (400, 20000):
        segs = []
        for _ in range(count):
            x0, x1 = rng.uniform(2, W - 2, 2)
            y0, y1 = rng.uniform(2, H - 2, 2)
            segs.append((x0, y0, x1, y1, rng.uniform(0.2, 1)))
        ref = reference(segs, H, W)
        for centre in (0.4, CENTRE, 0.8):
            image = draw(segs, H, W, centre=centre) * PROFILE_AREA
            print(
                f"{count} random segments, centre {centre}: energy ratio {image.sum() / ref.sum():.4f}, "
                f"PSNR {psnr(image, ref):.1f} dB"
            )
