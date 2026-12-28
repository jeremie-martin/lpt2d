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
#include <cmath>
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

// Write the frame that has just been rendered for export.
void finish_export(App& app) {
    const std::vector<uint8_t> pixels = app.preview.take_final();
    const std::string path = std::exchange(app.export_path, {});
    if (path.empty() || pixels.empty()) return;
    const Canvas& canvas = app.doc.shot.canvas;
    const bool written = export_png(path, pixels.data(), canvas.width, canvas.height);
    say(app, (written ? "Exported " : "Cannot write ") + path, !written);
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
    // The frame view shows the frame, whatever becomes of the window or of the frame (once it is let go of).
    if (!app.free_view && app.pointer.action != Pointer::DragFrame) app.view.fit(frame_bounds(app.doc.shot));
    draw_tool_bar(app, top, io.DisplaySize.y - status, tools);
    if (app.options.panel) draw_side_panel(app, top, io.DisplaySize.y - status, panel);
    draw_status_bar(app, status);
    draw_stats_window(app);
    draw_shortcuts_window(app);
    draw_context_menus(app);
    const bool prompting = app.prompt.kind != Prompt::None;
    draw_prompt(app);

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
        if (app.options.show_held && !io.WantCaptureMouse && (ImGui::IsMouseClicked(0) || io.MouseWheel != 0))
            app.options.show_held = false;
        update_viewport(app, *outlined);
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
    try {
        if (app.visibility.solo) filtered = visible_scene(app.scene(), app.visibility);
        const Scene& rendered = app.visibility.solo ? filtered : *outlined;
        app.preview.update(app.doc.shot, rendered, app.frame, app.options.preview,
                           app.free_view ? std::optional<FreeView>(free_view_of(app)) : std::nullopt);
    } catch (const std::runtime_error& e) {
        if (!app.preview.ready()) throw; // no renderer: nothing can be shown
        // The GPU cannot hold an image of this size, or the driver lost the context's work (a
        // GPU reset): say so, and the frame starts again when it can.
        app.preview.cancel_final();
        app.export_path.clear();
        say(app, std::string("Render failed: ") + e.what(), true);
    }
    // Also a frame with nothing to trace, which was whole the moment it was asked for.
    if (!app.export_path.empty() && !app.preview.rendering_final()) finish_export(app);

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
    if (app.prompt.kind != Prompt::Open) app.thumbnails.cancel();
    else if (app.thumbnails.render_one()) glfwPostEmptyEvent();
}

} // namespace

void say(App& app, std::string message, bool error) {
    app.message = std::move(message);
    app.message_is_error = error;
    app.message_at = ImGui::GetTime();
}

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
                const bool tracing = app.preview.rendering_final() || (!app.preview.complete() && !app.options.preview.paused);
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
