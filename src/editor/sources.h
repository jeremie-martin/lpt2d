#pragma once

// What a scene is lit by, as one list: its lights, the materials that glow and
// its sky. Each has a brightness and a spectrum, whatever it is made of.

#include "objects.h"

#include <string>
#include <string_view>
#include <vector>

struct Source {
    enum Kind { Lamp, Surface, Sky } kind = Lamp;
    ObjectRef light;      // Lamp
    std::string material; // Surface: a glowing body, coating or edge

    bool operator==(const Source&) const = default;
    std::string name() const { return kind == Lamp ? light.id : kind == Surface ? material : "sky"; }
};

// In the order they are listed: lights, then materials that glow on a body or its outline, then the sky.
// A light turned down to nothing is still there to turn up.
std::vector<Source> sources(const Scene& scene);
bool exists(const Scene& scene, const Source& source);

// The intensity of a light or of the sky, the emission of a material.
float brightness(const Scene& scene, const Source& source);
// A material's fill follows its emission: it is the core of the same lamp, and stays as much brighter than its light.
void set_brightness(Scene& scene, const Source& source, float value);
LightSpectrum* spectrum_of(Scene& scene, const Source& source);

// Individual shapes, even in groups. Each appears once however many edges use the material.
Selection wearers(const Scene& scene, std::string_view material);

// How many of the selected shapes, members of selected groups included, are of a material.
int shapes_wearing(const Scene& scene, const Selection& selection, std::string_view material);
// Whether a source is selected, by itself or as part of a group: for a material, a shape of it.
bool selected(const Scene& scene, const Selection& selection, const Source& source);
// What selecting a source selects at top level: the light, or the shapes that glow.
Selection objects_of(const Scene& scene, const Source& source);

// The colour of a spectrum's light, linear sRGB with its largest channel 1: what it looks like, not how much there is.
Vec3 shown_color(const LightSpectrum& spectrum);
// Give a light the hue and strength of `color`, as a colour spectrum. How dark `color` is does not count, nor does
// it change how bright the light is meant to be: the filter lets through as much as the one it replaces.
void set_color(LightSpectrum& spectrum, Vec3 color);
