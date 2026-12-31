// SPDX-License-Identifier: MIT
#include "app.hpp"
#include <algorithm>
#include "components/input.h"
#include <cmath>

namespace sprig {
namespace {
constexpr float menuWidth=326;
}

void Sprig::followMenu(int id){
    if(!library.folder(id)) return;
    browse(id,false,true);
    pathMenu.target=id;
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
        button(u,"less","minus","",zoomX,14,30,34,[this]{prefs.setTile(prefs.tile-16);saveSettings();});
        slider(u,"zoom",zoomX+pad,31,sliderW,float(prefs.tile-Preferences::tileMin)/(Preferences::tileMax-Preferences::tileMin),
               [this](float v){prefs.setTile(Preferences::tileMin+int(std::round(v*(Preferences::tileMax-Preferences::tileMin))));});
        button(u,"more","plus","",end-30,14,30,34,[this]{prefs.setTile(prefs.tile+16);saveSettings();});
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
        .value(query).placeholder(tiny?"搜索":sw<280?"搜索文件":"搜索文件、相册或日期")
        .accessibleName("搜索文件、相册或日期").inset(tiny?28:36).fontSize(17.5f)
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
    float x=right;
    if(const auto* folder=library.folder(root)){
        x-=108;
        const bool direct=!folder->aggregate();
        button(u,"scope",direct?"folder":"image",direct?"仅本层":"包含下层",x,72,108,36,
               [this,direct]{library.setScope(root,direct);},direct?Selected:Soft);
        hint(u,"scope",direct?"包含下层的照片和视频":"仅看本层，显示子相册封面");
        x-=12;
    }
    if(current){
        string count=to_string(photos.size())+" 项";
        if(!library.cards().empty() && (room>=685 || photos.empty())){
            auto sub=to_string(library.cards().size())+" 个子相册";
            count=photos.empty()?sub:sub+"  ·  "+count;
        }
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
               [this]{openCalendar();},Soft);
        x-=12;
    }
    if(root){
        // Keep the triggers and list in one subtree so pressing a different
        // arrow switches menus and pressing the same one toggles it closed.
        auto path=u.stack("path");
        path.size(width,111);
        if(pathMenu.target){
            path.zIndex(30);
            if(modal==Modal::None) path.onOutsidePress([this]{pathMenu={};});
        }
        path.content([&]{folderPath(u,margin,x-margin);}).build();
        // Dismissing over the grid must not also open a photo underneath.
        if(pathMenu.target) u.rect("path.dismiss").position(rail,111).size(width-rail,height-111)
            .zIndex(5).color(clear).blockPointer().onScroll([this](auto&){pathMenu={};}).build();
    }else label(u,"album",favorites?"我的收藏":"全部照片和视频",margin,65,x-margin,48,room<620?19.f:23.f,theme.ink,700);
}

void Sprig::folderPath(Ui& u,float x,float room){
    // Keep both endpoints visible. The ellipsis also navigates to the last
    // skipped ancestor when a deep path doesn't fit in the available space.
    struct Part {string text; int id; float width;};
    const float font=room<380?19.f:22.f;
    vector<Part> parts;
    auto append=[&](int id){
        const auto& name=library.folder(id)->name;
        parts.push_back({name,id,measure(name,font,650)+3});
    };
    for(auto it=ancestors.rbegin();it!=ancestors.rend();++it) append(*it);
    append(root);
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

    float anchor=-1;
    const auto normal=buttonFill(Normal);
    for(int i=0;i<int(parts.size());++i){
        const auto& part=parts[i];
        const bool current=i+1==int(parts.size());
        const string id=current?"path.current":"path.ancestor."+to_string(i);
        const float left=x-4;
        const bool open=pathMenu.target==part.id;
        const auto& name=library.folder(part.id)->name;
        auto context=[this,n=part.id](auto& e,auto&){pathMenu={};showAlbumMenu(n,e.x,e.y);};
        if(!current){
            u.rect(id).position(left,69).size(part.width,42).radius(8)
                .states(normal.resting,normal.hover,normal.pressed).accessibleName("返回 "+name)
                .onFileDrop(dropHandler()).onContextMenu(context)
                .onClick([this,target=part.id]{browse(target,false,true);}).build();
        }
        // An ancestor name navigates directly. Its chevron opens the list
        // without leaving this album. The last name shares its chevron's action.
        const auto fill=open?buttonFill(Selected):normal;
        u.rect(current?id:id+".toggle").position(current?left:left+part.width,69)
            .size(current?part.width+arrow:arrow,42).radius(8)
            .states(fill.resting,fill.hover,fill.pressed)
            .accessibleName("选择子相册 "+name).accessibleExpanded(open)
            .onFileDrop(dropHandler()).onContextMenu(context)
            .onClick([this,target=part.id]{
                pathMenu={pathMenu.target==target?0:target};
            }).build();
        label(u,current?"album":id+".name",albumLabel(part.text,part.width,650,font),x,65,part.width,48,font,
              open?theme.green:current?theme.ink:theme.gray,650);
        icon(u,id+".arrow",current||open?"down":"right",x+part.width,82,16,current||open?theme.green:theme.gray);
        if(open) anchor=std::max(left,left+part.width+arrow-menuWidth);
        x+=part.width+arrow;
    }
    if(anchor>=0) folderMenu(u,anchor);
    else if(pathMenu.target) pathMenu={}; // A resize may have hidden the open ancestor.
}

