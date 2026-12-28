// The editor without a screen, driven from a pipe. This file is the window:
// the functions of GLFW the editor and ImGui's GLFW backend call, on a
// surfaceless EGL context. Everything above it is the code of `lpt2d` itself,
// run_app and its loop included; ImGui is compiled with its test hooks, which
// say where each widget is.
//
// Each line read from stdin is one command; the loop then runs the frames it
// takes and one line of JSON answers with the state of the editor. drive.py
// speaks to it.

#include "app.h"
#include "export.h"
#include "serialize.h"

#include <EGL/egl.h>
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

struct GLFWwindow {
    int width = 0, height = 0;
    double x = -1, y = -1;
    std::set<int> keys;
    std::set<int> lost; // modifiers whose release went to somebody else: GLFW takes them for held, the system does not
    bool french = false; // the letters and the digit row of an AZERTY keyboard; qwerty else
    bool closing = false;
    void* user = nullptr;
    std::string title, clipboard;
    GLFWcursorposfun on_move = nullptr;
    GLFWcursorenterfun on_enter = nullptr;
    GLFWmousebuttonfun on_button = nullptr;
    GLFWscrollfun on_wheel = nullptr;
    GLFWkeyfun on_key = nullptr;
    GLFWcharfun on_char = nullptr;
    GLFWwindowfocusfun on_focus = nullptr;
    GLFWdropfun on_drop = nullptr;
};

namespace {

constexpr int kLargest = 4096; // the surface; the window is a corner of it

struct Item {
    ImGuiID id = 0;
    std::string label, window;
    ImRect shown;
    int flags = 0;
};

struct Driver {
    GLFWwindow window;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    Clock::time_point start = Clock::now();

    std::vector<Item> items; // of the frame last drawn
    int items_frame = -1;

    // The command under way.
    json answer;
    bool busy = false;
    int frames_left = 0;
    bool until_idle = false;
    double idle_deadline = 0, began = 0, first_picture = -1;
    double quiet_since = -1;
    Clock::time_point frame_began;
    bool in_frame = false;
    std::vector<double> frame_ms;
    json gl_errors = json::array();
    std::map<std::string, Shot> marks;

