"""The denoiser: that the engine computes what it is said to, keeps the light, and saves the rays it is there to save."""

import locale

import numpy as np
import pytest
from _denoise import denoised
from _render import ROOT, make_shot, pixels, scene_shot, shown

import _lpt2d
from anim import (
    Camera2D,
    Circle,
    LightSpectrum,
    PointLight,
    ProjectorLight,
    Shot,
    glass,
    plan_ears,
    plan_sampling,
)


def frame(shot: Shot, *, denoise=True, rays=None, seed=0, exposure=None):
    """The light as traced, and denoised, with what the denoiser read besides."""
    shot.trace.denoise = denoise
    shot.trace.rays = rays or shot.trace.rays
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height)
    try:
        session.render_shot(shot.to_cpp(), seed)
        raw = np.array(session.read_light(), float)
        if not denoise:
            return raw
        at = shot.look.exposure if exposure is None else exposure
        bodies, a_ray = session.denoiser_input()
        return raw, np.array(session.read_light(at), float), np.array(bodies), a_ray
    finally:
        session.close()


def scene(name: str, width: int, height: int) -> Shot:
    shot = Shot.load(ROOT / "scenes" / f"{name}.json")
    shot.canvas.width, shot.canvas.height = width, height
    return shot


@pytest.mark.parametrize("name, size", [("prism", (330, 190)), ("three_spheres", (128, 203))])
def test_the_engine_computes_the_formula(name, size):
    shot = scene(name, *size)
    raw, made, bodies, a_ray = frame(shot, rays=30_000)
    wanted = denoised(raw, bodies, a_ray, shot.look.exposure)
    assert len(np.unique(bodies)) > 1
    gain = 2.0**shot.look.exposure
    off = np.abs(made - wanted) * gain
    # Half floats are kept between the programs: a share of 2^-11 each time.
    assert off.mean() < 0.002 * np.abs(wanted).mean() * gain + 1e-5
    assert (off < 0.01 * (np.abs(wanted).max(2, keepdims=True) * gain + 0.02)).mean() > 0.999
    assert np.abs(made - raw).mean() * gain > 20 * off.mean()  # it does something


@pytest.mark.parametrize("name", ["prism", "three_spheres", "diamond"])
def test_it_is_worth_many_rays_and_keeps_the_light(name):
    shot = scene(name, 480, 270)
    shot.trace.seed_mode = "decorrelated"
    one, other = (
        shown(frame(shot, denoise=False, rays=250_000, seed=s), shot.look) for s in (1, 2)
    )

    def error(light: np.ndarray) -> float:
        seen = shown(light, shot.look)
        return float(((seen - one) * (seen - other)).mean())  # the references' noise drops out

    raw, made, _, _ = frame(shot, rays=60_000, seed=3)
    more = frame(shot, denoise=False, rays=240_000, seed=4)
    assert error(made) < error(more) < error(raw)
    assert made.sum() == pytest.approx(raw.sum(), rel=0.01)


def test_flat_light_stays_flat():
    shot = make_shot(rays=40_000, size=(192, 192))
    shot.scene.sky.intensity = 0.5
    raw, made, bodies, _ = frame(shot)
    assert not bodies.any()
    assert made.mean() == pytest.approx(raw.mean(), rel=0.003)
    assert made.std(axis=(0, 1)).max() < raw.std(axis=(0, 1)).max() / 5


def test_bodies_are_told_apart_where_they_overlap_too():
    shot = make_shot(
        [
            Circle(id="a", center=[-0.2, 0.0], radius=0.4, material_id="glass"),
            Circle(id="b", center=[0.2, 0.0], radius=0.4, material_id="glass"),
        ],
        [PointLight(id="lamp", position=[0.0, 0.8])],
        {"glass": glass(1.3)},
        rays=1000,
        size=(200, 200),
    )
    _, _, bodies, _ = frame(shot)
    a, both, b, none = (bodies[100, x] for x in (50, 100, 150, 5))
    assert none == 0 and len({a, b, both, none}) == 4 and both == (a + b) % 2048


def test_every_body_has_a_number_of_its_own_where_it_is_seen():
    places = [(x, y) for x in np.arange(-0.95, 0.0, 0.1) for y in np.arange(0.05, 1.0, 0.1)]
    shot = make_shot(
        [
            Circle(id=f"{i}", center=[float(x), float(y)], radius=0.04, material_id="glass")
            for i, (x, y) in enumerate(places)
        ],
        [PointLight(id="lamp", position=[0.0, 0.0])],
        {"glass": glass(1.3)},
        rays=1,
        size=(100, 100),
    )
    _, _, bodies, _ = frame(shot)
    assert (bodies == bodies.round()).all()  # the same all over a body
    assert len(np.unique(bodies[:50, :50])) == len(places) + 1  # and none between them
    assert not bodies[50:].any() and not bodies[:, 50:].any()


