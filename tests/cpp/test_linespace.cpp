#include "test_harness.h"

#include "gl_shader_utils.h"
#include "headless.h"
#include "shaders.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// Check the integer sums before conversion to float can hide a one-unit error.
// The fourth component of each input is its destination slot.
TEST(line_space_preserves_all_32_bits_of_each_channel) {
    HeadlessGL gl;
    REQUIRE_TRUE(gl.init());
    glewExperimental = GL_TRUE;
    REQUIRE_TRUE(glewContextInit() == GLEW_OK);
    const std::string version = "#version 430 core\n";
    const std::string probe = version + linespace_slots_glsl + R"(
        layout(local_size_x = 64) in;
        layout(std430, binding = 0) buffer Data { uvec4 data[]; };
        uniform bool read_back;
        void main() {
            uint i = gl_GlobalInvocationID.x;
            if (read_back)
                data[i] = uvec4(slot_total(i, 64u), 0u);
            else
                add_units(0, data[i].w, 64u, data[i].xyz);
        }
    )";
    GLuint sum = build_gl_program({{GL_COMPUTE_SHADER, probe}}, "slot sums");
    const std::string clear_source = version + "#define PASS_CLEAR\n" + linespace_gather_comp;
    GLuint clear = build_gl_program({{GL_COMPUTE_SHADER, clear_source}}, "slot clear");
    REQUIRE_TRUE(sum && clear);

    using Entry = std::array<uint32_t, 4>;
    std::vector<Entry> inputs(8192);
    // One contested slot, neighbours sharing tag words, and untouched slots.
    // Include carries out of every digit, even with exact 32-bit totals.
    std::fill(inputs.begin(), inputs.end(), Entry{1023, 2047, 2049, 0});
    for (uint32_t i = 1; i < 32; ++i) {
        uint32_t v = 1u << i;
        inputs[2 * i] = {UINT32_MAX - v, v, UINT32_MAX - i, i};
        inputs[2 * i + 1] = {v, UINT32_MAX - v, i, i};
    }
    inputs[1] = {13, 42, 0, 52};

    GLuint buffers[3];
    glGenBuffers(3, buffers);
    auto bind = [&](GLuint buffer, GLuint binding, GLsizeiptr bytes, const void* data) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, data, GL_DYNAMIC_COPY);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, buffer);
    };
    auto dispatch = [](GLuint groups) {
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    };
    std::array<uint32_t, 64 * 3 + 64 / 8> slots{};
    bind(buffers[1], 10, sizeof slots, slots.data());
    for (int channel : {-1, 0, 1, 2}) {
        // First all valid. Then exceed the limit in just one channel by one.
        inputs[0] = {0, 0, 0, 31};
        if (channel >= 0)
            inputs[0][channel] = 1;
        uint32_t stats[3] = {};
        bind(buffers[2], 11, sizeof stats, stats);
        bind(buffers[0], 0, static_cast<GLsizeiptr>(inputs.size() * sizeof(Entry)), inputs.data());
        glUseProgram(sum);
        glUniform1i(glGetUniformLocation(sum, "read_back"), 0);
        dispatch(static_cast<GLuint>(inputs.size() / 64));
        glUniform1i(glGetUniformLocation(sum, "read_back"), 1);
        dispatch(1);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[2]);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof stats, stats);
        ASSERT_EQ(stats[0] != 0, channel >= 0);
        if (channel < 0) {
            std::array<Entry, 64> expected{}, actual{};
            for (const auto& entry : inputs)
                for (int c = 0; c < 3; ++c)
                    expected[entry[3]][c] += entry[c];
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[0]);
            glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof actual, actual.data());
            ASSERT_EQ(actual, expected);
        }
        glUseProgram(clear);
        glUniform1ui(glGetUniformLocation(clear, "uSlotCount"), 64);
        dispatch(1);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[1]);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof slots, slots.data());
        ASSERT_TRUE(std::ranges::all_of(slots, [](auto v) { return v == 0; }));
    }
    ASSERT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    glUseProgram(0);
    glDeleteBuffers(3, buffers);
    glDeleteProgram(sum);
    glDeleteProgram(clear);
}