    App* app() { return static_cast<App*>(window.user); }
};
Driver d;

double seconds() { return std::chrono::duration<double>(Clock::now() - d.start).count(); }

void GLAPIENTRY on_gl_message(GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* text, const void*) {
    if ((type == GL_DEBUG_TYPE_ERROR || severity == GL_DEBUG_SEVERITY_HIGH) && d.gl_errors.size() < 20) d.gl_errors.push_back(text);
}

// What the digit row types on a French keyboard, without Shift. With Shift it types the digits.
const char* const kFrenchRow[] = {"à", "&", "é", "\"", "'", "(", "-", "è", "_", "ç"};

// GLFW's codes are ASCII, and name the place a key has on a qwerty keyboard.
int swapped(int key) {
    static const std::map<int, int> places = {{'A', 'Q'}, {'Q', 'A'}, {'Z', 'W'}, {'W', 'Z'}, {'M', ';'}};
    const auto at = places.find(key);
    return d.window.french && at != places.end() ? at->second : key;
}

int held() {
    const auto down = [](int left, int right) { return (d.window.keys.contains(left) && !d.window.lost.contains(left)) || d.window.keys.contains(right); };
    return (down(GLFW_KEY_LEFT_CONTROL, GLFW_KEY_RIGHT_CONTROL) ? GLFW_MOD_CONTROL : 0) |
           (down(GLFW_KEY_LEFT_SHIFT, GLFW_KEY_RIGHT_SHIFT) ? GLFW_MOD_SHIFT : 0) |
           (down(GLFW_KEY_LEFT_ALT, GLFW_KEY_RIGHT_ALT) ? GLFW_MOD_ALT : 0) |
           (down(GLFW_KEY_LEFT_SUPER, GLFW_KEY_RIGHT_SUPER) ? GLFW_MOD_SUPER : 0);
}

int key_code(const std::string& name) {
    if (name.size() == 1) return swapped(std::toupper((unsigned char)name[0]));
    static const std::map<std::string, int> codes = {
        {"ctrl", GLFW_KEY_LEFT_CONTROL}, {"shift", GLFW_KEY_LEFT_SHIFT}, {"super", GLFW_KEY_LEFT_SUPER}, {"alt", GLFW_KEY_LEFT_ALT}, {"esc", GLFW_KEY_ESCAPE},
        {"enter", GLFW_KEY_ENTER}, {"tab", GLFW_KEY_TAB}, {"space", GLFW_KEY_SPACE}, {"del", GLFW_KEY_DELETE},
        {"backspace", GLFW_KEY_BACKSPACE}, {"home", GLFW_KEY_HOME}, {"end", GLFW_KEY_END}, {"up", GLFW_KEY_UP},
        {"down", GLFW_KEY_DOWN}, {"left", GLFW_KEY_LEFT}, {"right", GLFW_KEY_RIGHT}, {"f1", GLFW_KEY_F1}, {"f2", GLFW_KEY_F2}};
    const auto at = codes.find(name);
    return at == codes.end() ? GLFW_KEY_UNKNOWN : at->second;
}

json names(const Selection& selection) {
    json out = json::array();
    for (const ObjectRef& ref : selection.items) out.push_back(ref.group.empty() ? ref.id : ref.group + "/" + ref.id);
    return out;
}

double resident_mb() {
    std::ifstream in("/proc/self/statm");
    long total = 0, resident = 0;
    in >> total >> resident;
    return resident * 4096 / 1e6;
}

const char* const kActions[] = {"", "press", "move", "drag handle", "drag frame", "box", "transform", "place", "measure", "erase"};
const char* const kPrompts[] = {"", "open", "compare", "save as", "version", "export", "save preset", "unsaved", "rename", "trash"};
const char* const kTabs[] = {"scene", "lamps", "look", "shot"};

json state() {
    App& app = *d.app();
    std::string fault;
    if (validate_scene(app.scene(), &fault)) fault = look_fault(app.doc.shot.look);
    const Vec2 centre = app.view.camera.center;
    json out = {{"title", d.window.title}, {"file", app.doc.path}, {"modified", app.doc.modified()},
                {"fault", fault}, {"can_undo", app.doc.can_undo()}, {"can_redo", app.doc.can_redo()},
                {"selection", names(app.selection)}, {"linked", names(app.linked)},
                {"hovered", app.pointer.hovered.id}, {"group", app.editing_group}, {"tool", tool_name(app.tool)},
                {"action", kActions[app.pointer.action]}, {"tab", kTabs[(int)app.tab]}, {"material", app.material},
                {"inspected", app.inspected_material}, {"prompt", kPrompts[app.prompt.kind]}, {"prompt_text", app.prompt.text},
                {"prompt_error", app.prompt.error}, {"message", app.message}, {"message_is_error", app.message_is_error},
                {"hidden", app.visibility.hidden}, {"solo", app.visibility.solo ? app.visibility.solo->name() : ""},
                {"comparing", app.comparison.path}, {"free_view", app.free_view}, {"paused", app.options.preview.paused},
                {"view", {app.view.origin.x, app.view.origin.y, app.view.size.x, app.view.size.y}},
                {"camera", {centre.x, centre.y, app.view.camera.zoom}},
                {"objects", app.scene().shapes.size() + app.scene().lights.size() + app.scene().groups.size()},
                {"materials", app.scene().materials.size()},
                {"picture", {app.preview.width(), app.preview.height()}}, {"rays", app.preview.rays()},
                {"complete", app.preview.complete()}, {"exporting", app.preview.rendering_final()},
                {"typing", ImGui::GetIO().WantTextInput}, {"resident_mb", resident_mb()}, {"time", seconds()}};
    return out;
}

// Widgets by what is written on them, or (a combo and a colour do not tell) by their ids from their
// window down: lamp|##row, a number as $1.
json find(const std::string& what) {
    json out = json::array();
    std::set<ImGuiID> ids;
    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        ImGuiID id = window->ID;
        std::istringstream parts(what);
        for (std::string part; std::getline(parts, part, '|');) {
            if (part.size() > 1 && part[0] == '$') { // a number pushed as an id
                const int number = std::stoi(part.substr(1));
                id = ImHashData(&number, sizeof number, id);
            } else {
                id = ImHashStr(part.c_str(), 0, id);
            }
        }
        ids.insert(id);
    }
    for (const Item& item : d.items) {
        const std::string visible = item.label.substr(0, item.label.find("##"));
        if (item.label != what && (visible.empty() || visible != what) && !ids.contains(item.id)) continue;
        out.push_back({{"label", item.label}, {"window", item.window}, {"flags", item.flags},
                       {"rect", {item.shown.Min.x, item.shown.Min.y, item.shown.Max.x, item.shown.Max.y}},
                       {"visible", item.shown.GetWidth() > 1 && item.shown.GetHeight() > 1}});
    }
    return out;
}

