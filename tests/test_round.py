"""Small, deterministic checks on the same inputs used for paired GPU timings."""

import json
from collections import Counter
from contextlib import closing
from pathlib import Path

import pytest

import _lpt2d
from tools import bench
from tools import bench_round as round_suite


def test_round_inputs():
    rows = round_suite.shots()
    assert Counter(row["group"] for row in rows) == {"core": 12, "stress": 2, "motion": 9}
    for row in rows:
        doc = json.loads(round_suite.shot_bytes(row))
        assert doc["trace"]["seed_mode"] == "deterministic"
        assert doc["canvas"]["width"] * 9 == doc["canvas"]["height"] * 16


@pytest.mark.parametrize(
    ("sequence", "changes"),
    [("venetian", {"lights"}), ("counterweight", {"shapes"}), ("open_cup", {"lights", "shapes"})],
)
def test_motion_changes_only_the_intended_inputs(sequence, changes):
    rows = [r for r in round_suite.shots("motion") if r["name"].startswith(sequence + "-")]
    assert [r["frame"] for r in rows] == [0, 37, 75]
    first, *rest = [json.loads(round_suite.shot_bytes(row)) for row in rows]
    for doc in rest:
        assert doc.keys() == first.keys()
        assert {k for k in doc if doc[k] != first[k]} == changes


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_round_light_and_pixels_survive_scene_changes(sampling):
    """Compare every frame with itself after visiting other scenes in a different order."""
    rows = round_suite.shots()
    session = _lpt2d.RenderSession(160, 90, sampling=sampling)

    def render(row):
        shot = round_suite.load_shot(_lpt2d, row, (160, 90), 16_384)
        frame = session.render_shot(shot, row["frame"])
        assert frame.total_rays == 16_384
        return frame.pixels, session.read_light().tobytes()

    try:
        initial = {row["name"]: render(row) for row in rows}
        # A stale buffer returned for every scene would also agree with itself.
        assert len({light for _, light in initial.values()}) == len(rows)
        for row in rows[::2] + rows[1::2]:
            rgb, light = render(row)
            expected_rgb, expected_light = initial[row["name"]]
            assert light == expected_light, row["name"]
            assert rgb == expected_rgb, row["name"]
    finally:
        session.close()


@pytest.mark.parametrize("sampling", round_suite.EARS_METHODS)
def test_independent_ears_timing_includes_fit_and_leaves_the_right_frame(sampling):
    size = (96, 54)
    rays = 16_384
    row = next(r for r in round_suite.shots("core") if r["name"] == "bowl")
    with round_suite.renderer(Path(_lpt2d.__file__), size, sampling) as worker:
        result = round_suite.render(worker, row, rays, fit=True)
        assert result["pilot_rays"] == 1024
        assert 0 < result["pilot_ms"] <= result["frame_ms"]
        round_suite.response(worker, row, rays, plan={})
        replay = round_suite.render(worker, row, rays)
        assert "pilot_ms" not in replay
        for key in ("rgb", "hdr"):
            assert result[key] == replay[key]


def test_stage_profile_separates_the_pilot_from_path_counts():
    row = next(r for r in round_suite.shots("core") if r["name"] == "bowl")
    shot = round_suite.load_shot(_lpt2d, row, (96, 54), 16_384)
    result = bench.measure(shot, 1, True, 0, "ears-roulette")
    assert result["sampling"] == "ears-roulette"
    assert result["pilot_rays"] == 1024
    assert result["rays"] == 16_384
    assert result["extra_paths"] == result["splits"] == 0
    assert result["pilot_ms"] > 0
    assert result["decisions"] > 0
    assert result["segments"] > 0


def test_comparison_checks_each_buffer_and_both_builds():
    stable = [("a", "a"), ("a", "a")]
    assert round_suite.differences({"shot": {"rgb": stable, "hdr": stable}}) == []
    result = {
        "rgb": [("a", "a"), ("a", "b")],
        "hdr": [("x", "y"), ("x", "y")],
        "delta": {
            "rgb": {"changed_fraction": 0.5, "mean_abs": 1, "max_abs": 3},
            "hdr": {"changed_fraction": 1, "mean_abs": 0.1, "max_abs": 0.2},
        },
    }
    assert round_suite.differences({"shot": result}) == [
        "shot/rgb differs between builds — 50.000% pixels changed, mean absolute difference 1, max 3",
        "shot/rgb changed within candidate",
        "shot/hdr differs between builds — 100.000% pixels changed, mean absolute difference 0.1, max 0.2",
    ]


def test_changed_input_fails_before_rendering():
    row = round_suite.shots("core")[0]
    with pytest.raises(ValueError, match="Changed input"):
        round_suite.shot_bytes({**row, "sha256": "0" * 64})


def test_rgb_difference_counts_pixels_once_and_subtracts_without_byte_wrap():
    before = bytes([255, 0, 0, 100, 100, 100])
    after = bytes([0, 3, 0, 100, 100, 100])
    assert round_suite.delta(before, after, "rgb") == {
        "changed_fraction": 0.5,
        "mean_abs": 43.0,
        "max_abs": 255.0,
    }


def test_hdr_difference_preserves_small_changes_before_display_rounding():
    import numpy as np

    before = np.ones(3, dtype=np.float32)
    after = before.copy()
    after[0] += np.finfo(np.float32).eps
    stats = round_suite.delta(before.tobytes(), after.tobytes(), "hdr")
    assert stats["changed_fraction"] == 1
    assert stats["max_abs"] == np.finfo(np.float32).eps


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_animation_crossing_the_ray_grid_threshold_matches_independent_frames(sampling):
    row = next(row for row in round_suite.shots("core") if row["name"] == "pollen")
    size = (160, 90)
    with closing(_lpt2d.RenderSession(*size, sampling=sampling)) as session:
        for rays in (16_384, 500_000, 16_384):
            shot = round_suite.load_shot(_lpt2d, row, size, rays)
            frame = session.render_animation_frame(shot, 0)
            light = session.read_light().tobytes()
            with closing(_lpt2d.RenderSession(*size, sampling=sampling)) as fresh:
                assert frame.pixels == fresh.render_shot(shot, 0).pixels
                assert light == fresh.read_light().tobytes()
