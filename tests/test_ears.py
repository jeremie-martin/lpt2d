"""Path continuation in the weighted tracer. Check transport separately from drawing."""

import subprocess
from contextlib import closing

import numpy as np
import pytest
from _render import CLI, exact_light, make_shot
from PIL import Image

import anim
from _lpt2d import RenderSession


def beam(y=0.0, radius=0.1):
    return anim.ProjectorLight(position=(-1.1, y), source_radius=radius, spread=0)


def reflector():
    # An eighth of the beam reaches a diffuse strip below the view. Only
    # scattered rays illuminate the image. A useful place to split.
    d = 0.25 / 8
    shot = make_shot(
        [anim.Segment("white", a=(-d, -1 - d), b=(d, -1 + d))],
        [beam(-1, 0.25)],
        {"white": anim.diffuse(0.93)},
        rays=65_536,
        size=(320, 180),
    )
    shot.camera = anim.Camera2D(bounds=[-1, -0.5625, 1, 0.5625])
    return shot


def slab():
    glass = anim.Path(
        "glass", vertices=[(-0.6, -0.4), (0.6, -0.4), (0.6, 0.4), (-0.6, 0.4)], closed=True
    )
    shot = make_shot(
        [glass],
        [beam()],
        {"glass": anim.glass(ior=2.4, absorption=1.6)},
        size=(240, 135),
        rays=131_072,
    )
    shot.camera = anim.Camera2D(bounds=[-1.2, -0.675, 1.2, 0.675])
    return shot.to_cpp()


def test_split_draws_the_prefix_once_and_samples_new_cosine_directions():
    shot = reflector().to_cpp()
    with closing(RenderSession(320, 180, sampling="weighted")) as session:
        plan = session.train_ears(shot)
        assert plan.pilot_rays == 1024
        assert plan.mode == "split"
        assert 0 < plan.splits <= plan.decisions
        paths = session.trace_paths(shot, shot.trace.rays)
        with pytest.raises(ValueError, match="max_bytes"):
            session.trace_paths(shot, shot.trace.rays, max_bytes=paths.nbytes - 1)
        staged = session.trace_paths(shot, shot.trace.rays, max_bytes=paths.nbytes)
        np.testing.assert_array_equal(np.sort(staged[:, 11]), np.sort(paths[:, 11]))

    incoming = paths[:, 0] < -1
    assert incoming.sum() == shot.trace.rays
    hits = paths[incoming & (np.abs(paths[:, 2]) < 0.1)]
    outgoing = paths[~incoming]
    assert len(outgoing) > len(hits)
    # Siblings belong to the same primary, including for path inspection.
    assert np.isin(outgoing[:, 11], hits[:, 11]).all()
    energy = outgoing[:, 4:7].sum(axis=1, dtype=float)
    assert energy.sum() / hits[:, 4:7].sum(dtype=float) == pytest.approx(0.93, abs=1e-5)

    # The tangent component is uniform on [-1, 1]. Replaying the parent's
    # random stream for siblings would also give this marginal, so check
    # that children leaving the same point take distinct directions.
    step = outgoing[:, 2:4].astype(float) - outgoing[:, :2]
    direction = step / np.linalg.norm(step, axis=1)[:, None]
    normal, tangent = (direction @ [[-1, 1], [1, 1]] / np.sqrt(2)).T
    assert np.average(normal, weights=energy) == pytest.approx(np.pi / 4, abs=0.005)
    assert np.average(tangent**2, weights=energy) == pytest.approx(1 / 3, abs=0.005)
    assert np.unique(outgoing[:, :4], axis=0).shape[0] > 0.99 * len(outgoing)


