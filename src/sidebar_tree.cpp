// SPDX-License-Identifier: MIT
#include "app.hpp"
#include <algorithm>
#include <cmath>

namespace sprig {
namespace {
constexpr float listTop=230, albumStep=44, rowHeight=34, indent=17, firstLabel=54;

float labelX(int depth){
    return depth?firstLabel+(depth-1)*indent:48.f;
}
}

void Sprig::albumList(Ui& u){
    const bool slim=rail<100;
    const bool showTree=prefs.sidebarTree && !slim;
    const float avail=std::max(1.f,height-listTop-108-(slim?46:0)-(library.busy?64:0));
    const auto& folders=library.folders();
    const auto& rows=showTree?library.sidebar():library.roots();
    auto& offsets=tree.offsets;
    if(tree.revision!=library.treeRevision || tree.expanded!=showTree || offsets.empty()){
        tree.revision=library.treeRevision;
        tree.expanded=showTree;
        offsets.clear();
        offsets.reserve(rows.size()+1);
        offsets.push_back(0);
        for(auto i:rows) offsets.push_back(offsets.back()+(folders[i].parent?rowHeight:albumStep));
    }
    if(revealRoot){
        const auto* selected=library.folder(root);
        const int target=showTree || !selected?root:selected->source;
        auto it=std::find_if(rows.begin(),rows.end(),[&](auto i){return folders[i].id==target;});
        if(it!=rows.end()){
            const auto index=it-rows.begin();
            folderScroll=std::min(offsets[index],std::max(folderScroll,offsets[index+1]-avail));
        }
        // A reveal may need one worker round trip to unfold the ancestors.
        if(!target || it!=rows.end()) revealRoot=false;
    }
    if(!showTree || split.pressed || modal!=Modal::None) tree.hot.clear();
    const bool floating=!tree.hot.empty() || (showTree && modal==Modal::AlbumMenu && tree.menu);
    const float content=offsets.back();
    const float limit=std::max(0.f,content-avail);
    folderScroll=std::clamp(folderScroll,0.f,limit);
    auto scrollFolders=[this,limit](const core::ScrollEvent& e){
        folderScroll=std::clamp(folderScroll-wheel(e,58),0.f,limit);
    };
    const auto first=std::size_t(std::upper_bound(offsets.begin(),offsets.end(),folderScroll)-offsets.begin()-1);
    const auto end=std::size_t(std::lower_bound(offsets.begin(),offsets.end(),folderScroll+avail)-offsets.begin());
    // Measure only rows in view. While scrolling a floating panel may grow
    // but never shrink out from under a stationary pointer.
    if(!floating) tree.natural=0;
    else for(auto k=first;k<std::min(end,rows.size());++k){
        const auto& f=folders[rows[k]];
        const float extra=f.parent?50.f:(f.descendants?80.f:52.f);
        const auto label=(f.offline?"离线 · ":"")+f.name;
        tree.natural=std::max(tree.natural,labelX(f.depth)+extra+std::ceil(measure(label,14,600)));
    }
    // Widen the existing list in place. Its ids and row origins stay fixed
    // through hover, so a press can start in the rail and end over the grid.
    const auto axis=u.find("seek");
    const float cap=std::max(rail,axis?axis->x:width-16);
    // The scrollbar fits in the row's right margin, between the menu and
    // the splitter. Its presence must not change the panel or row geometry.
    const float w=floating?std::clamp(tree.natural,rail,cap):rail;
    const float shown=floating?std::min(avail,content):avail;
    string folderTip;
    float folderY=0;
    auto hoverTree=[this](const string& id,bool over){
        if(over) tree.hot=id;
        else if(tree.hot==id) tree.hot.clear();
    };
    // Only a child row can open the panel. Once open, its header, album
    // controls and scrollbar must remain reachable across the wider surface.
    auto keepPanel=[&](const string& id){
        if(!floating) return;
        auto& callback=u.find(id)->onHoverChanged;
        callback=[previous=std::move(callback),hoverTree,id](bool over){
            hoverTree(id,over);
            if(previous) previous(over);
        };
    };
    u.stack("albums.panel").size(w,listTop+shown).zIndex(floating?10:0).content([&]{
        if(floating){
            const float h=listTop-178+shown;
            u.rect("tree.panel").position(0,178).size(w,h).radius(11)
                .color(theme.surface).border(1,theme.track).blockPointer().onScroll(scrollFolders).build();
            keepPanel("tree.panel");
        }
        if(!slim) label(u,"folders","相册",24,186,110,40,13,theme.gray,500);
        button(u,"add","plus","",slim?14:w-48,189,36,34,[this]{check([this]{pick(true);});});
        u.stack("dirs").position(0,listTop).size(w,shown).clip()
            .onFileDrop(dropHandler())
            .onScroll(scrollFolders).content([&]{
            const auto fill=buttonFill(Normal);
            for(auto k=first;k<std::min(end,rows.size());++k){
                const auto& f=folders[rows[k]];
                const bool child=f.parent!=0, branch=showTree && f.descendants;
                const bool selected=!viewing && root==f.id;
                const bool contains=!viewing && !selected && library.inBranch(root,f.id);
                const bool highlight=selected || (contains && (!showTree || f.collapsed));
                const string id=(child?"tree.":"dir")+to_string(f.id);
                const auto arrow=id+".toggle",more=id+".more";
                const bool hot=tree.hot==id || tree.hot==arrow || tree.hot==more ||
                    (modal==Modal::AlbumMenu && managedFolder.id==f.id);
                const float y=offsets[k]-folderScroll, h=child?rowHeight:40.f;
                const bool showMore=!slim && (!child || hot || selected);
                const float right=w-(showMore?49:16);
                // Only child arrows sit to the left of the label and pin its indent.
                const float textX=std::min(child && tree.hot==arrow?tree.arrowX:labelX(f.depth),right-55);
                const float endX=right-(!child && branch?28:0);
                const auto tint=f.offline?theme.red:highlight||contains?theme.green:theme.ink;
                const auto style=buttonFill(highlight?Selected:Normal);
                auto menu=[this,n=f.id](auto& e,auto&){showAlbumMenu(n,e.x,e.y);};
                auto over=[this,child,hoverTree](const string& key,bool active){
                    if(child) hoverTree(key,active);
                    else hover(key,active);
                };
                auto row=u.rect(id);
                row.position(child?0.f:12.f,y).size(child?w:w-24,h).radius(9)
                    .accessibleName(f.name)
                    .onContextMenu(menu).onFileDrop(dropHandler()).onScroll(scrollFolders)
                    .onHover([over,id](bool active){over(id,active);})
                    .onClick([this,n=f.id,branch,closed=f.collapsed]{
                        check([this,n,branch,closed]{
                            if(branch && !viewing && root==n && query.empty()) library.collapse(n,!closed);
                            else browse(n,false);
                        });
                    });
                if(child) row.color(clear);
                else row.states(style.resting,style.hover,style.pressed);
                row.build();
                if(child){
                    if(highlight || hot) box(u,id+".bg",12,y+1,w-24,h-2,
                        highlight?theme.mint:alpha(theme.green,.07f),7);
                    if(f.depth>1) box(u,id+".line",textX-36,y,1,h,theme.line);
                    if(!branch) box(u,id+".dot",textX-21,y+15,4,4,highlight?theme.green:theme.track,2);
                }else{
                    keepPanel(id);
                    icon(u,id+".ico","folder",23,y+11,18,tint);
                    if(hovered==id && modal==Modal::None){
                        folderTip=slim?f.name:f.name==f.folderName()?f.path:f.name+"  ·  "+f.path;
                        folderY=listTop+y;
                    }
                }
                if(slim) continue;
                if(branch){
                    const float x=child?textX-31:endX;
                    u.rect(arrow).position(x,y+(h-26)/2).size(25,26).radius(6)
                        .states(fill.resting,fill.hover,fill.pressed).onContextMenu(menu)
                        .accessibleName((f.collapsed?"展开 ":"收起 ")+f.name)
                        .onHover([this,child,hoverTree,arrow,textX](bool active){
                            if(!child) return;
                            if(active) tree.arrowX=textX;
                            hoverTree(arrow,active);
                        })
                        .onClick([this,n=f.id,closed=f.collapsed]{library.collapse(n,!closed);})
                        .onFileDrop(dropHandler()).onScroll(scrollFolders).build();
                    if(!child) keepPanel(arrow);
                    icon(u,arrow+".i",f.collapsed?"right":"down",x+4,y+h/2-8,16,highlight?theme.green:theme.gray);
                }
                const float space=endX-textX-2;
                const int weight=highlight||contains?600:400;
                const auto name=(f.offline?"离线 · ":"")+f.name;
                label(u,id+".name",albumLabel(name,space,weight),textX,y,space,h,14,tint,weight);
                if(showMore){
                    const float x=w-46;
                    u.rect(more).position(x,y+(h-28)/2).size(30,28).radius(7)
                        .states(fill.resting,fill.hover,fill.pressed).accessibleName("管理相册 "+f.name)
                        .onHover([over,more](bool active){over(more,active);})
                        .onClick([this,n=f.id,x,y]{showAlbumMenu(n,x+34,listTop+y);})
                        .onContextMenu(menu).onFileDrop(dropHandler()).onScroll(scrollFolders).build();
                    if(!child) keepPanel(more);
                    icon(u,more+".i","more",x+6,y+h/2-9,18,highlight?theme.green:theme.gray);
                    if(hovered==more){folderTip="管理相册";folderY=listTop+y;}
                }
            }
            if(limit>0){
                const float thumb=std::min(avail,std::max(24.f,avail*avail/content));
                const float travel=avail-thumb;
                box(u,"dirs.thumb",w-10,folderScroll*travel/limit,4,thumb,theme.track,2);
                auto seek=[this,thumb,travel,limit](double py){
                    folderScroll=std::clamp((float(py)/dpi-listTop-thumb/2)/std::max(1.f,travel),0.f,1.f)*limit;
                };
                u.rect("dirs.seek").position(w-12,0).size(8,avail).color(clear)
                    .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);})
                    .onScroll(scrollFolders).build();
                keepPanel("dirs.seek");
            }
        }).build();
        // Scroll and file-drop make the list itself the hit target between
        // rows, above the panel background. Its gaps are part of the popup.
        keepPanel("dirs");
    }).build();
    if(!tree.hot.empty() && !u.find(tree.hot)){tree.hot.clear();app::requestUpdate();}
    if(!folderTip.empty()) showHint(u,folderTip,w,folderY,folderY+40,true);
    hint(u,"add","添加文件夹");
    keepPanel("add");
}
} // namespace sprig
