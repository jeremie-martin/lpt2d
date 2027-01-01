"""Independent checks for measured allocations and exact reuse of traced light."""

from contextlib import closing
from math import isqrt

import numpy as np
import pytest
from _render import exact_light, light, make_shot, paths

import anim
from _lpt2d import RenderSession
from anim import (
    Camera2D,
    Canvas,
    Circle,
    Group,
    LightSpectrum,
    PointLight,
    SegmentLight,
    Transform2D,
    glass,
    plan_sampling,
)


def pair():
    return make_shot(
        [Circle("lens", radius=0.25)],
        [
            PointLight(position=(-0.6, 0), intensity=1.5),
            SegmentLight(a=(0.6, -0.5), b=(0.6, 0.5), intensity=0.75),
        ],
        {"lens": glass(dispersion=0.02, absorption=0.2)},
        rays=40_003,
        size=(128, 96),
        glow=0.1,
    )


def test_plan_only_transfers_a_fixed_allocation_between_sessions():
    shot = pair()
    shot.camera = Camera2D(width=2.0)
    shot.scene.lights.append(PointLight(intensity=0.125))
    shot.scene.groups = [
        Group(
            transform=Transform2D(translate=(0, 0.7)),
            lights=[PointLight(intensity=2)],
        )
    ]
    plan = plan_sampling(shot, rays=4096, max_lamps=2)
    assert plan.lamps == [0, 3]
    assert plan.pilot_rays == 2 * 3 * 4096
    assert len(plan.shares) == 3 and min(plan.shares) > 0
    assert sum(plan.shares) == pytest.approx(1)
    # Lists returned to Python are detached.
    plan.shares.clear()
    fresh = plan_sampling(shot.to_cpp(), rays=4096, max_lamps=2)
    assert fresh.shares == plan.shares
    frame = anim.render_frame(lambda _: shot.scene, 1.0, settings=shot, sampling=plan)
    with closing(RenderSession(128, 96, sampling=fresh)) as session:
        assert session.render_shot(shot.to_cpp()).pixels == frame.pixels


def test_allocation_probes_can_be_replayed_without_sampling_a_timeline_frame():
    # Both beams miss the picture. A small mirror picks out the first
    # lamp's only ray on one frame and reflects it up into view.
    lamps = [
        anim.ProjectorLight(position=(-1.1, y), source_radius=0.2, spread=0) for y in (-1.0, 2.0)
    ]
    shot = make_shot(lights=lamps, size=(64, 36), bounces=2)
    shot.camera = Camera2D(bounds=[-1, -0.5625, 1, 0.5625])
    shot.trace.seed_mode = "decorrelated"
    empty = shot.to_cpp()
    plan = plan_sampling(empty, rays=1)
    assert plan.shares == [0.5, 0.5, 0.0]
    with closing(RenderSession(64, 36, sampling=plan)) as session:
        positions = {
            frame: float(session.trace_paths(empty, 2, frame)[:, 1].min())
            for frame in (-4, -3, 527_790_387)
        }
        shot.scene.materials["m"] = anim.mirror()
        for frame, y in positions.items():
            d = 0.0001
            shot.scene.shapes = [anim.Segment("m", a=(-d, y - d), b=(d, y + d))]
            assert len(session.trace_paths(shot.to_cpp(), 2, frame)) == 3
            shares = plan_sampling(shot, rays=1).shares
            if frame < 0:
                # Only one source shows noise. The other keeps its minimum share.
                assert shares[0] == pytest.approx(1 / (1 + 0.05 * 0.5))
            else:
                # This frame formerly selected the first probe's exact scramble.
                assert shares == plan.shares


def test_plan_selects_by_placed_power_and_breaks_ties_in_scene_order():
    shot = make_shot(lights=[PointLight(intensity=f) for f in (0, 1, 1)], size=(64, 36))
    # Power per unit length is lower, but the placed lamp emits 1.5 units.
    sign = anim.neon([(-0.5, 0), (0.5, 0)], intensity=0.75)
    shot.scene.groups = [Group(transform=Transform2D(scale=(2, 1)), lights=[sign])]
    plan = plan_sampling(shot, rays=256, max_lamps=2)
    assert plan.lamps == [1, 3]
    assert len(plan.shares) == 3 and min(plan.shares) > 0