void screenshot(const std::string& path) {
    const int w = d.window.width, h = d.window.height;
    std::vector<uint8_t> up((size_t)w * h * 3), down(up.size());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, up.data());
    for (int y = 0; y < h; ++y) std::copy_n(up.begin() + (size_t)(h - 1 - y) * w * 3, (size_t)w * 3, down.begin() + (size_t)y * w * 3);
    std::string error;
    if (!export_png(path, down.data(), w, h, SaveMode::Replace, &error)) d.answer["error"] = error;
}

// Carry out `line`; what takes frames leaves how many in the driver.
void obey(const std::string& line) {
    GLFWwindow& w = d.window;
    App& app = *d.app();
    std::istringstream in(line);
    std::string verb, rest;
    in >> verb;
    const auto tail = [&] {
        std::getline(in >> std::ws, rest);
        return rest;
    };
    d.answer = json::object();
    d.frames_left = 1;
    if (verb == "move") {
        in >> w.x >> w.y;
        w.on_move(&w, w.x, w.y);
    } else if (verb == "down" || verb == "up") {
        int button = 0;
        in >> button;
        w.on_button(&w, button, verb == "down" ? GLFW_PRESS : GLFW_RELEASE, held());
    } else if (verb == "wheel") {
        double y = 0;
        in >> y;
        w.on_wheel(&w, 0, y);
    } else if (verb == "press" || verb == "release") {
        const int key = key_code(tail());
        const bool down = verb == "press";
        const int before = held(); // what X tells with the event of a modifier
        w.lost.erase(key);
        if (down) w.keys.insert(key);
        else w.keys.erase(key);
        w.on_key(&w, key, 0, down ? GLFW_PRESS : GLFW_RELEASE, before);
        const bool chord = w.keys.contains(GLFW_KEY_LEFT_CONTROL) || w.keys.contains(GLFW_KEY_LEFT_ALT);
        const bool digit = key >= '0' && key <= '9' && (!w.french || w.keys.contains(GLFW_KEY_LEFT_SHIFT));
        const bool typed = digit || (!w.french && (key == '.' || key == '-'));
        if (down && typed && !chord) w.on_char(&w, (unsigned)key);
    } else if (verb == "lose") { // the window manager's shortcut: its keys go down here and come up there
        std::istringstream names(tail());
        std::set<int> keys;
        for (std::string name; names >> name;) {
            const int key = key_code(name);
            const int before = held();
            w.lost.erase(key); // pressed again after an earlier time
            w.keys.insert(key);
            w.on_key(&w, key, 0, GLFW_PRESS, before);
            keys.insert(key);
        }
        w.lost = keys;
    } else if (verb == "keyboard") {
        w.french = tail() == "french";
    } else if (verb == "type") {
        for (const char c : tail()) w.on_char(&w, (unsigned char)c);
        d.frames_left = 2;
    } else if (verb == "size") {
        in >> w.width >> w.height;
        w.width = std::clamp(w.width, 1, kLargest);
        w.height = std::clamp(w.height, 1, kLargest);
        d.frames_left = 3;
    } else if (verb == "close") {
        w.closing = true;
    } else if (verb == "drop") {
        tail();
        const char* path = rest.c_str();
        w.on_drop(&w, 1, &path);
    } else if (verb == "frames") {
        in >> d.frames_left;
    } else if (verb == "idle") { // until nothing is left to do: the picture finished, the edit an undo step
        double limit = 30;
        in >> limit;
        d.until_idle = true;
        d.quiet_since = -1;
        d.idle_deadline = seconds() + limit;
    } else {
        d.frames_left = 0;
        if (verb == "find") d.answer["found"] = find(tail());
        else if (verb == "items") {
            json all = json::array();
            for (const Item& item : d.items)
                if (!item.label.empty() && item.shown.GetWidth() > 1 && item.shown.GetHeight() > 1)
                    all.push_back({item.label, item.window, {item.shown.Min.x, item.shown.Min.y, item.shown.Max.x, item.shown.Max.y}});
            d.answer["items"] = all;
        } else if (verb == "shot") screenshot(tail());
        else if (verb == "picture") {
            const auto pixels = app.preview.pixels();
            export_png(tail(), pixels.data(), app.preview.width(), app.preview.height());
        } else if (verb == "write") { // the document as it is in memory
            std::string error;
            if (!save_shot_json(app.doc.shot, tail(), &error)) d.answer["error"] = error;
        } else if (verb == "mark") d.marks[tail()] = app.doc.shot;
        else if (verb == "same") d.answer["same"] = d.marks.at(tail()) == app.doc.shot;
        else if (verb == "place") { // where an object is on the screen
            const std::string id = tail();
            for_each_placed(app.scene(),
                [&](const ObjectRef& ref, const Traced& traced) {
                    if (ref.id != id) return;
                    json points = json::array();
                    for (const auto& contour : shape_curve(traced).contours)
                        for (const Vec2 p : contour) points.push_back({app.view.to_screen(p).x, app.view.to_screen(p).y});
                    d.answer["points"] = points;
                },
                [&](const ObjectRef& ref, const Light& light) {
                    if (ref.id != id) return;
                    json points = json::array();
                    for (const auto& contour : light_curve(light).contours)
                        for (const Vec2 p : contour) points.push_back({app.view.to_screen(p).x, app.view.to_screen(p).y});
                    d.answer["points"] = points;
                });
        } else if (verb != "state") d.answer["error"] = "unknown command: " + verb;
    }
}

