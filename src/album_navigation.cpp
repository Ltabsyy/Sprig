// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include "components/input.h"
#include <cmath>

namespace sprig {
namespace {
constexpr float menuWidth=326;
string leaf(const string& path){return path.substr(path.rfind('/')+1);}
string parent(const string& path){
    const auto end=path.rfind('/');
    return end==string::npos?"":path.substr(0,end);
}
}

const vector<string>& Sprig::children(const string& path) const {
    static const vector<string> empty;
    const auto& dirs=library.directories();
    const auto dir=dirs.find(path);
    return dir==dirs.end()?empty:dir->second.children;
}

void Sprig::followMenu(const string& path,float minHeight){
    pathMenu.path=path;
    pathMenu.scroll=0;
    pathMenu.minHeight=minHeight;
    if(scope.path==path) return;
    scope.path=path;
    folderPosition={};
    applyFilter(true);
}

void Sprig::albumTitleBar(Ui& u,float margin,bool showTools){
    const float end=width-frame.inset()-14;
    const float room=end-margin;
    float left=margin,right=end;
    if(showTools){
        const bool small=room<465, compact=room<590, full=room>=676;
        const bool byDate=prefs.order.key==SortKey::Modified;
        const float sortW=full?106:small?68:78, dirW=compact?32:74;
        button(u,"sort",full?(byDate?"date":"name"):"",byDate?"修改时间":"文件名",
               left,14,sortW,34,[this]{changeOrder({prefs.order.key==SortKey::Modified?SortKey::Name:SortKey::Modified,prefs.order.ascending});},Soft);
        left+=sortW+5;
        button(u,"direction",prefs.order.ascending?"ascending":"descending",compact?"":prefs.order.ascending?"升序":"降序",
               left,14,dirW,34,[this]{changeOrder({prefs.order.key,!prefs.order.ascending});},Soft);
        if(compact) hint(u,"direction",prefs.order.ascending?"升序":"降序");
        left+=dirW;
        frame.sortTools={margin,13,left-margin,36};

        const float sliderW=small?34:compact?56:full?106:72;
        const float pad=small?36:40;
        const float zoomX=end-sliderW-2*pad;
        button(u,"less","minus","",zoomX,14,30,34,[this]{changeTile(prefs.tile-16);saveSettings();});
        slider(u,"zoom",zoomX+pad,31,sliderW,(prefs.tile-32)/352.f,
               [this](float v){changeTile(32+int(std::round(v*352)));});
        button(u,"more","plus","",end-30,14,30,34,[this]{changeTile(prefs.tile+16);saveSettings();});
        right=zoomX-(small?32:38);
        button(u,"refresh","refresh","",right,14,small?30:34,34,[this]{images.retryFailed();library.refresh(root);});
        hint(u,"refresh","刷新相册");
        if(!small){
            right-=38;
            button(u,"captions","caption","",right,14,34,34,[this]{prefs.showNames=!prefs.showNames;saveSettings();},
                   prefs.showNames?Selected:Normal);
            hint(u,"captions",prefs.showNames?"隐藏文件名":"显示文件名");
        }
        frame.zoomTools={right,13,end-right,36};
        const float gap=small?7:compact?12:18;
        left+=gap;
        right-=gap;
    }
    const float sw=std::min(376.f,right-left);
    const float sx=(left+right-sw)/2;
    const bool tiny=sw<190;
    frame.controls={sx,13,sw,36};
    components::input(u,"search").position(sx,13).size(sw,36).style(inputStyle())
        .value(query).placeholder(tiny?"搜索":sw<280?"搜索照片":"搜索照片、相册或日期")
        .accessibleName("搜索照片、相册或日期").inset(tiny?28:36).fontSize(17.5f)
        .onChange([this](const string& s){query=s;applyFilter();}).build();
    icon(u,"search.icon","search",sx+(tiny?7:11),23,16,theme.gray);
    if(query.empty()){
        if(sw>=280) label(u,"search.key","Ctrl F",sx+sw-55,13,44,36,12,theme.gray,400,Align::Right);
    }else button(u,"clear","close","",sx+sw-30,16,28,29,[this]{query.clear();applyFilter();});
    if(focusSearch){u.requestFocus("search.hit");focusSearch=false;}
}

void Sprig::albumBar(Ui& u,float margin,float right,int first){
    const auto& photos=library.photos();
    const bool current=library.revision>=filterRevision;
    const float room=right-margin;
    string title=favorites?"我的收藏":"所有照片";
    for(const auto& f:library.folders()) if(root==f.id) title=f.name;

    float x=right;
    if(root){
        x-=108;
        const bool direct=scope.directOnly;
        button(u,"scope",direct?"folder":"image",direct?"仅本层":"所有图片",x,72,108,36,
               [this]{enterFolder(scope.path,!scope.directOnly);},direct?Selected:Soft);
        hint(u,"scope",direct?"切换到所有图片，包含下级文件夹":"切换到仅本层，先显示子文件夹");
        x-=12;
    }
    if(current){
        const string count=to_string(photos.size())+" 张";
        const float countWidth=measure(count,14)+4;
        x-=countWidth;
        label(u,"total",count,x,72,countWidth,36,14,theme.gray,400,Align::Right);
        x-=14;
    }
    if(!grid.grouped && prefs.order.key==SortKey::Modified && first>=0 && first<int(photos.size())){
        const bool full=room>670 || !root;
        const float w=full?132.f:34.f;
        x-=w;
        button(u,"jump","date",full?photos[first].day:"",x,73,w,34,
               [this]{datePrefix.clear();dateScroll=0;modal=Modal::Date;},Soft);
        x-=12;
    }
    if(root) folderPath(u,title,margin,x-margin);
    else label(u,"album",title,margin,65,x-margin,48,room<620?19.f:23.f,theme.ink,700);
}

void Sprig::folderPath(Ui& u,const string& title,float x,float room){
    // Keep both endpoints visible. The ellipsis also navigates to the last
    // skipped ancestor when a deep path doesn't fit in the available space.
    struct Part {string text,path;float width;};
    const float font=room<380?19.f:22.f;
    vector<Part> parts;
    auto append=[&](const string& name,string path){
        parts.push_back({name,std::move(path),measure(name,font,650)+3});
    };
    append(title,{});
    const auto& path=scope.path;
    for(size_t i=0;i<path.size();){
        const auto end=path.find('/',i);
        append(path.substr(i,end-i),path.substr(0,end));
        if(end==string::npos) break;
        i=end+1;
    }
    constexpr float arrow=24;
    float needed=0;
    for(const auto& p:parts) needed+=p.width+arrow;
    if(needed>room && parts.size()>2){
        auto hidden=parts[parts.size()-2];
        hidden.text="…";
        hidden.width=measure(hidden.text,font,650)+2;
        parts={parts.front(),hidden,parts.back()};
    }
    if(parts.size()>1){
        const float textRoom=room-parts.size()*arrow-(parts.size()>2?parts[1].width:0);
        parts.front().width=std::min(parts.front().width,std::max(textRoom*.4f,textRoom-parts.back().width));
        parts.back().width=std::min(parts.back().width,textRoom-parts.front().width);
    }else parts.front().width=std::min(parts.front().width,room-arrow);

    for(int i=0;i<int(parts.size());++i){
        const auto& part=parts[i];
        const bool current=i+1==int(parts.size());
        const string id=current?"path.current":"path.ancestor."+to_string(i);
        const float left=x-4;
        const bool previewing=pathMenu.open && pathMenu.path==part.path;
        const auto fill=buttonFill(previewing?Selected:Normal);
        u.rect(id).position(left,69).size(part.width+arrow,42).radius(8)
            .states(fill.resting,fill.hover,fill.pressed)
            .accessibleName(current?"选择文件夹 "+title+" "+path:"返回 "+part.text)
            .onHover([this,id,target=part.path,left](bool over){
                pathMenu.hover(id,over);
                if(over) pathMenu.preview(target,left);
            })
            .onMove([this,left](auto& e,auto&){
                // Even a single name can be wider than the popup.
                const float anchor=std::max(left,float(e.x)-menuWidth+40);
                if(pathMenu.anchorX==anchor) return false;
                pathMenu.anchorX=anchor;
                return pathMenu.open;
            })
            .onFileDrop([this](auto& e,auto&){drop(e);})
            .onClick([this,id,current,target=part.path,left]{
                if(!current) enterFolder(target,scope.directOnly);
                else if(library.revision>=filterRevision || pathMenu.open){
                    // A click after Escape can reopen the menu without a new enter event.
                    pathMenu.hover(id,true);
                    pathMenu.preview(target,left);
                    pathMenu.scroll=0;
                }
            }).build();
        label(u,current?"album":id+".name",part.text,x,65,part.width,48,font,
              previewing?theme.green:current?theme.ink:theme.gray,650);
        icon(u,id+".arrow",current?"down":"right",x+part.width+1,82,16,current||previewing?theme.green:theme.gray);
        x+=part.width+arrow;
    }
}

void Sprig::folderMenu(Ui& u,float margin){
    const auto& list=children(pathMenu.path);
    const bool up=!pathMenu.path.empty();
    const float y=110,w=std::min(menuWidth,width-margin-20);
    const float x=std::clamp(pathMenu.anchorX,margin-4,width-w-12);
    const float row=40, top=up?53.f:8.f;
    const float body=std::min({std::max(1.f,float(list.size()))*row,320.f,height-y-top-24});
    // Keep a stationary pointer inside the popup when the next list is shorter.
    const float h=std::min(height-y-16,std::max(top+body+8,pathMenu.minHeight));
    const float limit=std::max(0.f,list.size()*row-body);
    pathMenu.scroll=std::clamp(pathMenu.scroll,0.f,limit);
    auto wheelList=[this,limit](const core::ScrollEvent& e){
        pathMenu.scroll=std::clamp(pathMenu.scroll-wheel(e,72),0.f,limit);
    };
    const auto fill=buttonFill(Normal);
    u.stack("path.menu").position(x,y).size(w,h).zIndex(30).content([&]{
        u.rect("path.panel").size(w,h).radius(12).border(1,theme.track).color(theme.surface)
            .blockPointer().onScroll(wheelList).onHover([this](bool over){pathMenu.hover("path.panel",over);}).build();
        if(up){
            u.rect("path.up").position(7,7).size(w-14,39).radius(7).states(fill.resting,fill.hover,fill.pressed)
                .accessibleName("返回上层").onScroll(wheelList)
                .onHover([this](bool over){pathMenu.hover("path.up",over);})
                .onClick([this,target=parent(pathMenu.path)]{followMenu(target);}).build();
            icon(u,"path.up.i","back",18,18,17,theme.green);
            label(u,"path.up.t","返回上层",46,7,w-58,39,14,theme.green,550);
            box(u,"path.rule",15,49,w-30,1,theme.line);
        }
        if(list.empty()){
            label(u,"path.end","已经到底了",8,top,w-16,h-top-8,14,theme.gray,400,Align::Center);
            return;
        }
        const float rowW=w-14-(limit>0?7:0);
        u.stack("path.rows").position(7,top).size(rowW,body).clip().onScroll(wheelList).content([&]{
            for(int i=int(pathMenu.scroll/row);i<int(list.size());++i){
                const float py=i*row-pathMenu.scroll;
                if(py>=body) break;
                const auto& target=list[i];
                const auto name=leaf(target);
                const auto count=to_string(library.directories().at(target).total)+" 张";
                const auto id="path.item."+to_string(i);
                const float countW=measure(count,13)+5;
                const bool activeMenu=modal==Modal::FolderMenu && folderTarget.path==target;
                u.rect(id).position(0,py).size(rowW,row).radius(7)
                    .states(activeMenu?theme.mint:fill.resting,fill.hover,fill.pressed).accessibleName(name+"，"+count)
                    .onHover([this,id](bool over){pathMenu.hover(id,over);}).onScroll(wheelList)
                    .onContextMenu([this,n=root,target](auto& e,auto&){showFolderActions(n,target,e.x,e.y,true);})
                    .onClick([this,target,bottom=std::min(h,top+py+row+8)]{followMenu(target,bottom);}).build();
                icon(u,id+".i","folder",10,py+11,18,theme.gray);
                label(u,id+".name",name,39,py,rowW-countW-60,row,14);
                label(u,id+".count",count,rowW-countW-10,py,countW,row,13,theme.gray,400,Align::Right);
            }
        }).build();
        if(limit>0){
            const float thumb=std::max(24.f,body*body/(body+limit));
            box(u,"path.thumb",w-9,top+(body-thumb)*pathMenu.scroll/limit,4,thumb,theme.track,2);
            auto seek=[this,limit,body,thumb,start=y+top](double py){
                pathMenu.scroll=std::clamp((float(py)/dpi-start-thumb/2)/(body-thumb),0.f,1.f)*limit;
            };
            u.rect("path.scroll").position(w-14,top).size(14,body).color(clear)
                .onHover([this](bool over){pathMenu.hover("path.scroll",over);})
                .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);})
                .onScroll(wheelList).build();
        }
    }).build();
}

