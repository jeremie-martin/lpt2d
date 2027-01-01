"""Publication of shots, stills, frames and movies."""

import random
import resource
import signal
import subprocess
from contextlib import closing

import numpy as np
import pytest
from _render import CLI, ROOT
from PIL import Image

import _lpt2d
from anim import FFmpegOutput, Shot, Timeline, save_image


@pytest.mark.parametrize("ext", ["json", "png", "ppm", "jpg"])
def test_short_write_leaves_the_last_good_file(tmp_path, ext):
    # The final buffered write fails on close even for a one-pixel picture.
    path = tmp_path / f"last.{ext}"
    path.write_bytes(b"good copy")
    old = resource.getrlimit(resource.RLIMIT_FSIZE)
    handler = signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    try:
        resource.setrlimit(resource.RLIMIT_FSIZE, (10, old[1]))
        with pytest.raises(RuntimeError, match="last"):
            if ext == "json":
                Shot().save(path)
            else:
                save_image(str(path), bytes(3), 1, 1)
    finally:
        resource.setrlimit(resource.RLIMIT_FSIZE, old)
        signal.signal(signal.SIGXFSZ, handler)
    assert path.read_bytes() == b"good copy"
    assert list(tmp_path.iterdir()) == [path]


@pytest.mark.parametrize("ext", ["png", "ppm"])
def test_still_publishes_a_whole_new_image(tmp_path, ext):
    file = tmp_path / f"shot.{ext}"
    file.write_bytes(b"old")
    before = tmp_path / "previous"
    before.hardlink_to(file)
    rgb = bytes(range(12))
    save_image(str(file), rgb, 2, 2)
    assert before.read_bytes() == b"old"
    with Image.open(file) as image:
        assert image.tobytes() == rgb


@pytest.mark.parametrize("option", ["--save-shot", "--output", "--hdr"])
def test_cli_reports_write_failure(tmp_path, option):
    target = tmp_path / "full"
    target.symlink_to("/dev/full")
    args = [CLI, "--scene", "prism", "--width", "8", "--height", "8", "--rays", "100"]
    if option == "--hdr":
        args += ["--output", tmp_path / "unused.png"]
    run = subprocess.run([*args, option, target], capture_output=True, text=True, timeout=60)
    assert run.returncode == 1 and "Failed to save" in run.stderr
    assert "Saved" not in run.stderr and target.is_symlink()
    assert list(tmp_path.iterdir()) == [target]


def test_movie_is_published_only_after_success(tmp_path):
    path = tmp_path / "movie.mp4"
    path.write_bytes(b"previous")
    with pytest.raises(ValueError, match="frame failed"):
        with FFmpegOutput(str(path), 8, 8) as out:
            out.write_frame(bytes(8 * 8 * 3))
            raise ValueError("frame failed")
    assert path.read_bytes() == b"previous"
    with pytest.raises(RuntimeError, match="ffmpeg failed"):
        with FFmpegOutput(str(path), 8, 8, codec="no_such_encoder") as out:
            out.write_frame(bytes(8 * 8 * 3))
    assert path.read_bytes() == b"previous"
    with FFmpegOutput(str(path), 8, 8) as out:
        out.write_frame(bytes(8 * 8 * 3))
    film = path.read_bytes()
    assert film[4:8] == b"ftyp" and film.index(b"moov") < film.index(b"mdat")
    assert list(tmp_path.iterdir()) == [path]


@pytest.mark.parametrize(("start", "end"), [(0.1, 0.1), (0.101, 0.102), (0.5, 0.2), (2.0, None)])
def test_a_film_of_no_frame_is_refused_and_leaves_the_last_one(tmp_path, start, end):
    from anim import Frame, Scene, render

    path = tmp_path / "movie.mp4"
    path.write_bytes(b"previous")
    with pytest.raises(ValueError, match="no frame"):
        render(lambda _: Frame(Scene()), 1.0, str(path), start=start, end=end)
    assert path.read_bytes() == b"previous"


