#include "bindings.h"

#include <nanobind/ndarray.h>
#include <nanobind/stl/array.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include "measure.h"
#include "session.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace nb::literals;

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
                throw std::invalid_argument("measure: no measure is called '" + asked + "': tone, color, detail, edges, hold, separation");
        for (nb::handle name : maps)
            if (const std::string asked = nb::cast<std::string>(name); !request.add_map(asked))
                throw std::invalid_argument("measure: no map is called '" + asked + "': detail, edges, hold, steps, against, greys");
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

// Read-only, and not a copy: it keeps the measures it is of alive.
nb::object array_of(const MeasureMap& map, nb::handle measures) {
    const size_t shape[2] = {(size_t)map.height, (size_t)map.width};
    return nb::cast(nb::ndarray<nb::numpy, const float, nb::ndim<2>>(map.values.data(), 2, shape, measures));
}

} // namespace

Measures measure_frame(RenderSession& s, const nb::args& what, nb::handle maps, nb::handle region, nb::handle against) {
    const HeldRequest request(what, maps, region, against, s.width(), s.height());
    return s.measure(request.request);
}

void bind_measures(nb::module_& m) {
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
    nb::class_<Hold>(m, "Hold")
        .def_ro("adrift", &Hold::adrift)
        .def_ro("crisp", &Hold::crisp);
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
        .def_prop_ro("hold", [](const Measures& all) { return asked(all.hold, "hold"); })
        .def_prop_ro("separation", [](const Measures& all) { return asked(all.separation, "separation"); })
        .def_prop_ro("against", [](const Measures& all) { return asked(all.against, "against"); })
        .def_prop_ro("maps", [](nb::handle_t<Measures> self) {
            const Measures& all = nb::cast<const Measures&>(self);
            nb::dict maps;
            if (all.detail_maps) {
                nb::list bands;
                for (const MeasureMap& band : *all.detail_maps) bands.append(array_of(band, self));
                maps["detail"] = bands;
            }
            if (all.edge_map) maps["edges"] = array_of(*all.edge_map, self);
            if (all.hold_map) maps["hold"] = array_of(*all.hold_map, self);
            if (all.step_map) maps["steps"] = array_of(*all.step_map, self);
            if (all.difference_map) maps["against"] = array_of(*all.difference_map, self);
            if (all.grey_map) maps["greys"] = array_of(*all.grey_map, self).attr("__gt__")(0.5);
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
}
