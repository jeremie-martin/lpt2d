# Pictures

What was found when making pictures with the renderer, each with how it was
checked. These are observations and not rules: every one of them describes
something that can be wanted as well as avoided.

## What an image shows

The light at each point of the plane: how much ray passes through it. A point
is bright because many rays cross it, whatever they are on their way to. So a
lamp shows as a glow that fades with distance, a shadow as the absence of one
lamp's rays, and a body only by what it does to the rays: nothing in the
image is a surface seen from a side.

## Lines that meet at a corner

Under a broad lamp on one side, every corner of a prism and every end of a
thin mirror is the start of straight lines along which the light changes
abruptly, and a rounded corner of glass throws a small curl of bright light.

They are the light's own and not the renderer's:

- rendered eight times closer with 120 million rays, each line stays where it
  was and stays smooth;
- the same rays drawn exactly (`exact_light` in `tests/_render.py`) show the
  same lines, and the two images agree in their mean to 0.07 %.

The cause is in the geometry. Close to a corner the scene looks the same at
every scale, so the light there depends on the direction from the corner
alone: whatever changes, changes along a line through it. Each line is the
edge of a set of rays: those the face reflects, those it lets through, those
that leave by the next face. A rounded corner of glass is a lens with a focal
length of the order of its radius, and makes the caustic a lens makes.

What takes them away, when they are not wanted, is to take away one of the
causes:

- light from every side (a `sky`): there is then no set of rays with an
  edge. A prism with rounded corners under a sky alone is a slightly brighter
  body and nothing else: the light outside it is the sky's to 0.2 %;
- a narrow beam in place of a broad lamp: there are then only the beam and
  what becomes of it (`examples/python/prism_spectrum.py`);
- a rough surface: light leaves it every way, and nothing behind it is sharp.

High Quality Zen has none of these lines because it has no smooth glass and
no sharp mirror at all: its surfaces scatter, its lamps are wide and white,
and its curves are many short lines whose normals are blended so that they
reflect as curves.

## Where the light in the shadows comes from

A scene is black where no ray goes, and a ray that leaves the scene is lost.
Three things put light into what a lamp does not reach, and they do not look
alike. The same pebbles under the same lamp, each way:

- **Nothing.** Black shadows, the lamp's glow and what it lights. Stark, and
  right for a beam in the dark.
- **Walls** (diffuse segments about the frame, `room` in the examples). The
  lamp's own light comes back from them: more of it near a lit wall, in the
  wall's colour, from the wall's side. Shadows are then filled unevenly and
  in colour, a dark wall keeps one side of the picture deep, and the whole
  holds together because all its light has one origin. This is what lights
  the five pieces in `examples/python/`.
- **A sky** (`Scene.sky`, [AUTHORED.md](AUTHORED.md)). The same amount
  everywhere, from nowhere. As a fill under a lamp it was tried first and
  looked grey and flat: it lifts every shadow alike, so nothing is deep any
  more, and a cold sky under a warm lamp adds up to grey where they mix. What
  it is good at is what nothing else does: a trace of it shows a body of clear
  glass that no lamp reaches, it leaves no line at any corner, and alone it is
  the light of an overcast day.

## Finishing a picture

After trying a change in **Look** (`3`), choose **Compare → Last Saved** in the
menu bar. Drag the divider to see what changed. Esc ends the comparison.
Hover over **sunbeam** in the preset list to try cool shadows and warm
highlights with a gentler roll-off on bright beams. Choosing the preset
replaces the entire look, including exposure.

Open **Film style** at the top of the tab. Moving down the menu previews each
style on the same light with all your adjustments. Click to keep one, or move
away to go back. Try the orange lamp in `shots/kernel_violet.json`.

- **Film** takes the orange through yellow to a white core. This is the
  original response and the default.
