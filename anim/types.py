"""Scene model and animation types for lpt2d.

C++ types (Material, shapes, lights, Scene, Look, etc.) are imported from
the _lpt2d native extension module. Python-only animation types (Frame,
Timeline, FrameContext, Quality) are defined here.
"""

from __future__ import annotations

import copy
import math
import pathlib
from bisect import bisect_left, bisect_right
from dataclasses import dataclass, field
from enum import Enum
from typing import Any, Callable, TypeAlias

import _lpt2d

# ─── Re-export C++ types ─────────────────────────────────────────

Material: TypeAlias = _lpt2d.Material
Circle: TypeAlias = _lpt2d.Circle
Segment: TypeAlias = _lpt2d.Segment
Arc: TypeAlias = _lpt2d.Arc
Ellipse: TypeAlias = _lpt2d.Ellipse
Path: TypeAlias = _lpt2d.Path
# A path's vertex: (x, y), (x, y, radius) or (x, y, "smooth").
Vertex: TypeAlias = (
    tuple[float, float]
    | tuple[float, float, float]
    | tuple[float, float, str]
    | tuple[float, float, float, str]
    | tuple[float, float, str, str]
)
PointLight: TypeAlias = _lpt2d.PointLight
SegmentLight: TypeAlias = _lpt2d.SegmentLight
NeonLight: TypeAlias = _lpt2d.NeonLight
ProjectorLight: TypeAlias = _lpt2d.ProjectorLight
LightSpectrum: TypeAlias = _lpt2d.LightSpectrum
LightSpectrumType: TypeAlias = _lpt2d.LightSpectrumType
ProjectorSource: TypeAlias = _lpt2d.ProjectorSource
Transform2D: TypeAlias = _lpt2d.Transform2D
Group: TypeAlias = _lpt2d.Group
Scene: TypeAlias = _lpt2d.Scene
Sky: TypeAlias = _lpt2d.Sky
Camera2D: TypeAlias = _lpt2d.Camera2D
Canvas: TypeAlias = _lpt2d.Canvas
Look: TypeAlias = _lpt2d.Look
TraceDefaults: TypeAlias = _lpt2d.TraceDefaults
SeedMode: TypeAlias = _lpt2d.SeedMode
RenderSession: TypeAlias = _lpt2d.RenderSession

# ─── Materials ───────────────────────────────────────────────────

from .colors import resolve_color  # noqa: E402

# A colour: a name ("red", "warm", ...), linear sRGB in [0, 1], or None for white.
ColorSpec = str | tuple[float, float, float] | None


def glass(
    ior: float | str = 1.5,
    dispersion: float = 0.0,
    absorption: float = 0.0,
    *,
    color: ColorSpec = None,
    roughness: float = 0.0,
    fill: float = 0.0,
) -> Material:
    """A transparent medium.

    Its index is `ior` for yellow light (587.6 nm), and higher for blue (486.1 nm) than for red
    (656.3 nm) by `dispersion`: 0.008 is crown glass, 0.03 a dense flint. Or name a real one,
    `glass("N-BK7")`, `glass("diamond")`, `glass("water")`: see `glasses()`.

    Inside, light falls to 1/e over a distance of 1 / `absorption`, and white light takes on `color`.
    """
    index = {"glass": ior} if isinstance(ior, str) else {"ior": ior, "dispersion": dispersion}
    if isinstance(ior, str) and dispersion != 0.0:
        raise ValueError(f"glass {ior!r} has its own dispersion")
    return Material(
        kind="glass",
        **index,
        absorption=absorption,
        color=resolve_color(color),
        roughness=roughness,
        fill=fill,
    )


def glasses() -> dict[str, str]:
    """The real glasses `glass()` takes by name, each with a few words about it."""
    return _lpt2d.glasses()


def lamps() -> dict[str, str]:
    """The lamps `LightSpectrum.lamp()` takes by name, each with a few words about it."""
    return _lpt2d.lamps()


def mirror(
    reflectance: float = 1.0, roughness: float = 0.0, *, color: ColorSpec = None, fill: float = 0.0
) -> Material:
    """Reflects the share `reflectance` of the light, tinted by `color`, and absorbs the rest."""
    return Material(
        kind="mirror",
        reflectance=reflectance,
        roughness=roughness,
        color=resolve_color(color),
        fill=fill,
    )


