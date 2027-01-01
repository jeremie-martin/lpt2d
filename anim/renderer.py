"""In-process rendering via C++ RenderSession and output backends."""

from __future__ import annotations

import subprocess
import sys
import time
import warnings
from collections.abc import Callable, Iterator
from concurrent.futures import Future, ThreadPoolExecutor
from contextlib import closing, contextmanager
from io import BytesIO
from pathlib import Path

import _lpt2d

from .sampling import EarsPlan, SamplingPlan
from .types import (
    AnimateFn,
    Camera2D,
    Frame,
    Quality,
    RenderSession,
    Shot,
    Timeline,
    _apply_look_override,
    _apply_trace_override,
)

# ─── Output backends ─────────────────────────────────────────────


class FFmpegOutput:
    """Pipes raw RGB frames to ffmpeg for video encoding.

    A film keeps 10 bits a channel. With 8, rounding to YUV alone makes still, dark areas
    flicker more than the noise of a denoised frame does. ``bits=8`` is for a player that
    cannot show 10 (some phones and televisions). The colours are BT.709 and the file says so.
    """

    def __init__(
        self,
        path: str,
        width: int,
        height: int,
        fps: int = 30,
        codec: str = "libx264",
        crf: int = 12,
        bits: int = 10,
    ):
        if bits not in (8, 10):
            raise ValueError(f"bits must be 8 or 10, not {bits}")
        exact = "flags=bicubic+accurate_rnd+full_chroma_int+full_chroma_inp"
        self._staged = _lpt2d.StagedFile(path)
        self._proc = subprocess.Popen(
            [
                "ffmpeg",
                "-xerror",
                # Nobody reads stderr while frames are written, so progress reports
                # would fill the pipe and stall a long encode.
                "-loglevel",
                "error",
                "-f",
                "rawvideo",
                "-pix_fmt",
                "rgb24",
                "-s",
                f"{width}x{height}",
                "-r",
                str(fps),
                "-i",
                "pipe:0",
                "-vf",
                f"scale=out_color_matrix=bt709:out_range=tv:{exact}",
                "-colorspace",
                "bt709",
                "-color_primaries",
                "bt709",
                "-color_trc",
                "bt709",
                "-c:v",
                codec,
                "-crf",
                str(crf),
                "-pix_fmt",
                "yuv420p10le" if bits == 10 else "yuv420p",
                # The index first, as YouTube asks: a film starts before all of it is there.
                *(["-movflags", "+faststart"] if path.lower().endswith((".mp4", ".mov")) else []),
                self._staged.path,
            ],
            stdin=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

    def write_frame(self, rgb_data: bytes | memoryview):
        proc = self._proc
        if proc is None:
            raise RuntimeError("FFmpeg process is not running")
        if proc.stdin is None:
            raise RuntimeError("FFmpeg stdin pipe is unavailable")
        proc.stdin.write(rgb_data)

    def close(self):
        self._finish(True)

    def _finish(self, publish: bool):
        proc, staged = self._proc, self._staged
        if proc is None or staged is None:
            return
        self._proc = self._staged = None
        _, err = proc.communicate()
        if publish:
            if proc.returncode or err:
                raise RuntimeError(
                    f"ffmpeg failed (exit {proc.returncode}): {err.decode(errors='replace')}"
                )
            staged.publish()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, *_):
        self._finish(exc_type is None)


