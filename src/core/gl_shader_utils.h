#pragma once

// Compile and link GL shaders. Used by every part of the renderer that has some.

#include <GL/glew.h>

// Compile a GLSL source string into a shader object. Prints a labelled
// error on failure and returns 0. `label` is injected into the error
// message, so that it says which shader is at fault.
GLuint compile_gl_shader(GLenum type, const char* src, const char* label);

// Link a vertex + fragment pair into a program object. Deletes both
// shader objects on success AND on failure so nothing leaks. Returns
// 0 on link failure.
GLuint link_gl_program(GLuint vs, GLuint fs, const char* label);

// Link a single compute shader into a program. Same ownership rules
// as `link_gl_program` — deletes the shader object on both paths.
GLuint link_gl_compute(GLuint cs, const char* label);