def splitter(
    reflectance: float = 0.5, roughness: float = 0.0, *, color: ColorSpec = None, fill: float = 0.0
) -> Material:
    """A half-silvered mirror: reflects the share `reflectance`; the rest goes through unbent."""
    return Material(
        kind="splitter",
        reflectance=reflectance,
        roughness=roughness,
        color=resolve_color(color),
        fill=fill,
    )


def diffuse(reflectance: float, *, color: ColorSpec = None, fill: float = 0.0) -> Material:
    """Scatters the share `reflectance` of the light every way, tinted by `color`, and absorbs the rest."""
    return Material(kind="diffuse", reflectance=reflectance, color=resolve_color(color), fill=fill)


def absorber(*, color: ColorSpec = None, fill: float = 0.0) -> Material:
    """Stops all light. `color` is that of its fill."""
    return Material(kind="absorber", color=resolve_color(color), fill=fill)


def emissive(
    emission: float,
    base: Material | None = None,
    *,
    color: ColorSpec = None,
    spectrum: LightSpectrum | None = None,
) -> Material:
    """`base` (an absorber if none is given), glowing: `emission` per unit length of its surface.

    Its light is white, of a `color`, or of any `spectrum`: `LightSpectrum.lamp("neon")`. The base
    keeps its own colour for what it reflects and for its fill, and gives none of it to the light:
    `emissive(1.0, diffuse(0.8, color="red"))` is a red wall that shines white. The inside of
    a closed shape made of it shows as bright as its surface, in the colour of its light; a `fill` of the
    base adds to that. As the surface of a body of glass it shines, and the inside is the glass's.
    """
    if color is not None and spectrum is not None:
        raise ValueError("the light has a color or a spectrum, not both")
    if color is not None:
        spectrum = LightSpectrum.colored(resolve_color(color))
    base = base if base is not None else absorber()
    return _lpt2d.mat_emissive(
        emission, base, spectrum if spectrum is not None else LightSpectrum()
    )


# ─── Type aliases ────────────────────────────────────────────────

Shape: TypeAlias = Circle | Segment | Arc | Ellipse | Path
Light: TypeAlias = PointLight | SegmentLight | ProjectorLight | NeonLight


# ─── Scene convenience methods (monkey-patched onto C++ Scene) ───


def scene_find_shape(scene: Scene, entity_id: str):
    """Find a shape by ID, searching top-level and groups. Returns None if not found."""
    for s in scene.shapes:
        if s.id == entity_id:
            return s
    for g in scene.groups:
        for s in g.shapes:
            if s.id == entity_id:
                return s
    return None


def scene_find_light(scene: Scene, entity_id: str):
    """Find a light by ID, searching top-level and groups. Returns None if not found."""
    for light in scene.lights:
        if light.id == entity_id:
            return light
    for g in scene.groups:
        for light in g.lights:
            if light.id == entity_id:
                return light
    return None


def scene_find_group(scene: Scene, entity_id: str):
    """Find a group by ID. Returns None if not found."""
    for g in scene.groups:
        if g.id == entity_id:
            return g
    return None


# Patch convenience methods onto the C++ Scene class
Scene.find_shape = scene_find_shape  # type: ignore[attr-defined]
Scene.find_light = scene_find_light  # type: ignore[attr-defined]
Scene.find_group = scene_find_group  # type: ignore[attr-defined]


def _require(result, kind: str, entity_id: str):
    if result is None:
        raise ValueError(f"{kind} not found: {entity_id}")
    return result


def _scene_require_shape(self, entity_id: str):
    return _require(self.find_shape(entity_id), "shape", entity_id)


def _scene_require_light(self, entity_id: str):
    return _require(self.find_light(entity_id), "light", entity_id)


def _scene_require_group(self, entity_id: str):
    return _require(self.find_group(entity_id), "group", entity_id)


def _scene_require_material(self, material_id: str):
    return _require(self.materials.get(material_id), "material", material_id)


Scene.require_shape = _scene_require_shape  # type: ignore[attr-defined]
Scene.require_light = _scene_require_light  # type: ignore[attr-defined]
Scene.require_group = _scene_require_group  # type: ignore[attr-defined]
Scene.require_material = _scene_require_material  # type: ignore[attr-defined]


# ─── Look.with_overrides / Transform2D.uniform ──────────────────


def _look_with_overrides(self, **overrides):
    """Return a new Look with specified fields overridden."""
    return _apply_look_override(self, overrides)


