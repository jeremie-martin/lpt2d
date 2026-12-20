"""Drawing line segments through the HRC ray hierarchy (NumPy prototype).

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
        """Ray from column xs at row r to column xe at row r + L, split linearly
        between the neighbouring integer columns at both ends. (The GPU picks
        one of them at random with these weights.)"""
        g = self.levels[L]
        a, b = math.floor(xs), math.floor(xe)
        fa, fb = xs - a, xe - b
        for x, wx in ((a, 1 - fa), (a + 1, fa)):
            for e, we in ((b, 1 - fb), (b + 1, fb)):
                if wx * we == 0:
                    continue
                xc = min(max(x, 0), self.cols - 1)
                ec = min(max(e, 0), self.cols - 1)
                D = min(max(ec - xc, -L), L)
                g[D + L, r // L, xc] += w * wx * we

    def deposit(self, x0, y0, x1, y1, w):
        """Segment with |dx| <= |dy|, in pixel coordinates (axis 0 is y)."""
        if y0 > y1:
            x0, y0, x1, y1 = x1, y1, x0, y0
        s = (x1 - x0) / (y1 - y0)
        w = w * math.sqrt(1 + s * s)  # line length per row
        col = lambda y: x0 + s * (y - y0) - 0.5
        ia, ib = math.ceil(y0), math.floor(y1)
        if ia > ib:  # inside one row
            r = math.floor(y0)
            self._put(1, r, col(r), col(r + 1), w * (y1 - y0))
            return
        if ia > y0:
            self._put(1, ia - 1, col(ia - 1), col(ia), w * (ia - y0))
        if y1 > ib and ib < self.rows:
            self._put(1, ib, col(ib), col(ib + 1), w * (y1 - ib))
        r = ia
        while r < ib:
            L = self.lmax
            while r % L or r + L > ib:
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


def draw(segments, height, width, lmax=64):
    """Image of thin (unit-area) lines through both hierarchies."""
    along_y = Hierarchy(height, width, lmax)
    along_x = Hierarchy(width, height, lmax)
    for x0, y0, x1, y1, w in segments:
        if abs(x1 - x0) <= abs(y1 - y0):
            if y0 != y1:
                along_y.deposit(x0, y0, x1, y1, w)
        else:
            along_x.deposit(y0, x0, y1, x1, w)
    return along_y.pixels()[:height] + along_x.pixels()[:width].T


def widen(image, kernel):
    """Convolve with a small 2D kernel (zero padding)."""
    k = kernel.shape[0] // 2
    padded = np.pad(image, k)
    out = np.zeros_like(image)
    for dy in range(-k, k + 1):
        for dx in range(-k, k + 1):
            out += kernel[dy + k, dx + k] * padded[k + dy : k + dy + image.shape[0], k + dx : k + dx + image.shape[1]]
    return out


def gaussian_kernel(sigma, radius=3):
    r = np.arange(-radius, radius + 1)
    g = np.exp(-(r**2) / (2 * sigma * sigma))
    k = np.outer(g, g)
    return k / k.sum()


def psnr(a, b):
    peak = b.max()
    return 10 * math.log10(peak * peak / ((a - b) ** 2).mean())


if __name__ == "__main__":
    rng = np.random.default_rng(1)
    H, W = 192, 256
    segs = []
    for _ in range(400):
        x0, x1 = rng.uniform(2, W - 2, 2)
        y0, y1 = rng.uniform(2, H - 2, 2)
        segs.append((x0, y0, x1, y1, rng.uniform(0.2, 1)))
    ref = reference(segs, H, W)
    thin = draw(segs, H, W) * PROFILE_AREA
    print(f"energy ratio (hierarchy / lpt2d): {thin.sum() / ref.sum():.4f}")
    for sigma in (0.5, 0.6, 0.7, 0.8, 0.9):
        print(f"gaussian sigma {sigma}: PSNR {psnr(widen(thin, gaussian_kernel(sigma)), ref):.1f} dB")