class PpmOutput:
    """Saves individual PPM frames to a directory."""

    def __init__(self, directory: str, width: int, height: int):
        self._dir = Path(directory)
        self._dir.mkdir(parents=True, exist_ok=True)
        self._width = width
        self._height = height
        self._frame = 0

    def write_frame(self, rgb_data: bytes | memoryview):
        path = str(self._dir / f"frame_{self._frame:06d}.ppm")
        save_image(path, rgb_data, self._width, self._height)
        self._frame += 1

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def save_image(path: str, rgb: bytes | memoryview, width: int, height: int) -> None:
    """Write raw RGB8 pixels to an image file (PNG, PPM, or any PIL-supported format)."""
    if isinstance(rgb, memoryview):
        rgb = rgb.cast("B")
    if len(rgb) != 3 * width * height:
        raise ValueError("Expected one RGB triple per pixel")
    if path.lower().endswith(".png"):
        _lpt2d.write_png(path, rgb, width, height)
        return
    if path.lower().endswith(".ppm"):
        data = f"P6\n{width} {height}\n255\n".encode() + rgb
    else:
        from PIL import Image

        buffer = BytesIO()
        buffer.name = path
        Image.frombytes("RGB", (width, height), bytes(rgb)).save(buffer)
        data = buffer.getvalue()
    _lpt2d.write_bytes(path, data)


# ─── Formatting helpers ──────────────────────────────────────────


def _fmt_time(seconds: float) -> str:
    """Format a duration: ms when < 1s, otherwise seconds with 1 decimal."""
    if seconds < 1.0:
        return f"{seconds * 1000:.0f}ms"
    return f"{seconds:.1f}s"


def _fmt_rays(rays: int) -> str:
    """Format ray count in human-readable form."""
    if rays >= 1_000_000:
        v = rays / 1_000_000
        return f"{v:g}M rays" if v == int(v) else f"{v:.1f}M rays"
    if rays >= 1_000:
        v = rays / 1_000
        return f"{v:g}K rays" if v == int(v) else f"{v:.1f}K rays"
    return f"{rays} rays"


def _header(shot: Shot, extra: str, output: str | None) -> str:
    """Build header line: lpt2d: WxH, rays, <extra> -> filename."""
    w, h = shot.canvas.width, shot.canvas.height
    parts = [f"lpt2d: {w}x{h}", _fmt_rays(shot.trace.rays)]
    parts.append(extra)
    if output is not None:
        parts.append(f"\u2192 {Path(output).name}")
    return ", ".join(parts[:3]) + (" " + parts[3] if len(parts) > 3 else "")


# ─── Core rendering ──────────────────────────────────────────────


def _resolve_args(
    timeline: Timeline | float, settings: Shot | Quality | str | None
) -> tuple[Timeline, Shot]:
    if isinstance(timeline, (int, float)):
        timeline = Timeline(duration=float(timeline))
    if settings is None:
        settings = Shot()
    elif isinstance(settings, str):
        settings = Shot.preset(settings)
    elif isinstance(settings, Quality):
        settings = Shot.preset(settings)
    return timeline, settings


def resolve_frame(
    animate: AnimateFn,
    timeline: Timeline | float,
    *,
    frame: int = 0,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
) -> _lpt2d.Shot:
    """Evaluate one animation frame with its camera, look and trace settings.

    Calls ``animate`` once without opening a renderer. Use the resulting
    native shot with a sampling plan, a ray estimate or a RenderSession.
    """
    timeline, shot = _resolve_args(timeline, settings)
    result = animate(timeline.context_at(frame))
    f = result if isinstance(result, Frame) else Frame(scene=result)

    look = _apply_look_override(shot.look, f.look)
    trace = _apply_trace_override(shot.trace, f.trace)

    # Camera precedence: per-frame > explicit arg > shot camera > auto-fit
    effective_camera = f.camera or camera or shot.camera
    cpp_camera = effective_camera if effective_camera is not None else Camera2D()

    # Warn if explicit camera bounds don't match canvas aspect ratio.
    # Python's default warning filter deduplicates by message+location.
    canvas = shot.canvas
    if cpp_camera.bounds is not None and canvas is not None:
        cam_bounds = cpp_camera.bounds
        cam_w = cam_bounds.max[0] - cam_bounds.min[0]
        cam_h = cam_bounds.max[1] - cam_bounds.min[1]
        if cam_h > 0:
            cam_aspect = cam_w / cam_h
            canvas_aspect = canvas.width / canvas.height
            if abs(cam_aspect - canvas_aspect) / canvas_aspect > 0.01:
                warnings.warn(
                    f"Camera aspect ratio ({cam_aspect:.3f}) does not match canvas "
                    f"aspect ratio ({canvas_aspect:.3f}). The image will show more of the world than these bounds. "
                    f"Consider using Camera2D(width=...) to derive height from the canvas.",
                    stacklevel=2,
                )

    return _lpt2d.Shot(
        name=shot.name,
        scene=f.scene,
        camera=cpp_camera,
        canvas=shot.canvas,
        look=look,
        trace=trace,
    )


