"""ACES 2 SDR Rec.709 output transform for _render.shown, in linear RGB.

OpenColorIO 2.5.0 (BSD-3-Clause, notice in src/shaders/aces2.glsl).
The reference's two small hue tables are shared with the shader. Independent
OCIO CPU values in test_look.py also check these and the colour conversions.
"""

from pathlib import Path

import numpy as np

_TABLE = Path(__file__).resolve().parents[1] / "src/core/aces2.inc"
HUE, LIGHTNESS, COLOUR, GAMMA, REACH = np.loadtxt(
    _TABLE,
    delimiter=",",
    skiprows=2,
    usecols=range(5),
    converters=lambda x: float(x[:-1]),
    unpack=True,
)
EXP = 1.13705599


def _toe(x, limit, k, b):
    b = np.maximum(b, 0.001)
    a = np.hypot(k, b)
    v = x * (limit + a) / (limit + b)
    return np.where(x > limit, x, (v - a + np.sqrt(np.maximum(0, (v - a) ** 2 + 4 * b * v))) / 2)


def _gamut(j, m, hue, reach):
    cj, cm, gamma = (np.interp(hue, HUE, column) for column in (LIGHTNESS, COLOUR, GAMMA))
    focus = cj + (34.096539 - cj) * np.minimum(1, 1.3 - cj / 100)
    boost = np.maximum(0, np.log10(0.7 * (100 - cj) / np.maximum(1e-4, 100 - j)))
    gain = 135 * (1 + boost**2)

    def intersect(lightness, colour):
        scaled = colour / gain
        below = lightness < focus
        a = scaled / focus
        b = np.where(below, 1 - scaled, 1 + scaled + 100 * a)
        c = np.where(below, lightness, 100 * scaled + lightness)
        return 2 * c / (b + np.sqrt(b**2 + np.where(below, 4, -4) * a * c))

    x, pivot = intersect(j, m), intersect(cj, cm)
    slope = np.where(x < focus, x, 100 - x) * (x - focus) / (focus * gain)
    low = pivot * (x / pivot) ** (1 / 1.14) / (cj / cm - slope)
    high = cm * (100 - pivot) * ((100 - x) / (100 - pivot)) ** gamma / (slope * cm + 100 - cj)
    width = 0.12 * cm
    boundary = np.minimum(low, high) - width / 6 * np.maximum(1 - abs(low - high) / width, 0) ** 3
    far = 100 * (x / 100) ** (1 / EXP) / (100 / reach - slope)
    start = np.maximum(boundary / far, 0.75) * boundary
    mask = (start < boundary) & (m > start)
    scale = (
        (far[mask] - start[mask]) * (boundary[mask] - start[mask]) / (far[mask] - boundary[mask])
    )
    delta = m[mask] - start[mask]
    m[mask] = start[mask] + delta / (1 + delta / scale)
    valid = (boundary > 0) & (m > 0)
    return np.where(valid, x + m * slope, j), np.where(valid, m, 0)


def aces2(rgb):
    ap1 = rgb.reshape(-1, 3) @ [
        [0.613097402, 0.0701937225, 0.0206155929],
        [0.339523146, 0.916353879, 0.109569773],
        [0.0473794514, 0.0134523985, 0.869814634],
    ]
    ap0 = np.clip(ap1, 0, 1024) @ [
        [0.695452241, 0.0447945634, -0.00552588256],
        [0.140678696, 0.859671118, 0.00402521031],
        [0.163869062, 0.0955343182, 1.001500672],
    ]
    lms = ap0 @ [
        [0.445181042, 0.123734146, 0.0117007261],
        [0.34964928, 0.613643706, 0.0280607939],
        [-0.00112973212, 0.0563228019, 0.753939033],
    ]
    f = abs(lms) ** 0.42
    a, u, v = (
        (np.sign(lms) * f / (27.13 + f))
        @ [
            [20.25881, 15480, 1720],
            [10.129405, -16887.2734, 1720],
            [0.506470263, 1407.27271, -3440],
        ]
    ).T

    y = (27.13 * a / (30.8946857 - a)) ** (1 / 0.42)
    f = 1.04710376 * (y / (y + 0.730092137)) ** 1.15
    response = (0.793700572 * f**2 / (f + 0.04)) ** 0.42
    n = (response / (27.13 + response) * 30.8946857) ** EXP
    result = np.repeat((n >= 1)[:, None], 3, axis=1).astype(float)
    live = (n > 0) & (n < 1)
    n = n[live]
    h = np.arctan2(v[live], u[live])
    hue = np.degrees(h) % 360
    reach = np.interp(hue, np.arange(-1, 361), REACH)
    norm = (
        77.13305155
        + 11.3413216 * np.cos(h)
        + 16.4698636 * np.cos(2 * h)
        + 7.88421822 * np.cos(3 * h)
        + 14.6651879 * np.sin(h)
        - 6.37257804 * np.sin(2 * h)
        + 9.19412771 * np.sin(3 * h)
    )
    limit = n ** (1 / EXP) * reach / norm
    m = np.hypot(u[live], v[live]) * n ** (1 / EXP) / (a[live] * norm)
    m = limit - _toe(limit - m, limit - 0.001, (1 - n) * 1.3, np.sqrt(n**2 + 0.005))
    m = norm * _toe(m, limit, n * 2.4, 1 - n)
    j, m = _gamut(100 * n, m, hue, reach)

    opponent = np.column_stack(((j / 100) ** (1 / EXP), m * np.cos(h), m * np.sin(h)))
    response = opponent @ [
        [0.0323680267, 0.0323680267, 0.0323680267],
        [2.07657631e-5, -4.10250432e-5, -1.01296409e-5],
        [1.3260621e-5, -1.20174373e-5, -0.000290076074],
    ]
    f = np.minimum(abs(response), 0.99)
    lms = np.sign(response) * (27.13 * f / (1 - f)) ** (1 / 0.42)
    result[live] = lms @ [
        [7.45048571, -1.4750675, 0.0106288502],
        [-6.1301837, 3.11835742, -0.31857267],
        [-0.0603808537, -0.383369029, 1.56786489],
    ]
    return np.clip(result.reshape(rgb.shape), 0, 1)