void finish_command() {
    json out = state();
    if (d.answer.is_object()) out.update(d.answer);
    double worst = 0, sum = 0;
    for (const double ms : d.frame_ms) worst = std::max(worst, ms), sum += ms;
    out["frames"] = d.frame_ms.size();
    out["worst_ms"] = worst;
    out["mean_ms"] = d.frame_ms.empty() ? 0 : sum / (double)d.frame_ms.size();
    out["took_s"] = seconds() - d.began;
    out["first_picture_s"] = d.first_picture;
    out["gl_errors"] = d.gl_errors;
    d.gl_errors = json::array();
    std::cout << out.dump(-1, ' ', false, json::error_handler_t::replace) << std::endl;
    d.busy = false;
}

// Called where the editor would take events from the system.
void take_events() {
    ImGui::GetCurrentContext()->TestEngineHookItems = true;
    if (d.in_frame) {
        glFinish();
        for (GLenum error; (error = glGetError()) != GL_NO_ERROR;) d.gl_errors.push_back("glGetError " + std::to_string(error));
        d.frame_ms.push_back(1000 * std::chrono::duration<double>(Clock::now() - d.frame_began).count());
        const App& app = *d.app();
        if (d.first_picture < 0 && app.preview.rays() > 0) d.first_picture = seconds() - d.began;
        if (d.until_idle) {
            const double now = seconds();
            const bool busy = app.preview.rendering_final() || !app.pending_export.path.empty() ||
                              (!app.preview.complete() && !app.options.preview.paused && !app.render_failed) ||
                              (app.comparison.active() && !app.reference.complete());
            if (busy) d.quiet_since = -1;
            else if (d.quiet_since < 0) d.quiet_since = now;
            if ((!busy && now - d.quiet_since > 0.4) || now > d.idle_deadline) {
                d.until_idle = false;
                d.answer["idle"] = !busy;
                d.answer["finished_s"] = busy ? now - d.began : d.quiet_since - d.began;
                d.frames_left = 0;
            } else if (!busy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        } else {
            --d.frames_left;
        }
    } else { // the first of all: the editor has started
        d.frames_left = 2;
        d.busy = true;
        d.answer = json::object();
    }
    while (d.until_idle || d.frames_left <= 0) {
        if (d.until_idle) break;
        if (d.busy) finish_command();
        std::string line;
        if (!std::getline(std::cin, line)) {
            d.app()->quit = true;
            break;
        }
        d.busy = true;
        d.frame_ms.clear();
        d.first_picture = -1;
        d.began = seconds();
        obey(line);
    }
    d.in_frame = true;
    d.frame_began = Clock::now();
}

} // namespace

