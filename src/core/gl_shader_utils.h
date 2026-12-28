#pragma once

// GL programs. Used by every part of the renderer that has some.

#include <GL/glew.h>

#include <initializer_list>
#include <string>

struct ShaderStage {
    GLenum type;
    std::string source;
};

// A program made of these stages, or 0 after printing what is wrong under `label`. Each call gives
// a program with uniforms of its own. The driver's compiled code is kept, in memory for the next
// renderer and in ~/.cache/lpt2d for the next run: the tracer takes seconds to compile and a few
// milliseconds to load.
GLuint build_gl_program(std::initializer_list<ShaderStage> stages, const char* label);
