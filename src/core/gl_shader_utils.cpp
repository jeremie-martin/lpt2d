#include "gl_shader_utils.h"

#include "staged_file.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Binary {
    GLenum format = 0;
    std::vector<char> code;
};

std::mutex g_mutex; // sessions can be on different threads
std::map<std::string, Binary> g_binaries;

bool linked(GLuint program) {
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    return ok;
}

// Where the binary of a program is kept from one run to the next, or nowhere.
fs::path kept_at(const std::string& key) {
    const char* cache = std::getenv("XDG_CACHE_HOME");
    const char* home = std::getenv("HOME");
    fs::path folder;
    if (cache && *cache) folder = cache;
    else if (home && *home) folder = fs::path(home) / ".cache";
    else return {};
    return folder / "lpt2d" / "programs" / std::format("{:016x}", std::hash<std::string>{}(key));
}

// The file is the key, as two programs may share a hash, the format and the code.
bool read_kept(const std::string& key, Binary& binary) {
    std::ifstream in(kept_at(key), std::ios::binary);
    const std::string all{std::istreambuf_iterator<char>(in), {}};
    const size_t head = key.size() + sizeof binary.format;
    if (all.size() <= head || !all.starts_with(key)) return false;
    all.copy((char*)&binary.format, sizeof binary.format, key.size());
    binary.code.assign(all.begin() + (std::ptrdiff_t)head, all.end());
    return true;
}

// A cache: whatever goes wrong, the program is compiled next time.
void write_kept(const std::string& key, const Binary& binary) {
    const fs::path file = kept_at(key);
    if (file.empty()) return;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) return;
    // Those of shaders and drivers long gone; one still in use is compiled once more.
    const auto old = fs::file_time_type::clock::now() - std::chrono::days(30);
    for (fs::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code gone;
        const auto written = it->last_write_time(gone);
        if (!gone && written < old) fs::remove(it->path(), gone);
    }
    std::string ignored;
    write_file(file, [&](std::ostream& out) {
        out << key;
        out.write((const char*)&binary.format, sizeof binary.format);
        out.write(binary.code.data(), (std::streamsize)binary.code.size());
    }, &ignored, SaveMode::Replace);
}

// A driver may refuse what it gave another time: then it is compiled again.
GLuint from_binary(const std::string& key) {
    Binary binary;
    {
        const std::lock_guard lock(g_mutex);
        auto it = g_binaries.find(key);
        if (it == g_binaries.end()) {
            if (!read_kept(key, binary)) return 0;
            it = g_binaries.emplace(key, std::move(binary)).first;
        }
        binary = it->second;
    }
    const GLuint program = glCreateProgram();
    glProgramBinary(program, binary.format, binary.code.data(), (GLsizei)binary.code.size());
    if (linked(program)) return program;
    glDeleteProgram(program);
    clear_gl_errors();
    return 0;
}

void keep_binary(const std::string& key, GLuint program) {
    GLint size = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &size);
    if (size <= 0) return; // the driver has none to give
    Binary binary;
    binary.code.resize((size_t)size);
    glGetProgramBinary(program, size, nullptr, &binary.format, binary.code.data());
    const std::lock_guard lock(g_mutex);
    write_kept(key, binary);
    g_binaries[key] = std::move(binary);
}

} // namespace

GLuint build_gl_program(std::initializer_list<ShaderStage> stages, const char* label) {
    std::string key;
    for (const GLenum name : {GL_VENDOR, GL_RENDERER, GL_VERSION}) {
        const auto* text = reinterpret_cast<const char*>(glGetString(name));
        key += std::string(text ? text : "") + '\n';
    }
    for (const ShaderStage& stage : stages) key += std::to_string(stage.type) + '\n' + stage.source + '\0';
    if (const GLuint program = from_binary(key)) return program;

    const GLuint program = glCreateProgram();
    glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    char log[2048];
    bool compiled = true;
    for (const ShaderStage& stage : stages) {
        const GLuint shader = glCreateShader(stage.type);
        const char* source = stage.source.c_str();
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint ok = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
            std::cerr << label << " compile error:\n" << log << "\n";
            compiled = false;
        }
        glAttachShader(program, shader);
        glDeleteShader(shader); // goes with the program
    }
    if (compiled) {
        glLinkProgram(program);
        if (linked(program)) {
            keep_binary(key, program);
            return program;
        }
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        std::cerr << label << " link error:\n" << log << "\n";
    }
    glDeleteProgram(program);
    return 0;
}

ComputeLimits ComputeLimits::current() {
    ComputeLimits limits;
    glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &limits.blocks);
    glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &limits.bindings);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &limits.groups_x);
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &limits.block_bytes);
    return limits;
}

void ComputeLimits::require_storage(int count, const char* program) const {
    if (blocks < count || bindings < count)
        throw std::runtime_error(std::format(
            "{} needs {} compute storage blocks and binding points. The GPU provides {} blocks and {} binding points.",
            program, count, blocks, bindings));
}

void clear_gl_errors() {
    while (glGetError() != GL_NO_ERROR) {}
}

void check_gl(const char* what) {
    if (const GLenum error = glGetError(); error != GL_NO_ERROR)
        throw std::runtime_error(std::string(what) +
                                 (error == GL_OUT_OF_MEMORY ? ": out of memory" : " (OpenGL error " + std::to_string(error) + ")"));
}
