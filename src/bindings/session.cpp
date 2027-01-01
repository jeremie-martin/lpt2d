#include "bindings.h"

#include <nanobind/ndarray.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/variant.h>
#include <nanobind/stl/vector.h>

#include "session.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

using namespace nb::literals;

namespace {

// A frame owns its pixels independently of the session. A reader (including
// a video writer on another thread) keeps the frame alive via the buffer.
int result_buffer(PyObject* self, Py_buffer* view, int flags) {
    if (!nb::inst_ready(self)) {
        PyErr_SetString(PyExc_BufferError, "RenderResult has no pixels");
        return -1;
    }
    auto& pixels = nb::inst_ptr<RenderResult>(self)->pixels;
    return PyBuffer_FillInfo(view, self, pixels.data(), static_cast<Py_ssize_t>(pixels.size()), 1, flags);
}

PyType_Slot result_slots[] = {{Py_bf_getbuffer, (void*)result_buffer}, {0, nullptr}};

} // namespace

void bind_session(nb::module_& m) {
    // ── RenderResult ─────────────────────────────────────────────
    nb::class_<RenderResult>(m, "RenderResult", nb::type_slots(result_slots))
        .def_prop_ro("pixels", [](const RenderResult& r) {
            return nb::bytes(reinterpret_cast<const char*>(r.pixels.data()), r.pixels.size());
        })
        .def_ro("width", &RenderResult::width)
        .def_ro("height", &RenderResult::height)
        .def_ro("total_rays", &RenderResult::total_rays)
        .def_ro("traced_rays", &RenderResult::traced_rays)
        .def_ro("time_ms", &RenderResult::time_ms);

    nb::class_<ears::Policy>(m, "EarsPlan")
        .def_prop_ro("mode", [](const ears::Policy& p) {
            switch (p.mode) {
                case ears::Mode::Weighted: return "weighted";
                case ears::Mode::Full: return "full";
                case ears::Mode::Roulette: return "roulette";
                case ears::Mode::Split: return "split";
            }
            throw std::logic_error("Unknown continuation policy");
        })
        .def_prop_ro("pilot_rays", [](const ears::Policy& p) { return p.stats.pilot_rays; })
        .def_prop_ro("decisions", [](const ears::Policy& p) { return p.stats.decisions; })
        .def_prop_ro("splits", [](const ears::Policy& p) { return p.stats.splits; })
        .def_prop_ro("terminated", [](const ears::Policy& p) { return p.stats.terminated; });

    nb::class_<RayEstimate>(m, "RayEstimate")
        .def_ro("rays", &RayEstimate::rays)
        .def_ro("pilot_rays", &RayEstimate::pilot_rays)
        .def_ro("pilot_noise", &RayEstimate::pilot_noise)
        .def_ro("predicted_noise", &RayEstimate::predicted_noise);

    nb::class_<SamplingPlan>(m, "SamplingPlan")
        .def_prop_ro("lamps", &SamplingPlan::lamps)
        .def_prop_ro("shares", &SamplingPlan::shares)
        .def_prop_ro("pilot_rays", &SamplingPlan::pilot_rays);
    m.def("plan_sampling", [](const PyShot& shot, int64_t rays, int max_lamps) {
        return SamplingPlan::measure(shot_of(shot), rays, max_lamps);
    }, "shot"_a, nb::kw_only(), "rays"_a = 32'768, "max_lamps"_a = 8);

    // ── RenderSession ────────────────────────────────────────────
    nb::class_<RenderSession>(m, "RenderSession")
        .def("__init__", [](RenderSession* session, int width, int height, const std::string& profile,
                            const std::variant<std::string, SamplingPlan, ears::Policy>& sampling) {
            Profiling profiling = Profiling::Off;
            if (profile == "times") profiling = Profiling::Times;
            else if (profile == "counts") profiling = Profiling::Counts;
            else if (profile != "off") throw std::invalid_argument("profile is 'off', 'times' or 'counts'");
            if (const auto* method = std::get_if<std::string>(&sampling))
                new (session) RenderSession(width, height, profiling, parse_sampling(*method));
            else if (const auto* plan = std::get_if<SamplingPlan>(&sampling))
                new (session) RenderSession(width, height, profiling, *plan);
            else
                new (session) RenderSession(width, height, profiling, std::get<ears::Policy>(sampling));
        }, "width"_a, "height"_a, "profile"_a = "off", "sampling"_a = "weighted")
        .def("profile", [](RenderSession& session) {
            const RenderProfile p = session.profile();
            nb::dict out;
            out["trace_ms"] = p.trace_ms;
            out["deposit_ms"] = p.deposit_ms;
            out["gather_ms"] = p.gather_ms;
            out["segments"] = p.segments;
            out["deposits"] = p.deposits;
            out["extra_paths"] = p.extra_paths;
            out["bytes"] = p.bytes;
            return out;
        })
        .def("close", &RenderSession::close)
        .def("train_ears", [](RenderSession& s, const PyShot& shot, int rays, bool split, uint32_t seed) {
            return s.train_ears(shot_of(shot), rays, split ? ears::Mode::Split : ears::Mode::Roulette, seed);
        }, "shot"_a, nb::kw_only(), "rays"_a = ears::kPilotRays, "split"_a = true, "seed"_a = 0,
           "Use an independent pilot to choose roulette and optional splitting for subsequent weighted renders.")
        .def("_sampling_control", [](RenderSession& s, const PyShot& shot, int rays, uint32_t seed, std::optional<float> rate) {
            RenderSession::Continuation method = ears::Mode::Weighted;
            if (rate) method = *rate;
            return s.train_ears(shot_of(shot), rays, method, seed);
        }, "shot"_a, nb::kw_only(), "rays"_a = ears::kPilotRays, "seed"_a = 0, "rate"_a = nb::none())
        .def("clear_ears", &RenderSession::clear_ears, "Return to ordinary sampling. Discards the last frame.")
        .def("estimate_rays", [](RenderSession& s, const PyShot& shot, double rgb_noise, int64_t pilot_rays) {
            return s.estimate_rays(shot_of(shot), rgb_noise, pilot_rays);
        }, "shot"_a, nb::kw_only(), "rgb_noise"_a, "pilot_rays"_a = 65'536)
        .def("render_shot", [](RenderSession& s, const PyShot& shot, int frame) {
            return s.render_shot(shot_of(shot), frame);
        }, "shot"_a, "frame"_a = 0)
        .def("trace_shot", [](RenderSession& s, const PyShot& shot, int frame) {
            s.trace_shot(shot_of(shot), frame);
        }, "shot"_a, "frame"_a = 0)
        .def("render_animation_frame", [](RenderSession& s, const PyShot& shot, int frame) {
            return s.render_animation_frame(shot_of(shot), frame);
        }, "shot"_a, "frame"_a)
        .def("postprocess", &RenderSession::postprocess, "look"_a)
        .def("measure", &measure_frame, "what"_a, "maps"_a = nb::tuple(), "region"_a = nb::none(), "against"_a = nb::none())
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
        .def("read_light", [](RenderSession& s, std::optional<float> exposure) {
            // Owned by the returned array: float32, shape (height, width, 3).
            auto* light = new std::vector<float>(s.read_light(exposure));
            const size_t shape[3] = {(size_t)s.height(), (size_t)s.width(), 3};
            nb::capsule owner(light, [](void* p) noexcept { delete static_cast<std::vector<float>*>(p); });
            return nb::ndarray<nb::numpy, float, nb::ndim<3>>(light->data(), 3, shape, owner);
        }, "exposure"_a = nb::none())
        .def("denoiser_input", [](RenderSession& s) {
            // (the number of the bodies of each pixel: float32, shape (height, width); what a ray brings)
            auto* input = new RenderSession::DenoiserInput(s.denoiser_input());
            const size_t shape[2] = {(size_t)s.height(), (size_t)s.width()};
            nb::capsule owner(input, [](void* p) noexcept { delete static_cast<RenderSession::DenoiserInput*>(p); });
            return nb::make_tuple(nb::ndarray<nb::numpy, float, nb::ndim<2>>(input->bodies.data(), 2, shape, owner), input->a_ray);
        })
        .def("trace_paths", [](RenderSession& s, const PyShot& shot, int rays, int frame, size_t max_bytes) {
            // Owned by the returned array: float32, shape (segments, kSegmentFloats).
            auto* segments = new std::vector<float>(s.trace_paths(shot_of(shot), rays, frame, max_bytes));
            const size_t shape[2] = {segments->size() / kSegmentFloats, kSegmentFloats};
            nb::capsule owner(segments, [](void* p) noexcept { delete static_cast<std::vector<float>*>(p); });
            return nb::ndarray<nb::numpy, float, nb::ndim<2>>(segments->data(), 2, shape, owner);
        }, "shot"_a, "rays"_a, "frame"_a = 0, nb::kw_only(), "max_bytes"_a = Renderer::Paths::kDefaultBytes)
        .def("resize", &RenderSession::resize, "width"_a, "height"_a)
        .def_prop_ro("width", &RenderSession::width)
        .def_prop_ro("height", &RenderSession::height);
}