@pytest.mark.parametrize(("bits", "worst"), [(10, 0.41), (8, 1.64)])
def test_a_film_keeps_its_colours_and_the_slow_change_of_a_dark_area(tmp_path, bits, worst):
    # Read back as a player does, by the matrix the file names. Whole fields of one colour, so
    # that what is wrong is the conversion and its rounding: by half a step of luma (1 / 219) and
    # half a step of chroma (1 / 224, times 1.8556 in blue) at the most.
    path = tmp_path / "movie.mp4"
    colours = [(0, 160, 170), (200, 40, 40), (90, 60, 140), *((20 + i, 18, 30) for i in range(8))]
    with FFmpegOutput(str(path), 64, 64, crf=1, bits=bits) as out:
        for colour in colours:
            out.write_frame(bytes(colour) * (64 * 64))
    probe = ["ffprobe", "-v", "error", "-select_streams", "v", "-of", "csv=p=0", "-show_entries"]
    told = subprocess.run(
        [*probe, "stream=pix_fmt,color_range,color_space", str(path)],
        capture_output=True,
        text=True,
    ).stdout.strip()
    assert told == f"yuv420p{'10le' if bits == 10 else ''},tv,bt709"
    raw = [
        "ffmpeg",
        "-v",
        "error",
        "-i",
        str(path),
        "-pix_fmt",
        "yuv420p10le",
        "-f",
        "rawvideo",
        "-",
    ]
    planes = np.frombuffer(subprocess.run(raw, capture_output=True).stdout, np.uint16)
    planes = planes.reshape(len(colours), -1) / 4
    luma = (planes[:, : 64 * 64].mean(1) - 16) / 219
    blue, red = ((p.mean(1) - 128) / 224 for p in np.split(planes[:, 64 * 64 :], 2, axis=1))
    r, b = luma + 1.5748 * red, luma + 1.8556 * blue
    shown = 255 * np.stack([r, (luma - 0.2126 * r - 0.0722 * b) / 0.7152, b], 1)
    assert np.abs(shown - colours).max() < worst


def test_png_preserves_rgb_rows(tmp_path):
    path = tmp_path / "odd.PNG"
    pixels = bytes(range(255))
    save_image(str(path), pixels, 17, 5)
    with Image.open(path) as image:
        assert image.format == "PNG" and image.mode == "RGB"
        assert image.size == (17, 5)
        assert image.tobytes() == pixels


@pytest.mark.parametrize(("width", "height"), [(1, 65539), (1921, 57), (22223, 3)])
def test_png_preserves_rows_across_compression_strips(tmp_path, width, height):
    # Include incompressible data and rows predicted from their neighbours,
    # even when one RGB row is wider than a whole strip.
    rng = random.Random(1601)
    row = rng.randbytes(3 * width)
    rgb = b"".join(row if y % 3 else rng.randbytes(len(row)) for y in range(height))
    path = tmp_path / "strips.png"
    save_image(str(path), rgb, width, height)
    with Image.open(path) as image:
        image.verify()
    with Image.open(path) as image:
        assert image.size == (width, height)
        assert image.tobytes() == rgb
    encoded = path.read_bytes()
    save_image(str(path), rgb, width, height)
    assert path.read_bytes() == encoded


def test_still_writes_the_frame_buffer_to_png(tmp_path):
    from anim import Canvas, render_frame, render_still

    shot = Shot.load(ROOT / "scenes" / "prism.json")
    shot.canvas = Canvas(91, 51)
    shot.trace.rays = 4096

    def animate(ctx):
        return shot.scene

    path = tmp_path / "frame.png"
    render_still(animate, 1.0, str(path), settings=shot)
    expected = render_frame(animate, 1.0, settings=shot)
    with Image.open(path) as image:
        assert image.size == (91, 51)
        assert image.tobytes() == expected.pixels


