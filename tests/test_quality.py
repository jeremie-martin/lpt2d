"""The sampling benchmark must notice errors that can hide in a frame average."""

import csv
import json
import weakref
from pathlib import Path

import numpy as np
import pytest

import _lpt2d
from tools import bench_quality as quality
from tools import bench_round


def adjacent():
    return {case.name: case for case in quality.cases("adjacent")}


def test_continuation_panels_and_private_snapshot_resolution(tmp_path, monkeypatch):
    with (bench_round.SUITE / "continuation.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    main = [r for r in rows if r["group"] == "main"]
    assert len({r["case"] for r in main}) == 51
    assert sum(r["frame"] == "91" for r in main) == 7
    assert len([r for r in rows if r["group"] == "split"]) == 15
    assert [r["sha256"] for r in main[:12]] == [r["sha256"] for r in bench_round.shots("core")]
    assert len({(r["case"], r["frame"]) for r in rows}) == len(rows) == 87

    raw = bench_round.shot_bytes(bench_round.shots("stress")[0])
    index = tmp_path / "continuation.csv"
    index.write_text(f"case,frame,group,sha256\na,0,main,{bench_round.digest(raw)}\n")
    path = tmp_path / "private-name.json"
    path.write_bytes(raw)
    monkeypatch.setattr(quality.suite, "shots", lambda group: [])
    monkeypatch.setattr(quality.suite, "SUITE", tmp_path)
    (case,) = quality.cases("main", sources=tmp_path)
    assert case.name == "a" and case.rows[0]["name"] == "a-0"
    assert bench_round.shot_bytes(case.rows[0]) == raw
    path.write_bytes(raw + b"\n")
    with pytest.raises(ValueError, match="Missing a frame"):
        list(quality.cases("main", sources=tmp_path))


def test_adjacent_frames_cover_the_intended_motion():
    changes = {
        "scroll_blue": {"lights": [["position"]]},
        "venetian": {"lights": [["direction"]]},
        "two_lamps": {"lights": [["direction", "position"]] * 2},
        "lighthouse": {"lights": [["direction"]] * 2},
        "counterweight": {"shapes": [["center"]] * 2},
        "prism_spectrum": {"shapes": [["vertices"]]},
        "open_cup": {"lights": [["direction", "position"]], "shapes": [["center"]] * 2},
        "tesserae": {"lights": [["intensity"]]},
    }
    clips = adjacent()
    assert clips.keys() == changes.keys()
    for name, case in clips.items():
        rows = case.rows
        assert case.calibration is not None
        assert case.calibration["name"] == f"{name}-0"
        assert case.calibration["frame"] == 0
        assert [row["frame"] for row in rows] == [36, 37, 38]
        assert [row["name"] for row in rows] == [f"{name}-{i}" for i in (36, 37, 38)]
        a, b, c = [json.loads(bench_round.shot_bytes(row)) for row in rows]
        for neighbour in a, c, json.loads(bench_round.shot_bytes(case.calibration)):
            assert neighbour.keys() == b.keys()
            assert {k for k in b if neighbour[k] != b[k]} == changes[name].keys()
            for kind, expected in changes[name].items():
                pairs = zip(b[kind], neighbour[kind], strict=True)
                assert [
                    sorted(k for k in x if x[k] != y[k]) for x, y in pairs if x != y
                ] == expected


def test_authored_curve_preserves_per_scene_budgets(tmp_path):
    args = quality.parse_args(["build", "--authored", "--out", str(tmp_path / "r.json")])
    assert (args.width, args.height) == (1920, 1080)
    clips = adjacent()
    assert quality.authored_budgets(clips["lighthouse"].rows) == (
        [4_000_000, 8_000_000, 10_000_000, 12_000_000, 14_000_000, 16_000_000],
        134_217_728,
    )
    budgets, ref = quality.authored_budgets(clips["open_cup"].rows)
    assert (budgets[-1], ref) == (40_000_000, 536_870_912)
    with pytest.raises(ValueError, match="varying ray counts"):
        quality.authored_budgets([clips["lighthouse"].rows[0], clips["open_cup"].rows[0]])


def test_local_stills_are_pinned_separately_and_cannot_replace_a_round_result(tmp_path):
    a, b = adjacent()["two_lamps"].rows[:2]
    path = tmp_path / "my shot.json"
    path.write_bytes(bench_round.shot_bytes(a))
    cases = list(quality.cases("core", [str(path), "bowl"]))
    assert [s.name for s in cases] == ["my shot", "bowl"]
    first, second = [case.rows[0] for case in cases]
    assert first["sha256"] == a["sha256"]
    assert second["group"] == "core"
    path.write_bytes(bench_round.shot_bytes(b))
    with pytest.raises(ValueError, match="Changed input"):
        bench_round.shot_bytes(first)
    duplicate = path.rename(tmp_path / "bowl.json")
    with pytest.raises(ValueError, match="Duplicate shot"):
        list(quality.cases("core", ["bowl", str(duplicate)]))
    with pytest.raises(ValueError, match="Unknown Round shot"):
        list(quality.cases("core", ["missing"]))


def test_authored_references_and_budgets_are_local_to_the_case(tmp_path):
    a, b = adjacent()["scroll_blue"].rows[:2]
    for row in (a, b):
        data = json.loads(bench_round.shot_bytes(row))
        data["trace"]["rays"] = 1024
        (tmp_path / row["name"]).write_text(json.dumps(data))
    out = tmp_path / "compare.json"
    args = quality.parse_args(
        [
            str(Path(_lpt2d.__file__).parent),
            "--authored",
            "--clip",
            str(tmp_path / a["name"]),
            str(tmp_path / b["name"]),
            "--width",
            "96",
            "--seeds",
            "2",
            "--out",
            str(out),
        ]
    )
    quality.compare(args)
    record = json.loads(out.read_bytes())["results"]["clip"]
    assert record["reference_rays"] == 8192
    assert [t["rays"] for t in record["trials"]] == [256, 512, 640, 768, 896, 1024]
    assert record["trials"][-1]["runs"][0]["traced_rays"] == [[1024, 1024]] * 2


def test_screen_spends_the_fraction_only_on_the_candidate(tmp_path, capsys):
    source = next(s for s in bench_round.shots() if s["name"] == "bowl")
    data = json.loads(bench_round.shot_bytes(source))
    data["trace"]["rays"] = 8192
    shot = tmp_path / "test.json"
    shot.write_text(json.dumps(data))
    out = tmp_path / "report.json"
    binary = Path(_lpt2d.__file__)
    args = quality.parse_args(
        [
            str(binary.parent),
            "--width",
            "96",
            "--screen",
            "0.5",
            "--sampling",
            "weighted",
            "--shot",
            str(shot),
            "--out",
            str(out),
        ]
    )
    quality.compare(args)
    log = capsys.readouterr().out
    assert "Preliminary screen" in log
    assert "96 × 54, 2 scrambles" in log
    assert "References use standard sampling. Baseline uses standard sampling" in log
    assert "Candidate uses weighted sampling" in log
    report = json.loads(out.read_bytes())
    assert report["screen"] == 0.5 and report["seeds"] == 2
    result = report["results"]["test"]
    assert result["reference_rays"] == 8192
    assert len(result["trials"]) == 1
    trial = result["trials"][0]
    assert trial["rays"] == result["matches"][0]["baseline_rays"] == 8192
    assert trial["candidate_rays"] == 4096
    row = quality.snapshot(shot)
    with bench_round.renderers(
        [binary, binary], (96, 54), methods=["standard", "weighted"]
    ) as workers:
        for i, rays in enumerate((8192, 4096)):
            run = trial["runs"][i]
            assert run["traced_rays"] == [[rays], [rays]]
            _, _, hashes, _ = quality.render(workers[i], [row], rays, 1, False)
            assert run["last_seed_hashes"] == hashes
            assert hashes not in result["references"]
    # A match must report the candidate budget even when the baseline
    # never ran at that count.
    before, after = trial["runs"]
    after.update(hdr=before["hdr"], rgb=before["rgb"])
    result["matches"] = quality.matches([trial])
    assert result["matches"][0]["fastest_rays_checked"] == 4096
    assert "4,096 rays against 8,192" in quality.summary(result)


@pytest.mark.parametrize(
    "extra",
    [
        ["0"],
        ["-1"],
        ["1.01"],
        ["nan"],
        ["0.5", "--authored"],
        ["0.5", "--rgb-noise", "2"],
        ["0.5", "--reference-rays", "100"],
    ],
)
def test_screen_rejects_bad_fractions_and_conflicting_budgets(tmp_path, extra):
    with pytest.raises(SystemExit):
        quality.parse_args(["build", "--screen", *extra, "--out", str(tmp_path / "r.json")])


def test_constant_shift_has_bias_without_noise_even_across_black():
    reference = np.zeros((1, 21, 33, 3), dtype=np.float32)
    scores = quality.Errors(quality.Reference(reference, reference))
    for _ in range(4):
        scores.add(reference + [-1.0, 0.0, 1.0])
    result = scores.report()
    assert result["channel_drift"] == [-1, 0, 1]
    assert result["noise_rms"] == 0
    assert result["bias_squared"] == pytest.approx(2 / 3)
    assert result["rmse"] ** 2 == pytest.approx(2 / 3)


def test_reference_and_trial_noise_are_separate_from_persistent_error():
    blank = np.zeros((1, 1, 1, 3), dtype=np.uint8)
    scores = quality.Errors(quality.Reference(blank + 8, blank + 12))
    for level in (7, 9, 11, 13):
        scores.add(blank + level)
    result = scores.report()
    assert result["sample_mse"] == [9, 1, 1, 9]
    assert result["reference_noise_rms"] == 2
    assert result["noise_rms"] ** 2 == pytest.approx(20 / 3)
    assert result["channel_drift"] == [0, 0, 0]
    assert result["bias_squared"] == pytest.approx(-4 - 5 / 3)


def test_only_the_shared_target_survives_between_budgets(tmp_path, monkeypatch):
    args = quality.parse_args(
        ["build", "--rays", "8", "16", "--seeds", "2", "--out", str(tmp_path / "r.json")]
    )
    targets = []
    sums = weakref.WeakSet()

    class Tracked(quality.Errors):
        def __init__(self, reference):
            super().__init__(reference)
            targets.append(weakref.ref(reference))
            sums.add(self)
            assert targets[(len(targets) - 1) % 2]() is reference
            assert len(sums) <= 4  # HDR and RGB per worker

    def sample(worker, rows, rays, seed, vary, **kwargs):
        frame = np.zeros((1, 1, 1, 3))
        return {"hdr": frame, "rgb": frame}, [1], [seed], [rays]

    monkeypatch.setattr(quality, "render", sample)
    monkeypatch.setattr(quality, "Errors", Tracked)
    report = quality.measure(bench_round.shots()[:1], [0, 1], args, reference_worker=0)
    assert len(report["trials"]) == 2
    assert not sums and all(ref() is None for ref in targets)


def test_a_missed_feature_at_the_edge_does_not_disappear_in_the_average():
    light = np.zeros((1, 65, 97, 3))
    light[0, -17:, -17:] = 2
    scores = quality.Errors(quality.Reference(light, light))
    scores.add(np.zeros_like(light))
    scores.add(np.zeros_like(light))
    result = scores.report()
    assert result["rmse"] == pytest.approx(2 * 17 / np.sqrt(65 * 97))
    assert result["worst_tile_rmse"] == 2


def test_clip_match_reports_a_regression_on_an_individual_transition():
    def errors(values):
        trial = np.asarray(values, dtype=float)[:, None, None, None]
        blank = np.zeros_like(trial)
        scores = quality.Errors(quality.Reference(blank, blank))
        scores.add(trial)
        scores.add(-trial)
        return scores.report()

    def run(motion, ms=1):
        still = errors([1, 2, 1])
        return dict(
            hdr=still,
            rgb=still,
            hdr_change=motion,
            rgb_change=motion,
            median_ms=ms,
            rays_per_frame=8,
        )

    base = run(errors([4, 1]))
    motion = errors([1, 2])
    candidate = run(motion)
    assert motion["by_frame"][1] == {
        "rmse": 2,
        "coarse_rmse": 2,
        "worst_tile_rmse": 2,
    }
    trials = [{"rays": 8, "runs": [base, candidate]}]
    matches = quality.matches(trials)
    assert matches[0]["fastest_rays_within_error"] == 8
    assert matches[0]["fastest_rays_checked"] is None
    text = quality.summary({"trials": trials, "matches": matches})
    assert "3/3 frames" in text
    assert "1/2 transitions" in text
    assert "Matched all observed checks" not in text

    slower = run(errors([2, 1]), ms=2)
    trials.append({"rays": 16, "runs": [base, slower]})
    matches = quality.matches(trials)
    assert matches[-1]["fastest_rays_stable"] == 8
    assert matches[-1]["fastest_rays_checked"] == 16
    text = quality.summary({"trials": trials, "matches": matches})
    assert "2/2 transitions" in text
    assert "No time saved" in text


def test_omitting_a_pair_finds_the_new_worst_tile_and_flags_a_fragile_match():
    blank = np.zeros((1, 16, 32, 3))
    peak = blank.copy()
    peak[:, :, :16] = 4
    other = blank.copy()
    other[:, :, 16:] = 3

    def run(images, ms):
        scores = quality.Errors(quality.Reference(blank, blank))
        for image in images:
            scores.add(image)
        errors = scores.report()
        return {"median_ms": ms, "rays_per_frame": 120, "hdr": errors, "rgb": errors}

    base = run([blank + 2.7] * 4, 3)
    fast = run([peak, other, other, other], 1)
    robust = run([blank + 2] * 4, 2)
    omissions = fast["hdr"]["omit_one"]
    assert omissions[0]["worst_tile_rmse"] == 3
    assert omissions[1]["worst_tile_rmse"] == pytest.approx(np.sqrt(6))
    assert omissions[0]["coarse_rmse"] == omissions[0]["rmse"] == pytest.approx(3 / np.sqrt(2))
    trials = [
        {"rays": 100, "runs": [base, fast]},
        {"rays": 200, "runs": [base, robust]},
    ]
    matches = quality.matches(trials)
    assert matches[-1]["fastest_rays_within_error"] == 100
    assert matches[-1]["fastest_rays_stable"] == 200
    assert matches[-1]["fastest_rays_checked"] == 200
    assert "Matched all observed checks at 200" in quality.summary(
        {"trials": trials, "matches": matches}
    )


def test_coherent_noise_survives_averaging_even_when_pixel_errors_match():
    ref = np.zeros((1, 16, 32, 3))
    for period, coarse_rmse in [(1, 0), (16, 1)]:
        noise = np.ones_like(ref)
        noise[:, :, (np.arange(32) // period) % 2 == 0] *= -1
        scores = quality.Errors(quality.Reference(ref, ref))
        scores.add(ref + noise)
        scores.add(ref - noise)
        result = scores.report()
        assert result["rmse"] == result["worst_tile_rmse"] == 1
        assert result["coarse_rmse"] == coarse_rmse


def test_temporal_error_removes_real_motion_and_keeps_flicker():
    ref = np.array([245, 5, 245], dtype=np.uint8)[:, None, None, None]
    ref = np.broadcast_to(ref, (3, 1, 1, 3))
    steady = ref + 3
    flickering = steady.copy()
    flickering[1] -= 6
    for series, change in [(steady, 0), (flickering, 6)]:
        scores = quality.Errors(quality.Reference(ref, ref))
        delta = quality.changes(ref)
        temporal = quality.Errors(quality.Reference(delta, delta))
        for _ in range(2):
            scores.add(series)
            temporal.add(quality.changes(series))
        assert scores.report()["rmse"] == 3
        assert temporal.report()["rmse"] == change
    assert delta[:, 0, 0, 0].tolist() == [-240, 240]


@pytest.mark.parametrize(
    "flags",
    [
        "--seeds 3",
        "--width 95",
        "--height 0",
        "--width -1 --height 16",
        "--rays 100 100",
        "--authored --rays 100",
        "--authored --reference-rays 32768",
        "--rays 0",
        "--pilot-rays 0",
        "--pilot-seed 123",
        "--group main",
        "--sources inputs",
        "--sampling batch --pilot-seed -1",
        "--baseline-sampling fixed --pilot-seed 4294967296",
        "--rgb-noise -1",
        "--rgb-noise nan",
        "--rgb-noise inf",
        "--rays 1024 --reference-rays 1024",
        f"--reference-seed {quality.REFERENCE_START - 1}",
        f"--reference-seed {2**31 - 1}",
        "--vary-seeds",
        "--clip a.json",
        "--calibrate-on a.json",
        "--clip a.json b.json --calibrate-on x.json",
        f"--clip a b c d --vary-seeds --first-seed {quality.REFERENCE_START - 23}",
        f"--group adjacent --vary-seeds --first-seed {quality.REFERENCE_START - 17}",
    ],
)
def test_invalid_comparisons_are_rejected_before_rendering(tmp_path, flags):
    with pytest.raises(SystemExit) as error:
        quality.parse_args(["build", "--out", str(tmp_path / "r.json"), *flags.split()])
    assert error.value.code == 2


def test_local_clip_can_start_in_the_dark_and_calibrate_outside_the_window(tmp_path):
    rows = adjacent()["open_cup"].rows
    pilot, middle, last = map(bench_round.shot_bytes, rows)
    dark = json.loads(middle)
    dark["lights"] = []
    dark["sky"]["intensity"] = 0
    for material in dark["materials"].values():
        material["emission"] = 0
    for name, data in zip(
        ["pilot", "a", "b", "c"], [pilot, json.dumps(dark).encode(), middle, last], strict=True
    ):
        (tmp_path / f"{name}.json").write_bytes(data)
    out = tmp_path / "report.json"
    args = quality.parse_args(
        [
            str(Path(_lpt2d.__file__).parent),
            "--clip",
            *[str(tmp_path / f"{name}.json") for name in "abc"],
            "--sampling",
            "planned",
            "--calibrate-on",
            str(tmp_path / "pilot.json"),
            "--pilot-rays",
            "1024",
            "--width",
            "96",
            "--rays",
            "4096",
            "--reference-rays",
            "16384",
            "--seeds",
            "2",
            "--out",
            str(out),
        ]
    )
    quality.compare(args)
    report = json.loads(out.read_bytes())["results"]["clip"]
    assert [r["name"] for r in report["inputs"]] == list("abc")
    assert report["plans"][1]["input"] == rows[0]["sha256"]
    for result in report["trials"][0]["runs"]:
        assert result["traced_rays"][0][0] == 0
        assert result["hdr"]["by_frame"][0]["rmse"] == 0
        assert len(result["rgb_change"]["by_frame"]) == 2


def test_both_builds_see_the_same_trials_against_independent_references(tmp_path):
    row = next(r for r in bench_round.shots() if r["name"] == "bowl")
    binary = Path(_lpt2d.__file__)
    args = quality.parse_args(
        [
            "build",
            "--out",
            str(tmp_path / "r.json"),
            "--width",
            "96",
            "--rays",
            "4096",
            "--reference-rays",
            "16384",
            "--reference-seed",
            str(quality.REFERENCE_START + 20),
            "--seeds",
            "2",
        ]
    )
    with bench_round.renderers([binary, binary], (96, 54)) as workers:
        a, _, hashes, _ = quality.render(workers[0], [row], 4096, 0, False)
        b, _, same, _ = quality.render(workers[1], [row], 4096, 0, False)
        c, _, other, _ = quality.render(workers[0], [row], 4096, 1, False)
        assert hashes == same and hashes != other
        for key in ("hdr", "rgb"):
            np.testing.assert_array_equal(a[key], b[key])
            assert np.any(a[key] != c[key])
        report = quality.measure([row], workers, args, reference_worker=workers[0])
        first, second = report["trials"][0]["runs"]
        assert first["last_seed_hashes"] == second["last_seed_hashes"] == other
        ref_a, ref_b = report["references"]
        assert ref_a != ref_b
        for i, ref in enumerate((ref_a, ref_b)):
            _, _, independent, _ = quality.render(
                workers[0], [row], 16384, quality.REFERENCE_START + 20 + i, False
            )
            assert ref == independent
        for key in ("hdr", "rgb"):
            assert first[key] == second[key]
            assert first[key]["noise_rms"] > 0
            assert len(first[key]["sample_mse"]) == 2


@pytest.mark.parametrize("seed_mode", ["deterministic", "decorrelated"])
def test_playback_accounts_for_look_reuse_without_changing_the_scrambles(tmp_path, seed_mode):
    base = json.loads(bench_round.shot_bytes(bench_round.shots()[0]))
    base["trace"]["seed_mode"] = seed_mode
    clip = []
    for i, exposure in enumerate([-1, 0, -1]):
        base["look"]["exposure"] = exposure
        path = tmp_path / f"{i}.json"
        path.write_text(json.dumps(base))
        clip.append(str(path))
    out = tmp_path / "r.json"
    args = quality.parse_args(
        [
            str(Path(_lpt2d.__file__).parent),
            "--clip",
            *clip,
            "--width",
            "96",
            "--rays",
            "4096",
            "--reference-rays",
            "16384",
            "--seeds",
            "2",
            "--out",
            str(out),
        ]
    )
    quality.compare(args)
    run = json.loads(out.read_bytes())["results"]["clip"]["trials"][0]["runs"][0]
    assert run["traced_rays"] == [[4096] * 3] * 2
    expected = [4096, 0, 0] if seed_mode == "deterministic" else [4096] * 3
    assert run["playback"]["traced_rays"] == [expected] * quality.TIMING_TRIALS
    assert run["playback"]["rays_per_frame"] == pytest.approx(sum(expected) / 3)


def test_controls_share_the_pilot_seed_and_use_an_independent_reference_build(tmp_path):
    import shutil

    binary = Path(_lpt2d.__file__)
    shutil.copyfile(binary, tmp_path / binary.name)
    out = tmp_path / "r.json"
    args = quality.parse_args(
        [
            str(binary.parent),
            "--reference-build",
            str(tmp_path),
            "--reference-sampling",
            "standard",
            "--baseline-sampling",
            "batch",
            "--sampling",
            "fixed",
            "--pilot-seed",
            "161",
            "--width",
            "96",
            "--shot",
            "pollen",
            "--rays",
            "4096",
            "--reference-rays",
            "16384",
            "--seeds",
            "2",
            "--out",
            str(out),
        ]
    )
    quality.compare(args)
    report = json.loads(out.read_bytes())
    assert report["reference_build"] == {
        "path": str(tmp_path / binary.name),
        "sha256": bench_round.digest(binary.read_bytes()),
        "sampling": "standard",
    }
    assert report["pilot_seed"] == 161
    result = report["results"]["pollen"]
    row = next(quality.cases("core", ["pollen"])).rows[0]
    with bench_round.renderers([binary] * 2, (96, 54), methods=["standard", "weighted"]) as (a, b):
        for i, hashes in enumerate(result["references"]):
            assert hashes == quality.render(a, [row], 16384, quality.REFERENCE_START + i, False)[2]
        run, other = result["trials"][0]["runs"]
        assert run["last_seed_hashes"] == quality.render(b, [row], 4096, 1, False)[2]
        assert run["last_seed_hashes"] != other["last_seed_hashes"]
    batch, fixed = result["plans"]
    assert (batch["mode"], fixed["mode"]) == ("weighted", "roulette")
    assert batch["decisions"] == fixed["decisions"] > 0
    shot = bench_round.load_shot(_lpt2d, row, (96, 54), 4096)
    session = _lpt2d.RenderSession(96, 54, sampling="weighted")
    try:
        plan = session._sampling_control(shot, seed=161, rate=4)
        assert plan.terminated == fixed["terminated"]
    finally:
        session.close()
    for plan, trial in zip(result["plans"], [run, other], strict=True):
        assert trial["rays_per_frame"] == 4096 + plan["pilot_rays"]
        assert trial["median_ms"] == pytest.approx(np.mean(trial["frame_ms"]) + plan["pilot_ms"])


def test_budget_matching_does_not_extrapolate_or_trade_away_a_local_error():
    def run(ms, rmse, tile):
        values = {"rmse": rmse, "worst_tile_rmse": tile, "coarse_rmse": rmse}
        values["omit_one"] = [values.copy()] * 2
        return {"median_ms": ms, "rays_per_frame": 120, "hdr": values, "rgb": values}

    trials = [
        {"rays": 100, "runs": [run(2, 4, 9), run(3, 5, 12)]},
        {"rays": 200, "runs": [run(6, 3, 6), run(5, 2, 7)]},
        {"rays": 400, "runs": [run(10, 1, 2), run(9, 2, 5)]},
    ]
    trials[-1]["runs"][1]["rays_per_frame"] = 80
    first, middle, last = quality.matches(trials)
    assert first["most_rays_within_time"] is None
    assert first["fastest_rays_within_error"] == 200
    assert first["fewest_traced_rays_per_frame_within_error"] == 80
    assert middle["most_rays_within_time"] == 200
    assert middle["fastest_rays_within_error"] == 400
    assert last["fastest_rays_within_error"] is None
    for t in trials:
        for r in t["runs"]:
            r.update(hdr_change=r["hdr"], rgb_change=r["rgb"])
    trials[-1]["runs"][1]["rgb_change"] = dict(trials[-1]["runs"][1]["rgb"], coarse_rmse=4)
    assert quality.matches(trials)[1]["fastest_rays_within_error"] is None


def test_candidate_defaults_to_the_baseline_method(tmp_path):
    argv = ["build", "--out", str(tmp_path / "study.json"), "--baseline-sampling", "weighted"]
    assert quality.parse_args(argv).sampling == "weighted"
    args = quality.parse_args([*argv, "--sampling", "ears"])
    assert (args.baseline_sampling, args.sampling, args.reference_sampling) == (
        "weighted",
        "ears",
        "standard",
    )


def test_time_budget_leaves_room_to_increase_the_ray_count(tmp_path):
    args = quality.parse_args(
        ["build", "--match-time", "30000000", "--out", str(tmp_path / "r.json")]
    )
    assert args.rays == [30_000_000]
    assert args.reference_rays == 2**28


def test_time_budget_measures_the_slope_including_fixed_cost_and_charges_the_plan_once():
    calls = []

    def frame(worker, rays, seed, *, warmup):
        assert warmup  # no pixels or errors used to set the budget
        calls.append((worker, seed))
        # A two-frame clip. Baseline 100 + 100 ms. Candidate 30 + rays / 4
        # per frame plus a 20 ms pilot per clip. Match at 240 rays per frame.
        t = 100 if worker == "base" else 30 + rays / 4
        return {}, [t, t], [], []

    plan = quality.time_budget(frame, ["base", "test"], 100, 1000, 60, 2, (0, 20))
    assert plan["initial"]["rays"] == [100, 100, 25]
    assert plan["refined"]["rays"] == [100, 240]
    assert plan["candidate_rays"] == 240
    assert len(calls) == len(set(calls)) == 25
    assert sorted(s for w, s in calls if w == "test") == list(range(60, 90, 2))
    assert plan["refined"]["clip_ms"] == [[200] * 4, [200] * 4]


@pytest.mark.parametrize("rays,reference,expected", [(1, 16, 4), (100, 301, 300), (100, 4096, 400)])
def test_time_budget_bounds_a_flat_curve(rays, reference, expected):
    def frame(worker, *args, **kwargs):
        return {}, [100 if worker == "base" else 2], [], []

    plan = quality.time_budget(frame, ["base", "test"], rays, reference, 60, 1, (0, 0))
    assert plan["candidate_rays"] == expected


def test_time_matched_ears_replays_the_actual_budget_and_scores_separate_seeds(tmp_path):
    out = tmp_path / "compare.json"
    args = quality.parse_args(
        [
            str(Path(_lpt2d.__file__).parent),
            "--out",
            str(out),
            "--sampling",
            "ears",
            "--baseline-sampling",
            "weighted",
            "--width",
            "54",
            "--height",
            "96",
            "--seeds",
            "2",
            "--shot",
            "crossing",
            "--first-seed",
            "17",
            "--match-time",
            "8192",
            "--reference-rays",
            "65536",
        ]
    )
    quality.compare(args)
    data = json.loads(out.read_bytes())
    assert (data["width"], data["height"]) == (54, 96)
    result = data["results"]["crossing"]
    (trial,) = result["trials"]
    base, candidate = trial["runs"]
    n = result["timing"]["candidate_rays"]
    assert trial["rays"] == 8192
    assert trial["candidate_rays"] == n
    assert result["timing"]["initial"]["first_seed"] > 18
    assert base["traced_rays"] == [[8192], [8192]]
    assert candidate["traced_rays"] == [[n], [n]]
    assert candidate["rays_per_frame"] == n + result["plans"][1]["pilot_rays"]
    assert candidate["median_ms"] == pytest.approx(
        np.mean(candidate["frame_ms"]) + result["plans"][1]["pilot_ms"]
    )
    binary = Path(_lpt2d.__file__)
    row = next(quality.cases("core", ["crossing"])).rows[0]
    with bench_round.renderers([binary], (54, 96), methods=["ears"]) as workers:
        bench_round.response(workers[0], row, 8192, plan={"rays": 1024})
        images, _, replay, _ = quality.render(workers[0], [row], n, 18, False)
        assert images["hdr"].shape == (1, 96, 54, 3)
        assert candidate["last_seed_hashes"] == replay


@pytest.mark.parametrize(
    "extra",
    [
        ["0"],
        ["1", "--rays", "2"],
        ["1", "--authored"],
        ["1", "--screen", "0.5"],
        ["1", "--rgb-noise", "2"],
        ["100", "--reference-rays", "100"],
        ["100", "--first-seed", str(quality.REFERENCE_START - 10)],
    ],
)
def test_time_budget_rejects_conflicting_budgets_and_overlapping_seeds(tmp_path, extra):
    with pytest.raises(SystemExit):
        quality.parse_args(["build", "--match-time", *extra, "--out", str(tmp_path / "r.json")])


@pytest.mark.parametrize("vary", [False, True])
def test_planned_sampling_pays_for_calibration_and_cold_start_on_each_clip(tmp_path, vary):
    rows = adjacent()["tesserae"].rows
    binary = Path(_lpt2d.__file__)
    args = quality.parse_args(
        [
            "build",
            "--out",
            str(tmp_path / "r.json"),
            "--width",
            "96",
            "--seeds",
            "2",
            "--group",
            "adjacent",
            "--sampling",
            "planned",
            "--pilot-rays",
            "1024",
            "--rays",
            "16384",
            "--reference-rays",
            "65536",
            *(["--vary-seeds"] if vary else []),
        ]
    )
    with bench_round.renderers(
        [binary, binary], (96, 54), methods=["standard", "planned"]
    ) as workers:
        report = quality.measure(rows, workers, args, reference_worker=workers[0])
    plan = report["plans"][1]
    assert plan["input"] == rows[0]["sha256"]
    assert plan["pilot_rays"] == 8192
    before, after = report["trials"][0]["runs"]
    assert before["rays_per_frame"] == 16_384
    expected = [16_384] * 3 if vary else [16_384, 0, 0]
    assert after["traced_rays"] == [expected] * 2
    assert after["rays_per_frame"] == (sum(expected) + plan["pilot_rays"]) / 3
    assert after["median_ms"] == pytest.approx((np.mean(after["frame_ms"]) + plan["pilot_ms"] / 3))


@pytest.mark.parametrize("sampling", ["standard", "planned", "ears", "ears-roulette"])
def test_noise_forecast_is_measured_and_charged_at_its_own_budget(tmp_path, sampling):
    row = next(r for r in bench_round.shots() if r["name"] == "bowl")
    binary = Path(_lpt2d.__file__)
    args = quality.parse_args(
        [
            "build",
            "--width",
            "96",
            "--rgb-noise",
            "100",
            "--sampling",
            sampling,
            "--rays",
            "131072",
            "--reference-rays",
            "262144",
            "--seeds",
            "2",
            "--out",
            str(tmp_path / "r.json"),
        ]
    )
    with bench_round.renderers(
        [binary, binary], (96, 54), methods=["standard", sampling]
    ) as workers:
        report = quality.measure([row], workers, args, reference_worker=workers[0])
    forecast = report["estimate"]
    plan = report["plans"][1]
    if sampling in bench_round.EARS_METHODS:
        assert plan["pilot_rays"] == 1024
        assert plan["decisions"] > 0
        if sampling == "ears-roulette":
            assert plan["splits"] == 0
    assert forecast["input"] == row["sha256"]
    assert forecast["rays"] == 65536
    assert forecast["predicted_noise"] == forecast["pilot_noise"]
    assert forecast["pilot_rays"] == 131072
    assert [t["rays"] for t in report["trials"]] == [65536, 131072]
    for trial in report["trials"]:
        before, after = trial["runs"]
        probes = [plan] if plan else []
        if trial["rays"] == forecast["rays"]:
            probes.append(forecast)
        assert before["rays_per_frame"] == trial["rays"]
        assert after["rays_per_frame"] == trial["rays"] + sum(p["pilot_rays"] for p in probes)
        assert after["median_ms"] == pytest.approx(
            np.mean(after["frame_ms"]) + sum(p["pilot_ms"] for p in probes)
        )
