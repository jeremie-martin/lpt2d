# Ideas

What is known to be missing or improvable, with what was measured. Not a
roadmap. An entry that has no number or no concrete gap behind it does not
belong here; one that is done or disproved is deleted.

## Renderer

- **Depositing segments in the order of where they land.** A deposit costs
  what its cache miss does, so segments that land together should be written
  together. Two things stand in for that today: rays are traced in the order
  of their direction (`ray_of` in `trace.comp`), and deposits are written a
  band of rows at a time, every band a pass over all the segments
  (`docs/LINE_SPACE.md`, Cost). What each leaves on the table, measured at
  1080p on the Iris Xe:
  - a narrow beam pays for passes over bands it has nothing in: `fiber` is
    10 % slower with bands than without;
  - a light with an extent spreads its rays by where they start, which the
    order by direction does not follow: a bare segment light 1.6 long costs
    2.31 ns a deposit against 2.00 ns for a point. With glass in the scene the
    difference is within the noise, since a ray's order is lost at its first
    bounces anyway.

  Binning the segments of a batch by band (a counting sort on the GPU) would
  remove both. It is worth at most 10 to 15 % of the deposit stage on the
  scenes above and nothing on the others, against a pass to count and a pass
  to move 30 million segments. Not tried; probably not worth it.
- **Sub-pixel line position.** Line space is limited by where in a pixel a
  line falls. Doubling the column resolution was measured to halve the error
  at four times the memory. Untried: carrying each slot's mean sub-pixel
  offset and spread.
- **A point two outlines share.** A ray that meets such a point is turned by
  the outline it met as if the other were not there (`trace.comp`, "Media").
  `tools/stress.py` leaves these turns unjudged.

## Optics

- **Graded index.** Every medium has one index; a ray is straight inside it.
  Mirages, fibres that guide by a gradient and lenses of that kind cannot be
  made.
- **Waves.** There is no interference or diffraction: two slits make two
  beams.
- **A sky is the same from every side.** One brighter towards a side, as a
  sky is towards the sun or a room towards its window, cannot be made: it
  would be a function of the direction.
- **Light is scattered at surfaces only.** A body that scatters within
  (wax, milk, fog) is approached by frosted glass, which scatters where light
  goes in and out and not between.

## Authoring

- **Motion exists only in Python.** The GUI shows one frame and has no
  timeline.
- **Exposure is a number.** There is no "expose for this region".
- **Every frame traces every light again.** Light adds
  (`test_lights_add_up`), so where only the lamps' intensities or colours
  change from frame to frame, each lamp could be traced once and the frames
  be sums of those images. A frame of the pieces in `examples/python/` costs
  about a second at 720p; a sum of images costs milliseconds.
- **`scripts/`** (untracked) predate versions 14 to 16 of the format and the
  current Python API.
- **Type checking is not clean.** `pyright` reports about 60 errors, nearly
  all in tests that pass a wrong type on purpose or read a field of one shape
  kind from a union of them.
- **No CI.**
