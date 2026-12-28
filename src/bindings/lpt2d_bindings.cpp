#include <nanobind/nanobind.h>
#include <nanobind/ndarray.h>
#include <nanobind/stl/array.h>
#include <nanobind/stl/map.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/variant.h>
#include <nanobind/stl/vector.h>

#include "color.h"
#include "geometry.h"
#include "outline.h"
#include "measure.h"
#include "glass.h"
#include "lamp.h"
#include "scene.h"
#include "serialize.h"
#include "session.h"
#include "spectrum.h"
#include "tube.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <sstream>
#include <vector>

namespace nb = nanobind;
using namespace nb::literals;

// ─── Vec2 type caster ────────────────────────────────────────────
// Allows Python lists/tuples of 2 floats to auto-convert to Vec2.

namespace nanobind { namespace detail {
template <> struct type_caster<Vec2> {
    NB_TYPE_CASTER(Vec2, const_name("Vec2"))

    bool from_python(handle src, uint8_t, cleanup_list*) noexcept {
        if (isinstance<nb::tuple>(src) || isinstance<nb::list>(src)) {
            nb::sequence seq = nb::borrow<nb::sequence>(src);
            if (nb::len(seq) != 2) return false;
            try {
                value.x = nb::cast<float>(seq[0]);
                value.y = nb::cast<float>(seq[1]);
                return true;
            } catch (...) { return false; }
        }
        return false;
    }

    static handle from_cpp(Vec2 v, rv_policy, cleanup_list*) noexcept {
        return nb::make_tuple(v.x, v.y).release();
    }
};

// A path's vertex is (x, y), (x, y, radius) or (x, y, "smooth"), and after the corner the surface
// of the edge that sets out from it if it has its own, as in the JSON.
template <> struct type_caster<PathVertex> {
    NB_TYPE_CASTER(PathVertex, const_name("PathVertex"))

    bool from_python(handle src, uint8_t, cleanup_list*) noexcept {
        if (!isinstance<nb::tuple>(src) && !isinstance<nb::list>(src)) return false;
        nb::sequence seq = nb::borrow<nb::sequence>(src);
        const size_t n = nb::len(seq);
        if (n < 2 || n > 4) return false;
        try {
            value = PathVertex{{nb::cast<float>(seq[0]), nb::cast<float>(seq[1])}};
            if (n >= 3) {
                nb::object corner = seq[2];
                if (isinstance<nb::str>(corner)) {
                    if (nb::cast<std::string>(corner) != "smooth") return false;
                    value.smooth = true;
                } else {
                    value.radius = nb::cast<float>(corner);
                }
            }
            if (n == 4) value.surface_id = nb::cast<std::string>(seq[3]);
            return true;
        } catch (...) { return false; }
    }

    static handle from_cpp(const PathVertex& v, rv_policy, cleanup_list*) noexcept {
        if (!v.surface_id.empty())
            return v.smooth ? nb::make_tuple(v.at.x, v.at.y, "smooth", v.surface_id).release()
                            : nb::make_tuple(v.at.x, v.at.y, v.radius, v.surface_id).release();
        if (v.smooth) return nb::make_tuple(v.at.x, v.at.y, "smooth").release();
        if (v.radius > 0.0f) return nb::make_tuple(v.at.x, v.at.y, v.radius).release();
        return nb::make_tuple(v.at.x, v.at.y).release();
    }
};

template <> struct type_caster<Vec3> {
    NB_TYPE_CASTER(Vec3, const_name("Vec3"))

    bool from_python(handle src, uint8_t, cleanup_list*) noexcept {
        if (isinstance<nb::tuple>(src) || isinstance<nb::list>(src)) {
            nb::sequence seq = nb::borrow<nb::sequence>(src);
            if (nb::len(seq) != 3) return false;
            try {
                value.r = nb::cast<float>(seq[0]);
                value.g = nb::cast<float>(seq[1]);
                value.b = nb::cast<float>(seq[2]);
                return true;
            } catch (...) { return false; }
        }
        return false;
    }

    static handle from_cpp(const Vec3& v, rv_policy, cleanup_list*) noexcept {
        return nb::make_tuple(v.r, v.g, v.b).release();
    }
};
}} // namespace nanobind::detail

// ─── Helpers ─────────────────────────────────────────────────────

static FilmStyle parse_style_arg(const std::string& name) {
    if (auto style = parse_film_style(name)) return *style;
    throw nb::value_error(("Invalid film style: " + name).c_str());
}

static SeedMode parse_seed_mode_arg(nb::object obj) {
    if (nb::isinstance<nb::str>(obj)) {
        auto s = nb::cast<std::string>(obj);
        if (auto mode = parse_seed_mode(s)) return *mode;
        throw nb::value_error(("invalid seed mode: " + s).c_str());
    }
    return nb::cast<SeedMode>(obj);
}

static ProjectorSource parse_projector_source_arg(nb::object obj) {
    if (nb::isinstance<nb::str>(obj)) {
        auto s = nb::cast<std::string>(obj);
        if (auto source = parse_projector_source(s)) return *source;
        throw nb::value_error(("invalid projector source: " + s).c_str());
    }
    return nb::cast<ProjectorSource>(obj);
}

static LightSpectrumType parse_light_spectrum_type_arg(nb::object obj) {
    if (nb::isinstance<nb::str>(obj)) {
        auto s = nb::cast<std::string>(obj);
        if (auto type = parse_light_spectrum_type(s)) return *type;
        throw nb::value_error(("invalid light spectrum type: " + s).c_str());
    }
    return nb::cast<LightSpectrumType>(obj);
}

static std::vector<SpectralLine> spectral_lines(const std::vector<std::array<float, 3>>& lines) {
    std::vector<SpectralLine> out;
    for (const auto& line : lines) out.push_back({line[0], line[1], line[2]});
    return out;
}

static LightSpectrum parse_light_spectrum_arg(nb::object obj) {
    if (obj.is_none()) return light_spectrum_range();
    return nb::cast<LightSpectrum>(obj);
}

static std::string require_non_empty_material_id(std::string material_id) {
    if (material_id.empty())
        throw nb::value_error("material_id must be non-empty");
    return material_id;
}

template <typename ShapeT>
static const std::string& shape_material_id(const ShapeT& shape) {
    return shape.material_id;
}

template <typename ShapeT>
static void set_shape_material_id(ShapeT& shape, std::string material_id) {
    shape.material_id = require_non_empty_material_id(std::move(material_id));
}

using Vertices = std::vector<PathVertex>;
NB_MAKE_OPAQUE(Vertices)

