// SPDX-License-Identifier: MIT
//
// hid_share_gui: shows what the daemon reports, switches by button and records
// shortcuts. Closing it leaves the daemon running.
#include "app.hpp"
#include "look.hpp"

#include "process.hpp"

#include <GLFW/glfw3.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>

int main() {
    if (glfwInit() == GLFW_FALSE)
        return 1;
#ifdef __APPLE__
    const char* shader_version = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#else
    const char* shader_version = "#version 130";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#endif
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    GLFWwindow* window =
        glfwCreateWindow(720, 560, "hid_share " HID_SHARE_VERSION, nullptr, nullptr);
    if (window == nullptr) {
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    float scale = 1.0F;
    float scale_y = 1.0F;
    glfwGetWindowContentScale(window, &scale, &scale_y);
    gui::look::setup(std::clamp(scale, 1.0F, 4.0F));
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(shader_version);

    gui::App app;
    app.program_dir = gui::program_directory();
    gui::poll(app, glfwGetTime());
    // Nothing to set up: the daemon is started when it is not running.
    if (!app.running)
        gui::start_daemon(app, glfwGetTime());

    while (glfwWindowShouldClose(window) == GLFW_FALSE) {
        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) == GLFW_TRUE) {
            glfwWaitEvents();
            continue;
        }
        glfwWaitEventsTimeout(gui::poll_seconds);
        const double now = glfwGetTime();
        if (now >= app.next_poll) {
            hids::reap_detached();
            gui::poll(app, now);
            app.next_poll = now + gui::poll_seconds;
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        gui::draw(app, now);
        ImGui::Render();
        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        glViewport(0, 0, width, height);
        glClearColor(1.0F, 1.0F, 1.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
