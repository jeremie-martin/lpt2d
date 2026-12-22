"""Colours by name or by value."""

from __future__ import annotations

import _lpt2d


def resolve_color(color: str | tuple[float, float, float] | None) -> tuple[float, float, float]:
    """A colour as linear sRGB: a name ("red", "warm", ...), three numbers in [0, 1], or None for white."""
    if color is None:
        return (1.0, 1.0, 1.0)
    if isinstance(color, str):
        return _lpt2d.named_color(color)
    if isinstance(color, (tuple, list)) and len(color) == 3:
        return (float(color[0]), float(color[1]), float(color[2]))
    raise TypeError(f"color must be a name, three numbers, or None, got {type(color)}")