@pytest.mark.parametrize("size", [(1, 2), (-1, -1), (0, 0), (2**30, 2**30)])
def test_png_rejects_invalid_buffer_before_writing(tmp_path, size):
    path = tmp_path / "last.png"
    path.write_bytes(b"good copy")
    with pytest.raises(RuntimeError, match="Invalid RGB"):
        _lpt2d.write_png(str(path), bytes(3), *size)
    assert path.read_bytes() == b"good copy"


def test_timeline_uses_actual_frame_times():
    timeline = Timeline(5, 30)
    for i in range(timeline.total_frames):
        start, end = timeline.time_at(i), timeline.time_at(i + 1)
        assert list(timeline.frames(start, end)) == [i]
        assert Timeline(end, 30).total_frames == i + 1
    assert list(timeline.frames(0.01, 0.04)) == [1]
    assert list(timeline.frames(-1, 0.01)) == [0]
    assert list(timeline.frames(4.91, 6, 2)) == [148]
    assert list(timeline.frames(0.1, 0.01, -1)) == [3, 2, 1]
    with pytest.raises(ValueError):
        timeline.frames(float("nan"))


def test_render_selects_only_the_requested_frame(tmp_path):
    from anim import Canvas, render

    timeline = Timeline(5, 30)
    shot = Shot.load(ROOT / "scenes" / "prism.json")
    shot.canvas = Canvas(64, 36)
    shot.trace.rays = 1000
    seen = []

    def animate(ctx):
        seen.append(ctx.frame)
        return shot.scene

    render(animate, timeline, str(tmp_path), settings=shot, start=4.1, end=timeline.time_at(124))
    assert seen == [123]


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_animation_matches_independent_frames(tmp_path, sampling):
    from anim import Canvas, Frame, render, render_frame

    shot = Shot.load(ROOT / "scenes" / "prism.json")
    shot.canvas = Canvas(160, 90)
    shot.trace.rays = 20_000
    timeline = Timeline(1, 8)

    def animate(ctx):
        return Frame(shot.scene, look={"exposure": ctx.frame / 4})

    render(animate, timeline, str(tmp_path), settings=shot, stride=2, sampling=sampling)
    paths = sorted(tmp_path.glob("*.ppm"))
    assert len(paths) == 4
    for i, path in enumerate(paths):
        expected = render_frame(animate, timeline, settings=shot, frame=i * 2, sampling=sampling)
        with Image.open(path) as image:
            assert image.tobytes() == expected.pixels


def test_resolve_frame_combines_callback_and_settings_for_planning():
    from anim import Camera2D, Canvas, Frame, PointLight, Scene, resolve_frame

    calls = []

    def animate(ctx):
        calls.append(ctx.frame)
        return Frame(
            Scene(lights=[PointLight(position=(ctx.time, 0))]),
            camera=Camera2D(bounds=[-2, -1, 2, 1]),
            look={"exposure": 2},
            trace={"rays": 4096},
        )

    settings = Shot(canvas=Canvas(128, 64))
    settings.trace.rays = 1024
    override = Camera2D(bounds=[-4, -2, 4, 2])
    shot = resolve_frame(animate, Timeline(1, 4), frame=2, settings=settings, camera=override)
    assert calls == [2]
    lamp = shot.scene.lights[0]
    assert isinstance(lamp, PointLight)
    assert tuple(lamp.position) == (0.5, 0)
    bounds = shot.camera.bounds
    assert bounds is not None
    assert tuple(bounds.min) == (-2, -1)
    assert shot.look.exposure == 2
    assert shot.trace.rays == 4096
    assert shot.canvas.width == 128
    assert settings.trace.rays == 1024
    assert not settings.scene.lights