def test_large_plans_bound_the_probe_resolution_and_keep_every_source():
    lights = [PointLight(position=(i % 8 / 8, i // 8 / 8)) for i in range(64)]
    shot = make_shot(lights=lights, size=(512, 512), bounces=1)
    plan = plan_sampling(shot, rays=256, max_lamps=2**31 - 1)
    assert len(plan.lamps) == len(lights)
    assert plan.pilot_rays == 2 * len(lights) * 256
    assert min(plan.shares[:-1]) > 0
    side = isqrt((64 << 20) // 8 // (len(lights) + 1))
    shot.canvas = Canvas(side, side)
    assert plan.shares == plan_sampling(shot, rays=256, max_lamps=len(lights)).shares


def test_path_counts_change_but_the_integrated_emission_of_each_source_is_exact():
    # A lamp in a transformed group and another outside it. Change their
    # powers after planning to make the sampling fractions deliberately poor.
    shot = make_shot(
        lights=[PointLight(position=(-0.6, 0))],
        groups=[
            Group(transform=Transform2D(translate=(0.6, 0)), lights=[PointLight()]),
        ],
        rays=30_011,
    )
    plan = plan_sampling(shot, rays=4096)
    shot.scene.lights[0].intensity = 9
    pieces = paths(shot, shot.trace.rays, sampling=plan)
    assert len(pieces) == shot.trace.rays
    left = pieces[:, 0] < 0
    assert left.mean() == pytest.approx(plan.shares[0], abs=2 / len(pieces))
    # Measure the full spectrum once in the renderer's wavelength basis.
    single = make_shot(lights=[PointLight()])
    white = paths(single, 1)[0, 4:10]
    for selection, fraction in [(left, 0.9), (~left, 0.1)]:
        flux = pieces[selection, 4:10].sum(axis=0) / len(pieces)
        assert flux == pytest.approx(fraction * white, rel=1e-6)


def test_path_identifiers_and_byte_limit_span_every_layer():
    shot = make_shot(
        lights=[PointLight(position=(-0.5, 0)), PointLight(position=(0.5, 0))], size=(128, 96)
    ).to_cpp()
    shot.trace.depth = 1
    shot.trace.seed_mode = "decorrelated"
    plan = plan_sampling(shot, rays=4096)
    rays = 262_144
    with closing(RenderSession(128, 96, sampling=plan)) as session:
        # Both layers fit individually. Their combined output is a byte over.
        with pytest.raises(ValueError, match="max_bytes"):
            session.trace_paths(shot, rays, 57, max_bytes=48 * rays - 1)
        paths = session.trace_paths(shot, rays, 57, max_bytes=48 * rays)
    assert paths.nbytes == 48 * rays
    np.testing.assert_array_equal(np.sort(paths[:, 11]) * 2**24, np.arange(rays))


def test_combined_light_matches_the_exact_integral_of_its_own_paths():
    shot = pair()
    plan = plan_sampling(shot, rays=4096)
    shot.scene.lights[0].intensity *= 3
    shot.trace.intensity = 0.25
    drawn = light(shot, sampling=plan)
    exact = exact_light(shot, sampling=plan)
    assert drawn.sum() == pytest.approx(exact.sum(), rel=0.004)
    inner = np.s_[8:-8, 8:-8]
    assert drawn[inner].sum() == pytest.approx(exact[inner].sum(), rel=0.002)


@pytest.mark.parametrize("planned", [False, True])
def test_drawing_and_inspecting_paths_across_changes_of_glass(planned):
    plain = pair().to_cpp()
    tinted = pair().to_cpp()
    tinted.scene.materials["lens"] = glass(absorption=1.5, color=(1.0, 0.1, 0.01))
    sampling = plan_sampling(tinted, rays=4096) if planned else "weighted"

    def inspect(session):
        pieces = session.trace_paths(tinted, 4096)
        assert pieces.shape[1] == 12
        # A single exponential per record, with several records for a
        # path through tinted glass, even when drawn as one packet.
        fades = pieces[pieces[:, 7:10].sum(axis=1) < pieces[:, 4:7].sum(axis=1)]
        assert len(np.unique(fades[:, :4], axis=0)) < len(fades)
        return pieces[np.lexsort(pieces.T)]

    with closing(RenderSession(128, 96, sampling=sampling)) as session:
        original = inspect(session)
        for shot in [plain, tinted, plain, tinted]:
            expected = light(shot, sampling=sampling)
            session.render_animation_frame(shot, 0)
            np.testing.assert_array_equal(session.read_light(), expected)
        np.testing.assert_array_equal(inspect(session), original)
        session.render_shot(tinted)
        np.testing.assert_array_equal(session.read_light(), expected)


def test_animation_reuses_only_unchanged_sources_and_matches_random_access():
    shot = pair().to_cpp()
    plan = plan_sampling(shot, rays=2048)
    with (
        closing(RenderSession(128, 96, sampling=plan)) as live,
        closing(RenderSession(128, 96, sampling=plan)) as still,
    ):

        def check(frame):
            image = live.render_animation_frame(shot, frame)
            other = still.render_shot(shot, frame)
            assert image.total_rays == other.traced_rays == shot.trace.rays
            assert image.pixels == other.pixels
            np.testing.assert_array_equal(live.read_light(), still.read_light())
            return image.traced_rays

        assert check(1) == shot.trace.rays
        original = live.read_light()
        for lamp in shot.scene.lights:
            lamp.intensity *= 2
        assert check(2) == 0
        np.testing.assert_array_equal(live.read_light(), 2 * original)
        shot.trace.intensity *= 0.5
        assert check(3) == 0
        np.testing.assert_array_equal(live.read_light(), original)
        shot.look.glow = 0.6
        assert check(4) == 0
        lamp = shot.scene.lights[0]
        assert isinstance(lamp, PointLight)
        lamp.position = (-0.4, 0.2)
        moved = check(5)
        assert 0 < moved < shot.trace.rays
        shot.scene.lights[1].spectrum = LightSpectrum.of_lines([(460, 0, 1), (600, 4, 1)])
        assert check(6) == shot.trace.rays - moved

        lens = shot.scene.shapes[0]
        assert isinstance(lens, Circle)
        lens.radius = 0.3
        assert check(7) == shot.trace.rays
        shot.scene.materials["lens"] = glass(ior=1.7)
        assert check(8) == shot.trace.rays
        shot.trace.batch = 8192
        assert check(9) == shot.trace.rays
        shot.trace.depth = 6
        assert check(10) == shot.trace.rays
        shot.trace.seed_mode = "decorrelated"
        assert check(11) == shot.trace.rays
        assert check(12) == shot.trace.rays
        shot.scene.lights[0].intensity *= 3
        assert check(12) == 0
        shot.camera = Camera2D()
        assert check(12) == shot.trace.rays
        # The same automatic camera now resolves to different bounds.
        lamp.position = (-1.6, 0.2)
        assert check(12) == shot.trace.rays
        shot.canvas = Canvas(160, 96)
        assert check(12) == shot.trace.rays
        live.trace_paths(shot, 23)
        assert check(12) == shot.trace.rays


def test_neon_sky_and_glowing_bodies_are_combined_before_development():
    shot = make_shot(
        [Circle("lamp", radius=0.2)],
        [anim.neon([(-0.6, -0.6), (-0.7, 0.1), (-0.5, 0.5)], smooth=True)],
        {"lamp": anim.emissive(0.7)},
        rays=15_013,
    ).to_cpp()
    shot.scene.sky.intensity = 0.1
    plan = plan_sampling(shot, rays=4096)
    assert plan.lamps == [0] and 0 < plan.shares[0] < 1
    with closing(RenderSession(160, 160, sampling=plan)) as session:
        first = session.render_animation_frame(shot, 0)
        shot.scene.lights[0].intensity *= 2
        second = session.render_animation_frame(shot, 1)
        assert second.traced_rays == 0 and second.pixels != first.pixels
        shot.scene.sky.intensity *= 2
        third = session.render_animation_frame(shot, 2)
        assert 0 < third.traced_rays < third.total_rays
        assert third.pixels == session.render_shot(shot).pixels
        session.trace_shot(shot)
        assert session.postprocess(shot.look).pixels == third.pixels


def test_moving_a_group_of_lamps_does_not_invalidate_unrelated_paths():
    shot = pair().to_cpp()
    shot.scene.groups = [Group(lights=[shot.scene.lights.pop()])]
    plan = plan_sampling(shot, rays=2048)
    with closing(RenderSession(128, 96, sampling=plan)) as session:
        session.render_animation_frame(shot, 0)
        group = shot.scene.groups[0]
        group.transform = Transform2D(translate=(-0.1, 0.1))
        moved = session.render_animation_frame(shot, 1)
        assert 0 < moved.traced_rays < moved.total_rays
        group.transform = Transform2D(scale=(0, 1))
        with pytest.raises(ValueError, match="scale"):
            session.render_animation_frame(shot, 2)
        group.transform = Transform2D(translate=(-0.1, 0.1))
        assert moved.pixels == session.render_shot(shot, 1).pixels


def test_fading_a_lamp_to_zero_keeps_the_other_lamps_sample_pattern():
    shot = pair()
    plan = plan_sampling(shot, rays=2048)
    native = shot.to_cpp()
    with (
        closing(RenderSession(128, 96, sampling=plan)) as live,
        closing(RenderSession(128, 96, sampling=plan)) as still,
    ):
        full = live.render_animation_frame(native, 0)
        lamp = native.scene.lights[1]
        original = [src.intensity for src in native.scene.lights]
        lamp.intensity = 1e-10
        assert live.render_animation_frame(native, 1).traced_rays == 0
        almost = live.read_light()
        lamp.intensity = 0
        off = live.render_animation_frame(native, 2)
        assert off.traced_rays == 0
        np.testing.assert_allclose(live.read_light(), almost, rtol=2e-6, atol=1e-8)
        independent = still.render_shot(native)
        assert independent.pixels == off.pixels
        np.testing.assert_array_equal(live.read_light(), still.read_light())
        assert independent.total_rays == shot.trace.rays
        assert independent.traced_rays == pytest.approx(shot.trace.rays * plan.shares[0], abs=2)
        native.scene.lights[0].intensity = 0
        dark = live.render_animation_frame(native, 3)
        assert dark.traced_rays == dark.total_rays == 0
        assert not np.any(live.read_light())
        for src, value in zip(native.scene.lights, original, strict=True):
            src.intensity = value
        restored = live.render_animation_frame(native, 4)
        assert restored.traced_rays == 0 and restored.pixels == full.pixels

    shot.scene.lights[1].intensity = 0
    drawn = light(shot, sampling=plan)
    exact = exact_light(shot, sampling=plan)
    assert drawn.sum() == pytest.approx(exact.sum(), rel=0.004)


def test_fallback_preserves_all_sources_if_the_plan_no_longer_applies():
    shot = pair()
    plan = plan_sampling(shot, rays=2048)

    def check():
        np.testing.assert_array_equal(light(shot, sampling=plan), light(shot, sampling="weighted"))

    shot.trace.rays = 1
    check()
    shot.trace.rays = 16384
    shot.scene.lights.pop()
    check()
    assert plan_sampling(shot).pilot_rays == 0
    shot.scene.lights.clear()
    check()
    assert plan_sampling(shot).pilot_rays == 0
    shot = pair()
    shot.scene.sky.intensity = 0.2  # the unmeasured sky may never get a zero allocation
    check()


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_work_counts_distinguish_new_rays_from_a_replayed_look(sampling):
    shot = pair().to_cpp()
    with closing(RenderSession(128, 96, sampling=sampling)) as session:
        first = session.render_animation_frame(shot, 0)
        assert first.total_rays == first.traced_rays == shot.trace.rays
        assert session.render_animation_frame(shot, 1).traced_rays == 0
        shot.look.glow = 0.5
        replay = session.postprocess(shot.look)
        assert replay.total_rays == shot.trace.rays and replay.traced_rays == 0


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_rescaling_all_lights_reuses_the_unmodified_paths(sampling):
    shot = pair().to_cpp()
    with (
        closing(RenderSession(128, 96, sampling=sampling)) as live,
        closing(RenderSession(128, 96, sampling=sampling)) as still,
    ):
        live.render_animation_frame(shot, 0)
        for lamp in shot.scene.lights:
            lamp.intensity *= 2
        shot.trace.intensity = 0.75
        same = live.render_animation_frame(shot, 1)
        assert same.traced_rays == 0
        assert same.pixels == still.render_shot(shot, 1).pixels
        np.testing.assert_array_equal(live.read_light(), still.read_light())
        # A change in the relative powers changes the ray distribution.
        shot.scene.lights[0].intensity *= 0.5
        assert live.render_animation_frame(shot, 2).traced_rays == shot.trace.rays
        shot.trace.rays += 1
        shot.trace.intensity *= 2
        assert live.render_animation_frame(shot, 3).traced_rays == shot.trace.rays


@pytest.mark.parametrize("options", [dict(rays=0), dict(rays=2**32 + 1), dict(max_lamps=0)])
def test_invalid_pilot_parameters(options):
    with pytest.raises(ValueError):
        plan_sampling(pair(), **options)


@pytest.mark.parametrize("method", ["standard", "weighted", "planned", "ears"])
def test_estimated_budget_uses_two_independent_probes_and_preserves_the_shot(method):
    shot = pair()
    shot.trace.rays = 131_072
    probe = 2048
    plans = {"planned": plan_sampling, "ears": anim.plan_ears}
    sampler = plans[method](shot, rays=probe) if method in plans else method
    native = shot.to_cpp()
    with closing(RenderSession(128, 96, sampling=sampler)) as session:
        # Measure the noise independently from the actual displayed images.
        reference = pair().to_cpp()
        reference.trace.rays = probe
        reference.trace.seed_mode = "decorrelated"
        images = [session.render_shot(reference, i) for i in (-2, -1)]
        a, b = [np.frombuffer(image.pixels, np.uint8) for image in images]
        differences = np.abs(np.subtract(a, b, dtype=np.float64))

        def predicted(n):
            scaled = differences * np.sqrt(probe / n)
            k = np.floor(scaled)
            # Linearly interpolate the two possible squared integer errors.
            return np.sqrt(np.mean(k**2 + (scaled - k) * (2 * k + 1)) / 2)

        goal = predicted(probe) * 0.6
        estimate = session.estimate_rays(native, rgb_noise=goal, pilot_rays=probe)
        assert estimate.pilot_rays == 2 * probe
        assert estimate.pilot_noise == pytest.approx(predicted(probe))
        assert probe < estimate.rays < shot.trace.rays
        assert estimate.predicted_noise == pytest.approx(predicted(estimate.rays))
        assert predicted(estimate.rays) <= 0.9 * goal < predicted(estimate.rays - 1)
        assert session.postprocess(native.look).pixels == images[-1].pixels
        assert native.trace.rays == shot.trace.rays
        assert native.trace.seed_mode == "deterministic"
        native.trace.rays = estimate.rays
        final = session.render_animation_frame(native, 0)
        assert final.traced_rays == estimate.rays
        assert final.pixels == session.render_shot(native).pixels

    again = anim.estimate_rays(shot, rgb_noise=goal, pilot_rays=probe, sampling=sampler)
    assert again.rays == estimate.rays
    assert again.predicted_noise == estimate.predicted_noise
    if method == "ears":
        automatic = anim.estimate_rays(shot, rgb_noise=goal, pilot_rays=probe, sampling="ears")
        explicit = anim.estimate_rays(
            shot, rgb_noise=goal, pilot_rays=probe, sampling=anim.plan_ears(shot)
        )
        assert automatic.rays == explicit.rays
        assert automatic.predicted_noise == explicit.predicted_noise
    assert shot.trace.rays == 131_072 and shot.trace.seed_mode == "deterministic"


def test_estimated_budget_respects_ceiling_and_reports_the_cost_of_dark_probes():
    shot = pair().to_cpp()
    with closing(RenderSession(128, 96)) as session:
        capped = session.estimate_rays(shot, rgb_noise=1e-8, pilot_rays=512)
        shot.trace.denoise = not shot.trace.denoise  # the noise is that of the rays either way
        again = session.estimate_rays(shot, rgb_noise=1e-8, pilot_rays=512)
        assert again.pilot_noise == capped.pilot_noise
        assert capped.rays == shot.trace.rays
        assert capped.predicted_noise > 1e-8
        short = session.estimate_rays(shot, rgb_noise=100)
        assert short.rays == shot.trace.rays
        assert short.pilot_rays == 2 * shot.trace.rays
        for lamp in shot.scene.lights:
            lamp.intensity = 0
        dark = session.estimate_rays(shot, rgb_noise=1, pilot_rays=512)
        assert dark.rays == 512
        assert dark.pilot_rays == 0
        assert dark.pilot_noise == dark.predicted_noise == 0


def test_invalid_noise_budget_is_rejected():
    shot = pair().to_cpp()
    with closing(RenderSession(128, 96)) as session:
        for invalid in [0, -1, np.nan, np.inf]:
            with pytest.raises(ValueError, match="rgb_noise"):
                session.estimate_rays(shot, rgb_noise=invalid)
        for rays in [0, -1, 2**32 + 1]:
            with pytest.raises(ValueError, match="pilot_rays"):
                session.estimate_rays(shot, rgb_noise=1, pilot_rays=rays)
            shot.trace.rays = rays
            with pytest.raises(ValueError, match="trace.rays"):
                session.estimate_rays(shot, rgb_noise=1)