namespace {

// A scene in Python is held as Python holds things: its shapes, lights and groups in lists and
// its materials in a dict, each of them an object Python owns. What is taken from a scene is
// therefore that shape for as long as anyone holds it, whatever the scene's lists do
// meanwhile, and a shape put in two scenes is one shape. The C++ scene is made from them
// each time one is needed, and is small next to anything done with it.
struct PyGroup {
    std::string id;
    Transform2D transform;
    nb::list shapes, lights;
};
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

// A list of their own from anything that can be gone through; none gives an empty one.
nb::list own_list(nb::handle from) {
    if (from.is_none()) return nb::list();
    PyObject* made = PySequence_List(from.ptr());
    if (!made) throw nb::python_error();
    return nb::steal<nb::list>(made);
}
nb::dict own_dict(nb::handle from) {
    if (from.is_none()) return nb::dict();
    return nb::borrow<nb::dict>(nb::handle((PyObject*)&PyDict_Type)(from));
}

std::string kind_of(nb::handle item) { return nb::type_name(item.type()).c_str(); }

// The items of a list as C++ has them; `what` names the list for whoever put something else in it.
template <typename Item>
std::vector<Item> items_of(const nb::list& list, const std::string& what, const char* an_item) {
    std::vector<Item> out;
    out.reserve(nb::len(list));
    for (size_t i = 0; i < nb::len(list); ++i) {
        Item one;
        if (!nb::try_cast<Item>(list[i], one))
            throw nb::type_error((what + "[" + std::to_string(i) + "] is a " + kind_of(list[i]) + ", not " + an_item).c_str());
        out.push_back(std::move(one));
    }
    return out;
}

Group group_of(const PyGroup& g, const std::string& what) {
    return Group{g.id, g.transform, items_of<Shape>(g.shapes, what + ".shapes", "a shape"),
                 items_of<Light>(g.lights, what + ".lights", "a light")};
}

Scene scene_of(const PyScene& s) {
    Scene scene;
    scene.shapes = items_of<Shape>(s.shapes, "shapes", "a shape");
    scene.lights = items_of<Light>(s.lights, "lights", "a light");
    for (size_t i = 0; i < nb::len(s.groups); ++i) {
        const std::string what = "groups[" + std::to_string(i) + "]";
        if (!nb::isinstance<PyGroup>(s.groups[i]))
            throw nb::type_error((what + " is a " + kind_of(s.groups[i]) + ", not a Group").c_str());
        scene.groups.push_back(group_of(nb::cast<const PyGroup&>(s.groups[i]), what));
    }
    for (auto [name, material] : s.materials) {
        std::string key;
        Material value;
        if (!nb::try_cast<std::string>(name, key) || !nb::try_cast<Material>(material, value))
            throw nb::type_error("materials are Material objects by name");
        scene.materials.insert_or_assign(std::move(key), std::move(value));
    }
    scene.sky = s.sky;
    return scene;
}

nb::object a_scene(nb::object scene) {
    if (!nb::isinstance<PyScene>(scene))
        throw nb::type_error(("a shot's scene is a Scene, not a " + kind_of(scene)).c_str());
    return scene;
}

Shot shot_of(const PyShot& s) {
    return Shot{scene_of(nb::cast<const PyScene&>(s.scene)), s.camera, s.canvas, s.look, s.trace, s.name};
}

template <typename Item>
nb::list as_list(const std::vector<Item>& items) {
    nb::list out;
    for (const Item& item : items) out.append(nb::cast(item));
    return out;
}

PyGroup as_python(const Group& g) { return PyGroup{g.id, g.transform, as_list(g.shapes), as_list(g.lights)}; }

PyScene as_python(const Scene& scene) {
    PyScene out{as_list(scene.shapes), as_list(scene.lights), nb::list(), nb::dict(), scene.sky};
    for (const Group& g : scene.groups) out.groups.append(nb::cast(as_python(g)));
    for (const auto& [name, material] : scene.materials) out.materials[nb::str(name.c_str())] = nb::cast(material);
    return out;
}

PyShot as_python(const Shot& shot) {
    return PyShot{shot.name, nb::cast(as_python(shot.scene)), shot.camera, shot.canvas, shot.look, shot.trace};
}

// What the garbage collector is told these hold. A cycle through one of them goes through a
// list or a dict, which is what the collector then empties.
int visit_group(PyObject* self, visitproc visit, void* arg) {
    Py_VISIT(Py_TYPE(self));
    if (!nb::inst_ready(self)) return 0;
    const PyGroup* g = nb::inst_ptr<PyGroup>(self);
    Py_VISIT(g->shapes.ptr());
    Py_VISIT(g->lights.ptr());
    return 0;
}
int visit_scene(PyObject* self, visitproc visit, void* arg) {
    Py_VISIT(Py_TYPE(self));
    if (!nb::inst_ready(self)) return 0;
    const PyScene* s = nb::inst_ptr<PyScene>(self);
    Py_VISIT(s->shapes.ptr());
    Py_VISIT(s->lights.ptr());
    Py_VISIT(s->groups.ptr());
    Py_VISIT(s->materials.ptr());
    return 0;
}
int visit_shot(PyObject* self, visitproc visit, void* arg) {
    Py_VISIT(Py_TYPE(self));
    if (!nb::inst_ready(self)) return 0;
    Py_VISIT(nb::inst_ptr<PyShot>(self)->scene.ptr());
    return 0;
}
PyType_Slot group_slots[] = {{Py_tp_traverse, (void*)visit_group}, {0, nullptr}};
PyType_Slot scene_slots[] = {{Py_tp_traverse, (void*)visit_scene}, {0, nullptr}};
PyType_Slot shot_slots[] = {{Py_tp_traverse, (void*)visit_shot}, {0, nullptr}};

// A path's vertices as the Python list they are. An item is a copy. There is no __iter__: Python then goes through a list
// by index, checking its length each time, so that one changed while it is gone through is
// gone through as a Python list would be.
template <typename List>
void bind_list(nb::module_& m, const char* name, nb::rv_policy items) {
    using Item = typename List::value_type;
    static const auto at = [](const List& list, Py_ssize_t i) {
        if (i < 0) i += (Py_ssize_t)list.size();
        if (i < 0 || (size_t)i >= list.size()) throw nb::index_error();
        return (size_t)i;
    };
    nb::class_<List>(m, name)
        .def(nb::init<>())
        .def("__init__", [](List* list, nb::typed<nb::iterable, Item> from) {
            List made; // an item that is not one throws before anything is constructed
            for (nb::handle item : from) {
                Item one;
                if (!nb::try_cast<Item>(item, one))
                    throw nb::type_error((std::string(nb::type_name(item.type()).c_str()) + " is no item of this list").c_str());
                made.push_back(std::move(one));
            }
            new (list) List(std::move(made));
        })
        .def("__len__", [](const List& list) { return list.size(); })
        .def("__bool__", [](const List& list) { return !list.empty(); })
        .def("__getitem__", [](List& list, Py_ssize_t i) -> Item& { return list[at(list, i)]; }, items)
        .def("__getitem__", [](nb::object self, nb::slice range) {
            const auto [start, stop, step, count] = range.compute(nb::len(self));
            nb::list out;
            for (size_t k = 0; k < count; ++k) out.append(self[start + (Py_ssize_t)k * step]);
            return out;
        })
        .def("__setitem__", [](List& list, Py_ssize_t i, const Item& item) { list[at(list, i)] = item; })
        .def("__delitem__", [](List& list, Py_ssize_t i) { list.erase(list.begin() + (Py_ssize_t)at(list, i)); })
        .def("append", [](List& list, const Item& item) { list.push_back(item); })
        .def("insert", [](List& list, Py_ssize_t i, const Item& item) {
            const auto size = (Py_ssize_t)list.size();
            if (i < 0) i += size;
            list.insert(list.begin() + std::clamp<Py_ssize_t>(i, 0, size), item);
        })
        .def("extend", [](List& list, List more) { list.insert(list.end(), more.begin(), more.end()); })
        .def("__iadd__", [](nb::object self, List more) {
            List& list = nb::cast<List&>(self);
            list.insert(list.end(), more.begin(), more.end());
            return self;
        })
        .def("pop", [](List& list, Py_ssize_t i) {
            const size_t index = at(list, i);
            Item item = std::move(list[index]);
            list.erase(list.begin() + (Py_ssize_t)index);
            return item;
        }, "index"_a = -1)
        .def("clear", [](List& list) { list.clear(); })
        .def("__eq__", [](nb::object self, nb::object other) { // equal to a Python list of equal items too
            if (nb::isinstance<List>(other)) return nb::cast<const List&>(self) == nb::cast<const List&>(other);
            if (!nb::isinstance<nb::list>(other) || nb::len(self) != nb::len(other)) return false;
            for (size_t i = 0; i < nb::len(self); ++i)
                if (!self[i].equal(other[i])) return false;
            return true;
        })
        .def("__repr__", [name = std::string(name)](nb::object self) {
            return nb::str("{}({})").format(name, nb::repr(nb::list(self)));
        });
    nb::implicitly_convertible<nb::iterable, List>();
}

} // namespace

