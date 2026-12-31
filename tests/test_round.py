"""Small, deterministic checks on the same inputs used for paired GPU timings."""

import json
from collections import Counter

import pytest

import _lpt2d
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


def test_round_light_and_pixels_survive_scene_changes():
    """Compare every frame with itself after visiting other scenes in a different order."""
    rows = round_suite.shots()
    session = _lpt2d.RenderSession(160, 90)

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


def test_comparison_checks_each_buffer_and_both_builds():
    stable = [("a", "a"), ("a", "a")]
    assert round_suite.differences({"shot": {"rgb": stable, "hdr": stable}}) == []
    result = {"rgb": [("a", "a"), ("a", "b")], "hdr": [("x", "y"), ("x", "y")]}
    assert round_suite.differences({"shot": result}) == [
        "shot/rgb differs between builds",
        "shot/rgb changed within candidate",
        "shot/hdr differs between builds",
    ]


def test_changed_input_fails_before_rendering():
    row = round_suite.shots("core")[0]
    with pytest.raises(ValueError, match="Changed input"):
        round_suite.shot_bytes({**row, "sha256": "0" * 64})
