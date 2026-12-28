// The window and the frame loop.

#include "app.h"

#include "export.h"
#include "widgets.h"

#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>

namespace {

void set_title(App& app) {
    const Shot& shot = app.doc.shot;
    std::string title = shot.name.empty() ? "untitled" : shot.name;
    if (!app.doc.path.empty()) title += "  (" + app.doc.path + ")";
    if (app.doc.modified()) title += " *";
    title += "  -  lpt2d";
    if (title == app.title) return;
    glfwSetWindowTitle(app.window, title.c_str());
    app.title = std::move(title);
}

void frame(App& app) {
    ImGuiIO& io = ImGui::GetIO();
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    // Layout: menu bar on top, status bar at the bottom, the tools on the left, the panel on the right, the
    // viewport in what is left. Its size is in whole pixels: a free view is rendered at exactly that size.
    draw_menu_bar(app);
    const float top = ImGui::GetFrameHeight();
    const float status = std::floor(ImGui::GetFrameHeight() + 6 * app.dpi);
    const float tools = std::floor(42 * app.dpi);
    const float panel = app.options.panel ? std::floor(std::min(400 * app.dpi, 0.5f * io.DisplaySize.x)) : 0.0f;
    app.view.origin = {tools, top};
    app.view.size = {std::max(io.DisplaySize.x - panel - tools, 1.0f), std::max(io.DisplaySize.y - top - status, 1.0f)};
    // Take the strip out of the margins first, leaving room for the frame's label above.
    app.frame_area = app.view.size * 0.9f;
    draw_strip(app);
    app.frame_area.y = std::min(app.frame_area.y, std::max(0.9f * app.view.size.y, app.view.size.y - 52 * app.dpi));
    if (app.prompt.browsing_shots()) app.thumbnails.cancel(); // visible browser tiles take priority
    // The frame view shows the frame, whatever becomes of the window or of the frame (once it is let go of).
    if (!app.free_view && app.pointer.action != Pointer::DragFrame)
        app.view.camera.fit(frame_bounds(app.doc.shot), app.frame_area.x, app.frame_area.y);
    draw_tool_bar(app, top, io.DisplaySize.y - status, tools);
    if (app.options.panel) draw_side_panel(app, top, io.DisplaySize.y - status, panel);
    draw_status_bar(app, status);
    draw_stats_window(app);
    draw_shortcuts_window(app);
    draw_context_menus(app);
    const bool prompting = app.prompt.kind != Prompt::None;
    draw_prompt(app);

    // Whoever turns to the picture has done with the field they were typing in: it keeps what was typed and
    // lets go of the keyboard. ImGui does this for a left click, but not for the wheel and the other buttons.
    const bool turned = io.MouseWheel != 0.0f || ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
    if (io.WantTextInput && turned && !io.WantCaptureMouse) ImGui::SetWindowFocus(nullptr);

    // Input. Edits made above and here change the shot in place; the document turns them into undo steps.
    if (!prompting) handle_shortcuts(app);
    app.selection.prune(app.scene());
    app.visibility.prune(app.scene());
    if (!find_group(app.scene(), app.editing_group)) app.editing_group.clear();
    Scene filtered;
    const Scene* outlined = &app.scene();
    if (!app.visibility.hidden.empty()) {
        filtered = visible_scene(app.scene(), Visibility{app.visibility.hidden, std::nullopt});
        outlined = &filtered;
    }
    if (!app.preview.rendering_final() && !prompting && app.prompt.kind == Prompt::None) {
        if (app.comparison.active()) update_comparison(app);
        else update_viewport(app, *outlined);
    }
    app.selection.prune(app.scene());
    app.doc.settle(ImGui::GetTime(), app.editing());
    if (!app.shares.empty()) { // measured on another shot than this one: no longer its shares
        Shot measured = app.shares_of;
        measured.look = app.doc.shot.look;
        measured.name = app.doc.shot.name;
        if (!(measured == app.doc.shot)) app.shares.clear();
    }

    // Render a step of the frame, then draw it under the interface.
    if (app.visibility.solo) filtered = visible_scene(app.scene(), app.visibility);
    update_preview(app, app.visibility.solo ? filtered : *outlined);

    draw_live_tile(app);
    draw_viewport(app, *outlined);
    ImGui::Render();
    int width, height;
    glfwGetFramebufferSize(app.window, &width, &height);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(app.window);
    set_title(app);
    // Background work uses independent renderers, one small submission between frames.
    if (app.thumbnails.render_one()) glfwPostEmptyEvent();
    if (app.comparison.active() && !app.render_failed && !app.preview.rendering_final() && !app.prompt.browsing_shots()) {
        const Preview& preview = app.preview;
        const bool pending = !app.reference.complete();
        if (!try_render(app, "Comparison", [&] {
                app.reference.step(preview.requested_size(), app.frame,
                                   preview.free() ? std::optional(preview.image_bounds()) : std::nullopt);
            })) {
            end_comparison(app);
        } else if (pending || !app.reference.complete()) {
            glfwPostEmptyEvent();
        }
    }
}

} // namespace