// ─── Module ──────────────────────────────────────────────────────

// ─── Pictures and requests for measures ──────────────────────────

namespace {

// A picture given from Python, kept alive while it is measured: a RenderResult, or anything NumPy
// makes an array of (height, width, 3) of: 8-bit codes, or floats of 0 to 1.
struct HeldPicture {
    nb::object array;
    Picture picture;

    explicit HeldPicture(nb::handle given) {
        if (nb::isinstance<RenderResult>(given)) {
            const RenderResult& result = nb::cast<const RenderResult&>(given);
            array = nb::borrow(given);
            picture = {result.width, result.height, result.pixels.data(), nullptr};
            return;
        }
        const nb::object numpy = nb::module_::import_("numpy");
        array = numpy.attr("ascontiguousarray")(given);
        const std::string kind = nb::cast<std::string>(array.attr("dtype").attr("kind"));
        const bool bytes = nb::cast<std::string>(array.attr("dtype").attr("name")) == "uint8";
        const nb::tuple shape = array.attr("shape");
        if ((!bytes && kind != "f") || nb::len(shape) != 3 || nb::cast<int>(shape[2]) != 3 || nb::cast<int64_t>(array.attr("size")) == 0)
            throw std::invalid_argument("measure: a picture is an array of (height, width, 3), 8-bit codes or floats of 0 to 1");
        if (!bytes) array = numpy.attr("ascontiguousarray")(array, "float32");
        const auto address = nb::cast<uintptr_t>(array.attr("ctypes").attr("data"));
        picture = {nb::cast<int>(shape[1]), nb::cast<int>(shape[0]), bytes ? reinterpret_cast<const uint8_t*>(address) : nullptr,
                   bytes ? nullptr : reinterpret_cast<const float*>(address)};
    }
};

struct HeldRequest {
    MeasureRequest request;
    std::optional<HeldPicture> against;
    nb::object region;

    HeldRequest(const nb::args& what, nb::handle maps, nb::handle mask, nb::handle other, int width, int height) {
        for (nb::handle name : what)
            if (const std::string asked = nb::cast<std::string>(name); !request.add(asked))
                throw std::invalid_argument("measure: no measure is called '" + asked + "': tone, color, detail, edges, separation");
        for (nb::handle name : maps)
            if (const std::string asked = nb::cast<std::string>(name); !request.add_map(asked))
                throw std::invalid_argument("measure: no map is called '" + asked + "': detail, edges, greys");
        if (!other.is_none()) request.against = against.emplace(other).picture;
        if (!mask.is_none()) {
            region = nb::module_::import_("numpy").attr("ascontiguousarray")(mask);
            if (nb::cast<std::string>(region.attr("dtype").attr("name")) != "bool" ||
                !region.attr("shape").equal(nb::make_tuple(height, width)))
                throw std::invalid_argument("measure: a region is an array of bool, (height, width) of the picture");
            request.region = reinterpret_cast<const uint8_t*>(nb::cast<uintptr_t>(region.attr("ctypes").attr("data")));
        }
    }
};

// A measure that was asked for; the others are no attributes of the result.
template <class T> T asked(const std::optional<T>& measure, const char* name) {
    if (!measure) throw nb::attribute_error((std::string("measure: '") + name + "' was not asked for").c_str());
    return *measure;
}

nb::object array_of(const MeasureMap& map) {
    auto* values = new std::vector<float>(map.values);
    const size_t shape[2] = {(size_t)map.height, (size_t)map.width};
    nb::capsule owner(values, [](void* p) noexcept { delete static_cast<std::vector<float>*>(p); });
    return nb::cast(nb::ndarray<nb::numpy, float, nb::ndim<2>>(values->data(), 2, shape, owner));
}

} // namespace

