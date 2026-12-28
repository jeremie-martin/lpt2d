#include "sources.h"

#include "spectrum.h"

#include <algorithm>
#include <variant>

namespace {

float largest(Vec3 c) { return std::max({c.r, c.g, c.b}); }

float* intensity_of(Scene& scene, const Source& source) {
    if (source.kind == Source::Sky) return &scene.sky.intensity;
    if (source.kind == Source::Surface) {
        Material* material = find_material(scene, source.material);
        return material ? &material->emission : nullptr;
    }
    Light* light = light_at(scene, source.light);
    return light ? std::visit([](auto& l) { return &l.intensity; }, *light) : nullptr;
}

} // namespace

std::vector<Source> sources(const Scene& scene) {
    std::vector<Source> all;
    const auto add_light = [&](const Light& l, const std::string& group) {
        all.push_back({Source::Lamp, {ObjectRef::Light, light_id(l), group}, {}});
    };
    for (const Light& l : scene.lights) add_light(l, {});
    for (const Group& g : scene.groups)
        for (const Light& l : g.lights) add_light(l, g.id);
    for (const auto& [id, material] : scene.materials)
        if (material.emission > 0.0f && material_usage_count(scene, id) > 0) all.push_back({Source::Surface, {}, id});
    if (scene.sky.intensity > 0.0f) all.push_back({Source::Sky, {}, {}});
    return all;
}

bool exists(const Scene& scene, const Source& source) {
    const std::vector<Source> all = sources(scene);
    return std::find(all.begin(), all.end(), source) != all.end();
}

float brightness(const Scene& scene, const Source& source) {
    const float* value = intensity_of(const_cast<Scene&>(scene), source); // only read
    return value ? *value : 0.0f;
}

void set_brightness(Scene& scene, const Source& source, float value) {
    float* intensity = intensity_of(scene, source);
    if (!intensity) return;
    if (source.kind == Source::Surface && *intensity > 0.0f) find_material(scene, source.material)->fill *= value / *intensity;
    *intensity = value;
}

LightSpectrum* spectrum_of(Scene& scene, const Source& source) {
    if (source.kind == Source::Sky) return &scene.sky.spectrum;
    if (source.kind == Source::Surface) {
        Material* material = find_material(scene, source.material);
        return material ? &material->emission_spectrum : nullptr;
    }
    Light* light = light_at(scene, source.light);
    return light ? std::visit([](auto& l) { return &l.spectrum; }, *light) : nullptr;
}

int shapes_wearing(const Scene& scene, const Selection& selection, std::string_view material) {
    int count = 0;
    const auto look_at = [&](const Shape& shape) { count += shape_material_id(shape) == material; };
    for (const ObjectRef& ref : selection.items) {
        if (const Shape* shape = shape_at(scene, ref)) look_at(*shape);
        else if (const Group* group = group_at(scene, ref))
            for (const Shape& member : group->shapes) look_at(member);
    }
    return count;
}

bool selected(const Scene& scene, const Selection& selection, const Source& source) {
    return std::any_of(selection.items.begin(), selection.items.end(), [&](const ObjectRef& ref) {
        if (source.kind == Source::Lamp)
            return ref == source.light || (ref.kind == ObjectRef::Group && ref.id == source.light.group);
        return source.kind == Source::Surface && shapes_wearing(scene, {{ref}}, source.material) > 0;
    });
}

Selection objects_of(const Scene& scene, const Source& source) {
    Selection found;
    const auto add = [&](const ObjectRef& object) { found.add(selectable(object, {})); };
    if (source.kind == Source::Lamp) add(source.light);
    if (source.kind != Source::Surface) return found;
    for (const Shape& s : scene.shapes)
        if (shape_material_id(s) == source.material) add({ObjectRef::Shape, shape_id(s), {}});
    for (const Group& g : scene.groups)
        for (const Shape& s : g.shapes)
            if (shape_material_id(s) == source.material) add({ObjectRef::Shape, shape_id(s), g.id});
    return found;
}

Vec3 shown_color(const LightSpectrum& spectrum) {
    const Vec3 rgb = to_srgb_gamut(body_glow(mat_emissive(1.0f, mat_absorber(), spectrum)));
    const float most = largest(rgb);
    return most > 0.0f ? Vec3{rgb.r / most, rgb.g / most, rgb.b / most} : Vec3{0.0f, 0.0f, 0.0f};
}

void set_color(LightSpectrum& spectrum, Vec3 color) {
    const float most = largest(color);
    if (!(most > 0.0f)) return;
    const float was = spectrum.type == LightSpectrumType::Color ? largest(spectrum.color) : 1.0f;
    const float scale = (was > 0.0f ? was : 1.0f) / most;
    spectrum.type = LightSpectrumType::Color;
    spectrum.color = {std::min(color.r * scale, 1.0f), std::min(color.g * scale, 1.0f), std::min(color.b * scale, 1.0f)};
}
