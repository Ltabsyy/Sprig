// SPDX-License-Identifier: MIT
#include "app.hpp"
#include <algorithm>
#include <cmath>

namespace sprig {
namespace {
constexpr float listTop=230, albumStep=44, rowHeight=34, indent=17, firstLabel=54;

string basenameOf(const string& path){return path.substr(path.rfind('/')+1);}

// Preserve the distinguishing suffix as well as the beginning of a long name.
string fitName(const string& name,float room,int weight){
    if(measure(name,14,weight)<=room) return name;
    vector<size_t> offsets;
    for(size_t i=0;i<name.size();++i)
        if((static_cast<unsigned char>(name[i])&0xc0)!=0x80) offsets.push_back(i);
    offsets.push_back(name.size());
    auto shorten=[&](size_t n){
        return name.substr(0,offsets[(n+1)/2])+"…"+name.substr(offsets[offsets.size()-1-n/2]);
    };
    size_t lo=0,hi=offsets.size()-1;
    while(lo+1<hi){
        const size_t mid=(lo+hi)/2;
        if(measure(shorten(mid),14,weight)<=room) lo=mid;
        else hi=mid;
    }
    return shorten(lo);
}
}

void Sprig::SidebarTree::update(std::shared_ptr<const AlbumFolders> dirs,float dpi){
    if(!dirty && snapshot==dirs && scale==dpi) return;
    rows.clear();
    snapshot=std::move(dirs);
    scale=dpi;
    naturalWidth=0;
    dirty=false;
    if(!snapshot || snapshot->empty()) return;
    // Flatten only expanded branches, in the index's natural order. Only the
    // viewport slice is turned into UI nodes, even for very large albums.
    vector<Row> pending;
    auto push=[&](const AlbumFolder& dir,int depth){
        for(auto i=dir.children.rbegin();i!=dir.children.rend();++i)
            pending.push_back({&*i,depth,false});
    };
    push(snapshot->at(""),0);
    while(!pending.empty()){
        auto row=pending.back();
        pending.pop_back();
        const auto& dir=snapshot->at(*row.path);
        row.branch=!dir.children.empty();
        rows.push_back(row);
        const auto name=basenameOf(*row.path);
        const float w=firstLabel+row.depth*indent+std::ceil(measure(name,14,550))+17;
        naturalWidth=std::max(naturalWidth,w);
        if(row.branch && expanded.count(*row.path)) push(dir,row.depth+1);
    }
}

void Sprig::toggleSidebarTree(){
    prefs.sidebarTree=!prefs.sidebarTree;
    library.trackBranches(prefs.sidebarTree);
    if(root) library.showTree(root,prefs.sidebarTree);
    if(!prefs.sidebarTree){
        for(const auto& [id,tree]:trees)
            if(id!=root) library.showTree(id,false);
        trees.clear();
        treeHot.clear();
    }
    saveSettings();
}

void Sprig::toggleBranch(int id,const string& path){
    if(!prefs.sidebarTree) return;
    if(path.empty()){
        const bool expand=!trees.erase(id);
        if(expand) trees.try_emplace(id);
        // Navigation keeps the current album subscribed. A disclosure on
        // another row subscribes only while its branch is expanded.
        if(id!=root) library.showTree(id,expand);
        if(trees.empty()) treeHot.clear();
        return;
    }
    auto it=trees.find(id);
    if(it==trees.end()) return;
    auto& tree=it->second;
    if(!tree.expanded.erase(path)) tree.expanded.insert(path);
    tree.dirty=true;
}

void Sprig::openTreeFolder(int id,const string& path,bool expandable){
    // At every depth, selecting a different folder leaves its expansion
    // unchanged. Only a second click on the current row toggles it.
    if(!inSettings && !viewing && root==id && scope.path==path){
        if(expandable) toggleBranch(id,path);
        return;
    }
    setSettingsPage(false);
    if(root!=id){
        browse(id,false,{path,false});
        return;
    }
    if(viewing) backToAlbum();
    enterFolder(path,scope.directOnly);
}

void Sprig::albumList(Ui& u){
    const bool slim=rail<100;
    const bool showTrees=prefs.sidebarTree && !slim;
    const float avail=std::max(1.f,height-listTop-108-(slim?46:0)-(library.busy?64:0));
    if(!showTrees || modal!=Modal::None) treeHot.clear();
    const bool floating=!treeHot.empty() || (showTrees && modal==Modal::FolderMenu && folderTarget.wide);
    float content=0,natural=0;
    for(const auto& f:library.folders()){
        content+=albumStep;
        auto it=trees.find(f.id);
        if(!showTrees || it==trees.end()) continue;
        auto& tree=it->second;
        // Follow navigation from cards or breadcrumbs once. A deliberate
        // collapse stays collapsed until the selection actually changes.
        if(!inSettings && !viewing && f.id==root && tree.selection!=scope.path){
            tree.selection=scope.path;
            for(auto i=scope.path.find('/');i!=string::npos;i=scope.path.find('/',i+1))
                if(tree.expanded.insert(scope.path.substr(0,i)).second) tree.dirty=true;
            tree.reveal=true;
        }
        tree.update(library.tree(f.id),dpi);
        if(tree.rows.empty()){
            // No placeholder row while loading, or after the last branch
            // has been removed by a rescan.
            if(tree.snapshot){
                trees.erase(it);
                if(f.id!=root) library.showTree(f.id,false);
                if(trees.empty()) treeHot.clear();
            }
            continue;
        }
        natural=std::max(natural,tree.naturalWidth);
        if(floating) natural=std::max(natural,104+std::ceil(measure((f.offline?"离线 · ":"")+f.name,14,600)));
        if(tree.reveal){
            float target=content;
            if(!tree.selection.empty()){
                auto current=std::find_if(tree.rows.begin(),tree.rows.end(),[&](const auto& row){
                    return *row.path==tree.selection;
                });
                if(current!=tree.rows.end()) target+=rowHeight*(current-tree.rows.begin());
            }
            if(target<folderScroll) folderScroll=std::max(0.f,target-albumStep);
            if(target+rowHeight>folderScroll+avail) folderScroll=target+rowHeight-avail;
            tree.reveal=false;
        }
        content+=tree.rows.size()*rowHeight+5;
    }
    const float limit=std::max(0.f,content-avail);
    folderScroll=std::clamp(folderScroll,0.f,limit);
    auto scrollFolders=[this,limit](const core::ScrollEvent& e){
        folderScroll=std::clamp(folderScroll-wheel(e,58),0.f,limit);
    };
    // Widen the existing list in place. Its ids and row origins stay fixed
    // through hover, so a press can start in the rail and end over the grid.
    const auto axis=u.find("seek");
    const float cap=std::max(rail,axis?axis->x:width-16);
    const float gutter=limit>0?10.f:0.f;
    const float w=floating?std::min(std::max(rail,natural+gutter),cap):rail;
    const float rowW=w-gutter;
    const float shown=floating?std::min(avail,content):avail;
    string folderTip;
    float folderY=0;
    auto hoverTree=[this](const string& id,bool over){
        if(over) treeHot=id;
        else if(treeHot==id) treeHot.clear();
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
            .onFileDrop([this](auto& e,auto&){drop(e);})
            .onScroll(scrollFolders).content([&]{
            float y=-folderScroll;
            for(const auto& f:library.folders()){
                if(y>=avail) break;
                auto it=trees.find(f.id);
                const bool opened=showTrees && it!=trees.end() && !it->second.rows.empty();
                const bool selected=!inSettings && !viewing && f.id==root;
                if(y+40>=0){
                    const string id="dir"+to_string(f.id);
                    const bool highlight=selected && (!opened || scope.path.empty());
                    const auto fill=buttonFill(highlight?Selected:Normal);
                    const auto dirs=showTrees?library.tree(f.id):nullptr;
                    const bool branch=showTrees && (dirs?dirs->size()>1:f.hasChildren);
                    const bool leaf=selected && scope.path.empty() && !branch;
                    auto context=[this,n=f.id](auto& e,auto&){showFolderActions(n,{},e.x,e.y);};
                    auto row=u.rect(id);
                    row.position(12,y).size(w-24,40).radius(9).accessibleName(f.name)
                        .onHover([this,id](bool over){hover(id,over);})
                        .onFileDrop([this](auto& e,auto&){drop(e);})
                        .onContextMenu(context)
                        .onScroll(scrollFolders);
                    if(leaf) row.color(fill.resting).cursor(eui::CursorShape::Arrow).focusable(false);
                    else row.states(fill.resting,fill.hover,fill.pressed)
                        .onClick([this,n=f.id,branch]{check([this,n,branch]{openTreeFolder(n,{},branch);});});
                    row.build();
                    keepPanel(id);
                    Color c=f.offline?theme.red:selected?theme.green:theme.ink;
                    icon(u,id+".ico","folder",23,y+11,18,c);
                    if(!slim){
                        const float room=rowW-(branch?98:70);
                        const int weight=selected?600:400;
                        const string name=(f.offline?"离线 · ":"")+f.name;
                        label(u,id+".name",floating?fitName(name,room-2,weight):name,48,y,room,40,14,c,weight);
                    }
                    if(branch){
                        const auto arrow=id+".toggle";
                        const auto tint=buttonFill(Normal);
                        const bool expanded=it!=trees.end();
                        u.rect(arrow).position(rowW-46,y+5).size(30,30).radius(7)
                            .states(tint.resting,tint.hover,tint.pressed)
                            .accessibleName((expanded?"收起 ":"展开 ")+f.name)
                            .onClick([this,n=f.id]{toggleBranch(n,{});})
                            .onContextMenu(context)
                            .onFileDrop([this](auto& e,auto&){drop(e);})
                            .onScroll(scrollFolders).build();
                        keepPanel(arrow);
                        icon(u,arrow+".i",expanded?"down":"right",rowW-39,y+12,16,selected?theme.green:theme.gray);
                    }
                    if(hovered==id && modal==Modal::None){
                        folderTip=slim?f.name:f.name==f.folderName()?f.path:f.name+"  ·  "+f.path;
                        folderY=listTop+y;
                    }
                }
                y+=albumStep;
                if(!opened) continue;
                const auto& tree=it->second;
                const auto prefix="tree."+to_string(f.id)+"/";
                const int count=int(tree.rows.size());
                for(int i=std::max(0,int(-y/rowHeight));i<count;++i){
                    const float top=y+i*rowHeight;
                    if(top>=avail) break;
                    const auto& row=tree.rows[i];
                    const auto& path=*row.path;
                    // A trailing slash separates a real name like "A.toggle"
                    // from the disclosure button belonging to folder "A".
                    const auto name=basenameOf(path),id=prefix+path+"/";
                    const bool current=selected && scope.path==path;
                    // Deep levels use less indentation in the narrow rail.
                    // Keep an arrow under the pointer while its panel grows.
                    const auto arrow=id+".toggle";
                    const float textX=std::min(treeHot==arrow?treeArrowX:firstLabel+row.depth*indent,rowW-76);
                    const auto color=current?theme.green:theme.ink;
                    const auto fill=buttonFill(Normal);
                    auto context=[this,n=f.id,path](auto& e,auto&){showFolderActions(n,path,e.x,e.y);};
                    // Clicking anywhere on the row opens the folder. The
                    // chevron alone can change the tree without navigating.
                    u.rect(id).position(0,top).size(rowW,rowHeight).color(clear).accessibleName("打开 "+path)
                        .onHover([hoverTree,id](bool over){hoverTree(id,over);})
                        .onContextMenu(context)
                        .onClick([this,n=f.id,path,branch=row.branch]{
                            check([this,n,path,branch]{openTreeFolder(n,path,branch);});
                        })
                        .onScroll(scrollFolders).build();
                    const bool hot=treeHot==id || treeHot==arrow ||
                        (modal==Modal::FolderMenu && managedFolder.id==f.id && folderTarget.path==path);
                    if(current || hot) box(u,id+".bg",12,top+1,w-24,rowHeight-2,
                        current?theme.mint:alpha(theme.green,.07f),7);
                    if(row.depth) box(u,id+".line",textX-36,top,1,rowHeight,theme.line);
                    if(row.branch){
                        const bool expanded=tree.expanded.count(path);
                        u.rect(arrow).position(textX-31,top+4).size(24,26).radius(6)
                            .states(fill.resting,fill.hover,fill.pressed)
                            .onContextMenu(context)
                            .accessibleName((expanded?"收起 ":"展开 ")+name)
                            .onHover([this,hoverTree,arrow,textX](bool over){
                                if(over) treeArrowX=textX;
                                hoverTree(arrow,over);
                            })
                            .onClick([this,n=f.id,path]{toggleBranch(n,path);})
                            .onScroll(scrollFolders).build();
                        icon(u,arrow+".i",expanded?"down":"right",textX-27,top+9,16,current?theme.green:theme.gray);
                    }else box(u,id+".dot",textX-21,top+15,4,4,current?theme.green:theme.track,2);
                    const float space=rowW-textX-14;
                    const int weight=current?550:400;
                    label(u,id+".name",fitName(name,space-2,weight),textX,top,space,rowHeight,14,color,weight);
                }
                y+=count*rowHeight+5;
            }
            if(limit>0){
                const float thumb=std::min(avail,std::max(24.f,avail*avail/content));
                const float travel=avail-thumb;
                box(u,"dirs.thumb",w-7,folderScroll*travel/limit,4,thumb,theme.track,2);
                auto seek=[this,thumb,travel,limit](double py){
                    folderScroll=std::clamp((float(py)/dpi-listTop-thumb/2)/std::max(1.f,travel),0.f,1.f)*limit;
                };
                u.rect("dirs.seek").position(w-10,0).size(10,avail).color(clear)
                    .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);})
                    .onScroll(scrollFolders).build();
                keepPanel("dirs.seek");
            }
        }).build();
        // Scroll and file-drop make the list itself the hit target between
        // rows, above the panel background. Its gaps are part of the popup.
        keepPanel("dirs");
    }).build();
    if(!treeHot.empty() && !u.find(treeHot)){treeHot.clear();app::requestUpdate();}
    if(!folderTip.empty()) showHint(u,folderTip,w,folderY,folderY+40,true);
    hint(u,"add","添加文件夹");
    keepPanel("add");
}
} // namespace sprig