NB_MODULE(_lpt2d, m) {
    m.doc() = "lpt2d core C++ bindings";

    // Suppress leak warnings at interpreter shutdown — these are false positives
    // caused by Python module cleanup ordering, not actual memory leaks.
    nb::set_leak_warnings(false);

    // ── Enums ────────────────────────────────────────────────────
    nb::enum_<SeedMode>(m, "SeedMode")
        .value("deterministic", SeedMode::Deterministic)
        .value("decorrelated", SeedMode::Decorrelated);

    nb::enum_<ProjectorSource>(m, "ProjectorSource")
        .value("line", ProjectorSource::Line)
        .value("ball", ProjectorSource::Ball);



    // ── Material ─────────────────────────────────────────────────
    static const auto name_glass = [](Material& mat, const std::string& name) {
        if (set_glass(mat, name)) return;
        throw nb::value_error(unknown_glass(name).c_str());
    };
    nb::class_<Material>(m, "Material")
        .def("__init__", [](Material* mat, const std::string& kind, float ior, float dispersion, float absorption,
                            float reflectance, float roughness, Vec3 color, float emission, float fill,
                            const std::string& glass, nb::object emission_spectrum) {
            const auto parsed = parse_material_kind(kind);
            if (!parsed) throw nb::value_error(("invalid material kind: " + kind).c_str());
            Material made{*parsed, ior, dispersion, absorption, reflectance, roughness, color, emission, fill};
            made.emission_spectrum = parse_light_spectrum_arg(emission_spectrum);
            if (!glass.empty()) name_glass(made, glass);
            new (mat) Material(std::move(made));
        }, "kind"_a = "diffuse", "ior"_a = 1.5f, "dispersion"_a = 0.0f, "absorption"_a = 0.0f,
           "reflectance"_a = 1.0f, "roughness"_a = 0.0f, "color"_a = Vec3{1.0f, 1.0f, 1.0f}, "emission"_a = 0.0f,
           "fill"_a = 0.0f, "glass"_a = "", "emission_spectrum"_a = nb::none())
        .def_prop_rw("kind",
            [](const Material& mat) { return material_kind_to_string(mat.kind); },
            [](Material& mat, const std::string& kind) {
                const auto parsed = parse_material_kind(kind);
                if (!parsed) throw nb::value_error(("invalid material kind: " + kind).c_str());
                mat.kind = *parsed;
            })
        // A glass's two numbers and its name say one thing: giving a number names no glass any
        // more, and giving a name gives its numbers.
        .def_prop_rw("ior", [](const Material& mat) { return mat.ior; },
                     [](Material& mat, float ior) { mat.ior = ior; mat.glass.clear(); })
        .def_prop_rw("dispersion", [](const Material& mat) { return mat.dispersion; },
                     [](Material& mat, float dispersion) { mat.dispersion = dispersion; mat.glass.clear(); })
        .def_prop_rw("glass", [](const Material& mat) { return mat.glass; },
                     [](Material& mat, const std::string& name) {
                         if (name.empty()) mat.glass.clear();
                         else name_glass(mat, name);
                     })
        .def("index", [](const Material& mat, double nm) { return index_of(mat, nm); }, "nm"_a)
        .def_rw("absorption", &Material::absorption)
        .def_rw("reflectance", &Material::reflectance)
        .def_rw("roughness", &Material::roughness)
        .def_rw("color", &Material::color)
        .def_rw("emission", &Material::emission)
        .def_rw("emission_spectrum", &Material::emission_spectrum)
        .def_rw("fill", &Material::fill)
        .def("__eq__", &Material::operator==)
        .def("__repr__", [](const Material& mat) {
            std::ostringstream os;
            os << "Material(kind='" << material_kind_to_string(mat.kind) << "', ior=" << mat.ior
               << ", dispersion=" << mat.dispersion << ", absorption=" << mat.absorption
               << ", reflectance=" << mat.reflectance << ", roughness=" << mat.roughness << ", color=("
               << mat.color.r << ", " << mat.color.g << ", " << mat.color.b << "), emission=" << mat.emission
               << ", fill=" << mat.fill;
            if (!mat.glass.empty()) os << ", glass='" << mat.glass << "'";
            os << ")";
            return os.str();
        });

    m.def("lamps", [] {
        nb::dict out; // name -> a few words about it
        for (const Lamp& lamp : lamps()) out[lamp.name] = lamp.what;
        return out;
    });

    m.def("glasses", [] {
        nb::dict out; // name -> a few words about it
        for (const Glass& glass : glasses()) out[glass.name] = glass.what;
        return out;
    });

    // ── Colour ───────────────────────────────────────────────────
    m.def("named_color", [](const std::string& name) -> Vec3 {
        auto result = named_color(name);
        if (!result) throw nb::value_error(("unknown color name: " + name).c_str());
        return *result;
    }, "name"_a);
    m.def("color_response", [](Vec3 color, float nm) { return spectral_response(nm, rgb_to_spectral(color)); },
          "color"_a, "nm"_a,
          "How much of the light of a wavelength a colour lets through or reflects: its spectrum there.");
    m.def("wxyz_to_rgb", []() {
        const float* m = wxyz_to_rgb_matrix();
        nb::list rows;
        for (int r = 0; r < 3; ++r) rows.append(nb::make_tuple(m[3 * r], m[3 * r + 1], m[3 * r + 2]));
        return rows;
    }, "The matrix that takes the colours of `trace_paths` (white-normalised CIE XYZ) to the linear "
       "sRGB of `read_light`, as three rows.");
    m.def("wavelength_to_rgb", [](float nm) -> nb::tuple {
        Vec3 rgb = wavelength_to_rgb(nm);
        return nb::make_tuple(rgb.r, rgb.g, rgb.b);
    }, "nm"_a);

    // ── Shape types ──────────────────────────────────────────────

    nb::class_<Circle>(m, "Circle")
        .def("__init__", [](Circle* c, std::string material_id, std::string id, Vec2 center, float radius,
                            std::string surface_id) {
            new (c) Circle{std::move(id), center, radius, require_non_empty_material_id(std::move(material_id)),
                           std::move(surface_id)};
        }, "material_id"_a, "id"_a = "", "center"_a = Vec2{}, "radius"_a = 0.1f, "surface_id"_a = "")
        .def_rw("id", &Circle::id)
        .def_rw("center", &Circle::center)
        .def_rw("radius", &Circle::radius)
        .def_prop_rw("material_id", &shape_material_id<Circle>, &set_shape_material_id<Circle>)
        .def_rw("surface_id", &Circle::surface_id)
        .def("__repr__", [](const Circle& c) {
            return "Circle(id='" + c.id + "', center=(" + std::to_string(c.center.x) + ", "
                   + std::to_string(c.center.y) + "), radius=" + std::to_string(c.radius) + ")";
        });

    nb::class_<Segment>(m, "Segment")
        .def("__init__", [](Segment* s, std::string material_id, std::string id, Vec2 a, Vec2 b) {
            new (s) Segment{std::move(id), a, b, require_non_empty_material_id(std::move(material_id))};
        }, "material_id"_a, "id"_a = "", "a"_a = Vec2{}, "b"_a = Vec2{})
        .def_rw("id", &Segment::id)
        .def_rw("a", &Segment::a)
        .def_rw("b", &Segment::b)
        .def_prop_rw("material_id", &shape_material_id<Segment>, &set_shape_material_id<Segment>);

    nb::class_<Arc>(m, "Arc")
        .def("__init__", [](Arc* a, std::string material_id, std::string id, Vec2 center, float radius,
                            float angle_start, float sweep) {
            new (a) Arc{std::move(id), center, radius, angle_start, sweep,
                        require_non_empty_material_id(std::move(material_id))};
        }, "material_id"_a, "id"_a = "", "center"_a = Vec2{}, "radius"_a = 0.1f,
           "angle_start"_a = 0.0f, "sweep"_a = TWO_PI)
        .def_rw("id", &Arc::id)
        .def_rw("center", &Arc::center)
        .def_rw("radius", &Arc::radius)
        .def_rw("angle_start", &Arc::angle_start)
        .def_rw("sweep", &Arc::sweep)
        .def_prop_rw("material_id", &shape_material_id<Arc>, &set_shape_material_id<Arc>);

    nb::class_<Ellipse>(m, "Ellipse")
        .def("__init__", [](Ellipse* e, std::string material_id, std::string id, Vec2 center,
                            float semi_a, float semi_b, float rotation, std::string surface_id) {
            new (e) Ellipse{std::move(id), center, semi_a, semi_b, rotation,
                            require_non_empty_material_id(std::move(material_id)), std::move(surface_id)};
        }, "material_id"_a, "id"_a = "", "center"_a = Vec2{}, "semi_a"_a = 0.2f, "semi_b"_a = 0.1f,
           "rotation"_a = 0.0f, "surface_id"_a = "")
        .def_rw("id", &Ellipse::id)
        .def_rw("center", &Ellipse::center)
        .def_rw("semi_a", &Ellipse::semi_a)
        .def_rw("semi_b", &Ellipse::semi_b)
        .def_rw("rotation", &Ellipse::rotation)
        .def_prop_rw("material_id", &shape_material_id<Ellipse>, &set_shape_material_id<Ellipse>)
        .def_rw("surface_id", &Ellipse::surface_id);

    bind_list<Vertices>(m, "VertexList", nb::rv_policy::copy);
    nb::class_<Path>(m, "Path")
        .def("__init__", [](Path* p, std::string material_id, std::string id, std::vector<PathVertex> vertices,
                            bool closed, std::string surface_id) {
            new (p) Path{std::move(id), std::move(vertices), require_non_empty_material_id(std::move(material_id)), closed,
                         std::move(surface_id)};
        }, "material_id"_a, "id"_a = "", "vertices"_a = std::vector<PathVertex>{}, "closed"_a = false, "surface_id"_a = "",
        "An outline through vertices, open or closed. A vertex is (x, y) for a sharp corner, "
        "(x, y, radius) for one cut by a circle of that radius, or (x, y, \"smooth\") for one the "
        "outline curves past. After the corner (a radius of 0 is a sharp one) a vertex can name the "
        "surface of the edge that sets out from it, in place of the path's: (x, y, 0, \"silver\").")
        .def_rw("id", &Path::id)
        .def_rw("vertices", &Path::vertices)
        .def_rw("closed", &Path::closed)
        .def_prop_rw("material_id", &shape_material_id<Path>, &set_shape_material_id<Path>)
        .def_rw("surface_id", &Path::surface_id);

    // ── Light types ──────────────────────────────────────────────
    nb::enum_<LightSpectrumType>(m, "LightSpectrumType")
        .value("range", LightSpectrumType::Range)
        .value("color", LightSpectrumType::Color)
        .value("blackbody", LightSpectrumType::Blackbody)
        .value("lines", LightSpectrumType::Lines);

    nb::class_<LightSpectrum>(m, "LightSpectrum")
        .def("__init__", [](LightSpectrum* s) { new (s) LightSpectrum{}; })
        .def_static("range", [](float wl_min, float wl_max) {
            return light_spectrum_range(wl_min, wl_max);
        }, "wavelength_min"_a = 380.0f, "wavelength_max"_a = 780.0f)
        .def_static("colored", [](Vec3 color) { return light_spectrum_color(color); }, "color"_a)
        .def_static("blackbody", [](float kelvin) { return light_spectrum_blackbody(kelvin); }, "temperature"_a)
        .def_static("of_lines", [](const std::vector<std::array<float, 3>>& lines) { return light_spectrum_lines(spectral_lines(lines)); },
                    "lines"_a)
        .def_static("lamp", [](const std::string& name) {
            if (const Lamp* lamp = find_lamp(name)) return lamp->spectrum;
            std::string known;
            for (const Lamp& lamp : lamps()) known += std::string(known.empty() ? "" : ", ") + lamp.name;
            throw nb::value_error(("lamp '" + name + "' is not one of " + known).c_str());
        }, "name"_a)
        // As a tuple of (wavelength, width, weight): assign a list of them to change the lines.
        .def_prop_rw("lines",
            [](const LightSpectrum& s) {
                nb::list out;
                for (const SpectralLine& line : s.lines) out.append(nb::make_tuple(line.wavelength, line.width, line.weight));
                return nb::tuple(out);
            },
            [](LightSpectrum& s, const std::vector<std::array<float, 3>>& lines) { s.lines = spectral_lines(lines); })
        .def_prop_rw("type",
            [](const LightSpectrum& s) { return light_spectrum_type_to_string(s.type); },
            [](LightSpectrum& s, nb::object obj) { s.type = parse_light_spectrum_type_arg(obj); })
        .def_rw("wavelength_min", &LightSpectrum::wavelength_min)
        .def_rw("wavelength_max", &LightSpectrum::wavelength_max)
        .def_rw("color", &LightSpectrum::color)
        .def_rw("temperature", &LightSpectrum::temperature)
        .def("__eq__", &LightSpectrum::operator==);

    nb::class_<PointLight>(m, "PointLight")
        .def("__init__", [](PointLight* l, std::string id, Vec2 position, float intensity, nb::object spectrum_obj) {
            new (l) PointLight{std::move(id), position, intensity};
            l->spectrum = parse_light_spectrum_arg(spectrum_obj);
        }, "id"_a = "", "position"_a = Vec2{}, "intensity"_a = 1.0f, "spectrum"_a = nb::none())
        .def_rw("id", &PointLight::id)
        .def_rw("position", &PointLight::position)
        .def_rw("intensity", &PointLight::intensity)
        .def_prop_rw("spectrum",
            [](PointLight& l) -> LightSpectrum& { return l.spectrum; },
            [](PointLight& l, LightSpectrum s) { l.spectrum = s; },
            nb::rv_policy::reference_internal);

    nb::class_<SegmentLight>(m, "SegmentLight")
        .def("__init__", [](SegmentLight* l, std::string id, Vec2 a, Vec2 b,
                            float intensity, nb::object spectrum_obj) {
            new (l) SegmentLight{std::move(id), a, b, intensity};
            l->spectrum = parse_light_spectrum_arg(spectrum_obj);
        }, "id"_a = "", "a"_a = Vec2{}, "b"_a = Vec2{},
           "intensity"_a = 1.0f, "spectrum"_a = nb::none())
        .def_rw("id", &SegmentLight::id)
        .def_rw("a", &SegmentLight::a)
        .def_rw("b", &SegmentLight::b)
        .def_rw("intensity", &SegmentLight::intensity)
        .def_prop_rw("spectrum",
            [](SegmentLight& l) -> LightSpectrum& { return l.spectrum; },
            [](SegmentLight& l, LightSpectrum s) { l.spectrum = s; },
            nb::rv_policy::reference_internal);

    nb::class_<NeonLight>(m, "NeonLight")
        .def("__init__", [](NeonLight* l, std::string id, Vertices vertices, bool closed, float width,
                            float intensity, float glow, float reach, nb::object spectrum) {
            new (l) NeonLight{std::move(id), std::move(vertices), closed, width, intensity, glow, reach,
                              parse_light_spectrum_arg(spectrum)};
        }, "id"_a = "", "vertices"_a = Vertices{}, "closed"_a = false, "width"_a = NeonLight{}.width,
           "intensity"_a = NeonLight{}.intensity, "glow"_a = NeonLight{}.glow, "reach"_a = NeonLight{}.reach,
           "spectrum"_a = nb::none())
        .def_rw("id", &NeonLight::id)
        .def_rw("vertices", &NeonLight::vertices)
        .def_rw("closed", &NeonLight::closed)
        .def_rw("width", &NeonLight::width)
        .def_rw("intensity", &NeonLight::intensity)
        .def_rw("glow", &NeonLight::glow)
        .def_rw("reach", &NeonLight::reach)
        .def_rw("spectrum", &NeonLight::spectrum);

    nb::class_<ProjectorLight>(m, "ProjectorLight")
        .def("__init__", [](ProjectorLight* l, std::string id, Vec2 position, Vec2 direction,
                            float source_radius, float spread,
                            nb::object source_obj, float softness, float intensity, nb::object spectrum_obj) {
            new (l) ProjectorLight{std::move(id), position, direction, source_radius, spread,
                                   parse_projector_source_arg(source_obj),
                                   softness, intensity};
            l->spectrum = parse_light_spectrum_arg(spectrum_obj);
        }, "id"_a = "", "position"_a = Vec2{}, "direction"_a = Vec2{1.0f, 0.0f},
           "source_radius"_a = 0.03f, "spread"_a = 0.1f,
           "source"_a = nb::cast("line"), "softness"_a = 0.0f, "intensity"_a = 1.0f, "spectrum"_a = nb::none())
        .def_rw("id", &ProjectorLight::id)
        .def_rw("position", &ProjectorLight::position)
        .def_rw("direction", &ProjectorLight::direction)
        .def_rw("source_radius", &ProjectorLight::source_radius)
        .def_rw("spread", &ProjectorLight::spread)
        .def_prop_rw("source",
            [](const ProjectorLight& l) { return projector_source_to_string(l.source); },
            [](ProjectorLight& l, nb::object obj) { l.source = parse_projector_source_arg(obj); })
        .def_rw("softness", &ProjectorLight::softness)
        .def_rw("intensity", &ProjectorLight::intensity)
        .def_prop_rw("spectrum",
            [](ProjectorLight& l) -> LightSpectrum& { return l.spectrum; },
            [](ProjectorLight& l, LightSpectrum s) { l.spectrum = s; },
            nb::rv_policy::reference_internal);

    // ── Transform2D & Group ──────────────────────────────────────
    nb::class_<Transform2D>(m, "Transform2D")
        .def("__init__", [](Transform2D* t, Vec2 translate, float rotate, Vec2 scale) {
            new (t) Transform2D{translate, rotate, scale};
        }, "translate"_a = Vec2{}, "rotate"_a = 0.0f, "scale"_a = Vec2{1.0f, 1.0f})
        .def_rw("translate", &Transform2D::translate)
        .def_rw("rotate", &Transform2D::rotate)
        .def_rw("scale", &Transform2D::scale);

    nb::class_<PyGroup>(m, "Group", nb::type_slots(group_slots))
        .def("__init__", [](PyGroup* g, std::string id, Transform2D transform, nb::object shapes, nb::object lights) {
            new (g) PyGroup{std::move(id), transform, own_list(shapes), own_list(lights)};
        }, "id"_a = "", "transform"_a = Transform2D{}, "shapes"_a = nb::none(), "lights"_a = nb::none())
        .def_rw("id", &PyGroup::id)
        .def_rw("transform", &PyGroup::transform)
        .def_prop_rw("shapes", [](const PyGroup& g) { return g.shapes; },
                     [](PyGroup& g, nb::object shapes) { g.shapes = own_list(shapes); })
        .def_prop_rw("lights", [](const PyGroup& g) { return g.lights; },
                     [](PyGroup& g, nb::object lights) { g.lights = own_list(lights); })
        .def("__eq__", [](const PyGroup& g, nb::object other) {
            return nb::isinstance<PyGroup>(other) && group_of(g, "group") == group_of(nb::cast<const PyGroup&>(other), "group");
        });

    // ── Scene ────────────────────────────────────────────────────
    nb::class_<Sky>(m, "Sky")
        .def("__init__", [](Sky* sky, float intensity, nb::object spectrum) {
            new (sky) Sky{intensity, parse_light_spectrum_arg(spectrum)};
        }, "intensity"_a = 0.0f, "spectrum"_a = nb::none())
        .def_rw("intensity", &Sky::intensity)
        .def_prop_rw("spectrum",
            [](Sky& sky) -> LightSpectrum& { return sky.spectrum; },
            [](Sky& sky, LightSpectrum s) { sky.spectrum = s; },
            nb::rv_policy::reference_internal)
        .def("__eq__", &Sky::operator==);

    nb::class_<PyScene>(m, "Scene", nb::type_slots(scene_slots))
        .def("__init__", [](PyScene* s, nb::object shapes, nb::object lights, nb::object groups, nb::object materials,
                            Sky sky) {
            new (s) PyScene{own_list(shapes), own_list(lights), own_list(groups), own_dict(materials), std::move(sky)};
        }, "shapes"_a = nb::none(), "lights"_a = nb::none(), "groups"_a = nb::none(), "materials"_a = nb::none(),
           "sky"_a = Sky{})
        .def_rw("sky", &PyScene::sky)
        .def_prop_rw("shapes", [](const PyScene& s) { return s.shapes; },
                     [](PyScene& s, nb::object shapes) { s.shapes = own_list(shapes); })
        .def_prop_rw("lights", [](const PyScene& s) { return s.lights; },
                     [](PyScene& s, nb::object lights) { s.lights = own_list(lights); })
        .def_prop_rw("groups", [](const PyScene& s) { return s.groups; },
                     [](PyScene& s, nb::object groups) { s.groups = own_list(groups); })
        .def_prop_rw("materials", [](const PyScene& s) { return s.materials; },
                     [](PyScene& s, nb::object materials) { s.materials = own_dict(materials); })
        .def("clone", [](const PyScene& s) { return as_python(scene_of(s)); },
             "A scene of its own with copies of everything this one holds.")
        .def("__copy__", [](const PyScene& s) { return as_python(scene_of(s)); })
        .def("__deepcopy__", [](const PyScene& s, nb::handle) { return as_python(scene_of(s)); }, "memo"_a)
        .def("__eq__", [](const PyScene& s, nb::object other) {
            return nb::isinstance<PyScene>(other) && scene_of(s) == scene_of(nb::cast<const PyScene&>(other));
        });

    // ── Camera2D ─────────────────────────────────────────────────
    nb::class_<Bounds>(m, "Bounds")
        .def("__init__", [](Bounds* b, Vec2 min, Vec2 max) {
            new (b) Bounds{min, max};
        }, "min"_a = Vec2{}, "max"_a = Vec2{})
        .def_rw("min", &Bounds::min)
        .def_rw("max", &Bounds::max);

    nb::class_<Camera2D>(m, "Camera2D")
        .def("__init__", [](Camera2D* c, nb::object bounds_obj,
                            std::optional<Vec2> center, std::optional<float> width) {
            std::optional<Bounds> bounds;
            if (!bounds_obj.is_none()) {
                // Accept Bounds object or [xmin, ymin, xmax, ymax] list
                if (nb::isinstance<Bounds>(bounds_obj)) {
                    bounds = nb::cast<Bounds>(bounds_obj);
                } else {
                    nb::list lst = nb::cast<nb::list>(bounds_obj);
                    if (nb::len(lst) != 4) throw nb::value_error("bounds must have 4 elements");
                    bounds = Bounds{{nb::cast<float>(lst[0]), nb::cast<float>(lst[1])},
                                   {nb::cast<float>(lst[2]), nb::cast<float>(lst[3])}};
                }
            }
            new (c) Camera2D{bounds, center, width};
        }, "bounds"_a = nb::none(), "center"_a = nb::none(), "width"_a = nb::none())
        .def_rw("bounds", &Camera2D::bounds)
        .def_rw("center", &Camera2D::center)
        .def_rw("width", &Camera2D::width)
        .def("empty", &Camera2D::empty);

    // ── Canvas ───────────────────────────────────────────────────
    nb::class_<Canvas>(m, "Canvas")
        .def("__init__", [](Canvas* c, int width, int height) {
            new (c) Canvas{width, height};
        }, "width"_a = 1920, "height"_a = 1080)
        .def_rw("width", &Canvas::width)
        .def_rw("height", &Canvas::height)
        .def_prop_ro("aspect", &Canvas::aspect);

    // ── Look ─────────────────────────────────────────────────────
    nb::class_<Look>(m, "Look")
        .def("__init__", [](Look* look, float exposure, float depth, float color, float white, float softness,
                            float glow, float spread, std::array<float, 3> background, float opacity,
                            float warmth, float tint, float shadows, float highlights, std::array<float, 3> curve,
                            Vec2 shadow_tone, Vec2 highlight_tone, const std::string& style) {
            new (look) Look{exposure, depth, color, white, softness, glow, spread, background, opacity,
                            warmth, tint, shadows, highlights, curve, shadow_tone, highlight_tone, parse_style_arg(style)};
        },
           "exposure"_a = Look{}.exposure, "depth"_a = Look{}.depth, "color"_a = Look{}.color, "white"_a = Look{}.white,
           "white_softness"_a = Look{}.white_softness, "glow"_a = Look{}.glow, "glow_spread"_a = Look{}.glow_spread,
           "background"_a = Look{}.background, "opacity"_a = Look{}.opacity,
           "warmth"_a = Look{}.warmth, "tint"_a = Look{}.tint, "shadows"_a = Look{}.shadows, "highlights"_a = Look{}.highlights,
           "curve"_a = Look{}.curve, "shadow_tone"_a = Look{}.shadow_tone, "highlight_tone"_a = Look{}.highlight_tone,
           "style"_a = "film")
        .def_prop_rw("style",
            [](const Look& look) { return film_style_to_string(look.style); },
            [](Look& look, const std::string& style) { look.style = parse_style_arg(style); })
        .def_rw("exposure", &Look::exposure)
        .def_rw("depth", &Look::depth)
        .def_rw("color", &Look::color)
        .def_rw("white", &Look::white)
        .def_rw("white_softness", &Look::white_softness)
        .def_rw("glow", &Look::glow)
        .def_rw("glow_spread", &Look::glow_spread)
        .def_rw("background", &Look::background)
        .def_rw("opacity", &Look::opacity)
        .def_rw("warmth", &Look::warmth)
        .def_rw("tint", &Look::tint)
        .def_rw("shadows", &Look::shadows)
        .def_rw("highlights", &Look::highlights)
        .def_rw("curve", &Look::curve)
        .def_rw("shadow_tone", &Look::shadow_tone)
        .def_rw("highlight_tone", &Look::highlight_tone)
        .def("__copy__", [](const Look& look) { return look; });

    // ── TraceDefaults ────────────────────────────────────────────
    nb::class_<TraceDefaults>(m, "TraceDefaults")
        .def("__init__", [](TraceDefaults* t, int64_t rays, int batch, int depth, float intensity,
                            nb::object seed_mode_obj) {
            new (t) TraceDefaults{rays, batch, depth, intensity, parse_seed_mode_arg(seed_mode_obj)};
        }, "rays"_a = 10'000'000, "batch"_a = 200'000, "depth"_a = 12, "intensity"_a = 1.0f,
           "seed_mode"_a = nb::cast("deterministic"))
        .def_rw("rays", &TraceDefaults::rays)
        .def_rw("batch", &TraceDefaults::batch)
        .def_rw("depth", &TraceDefaults::depth)
        .def_rw("intensity", &TraceDefaults::intensity)
        .def_prop_rw("seed_mode",
            [](const TraceDefaults& t) { return seed_mode_to_string(t.seed_mode); },
            [](TraceDefaults& t, nb::object obj) { t.seed_mode = parse_seed_mode_arg(obj); })
        .def("to_trace_config", &TraceDefaults::to_trace_config, "frame"_a = 0);

    // ── TraceConfig (runtime) ────────────────────────────────────
    nb::class_<TraceConfig>(m, "TraceConfig")
        .def(nb::init<>())
        .def_rw("batch_size", &TraceConfig::batch_size)
        .def_rw("depth", &TraceConfig::depth)
        .def_rw("intensity", &TraceConfig::intensity)
        .def_prop_rw("seed_mode",
            [](const TraceConfig& cfg) { return seed_mode_to_string(cfg.seed_mode); },
            [](TraceConfig& cfg, nb::object obj) { cfg.seed_mode = parse_seed_mode_arg(obj); })
        .def_rw("frame", &TraceConfig::frame);

    // ── Shot ─────────────────────────────────────────────────────
    nb::class_<PyShot>(m, "Shot", nb::type_slots(shot_slots))
        .def("__init__", [](PyShot* s, std::string name, nb::object scene, Camera2D camera,
                            Canvas canvas, Look look, TraceDefaults trace) {
            if (scene.is_none()) scene = nb::cast(PyScene{});
            new (s) PyShot{std::move(name), a_scene(std::move(scene)), camera, canvas, look, trace};
        }, "name"_a = "", "scene"_a = nb::none(), "camera"_a = Camera2D{},
           "canvas"_a = Canvas{}, "look"_a = Look{}, "trace"_a = TraceDefaults{})
        .def_rw("name", &PyShot::name)
        .def_prop_rw("scene", [](const PyShot& s) { return s.scene; },
                     [](PyShot& s, nb::object scene) { s.scene = a_scene(std::move(scene)); })
        .def_rw("camera", &PyShot::camera)
        .def_rw("canvas", &PyShot::canvas)
        .def_rw("look", &PyShot::look)
        .def_rw("trace", &PyShot::trace);

    // ── File I/O ─────────────────────────────────────────────────
    m.def("load_shot", [](const std::string& path) {
        std::string error;
        auto shot = try_load_shot_json(path, &error);
        if (!shot) throw std::runtime_error(error.empty() ? "Failed to load shot" : error);
        return as_python(*shot);
    }, "path"_a);

    m.def("load_shot_json_string", [](const std::string& json_content) {
        std::string error;
        auto shot = try_load_shot_json_string(json_content, &error);
        if (!shot) throw std::runtime_error(error.empty() ? "Failed to parse shot JSON" : error);
        return as_python(*shot);
    }, "json_content"_a);

    m.def("save_shot", [](const PyShot& shot, const std::string& path) {
        std::string error;
        if (!save_shot_json(shot_of(shot), path, &error))
            throw std::runtime_error(error);
    }, "shot"_a, "path"_a);

    nb::class_<StagedFile>(m, "StagedFile")
        .def(nb::init<const std::string&>(), "path"_a)
        .def_prop_ro("path", &StagedFile::path)
        .def("publish", &StagedFile::publish);

    m.def("write_bytes", [](const std::string& path, nb::bytes data) {
        std::string error;
        if (!write_file(path, [&](std::ostream& out) { out.write(data.c_str(), (std::streamsize)data.size()); }, &error))
            throw std::runtime_error(error);
    }, "path"_a, "data"_a);

    // ── Geometry utilities ───────────────────────────────────────
    m.def("compute_bounds", [](const PyScene& scene, float padding) { return compute_bounds(scene_of(scene), padding); },
          "scene"_a, "padding"_a = 0.05f);
    m.def("validate_scene", [](const PyScene& scene) {
        std::string error;
        if (!validate_scene(scene_of(scene), &error))
            throw std::runtime_error(error);
    }, "scene"_a);

    m.def("scene_fault", [](const PyScene& scene) { return scene_fault(scene_of(scene)); }, "scene"_a,
          "What is wrong with what the scene means, or '' when nothing is: what a session refuses "
          "to render. Ids are not looked at; `validate_scene` adds them.");

    m.def("trace_outline", [](const Shape& shape, const Transform2D& placed) {
        const Traced traced = trace_shape(shape, placed);
        const Outline* found = std::get_if<Outline>(&traced);
        const Outline outline = found ? *found : Outline{};
        nb::list pieces;
        for (const OutlinePiece& p : outline.pieces)
            pieces.append(nb::make_tuple(p.p0.x, p.p0.y, p.p1.x, p.p1.y, p.p2.x, p.p2.y, p.w));
        return nb::make_tuple(pieces, outline.closed);
    }, "shape"_a, "placed"_a = Transform2D{},
    "The pieces a shape is traced as, each (x0, y0, x1, y1, x2, y2, w) with w = 0 for a straight piece "
    "from (x0, y0) to (x2, y2) and otherwise a conic arc with weight w on (x1, y1), and whether they "
    "close; `placed` is the transform of the group the shape is in. Empty for a circle and an ellipse, "
    "which are traced as themselves.");

    m.def("tube", [](const Shape& line, float thickness, const std::string& left, const std::string& right) {
        std::string error;
        std::optional<Path> made = tube(line, thickness, {left, right}, &error);
        if (!made) throw nb::value_error(error.c_str());
        return *made;
    }, "line"_a, "thickness"_a, "left"_a = "", "right"_a = "",
    "A bar of constant thickness along the line a shape is traced as: one closed path, with the line's id "
    "and material. `left` and `right` name the surface of the side on that hand as one goes along the line. ValueError says why where there is none.");

    m.def("outline_surfaces", [](const Shape& shape, const Transform2D& placed) {
        const Traced traced = trace_shape(shape, placed);
        nb::list surfaces;
        if (const Outline* outline = std::get_if<Outline>(&traced))
            for (const OutlinePiece& p : outline->pieces) surfaces.append(nb::make_tuple(p.surface_from, p.surface_to));
        return surfaces;
    }, "shape"_a, "placed"_a = Transform2D{},
    "For each piece of `trace_outline`, the surfaces its edges give it at its start and at its end: '' "
    "is the shape's own, and two that differ are a corner along which the one gives way to the other.");

    m.def("normalize_scene", [](PyScene& given) {
        // Ids are all it gives: each goes to the object that had none.
        Scene scene = scene_of(given);
        ensure_scene_entity_ids(scene);
        const auto name = [](nb::handle object, const std::string& id) {
            if (nb::cast<std::string>(object.attr("id")) != id) object.attr("id") = id;
        };
        const auto name_all = [&](const nb::list& shapes, const std::vector<Shape>& named_shapes,
                                  const nb::list& lights, const std::vector<Light>& named_lights) {
            for (size_t i = 0; i < named_shapes.size(); ++i) name(shapes[i], shape_id(named_shapes[i]));
            for (size_t i = 0; i < named_lights.size(); ++i) name(lights[i], light_id(named_lights[i]));
        };
        name_all(given.shapes, scene.shapes, given.lights, scene.lights);
        for (size_t i = 0; i < scene.groups.size(); ++i) {
            const nb::object held = given.groups[i];
            const PyGroup& group = nb::cast<const PyGroup&>(held);
            name(held, scene.groups[i].id);
            name_all(group.shapes, scene.groups[i].shapes, group.lights, scene.groups[i].lights);
        }
        std::string error;
        if (!validate_scene(scene, &error))
            throw std::runtime_error(error);
    }, "scene"_a);
    // ── Measures ────────────────────────────────────────────────
    nb::class_<Tone>(m, "Tone")
        .def_ro("mean", &Tone::mean)
        .def_ro("deviation", &Tone::deviation)
        .def_ro("p1", &Tone::p1)
        .def_ro("p5", &Tone::p5)
        .def_ro("p50", &Tone::p50)
        .def_ro("p95", &Tone::p95)
        .def_ro("p99", &Tone::p99)
        .def_ro("clipped", &Tone::clipped)
        .def_ro("dark", &Tone::dark)
        .def_ro("histogram", &Tone::histogram);
    nb::class_<Colors>(m, "Colors")
        .def_ro("chroma", &Colors::chroma)
        .def_ro("chroma_p95", &Colors::chroma_p95)
        .def_ro("hues", &Colors::hues)
        .def_ro("colorfulness", &Colors::colorfulness);
    nb::class_<Detail>(m, "Detail")
        .def_ro("size", &Detail::size)
        .def_ro("lightness", &Detail::lightness)
        .def_ro("color", &Detail::color);
    nb::class_<Edges>(m, "Edges")
        .def_ro("p10", &Edges::p10)
        .def_ro("p50", &Edges::p50)
        .def_ro("p90", &Edges::p90)
        .def_ro("share", &Edges::share);
    nb::class_<Separation>(m, "Separation")
        .def_ro("p10", &Separation::p10)
        .def_ro("p50", &Separation::p50)
        .def_ro("p90", &Separation::p90);
    nb::class_<Difference>(m, "Difference")
        .def_ro("rms", &Difference::rms)
        .def_ro("p95", &Difference::p95)
        .def_ro("p99", &Difference::p99)
        .def_prop_ro("noise", [](const Difference& d) { return d.rms / std::sqrt(2.0); });
    nb::class_<Measures>(m, "Measures")
        .def_prop_ro("tone", [](const Measures& all) { return asked(all.tone, "tone"); })
        .def_prop_ro("color", [](const Measures& all) { return asked(all.color, "color"); })
        .def_prop_ro("detail", [](const Measures& all) { return asked(all.detail, "detail"); })
        .def_prop_ro("edges", [](const Measures& all) { return asked(all.edges, "edges"); })
        .def_prop_ro("separation", [](const Measures& all) { return asked(all.separation, "separation"); })
        .def_prop_ro("against", [](const Measures& all) { return asked(all.against, "against"); })
        .def_prop_ro("maps", [](const Measures& all) {
            nb::dict maps;
            if (all.detail_maps) {
                nb::list bands;
                for (const MeasureMap& band : *all.detail_maps) bands.append(array_of(band));
                maps["detail"] = bands;
            }
            if (all.edge_map) maps["edges"] = array_of(*all.edge_map);
            if (all.grey_map) maps["greys"] = array_of(*all.grey_map).attr("__gt__")(0.5);
            return maps;
        });

    nb::class_<MeasureSession>(m, "MeasureSession")
        .def(nb::init<>())
        .def("measure", [](MeasureSession& session, nb::handle image, const nb::args& what, nb::handle maps, nb::handle region,
                           nb::handle against) {
            const HeldPicture picture(image);
            const HeldRequest request(what, maps, region, against, picture.picture.width, picture.picture.height);
            return session.measure(picture.picture, request.request);
        }, "image"_a, "what"_a, "maps"_a = nb::tuple(), "region"_a = nb::none(), "against"_a = nb::none());

    // ── RenderResult ─────────────────────────────────────────────
    nb::class_<RenderResult>(m, "RenderResult")
        .def_prop_ro("pixels", [](const RenderResult& r) {
            return nb::bytes(reinterpret_cast<const char*>(r.pixels.data()), r.pixels.size());
        })
        .def_ro("width", &RenderResult::width)
        .def_ro("height", &RenderResult::height)
        .def_ro("total_rays", &RenderResult::total_rays)
        .def_ro("time_ms", &RenderResult::time_ms);

    // ── RenderSession ────────────────────────────────────────────
    nb::class_<RenderSession>(m, "RenderSession")
        .def("__init__", [](RenderSession* session, int width, int height, const std::string& profile) {
            Profiling profiling = Profiling::Off;
            if (profile == "times") profiling = Profiling::Times;
            else if (profile == "counts") profiling = Profiling::Counts;
            else if (profile != "off") throw std::invalid_argument("profile is 'off', 'times' or 'counts'");
            new (session) RenderSession(width, height, profiling);
        }, "width"_a, "height"_a, "profile"_a = "off")
        .def("profile", [](RenderSession& session) {
            const RenderProfile p = session.profile();
            nb::dict out;
            out["trace_ms"] = p.trace_ms;
            out["deposit_ms"] = p.deposit_ms;
            out["gather_ms"] = p.gather_ms;
            out["segments"] = p.segments;
            out["deposits"] = p.deposits;
            out["bytes"] = p.bytes;
            return out;
        })
        .def("close", &RenderSession::close)
        .def("render_shot", [](RenderSession& s, const PyShot& shot, int frame) {
            return s.render_shot(shot_of(shot), frame);
        }, "shot"_a, "frame"_a = 0)
        .def("render_frame", [](RenderSession& s, const PyScene& scene, const Bounds& bounds, const TraceConfig& trace_cfg,
                                const Look& look, int64_t total_rays) {
            return s.render_frame(scene_of(scene), bounds, trace_cfg, look, total_rays);
        }, "scene"_a, "bounds"_a, "trace_cfg"_a, "look"_a, "total_rays"_a)
        .def("postprocess", &RenderSession::postprocess, "look"_a)
        .def("measure", [](RenderSession& s, const nb::args& what, nb::handle maps, nb::handle region, nb::handle against) {
            const HeldRequest request(what, maps, region, against, s.width(), s.height());
            return s.measure(request.request);
        }, "what"_a, "maps"_a = nb::tuple(), "region"_a = nb::none(), "against"_a = nb::none())
        .def("region", [](RenderSession& s, const PyShot& given, const std::optional<std::string>& shape,
                          const std::optional<std::string>& material) {
            if (shape.has_value() == material.has_value())
                throw std::invalid_argument("region: name a shape or a material");
            const Shot shot = shot_of(given);
            const std::vector<uint8_t> mask = s.region(
                shot, shape ? RenderSession::RegionOf::Shape : RenderSession::RegionOf::Material, shape ? *shape : *material);
            auto* inside = new std::vector<uint8_t>(mask.size());
            std::transform(mask.begin(), mask.end(), inside->begin(), [](uint8_t v) { return v ? 1 : 0; });
            const size_t size[2] = {(size_t)shot.canvas.height, (size_t)shot.canvas.width};
            nb::capsule owner(inside, [](void* p) noexcept { delete static_cast<std::vector<uint8_t>*>(p); });
            return nb::ndarray<nb::numpy, bool, nb::ndim<2>>(reinterpret_cast<bool*>(inside->data()), 2, size, owner);
        }, "shot"_a, nb::kw_only(), "shape"_a = nb::none(), "material"_a = nb::none())
        .def("read_light", [](RenderSession& s) {
            // Owned by the returned array: float32, shape (height, width, 3).
            auto* light = new std::vector<float>(s.read_light());
            const size_t shape[3] = {(size_t)s.height(), (size_t)s.width(), 3};
            nb::capsule owner(light, [](void* p) noexcept { delete static_cast<std::vector<float>*>(p); });
            return nb::ndarray<nb::numpy, float, nb::ndim<3>>(light->data(), 3, shape, owner);
        })
        .def("trace_paths", [](RenderSession& s, const PyShot& shot, int rays, int frame) {
            // Owned by the returned array: float32, shape (segments, 12).
            auto* segments = new std::vector<float>(s.trace_paths(shot_of(shot), rays, frame));
            const size_t shape[2] = {segments->size() / 12, 12};
            nb::capsule owner(segments, [](void* p) noexcept { delete static_cast<std::vector<float>*>(p); });
            return nb::ndarray<nb::numpy, float, nb::ndim<2>>(segments->data(), 2, shape, owner);
        }, "shot"_a, "rays"_a, "frame"_a = 0)
        .def("resize", &RenderSession::resize, "width"_a, "height"_a)
        .def_prop_ro("width", &RenderSession::width)
        .def_prop_ro("height", &RenderSession::height)
        ;
}
