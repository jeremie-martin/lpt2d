#include "neon.h"

#include "gl_shader_utils.h"
#include "shaders.h"
#include "spectrum.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace {

// Rational de Casteljau at 1/2, with the end weights brought back to 1.
std::pair<NeonPiece, NeonPiece> halves(const NeonPiece& p) {
    const Vec2 left = p.a + (p.control - p.a) * (p.w / (1 + p.w));
    const Vec2 right = p.b + (p.control - p.b) * (p.w / (1 + p.w));
    const Vec2 mid = (left + right) * 0.5f;
    const float w = std::sqrt(0.5f * (1 + p.w));
    return {{p.a, left, mid, w}, {mid, right, p.b, w}};
}

// Map a uniform sample of length to the conic parameter by cubic Hermite
// interpolation. Check its speed inside the interval as well as at the ends.
void emitter(NeonPiece p, std::vector<NeonPiece>& out, int depth = 0) {
    const auto speed = [&](float u) {
        const float v = 1 - u, sum = v * v + 2 * p.w * u * v + u * u;
        const Vec2 tangent = (p.control - p.a) * (p.w * v * v) + (p.b - p.a) * (u * v)
                           + (p.b - p.control) * (p.w * u * u);
        return 2 * tangent.length() / (sum * sum);
    };
    // At single precision one of the control arms may have collapsed.
    // The arc then follows its chord, with no inverse slope at that end.
    if (p.w > 0 && depth < 14 && p.a != p.control && p.b != p.control) {
        // Three-point Gauss-Legendre on [0,1].
        p.length = (5 * (speed(0.1127016654f) + speed(0.8872983346f)) + 8 * speed(0.5f)) / 18;
        p.first = p.length / speed(0);
        p.last = p.length / speed(1);
        const auto even = [&](float t) {
            const float s = 1 - t, correction = s * (p.first - 1) - t * (p.last - 1);
            const float u = t + s * t * correction;
            const float du = 1 + (s - t) * correction + s * t * (2 - p.first - p.last);
            return std::abs(speed(u) * du - p.length) <= 0.0002f * p.length;
        };
        if (!(p.length > 0)) return;
        if (!even(0.25f) || !even(0.5f) || !even(0.75f)) {
            const auto [a, b] = halves(p);
            emitter(a, out, depth + 1);
            emitter(b, out, depth + 1);
            return;
        }
    } else {
        p.w = 0;
        p.length = (p.b - p.a).length();
    }
    if (p.length > 0) out.push_back(p);
}

} // namespace

std::vector<NeonPiece> neon_emitters(const Outline& line) {
    std::vector<NeonPiece> out;
    for (const OutlinePiece& p : line.pieces) {
        // An extra vertex along a straight run need not even change the
        // sampling sequence. Keep folds and distinct contours separate.
        if (p.straight() && !out.empty() && out.back().w == 0 && out.back().b == p.p0) {
            NeonPiece& previous = out.back();
            const Vec2 a = p.p0 - previous.a, b = p.p2 - p.p0;
            if (a.perp().dot(b) == 0 && a.dot(b) > 0) {
                previous.b = p.p2;
                previous.length = (previous.b - previous.a).length();
                continue;
            }
        }
        emitter({p.p0, p.p1, p.p2, p.w}, out);
    }
    return out;
}

namespace {

// A chord is a good approximation where the sagitta is a small fraction of
// the filter width. Keep the subdivision independent of the camera position.
struct Chord {
    Vec2 a, b;
};

void chords(NeonPiece p, float tolerance, std::vector<Chord>& out, int depth = 0) {
    const Vec2 d = p.b - p.a;
    if (p.w > 0 && depth < 18) {
        const Vec2 arm = p.control - p.a;
        const float t = d.length_sq() > 0 ? std::clamp(arm.dot(d) / d.length_sq(), 0.0f, 1.0f) : 0;
        // Also limit the turn on a tiny curve. A quarter circle reduced to
        // one chord would lose a tenth of its light even if it fits a pixel.
        const float deviation2 = (arm - d * t).length_sq();
        if (deviation2 > tolerance * tolerance || (depth < 5 && deviation2 > 0.0025f * d.length_sq())) {
            const auto [a, b] = halves(p);
            chords(a, tolerance, out, depth + 1);
            chords(b, tolerance, out, depth + 1);
            return;
        }
    }
    if (d.length_sq() > 0) out.push_back({p.a, p.b});
}

// Integral of (1-u)^3 / (u+b) from 0 to 1, u = r^2 / reach^2.
// Use it to keep the energy constant when filtering a subpixel halo.
double integral(double h, double reach) {
    const double b = (h / reach) * (h / reach), a = 1 + b;
    return a * a * a * std::log1p(1 / b) - a * a - a / 2 - 1.0 / 3;
}

Vec3 tint(const LightSpectrum& spectrum) {
    const Vec3 c = spectrum.type == LightSpectrumType::Color ? spectrum.color : to_srgb_gamut(spectrum_rgb(spectrum));
    const float peak = std::max({c.r, c.g, c.b});
    if (!(peak > 0)) return {};
    const auto deep = [peak](float v) { return std::pow(std::max(v / peak, 0.0f), 1.8f); };
    return {deep(c.r), deep(c.g), deep(c.b)};
}

} // namespace