def test_one_ears_plan_for_a_moving_lamp_and_an_independent_still(tmp_path):
    from anim import (
        Canvas,
        ProjectorLight,
        plan_ears,
        render,
        render_frame,
        render_still,
        resolve_frame,
    )

    shot = Shot.load(ROOT / "benchmarks" / "round" / "shots" / "crossing.json")
    shot.canvas = Canvas(160, 90)
    shot.trace.rays = 16_384
    timeline = Timeline(1, 3)

    def animate(ctx):
        lamp = shot.scene.lights[0]
        assert isinstance(lamp, ProjectorLight)
        lamp.position = (2.4, 0.87 - 0.2 * ctx.frame)
        return shot.scene

    plan = plan_ears(resolve_frame(animate, timeline, settings=shot))
    assert plan.decisions > 0
    render(animate, timeline, str(tmp_path), settings=shot, sampling=plan)
    frame = render_frame(animate, timeline, settings=shot, sampling=plan, frame=1)
    still = tmp_path / "frame.png"
    render_still(animate, timeline, str(still), settings=shot, sampling=plan, frame=1)
    # Check that all three entry points actually used the plan.
    with closing(_lpt2d.RenderSession(160, 90, sampling=plan)) as session:
        expected = session.render_shot(shot.to_cpp(), 1)
        session.clear_ears()
        assert session.render_shot(shot.to_cpp(), 1).pixels != expected.pixels
    assert frame.pixels == expected.pixels
    for path in (still, tmp_path / "frame_000001.ppm"):
        with Image.open(path) as image:
            assert image.tobytes() == expected.pixels


def test_weighted_sampling_is_the_default_of_every_export_and_leaves_the_shot_alone(tmp_path):
    from anim import Canvas, render_frame, render_still

    shot = Shot.load(ROOT / "benchmarks" / "round" / "shots" / "bowl.json")
    shot.canvas = Canvas(160, 90)
    shot.trace.rays = 24577
    shot.trace.seed_mode = "decorrelated"
    original = tmp_path / "before.json"
    saved = tmp_path / "after.json"
    shot.save(original)

    def animate(ctx):
        return shot.scene

    baseline = render_frame(animate, 1.0, settings=shot, frame=3, sampling="standard")
    weighted = render_frame(animate, 1.0, settings=shot, frame=3, sampling="weighted")
    assert weighted.pixels != baseline.pixels
    assert weighted.total_rays == baseline.total_rays == shot.trace.rays
    still, cli = tmp_path / "still.png", tmp_path / "cli.png"
    render_still(animate, 1.0, str(still), settings=shot, frame=3)
    args = [CLI, "--scene", original, "--frame", "3"]
    subprocess.run([*args, "--output", cli], check=True)
    subprocess.run([*args, "--save-shot", saved], check=True)
    for path in (still, cli):
        with Image.open(path) as image:
            assert image.tobytes() == weighted.pixels
    assert saved.read_bytes() == original.read_bytes()
    assert render_frame(animate, 1.0, settings=shot, frame=3).pixels == weighted.pixels


def test_unknown_sampling_is_rejected():
    with pytest.raises(ValueError, match="sampling"):
        _lpt2d.RenderSession(16, 16, sampling="unknown")
    failed = subprocess.run([CLI, "--sampling", "unknown"], capture_output=True)
    assert failed.returncode and b"sampling" in failed.stderr


@pytest.mark.parametrize("fail_at", [1, 3])
def test_video_writer_failure_preserves_previous_movie(tmp_path, monkeypatch, fail_at):
    from anim import Canvas, Frame, Scene, render

    path = tmp_path / "movie.mp4"
    path.write_bytes(b"previous")
    written = 0
    write = FFmpegOutput.write_frame

    def failing_write(out, pixels):
        nonlocal written
        written += 1
        if written == fail_at:
            raise OSError("pipe failed")
        write(out, pixels)

    monkeypatch.setattr(FFmpegOutput, "write_frame", failing_write)
    with pytest.raises(OSError, match="pipe failed"):
        render(
            lambda _: Frame(Scene()),
            Timeline(1, 3),
            str(path),
            settings=Shot(canvas=Canvas(16, 16)),
        )
    assert written == fail_at
    assert path.read_bytes() == b"previous"
