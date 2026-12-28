#pragma once

// Style, colours and the few widgets the panels share.

#include "scene.h"

#include <imgui.h>

#include <cstdint>
#include <string>

void apply_style(float dpi);

namespace color {
inline constexpr ImU32 shape = IM_COL32(205, 208, 218, 110);
inline constexpr ImU32 light = IM_COL32(255, 210, 60, 170);
inline constexpr ImU32 hovered = IM_COL32(170, 195, 255, 220);
inline constexpr ImU32 selected = IM_COL32(80, 140, 235, 230);
inline constexpr ImU32 active = IM_COL32(120, 180, 255, 255);
inline constexpr ImU32 erase = IM_COL32(255, 95, 80, 255);
inline constexpr ImU32 faded = IM_COL32(140, 140, 150, 45);
inline constexpr ImU32 placing = IM_COL32(255, 255, 255, 190);
inline constexpr ImU32 handle = IM_COL32(255, 255, 255, 230);
inline constexpr ImU32 handle_edge = IM_COL32(20, 30, 50, 255);
inline constexpr ImU32 frame = IM_COL32(255, 180, 40, 200);
inline constexpr ImU32 guide = IM_COL32(60, 220, 180, 200);
inline constexpr ImU32 box_fill = IM_COL32(80, 140, 235, 40);
inline constexpr ImU32 box_edge = IM_COL32(80, 140, 235, 170);
inline constexpr ImU32 pivot = IM_COL32(255, 160, 40, 220);
inline constexpr ImU32 backdrop = IM_COL32(30, 32, 38, 255); // the viewport outside the frame
inline constexpr ImVec4 guide_text{0.35f, 0.86f, 0.72f, 1.0f}; // the free view, wherever it is named
inline constexpr ImVec4 warning{1.0f, 0.75f, 0.3f, 1.0f};
inline constexpr ImVec4 error{1.0f, 0.45f, 0.4f, 1.0f};
} // namespace color

inline ImVec2 im(Vec2 v) { return {v.x, v.y}; }
inline Vec2 vec(ImVec2 v) { return {v.x, v.y}; }

// How a material looks, roughly, for a swatch.
ImVec4 material_swatch(const Material& material);
// A linear sRGB colour as ImGui, which draws what it is given, has to be given it.
ImVec4 swatch(Vec3 linear);
Vec3 unswatch(const float* shown);

// Each returns whether the value changed.
bool drag_vec2(const char* label, Vec2& value, float speed = 0.005f);
bool drag_angle(const char* label, float& radians, float min_degrees = -360.0f, float max_degrees = 360.0f);
// A slider from 0 for what has no upper end (an emission, a fill): it reaches `usual`, or the value it
// finds if that is more, so that touching it never cuts an authored value down. A typed one may go beyond.
bool slider_open(const char* label, float& value, float usual, const char* format = "%.3f");
// A brightness, in stops from 1: each doubles it. Whatever it was, it can be brought down to where nothing is seen.
bool slider_stops(const char* label, float& value);
// A colour of the shot, linear sRGB, shown and picked as the display shows it.
bool edit_color(const char* label, float* linear);
bool drag_intensity(const char* label, float& value); // speed follows the value's size
bool drag_count(const char* label, int64_t& value, int64_t min, int64_t max); // speed follows the value's size
bool input_text(const char* label, std::string& text, ImGuiInputTextFlags flags = 0);
template <class Enum>
bool combo_enum(const char* label, Enum& value, const char* const* names, int count) {
    int index = (int)value;
    if (!ImGui::Combo(label, &index, names, count)) return false;
    value = (Enum)index;
    return true;
}
void section(const char* title);
void hint(const char* text); // a (?) that shows `text` when hovered
std::string file_caption(const std::string& name, float width);
// 1234567 as "1.23 M"
std::string short_count(int64_t n);