Look.with_overrides = _look_with_overrides  # type: ignore[attr-defined]


def _transform2d_uniform(translate=(0, 0), rotate=0.0, scale=1.0):
    """Create a Transform2D with uniform scale."""
    return Transform2D(translate=list(translate), rotate=rotate, scale=[scale, scale])


Transform2D.uniform = staticmethod(_transform2d_uniform)  # type: ignore[attr-defined]


# ─── Quality presets ─────────────────────────────────────────────


class Quality(Enum):
    DRAFT = "draft"
    PREVIEW = "preview"
    PRODUCTION = "production"
    FINAL = "final"


# Rays for a denoised frame (docs/DENOISER.md, "How many rays"): to look around, to sort pictures,
# a frame of a film, a still to keep. The size hardly matters, up to 4K.
_QUALITY_PRESETS: dict[Quality, dict] = {
    Quality.DRAFT: dict(canvas=Canvas(480, 480), trace=TraceDefaults(rays=500_000, depth=12)),
    Quality.PREVIEW: dict(canvas=Canvas(720, 720), trace=TraceDefaults(rays=1_000_000, depth=12)),
    Quality.PRODUCTION: dict(
        canvas=Canvas(1080, 1080), trace=TraceDefaults(rays=8_000_000, depth=16)
    ),
    Quality.FINAL: dict(canvas=Canvas(1920, 1080), trace=TraceDefaults(rays=32_000_000, depth=16)),
}


# ─── Shot: authored document with Python convenience methods ─────


@dataclass
class Shot:
    """The authored document — what the user saves and expects to reopen unchanged."""

    name: str = ""
    scene: Scene = field(default_factory=Scene)
    camera: Camera2D | None = None
    canvas: Canvas = field(default_factory=Canvas)
    look: Look = field(default_factory=Look)
    trace: TraceDefaults = field(default_factory=TraceDefaults)

    def to_cpp(self) -> _lpt2d.Shot:
        """Convert to C++ Shot for rendering."""
        return _lpt2d.Shot(
            name=self.name,
            scene=self.scene,
            camera=self.camera if self.camera is not None else Camera2D(),
            canvas=self.canvas,
            look=self.look,
            trace=self.trace,
        )

    @staticmethod
    def load(path: str | pathlib.Path) -> Shot:
        """Load shot from a JSON file (via C++ serializer)."""
        cpp = _lpt2d.load_shot(str(path))
        return Shot(
            name=cpp.name,
            scene=cpp.scene,
            camera=cpp.camera if not cpp.camera.empty() else None,
            canvas=cpp.canvas,
            look=cpp.look,
            trace=cpp.trace,
        )

    def save(self, path: str | pathlib.Path) -> None:
        """Save shot to a JSON file (via C++ serializer).

        Shapes, lights and groups that have no id are given one first, as the
        GUI and the CLI do; a scene the loader would refuse is not written.
        """
        _lpt2d.normalize_scene(self.scene)
        _lpt2d.save_shot(self.to_cpp(), str(path))

    @staticmethod
    def preset(quality: Quality | str, **overrides: Any) -> Shot:
        """Create a shot from a named quality preset with optional overrides."""
        if isinstance(quality, str):
            quality = Quality(quality)
        preset = _QUALITY_PRESETS[quality]
        canvas = Canvas(preset["canvas"].width, preset["canvas"].height)
        trace = TraceDefaults(
            rays=preset["trace"].rays,
            batch=preset["trace"].batch,
            depth=preset["trace"].depth,
        )
        shot = Shot(canvas=canvas, trace=trace)
        for key, val in overrides.items():
            if key in ("width", "height"):
                setattr(shot.canvas, key, val)
            elif key in ("rays", "batch", "depth", "intensity", "seed_mode", "denoise"):
                setattr(shot.trace, key, val)
            elif hasattr(shot.look, key):
                setattr(shot.look, key, val)
            else:
                raise TypeError(f"Shot.preset() got unexpected keyword argument '{key}'")
        return shot

    def with_look(self, **overrides: Any) -> Shot:
        """Return a new Shot with Look fields overridden."""
        new_look = _apply_look_override(self.look, overrides)
        return Shot(
            name=self.name,
            scene=self.scene,
            camera=self.camera,
            canvas=self.canvas,
            look=new_look,
            trace=self.trace,
        )

    def with_trace(self, **overrides: Any) -> Shot:
        """Return a new Shot with TraceDefaults fields overridden."""
        new_trace = _apply_trace_override(self.trace, overrides)
        return Shot(
            name=self.name,
            scene=self.scene,
            camera=self.camera,
            canvas=self.canvas,
            look=self.look,
            trace=new_trace,
        )