def test_it_depends_on_what_is_shown_and_not_on_how_it_is_shared_out():
    """A lamp four times as strong at two stops less is the same picture."""
    shot = scene("prism", 320, 180)
    _, one, _, _ = frame(shot, rays=30_000)
    exposure = shot.look.exposure
    shot.trace.intensity *= 4
    shot.look.exposure = exposure - 2
    _, other, _, _ = frame(shot, rays=30_000)
    off = np.abs(other / 4 - one).max(2)
    assert (off < 0.01 * (one.max(2) + 0.02 * 2.0**-exposure)).mean() > 0.999


def pictures(shot: Shot) -> list[np.ndarray]:
    """Plain, and denoised."""
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height)
    try:
        made = []
        for shot.trace.denoise in (False, True):
            made.append(pixels(session.render_shot(shot.to_cpp())).astype(int))
        return made
    finally:
        session.close()


def test_light_of_one_wavelength_keeps_its_colour_far_beyond_white():
    """It has a negative part. Cut off by itself, the rest turned black."""
    laser = ProjectorLight(
        id="beam",
        position=[-0.9, 0.0],
        direction=[1.0, 0.0],
        source_radius=0.0,
        spread=0.0,
        spectrum=LightSpectrum.lamp("blue laser"),
    )
    plain, made = pictures(make_shot([], [laser], rays=100, size=(64, 64), exposure=12.0))
    beam = plain.max(2) > 250
    assert beam.sum() > 50
    assert np.abs(made - plain)[beam].max() <= 3


@pytest.mark.parametrize("exposure", [500.0, 127.0, -127.0, -500.0])
def test_any_exposure_shows_what_it_does_without(exposure):
    lamp = PointLight(id="lamp", position=[0.0, 0.0])
    shot = make_shot([], [lamp], rays=20_000, size=(16, 16), exposure=exposure)
    plain, made = pictures(shot)  # with a ray in every pixel
    assert (plain == (255 if exposure > 0 else 0)).all()
    assert (made == plain).all()
    _, light, _, _ = frame(shot)
    assert np.isfinite(light).all()


@pytest.mark.parametrize("exposure", [float("nan"), float("inf"), float("-inf")])
def test_an_exposure_that_means_nothing_is_refused(exposure):
    shot = make_shot([], [PointLight(id="lamp", position=[0.0, 0.0])], rays=1, size=(16, 16))
    with pytest.raises(ValueError, match="exposure must be finite"):
        frame(shot, exposure=exposure)


def test_it_works_where_a_comma_is_the_decimal_sign():
    before = locale.setlocale(locale.LC_NUMERIC)
    shot = make_shot([], [PointLight(id="lamp", position=[0.0, 0.0])], rays=1, size=(16, 16))
    try:
        for name in ("fr_FR.UTF-8", "de_DE.UTF-8", "es_ES.UTF-8", "pt_BR.UTF-8", "ru_RU.UTF-8"):
            try:
                locale.setlocale(locale.LC_NUMERIC, name)
                break
            except locale.Error:
                pass
        else:
            pytest.skip("no such locale is installed")
        assert locale.localeconv()["decimal_point"] == ","
        frame(shot)
    finally:
        locale.setlocale(locale.LC_NUMERIC, before)


def test_an_animation_denoises_again_for_another_exposure():
    shot = scene("prism", 160, 90)
    shot.trace.rays, shot.trace.denoise = 20_000, True
    kept, fresh = (_lpt2d.RenderSession(160, 90) for _ in range(2))
    try:
        for exposure in (shot.look.exposure, shot.look.exposure + 2):
            shot.look.exposure = exposure
            one = kept.render_animation_frame(shot.to_cpp(), 0)
            assert one.pixels == fresh.render_shot(shot.to_cpp()).pixels
        shot.trace.denoise = False
        plain = kept.render_animation_frame(shot.to_cpp(), 0)
        assert plain.pixels == fresh.render_shot(shot.to_cpp()).pixels != one.pixels
    finally:
        kept.close()
        fresh.close()


def test_a_session_shows_nothing_of_the_frame_before():
    """Another view, lamp, size or setting: each frame as from a new session."""
    shot = scene("prism", 160, 90)
    shot.trace.rays, shot.trace.denoise = 20_000, True
    kept = _lpt2d.RenderSession(160, 90)

    def check():
        size = shot.canvas.width, shot.canvas.height
        fresh = _lpt2d.RenderSession(*size)
        try:
            one = kept.render_animation_frame(shot.to_cpp(), 0).pixels
            assert one == fresh.render_shot(shot.to_cpp()).pixels
            return one
        finally:
            fresh.close()

    try:
        seen = [check()]
        shot.camera = Camera2D(bounds=[-1.4, -0.9, 1.8, 0.9])
        seen.append(check())
        shot.scene.lights[0].intensity *= 0.5
        seen.append(check())
        shot.trace.denoise = False
        seen.append(check())
        shot.trace.denoise = True
        check()
        assert all(a != b for a, b in zip(seen, seen[1:], strict=False))
        kept.resize(202, 90)
        shot.canvas.width = 202
        check()
    finally:
        kept.close()


