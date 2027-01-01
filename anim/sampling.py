"""Plan a ray budget, its allocation among lights or its use along a path."""

from __future__ import annotations

from contextlib import closing

import _lpt2d

from .types import Shot

RayEstimate = _lpt2d.RayEstimate
SamplingPlan = _lpt2d.SamplingPlan
EarsPlan = _lpt2d.EarsPlan


def plan_ears(
    shot: Shot | _lpt2d.Shot, *, rays: int = 1024, split: bool = True, seed: int = 0
) -> EarsPlan:
    """Fit an experimental path continuation policy to one representative frame.

    Pass the result as ``sampling`` to render, render_frame or RenderSession.
    For a scene built in an animation callback, get the shot with
    ``anim.resolve_frame(animate, timeline, frame=0, settings=settings)``.
    The pilot traces ``rays`` independent of the production budget. At a
    surface, a weighted path can stop early or branch into several paths.
    Set ``split=False`` to allow early termination only. Vary ``seed`` (an
    unsigned 32-bit integer) to test sensitivity to the pilot scramble.
    The seed of the rendered frame is independent of this setting.
    The pilot needs one path to fit in a GPU storage block and limits
    ``rays * shot.trace.depth * 24`` to 640,000,000 bytes. It reads paths
    in batches and releases its GPU storage before fitting.

    Reuse the same plan across a sequence, including for random access.
    A plan carries sampling rates. Moving a light or a shape still traces
    the new scene. If the clip starts dark, train on a later, lit frame.
    A pilot with no useful signal leaves ordinary weighted sampling in
    place. A poor fit can increase noise or time. Check representative
    frames against ordinary weighted sampling. See docs/SEED_MODE.md.

    An existing weighted RenderSession can call ``train_ears`` to fit and
    install a plan without starting another session.
    """
    native = shot.to_cpp() if isinstance(shot, Shot) else shot
    # The pilot uses the shot's viewport but never allocates its image.
    with closing(_lpt2d.RenderSession(1, 1, sampling="weighted")) as session:
        return session.train_ears(native, rays=rays, split=split, seed=seed)


def plan_sampling(
    shot: Shot | _lpt2d.Shot, *, rays: int = 32_768, max_lamps: int = 8
) -> SamplingPlan:
    """Apportion a ray budget using a representative frame of an animation.

    Two independent probes of ``rays`` each estimate noise from each light
    layer. Up to ``max_lamps`` lamps are measured separately. The sky,
    emissive surfaces and remaining lamps form one more layer. The pilot
    uses at most 512 pixels on the long side and reduces that size for
    many lamps to keep the error rasters within 64 MiB.

    Pass the result as ``sampling`` to render, render_frame or RenderSession.
    The plan keeps the allocation fixed while the shot's ray count sets the
    total budget. Keep lamps in the same order across frames. The greatest
    saving is on a fixed set with changing lamp intensities. A moving lamp
    retraces its layer. Moving the camera or any shape requires new paths
    for the whole image.
    """
    native = shot.to_cpp() if isinstance(shot, Shot) else shot
    return _lpt2d.plan_sampling(native, rays=rays, max_lamps=max_lamps)


def estimate_rays(
    shot: Shot | _lpt2d.Shot,
    *,
    rgb_noise: float,
    pilot_rays: int = 65_536,
    sampling: str | SamplingPlan | EarsPlan = "weighted",
) -> RayEstimate:
    """Estimate the ray count for a target RMS noise in displayed RGB8 codes.

    Render two probes at the shot's size and look. The returned ``rays`` is
    capped at ``shot.trace.rays``. The shot itself is unchanged. For a clip,
    measure representative frames and use a single budget throughout.

    ``pilot_rays`` sets the rays per probe. The result reports the total
    across both probes, the noise measured for one, and the predicted
    noise at the chosen budget. The estimate leaves a 10% margin when the
    cap allows. Local noise, rare light paths and bias can escape this
    measure. See docs/SEED_MODE.md for the model and its limits.

    Use ``sampling="ears"`` to fit on this shot, or pass an EARS plan to
    evaluate a policy trained on another frame. The continuation pilot
    is additional to the two image probes.

    An existing RenderSession can call its own ``estimate_rays`` to share
    setup with the final render.
    """
    native = shot.to_cpp() if isinstance(shot, Shot) else shot
    mode = "weighted" if sampling == "ears" else sampling
    with closing(
        _lpt2d.RenderSession(native.canvas.width, native.canvas.height, sampling=mode)
    ) as session:
        if sampling == "ears":
            session.train_ears(native)
        return session.estimate_rays(native, rgb_noise=rgb_noise, pilot_rays=pilot_rays)
