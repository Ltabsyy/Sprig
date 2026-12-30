// SPDX-License-Identifier: MIT
#include "platform.hpp"
#include "profile.hpp"
#include "codec.hpp"
#include "core/render/render_backend.h"
#include "eui/platform.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <filesystem>
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cmath>
#ifdef _WIN32
#include <shlobj.h>
#include <shellapi.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#else
#include <sys/stat.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace sprig {
namespace fs=std::filesystem;
#ifdef _WIN32
static std::string folder(REFKNOWNFOLDERID id) {
    PWSTR p=nullptr;
    if(FAILED(SHGetKnownFolderPath(id,0,nullptr,&p))) return {};
    std::string result=fs::path(p).u8string();
    CoTaskMemFree(p);
    return result;
}
#endif
void startupError(const std::string& message){
#ifdef _WIN32
    MessageBoxW(nullptr,fs::u8path(message).c_str(),L"枝头 Sprig",MB_OK|MB_ICONERROR);
#else
    std::fprintf(stderr,"%s\n",message.c_str());
#endif
}
std::string defaultProfile(){
    fs::path executable;
#ifdef _WIN32
    std::wstring buffer(32768,L'\0');
    auto n=GetModuleFileNameW(nullptr,buffer.data(),DWORD(buffer.size()));
    if (n && n<buffer.size()) executable=buffer.substr(0,n);
#elif defined(__APPLE__)
    std::uint32_t count=0;
    _NSGetExecutablePath(nullptr,&count);
    std::vector<char> buffer(count);
    if (!_NSGetExecutablePath(buffer.data(),&count)) executable=fs::path(buffer.data()).lexically_normal();
#else
    std::error_code ec;
    executable=fs::read_symlink("/proc/self/exe",ec);
#endif
    return createProfileDirectory(executable.parent_path());
}
std::string picturesFolder(){
#ifdef _WIN32
    return folder(FOLDERID_Pictures);
#else
    if(auto home=std::getenv("HOME")) return (fs::path(home)/"Pictures").u8string();
    return {};
#endif
}
std::vector<std::string> arguments(int argc,char** argv){
    std::vector<std::string> result;
#ifdef _WIN32
    auto args=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(args){
        for(int i=1;i<argc;++i) result.push_back(fs::path(args[i]).u8string());
        LocalFree(args);
    }
#else
    result.assign(argv+1,argv+argc);
#endif
    return result;
}
static std::string localDate(std::time_t seconds) {
    std::tm t{};
#ifdef _WIN32
    if(localtime_s(&t,&seconds)) return {};
#else
    if(!localtime_r(&seconds,&t)) return {};
#endif
    char out[32]={};
    std::strftime(out,sizeof out,"%Y-%m-%d %H:%M:%S",&t);
    return out;
}
void fileInfo(const std::string& path,std::uint64_t& bytes,std::string& modified,std::string& created) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA a;
    if(!GetFileAttributesExW(fs::u8path(path).c_str(),GetFileExInfoStandard,&a)) return;
    auto date=[](const FILETIME& ft){
        auto ticks=(std::uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;
        return localDate(std::time_t(ticks/10000000)-11644473600LL);
    };
    modified=date(a.ftLastWriteTime); created=date(a.ftCreationTime);
    bytes=(std::uint64_t(a.nFileSizeHigh)<<32)|a.nFileSizeLow;
#else
    struct stat a{};
    if(stat(path.c_str(),&a)) return;
    bytes=a.st_size; modified=localDate(a.st_mtime);
#ifdef __APPLE__
    created=localDate(a.st_birthtimespec.tv_sec);
#endif
#endif
}
std::string humanSize(std::uint64_t bytes){
    const char* units[]={"B","KiB","MiB","GiB","TiB"};
    double n=double(bytes);
    int i=0;
    while(n>=1024 && i<4){n/=1024; ++i;}
    char out[48];
    std::snprintf(out,sizeof out,i==2?"%.2f %s":i?"%.1f %s":"%.0f %s",n,units[i]);
    return out;
}
static GLFWwindow* window=nullptr;
static bool (*mayClose)()=nullptr;
bool openFolder(const std::string& path){
    if(path.empty() || path.find('\0')!=std::string::npos) return false;
    fs::path dir;
    try {dir=fs::u8path(path);}
    catch(const std::exception&){return false;}
    std::error_code ec;
    if(!dir.is_absolute() || !fs::is_directory(dir,ec)) return false;
#ifdef _WIN32
    // EUI's Windows URL launcher uses the ANSI shell API. Pass the directory
    // directly to the wide shell API so spaces and non-ASCII names survive.
    dir.make_preferred();
    SHELLEXECUTEINFOW request{};
    request.cbSize=sizeof(request);
    request.fMask=SEE_MASK_FLAG_NO_UI;
    request.hwnd=window?glfwGetWin32Window(window):nullptr;
    request.lpVerb=L"open";
    request.lpFile=dir.c_str();
    request.nShow=SW_SHOWNORMAL;
    return ShellExecuteExW(&request)!=FALSE;
#else
    return eui::platform::openUrl(dir.u8string());
#endif
}
float scaleFactor(){
    float x=1,y=1;
    if(window) glfwGetWindowContentScale(window,&x,&y);
    return (x+y)*.5f;
}
std::pair<float,float> cursorPosition(){
    double x=0,y=0;
    int w=0,h=0,pw=0,ph=0;
    glfwGetCursorPos(window,&x,&y);
    glfwGetWindowSize(window,&w,&h);
    glfwGetFramebufferSize(window,&pw,&ph);
    const float dpi=scaleFactor();
    return {float(x)*pw/std::max(1,w)/dpi,float(y)*ph/std::max(1,h)/dpi};
}
bool ctrlDown(){
#ifdef __APPLE__
    return glfwGetKey(window,GLFW_KEY_LEFT_SUPER)||glfwGetKey(window,GLFW_KEY_RIGHT_SUPER);
#else
    return glfwGetKey(window,GLFW_KEY_LEFT_CONTROL)||glfwGetKey(window,GLFW_KEY_RIGHT_CONTROL);
#endif
}
std::string boldFont(){
#ifdef _WIN32
    auto path=fs::u8path(folder(FOLDERID_Fonts))/"msyhbd.ttc";
    std::error_code ec;
    if(fs::is_regular_file(path,ec)) return path.u8string();
#endif
    return {};
}
void windowLimits(){
    if(!window) return;
    static float last=0;
    int width,height,pixels,h;
    glfwGetWindowSize(window,&width,&height);
    glfwGetFramebufferSize(window,&pixels,&h);
    if(width<1 || pixels<1) return;
#ifdef _WIN32
    struct WindowIcons {
        UINT dpi=0;
        HICON handles[2]{};
        ~WindowIcons(){for(auto icon:handles) if(icon) DestroyIcon(icon);}
    };
    static WindowIcons icons;
    auto handle=glfwGetWin32Window(window);
    const auto currentDpi=GetDpiForWindow(handle);
    if(icons.dpi!=currentDpi){
        icons.dpi=currentDpi;
        for(int i:{ICON_SMALL,ICON_BIG}){
            int edge=GetSystemMetricsForDpi(i==ICON_SMALL?SM_CXSMICON:SM_CXICON,currentDpi);
            // LR_SHARED can return a differently sized, previously cached icon.
            auto icon=static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),L"IDI_APP_ICON",IMAGE_ICON,edge,edge,0));
            if(icon){
                SendMessageW(handle,WM_SETICON,i,LPARAM(icon));
                if(icons.handles[i]) DestroyIcon(icons.handles[i]);
                icons.handles[i]=icon;
            }
        }
    }
