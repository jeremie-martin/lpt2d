"""In-process rendering via C++ RenderSession and output backends."""

from __future__ import annotations

import subprocess
import sys
import time
import warnings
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
        self._proc = subprocess.Popen(
            [
                "ffmpeg",
                "-y",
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
                path,
            ],
            stdin=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

    def write_frame(self, rgb_data: bytes):
        proc = self._proc
        if proc is None:
            raise RuntimeError("FFmpeg process is not running")
        if proc.stdin is None:
            raise RuntimeError("FFmpeg stdin pipe is unavailable")
        proc.stdin.write(rgb_data)

    def close(self):
        if self._proc and self._proc.poll() is None:
            if self._proc.stdin:
                self._proc.stdin.close()
            self._proc.stdin = None
            _, err = self._proc.communicate()
            if self._proc.returncode != 0 and err:
                sys.stderr.write(
                    f"ffmpeg failed (exit {self._proc.returncode}): {err.decode(errors='replace')}\n"
                )
        self._proc = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


class PpmOutput:
    """Saves individual PPM frames to a directory."""

    def __init__(self, directory: str, width: int, height: int):
        self._dir = Path(directory)
        self._dir.mkdir(parents=True, exist_ok=True)
        self._width = width
        self._height = height
        self._frame = 0

    def write_frame(self, rgb_data: bytes):
        path = str(self._dir / f"frame_{self._frame:06d}.ppm")
        save_image(path, rgb_data, self._width, self._height)
        self._frame += 1

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def save_image(path: str, rgb: bytes, width: int, height: int) -> None:
    """Write raw RGB8 pixels to an image file (PNG, PPM, or any PIL-supported format)."""
    if path.lower().endswith(".ppm"):
        with open(path, "wb") as f:
            f.write(f"P6\n{width} {height}\n255\n".encode())
            f.write(rgb)
    else:
        from PIL import Image

        Image.frombytes("RGB", (width, height), rgb).save(path)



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
                    f"aspect ratio ({canvas_aspect:.3f}). This will produce black bars. "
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


def render(
    animate: AnimateFn,
    timeline: Timeline | float,
    output: str,
    *,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    fast: bool = False,
    line_space: bool = True,
    codec: str = "libx264",
    crf: int = 18,
    start: float = 0.0,
    end: float | None = None,
    stride: int = 1,
    frame: int | None = None,
) -> None:
    """Render an animation to video or image sequence."""
    timeline, shot = _resolve_args(timeline, settings)
    width, height = shot.canvas.width, shot.canvas.height

    if output.endswith("/") or (Path(output).exists() and Path(output).is_dir()):
        out: FFmpegOutput | PpmOutput = PpmOutput(output, width, height)
    else:
        out = FFmpegOutput(output, width, height, timeline.fps, codec, crf)

    session = RenderSession(width, height, fast, line_space)

    def _render_frame(i: int) -> float:
        """Render frame i, write it out, and return how many seconds it took."""
        cpp_shot = _resolve_frame_shot(shot, animate(timeline.context_at(i)), camera)
        result = session.render_shot(cpp_shot, i)
        out.write_frame(result.pixels)
        return result.time_ms / 1000

    try:
        if frame is not None:
            sys.stderr.write(_header(shot, f"frame {frame}", output) + "\n")
            seconds = _render_frame(frame)
            sys.stderr.write(f"rendered: t={timeline.time_at(frame):.2f}s  {_fmt_time(seconds)}\n")
        else:
            start_frame = int(start * timeline.fps)
            end_frame = int(end * timeline.fps) if end is not None else timeline.total_frames
            end_frame = min(end_frame, timeline.total_frames)
            frames = range(start_frame, end_frame, stride)
            total = len(frames)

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
            sys.stderr.write("\n")
            total_elapsed = time.monotonic() - wall_start
            avg = total_elapsed / total if total else 0
            sys.stderr.write(
                f"done: {total} frames in {_fmt_time(total_elapsed)}"
                f" (avg {_fmt_time(avg)}/frame),"
                f" wrote {Path(output).name}\n"
            )
    finally:
        session.close()
        out.close()


def render_frame(
    animate: AnimateFn,
    timeline: Timeline | float,
    *,
    frame: int = 0,
    settings: Shot | Quality | str | None = None,
    camera: Camera2D | None = None,
    fast: bool = False,
    line_space: bool = True,
    analyze: bool = False,
) -> _lpt2d.RenderResult:
    """Render a single frame and return the result.

    This is the primary building block for custom analysis pipelines.
    The returned :class:`RenderResult` gives direct access to pixel data,
    timing, and per-frame metrics without writing anything to disk.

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
    fast : bool
        Use half-float precision for faster rendering (default False).
    line_space : bool
        Accumulate rays in line space (default True) rather than drawing them
        as blended quads, which is slower and blurrier but needs far less GPU
        memory. See docs/LINE_SPACE.md.
    analyze : bool
        When True, the returned ``RenderResult`` also carries a full
        ``FrameAnalysis`` (colour statistics + per-light circles) on
        ``.analysis``.  Defaults to False so batch rendering paths do not
        pay the ``O(W·H·L)`` circle-measurement cost they do not consume.

    Returns
    -------
    RenderResult
        Object with ``.pixels`` (bytes, RGB8), ``.time_ms`` (float),
        ``.total_rays`` (int), and ``.metrics`` (ImageStats). When ``analyze=True``, also
        ``.analysis`` with colour stats and per-light circles (docs/FRAME_ANALYSIS.md).
    """
    timeline, shot = _resolve_args(timeline, settings)
    session = RenderSession(shot.canvas.width, shot.canvas.height, fast, line_space)
    try:
        cpp_shot = _resolve_frame_shot(shot, animate(timeline.context_at(frame)), camera)
        return session.render_shot(cpp_shot, frame, analyze)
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
    fast: bool = False,
    line_space: bool = True,
) -> None:
    """Render a single frame to an image file."""
    timeline, shot = _resolve_args(timeline, settings)
    rr = render_frame(
        animate, timeline, frame=frame, settings=shot, camera=camera, fast=fast, line_space=line_space
    )
    w, h = shot.canvas.width, shot.canvas.height
    save_image(output, rr.pixels, w, h)
    sys.stderr.write(
        f"wrote {Path(output).name} ({w}x{h}, frame {frame}, {_fmt_time(rr.time_ms / 1000)})\n"
    )