void say(App& app, std::string message, bool error) {
    app.message = std::move(message);
    app.message_is_error = error;
    app.message_at = ImGui::GetTime();
}

bool try_render(App& app, const char* action, const std::function<void()>& render) {
    try {
        render();
        return true;
    } catch (const std::exception& e) {
        say(app, std::string(action) + " failed: " + e.what(), true);
        return false;
    }
}

void update_preview(App& app, const Scene& scene) {
    app.render_failed = !try_render(app, "Render", [&] {
        app.preview.update(app.doc.shot, scene, app.frame, app.options.preview,
                           app.free_view ? std::optional<FreeView>(free_view_of(app)) : std::nullopt);
    });
    app.options.preview.tried_look.reset();
    if (app.render_failed) {
        app.preview.invalidate();
        app.preview.cancel_final();
        app.pending_export = {};
        return;
    }
    // Also a frame with nothing to trace, complete as soon as it was requested.
    if (app.pending_export.path.empty() || app.preview.rendering_final()) return;
    const auto [path, mode, confirmed] = std::exchange(app.pending_export, {});
    const auto pixels = app.preview.take_final();
    const Canvas& canvas = app.doc.shot.canvas;
    std::string error;
    if (mode == SaveMode::Replace && (!confirmed || file_stamp(path) != confirmed))
        say(app, "Export cancelled: the destination changed on disk. Export again to confirm replacement.", true);
    else if (built_in_shot(path)) say(app, "Built-in shots are read-only. Choose another destination.", true);
    else if (pixels.empty()) say(app, "Export failed: no image", true);
    else if (!export_png(path, pixels.data(), canvas.width, canvas.height, mode, &error)) say(app, "Export failed: " + error, true);
    else say(app, "Exported " + path);
}

// ─── Keys ───────────────────────────────────────────────────────────────

// Of the backend, which leaves it out of its header.
ImGuiKey ImGui_ImplGlfw_KeyToImGuiKey(int key, int scancode);

namespace {

// Which modifiers are held is what the system says with every event. The backend asks GLFW instead, which
// remembers what went down and never came up when a window manager took the rest of its own shortcut: after
// Super+A no Ctrl+Z would be one until Super is pressed again. What is held along with Super is the window
// manager's too.
void set_modifiers(int held) {
    if (held & GLFW_MOD_SUPER) held = 0;
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, held & GLFW_MOD_CONTROL);
    io.AddKeyEvent(ImGuiMod_Shift, held & GLFW_MOD_SHIFT);
    io.AddKeyEvent(ImGuiMod_Alt, held & GLFW_MOD_ALT);
}

int modifier_of(int key) {
    switch (key) {
    case GLFW_KEY_LEFT_CONTROL: case GLFW_KEY_RIGHT_CONTROL: return GLFW_MOD_CONTROL;
    case GLFW_KEY_LEFT_SHIFT: case GLFW_KEY_RIGHT_SHIFT: return GLFW_MOD_SHIFT;
    case GLFW_KEY_LEFT_ALT: case GLFW_KEY_RIGHT_ALT: return GLFW_MOD_ALT;
    case GLFW_KEY_LEFT_SUPER: case GLFW_KEY_RIGHT_SUPER: return GLFW_MOD_SUPER;
    default: return 0;
    }
}

