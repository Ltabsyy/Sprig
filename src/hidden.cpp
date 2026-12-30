// SPDX-License-Identifier: MIT
#include "platform.hpp"
#include "core/app/main_window_runtime.h"
#include "eui/detail/window_size.h"
#include <GLFW/glfw3.h>
#include <cstdio>

// EUI's GLFW entry point also supplies the framebuffer, DPI and pointer scales.
app::MainWindowMetrics windowMetrics(GLFWwindow*);

namespace sprig {
namespace {
int renderHidden(GLFWwindow* window){
    auto metrics=[window]{return windowMetrics(window);};
    const auto m=metrics();
    const auto size=app::detail::nativeWindowSize(app::initialWindowWidth(),app::initialWindowHeight(),
                                                  m.dpiScale,m.pointerScale,app::uiScale());
    glfwSetWindowSize(window,size.first,size.second);
    auto backend=core::render::createRenderBackend(window);
    if(!backend || !backend->initialize()) return 1;

    // Use EUI's normal frame loop without the first-frame show callback.
    app::AppRunner runner;
    app::MainWindowRuntime runtime(runner);
    runner.resetTiming(glfwGetTime());
    int result=app::initialize(window)?0:1;
    while(!result && !glfwWindowShouldClose(window)){
        glfwPollEvents();
        if(glfwGetWindowAttrib(window,GLFW_VISIBLE) || glfwGetWindowAttrib(window,GLFW_FOCUSED) ||
           glfwGetWindowMonitor(window) || !metrics().valid()){
            std::fprintf(stderr,"Expected an invisible, unfocused window with a valid framebuffer.\n");
            result=1;
            break;
        }
        runtime.runFrame(window,*backend,metrics,glfwGetTime(),app::frameRateLimit(),true,
                         []{},[](float,bool){},[](const char*){},[]{return false;});
    }
    core::releaseInputQueue(window);
    backend->makeCurrent();
    backend->releaseRenderCache();
    core::render::ScopedRenderBackend current(*backend);
    app::shutdown();
    return result;
}
}

int runHidden(){
    core::render::initializeRenderBackendLoader();
#ifdef __APPLE__
    glfwInitHint(GLFW_COCOA_MENUBAR,GLFW_FALSE);
#endif
    if(!glfwInit()) return 1;
    glfwWindowHint(GLFW_FOCUSED,GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW,GLFW_FALSE);
    core::window::WindowCreateRequest request;
    request.visible=false;
    request.width=app::initialWindowWidth();
    request.height=app::initialWindowHeight();
    request.title=app::windowTitle();
    auto* window=static_cast<GLFWwindow*>(core::window::createWindow(request));
    const int result=window?renderHidden(window):1;
    core::window::destroyWindow(window);
    glfwTerminate();
    return result;
}
} // namespace sprig
