"""Drawing line segments through the HRC ray hierarchy (NumPy model of
src/core/linespace.cpp, with the random rounding replaced by its average).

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
        """Ray from column xs at row r to column xe at row r + L.

        The GPU rounds both ends with one random number u, in opposite senses:
        start = floor(xs + u), end = floor(xe + 1 - u). That keeps the expected
        position exact at every row with the least spread. Here every outcome
        of u is deposited with its probability, which is what the GPU's
        deposits average to.
        """
        g = self.levels[L]
        a, b = math.floor(xs), math.floor(xe)
        up_a, up_b = 1 - (xs - a), xe - b  # start steps up for u >= up_a, end for u <= up_b
        cuts = sorted({0.0, 1.0, up_a, up_b})
        for u0, u1 in zip(cuts[:-1], cuts[1:], strict=True):
            u = 0.5 * (u0 + u1)
            x = min(max(a + (u >= up_a), 0), self.cols - 1)
            e = min(max(b + (u <= up_b), 0), self.cols - 1)
            D = min(max(e - x, -L), L)
            g[D + L, r // L, x] += w * (u1 - u0)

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

    def pixels(self):
        """Downward pass: every ray hands its weight to its two halves."""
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
                    shifted = np.zeros_like(first)
                    if a >= 0:
                        shifted[:, a:] = first[:, : self.cols - a]
                    else:
                        shifted[:, :a] = first[:, -a:]
                    below[D - a + c, 1::2] += shifted
            g, L = below, c
        out = np.zeros((self.rows, self.cols))
        for D in (-1, 0, 1):
            out += 0.5 * g[D + 1]
            if D == 0:
                out += 0.5 * g[1]
            elif D == 1:
                out[:, 1:] += 0.5 * g[2][:, :-1]
            else:
                out[:, :-1] += 0.5 * g[0][:, 1:]
        return out


CENTRE = 0.65  # kKernelCentre in src/core/linespace.cpp


def widen_across(image, centre):
    """Share 1 - centre of each cell between its two neighbours along axis 1."""
    out = centre * image
    edge = (1 - centre) / 2
    out[:, 1:] += edge * image[:, :-1]
    out[:, :-1] += edge * image[:, 1:]
    return out


def draw(segments, height, width, lmax=16, centre=CENTRE):
    """Image of unit-area lines through both hierarchies, each widened across
    its rays only: widening along them would carry light past segment ends."""
    along_y = Hierarchy(height, width, lmax)
    along_x = Hierarchy(width, height, lmax)
    for x0, y0, x1, y1, w in segments:
        if abs(x1 - x0) <= abs(y1 - y0):
            if y0 != y1:
                along_y.deposit(x0, y0, x1, y1, w)
        else:
            along_x.deposit(y0, x0, y1, x1, w)
    return (
        widen_across(along_y.pixels()[:height], centre)
        + widen_across(along_x.pixels()[:width], centre).T
    )


def psnr(a, b):
    peak = b.max()
    return 10 * math.log10(peak * peak / ((a - b) ** 2).mean())


if __name__ == "__main__":
    # The centre weight was chosen on the authored scenes (compare_linespace.py),
    # where 0.6-0.7 is best. Random segments in linear light, as here, would
    # prefer a little more widening.
    rng = np.random.default_rng(1)
    H, W = 192, 256
    for count in (400, 20000):
        segs = []
        for _ in range(count):
            x0, x1 = rng.uniform(2, W - 2, 2)
            y0, y1 = rng.uniform(2, H - 2, 2)
            segs.append((x0, y0, x1, y1, rng.uniform(0.2, 1)))
        ref = reference(segs, H, W)
        for centre in (0.5, CENTRE, 0.8):
            image = draw(segs, H, W, centre=centre) * PROFILE_AREA
            print(
                f"{count} random segments, centre {centre}: energy ratio {image.sum() / ref.sum():.4f}, "
                f"PSNR {psnr(image, ref):.1f} dB"
            )
