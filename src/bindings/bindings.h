#pragma once

#include <nanobind/nanobind.h>

#include "scene.h"

namespace nb = nanobind;

void bind_model(nb::module_& m);
void bind_measures(nb::module_& m);
void bind_session(nb::module_& m);

// A scene in Python is held as Python holds things: its shapes, lights and groups in lists and
// its materials in a dict, each of them an object Python owns. What is taken from a scene is
// therefore that shape for as long as anyone holds it, whatever the scene's lists do
// meanwhile, and a shape put in two scenes is one shape. The C++ scene is made from them
// each time one is needed, and is small next to anything done with it.
struct PyScene {
    nb::list shapes, lights, groups;
    nb::dict materials;
    Sky sky;
};
struct PyShot {
    std::string name;
    nb::object scene; // a PyScene
    Camera2D camera;
    Canvas canvas;
    Look look;
    TraceDefaults trace;
};

Scene scene_of(const PyScene& s);
Shot shot_of(const PyShot& s);

class RenderSession;
struct Measures;
Measures measure_frame(RenderSession& s, const nb::args& what, nb::handle maps, nb::handle region, nb::handle against);