// ─── What ImGui says of its widgets ─────────────────────────────────────

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& box, const ImGuiLastItemData*) {
    if (d.items_frame != ctx->FrameCount) {
        d.items.clear();
        d.items_frame = ctx->FrameCount;
    }
    ImRect shown = box;
    shown.ClipWith(ctx->CurrentWindow->ClipRect);
    d.items.push_back({id, {}, ctx->CurrentWindow->Name, shown, 0});
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
    for (auto item = d.items.rbegin(); item != d.items.rend(); ++item)
        if (item->id == id) {
            item->label = label ? label : "";
            item->flags = flags;
            return;
        }
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

// ─── The window ─────────────────────────────────────────────────────────

extern "C" {

int glfwInit() { return GLFW_TRUE; }
void glfwTerminate() {
    eglMakeCurrent(d.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(d.display);
}
void glfwWindowHint(int, int) {}

GLFWwindow* glfwCreateWindow(int width, int height, const char* title, GLFWmonitor*, GLFWwindow*) {
    d.window.width = width;
    d.window.height = height;
    d.window.title = title;
    d.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(d.display, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API)) return nullptr;
    const EGLint wanted[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8,
                             EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config;
    EGLint count = 0;
    if (!eglChooseConfig(d.display, wanted, &config, 1, &count) || count == 0) return nullptr;
    const EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK,
                              EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    const EGLint size[] = {EGL_WIDTH, kLargest, EGL_HEIGHT, kLargest, EGL_NONE};
    d.context = eglCreateContext(d.display, config, EGL_NO_CONTEXT, version);
    d.surface = eglCreatePbufferSurface(d.display, config, size);
    return d.context == EGL_NO_CONTEXT || d.surface == EGL_NO_SURFACE ? nullptr : &d.window;
}
void glfwDestroyWindow(GLFWwindow*) {}

void glfwMakeContextCurrent(GLFWwindow*) {
    eglMakeCurrent(d.display, d.surface, d.surface, d.context);
    const auto listen = (PFNGLDEBUGMESSAGECALLBACKPROC)eglGetProcAddress("glDebugMessageCallback");
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    listen(on_gl_message, nullptr);
}

void glfwSwapInterval(int) {}
void glfwSwapBuffers(GLFWwindow*) { glFlush(); }
void glfwPollEvents() { take_events(); }
void glfwWaitEventsTimeout(double) { take_events(); }
void glfwPostEmptyEvent() {}
double glfwGetTime() { return seconds(); }

int glfwWindowShouldClose(GLFWwindow* w) { return w->closing; }
void glfwSetWindowShouldClose(GLFWwindow* w, int value) { w->closing = value; }
void glfwSetWindowTitle(GLFWwindow* w, const char* title) { w->title = title; }
void glfwGetWindowSize(GLFWwindow* w, int* width, int* height) { *width = w->width, *height = w->height; }
void glfwGetFramebufferSize(GLFWwindow* w, int* width, int* height) { *width = w->width, *height = w->height; }
void glfwGetWindowContentScale(GLFWwindow*, float* x, float* y) { *x = *y = 1; }
int glfwGetWindowAttrib(GLFWwindow*, int attribute) { return attribute == GLFW_FOCUSED || attribute == GLFW_VISIBLE; }
void glfwSetWindowUserPointer(GLFWwindow* w, void* user) { w->user = user; }
void* glfwGetWindowUserPointer(GLFWwindow* w) { return w->user; }

int glfwGetInputMode(GLFWwindow*, int) { return GLFW_CURSOR_NORMAL; }
void glfwSetInputMode(GLFWwindow*, int, int) {}
int glfwGetKey(GLFWwindow* w, int key) { return w->keys.contains(key) ? GLFW_PRESS : GLFW_RELEASE; }
const char* glfwGetKeyName(int key, int) {
    if (!d.window.french) return nullptr;
    if (key >= '0' && key <= '9') return kFrenchRow[key - '0'];
    static std::string name;
    if ((key < 'A' || key > 'Z') && key != ';') return nullptr;
    name = key == ';' ? "m" : std::string(1, key == 'M' ? ',' : (char)std::tolower(swapped(key)));
    return name.c_str();
}
int glfwGetError(const char**) { return GLFW_NO_ERROR; }
void glfwGetCursorPos(GLFWwindow* w, double* x, double* y) { *x = w->x, *y = w->y; }
void glfwSetCursorPos(GLFWwindow*, double, double) {}
GLFWcursor* glfwCreateStandardCursor(int) { return reinterpret_cast<GLFWcursor*>(&d); }
void glfwDestroyCursor(GLFWcursor*) {}
void glfwSetCursor(GLFWwindow*, GLFWcursor*) {}
const char* glfwGetClipboardString(GLFWwindow*) { return d.window.clipboard.c_str(); }
void glfwSetClipboardString(GLFWwindow*, const char* text) { d.window.clipboard = text; }

GLFWerrorfun glfwSetErrorCallback(GLFWerrorfun) { return nullptr; }
GLFWmonitorfun glfwSetMonitorCallback(GLFWmonitorfun) { return nullptr; }
GLFWcursorposfun glfwSetCursorPosCallback(GLFWwindow* w, GLFWcursorposfun f) { return std::exchange(w->on_move, f); }
GLFWcursorenterfun glfwSetCursorEnterCallback(GLFWwindow* w, GLFWcursorenterfun f) { return std::exchange(w->on_enter, f); }
GLFWmousebuttonfun glfwSetMouseButtonCallback(GLFWwindow* w, GLFWmousebuttonfun f) { return std::exchange(w->on_button, f); }
GLFWscrollfun glfwSetScrollCallback(GLFWwindow* w, GLFWscrollfun f) { return std::exchange(w->on_wheel, f); }
GLFWkeyfun glfwSetKeyCallback(GLFWwindow* w, GLFWkeyfun f) { return std::exchange(w->on_key, f); }
GLFWcharfun glfwSetCharCallback(GLFWwindow* w, GLFWcharfun f) { return std::exchange(w->on_char, f); }
GLFWwindowfocusfun glfwSetWindowFocusCallback(GLFWwindow* w, GLFWwindowfocusfun f) { return std::exchange(w->on_focus, f); }
GLFWdropfun glfwSetDropCallback(GLFWwindow* w, GLFWdropfun f) { return std::exchange(w->on_drop, f); }

} // extern "C"
