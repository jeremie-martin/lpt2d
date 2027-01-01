# Documentation

This directory holds the small set of first-party docs that are meant to stay
useful over time.

## Core Docs

- [README.md](../README.md)
  Project overview, build, run, and doc entry points.
- [AUTHORED.md](AUTHORED.md)
  The authored JSON contract used by committed scenes.
- [GLOSSARY.md](GLOSSARY.md)
  Canonical terminology across the engine and authoring surfaces.
- [OUTLINES.md](OUTLINES.md)
  What shapes are traced as; paths and their sharp, rounded and smooth corners.
- [SEED_MODE.md](SEED_MODE.md)
  Shared semantics for deterministic and decorrelated rendering.
- [FILL_SEMANTICS.md](FILL_SEMANTICS.md)
  Where the fill of a shape enters the display stage, and what that means.
- [FRAME_ANALYSIS.md](FRAME_ANALYSIS.md)
  The measures of a picture and of a film: definitions, units, limits, cost.
- [LINE_SPACE.md](LINE_SPACE.md)
  Line-space accumulation, the default way traced rays become pixels: how it
  works, how exact it is, and what it costs.
- [DENOISER.md](DENOISER.md)
  The denoiser: what it reads and does, what it gains, where it fails, how to train it.
- [PICTURES.md](PICTURES.md)
  What was found when making pictures: where lines at corners come from, what a
  sky gives, the ways a body shows, exposure and the colours of a spectrum.
- [IDEAS.md](../IDEAS.md)
  Centralized unscheduled ideas and follow-up work.

## Related Docs

- [examples/README.md](../examples/README.md)
  Canonical example pack.
- [CLAUDE.md](../CLAUDE.md)
  In-tree contributor and agent guide.
- [OPTIMIZATION_LOG.md](../OPTIMIZATION_LOG.md)
  Canonical performance history and retained optimization lessons.

## Documentation Rules

- Keep it current.
- Prefer durable facts over planning prose.
- Delete superseded docs instead of letting them rot.
- Do not keep standalone resolved-bug notes, dated discussion transcripts, or
  one-off research dumps once their durable conclusions have been folded into
  the canonical docs, examples, tests, or optimization log.
- Put unscheduled future work in one place instead of spreading it across
  multiple roadmaps, prompts, or review checklists.