void NeonGlow::upload(const Scene& scene, float intensity) {
    lamps_.clear();
    const auto add = [&](const Light& light, const Transform2D& t) {
        const auto* lamp = std::get_if<NeonLight>(&light);
        if (!lamp || !(lamp->glow * intensity > 0)) return;
        const float size = std::sqrt(std::abs(t.scale.x * t.scale.y));
        if (!(size > 0 && lamp->width > 0 && lamp->reach > 0)) return;
        lamps_.push_back({std::get<Outline>(trace_shape(lamp->path(), t)), tint(lamp->spectrum),
                          size * lamp->width, size * lamp->reach, lamp->glow * intensity});
    };
    for (const Light& l : scene.lights) add(l, {});
    for (const Group& group : scene.groups)
        for (const Light& l : group.lights) add(l, group.transform);
}

void NeonGlow::shutdown() {
    if (program_) glDeleteProgram(program_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (buffer_) glDeleteBuffers(1, &buffer_);
    program_ = vao_ = buffer_ = 0;
    lamps_.clear();
}

void NeonGlow::draw(const Bounds& bounds, int width, int height) {
    if (!program_) {
        const GLuint vert = compile_gl_shader(GL_VERTEX_SHADER, neon_vert, "neon.vert");
        const GLuint frag = compile_gl_shader(GL_FRAGMENT_SHADER, neon_frag, "neon.frag");
        program_ = vert && frag ? link_gl_program(vert, frag, "neon") : 0;
        if (!program_) throw std::runtime_error("Renderer: the neon shader does not compile");
        glGenVertexArrays(1, &vao_);
        glBindVertexArray(vao_);
        glGenBuffers(1, &buffer_);
        glBindBuffer(GL_ARRAY_BUFFER, buffer_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Chord), nullptr);
        glVertexAttribDivisor(0, 1);
    }
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, buffer_);
    glUseProgram(program_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    const auto vp = viewport_xform(bounds, width, height);
    const auto pixel = [&](Vec2 v) {
        const Vec2 q = (v - bounds.min) * vp.scale;
        return Vec2{q.x + vp.offset_x, (float)height - (q.y + vp.offset_y)};
    };
    glUniform2f(glGetUniformLocation(program_, "uResolution"), (float)width, (float)height);
    std::vector<Chord> pieces;
    for (const Lamp& lamp : lamps_) {
        const float w = lamp.width * vp.scale, r = lamp.reach * vp.scale;
        // A white line of peak 6 and area 2.4 widths. Its transverse
        // profile (1-x^2)^(7/2) integrates to 35 pi / 128 over [-1,1].
        // Broaden smoothly to a minimum radius of 2.8 px for sampling.
        const float radius = w * (0.4f * 128 / (35 * PI));
        const float filtered = std::sqrt(std::hypot(radius * radius, 2.8f * 2.8f));
        const float h = 0.5f * std::min(w, r);
        const float reach = std::hypot(r, 2.8f), soft = std::hypot(h, 1.25f);
        const float strength = 0.55f * lamp.glow * h / (PI * reach) * (float)(integral(h, r) / integral(soft, reach));
        const Vec3 halo = lamp.color * strength;
        glUniform4f(glGetUniformLocation(program_, "uProfile"), filtered, 6 * lamp.glow * radius / filtered, reach, soft / reach);
        glUniform3f(glGetUniformLocation(program_, "uTint"), halo.r, halo.g, halo.b);
        pieces.clear();
        const float tolerance = 0.014f * std::min(filtered, soft * 3) / vp.scale;
        for (const OutlinePiece& p : lamp.line.pieces)
            chords({p.p0, p.p1, p.p2, p.w}, tolerance, pieces);
        for (Chord& piece : pieces) piece = {pixel(piece.a), pixel(piece.b)};
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(pieces.size() * sizeof(Chord)), pieces.data(), GL_STREAM_DRAW);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)pieces.size());
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}