@pytest.mark.parametrize("dark", [dict(rays=0), dict(intensity=0.0)])
def test_without_light_there_is_nothing_to_denoise(dark):
    """What is filled is shown all the same."""
    shot = scene("three_spheres", 96, 64)
    for material in shot.scene.materials.values():
        material.fill = 0.3
    shot.trace.rays = 1000
    for name, value in dark.items():
        setattr(shot.trace, name, value)
    session = _lpt2d.RenderSession(96, 64)
    try:
        pictures = []
        for shot.trace.denoise in (False, True):
            pictures.append(session.render_shot(shot.to_cpp()).pixels)
        assert pictures[0] == pictures[1] and any(pictures[0])
        assert not np.array(session.read_light(0.0)).any()
    finally:
        session.close()


def test_what_a_body_ends_is_kept():
    """Light that steps at the edge of a body stays a step, where a blur as wide leaves a quarter of it."""
    across, up = 0.2, 0.3  # seen in its place: in the middle it could be upside down
    shot = make_shot(
        [Circle(id="disc", center=[across, up], radius=0.5, material_id="grey")],
        [],
        {"grey": glass(1.5, absorption=0.35)},
        rays=4000,
        size=(192, 192),
    )
    shot.scene.sky.intensity = 0.5
    raw, made, _, _ = frame(shot)
    y, x = np.mgrid[:192, :192]
    radius = np.hypot((x - 95.5) / 96 - across, (95.5 - y) / 96 - up)
    inside, outside = (radius > 0.44) & (radius < 0.48), (radius > 0.52) & (radius < 0.56)
    step = [v[outside].mean() - v[inside].mean() for v in (raw, made)]
    assert step[0] > 0
    assert 0.5 * step[0] < step[1] < 1.2 * step[0]
    assert made[inside].std() < raw[inside].std() / 3


def test_without_it_nothing_is_read():
    shot = make_shot([], [PointLight(id="lamp", position=[0.0, 0.0])], rays=1000, size=(64, 64))
    session = _lpt2d.RenderSession(64, 64)
    try:
        session.render_shot(shot.to_cpp())
        with pytest.raises(ValueError, match="not traced to be denoised"):
            session.read_light(0.0)
        with pytest.raises(ValueError, match="not traced to be denoised"):
            session.denoiser_input()
    finally:
        session.close()


def test_a_new_shot_has_it_and_a_file_that_does_not_say_has_not(tmp_path):
    assert Shot().trace.denoise and _lpt2d.Shot().trace.denoise
    shot = make_shot([], [PointLight(id="lamp", position=[0.0, 0.0])])
    path = tmp_path / "shot.json"
    shot.save(path)
    assert "denoise" not in path.read_text() and not Shot.load(path).trace.denoise
    shot.trace.denoise = True
    shot.save(path)
    assert Shot.load(path).trace.denoise


@pytest.mark.parametrize("kind", ["standard", "weighted", "ears", "lamps"])
def test_a_frame_that_reuses_light_is_denoised_anew(kind):
    """Dimmed, denoised or not, seen from elsewhere: each frame of a film is the one rendered alone."""

    def shot(**trace):
        return scene_shot(
            "three_spheres", lambda doc: doc["trace"].update(trace), 60_000, (160, 90)
        )

    first, dimmed, plain = (
        shot(denoise=True),
        shot(denoise=True, intensity=0.5),
        shot(intensity=0.5),
    )
    moved = shot(denoise=True)
    moved.camera = _lpt2d.Camera2D(center=[0.1, 0.0], width=2.0)
    plans = {"ears": plan_ears, "lamps": plan_sampling}
    sampling = plans[kind](first) if kind in plans else kind
    film = _lpt2d.RenderSession(160, 90, sampling=sampling)
    seen = []
    try:
        for now in (first, dimmed, plain, dimmed, moved, first):
            alone = _lpt2d.RenderSession(160, 90, sampling=sampling)
            try:
                seen.append(pixels(film.render_animation_frame(now, 0)))
                assert np.array_equal(seen[-1], pixels(alone.render_shot(now)))
            finally:
                alone.close()
    finally:
        film.close()
    assert not np.array_equal(seen[1], seen[2])
