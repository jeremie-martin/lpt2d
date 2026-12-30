"""Publication of shots, stills, frames and movies."""

import resource
import signal
import subprocess

import pytest
from _render import CLI
from PIL import Image

import _lpt2d
from anim import FFmpegOutput, Shot, save_image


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
    assert path.read_bytes()[4:8] == b"ftyp"
    assert list(tmp_path.iterdir()) == [path]


def test_png_preserves_rgb_rows(tmp_path):
    path = tmp_path / "odd.PNG"
    pixels = bytes(range(255))
    save_image(str(path), pixels, 17, 5)
    with Image.open(path) as image:
        assert image.format == "PNG" and image.mode == "RGB"
        assert image.size == (17, 5)
        assert image.tobytes() == pixels


@pytest.mark.parametrize("size", [(1, 2), (-1, -1), (0, 0), (2**30, 2**30)])
def test_png_rejects_invalid_buffer_before_writing(tmp_path, size):
    path = tmp_path / "last.png"
    path.write_bytes(b"good copy")
    with pytest.raises(RuntimeError, match="Invalid RGB"):
        _lpt2d.write_png(str(path), bytes(3), *size)
    assert path.read_bytes() == b"good copy"