#endif
    float ratio=scaleFactor()*width/pixels;
    if(std::abs(ratio-last)<.01f) return;
    bool first=last==0;last=ratio;
    glfwSetWindowSizeLimits(window,int(720*ratio),int(485*ratio),GLFW_DONT_CARE,GLFW_DONT_CARE);
    if(first && glfwGetPrimaryMonitor()){
        int x,y,w,screenH;
        glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(),&x,&y,&w,&screenH);
#ifdef _WIN32
        // GLFW's decorated size helpers include the removed title bar. Measure
        // the real insets so the initial client area stays centered and in view.
        auto hwnd=glfwGetWin32Window(window);
        RECT outer{},client{};
        POINT origin{};
        if(GetWindowRect(hwnd,&outer) && GetClientRect(hwnd,&client) && ClientToScreen(hwnd,&origin)){
            int extraW=outer.right-outer.left-client.right,extraH=outer.bottom-outer.top-client.bottom;
            width=std::min(width,w-std::max(28,extraW));
            height=std::min(height,screenH-std::max(int(24*ratio),extraH));
            if(width>0 && height>0){
                SetWindowPos(hwnd,nullptr,x+(w-width)/2-(origin.x-outer.left),y+(screenH-height)/2-(origin.y-outer.top),
                             width+extraW,height+extraH,SWP_NOACTIVATE|SWP_NOZORDER);
                return;
            }
        }
#endif
        width=std::min(width,w-28);
        height=std::min(height,screenH-int(54*ratio));
        if(width>0 && height>0){
            glfwSetWindowSize(window,width,height);
            if(glfwGetPlatform()!=GLFW_PLATFORM_WAYLAND)
                glfwSetWindowPos(window,x+(w-width)/2,y+(screenH-height+int(30*ratio))/2);
        }
    }
}
void setupWindow(bool (*closeRequest)()){
    window=glfwGetCurrentContext();
    mayClose=closeRequest;
    if(!window) return;
    glfwSetWindowCloseCallback(window,[](GLFWwindow* w){
        if(mayClose && !mayClose()) glfwSetWindowShouldClose(w,GLFW_FALSE);
    });
}
void quit(){ if(window) glfwSetWindowShouldClose(window,GLFW_TRUE); glfwPostEmptyEvent(); }
bool snapshot(const std::string& path){
    int w=0,h=0;
    glfwGetFramebufferSize(window,&w,&h);
    if(w<=0 || h<=0 || std::uint64_t(w)*h>64000000) return false;
    // A hidden surface has no reliable front buffer. Read EUI's completed
    // OpenGL cache directly so even a discarded swap cannot erase the shot.
    auto* backend=core::render::activeRenderBackend();
    const auto& frame=core::render::lastRenderFrameStats();
    const bool cached=backend && frame.usedRenderCache &&
                      frame.framebufferWidth==w && frame.framebufferHeight==h;
    if(!cached && !glfwGetWindowAttrib(window,GLFW_VISIBLE)) return false;
    Bitmap image{w,h,std::vector<unsigned char>(std::size_t(w)*h*4)};
    GLint read=0,draw=0,old=0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
    if(cached) backend->beginRenderCacheFrame(w,h,{});
    else glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
    glGetIntegerv(GL_READ_BUFFER,&old);
    glReadBuffer(cached?GL_COLOR_ATTACHMENT0:GL_FRONT);
    glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,image.rgba.data());
    glReadBuffer(old);
    if(cached) backend->endRenderCacheFrame();
    glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
    for(int y=0;y<h/2;y++){
        auto row=image.rgba.begin()+y*w*4;
        std::swap_ranges(row,row+w*4,image.rgba.begin()+(h-1-y)*w*4);
    }
    for(std::size_t i=3;i<image.rgba.size();i+=4) image.rgba[i]=255;
    return savePngCopy(image,path);
}
} // namespace sprig
