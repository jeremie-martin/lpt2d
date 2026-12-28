#pragma once

#include "outline.h"

#include <GL/glew.h>

#include <vector>

// The centre line of a lamp, in world units. A curved piece uses the same
// rational quadratic as OutlinePiece.
struct NeonPiece {
    Vec2 a, control, b;
    float w;

    // For sampling: length and the two end slopes of parameter vs fraction of length.
    float length = 0, first = 1, last = 1;
};

// Subdivide only as far as needed to invert arc length accurately on each piece.
std::vector<NeonPiece> neon_emitters(const Outline& line);

// The visible part of a lamp, drawn into the same texture as glowing bodies.
class NeonGlow {
public:
    void upload(const Scene& scene, float intensity);
    void draw(const Bounds& bounds, int width, int height);
    bool empty() const { return lamps_.empty(); }
    void shutdown();

private:
    struct Lamp {
        Outline line;
        Vec3 color;
        float width, reach, glow;
    };
    std::vector<Lamp> lamps_;
    GLuint program_ = 0, vao_ = 0, buffer_ = 0;
};
