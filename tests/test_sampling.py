"""Independent checks for measured allocations and exact reuse of traced light."""

from contextlib import closing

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