def test_roulette_preserves_reflected_and_transmitted_power_with_internal_bounces():
    shot = slab()
    with closing(RenderSession(240, 135, sampling="weighted")) as session:
        plan = session.train_ears(shot, split=False)
        assert plan.splits == 0 and plan.terminated > 0
        paths = session.trace_paths(shot, shot.trace.rays)
        session.trace_shot(shot)
        columns = session.read_light().sum(axis=(0, 2), dtype=float)

    # Normal incidence. With two more internal reflections the next
    # transmitted or reflected contribution picks up another (r*t)^2.
    r = ((2.4 - 1) / (2.4 + 1)) ** 2
    t = np.exp(-1.6 * 1.2)
    depth = shot.trace.depth
    transmitted = (1 - r) ** 2 * t * sum((r * t) ** (2 * i) for i in range((depth - 1) // 2))
    reflected = r + (1 - r) ** 2 * r * t**2 * sum(
        (r * t) ** (2 * i) for i in range((depth - 2) // 2)
    )
    energy = paths[:, 4:7].sum(axis=1, dtype=float)
    incoming = energy[paths[:, 0] < -1].sum()
    assert energy[paths[:, 2] > 0.9].sum() / incoming == pytest.approx(transmitted, abs=0.001)
    assert energy[paths[:, 2] < -0.9].sum() / incoming == pytest.approx(reflected, abs=0.001)
    # The beam first appears ten columns from the left. Compare exterior
    # strips in the image with the same power ratio, including the incident beam.
    assert columns[200:210].mean() / columns[30:40].mean() == pytest.approx(
        transmitted / (1 + reflected), abs=0.001
    )


def test_profile_counts_rendered_children_and_cli_matches_python(tmp_path):
    source, image = tmp_path / "strip.json", tmp_path / "strip.png"
    reflector().save(source)
    shot = anim.Shot.load(source).to_cpp()
    with closing(RenderSession(320, 180, profile="counts", sampling="weighted")) as session:
        session.train_ears(shot)
        paths = session.trace_paths(shot, shot.trace.rays)
        assert session.profile()["extra_paths"] == 0
        # Every hit on this strip produces one outgoing edge per child.
        hits = np.count_nonzero((paths[:, 0] < -1) & (np.abs(paths[:, 2]) < 0.1))
        extra = len(paths) - shot.trace.rays - hits
        assert extra > 0
        expected = session.render_shot(shot)
        assert session.profile()["extra_paths"] == extra
        assert expected.total_rays == shot.trace.rays

    args = [CLI, "--scene", source, "--output", image, "--sampling", "ears", "--profile", "counts"]
    result = subprocess.run(args, check=True, capture_output=True, text=True)
    assert f"{extra} extra paths" in result.stderr
    with Image.open(image) as saved:
        assert saved.tobytes() == expected.pixels


def test_training_and_path_inspection_use_the_shots_viewport():
    shot = reflector()
    plan = anim.plan_ears(shot)
    native = shot.to_cpp()
    with (
        closing(RenderSession(320, 180, sampling="weighted")) as full,
        closing(RenderSession(128, 128, sampling=plan)) as small,
    ):
        fit = full.train_ears(native)
        assert fit.splits == plan.splits > 0

        def ordered(session):
            pieces = session.trace_paths(native, 4096)
            return pieces[np.lexsort(pieces.T)]

        np.testing.assert_array_equal(ordered(small), ordered(full))
        full.render_shot(native)
        drawn = full.read_light()
        small.render_shot(native)
        np.testing.assert_array_equal(small.read_light(), drawn)
    exact = exact_light(native, sampling=plan)
    assert drawn.sum() == pytest.approx(exact.sum(), rel=0.005)


def test_moving_lights_geometry_and_reframing_match_random_access_with_one_plan():
    shot = slab()
    plan = anim.plan_ears(shot)
    with (
        closing(RenderSession(240, 135, sampling=plan)) as live,
        closing(RenderSession(240, 135, sampling=plan)) as still,
    ):

        def check(frame):
            image = live.render_animation_frame(shot, frame)
            other = still.render_shot(shot, frame)
            assert image.total_rays == shot.trace.rays
            assert image.pixels == other.pixels
            np.testing.assert_array_equal(live.read_light(), still.read_light())
            return image.traced_rays

        assert check(0) == shot.trace.rays
        lamp = shot.scene.lights[0]
        assert isinstance(lamp, anim.ProjectorLight)
        lamp.position = (-1.05, 0.1)
        lamp.direction = (1, -0.07)
        assert check(1) == shot.trace.rays
        shot.scene.shapes.append(anim.Circle("glass", center=(0.8, 0), radius=0.15))
        assert check(2) == shot.trace.rays
        shot.camera = anim.Camera2D(bounds=[-1.4, -0.8, 1.4, 0.8])
        assert check(3) == shot.trace.rays
        shot.look.exposure += 0.5
        assert check(4) == 0
        live.clear_ears()
        with pytest.raises(RuntimeError):
            live.read_light()
        plain = live.render_animation_frame(shot, 5)
        assert plain.traced_rays == shot.trace.rays
        with closing(RenderSession(240, 135, sampling="weighted")) as ordinary:
            assert plain.pixels == ordinary.render_shot(shot, 5).pixels
            np.testing.assert_array_equal(live.read_light(), ordinary.read_light())
        live.train_ears(shot)
        with pytest.raises(RuntimeError):
            live.postprocess(shot.look)
        assert live.render_animation_frame(shot, 5).traced_rays == shot.trace.rays


def test_ears_fits_once_on_zero_across_a_movie_a_subrange_and_a_still(tmp_path):
    timeline = anim.Timeline(1, 4)
    settings = reflector()
    plan = anim.plan_ears(settings)
    assert plan.splits > 0
    calls = []

    def animate(ctx):
        calls.append(ctx.frame)
        # A callback may edit a single scene, including the pilot's lamp.
        lamp = settings.scene.lights[0]
        assert isinstance(lamp, anim.ProjectorLight)
        lamp.position = (-1.1, -1 + 0.05 * ctx.frame)
        return settings.scene

    def frame(i, sampling):
        return anim.render_frame(
            animate, timeline, settings=settings, frame=i, sampling=sampling
        ).pixels

    expected = [frame(i, plan) for i in range(4)]
    assert calls == list(range(4))
    assert len(set(expected)) == 4
    for label, start, stride, indices in (
        ("all", 0.0, 1, [0, 1, 2, 3]),
        ("part", 0.5, 1, [2, 3]),
        ("reverse", 0.75, -1, [3, 2, 1, 0]),
    ):
        calls.clear()
        folder = tmp_path / label
        folder.mkdir()
        anim.render(
            animate,
            timeline,
            str(folder),
            settings=settings,
            sampling="ears",
            start=start,
            stride=stride,
        )
        assert calls == [0, *[i for i in indices if i]]
        for p, i in zip(sorted(folder.glob("*.ppm")), indices, strict=True):
            with Image.open(p) as picture:
                assert picture.tobytes() == expected[i]
    for i in (0, 3):
        calls.clear()
        assert frame(i, "ears") == expected[i]
        assert calls == ([0] if i == 0 else [0, i])


def test_an_absorber_in_the_pilot_does_not_thin_a_new_mirror():
    wall = anim.Segment("m", a=(0, -0.55), b=(0, 0.55))

    def scene(material):
        return make_shot([wall], [beam()], {"m": material}, size=(160, 90)).to_cpp()

    plan = anim.plan_ears(scene(anim.absorber()))
    assert plan.decisions > 0
    with closing(RenderSession(160, 90, sampling=plan)) as session:
        paths = session.trace_paths(scene(anim.mirror()), 8192)
    outgoing = paths[np.abs(paths[:, 0]) < 0.1]
    assert len(outgoing) == 8192
    assert (outgoing[:, 2] < 0).all()


def test_a_bad_record_estimate_loses_no_light_or_rays():
    # Train with very few visible edges. Between mirrors every ray can
    # now use 31 records. Even the 640 MB budget cannot fit all of them.
    n = 576_000
    mirrors = [anim.Segment("m", a=(x, -0.3), b=(x, 0.3)) for x in (-1.15, 1.1)]
    shot = make_shot(mirrors, [beam()], {"m": anim.mirror()}, rays=n, bounces=31, size=(128, 72))
    shot.camera = anim.Camera2D(bounds=[-1.2, -0.675, 1.2, 0.675])
    shot.trace.batch = n
    shot = shot.to_cpp()
    with closing(RenderSession(128, 72, sampling="weighted")) as session:
        # A roulette pilot of one visible edge admits the whole batch
        # under the traversal bound. The split bound would break it up.
        pilot = make_shot(lights=[anim.PointLight()], bounces=1, size=(128, 72))
        plan = session._sampling_control(pilot.to_cpp(), rate=4)
        assert plan.mode == "roulette"
        image = session.render_shot(shot)
        assert image.total_rays == n
        first = session.read_light()
        shot.trace.rays = 8192
        session.render_shot(shot)
        assert session.read_light().sum() == pytest.approx(first.sum(), rel=0.003)
        shot.trace.rays = n
        assert session.render_shot(shot).pixels == image.pixels
        np.testing.assert_array_equal(session.read_light(), first)
        # Lossless mirrors need no roulette. Force safe batches and
        # verify that neither the truncated prefix nor any retry leaked.
        session.clear_ears()
        shot.trace.batch = 8192
        assert session.render_shot(shot).pixels == image.pixels
        np.testing.assert_array_equal(session.read_light(), first)


def test_pilot_domain_is_separate_even_when_the_frame_hash_equals_the_pilot_seed():
    shot = make_shot(lights=[beam()], size=(64, 36), bounces=2).to_cpp()
    shot.camera = anim.Camera2D(bounds=[-1.2, -0.675, 1.2, 0.675])
    shot.trace.seed_mode = "decorrelated"
    # This frame hashes to the pilot seed. Catch overlaps across primary
    # indices as well as a repeat of the same primary in both streams.
    frame = 416_866_133
    with closing(RenderSession(64, 36, sampling="weighted")) as session:
        rays = 16
        positions = session.trace_paths(shot, rays, frame)[:, 1]
        shot.scene.materials["m"] = anim.mirror()
        for y in positions:
            shot.scene.shapes.append(anim.Segment("m", a=(0, y - 0.00001), b=(0, y + 0.00001)))
        assert len(session.trace_paths(shot, rays, frame)) == 2 * rays
        assert session.train_ears(shot, rays=rays).decisions == 0


def test_pilot_scrambles_and_batch_controls_preserve_production_samples():
    shot = reflector().to_cpp()
    draws = []
    with closing(RenderSession(320, 180, sampling="weighted")) as session:
        plain = session.render_shot(shot).pixels
        hdr = session.read_light()
        for seed in range(8):
            batch = session._sampling_control(shot, seed=seed, rays=101)
            assert batch.mode == "weighted"
            assert session.render_shot(shot).pixels == plain
            np.testing.assert_array_equal(session.read_light(), hdr)
            fitted = session.train_ears(shot, seed=seed, rays=101)
            assert batch.decisions == fitted.decisions
            draws.append(fitted.decisions)
        assert len(set(draws)) > 1
        assert session.train_ears(shot, seed=0, rays=101).decisions == draws[0]
        assert session._sampling_control(shot, rate=4).mode == "roulette"
        with pytest.raises(ValueError, match="rate"):
            session._sampling_control(shot, rate=0.25)


def test_staging_a_deep_pilot_keeps_all_primary_indices():
    # All paths escape in at most two edges. Extra depth changes the
    # number of rows per readback, without changing any observation.
    shot = reflector().to_cpp()
    with closing(RenderSession(320, 180, sampling="weighted")) as session:
        plans = []
        # At 6,144 the uncompressed pilot exceeds a 128 MiB storage
        # block. Each readback still takes at most 4 MiB.
        for depth in (3, 6144):
            shot.trace.depth = depth
            fit = session.train_ears(shot, rays=1031)
            shot.trace.depth = 3
            plans.append((fit.decisions, fit.splits, session.render_shot(shot).pixels))
        assert plans[0][1] > 0
        assert plans[0] == plans[1]


def test_rejected_retraining_preserves_the_installed_plan():
    shot = reflector().to_cpp()
    with closing(RenderSession(320, 180, sampling="weighted")) as session:
        plain = session.render_shot(shot).pixels
        assert session.train_ears(shot).splits
        fitted = session.render_shot(shot).pixels
        assert fitted != plain
        with pytest.raises(ValueError, match="pilot"):
            session.train_ears(shot, rays=2**31 - 1)
        assert session.render_shot(shot).pixels == fitted


def test_empty_pilot_and_unusable_arguments():
    shot = slab()
    with (
        closing(RenderSession(1, 1, sampling="standard")) as standard,
        pytest.raises(ValueError, match="weighted"),
    ):
        standard.train_ears(shot)
    with closing(RenderSession(1, 1, sampling="weighted")) as session:
        for rays in (0, -1, 2**31 - 1):
            with pytest.raises(ValueError, match="pilot"):
                session.train_ears(shot, rays=rays)
        plan = session.train_ears(make_shot().to_cpp())
        assert plan.mode == "weighted"
        assert plan.decisions == plan.splits == plan.terminated == 0
        session.render_shot(shot)
        after = session.read_light()
        session.clear_ears()
        session.render_shot(shot)
        np.testing.assert_array_equal(session.read_light(), after)