@contextmanager
def _sequence(
    animate: AnimateFn,
    timeline: Timeline,
    shot: Shot,
    camera: Camera2D | None,
    sampling: str | SamplingPlan | EarsPlan,
) -> Iterator[tuple[RenderSession, Callable[[int], _lpt2d.Shot]]]:
    """Use one session and one sampling policy for the requested frames."""
    first = None

    def resolve(i: int) -> _lpt2d.Shot:
        if i == 0 and first is not None:
            return first
        return resolve_frame(animate, timeline, frame=i, settings=shot, camera=camera)

    if sampling == "ears":
        # A reverse export may render the pilot frame last. Shot holds its
        # scene by reference and the next callback can edit it in place.
        first = resolve(0)
        first.scene = first.scene.clone()
        sampling = "weighted"
    with closing(
        RenderSession(shot.canvas.width, shot.canvas.height, sampling=sampling)
    ) as session:
        if first is not None:
            session.train_ears(first)
        yield session, resolve


def render(
    animate: AnimateFn,
    timeline: Timeline | float,
    output: str,
    *,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    codec: str = "libx264",
    crf: int = 12,
    bits: int = 10,
    start: float = 0.0,
    end: float | None = None,
    stride: int = 1,
    frame: int | None = None,
    sampling: str | SamplingPlan | EarsPlan = "weighted",
) -> None:
    """Render an animation to video or image sequence.

    The first selected timestamp is at or after start, and end is excluded.
    With a negative stride, step back from the last timestamp at or before start.
    An explicit frame bypasses this selection.
    Choose "weighted", "standard", "ears" or a plan made with :func:`anim.plan_sampling`
    or :func:`anim.plan_ears`. "ears" fits once on frame zero, even if the
    selected range skips that frame. Pass a plan to choose a different pilot.

    Consecutive deterministic frames with identical scene, camera, canvas and
    trace settings reuse the traced light. The look is applied on every frame.
    For movies the previous frame can be on its way to FFmpeg while the next
    renders. The callback and GPU work stay on the calling thread.
    ``codec``, ``crf`` and ``bits`` are those of :class:`FFmpegOutput`.
    """
    timeline, shot = _resolve_args(timeline, settings)
    width, height = shot.canvas.width, shot.canvas.height

    if frame is None:
        frames = timeline.frames(start, end, stride)
        if not frames:  # before the output is opened: what is there stays
            raise ValueError(f"no frame of the timeline lies between start={start} and end={end}")
        total = len(frames)

    if output.endswith("/") or (Path(output).exists() and Path(output).is_dir()):
        out: FFmpegOutput | PpmOutput = PpmOutput(output, width, height)
    else:
        out = FFmpegOutput(output, width, height, timeline.fps, codec, crf, bits)

    # Only the pipe write runs off-thread. The callback and GL session stay
    # on the caller's thread. Drain the writer before closing or publishing.
    pending: Future[None] | None = None

    def _render_frame(i: int) -> float:
        nonlocal pending
        result = session.render_animation_frame(resolve(i), i)
        pixels = memoryview(result)
        if frame is None and isinstance(out, FFmpegOutput):
            if pending is not None:
                pending.result()  # propagate errors and bound the queue to one frame
            pending = writer.submit(out.write_frame, pixels)
        else:
            out.write_frame(pixels)
        return result.time_ms / 1000

    with (
        out,
        _sequence(animate, timeline, shot, camera, sampling) as (session, resolve),
        ThreadPoolExecutor(1) as writer,
    ):
        if frame is not None:
            sys.stderr.write(_header(shot, f"frame {frame}", output) + "\n")
            seconds = _render_frame(frame)
            sys.stderr.write(f"rendered: t={timeline.time_at(frame):.2f}s  {_fmt_time(seconds)}\n")
        else:
            sys.stderr.write(_header(shot, f"{total} frames @ {timeline.fps}fps", output) + "\n")
            wall_start = time.monotonic()
            for idx, i in enumerate(frames):
                seconds = _render_frame(i)
                done = idx + 1
                elapsed = time.monotonic() - wall_start
                eta = elapsed / done * (total - done)
                sys.stderr.write(
                    f"\rrendering: {done}/{total}"
                    f"  t={timeline.time_at(i):.2f}s"
                    f"  {_fmt_time(seconds)}/frame"
                    f"  {_fmt_time(elapsed)} elapsed"
                    f"  ETA {_fmt_time(eta)}"
                )
                sys.stderr.flush()
            if pending is not None:
                pending.result()
            sys.stderr.write("\n")
    if frame is None:
        total_elapsed = time.monotonic() - wall_start
        avg = total_elapsed / total
        sys.stderr.write(
            f"done: {total} frames in {_fmt_time(total_elapsed)}"
            f" (avg {_fmt_time(avg)}/frame),"
            f" wrote {Path(output).name}\n"
        )


