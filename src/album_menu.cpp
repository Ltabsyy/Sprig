// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <algorithm>

namespace sprig {
void Sprig::albumMenu(Ui& u){
    const auto& f=managedFolder;
    const bool tree=f.mode==Subfolders::Tree;
    const bool branch=!f.parent && f.descendants>0;
    const int hidden=int(std::count_if(library.exclusions().begin(),library.exclusions().end(),
        [&](const Folder& item){return item.source==f.id;}));
    const float w=242,h=270+(branch?46:0)+(hidden?36:0)+(f.parent?36:0);
    const float x=std::min(rail-8,width-w-12),y=std::clamp(albumMenuY-7,12.f,std::max(12.f,height-h-12));
    u.rect("menu.dismiss").size(width,height).color(clear).focusable(false)
        .onClick([this]{dismissDialog();}).onScroll([](auto&){}).build();
    u.rect("album.menu").position(x,y).size(w,h).radius(13).color(theme.surface)
        .border(1,theme.line).shadow(22,0,6,rgb(0,prefs.dark?.32f:.13f)).blockPointer().build();
    icon(u,"menu.folder","folder",x+17,y+14,16,theme.green);
    label(u,"menu.name",f.name,x+42,y+6,w-56,32,14,theme.ink,600);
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
        action("album.promote",existing?"open":"plus",existing?"转到顶层相册":"添加为顶层相册",[this,existing]{
            modal=Modal::None;
            check([this,existing,path=managedFolder.path]{
                if(existing) {
                    browse(existing,false);
                    revealRoot=true;
                } else library.add(path,Subfolders::Tree);
            });
        },!existing && f.offline?Disabled:Normal);
    }
    separator("menu.scope.line");
    label(u,"menu.scope",tree?"显示范围":"收录范围",x+19,top,w-38,24,12,theme.gray,500);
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
        if(tree) label(u,id+".count",to_string(aggregate?f.total:f.direct),x+w-70,top,50,35,13,
                       selected?theme.green:theme.gray,400,Align::Right);
        top+=36;
    };
    scope(false,"album.local","仅本层照片");
    scope(true,"album.aggregate","包含所有下层照片");
    if(branch){
        separator("menu.fold.line");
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
    if(f.parent){
        action("album.exclude","exclude",f.descendants?"排除此文件夹及其下层":"排除此文件夹",[this]{
            const auto& f=managedFolder;
            library.exclude(f.id,true);
            if(library.inBranch(root,f.id)){
                root=f.source;
                query.clear();
                applyFilter();
            }
            modal=Modal::None;
            notice("已从当前相册排除，可在顶层相册的菜单中恢复。");
        },QuietDanger);
    }else{
        action("folder.remove","exclude","从图库移除",[this]{modal=Modal::Remove;},QuietDanger);
    }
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
    label(u,"excluded.source",source.name+"  ·  恢复后会重新扫描该分支。",x+23,y+52,w-46,26,13,theme.gray);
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
            label(u,key+".path",path,12,top+30,w-127,23,12,theme.gray);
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
