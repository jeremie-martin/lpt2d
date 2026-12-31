"""The measures of a picture in NumPy: what each means, written from its definition in
docs/FRAME_ANALYSIS.md in double precision, however slow. The tests hold the GPU's
(src/shaders/measure.comp) to them: change both together.

A picture is (height, width, 3) of sRGB as displayed, 0 to 1. A region is (height, width) of bool.
"""

from __future__ import annotations

import math

import numpy as np

LUMINANCE = np.array([0.2126, 0.7152, 0.0722])


def codes(image: np.ndarray) -> np.ndarray:
    """A picture of 0 to 1 as 8-bit codes."""
    return np.round(np.clip(image, 0.0, 1.0) * 255.0).astype(np.uint8)


def to_linear(image: np.ndarray) -> np.ndarray:
    return np.where(image <= 0.04045, image / 12.92, ((image + 0.055) / 1.055) ** 2.4)


def lightness(image: np.ndarray) -> np.ndarray:
    """CIE L*, 0 to 100."""
    y = to_linear(image) @ LUMINANCE
    return np.where(y > 216.0 / 24389.0, 116.0 * np.cbrt(y) - 16.0, y * 24389.0 / 27.0)


def grey_of(level: np.ndarray | float) -> np.ndarray:
    """The sRGB value of a grey of that L*: `lightness` backwards."""
    level = np.asarray(level, dtype=np.float64)
    y = np.where(level > 8.0, ((level + 16.0) / 116.0) ** 3, level * 27.0 / 24389.0)
    return np.where(y <= 0.0031308, 12.92 * y, 1.055 * np.maximum(y, 1e-9) ** (1.0 / 2.4) - 0.055)


def oklab(image: np.ndarray) -> np.ndarray:
    """Ottosson's Oklab: black is (0, 0, 0) and white (1, 0, 0)."""
    return linear_oklab(to_linear(image))


def linear_oklab(rgb: np.ndarray) -> np.ndarray:
    lms = rgb @ np.transpose(
        [
            [0.4122214708, 0.5363325363, 0.0514459929],
            [0.2119034982, 0.6806995451, 0.1073969566],
            [0.0883024619, 0.2817188376, 0.6299787005],
        ]
    )
    return np.cbrt(lms) @ np.transpose(
        [
            [0.2104542553, 0.7936177850, -0.0040720468],
            [1.9779984951, -2.4285922050, 0.4505937099],
            [0.0259040371, 0.7827717662, -0.8086757660],
        ]
    )