void Sprig::folderCards(Ui& u,const FolderGrid& cards,const vector<string>& list,
                        const std::function<void(const core::ScrollEvent&)>& onWheel){
    const float w=cards.width,h=cards.cover+cards.caption;
    const auto fill=buttonFill(Soft);
    const int first=int(scroll/cards.pitch)*cards.columns;
    for(int i=first;i<int(list.size());++i){
        const float y=8+(i/cards.columns)*cards.pitch-scroll;
        if(y>=viewH) break;
        if(y+h<0) continue;
        const float x=4+(i%cards.columns)*(w+cards.gap);
        const auto& path=list[i];
        const auto& folder=library.directories().at(path);
        const auto id="folder.card."+to_string(i);
        const string name=leaf(path),count=to_string(folder.total)+" 张";
        const float countW=measure(count,12)+4;
        const bool hot=hovered==id;
        u.rect(id).position(x,y).size(w,h).radius(10).states(fill.resting,fill.hover,fill.pressed)
            .accessibleName("打开文件夹 "+name+"，"+count)
            .onHover([this,id](bool over){hover(id,over);}).onScroll(onWheel)
            .onFileDrop([this](auto& e,auto&){drop(e);})
            .onContextMenu([this,n=root,path](auto& e,auto&){showFolderActions(n,path,e.x,e.y);})
            .onClick([this,path]{enterFolder(path,true);}).build();
        const auto cover=images.thumbnail(folder.cover,int(std::round(w*dpi)));
        if(cover && *cover){
            u.image(id+".cover").position(x+4,y+4).size(w-8,cards.cover-4).texture(*cover)
                .fit(eui::ImageFit::Cover).radius(7).build();
        }else{
            box(u,id+".placeholder",x+4,y+4,w-8,cards.cover-4,theme.mint,7);
            icon(u,id+".placeholder.i","folder",x+w/2-14,y+cards.cover/2-13,28,theme.green);
        }
        icon(u,id+".icon","folder",x+9,y+cards.cover+10,16,theme.green);
        const bool showCount=w-countW>=89;
        label(u,id+".name",name,x+31,y+cards.cover,w-40-(showCount?countW+5:0),cards.caption,
              14,hot?theme.green:theme.ink,550);
        if(showCount) label(u,id+".count",count,x+w-countW-10,y+cards.cover,countW,cards.caption,
                            12,theme.gray,400,Align::Right);
        if(hot) u.rect(id+".line").position(x,y).size(w,h).radius(10).color(clear).border(1,theme.green).build();
    }
}
} // namespace sprig
