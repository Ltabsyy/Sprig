// SPDX-License-Identifier: MIT
#include "app.hpp"

#ifdef _WIN32
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#endif
#include <GLFW/glfw3.h>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

namespace sprig {
struct WindowFrame::Placement {
    GLFWwindow* window=nullptr;
    int x=0,y=0,w=0,h=0,cursor=GLFW_CURSOR_NORMAL;
    double hideAt=0;
    bool hiddenWindow=false;
#ifdef _WIN32
    WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
#else
    bool maximized=false;
#endif
};

namespace {
constexpr double cursorDelay=1.5;

GLFWmonitor* currentMonitor(int x,int y,int w,int h){
    auto best=glfwGetPrimaryMonitor();
    // Wayland deliberately does not expose global window coordinates.
    if(glfwGetPlatform()==GLFW_PLATFORM_WAYLAND) return best;
    int count=0;
    auto monitors=glfwGetMonitors(&count);
    long long most=0;
    for(int i=0;i<count;++i){
        const auto* mode=glfwGetVideoMode(monitors[i]);
        if(!mode) continue;
        int left=0,top=0;
        glfwGetMonitorPos(monitors[i],&left,&top);
        const int dw=std::min(x+w,left+mode->width)-std::max(x,left);
        const int dh=std::min(y+h,top+mode->height)-std::max(y,top);
        if(dw>0 && dh>0 && 1LL*dw*dh>most){
            most=1LL*dw*dh;
            best=monitors[i];
        }
    }
    return best;
}
}

bool WindowFrame::setFullscreen(bool enable){
    if(enable==fullscreen()) return true;
#ifdef _WIN32
    if(pressed && GetCapture()==native) ReleaseCapture();
#endif
    hot=pressed=0;
    if(enable){
        auto* window=glfwGetCurrentContext();
        if(!window) return false;
        auto state=std::make_unique<Placement>();
        state->window=window;
        state->cursor=glfwGetInputMode(window,GLFW_CURSOR);
        // Attaching a monitor can show even a hidden GLFW window. Keep the
        // fullscreen canvas and input behavior inside its existing drawable.
        if(!glfwGetWindowAttrib(window,GLFW_VISIBLE)){
            state->hiddenWindow=true;
            state->hideAt=now()+cursorDelay;
            saved=std::move(state);
            return true;
        }
        if(glfwGetPlatform()!=GLFW_PLATFORM_WAYLAND) glfwGetWindowPos(window,&state->x,&state->y);
        glfwGetWindowSize(window,&state->w,&state->h);
        auto monitor=currentMonitor(state->x,state->y,state->w,state->h);
        const auto* mode=monitor?glfwGetVideoMode(monitor):nullptr;
        if(!mode || state->w<=0 || state->h<=0) return false;
#ifdef _WIN32
        if(!GetWindowPlacement(glfwGetWin32Window(window),&state->placement)) return false;
#else
        state->maximized=glfwGetWindowAttrib(window,GLFW_MAXIMIZED)==GLFW_TRUE;
#endif
        // The native frame procedure must see the new state during the
        // synchronous size and hit-test messages sent by the transition.
        saved=std::move(state);
        glfwSetWindowMonitor(window,monitor,0,0,mode->width,mode->height,mode->refreshRate);
        if(!glfwGetWindowMonitor(window)){
            setFullscreen(false);
            return false;
        }
        saved->hideAt=now()+cursorDelay;
    }else{
        auto state=std::move(saved);
        auto* window=state->window;
        glfwSetInputMode(window,GLFW_CURSOR,state->cursor);
        if(state->hiddenWindow) return true;
        // GLFW automatically detaches a window when its monitor disappears.
        if(glfwGetWindowMonitor(window))
            glfwSetWindowMonitor(window,nullptr,state->x,state->y,state->w,state->h,GLFW_DONT_CARE);
#ifdef _WIN32
        // GLFW assumes a standard title bar when calculating the outer rect.
        // Restore the actual placement, including the pre-maximize bounds.
        SetWindowPlacement(glfwGetWin32Window(window),&state->placement);
#else
        if(state->maximized) glfwMaximizeWindow(window);
#endif
    }
    return true;
}
bool WindowFrame::lostMonitor() const {
    return saved && !saved->hiddenWindow && !glfwGetWindowMonitor(saved->window);
}
bool WindowFrame::pointerActivity(){
    if(!saved) return false;
    const bool hidden=!saved->hideAt;
    if(hidden) glfwSetInputMode(saved->window,GLFW_CURSOR,saved->cursor);
    saved->hideAt=now()+cursorDelay;
    // Only recompose to restart the timer when waking from idle.
    return hidden;
}
bool WindowFrame::cursorVisible() const {return !saved || saved->hideAt>now();}
void WindowFrame::updateCursor(Ui& u){
    if(!saved || !saved->hideAt) return;
    if(now()>=saved->hideAt){
        glfwSetInputMode(saved->window,GLFW_CURSOR,GLFW_CURSOR_HIDDEN);
        saved->hideAt=0;
    }else{
        u.rect("cursor.wait").size(1,1).color(clear).onTimer(.2f,[]{app::requestUpdate();}).build();
    }
}
} // namespace sprig

