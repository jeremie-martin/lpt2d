#include "widgets.h"

#include "sources.h"

#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

void apply_style(float s) {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowPadding = {10 * s, 10 * s};
    st.FramePadding = {6 * s, 3 * s};
    st.ItemSpacing = {8 * s, 5 * s};
    st.WindowRounding = 0;
    st.FrameRounding = 3 * s;
    st.GrabRounding = 3 * s;
    st.ScrollbarRounding = 3 * s;
    st.ScrollbarSize = 12 * s;
    st.GrabMinSize = 10 * s;
    st.WindowBorderSize = 1;
    st.FrameBorderSize = 0;

    const auto c = [](int r, int g, int b, int a = 255) { return ImVec4(r / 255.f, g / 255.f, b / 255.f, a / 255.f); };
    ImVec4* col = st.Colors;
    col[ImGuiCol_WindowBg] = c(18, 20, 26);
    col[ImGuiCol_ChildBg] = c(22, 24, 30);
    col[ImGuiCol_PopupBg] = c(22, 24, 32, 250);
    col[ImGuiCol_MenuBarBg] = c(24, 26, 34);
    col[ImGuiCol_Border] = c(50, 55, 65, 180);
    col[ImGuiCol_FrameBg] = c(32, 35, 44);
    col[ImGuiCol_FrameBgHovered] = c(42, 48, 60);
    col[ImGuiCol_FrameBgActive] = c(50, 58, 72);
    col[ImGuiCol_TitleBg] = c(18, 20, 26);
    col[ImGuiCol_TitleBgActive] = c(24, 28, 38);
    col[ImGuiCol_Button] = c(44, 50, 64);
    col[ImGuiCol_ButtonHovered] = c(58, 68, 88);
    col[ImGuiCol_ButtonActive] = c(72, 84, 108);
    col[ImGuiCol_Header] = c(38, 42, 56);
    col[ImGuiCol_HeaderHovered] = c(50, 58, 78);
    col[ImGuiCol_HeaderActive] = c(60, 70, 95);
    col[ImGuiCol_SliderGrab] = c(80, 135, 220);
    col[ImGuiCol_SliderGrabActive] = c(100, 155, 240);
    col[ImGuiCol_CheckMark] = c(80, 135, 220);
    col[ImGuiCol_Separator] = c(48, 52, 64, 200);
    col[ImGuiCol_Text] = c(220, 222, 228);
    col[ImGuiCol_TextDisabled] = c(120, 122, 132);
    col[ImGuiCol_ScrollbarBg] = c(18, 20, 26, 150);
    col[ImGuiCol_ScrollbarGrab] = c(55, 60, 72);
    col[ImGuiCol_ScrollbarGrabHovered] = c(70, 78, 92);
    col[ImGuiCol_ScrollbarGrabActive] = c(85, 95, 112);
    col[ImGuiCol_Tab] = c(28, 32, 42);
    col[ImGuiCol_TabHovered] = c(50, 58, 78);
    col[ImGuiCol_TabSelected] = c(44, 52, 72);
    col[ImGuiCol_ModalWindowDimBg] = c(0, 0, 0, 120);
}

