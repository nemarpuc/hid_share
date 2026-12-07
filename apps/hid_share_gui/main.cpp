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

#include "paths.hpp"

#include <algorithm>
#include <filesystem>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace {

// One window per user: opening it again (from the tray) shows the open one.
// True when this process is the first.
bool first_instance() {
#ifdef _WIN32
    static_cast<void>(CreateMutexA(nullptr, FALSE, "Local\\hid_share_gui"));
    if (GetLastError() != ERROR_ALREADY_EXISTS)
        return true;
    if (const HWND open = FindWindowW(L"GLFW30", L"hid_share")) {
        ShowWindow(open, IsIconic(open) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(open);
    }
    return false;
#else
    const std::string path = (std::filesystem::path(hids::settings_dir()) / ".gui.lock").string();
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    // Kept open (and locked) until the process ends.
    return fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0;
#endif
}

// Whether this frame took any mouse or keyboard input.
bool had_input() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.MouseDelta.x != 0.0F || io.MouseDelta.y != 0.0F || io.MouseWheel != 0.0F ||
        io.MouseWheelH != 0.0F || !io.InputQueueCharacters.empty() || ImGui::IsAnyItemActive())
        return true;
    for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
        if (io.MouseDown[button] || io.MouseReleased[button])
            return true;
    }
    return false;
}

} // namespace

int main() {
    if (!first_instance())
        return 0;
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
    GLFWwindow* window = glfwCreateWindow(720, 600, "hid_share", nullptr, nullptr);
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
    auto talker = std::make_unique<gui::Talker>([] { glfwPostEmptyEvent(); });
    app.talker = talker.get();
    app.program_dir = gui::program_directory();
    // Nothing to set up: the daemon is started when it is not running.
    bool asked = false;
    // Frames still to draw without waiting for an event.
    int busy = 0;

    while (glfwWindowShouldClose(window) == GLFW_FALSE) {
        // The talker wakes the loop when the daemon has answered.
        if (busy > 0) {
            --busy;
            glfwPollEvents();
        } else if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) == GLFW_TRUE) {
            glfwWaitEvents();
        } else {
            glfwWaitEventsTimeout(0.5);
        }
        const double now = glfwGetTime();
        hids::reap_detached();
        gui::update(app, now);
        if (!asked && app.known) {
            asked = true;
            if (!app.running)
                gui::start_daemon(app, now);
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        gui::draw(app, now);
        ImGui::Render();
        // A quick click comes as press and release together; Dear ImGui takes
        // them one frame each, and what a click changed shows a frame later.
        // So after any input the next frames are drawn at once, not at the
        // next event, which may be half a second away.
        if (had_input())
            busy = 3;
        int width = 0;
        int height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        glViewport(0, 0, width, height);
        glClearColor(1.0F, 1.0F, 1.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    // Stopped while GLFW, which it wakes, is still there.
    talker.reset();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
