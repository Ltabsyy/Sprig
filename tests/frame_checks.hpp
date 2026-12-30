// SPDX-License-Identifier: MIT
#pragma once
#include "app.hpp"
#include <windows.h>
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <cmath>

namespace frame_test {
// Only send messages to this test's own GLFW window. No cursor movement,
// global input injection, or dependency on the current foreground window.
struct Window {
    HWND hwnd;
    float scale;
    RECT outer{}, client{};
    POINT origin{};

    explicit Window(float dpi):hwnd(glfwGetWin32Window(glfwGetCurrentContext())),scale(dpi){
        GetWindowRect(hwnd,&outer);
        GetClientRect(hwnd,&client);
        ClientToScreen(hwnd,&origin);
    }
    int px(float dip) const {return int(std::lround(dip*scale));}
    LPARAM screen(int x,int y) const {return MAKELPARAM(origin.x+x,origin.y+y);}
    LRESULT hit(int x,int y) const {
        return SendMessageW(hwnd,WM_NCHITTEST,0,screen(x,y));
    }
    bool coversMonitor() const {
        MONITORINFO mi{sizeof mi};
        if(!GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&mi)) return false;
        const RECT bounds{origin.x,origin.y,origin.x+client.right,origin.y+client.bottom};
        return EqualRect(&bounds,&mi.rcMonitor) && hit(1,1)==HTCLIENT &&
               hit(client.right-px(23),px(19))==HTCLIENT;
    }
    bool pressF11() const {
        return PostMessageW(hwnd,WM_KEYDOWN,VK_F11,1) &&
               PostMessageW(hwnd,WM_KEYUP,VK_F11,LPARAM(0xc0000001u));
    }
    bool clientControl(eui::Ui& ui,const char* name) const {
        // These nodes have fixed positions in the root. Layout is not yet
        // committed at compose time, so use their declared logical bounds.
        auto control=ui.find(name);
        if(!control || control->width.value<=0 || control->height.value<=0) return false;
        return hit(px(control->x+control->width.value/2),
                   px(control->y+control->height.value/2))==HTCLIENT;
    }
    bool nativeIcons() const {
        for(int size : {ICON_SMALL,ICON_BIG}){
            auto icon=reinterpret_cast<HICON>(SendMessageW(hwnd,WM_GETICON,size,0));
            ICONINFO info{};
            if(!icon || !GetIconInfo(icon,&info)) return false;
            BITMAP bitmap{};
            GetObjectW(info.hbmColor,sizeof(bitmap),&bitmap);
            if(info.hbmColor) DeleteObject(info.hbmColor);
            if(info.hbmMask) DeleteObject(info.hbmMask);
            int expected=GetSystemMetricsForDpi(size==ICON_SMALL?SM_CXSMICON:SM_CXICON,GetDpiForWindow(hwnd));
            if(bitmap.bmWidth!=expected || bitmap.bmHeight!=expected) return false;
        }
        return true;
    }
    bool clickClose() const {
        int x=client.right-px(23),y=px(19);
        if(hit(x,y)!=HTCLOSE) return false;
        SendMessageW(hwnd,WM_NCLBUTTONDOWN,HTCLOSE,screen(x,y));
        SendMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(x,y));
        return !glfwWindowShouldClose(glfwGetCurrentContext()) && GetCapture()!=hwnd;
    }
    bool doubleClickTitle() const {
        int x=px(85),y=px(55);
        return hit(x,y)==HTCAPTION &&
               PostMessageW(hwnd,WM_NCLBUTTONDBLCLK,HTCAPTION,screen(x,y));
    }
    bool maximizeButton(bool cancel=false) const {
        const int x=client.right-px(69),y=px(19);
        if(hit(x,y)!=HTMAXBUTTON) return false;
        // Queue the pair so any resizing and framebuffer changes happen
        // between frames, outside of EUI's layout and render callbacks.
        return PostMessageW(hwnd,WM_NCLBUTTONDOWN,HTMAXBUTTON,screen(x,y)) &&
               PostMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(x,cancel?px(90):y));
    }
};

