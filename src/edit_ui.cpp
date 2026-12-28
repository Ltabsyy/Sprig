// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "diagnostics.hpp"
#include <GLFW/glfw3.h>
#include <cmath>

namespace sprig {
namespace {
std::pair<int,int> outputSize(const Bitmap& image,const Crop& selection){
    if(!selection) return {image.width,image.height};
    return {std::min(image.width-int(selection.x),int(std::ceil(selection.w))),
            std::min(image.height-int(selection.y),int(std::ceil(selection.h)))};
}
}
void Sprig::edit(){
    if(active<0 || editing) return;
    fullscreen(false);
    auto& p=images.current;
    if(!p.bitmap || !p.texture){notice("请先等待图片载入");return;}
    auto ext=fs::u8path(p.path).extension().u8string();
    for(auto& c:ext) if(c>='A'&&c<='Z') c+=32;
    if(ext==".gif" || ext==".svg" || p.bitmap.width!=p.info.width || p.bitmap.height!=p.info.height){
        notice("动图、矢量图和缩小的预览仅供查看");return;
    }
    try {editor.reset(p.bitmap);}catch(...){notice("内存不足，无法编辑");return;}
    tab().turns=0;tab().reset();selection={};editing=true;changed=true;
    SPRIG_LOG("editor.start");
    tool=Tool::Crop;
}
void Sprig::finish(){
    SPRIG_LOG("editor.end");
    selection={}; editing=false; editor.reset(); edited.reset();changed=false;
    if(active>=0) tab().reset();
}
bool Sprig::save(){
    if(!editing) return false;
    applyCrop();
    if(selection) return false;
    auto original=fs::u8path(tab().path);
    eui::platform::FileDialogOptions d;
    d.parent=glfwGetCurrentContext(); d.prompt="保存 PNG 副本";
    d.allowedExtensions={"png"}; d.filterName="PNG";
    d.defaultFileName=original.stem().u8string()+"-编辑.png";
    d.initialDirectory=original.parent_path().u8string();
    auto result=eui::platform::saveFileDialog(d);
    if(!result.selected()){
        if(result.status==eui::platform::FileDialogStatus::Failed) notice("无法打开系统保存窗口");
        return false;
    }
    auto dest=fs::u8path(result.paths.front());
    if(!dest.has_extension()) dest+=".png";
    SPRIG_LOG("editor.save.begin");
    if(!savePngCopy(editor.image(),dest.u8string())){
        SPRIG_LOG("editor.save.failed");
        notice("保存失败，请使用可写目录下尚不存在的 PNG 文件名");return false;
    }
    SPRIG_LOG("editor.save.end");
    finish(); library.refresh(); notice("已保存副本  ·  "+dest.filename().u8string()); return true;
}
void Sprig::rotate(int n){
    if(editing){
        applyCrop();
        if(selection) return;
        if(!editor.rotate(n)){notice("旋转失败，内存不足");return;}
        changed=true;
    } else {
        tab().turns=(tab().turns+n+4)%4;
        windowedView={};
    }
    tab().reset();
}
void Sprig::zoom(float factor,float x,float y){
    auto& t=tab();
    auto z=std::clamp(t.zoom*factor,.01f/std::max(1.f,fit*dpi),std::max(64.f,16/(fit*dpi)));
    t.dx=x+(t.dx-x)*z/t.zoom;
    t.dy=y+(t.dy-y)*z/t.zoom;
    t.zoom=z;
    t.previewUntil=now()+.12;
}
void Sprig::undo(bool redo){
    if(selection){if(!redo) selection={};return;}
    if(redo?editor.redo():editor.undo()){changed=true;tab().reset();}
}
void Sprig::applyCrop(){
    if(!selection) return;
    const auto [w,h]=outputSize(editor.image(),selection);
    if(!editor.crop(int(selection.x),int(selection.y),w,h)){notice("裁剪失败，请重新选择范围");return;}
    selection={};changed=true;tab().reset();
}
void Sprig::setTool(Tool t){
    if(t!=tool) applyCrop();
    if(!selection) tool=t;
}
void Sprig::tools(Ui& u,float footerY,float right){
    const bool narrow=width-rail<690;
    float x=rail+12,y=66;
    auto choose=[&](Tool t,string glyph,string title){
        const float w=narrow?38.f:t==Tool::Mosaic?96.f:78.f;
        button(u,"tool."+glyph,glyph,narrow?"":title,x,y,w,34,[this,t]{setTool(t);},tool==t?Selected:Normal);
        if(narrow) hint(u,"tool."+glyph,title);
        x+=w+3;
    };
    choose(Tool::Move,"move","移动"); choose(Tool::Crop,"crop","裁剪");
    choose(Tool::Pen,"pen","涂鸦"); choose(Tool::Mosaic,"grid","马赛克");
    box(u,"tool.div",x+4,y+7,1,20,theme.line);
    x+=12;
    button(u,"undo","undo","",x,y,34,34,[this]{undo(false);},editor.canUndo()||selection?Normal:Disabled);
    button(u,"redo","redo","",x+38,y,34,34,[this]{undo(true);},editor.canRedo()&&!selection?Normal:Disabled);
    button(u,"turn.l","rotate","",x+76,y,34,34,[this]{rotate(1);});
    hint(u,"undo",selection?"清除选区":"撤销");
    hint(u,"redo","重做");
    hint(u,"turn.l","顺时针旋转");
    button(u,"cancel.edit","","取消",width-187,y,62,34,[this]{check([]{});},Soft);
    button(u,"save","check","保存副本",width-118,y,106,34,[this]{save();},Primary);
    float left=rail+14;
    if(!narrow || tool==Tool::Crop || tool==Tool::Move){
        const auto [w,h]=outputSize(editor.image(),selection);
        const string size=(narrow?"":"输出  ")+to_string(w)+" × "+to_string(h);
        label(u,"size",size,left,footerY,narrow?104:148,34,13,theme.gray);
        left+=narrow?124:174;
        box(u,"size.div",left-14,footerY+7,1,20,theme.line);
    }
    right-=12;
    const bool compact=right-left<420;
    if(tool==Tool::Crop){
        button(u,"crop.apply","","应用裁剪",left,footerY,90,34,[this]{applyCrop();},selection?Selected:Disabled);
        label(u,"crop.desc",narrow?"回车确认":compact?"拖动选区，回车确认，Esc 清除":"拖动选取范围，回车确认，Esc 清除选区",
              left+100,footerY,right-left-100,34,13,theme.gray);
    } else if(tool==Tool::Move){
        label(u,"move.desc",narrow?"拖动平移，滚轮缩放":"拖动平移，滚轮缩放。按住中键可随时移动画布。",left,footerY,right-left,34,13,theme.gray);
    } else {
        if(tool==Tool::Pen){
            for(auto c:{0xea5142u,0xffbd34u,0x18ad74u,0x2981edu,0x192626u,0xffffffu}){
                string id="color"+to_string(c);
                u.rect(id).position(left,footerY+6).size(21,21).radius(11).color(rgb(c)).border(c==paint?2.5f:1.f,c==paint?theme.green:theme.line)
                    .onClick([this,c]{paint=c;}).build();
                left+=compact?25:29;
            }
        }
        const bool showWidth=right-left>=166;
        if(showWidth) label(u,"brush.width","笔宽",left+6,footerY,39,34,13,theme.gray);
        left+=showWidth?53:15;
        const float length=std::min(124.f,right-left-63);
        slider(u,"brush",left,footerY+17,length,(brush-2)/98,[this](float v){brush=std::round(2+v*98);});
        label(u,"brush.size",to_string(int(brush))+" px",left+12+length,footerY,51,34,13,theme.gray);
    }
}
} // namespace sprig