def render_frame(
    animate: AnimateFn,
    timeline: Timeline | float,
    *,
    frame: int = 0,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    sampling: str | SamplingPlan | EarsPlan = "weighted",
) -> _lpt2d.RenderResult:
    """Render a single frame and return the result.

    The returned :class:`RenderResult` has the pixels and the timing, and nothing is
    written to disk. ``anim.measure(result, "tone")`` measures it.

    Parameters
    ----------
    animate : AnimateFn
        Animation callback ``(FrameContext) -> Frame``.
    timeline : Timeline or float
        Animation timeline, or duration in seconds.
    frame : int
        Frame index to render (default 0).
    settings : Shot, Quality, str, or None
        Render settings.  Accepts a :class:`Shot`, a quality preset name
        (``"draft"``, ``"preview"``, ``"production"``), or ``None`` for
        defaults.  Use ``Shot.preset("draft", width=W, height=H, rays=N)``
        for full control over resolution and ray count.
    camera : Camera2D or None
        Override camera (takes precedence over shot camera but not per-frame
        camera from the animate callback).
    sampling : str, SamplingPlan or EarsPlan
        "weighted", "standard", "ears" or a plan from :func:`anim.plan_sampling`
        or :func:`anim.plan_ears`. "ears" also calls ``animate`` on frame zero
        when rendering a different frame, to fit the same plan as the movie.

    Returns
    -------
    RenderResult
        Object with ``.pixels`` (bytes, RGB8), ``.time_ms`` (float) and ``.total_rays`` (int).
        Use ``memoryview(result)`` for a read-only view without copying the pixels.
    """
    timeline, shot = _resolve_args(timeline, settings)
    with _sequence(animate, timeline, shot, camera, sampling) as (session, resolve):
        return session.render_shot(resolve(frame), frame)


def render_still(
    animate: AnimateFn,
    timeline: Timeline | float,
    output: str,
    *,
    frame: int = 0,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    sampling: str | SamplingPlan | EarsPlan = "weighted",
) -> None:
    """Render a single frame to an image file."""
    timeline, shot = _resolve_args(timeline, settings)
    rr = render_frame(
        animate, timeline, frame=frame, settings=shot, camera=camera, sampling=sampling
    )
    w, h = shot.canvas.width, shot.canvas.height
    save_image(output, memoryview(rr), w, h)
    sys.stderr.write(
        f"wrote {Path(output).name} ({w}x{h}, frame {frame}, {_fmt_time(rr.time_ms / 1000)})\n"
    )
