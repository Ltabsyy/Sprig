// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <algorithm>

namespace sprig {
void Sprig::showAlbumMenu(int id,float x,float y){
    const auto* target=library.folder(id);
    if(!target || modal!=Modal::None) return;
    managedFolder=*target;
    albumMenuX=x;
    albumMenuY=y;
    tree.menu=!tree.hot.empty();
    hovered.clear();
    modal=Modal::AlbumMenu;
}

void Sprig::albumMenu(Ui& u){
    const auto& f=managedFolder;
    const bool hasTree=f.mode==Subfolders::Tree;
    const bool branch=f.descendants>0;
    const bool fold=branch && prefs.sidebarTree && !prefs.collapsed;
    const int hidden=f.parent?0:int(std::count_if(library.exclusions().begin(),library.exclusions().end(),
        [&](const Folder& item){return item.source==f.id;}));
    const float w=254,h=270+(fold?36:0)+(hidden?36:0)+(f.parent?72:0)+(branch?36:0);
    const float x=std::clamp(albumMenuX,8.f,width-w-8);
    const float y=std::clamp(albumMenuY+h+8>height?albumMenuY-h:albumMenuY,8.f,height-h-8);
    auto dismiss=[this]{modal=Modal::None;};
    // The menu shield owns pointer input. Resolve a click against the current
    // layout so scrolling, clipping and an expanded rail all use the same rows
    // as normal navigation. Never forward the underlying left-click action.
    auto outside=[this,&u](eui::PointerEvent e){
        const bool right=e.button==eui::PointerButton::Right;
        // Context callbacks use logical coordinates, releases use pixels.
        if(!right){e.x/=dpi;e.y/=dpi;}
        auto bounds=[](const core::LayoutRect& r){return core::Rect{r.x,r.y,r.width,r.height};};
        auto hit=[&](const char* id){
            auto node=u.find(id);
            return node && bounds(node->frame).contains(e.x,e.y);
        };
        const bool path=hit("path.menu"),wide=hit("tree.panel");
        const bool sidebar=wide || hit("dirs");
        const auto* list=u.find(path?"path.rows":sidebar?"dirs":"grid");
        modal=Modal::None;
        tree.hot.clear();
        if(path) pathMenu.hot="path.panel";
        else pathMenu={};
        if(wide) tree.hot="tree.panel";
        if(right && !sidebar && !path && e.y<114){
            auto dispatch=[&](const string& id){
                auto row=u.find(id);
                if(!row || !row->onContextMenu || !bounds(row->frame).contains(e.x,e.y)) return false;
                row->onContextMenu(e,bounds(row->frame));
                return true;
            };
            if(dispatch("path.current")) return;
            for(int i=0;i<int(ancestors.size());++i)
                if(dispatch("path.ancestor."+to_string(i))) return;
        }
        if(!list || !bounds(list->frame).contains(e.x,e.y) || hit("dirs.seek") || hit("path.scroll")) return;
        for(auto it=list->orderedChildren.rbegin();it!=list->orderedChildren.rend();++it){
            const auto* row=*it;
            if(!row->onContextMenu || !bounds(row->frame).contains(e.x,e.y)) continue;
            // Restore the popup's hover before the shield disappears. A new
            // right-click can then reuse the exact same menu as a first click.
            if((path || wide) && row->onHoverChanged) row->onHoverChanged(true);
            if(right) row->onContextMenu(e,bounds(row->frame));
            return;
        }
    };
    u.rect("menu.dismiss").size(width,height).color(clear)
        .onClick(dismiss)
        .onRelease([outside](auto& e,auto&){
            if(e.button==eui::PointerButton::Left && e.action==eui::PointerAction::Release) outside(e);
        })
        .onContextMenu([outside](auto& e,auto&){outside(e);})
        .onScroll([dismiss](auto&){dismiss();}).focusable(false).cursor(eui::CursorShape::Arrow).build();
    u.rect("album.menu").position(x,y).size(w,h).radius(13).color(theme.surface)
        .border(1,theme.line).shadow(22,0,6,rgb(0,prefs.dark?.32f:.13f)).blockPointer().build();
    icon(u,"menu.folder","folder",x+17,y+14,16,theme.green);
    label(u,"menu.name",albumLabel(f.name,w-56,600),x+42,y+6,w-56,32,14,theme.ink,600);
    float top=y+42;
    auto action=[&](const string& id,const string& glyph,const string& title,Action click,Style style=Normal){
        button(u,id,glyph,title,x+8,top,w-16,35,std::move(click),style,Align::Left);
        top+=36;
    };
    auto separator=[&](const string& id){
        box(u,id,x+15,top+4,w-30,1,theme.line);
        top+=10;
    };
    action("album.rename","rename","重命名相册",[this]{
        albumName=managedFolder.name;
        focusAlbumName=true;
        modal=Modal::RenameAlbum;
    });
#ifdef _WIN32
    const char* openTitle="在资源管理器中打开";
#else
    const char* openTitle="打开所在文件夹";
#endif
    action("album.open","open",openTitle,[this]{
        modal=Modal::None;
        if(!openFolder(managedFolder.path)) notice("无法打开文件夹，请检查路径或连接。");
    },f.offline?Disabled:Normal);
    if(f.parent){
        const int existing=library.topLevel(f.path);
        action("album.promote",existing?"open":"folder.add",existing?"转到顶层相册":"添加为顶层相册",[this,existing]{
            modal=Modal::None;
            check([this,existing,path=managedFolder.path]{
                if(existing) {
                    browse(existing,false);
                    revealRoot=true;
                } else library.add(path);
            });
        },!existing && f.offline?Disabled:Normal);
    }
    separator("menu.scope.line");
    label(u,"menu.scope",hasTree?"显示范围":"收录范围",x+19,top,w-38,24,12,theme.gray,500);
    top+=24;
    auto scope=[&](bool aggregate,const string& id,const string& text){
        const bool selected=f.aggregate()==aggregate;
        const auto color=selected?theme.green:theme.ink;
        const auto fill=buttonFill(selected?Selected:Normal);
        auto item=u.rect(id);
        item.position(x+8,top).size(w-16,35).radius(8).accessibleName(text+(selected?"，已选择":""));
        item.states(fill.resting,fill.hover,fill.pressed).onClick([this,aggregate]{
            library.setScope(managedFolder.id,aggregate);
            modal=Modal::None;
        });
        item.build();
        if(selected) icon(u,id+".check","check",x+19,top+9,17,theme.green);
        label(u,id+".text",text,x+44,top,w-111,35,14,color,selected?550:400);
        if(hasTree) label(u,id+".count",to_string(aggregate?f.total:f.direct),x+w-70,top,50,35,13,
                       selected?theme.green:theme.gray,400,Align::Right);
        top+=36;
    };
    scope(false,"album.local","仅本层照片");
    scope(true,"album.aggregate","包含所有下层照片");
    if(fold){
        action(f.collapsed?"album.expand":"album.fold",f.collapsed?"expand":"fold",
               f.collapsed?"展开子相册":"折叠子相册",[this]{
            library.collapse(managedFolder.id,!managedFolder.collapsed);
            modal=Modal::None;
        });
    }
    if(hidden) action("album.exclusions","restore","已排除的文件夹（"+to_string(hidden)+"）",[this]{
        exclusionsScroll=0;
        modal=Modal::Exclusions;
    });
    separator("menu.remove.line");
    auto batch=[this](bool siblings){
        excludeSiblings=siblings;
        modal=Modal::ExcludeMany;
    };
    if(branch) action("album.excludeChildren","stack","排除当前所有子文件夹",
                      [batch]{batch(false);});
    if(f.parent){
        action("album.exclude","hide",f.descendants?"排除此文件夹及其下层":"排除此文件夹",[this]{
            library.exclude(managedFolder.id,true);
            modal=Modal::None;
            notice("已从当前相册排除，可在顶层相册的菜单中恢复。");
        },QuietDanger);
        action("album.siblings","stack","排除当前所有同级文件夹",[batch]{batch(true);});
    }else{
        action("folder.remove","exclude","从图库移除",[this]{modal=Modal::Remove;},QuietDanger);
    }
}

void Sprig::confirmExclusion(Ui& u){
    const auto& f=managedFolder;
    const int parent=excludeSiblings?f.parent:f.id;
    const auto& dirs=library.children(parent);
    const float w=std::min(width-24,480.f), h=249;
    const float x=(width-w)/2,y=(height-h)/2;
    u.rect("modal").position(x,y).size(w,h).radius(15).color(theme.surface).blockPointer().build();
    label(u,"modal.title",excludeSiblings?"排除当前所有同级文件夹？":"排除当前所有子文件夹？",
          x+24,y+14,w-48,36,18,theme.ink,650);
    // Include intermediate aliases to disambiguate same-named branches.
    string place;
    for(auto dir=library.folder(parent);dir;dir=library.folder(dir->parent))
        place=place.empty()?dir->name:dir->name+"  /  "+place;
    label(u,"batch.source",albumLabel(place,w-48,550),x+24,y+55,w-48,26,14,theme.green,550);
    const auto count="当前已收录 "+to_string(dirs.size())+" 个"+(excludeSiblings?"同级文件夹，包含所选项。":"子文件夹。");
    label(u,"batch.count",count,x+24,y+84,w-48,28);
    label(u,"batch.effect","这些文件夹及下层将隐藏。原图、收藏和其他相册不变。",x+24,y+115,w-48,27,14,theme.gray);
    label(u,"batch.future","后续新增的文件夹仍会出现。可在顶层相册中恢复。",x+24,y+143,w-48,27,14,theme.gray);
    button(u,"cancel","","取消",x+24,y+h-60,72,36,[this]{dismissDialog();},Soft);
    button(u,"ok","","确认排除",x+w-116,y+h-60,92,36,[this,parent]{
        library.excludeChildren(parent);
        modal=Modal::None;
        notice("已排除所选分支，可在顶层相册的菜单中恢复。");
    },dirs.empty()?Disabled:Danger);
}

void Sprig::excludedFolders(Ui& u){
    const auto& source=managedFolder;
    vector<const Folder*> list;
    for(const auto& item:library.exclusions()) if(item.source==source.id) list.push_back(&item);
    const float w=std::min(width-24,488.f);
    const float h=std::min(height-40,106.f+64*std::clamp(int(list.size()),1,5));
    const float x=(width-w)/2,y=(height-h)/2;
    u.rect("modal").position(x,y).size(w,h).color(theme.surface).radius(16).blockPointer().build();
    label(u,"modal.title","已排除的文件夹",x+23,y+14,w-77,38,18,theme.ink,650);
    button(u,"dismiss","close","",x+w-48,y+16,32,32,[this]{dismissDialog();});
    const auto subtitle=albumLabel(source.name,w-265,400,13)+"  ·  "+to_string(list.size())+" 条排除记录";
    label(u,"excluded.source",subtitle,x+23,y+52,w-146,26,13,theme.gray);
    if(!list.empty()) button(u,"restore.all","restore","全部恢复",x+w-131,y+48,108,32,
        [this,id=source.id]{library.restoreAll(id);},Selected);
    const float area=h-106;
    const float limit=std::max(0.f,64.f*list.size()-area);
    exclusionsScroll=std::clamp(exclusionsScroll,0.f,limit);
    auto scrollList=[this](auto& e){exclusionsScroll-=wheel(e,62);};
    u.stack("excluded.list").position(x+16,y+90).size(w-32,area).clip().onScroll(scrollList).content([&]{
        if(list.empty()) label(u,"excluded.empty","没有已排除的文件夹",0,area/2-24,w-32,32,14,theme.gray,400,Align::Center);
        for(auto i=std::size_t(exclusionsScroll/64);i<list.size();++i){
            const float top=64.f*i-exclusionsScroll;
            if(top>=area) break;
            const auto& item=*list[i];
            const auto key="restore."+to_string(item.id);
            auto path=source.folderName()+" / "+fs::u8path(item.path).lexically_relative(fs::u8path(source.path)).generic_u8string();
            box(u,key+".bg",0,top,w-32,59,theme.paper,9);
            label(u,key+".name",item.name+"  ·  "+to_string(item.total)+" 张",12,top+4,w-127,27,14,theme.ink,550);
            label(u,key+".path",albumLabel(path,w-127,400,12),12,top+30,w-127,23,12,theme.gray);
            button(u,key,"","恢复",w-108,top+12,64,35,[this,id=item.id]{library.exclude(id,false);},Selected);
            u.find(key)->onScroll=scrollList;
        }
    }).build();
    if(limit>0){
        const float bar=std::max(24.f,area*area/(limit+area));
        box(u,"excluded.scroll",x+w-11,y+90+exclusionsScroll/limit*(area-bar),4,bar,theme.track,2);
    }
}
} // namespace sprig
