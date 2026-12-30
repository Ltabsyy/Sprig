// SPDX-License-Identifier: MIT
#pragma once
#include "images.hpp"
#include "editor.hpp"
#include "layout.hpp"
#include "eui/dsl_app.h"
#include "eui/platform.h"
#include <chrono>
#include <filesystem>

namespace components { struct InputStyle; }
struct GLFWcursor;

namespace sprig {
using std::string;
using std::vector;
using std::to_string;
using Ui = eui::Ui;
using Color = eui::Color;
using Action = std::function<void()>;
namespace fs = std::filesystem;
constexpr Color rgb(unsigned c,float a=1) {
    return {float((c>>16)&255)/255,float((c>>8)&255)/255,float(c&255)/255,a};
}
constexpr Color white=rgb(0xffffff),clear=rgb(0,0);
constexpr Color alpha(Color c,float opacity){return {c.r,c.g,c.b,opacity};}
struct Palette {
    Color surface, paper, canvas, ink, gray, line, track;
    Color green, mint, primary, red, danger;
};
constexpr Palette lightPalette{
    white,rgb(0xf5f8f6),rgb(0xf0f4f2),rgb(0x1c3028),rgb(0x607369),rgb(0xe2ebe5),rgb(0xc1d1c8),
    rgb(0x0d7650),rgb(0xddf1e7),rgb(0x107851),rgb(0xbc393d),rgb(0xb6353a)
};
constexpr Palette darkPalette{
    rgb(0x161b19),rgb(0x1e2522),rgb(0x0d110f),rgb(0xecf3ef),rgb(0xa4b7ad),rgb(0x313e38),rgb(0x4c6056),
    rgb(0x78dfb1),rgb(0x204436),rgb(0x147551),rgb(0xff9296),rgb(0xbc393d)
};
// The application has a single UI thread. A frame always uses one palette,
// including native caption glyphs, overlays, the editor and the photo viewer.
inline Palette theme=lightPalette;
using Align = eui::HorizontalAlign;
void box(Ui&,const string&,float x,float y,float w,float h,Color c,float r=0);
float measure(const string& text,float size,int weight=400);
string albumLabel(const string& text,float width,int weight,float size=14);
vector<string> wrapText(const string& text,float width,std::size_t limit=0);
void label(Ui&,const string&,const string&,float x,float y,float w,float h,float size=14,Color c=theme.ink,int weight=400,Align align=Align::Left);
void artwork(Ui&,const string&,const string& svg,float x,float y,float size,Color tint=white);
void icon(Ui&,const string&,const string&,float x,float y,float size,Color color=theme.ink);
enum Style { Normal, Selected, Primary, Danger, Soft, Disabled, QuietDanger };
struct ButtonFill { Color resting,hover,pressed; };
ButtonFill buttonFill(Style style);
void button(Ui&,const string& id,const string& glyph,const string& text,float x,float y,float w,float h,Action,Style style=Normal,Align align=Align::Center);
components::InputStyle inputStyle();
void slider(Ui&,const string& id,float x,float y,float w,float value,std::function<void(float)> change);
double now();
float wheel(const core::ScrollEvent&,float step);
struct Tab {
    static constexpr float zoomStep=1.18f;
    string path;
    std::shared_ptr<const vector<Photo>> list;
    int index=-1, turns=0;
    std::shared_ptr<const Library::View> origin;
    float zoom=1, dx=0, dy=0;
    bool info=false;
    double previewUntil=0;
    double galleryOffset=0; // Fractional thumbnail steps from the selected photo.
    void reset(float scale=1){ zoom=scale; dx=dy=0; previewUntil=0; }
    void preview(){ previewUntil=now()+.12; }
};
struct Options {
    string profile, snapshot;
    vector<string> files, folders;
    bool properties=false, continuous=false, edit=false;
};
enum class Modal { None, Settings, AlbumMenu, RenameAlbum, Exclusions, ExcludeMany, Remove, Unsaved, Date };
enum class Tool { Move, Crop, Pen, Mosaic };
struct Crop {
    float x=0,y=0,w=0,h=0;
    explicit operator bool() const {return w>=1 && h>=1;}
};

struct WindowFrame {
    struct Area {
        float x=0, y=0, w=0, h=0;
        bool contains(float px,float py) const {return px>=x && px<x+w && py>=y && py<y+h;}
    };
    static constexpr float buttonWidth=46, buttonHeight=38, barHeight=60;
    Area side, controls, sortTools, zoomTools;
    bool modal=false;
    void* native=nullptr;
    int hot=0, pressed=0;
    WindowFrame();
    ~WindowFrame();
    WindowFrame(const WindowFrame&)=delete;
    WindowFrame& operator=(const WindowFrame&)=delete;
    bool fullscreen() const {return bool(saved);}
    bool setFullscreen(bool enable);
    bool lostMonitor() const;
    bool pointerActivity();
    void updateCursor(Ui&);
    float inset() const {return native?3*buttonWidth:0;}
    void paint(Ui&,float width);
private:
    struct Placement;
    std::unique_ptr<Placement> saved;
};

struct Sprig {
    explicit Sprig(Options);
    ~Sprig();
    void compose(Ui&,const eui::Screen&);
    void sidebar(Ui&);
    void albumList(Ui&);
    void sidebarSplitter(Ui&);
    void hover(const string& id,bool over);
    void hint(Ui&,const string& source,const string& text);
    void showHint(Ui&,const string& text,float center,float top,float bottom,bool beside=false);
    void showAlbumMenu(int id,float x,float y);
    void confirmExclusion(Ui&);
    void dismissDialog();
    void albumMenu(Ui&);
    void renameAlbum(Ui&);
    void excludedFolders(Ui&);
    void dialog(Ui&);
    float albumPadding() const {return width-rail<660?16.f:26.f;}
    float timelineWidth() const;
    void album(Ui&);
    void albumTitleBar(Ui&,float margin,bool showTools);
    void folderPath(Ui&,float x,float room);
    void folderMenu(Ui&,float margin);
    struct GridHint {string text; float x=0,y=0,h=0;};
    void folderCards(Ui&,const FolderGrid&,GridHint&,const std::function<void(const core::ScrollEvent&)>&);
    void followMenu(int id,float minHeight=0);
    void albumBar(Ui&,float margin,float right,int first);
    void openCalendar();
    void calendar(Ui&);
    void viewer(Ui&);
    void fullscreen(bool enable);
    void tabsBar(Ui&);
    void viewerActions(Ui&,float y,float right);
    void canvas(Ui&,float w,float h,float top);
    void properties(Ui&,float panel,float h);
    void gallery(Ui&,float top,float h);
    void tools(Ui&,float footerY,float right);
    void welcome(Ui&,bool files);
    void notice(string);
    void key(const eui::KeyEvent&);
    void saveSettings();
    void loadSettings();
    void toggleSide();
    void applyFilter();
    void changeOrder(Order value);
    void browse(int id,bool favorites,bool keepQuery=false);
    void backToAlbum();
    AlbumPosition& albumPosition();
    void scrollTo(float y);
    void pick(bool folder);
    void receive(const vector<string>& paths);
    void drop(const eui::FileDropEvent& event){
        if(modal==Modal::None) check([this,paths=event.paths]{receive(paths);});
    }
    // EUI consumes drops on interactive nodes before the global handler.
    auto dropHandler(){return [this](const auto& e,const auto&){drop(e);};}
    void open(Tab tab);
    void syncExclusions(std::uint64_t previous);
    void activate(int n);
    void closeTab(int n);
    void selectPhoto(int index);
    void favorite();
    bool isFavorite() const;
    void check(Action next);
    bool closing();
    void edit();
    bool save();
    void finish();
    void rotate(int n);
    void zoom(float factor,float x=0,float y=0);
    void actualPixels(){tab().reset(1/(fit*dpi));}
    void undo(bool redo);
    void applyCrop();
    void setTool(Tool);
    Tab& tab(){return tabs[active];}
    bool dirty()const {return editing && (editor.dirty() || bool(selection));}
    WindowFrame frame;
    Options options;
    Preferences prefs;
    Library library;
    Images images;
    float width=0,height=0,rail=0,dpi=1,folderScroll=0;
    struct {
        GLFWcursor* cursor=nullptr;
        bool hot=false, pressed=false, moved=false, active=false;
        float origin=0, grab=0;
        double lastClick=0;
    } split;
    struct {
        vector<float> offsets;
        std::uint64_t revision=0;
        string hot;
        float arrowX=0, natural=0;
        bool expanded=false, menu=false;
    } tree;
    bool viewing=false;
    int root=0;
    bool favorites=false, focusSearch=false;
    string query, message;
    double expires=0;
    Modal modal=Modal::None;
    bool revealRoot=false;
    vector<int> ancestors;
    float albumMenuX=0, albumMenuY=0, exclusionsScroll=0;
    Folder managedFolder;
    string albumName;
    bool focusAlbumName=false, excludeSiblings=false;
    double hoverSince=0;
    Action after;
    Layout grid;
    int columns=1, jump=-1;
    std::uint64_t lastRevision=~std::uint64_t{0},filterRevision=0;
    AlbumPosition searchPosition;
    struct PathMenu {
        string hot;
        int target=0;
        float scroll=0, anchorX=0, minHeight=0;
        bool open=false;
        void preview(int id,float x){
            if(target!=id) scroll=0;
            open=true;
            minHeight=0;
            target=id;
            anchorX=x;
        }
        void hover(const string& id,bool over){
            if(over) hot=id;
            else if(hot==id) hot.clear();
        }
    } pathMenu;
    float scroll=0,viewH=0;
    string datePrefix, hovered, flash;
    float dateScroll=0;
    double highlightEnd=0;
    vector<Tab> tabs;
    int active=-1, firstTab=0, gifFrame=0;
    double gifTime=0, lastClick=0;
    float infoScroll=0, fit=1;
    struct {float zoom=1, dx=0, dy=0;} windowedView;
    bool editing=false;
    Tool tool=Tool::Move;
    Editor editor;
    Texture edited;
    bool changed=false;
    std::uint64_t generation=0;
    Crop selection, start;
    float startX=0,startY=0,brush=20;
    int handles=0;
    std::uint32_t paint=0xea5142;
};
} // namespace sprig