- **AgX** softens the orange and turns the violet light pastel.
- **ACES 2** keeps a rich violet around the lamp and a peach tint in the core.
- **PBR Neutral** keeps the orange strong, with a smaller white centre.
  This is Khronos PBR Neutral. The preset named `neutral` resets the whole
  look to its defaults, including Film.

1. Set **Exposure** by eye for the subject. **Suggest** makes a starting
   choice from the current light. A lamp entering the frame can change that
   choice a lot. For a film, pick a representative frame and keep its exposure.
   Use **Warmth** and **Tint** to cancel a cast in a patch that should be grey.
   Set **Glow** next. It spreads the excess of the exposed, balanced light.
2. If the beam is white, pull **Highlights** left while watching the colour
   inside it. This reduces bright light before the film response loses detail.
   The glow around it can stay bright. Lift **Shadows** if the faint paths have
   disappeared. **Depth** sinks the darkest tones towards black. The three
   pieces lit by their walls use 0.12. In **Film** only, **White** and
   **Softness** set where and how gradually strong colours turn white.
   They reappear with your settings when you return to Film.
3. Drag the three dots on **Brightness curve** to shape the resulting picture.
   Lower the left dot a little and raise the right one for contrast. The curve
   always rises, with black and white fixed. It cannot separate two parts of
   a beam that have already turned white.
4. Set **Saturation**. Drag from the centre of each wheel towards the colour
   you want. Try just a little blue in the shadows. The wheels also work with
   saturation at zero for a two-colour print. They leave black, white and the
   background alone.

Hold Shift to drag the curve or wheels more slowly. Double-click a slider or
wheel to reset it, or the graph to straighten the whole curve. **Reset** sets
the entire look to its defaults. The [glossary](GLOSSARY.md#display-look)
gives the units and order of the controls.

## Five ways a body shows

The same four shapes under the same lamp and sky:

- **opaque** (diffuse, mirror, absorber): black inside, since no ray is
  there. A clear silhouette, and the lit air about its bright side;
- **filled** (`fill` on any material): an even light laid over the inside. It
  lights nothing, and does not change with the lamp; it is exposed like light
  ([FILL_SEMANTICS.md](FILL_SEMANTICS.md));
- **clear glass that takes light back** (`absorption`, a `color`): seen by
  the light it keeps, and it gathers what it lets out into bright lines
  (`examples/python/jade_drop.py`);
- **frosted glass** (`roughness=1.0`, a little `absorption`): light goes in
  every way at its surface, and the body shows as a soft volume, brighter
  towards the lamp, with nothing sharp in or behind it;
- **glowing** (`emission` on any material): a lamp with a body, a stop brighter
  than its own light beside it; between pale walls the room comes up to it and
  it fades into the light, as in a white room. Over white it turns white as all light does;
  for a colour that stays in the tube, keep `pi * emission * 2^exposure` near 1.

## Exposure, and a spectrum

A thin beam is far brighter per pixel than what it spreads into: the beam of
the prism example is eight times brighter than its fan of colours is where
that leaves the frame, and the fan is a tenth of the frame wide by then. One
exposure shows one of the two well. Set for the beam, the fan is dark; set for
the fan, the beam is white, which is how a beam looks.

A single wavelength is a colour no screen can show. Its linear sRGB has a
negative part, which is kept while light adds up and brought in at display by
moving the colour towards the grey of its own luminance. That is done gently:
a colour is kept up to three quarters of the way from grey to the edge of what
the screen can show, and slowed from there, so that it comes to rest on the edge
a quarter past it. Cut off at the edge, a spectrum has thin lines and lumps where
one channel reaches zero, though the light under it is smooth (`read_light()`
across the fan of the prism). Colours near the edge are a little softer for it.

## When judging a render

- Look at the image the renderer wrote. A contact sheet made by another tool
  may reduce its colours and show bands that are not there.
- Measure on `read_light()`, in the unit of [GLOSSARY.md](GLOSSARY.md): the
  display rounds, clips and maps colours.