# ─── Override resolution ─────────────────────────────────────────


def _apply_look_override(base: Look, override: dict[str, Any] | None) -> Look:
    """Merge per-frame Look overrides onto a base Look.

    Only ``dict`` is accepted: a Look instance carries values for *every*
    field (defaults included), so passing one would silently replace
    things the caller never meant to touch (e.g. the shot's glow).
    """
    if override is None:
        return base
    if not isinstance(override, dict):
        raise TypeError(f"Look override must be dict or None, got {type(override).__name__}")
    result = copy.copy(base)
    for k, v in override.items():
        setattr(result, k, v)
    return result


def _apply_trace_override(
    base: TraceDefaults, override: TraceDefaults | dict[str, Any] | None
) -> TraceDefaults:
    """Resolve per-frame TraceDefaults overrides."""
    if override is None:
        return base
    if isinstance(override, TraceDefaults):
        return override
    if isinstance(override, dict):
        result = TraceDefaults(
            rays=base.rays,
            batch=base.batch,
            depth=base.depth,
            intensity=base.intensity,
            seed_mode=base.seed_mode,
            denoise=base.denoise,
        )
        for k, v in override.items():
            setattr(result, k, v)
        return result
    raise TypeError(f"Trace override must be TraceDefaults, dict, or None, got {type(override)}")


# ─── Timeline ────────────────────────────────────────────────────


@dataclass
class Timeline:
    """Frame timing: duration and fps."""

    duration: float
    fps: int = 30

    @property
    def total_frames(self) -> int:
        count = math.ceil(self.duration * self.fps)
        # A duration from time_at(n) can multiply back to just above n.
        if count > 0 and self.time_at(count - 1) >= self.duration:
            count -= 1
        return count

    @property
    def dt(self) -> float:
        return 1.0 / self.fps

    def time_at(self, frame: int) -> float:
        return frame / self.fps

    def frames(self, start: float = 0.0, end: float | None = None, stride: int = 1) -> range:
        """Frame indices from start (inclusive) to end (exclusive), in seconds."""
        # Search the timestamps we actually emit. For example, 4.1 * 30
        # rounds below 123 even though time_at(123) is exactly the given 4.1.
        if not math.isfinite(start) or (end is not None and not math.isfinite(end)):
            raise ValueError("start and end must be finite")
        indices = range(self.total_frames)
        if stride < 0:
            first = bisect_right(indices, start, key=self.time_at) - 1
            stop = bisect_right(indices, end, key=self.time_at) - 1 if end is not None else -1
        else:
            first = bisect_left(indices, start, key=self.time_at)
            stop = bisect_left(indices, end, key=self.time_at) if end is not None else len(indices)
        return range(first, stop, stride)

    def progress_at(self, frame: int) -> float:
        n = self.total_frames
        if n <= 1:
            return 0.0
        return frame / (n - 1)

    def context_at(self, frame: int) -> FrameContext:
        return FrameContext(
            frame=frame,
            time=self.time_at(frame),
            progress=self.progress_at(frame),
            fps=self.fps,
            dt=self.dt,
            total_frames=self.total_frames,
            duration=self.duration,
        )


# ─── Frame context & return types ────────────────────────────────


@dataclass(frozen=True)
class FrameContext:
    """Immutable context passed to the animate callback each frame."""

    frame: int
    time: float
    progress: float
    fps: int
    dt: float
    total_frames: int
    duration: float


@dataclass
class Frame:
    """Return type for animate callbacks that need per-frame camera or render control.

    ``look`` is a partial-overrides dict — keys you set override the base
    shot's Look, keys you omit pass through. ``Look`` instances are rejected:
    one carries a value for every field, and would silently clobber shot
    fields like glow that the per-frame caller didn't intend to touch.
    """

    scene: Scene
    camera: Camera2D | None = None
    look: dict[str, Any] | None = None
    trace: TraceDefaults | dict[str, Any] | None = None


AnimateFn = Callable[["FrameContext"], "Scene | Frame"]