class Probe {
    enum Step { initial, releasedOutside, maximizing, restoring, doubleMax, doubleRestore, done } step=initial;
    double sent=0;
public:
    bool complete() const {return step==done;}
    const char* check(const sprig::Sprig& a,eui::Ui& ui,bool interactive){
        Window w(a.dpi);
        if(!w.hwnd) return "missing GLFW Win32 handle";
        if((interactive && !IsWindowVisible(w.hwnd)) || std::abs(w.client.right-w.px(a.width))>1 ||
           std::abs(w.client.bottom-w.px(a.height))>1) return nullptr;
        if(step!=initial && sprig::now()-sent<.06) return nullptr;
        const int right=w.client.right;
        if(step==initial){
            if(!w.nativeIcons()) return "wrong small or large Windows icon resolution";
            const auto style=GetWindowLongPtrW(w.hwnd,GWL_STYLE);
            if((style&WS_OVERLAPPEDWINDOW)!=WS_OVERLAPPEDWINDOW) return "lost native frame styles";
            if(w.origin.y!=w.outer.top) return "native title still occupies space";
            if(w.hit(right/2,w.px(2))!=HTTOP || w.hit(w.px(8),w.px(2))!=HTTOPLEFT ||
               w.hit(right-w.px(8),w.px(2))!=HTTOPRIGHT) return "top resize edge and corners";
            const auto middle=w.client.bottom/2;
            if(w.hit(w.outer.left-w.origin.x+1,middle)!=HTLEFT ||
               w.hit(w.outer.right-w.origin.x-2,middle)!=HTRIGHT ||
               w.hit(right/2,w.outer.bottom-w.origin.y-2)!=HTBOTTOM) return "native resize edges";
            if(!a.prefs.collapsed && w.hit(w.px(35),w.px(30))!=HTCAPTION) return "brand drag area";
            for(auto id:{"collapse","search","sort","direction","refresh","less","more"})
                if(!w.clientControl(ui,id)) return "album controls";
            if(w.hit(right-w.px(115),w.px(19))!=HTMINBUTTON ||
               w.hit(right-w.px(23),w.px(19))!=HTCLOSE) return "minimize/close hit";
            if(w.hit(right-w.px(69),w.px(19))!=HTMAXBUTTON) return "maximize hit";
            if(!interactive){step=done;return nullptr;}
            if(!w.maximizeButton(true)) return "maximize hit for Snap";
            step=releasedOutside;
        }else if(step==releasedOutside){
            if(IsZoomed(w.hwnd) || GetCapture()==w.hwnd) return "canceled caption press";
            if(!w.maximizeButton()) return "maximize click";
            step=maximizing;
        }else if(step==maximizing){
            if(!IsZoomed(w.hwnd)) return sprig::now()-sent>2?"did not maximize":nullptr;
            MONITORINFO mi{sizeof(MONITORINFO)};
            if(!GetMonitorInfoW(MonitorFromWindow(w.hwnd,MONITOR_DEFAULTTONEAREST),&mi))
                return "missing monitor";
            auto r=mi.rcWork;
            if(w.origin.x<r.left || w.origin.y<r.top ||
               w.origin.x+right>r.right || w.origin.y+w.client.bottom>r.bottom)
                return "maximized client exceeds work area";
            if(w.hit(right/2,w.px(2))==HTTOP || !w.clientControl(ui,"search"))
                return "maximized title hit";
            if(!w.maximizeButton()) return "restore click";
            step=restoring;
        }else if(step==restoring){
            if(IsZoomed(w.hwnd)) return sprig::now()-sent>2?"did not restore":nullptr;
            if(w.origin.y!=w.outer.top || w.hit(right/2,w.px(2))!=HTTOP)
                return "frame after restore";
            if(!w.doubleClickTitle()) return "title double-click";
            step=doubleMax;
        }else if(step==doubleMax){
            if(!IsZoomed(w.hwnd)) return sprig::now()-sent>2?"double-click did not maximize":nullptr;
            if(!w.doubleClickTitle()) return "zoomed title double-click";
            step=doubleRestore;
        }else if(step==doubleRestore){
            if(IsZoomed(w.hwnd)) return sprig::now()-sent>2?"double-click did not restore":nullptr;
            step=done;
        }
        sent=sprig::now();
        return nullptr;
    }
};
} // namespace frame_test
