# Ideas And To-Dos

This file is the single parking lot for unscheduled follow-up work.

It is not a roadmap and it is not a promise. It exists so future ideas stay in
one place instead of spreading across multiple planning docs.

## Near-Term Cleanup

- Keep trimming broad mixed-role modules when the result removes code and
  reduces coupling rather than just redistributing it.
- Continue include and dead-code cleanup after the recent structural changes.

## Physics And Renderer

- Line-space accumulation (`docs/LINE_SPACE.md`) is limited by sub-pixel line
  position. Doubling the column resolution was measured to halve the error at
  four times the memory. Untried: carrying each slot's mean sub-pixel offset
  and spread.
- Deposits are written a band of rows at a time because the GPU reaches only
  a few hundred megabytes of slots at once (`docs/LINE_SPACE.md`, Cost). Each
  band is a pass over all the segments; sorting segments by band first would
  spare a narrow beam the passes it has nothing in.
- Rays are ordered by the coordinate their direction comes from. A light with
  an extent (a segment light, a shape that shines, a beam with a radius) also
  spreads its rays by where they start, which the order does not follow.

## Expressiveness

- Only add new lights, materials, or higher-level optical systems when they
  unlock reusable scene families rather than one-off novelty.

## Workflow

- Improve animation-level fluency between GUI inspection and Python authoring.
- Grow the GUI toward better animation-aware preview and inspection only when
  that work clearly strengthens the authoring loop.

## Ongoing Discipline

- Keep the canonical example pack small and use it as a pressure test for new
  API and workflow ideas.