void Sprig::folderMenu(Ui& u,float anchor){
    const auto* folder=library.folder(pathMenu.target);
    if(!folder){pathMenu={};return;}
    const auto& list=library.children(folder->id);
    const bool up=folder->parent!=0;
    const float y=114,w=std::min(menuWidth,width-rail-albumPadding()-20);
    const float x=std::min(anchor,width-w-12);
    const float row=40, top=up?53.f:8.f;
    const float body=std::min({std::max(1.f,float(list.size()))*row,320.f,height-y-top-24});
    const float h=top+body+8;
    const float limit=std::max(0.f,list.size()*row-body);
    pathMenu.scroll=std::clamp(pathMenu.scroll,0.f,limit);
    auto wheelList=[this,limit](const core::ScrollEvent& e){
        pathMenu.scroll=std::clamp(pathMenu.scroll-wheel(e,72),0.f,limit);
    };
    const auto fill=buttonFill(Normal);
    u.stack("path.menu").position(x,y).size(w,h).zIndex(30).content([&]{
        u.rect("path.panel").size(w,h).radius(12).border(1,theme.track).color(theme.surface)
            .blockPointer().onScroll(wheelList).build();
        if(up){
            u.rect("path.up").position(7,7).size(w-14,39).radius(7).states(fill.resting,fill.hover,fill.pressed)
                .accessibleName("返回上层").onScroll(wheelList)
                .onClick([this,target=folder->parent]{followMenu(target);}).build();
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
                const int target=list[i];
                const auto& dir=*library.folder(target);
                const auto& name=dir.name;
                const auto count=to_string(dir.total)+" 项";
                const auto id="path.item."+to_string(i);
                const float countW=measure(count,13)+5;
                const bool activeMenu=modal==Modal::AlbumMenu && managedFolder.id==target;
                u.rect(id).position(0,py).size(rowW,row).radius(7)
                    .states(activeMenu?theme.mint:fill.resting,fill.hover,fill.pressed).accessibleName(name+"，"+count)
                    .onScroll(wheelList)
                    .onContextMenu([this,target](auto& e,auto&){showAlbumMenu(target,e.x,e.y);})
                    .onClick([this,target]{followMenu(target);}).build();
                icon(u,id+".i","folder",10,py+11,18,theme.gray);
                label(u,id+".name",albumLabel(name,rowW-countW-60,400),39,py,rowW-countW-60,row,14);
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
                .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);})
                .onScroll(wheelList).build();
        }
    }).build();
}

void Sprig::folderCards(Ui& u,const FolderGrid& cards,GridHint& tip,
                        const std::function<void(const core::ScrollEvent&)>& onWheel){
    const auto& list=library.cards();
    const float w=cards.width,h=cards.cover+cards.caption;
    const auto fill=buttonFill(Soft);
    const int first=int(scroll/cards.pitch)*cards.columns;
    for(int i=first;i<int(list.size());++i){
        const float y=8+(i/cards.columns)*cards.pitch-scroll;
        if(y>=viewH) break;
        if(y+h<0) continue;
        const float x=4+(i%cards.columns)*(w+cards.gap);
        const auto& card=list[i];
        const auto* folder=library.folder(card.id);
        if(!folder) continue;
        const auto id="folder.card."+to_string(i);
        const auto& name=folder->name;
        const auto count=to_string(card.count)+" 项";
        const float countW=measure(count,12)+4;
        const bool hot=hovered==id;
        u.rect(id).position(x,y).size(w,h).radius(10).states(fill.resting,fill.hover,fill.pressed)
            .accessibleName("打开子相册 "+name+"，"+count)
            .onHover([this,id](bool over){hover(id,over);}).onScroll(onWheel)
            .onFileDrop(dropHandler())
            .onContextMenu([this,n=card.id](auto& e,auto&){showAlbumMenu(n,e.x,e.y);})
            .onClick([this,n=card.id]{browse(n,false,true);}).build();
        const auto cover=card.cover?images.thumbnail(*card.cover,int(std::round(w*dpi))):nullptr;
        if(cover && *cover){
            u.image(id+".cover").position(x+4,y+4).size(w-8,cards.cover-4).texture(*cover)
                .fit(eui::ImageFit::Cover).radius(7).build();
        }else{
            box(u,id+".placeholder",x+4,y+4,w-8,cards.cover-4,theme.mint,7);
            icon(u,id+".placeholder.i","folder",x+w/2-14,y+cards.cover/2-13,28,theme.green);
        }
        icon(u,id+".icon","folder",x+9,y+cards.cover+10,16,theme.green);
        const bool showCount=w-countW>=89;
        const auto textW=w-40-(showCount?countW+5:0);
        const auto title=albumLabel(name,textW,550);
        if(hot && title!=name) tip={name,x+w/2,y+cards.cover,cards.caption};
        label(u,id+".name",title,x+31,y+cards.cover,textW,cards.caption,
              14,hot?theme.green:theme.ink,550);
        if(showCount) label(u,id+".count",count,x+w-countW-10,y+cards.cover,countW,cards.caption,
                            12,theme.gray,400,Align::Right);
        if(hot) u.rect(id+".line").position(x,y).size(w,h).radius(10).color(clear).border(1,theme.green).build();
    }
}
} // namespace sprig