def ranked(values: np.ndarray, percent: int) -> float:
    """The percentile by nearest rank: the least value that at least that many % are at or below."""
    ordered = np.sort(values, axis=None)
    if not ordered.size:
        return math.nan
    return float(ordered[max(1, -(-percent * ordered.size // 100)) - 1])


def tone(image: np.ndarray, region: np.ndarray | None = None) -> dict:
    seen = image[region] if region is not None else image.reshape(-1, 3)
    exact = lightness(seen)
    level = np.round(exact, 2)
    if not level.size:
        names = ("mean", "deviation", "p1", "p5", "p50", "p95", "p99", "clipped", "dark")
        return {**dict.fromkeys(names, math.nan), "histogram": np.zeros(100, dtype=int)}
    return {
        "mean": level.mean(),
        "deviation": level.std(),
        **{f"p{p}": ranked(level, p) for p in (1, 5, 50, 95, 99)},
        "clipped": (seen >= 1.0).any(axis=-1).mean(),
        "dark": (exact < 5.0).mean(),
        "histogram": np.histogram(exact, bins=np.append(np.arange(100), 101.0))[0],
    }


def color(image: np.ndarray, region: np.ndarray | None = None) -> dict:
    seen = image[region] if region is not None else image.reshape(-1, 3)
    _, a, b = oklab(seen).T
    chroma = np.hypot(a, b)
    if not chroma.size:
        names = ("chroma", "chroma_p95", "colorfulness")
        return {**dict.fromkeys(names, math.nan), "hues": np.full(36, math.nan)}
    turn = np.arctan2(b, a) / (2.0 * np.pi) % 1.0
    # A pixel counts by its chroma to the nearest 0.0005: a grey, which has none but for the digits
    # of the matrices, has no hue.
    weight = np.floor(chroma * 2000.0 + 0.5)
    hues = np.bincount((turn * 36).astype(int) % 36, weight, minlength=36)
    red, green, blue = 255.0 * seen.T
    rg, yb = red - green, 0.5 * (red + green) - blue
    return {
        "chroma": chroma.mean(),
        "chroma_p95": ranked(chroma, 95),
        "hues": hues / max(hues.sum(), 1e-12),
        "colorfulness": np.hypot(rg.std(), yb.std()) + 0.3 * np.hypot(rg.mean(), yb.mean()),
    }


# A band is what a picture loses when a gaussian twice as wide replaces another. It answers most to
# a sine wave of PERIOD times the narrower one's standard deviation, by PEAK, and is divided by it.
PERIOD = math.pi * math.sqrt(6.0 / math.log(4.0))
PEAK = 3.0 / 4.0 ** (4.0 / 3.0)


def answer(octaves: float) -> float:
    """How much of a sine wave a band shows, whose period is 2^octaves times the band's size."""
    x = math.log(4.0) / 3.0 / 4.0**octaves
    return (math.exp(-x) - math.exp(-4.0 * x)) / PEAK


def smoothed(values: np.ndarray, sigma: float) -> np.ndarray:
    """Blurred by a gaussian of `sigma` pixels, exactly; mirrored beyond its borders. A pixel being
    the mean over its square, of variance 1/12, that much of the blur is already there."""
    height, width = values.shape
    tile = np.block([[values, values[:, ::-1]], [values[::-1], values[::-1, ::-1]]])
    f2 = np.fft.fftfreq(2 * height)[:, None] ** 2 + np.fft.rfftfreq(2 * width)[None] ** 2
    kernel = np.exp(-2.0 * np.pi**2 * (sigma**2 - 1.0 / 12.0) * f2)
    return np.fft.irfft2(np.fft.rfft2(tile) * kernel, s=tile.shape)[:height, :width]


def mean_around(parts: list, inside: np.ndarray, sigma: float) -> tuple[np.ndarray, list]:
    """The share of the region in the blur about each pixel, and the mean of each part over what of
    the region is there: a part is its values, and the least and the most they can be."""
    share = smoothed(inside, sigma)
    return share, [
        np.clip(smoothed(values * inside, sigma) / np.maximum(share, 1e-12), least, most)
        for values, least, most in parts
    ]


def detail(image: np.ndarray, region: np.ndarray | None = None) -> dict:
    inside = np.ones(image.shape[:2]) if region is None else region.astype(np.float64)
    _, a, b = np.moveaxis(oklab(image), -1, 0)
    parts = [(lightness(image), 0.0, 100.0), (a, -0.5, 0.5), (b, -0.5, 0.5)]
    height = image.shape[0]
    out = {"size": [], "lightness": [], "color": []}
    size = 1.0
    while size * height >= 4.0:
        sigma = size * height / PERIOD
        share, fine = mean_around(parts, inside, sigma)
        share_coarse, coarse = mean_around(parts, inside, 2.0 * sigma)
        # Each place counts by the share of the region in its finer mean.
        weight = np.where(np.minimum(share, share_coarse) > 1e-12, share, 0.0)
        squares = [
            np.sum(weight * (f - c) ** 2) / np.sum(weight)
            for f, c in zip(fine, coarse, strict=True)
        ]
        out["size"].append(size)
        out["lightness"].append(math.sqrt(squares[0]) / PEAK)
        out["color"].append(math.sqrt(squares[1] + squares[2]) / PEAK)
        size *= 0.5
    return out


CLEAR, BACK, WIDEST = 10.0, 5.0, 0.03  # L*, L*, heights


def edge_widths(image: np.ndarray, region: np.ndarray | None = None) -> tuple:
    """The clear edges: the width of each in pixels, the length of it each stands for, and where."""
    level = lightness(image)
    height, width = level.shape
    reach = max(2, math.ceil(WIDEST * height * math.sqrt(2.0)))

    def at(p):
        if not (0 <= p[0] < height and 0 <= p[1] < width):
            return None
        return level[p] if region is None or region[p] else None

    def go(p, way, n):
        return (p[0] + n * way[0], p[1] + n * way[1])

    def profile(start, way, steps):
        """The lightness from `start` on, as far as it goes."""
        values = []
        for i in range(steps):
            v = at(go(start, way, i))
            if v is None:
                break
            values.append(v)
        return values

    def crossing(values, goal, rising):
        """Where a profile first gets to a level, between two of its pixels; None if it does not."""
        for i, v in enumerate(values):
            if (v >= goal) if rising else (v <= goal):
                return i - (v - goal) / (v - values[i - 1]) if i else 0.0
        return None

    def along(p, way):
        """Width, foot and top of the edge between a pixel and the next, or None."""
        q = go(p, way, 1)
        if at(p) is None or at(q) is None or at(p) == at(q):
            return None
        back = (-way[0], -way[1])
        low_side, high_side = (p, back), (q, way)
        if at(p) > at(q):
            low_side, high_side = high_side, low_side
        window = 2
        while True:
            falling, rising = profile(*low_side, window), profile(*high_side, window)
            # A rise ends where it has gone back.
            turns = []
            for values, sign in ((falling, -1.0), (rising, 1.0)):
                turns.append(False)
                best = values[0]
                for i, v in enumerate(values):
                    if sign * (best - v) > BACK:
                        del values[i:]
                        turns[-1] = True
                        break
                    best = max(best, v) if sign > 0 else min(best, v)
            low, high = min(falling), max(rising)
            rise, middle = high - low, 0.5 * (low + high)
            if rise >= CLEAR and falling[0] < middle <= rising[0]:
                foot, top = low + 0.1 * rise, high - 0.1 * rise
                down = crossing([rising[0], *falling], foot, False)
                up = crossing([falling[0], *rising], top, True)
                assert down is not None and up is not None
                width = down + up - 1.0
                # Past its 10 and its 90 % it stays level for half its width, or turns back.
                if all(
                    turned or far - 1.0 + 0.5 * width <= len(values) - 0.5
                    for far, values, turned in zip(
                        (down, up), (falling, rising), turns, strict=True
                    )
                ):
                    return width, foot, top
            if window >= reach:
                return None
            window = min(2 * window, reach)

    def across(p, way, foot, top):
        """The same edge's width the other way, between the same levels; infinite if out of reach."""
        ways = (way, (-way[0], -way[1]))
        v = at(p)
        if foot < v < top:
            far, ends = 0.0, []
            for w in ways:
                values = profile(p, w, reach + 1)
                up, down = crossing(values, top, True), crossing(values, foot, False)
                found = [(t, goal) for t, goal in ((up, top), (down, foot)) if t is not None]
                t, end = min(found) if found else (len(values) - 1, values[-1])
                far += t
                ends.append(end)
            change = abs(ends[0] - ends[1])
            return (top - foot) * far / change if change > 0.0 else math.inf
        rising = v <= foot
        goal, start = (top, foot) if rising else (foot, top)
        best = math.inf, math.inf
        for w in ways:
            values = profile(p, w, reach + 1)
            t = crossing(values, goal, rising)
            if t is not None and (best[0] == math.inf or math.ceil(t) < math.ceil(best[0])):
                last = math.ceil(t)
                back = crossing(values[last::-1], start, not rising)
                best = t, t - (last - back)
        return best[1]

    widths, lengths, places = [], [], []
    for row in range(height):
        for column in range(width):
            p = (row, column)
            for way in ((0, 1), (1, 0)):
                found = along(p, way)
                if found is None:
                    continue
                w, foot, top = found
                other = across(p, (way[1], way[0]), foot, top)
                squareness = 1.0 / math.hypot(1.0, w / other)
                if w * squareness <= WIDEST * height:
                    widths.append(w * squareness)
                    lengths.append(squareness)
                    places.append(p)
    return np.array(widths), np.array(lengths), np.array(places, dtype=int).reshape(-1, 2)


def edges(image: np.ndarray, region: np.ndarray | None = None) -> dict:
    height, width = image.shape[:2]
    widths, lengths, places = edge_widths(image, region)
    rows = min(32, height)
    columns = max(1, min(width, math.floor(width * rows / height + 0.5)))
    held, marked = np.zeros((2, rows, columns), dtype=bool)
    inside = np.argwhere(np.ones((height, width), bool) if region is None else region)
    for cells, where in ((held, inside), (marked, places)):
        cells[where[:, 0] * rows // height, where[:, 1] * columns // width] = True
    out = {"share": marked.sum() / held.sum() if held.any() else math.nan}
    order = np.argsort(widths)
    passed = np.cumsum(lengths[order])
    for p in (10, 50, 90):
        rank = np.searchsorted(passed, p / 100.0 * passed[-1]) if len(widths) else 0
        out[f"p{p}"] = widths[order][rank] / height if len(widths) else math.nan
    return out


HOLD_ROWS = 180
FAR = HOLD_ROWS // 10  # a tenth of the height


def area(values: np.ndarray) -> np.ndarray:
    """Mean over each cell, including each fraction of a pixel it covers."""
    height, width = values.shape[:2]
    columns = max(1, math.floor(width * HOLD_ROWS / height + 0.5))

    def rows(a, n):
        count = len(a)
        out = []
        for i in range(n):
            start, end = i * count, (i + 1) * count
            j = np.arange(start // n, -(-end // n))
            weight = np.minimum(end, (j + 1) * n) - np.maximum(start, j * n)
            out.append(np.average(a[j], axis=0, weights=weight))
        return np.array(out)

    return rows(rows(values, HOLD_ROWS).swapaxes(0, 1), columns).swapaxes(0, 1)


def hold_grid(image: np.ndarray) -> np.ndarray:
    return linear_oklab(area(to_linear(image)))


def steps(lab: np.ndarray) -> np.ndarray:
    """Largest Oklab difference across four rows' distance. Repeat the last value at a border."""

    def shift(a, y, x):
        h, w = a.shape[:2]
        return a[np.clip(np.arange(h) + y, 0, h - 1)[:, None], np.clip(np.arange(w) + x, 0, w - 1)]

    mean = np.mean([shift(lab, y, x) for y in (-1, 0, 1) for x in (-1, 0, 1)], axis=0)

    def sample(y, x):
        # Bilinear between the four nearest samples.
        i, j = math.floor(y), math.floor(x)
        return sum(
            (1 - abs(y - row)) * (1 - abs(x - col)) * shift(mean, row, col)
            for row in (i, i + 1)
            for col in (j, j + 1)
        )

    d = math.sqrt(2)
    return np.maximum.reduce(
        [
            np.linalg.norm(sample(y, x) - sample(-y, -x), axis=-1)
            for y, x in ((2, 0), (0, 2), (d, d), (d, -d))
        ]
    )


def hold(image: np.ndarray, region: np.ndarray | None = None) -> tuple[dict, np.ndarray]:
    lab = hold_grid(image)
    crisp = steps(lab) >= 0.12
    lit = np.clip((lab[..., 0] - 0.25) / (0.35 - 0.25), 0, 1)
    # Squared distance, minimised over the columns and rows in turn.
    squared = np.where(crisp, 0, FAR**2)
    for axis in (1, 0):
        padded = np.pad(squared, FAR, constant_values=FAR**2)
        squared = np.minimum.reduce(
            [np.roll(padded, i, axis)[FAR:-FAR, FAR:-FAR] + i**2 for i in range(-FAR, FAR + 1)]
        )
    adrift = lit * np.sqrt(squared) / FAR
    weight = np.ones_like(lit) if region is None else area(region)

    def share(values):
        return np.average(values, weights=weight) if weight.any() else math.nan

    return {"adrift": share(adrift), "crisp": share(crisp)}, np.where(weight > 0, adrift, np.nan)


def separation(image: np.ndarray, region: np.ndarray) -> dict:
    height, width = region.shape
    lab = oklab(image)
    radius = max(1.0, 0.01 * height)
    far = int(radius)
    y, x = np.mgrid[-far : far + 1, -far : far + 1]
    disc = np.argwhere(x**2 + y**2 <= radius**2) - far
    padded = np.pad(region, 1, constant_values=True)
    inner = padded[2:, 1:-1] & padded[:-2, 1:-1] & padded[1:-1, 2:] & padded[1:-1, :-2]
    away = []
    for p in np.argwhere(region & ~inner):
        q = p + disc
        q = q[(q >= 0).all(axis=1) & (q[:, 0] < height) & (q[:, 1] < width)]
        near, within = lab[q[:, 0], q[:, 1]], region[q[:, 0], q[:, 1]]
        away.append(np.linalg.norm(near[within].mean(axis=0) - near[~within].mean(axis=0)))
    return {f"p{p}": ranked(np.array(away), p) for p in (10, 50, 90)}


def against(image: np.ndarray, other: np.ndarray, region: np.ndarray | None = None) -> dict:
    away = np.linalg.norm(oklab(image) - oklab(other), axis=-1)
    if region is not None:
        away = away[region]
    return {
        "rms": math.sqrt(np.mean(away**2)) if away.size else math.nan,
        "p95": ranked(away, 95),
        "p99": ranked(away, 99),
    }
