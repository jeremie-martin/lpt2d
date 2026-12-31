"""Measure a fixed ray budget and how to distribute it among lights."""

from __future__ import annotations

from contextlib import closing

import _lpt2d

from .types import Shot

RayEstimate = _lpt2d.RayEstimate
SamplingPlan = _lpt2d.SamplingPlan


def plan_sampling(
    shot: Shot | _lpt2d.Shot, *, rays: int = 32_768, max_lamps: int = 8
) -> SamplingPlan:
    """Apportion a ray budget using a representative frame of an animation.

    Two independent probes of ``rays`` each estimate noise from each light
    layer. Up to ``max_lamps`` lamps are measured separately. The sky,
    emissive surfaces and remaining lamps form one more layer.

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
    sampling: str | SamplingPlan = "standard",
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

    An existing RenderSession can call its own ``estimate_rays`` to share
    setup with the final render.
    """
    native = shot.to_cpp() if isinstance(shot, Shot) else shot
    with closing(
        _lpt2d.RenderSession(native.canvas.width, native.canvas.height, sampling=sampling)
    ) as session:
        return session.estimate_rays(native, rgb_noise=rgb_noise, pilot_rays=pilot_rays)
