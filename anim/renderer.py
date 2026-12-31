"""In-process rendering via C++ RenderSession and output backends."""

from __future__ import annotations

import subprocess
import sys
import time
import warnings
from concurrent.futures import Future, ThreadPoolExecutor
from contextlib import closing
from io import BytesIO
from pathlib import Path

import _lpt2d

from .types import (
    AnimateFn,
    Camera2D,
    Frame,
    Quality,
    RenderSession,
    Scene,
    Shot,
    Timeline,
    _apply_look_override,
    _apply_trace_override,
)

# ─── Output backends ─────────────────────────────────────────────


class FFmpegOutput:
    """Pipes raw RGB frames to ffmpeg for video encoding."""

    def __init__(
        self,
        path: str,
        width: int,
        height: int,
        fps: int = 30,
        codec: str = "libx264",
        crf: int = 18,
    ):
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
                "-c:v",
                codec,
                "-crf",
                str(crf),
                "-pix_fmt",
                "yuv420p",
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


def _resolve_frame_shot(
    shot: Shot,
    result: Scene | Frame,
    camera: Camera2D | None,
) -> _lpt2d.Shot:
    """Resolve animate callback result + base shot into a C++ Shot for rendering."""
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


SamplingPlan = _lpt2d.SamplingPlan


def plan_sampling(
    shot: Shot | _lpt2d.Shot, *, rays: int = 32_768, max_lamps: int = 8
) -> SamplingPlan:
    """Apportion a ray budget using a representative frame of an animation.

    Two independent probes of ``rays`` each estimate noise from each light
    layer. Up to ``max_lamps`` lamps are measured separately. The sky,
    emissive surfaces and remaining lamps form one more layer.

    Pass the result as ``sampling`` to render, render_frame or RenderSession.
    The plan keeps the allocation fixed while the shot's ray count sets the
    total budget. Keep lamps in the same order across frames. The greatest
    saving is on a fixed set with changing lamp intensities. A moving lamp
    retraces its layer. Moving the camera or any shape requires new paths
    for the whole image.
    """
    native = shot.to_cpp() if isinstance(shot, Shot) else shot
    return _lpt2d.plan_sampling(native, rays=rays, max_lamps=max_lamps)


def render(
    animate: AnimateFn,
    timeline: Timeline | float,
    output: str,
    *,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    codec: str = "libx264",
    crf: int = 18,
    start: float = 0.0,
    end: float | None = None,
    stride: int = 1,
    frame: int | None = None,
    sampling: str | SamplingPlan = "standard",
) -> None:
    """Render an animation to video or image sequence.

    The first selected timestamp is at or after start, and end is excluded.
    With a negative stride, step back from the last timestamp at or before start.
    An explicit frame bypasses this selection.
    ``sampling`` selects "standard", "weighted" or a plan made with
    :func:`plan_sampling` for the entire sequence.

    Consecutive deterministic frames with identical scene, camera, canvas and
    trace settings reuse the traced light. The look is applied on every frame.
    For movies the previous frame can be on its way to FFmpeg while the next
    renders. The callback and GPU work stay on the calling thread.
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
        out = FFmpegOutput(output, width, height, timeline.fps, codec, crf)

    # Only the pipe write runs off-thread. The callback and GL session stay
    # on the caller's thread. Drain the writer before closing or publishing.
    pending: Future[None] | None = None

    def _render_frame(i: int) -> float:
        nonlocal pending
        cpp_shot = _resolve_frame_shot(shot, animate(timeline.context_at(i)), camera)
        result = session.render_animation_frame(cpp_shot, i)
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
        closing(RenderSession(width, height, sampling=sampling)) as session,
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
    sampling: str | SamplingPlan = "standard",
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
    sampling : str or SamplingPlan
        "standard", "weighted" or a plan made with :func:`plan_sampling`.
        The shot keeps its authored settings.

    Returns
    -------
    RenderResult
        Object with ``.pixels`` (bytes, RGB8), ``.time_ms`` (float) and ``.total_rays`` (int).
        Use ``memoryview(result)`` for a read-only view without copying the pixels.
    """
    timeline, shot = _resolve_args(timeline, settings)
    session = RenderSession(shot.canvas.width, shot.canvas.height, sampling=sampling)
    try:
        cpp_shot = _resolve_frame_shot(shot, animate(timeline.context_at(frame)), camera)
        return session.render_shot(cpp_shot, frame)
    finally:
        session.close()


def render_still(
    animate: AnimateFn,
    timeline: Timeline | float,
    output: str,
    *,
    frame: int = 0,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    sampling: str | SamplingPlan = "standard",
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