#ifdef _WIN32
namespace sprig {
namespace {
constexpr UINT_PTR frameId=1;
constexpr int buttons[]={HTMINBUTTON,HTMAXBUTTON,HTCLOSE};

bool isButton(int part){
    return part==HTMINBUTTON || part==HTMAXBUTTON || part==HTCLOSE;
}

void fitMaximized(HWND window,RECT& client){
    const UINT dpi=GetDpiForWindow(window);
    client.top+=GetSystemMetricsForDpi(SM_CYSIZEFRAME,dpi)+GetSystemMetricsForDpi(SM_CXPADDEDBORDER,dpi);
    MONITORINFO monitor{sizeof monitor};
    if(!GetMonitorInfoW(MonitorFromRect(&client,MONITOR_DEFAULTTONEAREST),&monitor)) return;
    RECT visible{};
    if(IntersectRect(&visible,&client,&monitor.rcWork)) client=visible;

    // On the monitor with an auto-hidden taskbar keep its activation strip free.
    APPBARDATA bar{sizeof bar};
    if(!(SHAppBarMessage(ABM_GETSTATE,&bar)&ABS_AUTOHIDE)) return;
    for(UINT edge=ABE_LEFT;edge<=ABE_BOTTOM;++edge){
        bar.uEdge=edge;
        bar.rc=monitor.rcMonitor;
        if(!SHAppBarMessage(ABM_GETAUTOHIDEBAREX,&bar)) continue;
        switch(edge){
            case ABE_TOP: ++client.top; break;
            case ABE_LEFT: ++client.left; break;
            case ABE_RIGHT: --client.right; break;
            case ABE_BOTTOM: --client.bottom; break;
        }
    }
}

// Use the very same logical rectangles as EUI. Native cursor coordinates are
// signed physical pixels, including for monitors to the left of the primary.
int hitTest(HWND window,const WindowFrame& frame,POINT p){
    RECT client{};
    GetClientRect(window,&client);
    if(!PtInRect(&client,p)) return HTNOWHERE;
    const float scale=GetDpiForWindow(window)/96.f;
    float x=p.x/scale,y=p.y/scale,right=(client.right-p.x)/scale;
    if(y<5 && !IsZoomed(window)){
        if(x<12) return HTTOPLEFT;
        if(right<=12) return HTTOPRIGHT;
        return HTTOP;
    }
    if(y<WindowFrame::buttonHeight){
        for(int i=2;i>=0;--i)
            if(right<=(3-i)*WindowFrame::buttonWidth) return buttons[i];
    }
    if(y>=WindowFrame::barHeight || frame.modal ||
       frame.side.contains(x,y) || frame.controls.contains(x,y) ||
       frame.sortTools.contains(x,y) || frame.zoomTools.contains(x,y)) return HTCLIENT;
    return HTCAPTION;
}

void highlight(WindowFrame& frame,int part){
    int next=isButton(part)?part:0;
    if(next!=frame.hot){
        frame.hot=next;
        app::requestUpdate();
    }
}

LRESULT CALLBACK frameProc(HWND window,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data){
    auto& frame=*reinterpret_cast<WindowFrame*>(data);
    if(frame.fullscreen() && msg!=WM_NCDESTROY){
        if(msg==WM_NCHITTEST) return HTCLIENT;
        return DefSubclassProc(window,msg,wp,lp);
    }
    POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
    switch(msg){
    case WM_NCCALCSIZE:{
        // Preserve the system sizing borders on both sides and the bottom.
        auto& client=wp?reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0]:*reinterpret_cast<RECT*>(lp);
        LONG top=client.top;
        DefSubclassProc(window,msg,wp,lp);
        client.top=top;
        if(IsZoomed(window)) fitMaximized(window,client);
        return 0;
    }
    case WM_SYSCOMMAND:
        // GLFW normally suppresses the Alt key menu. Preserve Alt+Space.
        if((wp&0xfff0)==SC_KEYMENU && lp==VK_SPACE)
            return DefWindowProcW(window,msg,wp,lp);
        break;
    case WM_NCHITTEST:{
        ScreenToClient(window,&p);
        int part=hitTest(window,frame,p);
        if(part!=HTNOWHERE) return part;
        break;
    }
    case WM_NCMOUSEMOVE:
        if(!frame.pressed){
            if(isButton(int(wp)) && !frame.hot){
                TRACKMOUSEEVENT track{sizeof track,TME_LEAVE|TME_NONCLIENT,window,0};
                TrackMouseEvent(&track);
            }
            highlight(frame,int(wp));
        }
        break; // Let the shell handle the HTMAXBUTTON hover for Snap Layouts.
    case WM_NCMOUSELEAVE:
        if(!frame.pressed) highlight(frame,0);
        break;
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        if(isButton(int(wp))){
            SetCapture(window);
            frame.pressed=frame.hot=int(wp);
            app::requestUpdate();
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
        if(frame.pressed){
            highlight(frame,hitTest(window,frame,p)==frame.pressed?frame.pressed:0);
            return 0;
        }
        highlight(frame,0);
        break;
    case WM_NCLBUTTONUP:
    case WM_LBUTTONUP:
        if(frame.pressed){
            if(msg==WM_NCLBUTTONUP) ScreenToClient(window,&p);
            int down=frame.pressed;
            bool activate=hitTest(window,frame,p)==down;
            frame.pressed=frame.hot=0;
            if(GetCapture()==window) ReleaseCapture();
            app::requestUpdate();
            if(activate){
                // SC_CLOSE still goes through Sprig's regular unsaved edits guard.
                WPARAM command=down==HTCLOSE?SC_CLOSE:down==HTMINBUTTON?SC_MINIMIZE:
                    IsZoomed(window)?SC_RESTORE:SC_MAXIMIZE;
                SendMessageW(window,WM_SYSCOMMAND,command,0);
            }
            return 0;
        }
        break;
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        if(frame.pressed){
            frame.pressed=frame.hot=0;
            app::requestUpdate();
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window,frameProc,id);
        frame.native=nullptr;
        break;
    }
    return DefSubclassProc(window,msg,wp,lp);
}
} // namespace

WindowFrame::WindowFrame(){
    auto context=glfwGetCurrentContext();
    if(!context) return;
    HWND window=glfwGetWin32Window(context);
    if(!window || !SetWindowSubclass(window,frameProc,frameId,reinterpret_cast<DWORD_PTR>(this))) return;
    native=window;
    // DWMWA_BORDER_COLOR / DWMWA_COLOR_NONE. Unsupported on older Windows.
    constexpr COLORREF none=0xfffffffe;
    DwmSetWindowAttribute(window,34,&none,sizeof none);
    RECT outer{};
    POINT origin{};
    GetWindowRect(window,&outer);
    ClientToScreen(window,&origin);
    // Shed the original non-client top inset before the first visible frame.
    SetWindowPos(window,nullptr,0,0,outer.right-outer.left,outer.bottom-origin.y,
                 SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
}
WindowFrame::~WindowFrame(){
    if(native) RemoveWindowSubclass(static_cast<HWND>(native),frameProc,frameId);
}

void WindowFrame::paint(Ui& u,float width){
    if(!native) return;
    const bool zoomed=IsZoomed(static_cast<HWND>(native));
    const char* glyphs[]={
        "M3 8.5h10",
        zoomed?"M3.5 5.5h7v7h-7z M5.5 5.5v-2h7v7h-2":"M3.5 3.5h9v9h-9z",
        "M3 3l10 10M13 3L3 13"
    };
    for(int i=0;i<3;++i){
        string id="frame."+to_string(i);
        float x=width-(3-i)*buttonWidth;
        bool hover=hot==buttons[i],down=hover && pressed==hot;
        if(hover){
            const auto fill=buttonFill(i==2?QuietDanger:Normal);
            box(u,id+".bg",x,0,buttonWidth,buttonHeight,down?fill.pressed:fill.hover);
        }
        string svg=R"(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 16 16"><path fill="none" stroke="white" stroke-width="1.1" d=")";
        svg+=glyphs[i];
        svg+=R"("/></svg>)";
        artwork(u,id,svg,x+(buttonWidth-16)/2,(buttonHeight-16)/2,16,hover && i==2?theme.red:theme.ink);
    }
}
} // namespace sprig
#else
namespace sprig {
WindowFrame::WindowFrame()=default;
WindowFrame::~WindowFrame()=default;
void WindowFrame::paint(Ui&,float){}
} // namespace sprig
#endif