// GLFW names a key by its place on an American keyboard. A letter or a sign is the key that types it, so that
// Ctrl+Z is where Z is; the digit row is the digits on every keyboard, whatever it types without Shift.
int key_as_typed(int key, int scancode) {
    if ((key >= GLFW_KEY_0 && key <= GLFW_KEY_9) || key > GLFW_KEY_GRAVE_ACCENT) return key;
    const char* name = glfwGetKeyName(key, scancode);
    if (!name || !name[0] || name[1]) return key;
    const char typed = (char)std::toupper((unsigned char)name[0]);
    return std::isupper((unsigned char)typed) || std::strchr("`-=[]\\,;'./", typed) ? typed : key; // GLFW's codes are ASCII
}

void on_key(GLFWwindow*, int key, int scancode, int action, int held) {
    if (action == GLFW_REPEAT) return; // ImGui repeats keys itself
    ImGuiIO& io = ImGui::GetIO();
    const bool down = action == GLFW_PRESS;
    // The event of a modifier tells what was held before it.
    const int own = modifier_of(key);
    set_modifiers(down ? held | own : held & ~own);
    if (down && (held & GLFW_MOD_SUPER)) return;
    io.AddKeyEvent(ImGui_ImplGlfw_KeyToImGuiKey(key_as_typed(key, scancode), scancode), down);
}

void on_button(GLFWwindow*, int button, int action, int held) {
    set_modifiers(held);
    if (button < ImGuiMouseButton_COUNT) ImGui::GetIO().AddMouseButtonEvent(button, action == GLFW_PRESS);
}

} // namespace

int run_app(const AppConfig& config) {
    if (!glfwInit()) throw std::runtime_error("GLFW could not start (is there a display?)");
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window = glfwCreateWindow(config.width, config.height, "lpt2d", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        throw std::runtime_error("No window with an OpenGL 4.3 core context could be created");
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // the layout is fixed; nothing of it is worth a file in the working directory
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    glfwSetKeyCallback(window, on_key); // in place of the backend's
    glfwSetMouseButtonCallback(window, on_button);
    ImGui_ImplOpenGL3_Init("#version 430");

    int status = 0;
    {
        App app; // its GL objects go before the context does
        app.window = window;
        float xscale = 1.0f, yscale = 1.0f;
        glfwGetWindowContentScale(window, &xscale, &yscale);
        app.dpi = std::max(xscale, 1.0f);
        if (!io.Fonts->AddFontFromFileTTF(LPT2D_FONT_PATH, 15.0f * app.dpi)) {
            ImFontConfig font;
            font.SizePixels = 15.0f * app.dpi;
            io.Fonts->AddFontDefault(&font);
        }
        apply_style(app.dpi);

        glfwSetWindowUserPointer(window, &app);
        glfwSetDropCallback(window, [](GLFWwindow* w, int count, const char** paths) {
            App& dropped_on = *static_cast<App*>(glfwGetWindowUserPointer(w));
            if (count < 1) return;
            const std::string path = paths[0];
            if (dropped_on.prompt.kind != Prompt::None || dropped_on.preview.rendering_final()) return;
            std::string error;
            if (!open_shot(dropped_on, path, &error)) say(dropped_on, error, true);
        });

        std::string error;
        if (config.scene.empty()) {
            new_shot(app);
        } else if (!open_shot(app, config.scene, &error)) {
            std::cerr << "lpt2d: " << error << "\n";
            status = 1;
            app.quit = true;
        }

        try {
            while (!app.quit) {
                // While the frame is being traced, every pass of the loop traces more of it. Once it is
                // done nothing changes until something happens, so wait for that (and a little for
                // what follows by itself: an edit settling into an undo step, a message expiring).
                const bool tracing = app.preview.rendering_final() ||
                                     (!app.render_failed && !app.preview.complete() && !app.options.preview.paused);
                if (tracing) glfwPollEvents();
                else glfwWaitEventsTimeout(app.prompt.kind == Prompt::None ? 0.25 : 0.04);
                if (glfwWindowShouldClose(window)) {
                    glfwSetWindowShouldClose(window, GLFW_FALSE);
                    unless_modified(app, "quitting", [&app] { app.quit = true; });
                }
                frame(app);
            }
        } catch (const std::exception& e) {
            std::cerr << "lpt2d: " << e.what() << "\n";
            status = 1;
        }
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return status;
}