namespace {

float encode(float linear) {
    const float c = std::clamp(linear, 0.0f, 1.0f);
    return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}
float decode(float shown) {
    const float c = std::clamp(shown, 0.0f, 1.0f);
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

} // namespace

ImVec4 swatch(Vec3 linear) { return {encode(linear.r), encode(linear.g), encode(linear.b), 1.0f}; }

Vec3 unswatch(const float* shown) { return {decode(shown[0]), decode(shown[1]), decode(shown[2])}; }

ImVec4 material_swatch(const Material& m) {
    if (m.emission > 0.0f) return swatch(shown_color(m.emission_spectrum));
    const bool white = m.color == Vec3{1.0f, 1.0f, 1.0f};
    switch (m.kind) {
        case MaterialKind::Glass: return white ? ImVec4{0.6f, 0.85f, 1.0f, 1.0f} : swatch(m.color);
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            return white ? ImVec4{0.85f, 0.85f, 0.9f, 1.0f} : swatch(m.color);
        case MaterialKind::Diffuse:
            return swatch({m.color.r * m.reflectance, m.color.g * m.reflectance, m.color.b * m.reflectance});
        case MaterialKind::Absorber: break;
    }
    return {0.08f, 0.08f, 0.08f, 1.0f};
}

bool drag_vec2(const char* label, Vec2& value, float speed) {
    // Within what a scene can be traced at: "inf" and 1e30 can be typed.
    return ImGui::DragFloat2(label, &value.x, speed, -1e6f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
}

bool drag_angle(const char* label, float& radians, float min_degrees, float max_degrees) {
    float degrees = radians * 180.0f / PI;
    if (!ImGui::DragFloat(label, &degrees, 0.5f, min_degrees, max_degrees, "%.2f deg", ImGuiSliderFlags_AlwaysClamp))
        return false;
    radians = degrees * PI / 180.0f;
    return true;
}

bool slider_open(const char* label, float& value, float usual, const char* format) {
    // The reach is kept while the slider is held: it must not shrink under the pointer.
    ImGuiStorage* kept = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID(label);
    const float reach = std::max(kept->GetFloat(id, usual), value);
    float moved = value;
    const bool changed = ImGui::SliderFloat(label, &moved, 0.0f, reach, format, ImGuiSliderFlags_Logarithmic) && std::isfinite(moved);
    kept->SetFloat(id, ImGui::IsItemActive() ? reach : usual);
    if (changed) value = std::max(moved, 0.0f);
    return changed;
}

bool slider_stops(const char* label, float& value) {
    constexpr float kUsual = 8.0f, kMost = 60.0f;
    ImGuiStorage* kept = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID(label);
    float stops = value > 0.0f ? std::log2(value) : -kUsual;
    const float reach = std::max(kept->GetFloat(id, kUsual), std::ceil(std::abs(stops)));
    const bool changed = ImGui::SliderFloat(label, &stops, -reach, reach, value > 0.0f ? "%+.2f stops" : "out") && std::isfinite(stops);
    kept->SetFloat(id, ImGui::IsItemActive() ? reach : kUsual);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !ImGui::IsItemActive()) ImGui::SetTooltip("%.4g. Ctrl+click to type stops", value);
    if (changed) value = std::exp2(std::clamp(stops, -kMost, kMost));
    return changed;
}

bool edit_color(const char* label, float* linear) {
    float shown[3], before[3];
    for (int i = 0; i < 3; ++i) shown[i] = before[i] = encode(linear[i]);
    if (!ImGui::ColorEdit3(label, shown, ImGuiColorEditFlags_Float)) return false;
    for (int i = 0; i < 3; ++i)
        if (shown[i] != before[i]) linear[i] = decode(shown[i]);
    return true;
}

bool drag_intensity(const char* label, float& value) {
    return ImGui::DragFloat(label, &value, std::max(0.001f, 0.01f * value), 0.0f, 1e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
}

bool drag_count(const char* label, int64_t& value, int64_t min, int64_t max) {
    const float speed = std::max(1.0f, (float)value * 0.01f);
    return ImGui::DragScalar(label, ImGuiDataType_S64, &value, speed, &min, &max, "%lld", ImGuiSliderFlags_AlwaysClamp);
}

bool input_text(const char* label, std::string& text, ImGuiInputTextFlags flags) {
    return ImGui::InputText(label, &text, flags);
}

void section(const char* title) {
    ImGui::Spacing();
    ImGui::SeparatorText(title);
}

void hint(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// Keep the version at the end of a long file name in sight.
std::string file_caption(const std::string& name, float width) {
    if (ImGui::CalcTextSize(name.c_str()).x <= width) return name;
    size_t first = 0;
    width -= ImGui::CalcTextSize("...").x;
    while (first < name.size() && ImGui::CalcTextSize(name.c_str() + first).x > width) {
        ++first;
        while (first < name.size() && (name[first] & 0xc0) == 0x80) ++first;
    }
    return "..." + name.substr(first);
}

std::string short_count(int64_t n) {
    char buf[32];
    if (n >= 1'000'000'000) std::snprintf(buf, sizeof buf, "%.2f G", (double)n * 1e-9);
    else if (n >= 1'000'000) std::snprintf(buf, sizeof buf, "%.2f M", (double)n * 1e-6);
    else if (n >= 1'000) std::snprintf(buf, sizeof buf, "%.1f k", (double)n * 1e-3);
    else std::snprintf(buf, sizeof buf, "%lld", (long long)n);
    return buf;
}
