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
        for u0, u1 in zip(cuts[:-1], cuts[1:]):
            u = 0.5 * (u0 + u1)
            x = min(max(a + (u >= up_a), 0), self.cols - 1)
            e = min(max(b + (u <= up_b), 0), self.cols - 1)
            D = min(max(e - x, -L), L)
            g[D + L, r // L, x] += w * (u1 - u0)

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


def draw(segments, height, width, lmax=16):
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


def plus_kernel(centre):
    """Centre tap and its four neighbours, summing to one."""
    edge = (1 - centre) / 4
    return np.array([[0, edge, 0], [edge, centre, edge], [0, edge, 0]])


def fit_kernel(lines=60, size=96, seed=0):
    """Non-negative 5x5 kernel (8-fold symmetric, unit sum) that best maps
    hierarchy lines to lpt2d's quad cross-section, over all directions.

    Negative taps would fit better (RMS 0.035 against 0.044 of the peak) but
    leave dark fringes beside very bright beams. The best non-negative kernel
    turns out to use only the centre and its four neighbours; its centre tap
    is kKernelCentre in src/core/linespace.cpp.
    """
    rng = np.random.default_rng(seed)
    taps = [(0, 0), (0, 1), (1, 1), (0, 2), (1, 2), (2, 2)]

    def tap_kernel(i, j):
        k = np.zeros((5, 5))
        for sy in (-1, 1):
            for sx in (-1, 1):
                k[2 + sy * i, 2 + sx * j] = k[2 + sy * j, 2 + sx * i] = 1
        return k

    kernels = [tap_kernel(i, j) for i, j in taps]
    inner = np.s_[16 : size - 16, 16 : size - 16]
    A, y = [], []
    for _ in range(lines):
        angle = rng.uniform(0, math.pi)
        cx, cy = rng.uniform(size / 2 - 8, size / 2 + 8, 2)
        reach = (size / 2 - 10) / max(abs(math.cos(angle)), abs(math.sin(angle)))
        dx, dy = reach * math.cos(angle), reach * math.sin(angle)
        seg = [(cx - dx, cy - dy, cx + dx, cy + dy, 1.0)]
        thin = draw(seg, size, size) * PROFILE_AREA
        A.append(np.stack([widen(thin, k)[inner].ravel() for k in kernels], 1))
        y.append(reference(seg, size, size)[inner].ravel())
    A, y = np.concatenate(A), np.concatenate(y)
    # Unit sum as a heavily weighted extra equation; non-negativity by trying every support.
    weight = 1e3
    A1 = np.vstack([A, weight * np.array([k.sum() for k in kernels])])
    y1 = np.append(y, weight)
    best = None
    for support in range(1, 1 << len(taps)):
        idx = [i for i in range(len(taps)) if support >> i & 1]
        c = np.linalg.lstsq(A1[:, idx], y1, rcond=None)[0]
        if (c < 0).any():
            continue
        err = ((A1[:, idx] @ c - y1) ** 2).sum()
        if best is None or err < best[0]:
            full = np.zeros(len(taps))
            full[idx] = c
            best = (err, full)
    coeffs = best[1]
    rms = math.sqrt(((A @ coeffs - y) ** 2).mean())
    return dict(zip(taps, coeffs)), rms


def psnr(a, b):
    peak = b.max()
    return 10 * math.log10(peak * peak / ((a - b) ** 2).mean())


if __name__ == "__main__":
    coeffs, rms = fit_kernel()
    print("non-negative kernel taps:", {k: round(float(v), 4) for k, v in coeffs.items()})
    print(f"RMS error on single lines: {rms:.4f} of the line's peak")

    rng = np.random.default_rng(1)
    H, W = 192, 256
    kernel = plus_kernel(coeffs[(0, 0)])
    for count in (400, 20000):
        segs = []
        for _ in range(count):
            x0, x1 = rng.uniform(2, W - 2, 2)
            y0, y1 = rng.uniform(2, H - 2, 2)
            segs.append((x0, y0, x1, y1, rng.uniform(0.2, 1)))
        ref = reference(segs, H, W)
        thin = draw(segs, H, W) * PROFILE_AREA
        print(
            f"{count} random segments: energy ratio {thin.sum() / ref.sum():.4f}, "
            f"PSNR {psnr(widen(thin, kernel), ref):.1f} dB"
        )
