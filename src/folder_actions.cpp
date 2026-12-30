// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <algorithm>

namespace sprig {
namespace {
string absoluteFolder(const Folder& album,const string& relative){
    if(relative.empty()) return album.path;
    return (fs::u8path(album.path)/fs::u8path(relative)).make_preferred().u8string();
}
string leafName(const string& relative){
    return relative.substr(relative.rfind('/')+1);
}
string parentPath(const string& relative){
    const auto slash=relative.rfind('/');
    return slash==string::npos?string():relative.substr(0,slash);
}
}

void Sprig::showFolderActions(int album,const string& path,float x,float y,bool fromPathMenu){
    if(modal!=Modal::None) return;
    for(const auto& f:library.folders()){
        if(f.id!=album) continue;
        // Right-clicking a row in a different tree must not change the view.
        managedFolder=f;
        folderTarget={path,x,y,!treeHot.empty()};
        if(!fromPathMenu) pathMenu={};
        hovered.clear();
        modal=Modal::FolderMenu;
        return;
    }
}

void Sprig::syncExclusions(){
    pathMenu={};
    flash.clear();
    // Only the current album can hide one of its own breadcrumbs.
    if(root && !scope.path.empty()) for(const auto& album:library.folders()){
        if(album.id!=root) continue;
        auto path=scope.path;
        while(!path.empty() && library.isExcluded(absoluteFolder(album,path),root)) path=parentPath(path);
        if(path!=scope.path) enterFolder(path,scope.directOnly);
        break;
    }

    // Tabs share immutable photo sequences. Refilter each distinct sequence
    // once, retaining the source so restoring a folder also restores its strip.
    using Sequence=std::shared_ptr<const vector<Photo>>;
    std::map<std::pair<int,Sequence>,Sequence> updated;
    for(auto& t:tabs){
        const auto source=t.originalList?t.originalList:t.list;
        if(!source) continue;
        if(t.galleryAlbum && std::none_of(library.folders().begin(),library.folders().end(),
            [&](const Folder& f){return f.id==t.galleryAlbum;})) t.galleryAlbum=0;
        auto& visible=updated[{t.galleryAlbum,source}];
        if(!visible){
            auto hidden=[this,album=t.galleryAlbum](const Photo& p){return library.isExcluded(p.path,album);};
            auto first=std::find_if(source->begin(),source->end(),hidden);
            if(first==source->end()) visible=source;
            else{
                auto filtered=std::make_shared<vector<Photo>>();
                filtered->reserve(source->size());
                filtered->insert(filtered->end(),source->begin(),first);
                for(auto it=first+1;it!=source->end();++it) if(!hidden(*it)) filtered->push_back(*it);
                visible=std::move(filtered);
            }
        }
        if(visible==t.list) continue;
        const auto item=std::find_if(visible->begin(),visible->end(),[&](const Photo& p){return p.path==t.path;});
        t.originalList=visible==source?nullptr:source;
        t.galleryOffset=0;
        // Keep a manually opened image or in-progress edit intact, but never
        // allow navigation to a hidden item from an album.
        if(item==visible->end()){
            t.list.reset();
            t.index=-1;
        }else{
            t.list=visible;
            t.index=int(item-visible->begin());
        }
    }
}

void Sprig::folderActions(Ui& u){
    const bool top=folderTarget.path.empty();
    const float w=216,h=201;
    const float x=std::clamp(folderTarget.x,8.f,width-w-8);
    const float y=std::clamp(folderTarget.y+h+8>height?folderTarget.y-h:folderTarget.y,8.f,height-h-8);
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
        treeHot.clear();
        if(path) pathMenu.hot="path.panel";
        else pathMenu={};
        if(wide) treeHot="tree.panel";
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
    u.rect("menu.outside").size(width,height).color(clear)
        .onClick(dismiss)
        .onRelease([outside](auto& e,auto&){
            if(e.button==eui::PointerButton::Left && e.action==eui::PointerAction::Release) outside(e);
        })
        .onContextMenu([outside](auto& e,auto&){outside(e);})
        .onScroll([dismiss](auto&){dismiss();}).focusable(false).cursor(eui::CursorShape::Arrow).build();
    u.rect("folder.menu").position(x,y).size(w,h).radius(12).border(1,theme.track)
        .color(theme.surface).blockPointer().onScroll([](auto&){}).build();
    icon(u,"menu.icon","folder",x+18,y+13,16,theme.green);
    label(u,"menu.title",top?managedFolder.name:leafName(folderTarget.path),x+43,y+5,w-57,32,13,theme.gray,550);
    box(u,"menu.line",x+14,y+41,w-28,1,theme.line);
    const int split=top?3:2;
    box(u,"menu.split",x+14,y+49+36*split,w-28,1,theme.line);
    auto item=[&](int i,const string& id,const string& glyph,const string& title,Action run,Style style=Normal){
        button(u,id,glyph,title,x+7,y+45+i*36+(i>=split?5:0),w-14,35,
               [dismiss,run=std::move(run)]{dismiss();run();},style,Align::Left);
    };
    item(top?1:0,"menu.open","folder.open","在资源管理器中打开",[this]{
        if(!openFolder(absoluteFolder(managedFolder,folderTarget.path)))
            notice("无法打开文件夹，请检查路径或连接。");
    });
    if(top){
        item(0,"menu.rename","pen","重命名相册",[this]{
            albumName=managedFolder.name;
            focusAlbumName=true;
            modal=Modal::RenameAlbum;
        });
        item(2,"menu.excluded","hide","已排除的文件夹",[this]{
            excludedScroll=0;
            modal=Modal::Excluded;
        });
        const auto count=library.excluded(managedFolder.id).size();
        if(count) label(u,"menu.count",to_string(count),x+w-58,y+117,39,35,13,theme.gray,400,Align::Right);
        item(3,"folder.remove","remove","从枝头中移除",[this]{modal=Modal::Remove;},QuietDanger);
    }else{
        item(1,"menu.add","folder.add","添加为顶层相册",[this]{
            library.add(absoluteFolder(managedFolder,folderTarget.path));
        });
        item(2,"menu.exclude","hide","排除此文件夹",[this]{
            library.exclude(managedFolder.id,folderTarget.path);
        });
        item(3,"menu.siblings","stack","排除所有同级文件夹",[this]{modal=Modal::ExcludeSiblings;});
    }
}

void Sprig::confirmSiblings(Ui& u){
    const float w=470,h=220,x=(width-w)/2,y=(height-h)/2;
    auto cancel=[this]{modal=Modal::None;};
    u.rect("modal").position(x,y).size(w,h).radius(15).color(theme.surface).blockPointer().build();
    label(u,"modal.title","排除所有同级文件夹？",x+24,y+12,w-78,42,18,theme.ink,650);
    button(u,"dismiss","close","",x+w-49,y+16,32,32,cancel);
    label(u,"siblings.name",leafName(folderTarget.path),x+24,y+60,w-48,24,14,theme.green,550);
    label(u,"siblings.scope","此相册将隐藏该文件夹和所有同级文件夹中的照片。",x+24,y+88,w-48,26);
    label(u,"siblings.note","其他相册不受影响。可在「已排除的文件夹」中恢复。",
          x+24,y+114,w-48,26,13,theme.gray);
    button(u,"cancel","","取消",x+w-204,y+h-56,74,36,cancel,Soft);
    button(u,"ok","","确认排除",x+w-120,y+h-56,96,36,[this]{
        modal=Modal::None;
        library.exclude(managedFolder.id,folderTarget.path,true);
    },Primary);
}

void Sprig::excludedFolders(Ui& u){
    const auto& paths=library.excluded(managedFolder.id);
    const float w=520,x=(width-w)/2,row=56;
    const float body=std::min(std::min(5*row,height-202),std::max(104.f,row*paths.size()));
    const float h=body+168,y=(height-h)/2,top=y+97;
    const float limit=std::max(0.f,row*paths.size()-body);
    excludedScroll=std::clamp(excludedScroll,0.f,limit);
    auto scrollList=[this,limit](const core::ScrollEvent& e){
        excludedScroll=std::clamp(excludedScroll-wheel(e,68),0.f,limit);
    };
    auto done=[this]{modal=Modal::None;};
    u.rect("modal").position(x,y).size(w,h).radius(15).color(theme.surface).blockPointer().build();
    label(u,"modal.title","已排除的文件夹",x+24,y+10,w-78,40,18,theme.ink,650);
    button(u,"dismiss","close","",x+w-49,y+15,32,32,done);
    label(u,"excluded.album",managedFolder.name+"  ·  "+to_string(paths.size())+" 个文件夹",
          x+24,y+49,w-48,22,14,theme.green,550);
    label(u,"excluded.note","仅在此相册中隐藏这些文件夹及其子目录，原图和收藏仍然保留。",
          x+24,y+71,w-48,22,13,theme.gray);
    box(u,"excluded.line",x+24,top,w-48,1,theme.line);
    if(paths.empty()){
        label(u,"excluded.empty","此相册还没有排除的文件夹",x+16,top,w-32,body,14,theme.gray,400,Align::Center);
    }else{
        u.stack("excluded.list").position(x+24,top).size(w-48,body).clip().onScroll(scrollList).content([&]{
            for(int i=int(excludedScroll/row);i<int(paths.size());++i){
                const float py=i*row-excludedScroll;
                if(py>=body) break;
                const string& path=paths[i];
                const string id="excluded."+to_string(i);
                icon(u,id+".folder","folder",0,py+18,19,theme.gray);
                label(u,id+".name",leafName(path),30,py+5,w-158,24,14,theme.ink,550);
                label(u,id+".path",managedFolder.name+" / "+path,30,py+28,w-158,22,12,theme.gray);
                button(u,"excluded.restore."+to_string(i),"","恢复",w-112,py+11,64,34,
                       [this,path]{library.restore(managedFolder.id,path);},Soft);
                u.find("excluded.restore."+to_string(i))->onScroll=scrollList;
                if(i) box(u,id+".line",30,py,w-78,1,theme.line);
            }
        }).build();
        if(limit>0){
            const float thumb=std::max(26.f,body*body/(body+limit));
            box(u,"excluded.thumb",x+w-13,top+(body-thumb)*excludedScroll/limit,4,thumb,theme.track,2);
            auto seek=[this,limit,top,body,thumb](double py){
                excludedScroll=std::clamp((float(py)/dpi-top-thumb/2)/(body-thumb),0.f,1.f)*limit;
            };
            u.rect("excluded.scroll").position(x+w-19,top).size(16,body).color(clear)
                .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);})
                .onScroll(scrollList).build();
        }
        button(u,"excluded.all","","全部恢复",x+24,y+h-52,88,36,
               [this]{library.restore(managedFolder.id,{});},Soft);
    }
    box(u,"excluded.bottom",x+24,top+body,w-48,1,theme.line);
    button(u,"excluded.done","","完成",x+w-108,y+h-52,84,36,done,Primary);
}
} // namespace sprig
