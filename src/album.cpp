// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <cmath>

namespace sprig {
namespace {
string numberPart(const string& date,int index){
    return date.substr(index+(date[index]=='0'),2-(date[index]=='0'));
}
string dateName(const string& d){
    if(d.size()==4) return d+"年";
    if(d.size()==7) return d.substr(0,4)+"年"+numberPart(d,5)+"月";
    if(d.size()!=10) return d.empty()?"日期未知":d;
    return d.substr(0,4)+"年"+numberPart(d,5)+"月"+numberPart(d,8)+"日";
}
string weekday(const string& d){
    int y,m,n;
    if(std::sscanf(d.c_str(),"%d-%d-%d",&y,&m,&n)!=3) return {};
    if(m<=2){m+=12; --y;}
    static const char* names[]={"星期日","星期一","星期二","星期三","星期四","星期五","星期六"};
    return names[(n+13*(m+1)/5+y+y/4-y/100+y/400+6)%7];
}

// Day lookup and jumps always use the original photo indices. A heading
// describes only the photos in this range, including in ascending order.
std::pair<string,string> heading(const Row& row,const vector<Photo>& photos){
    const auto& first=photos[row.first].day;
    const auto& last=photos[row.first+row.count-1].day;
    const auto& from=std::min(first,last);
    const auto& to=std::max(first,last);
    string title,detail;
    if(row.period==Period::Day){
        title=dateName(first);
        detail=weekday(first);
    }else if(row.period==Period::Week){
        string until=dateName(to);
        if(from.substr(0,7)==to.substr(0,7)) until=numberPart(to,8)+"日";
        else if(from.substr(0,4)==to.substr(0,4)) until=numberPart(to,5)+"月"+numberPart(to,8)+"日";
        title=dateName(from)+" – "+until;
        detail="按周";
    }else{
        const bool month=row.period==Period::Month;
        const auto prefix=from.substr(0,month?7:4);
        title=dateName(prefix);
        // A busy day/week can split a sparse month or year. Disambiguate
        // repeated headings on either side of that section.
        const int end=row.first+row.count;
        if((row.first && photos[row.first-1].day.rfind(prefix,0)==0) ||
           (end<int(photos.size()) && photos[end].day.rfind(prefix,0)==0)){
            auto shortDate=[month](const string& d){
                return (month?"":numberPart(d,5)+"月")+numberPart(d,8)+"日";
            };
            detail=shortDate(from)+" – "+shortDate(to);
        }
    }
    if(!detail.empty()) detail+="  ·  ";
    return {title,detail+to_string(row.count)+" 项"};
}

string captionFor(const string& filename,float width,float size){
    // At very small sizes the beginning of every camera filename can be
    // identical. Keep the distinguishing frame number visible when possible.
    if(width>=108 || measure(filename,size)<=width) return filename;
    auto stem=filename.substr(0,filename.rfind('.'));
    if(measure(stem,size)<=width) return stem;
    const auto pos=stem.find_last_not_of("0123456789")+1;
    if(pos==stem.size()) return filename;
    const float digit=measure("0",size);
    if(digit<=0) return filename;
    const auto count=std::size_t(std::max(1.f,(width-measure("…",size))/digit));
    return "…"+stem.substr(stem.size()-std::min(count,stem.size()-pos));
}

// Two narrow outlines stay legible on light and dark photos without a badge.
const string& thumbnailHeart(bool favorite){
    static const string path="M14 24L5 15C-1 8 8 0 14 7C20 0 29 8 23 15Z";
    static const string base=R"(<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" viewBox="0 0 28 28">
        <path fill="none" stroke="#08150f" stroke-opacity=".48" stroke-width="4" stroke-linejoin="round" d=")"+path+R"("/>
        <path stroke="white" stroke-width="2" stroke-linejoin="round" d=")"+path+R"(" fill=")";
    static const string outline=base+R"(none"/></svg>)";
    static const string filled=base+R"(#ef4262"/></svg>)";
    return favorite?filled:outline;
}
}

AlbumPosition& Sprig::albumPosition(){
    return query.empty()?prefs.position(root,favorites):searchPosition;
}
void Sprig::scrollTo(float y){
    if(library.revision<filterRevision || lastRevision!=library.revision) return;
    scroll=std::clamp(y,0.f,std::max(0.f,grid.height-viewH+15));
    // Only deliberate scrolling replaces the anchor. Temporary changes to
    // window size or column count should not shift it a row at a time.
    albumPosition()=grid.positionAt(library.photos(),scroll);
}
float Sprig::timelineWidth() const{
    if(!prefs.timeline || prefs.order.key!=SortKey::Modified || library.photos().empty()) return 0;
    return width-rail<630?24.f:65.f;
}
void Sprig::album(Ui& u){
    const auto& photos=library.photos();
    const auto total=int(photos.size());
    const float space=width-rail, pad=albumPadding();
    const bool welcomePage=library.folders().empty() && !total && !favorites && query.empty();
    albumTitleBar(u,rail+pad,!welcomePage);
    if(welcomePage){
        if(library.ready) welcome(u,false);
        return;
    }
    const bool byDate=prefs.order.key==SortKey::Modified;
    const bool group=byDate && prefs.grouped && !options.continuous;
    const float margin=rail+pad,right=width-pad;
    if(library.revision<filterRevision){
        albumBar(u,margin,right,-1);
        return;
    }
    const float timeW=timelineWidth();
    const float room=right-margin-timeW;
    const auto sizing=GridSize::fit(room,prefs.tile,dpi);
    const auto cards=FolderGrid::fit(room,prefs.tile,int(library.cards().size()));
    const float top=group?114:123;
    const float viewport=std::max(36.f,height-top);
    const float track=timeW>0?std::max(12.f,viewport-50):0;
    if(lastRevision!=library.revision || sizing.columns!=columns || grid.trackHeight!=track ||
       grid.leading!=cards.height || viewH!=viewport || grid.tileSize!=sizing.side || grid.gap!=sizing.gap ||
       grid.grouped!=group || grid.chronological!=byDate || (grid.captionHeight>0)!=prefs.showNames){
        const bool photosChanged=lastRevision!=library.revision;
        columns=sizing.columns; viewH=viewport; lastRevision=library.revision;
        grid.build(photos,sizing,group,viewH,prefs.showNames,byDate,track,cards.height);
        scroll=grid.scrollFor(photos,albumPosition());
        // A refreshed list can keep the same EUI pointer target.
        if(!photosChanged) hovered.clear();
    }
    if(jump>=0){
        if(jump<total){
            scrollTo(grid.yFor(jump)); flash=photos[jump].path; highlightEnd=now()+1.2;
        }
        jump=-1;
    }
    const float maxScroll=std::max(0.f,grid.height-viewH+15);
    scroll=std::clamp(scroll,0.f,maxScroll);
    int first=grid.firstAt(scroll);
    albumBar(u,margin,right,first);
    if(!total && !cards.height){
        label(u,"empty",library.busy?"正在查找照片和视频…":!query.empty()?"没有找到匹配的照片或视频":favorites?"点击缩略图上的爱心，添加到收藏":"这个文件夹里还没有可显示的照片或视频",
              rail,top+viewH*.42f,space,40,16,theme.gray,400,Align::Center);
        return;
    }
    auto onWheel=[this](const core::ScrollEvent& e){
        const auto delta=wheel(e,88);
        if(ctrlDown()){
            if(delta) prefs.setTile(prefs.tile+(delta>0?12:-12));
        } else {scrollTo(scroll-delta);hovered.clear();}
    };
    const float side=sizing.side, caption=grid.captionHeight;
    const float pitch=columns>1?(room-side)/(columns-1):0.f;
    const float radius=std::min(9.f,side*.0625f);
    GridHint tip;
    const int edge=int(std::round(side*dpi));
    int firstTile=total,endTile=0;
    u.stack("grid").position(margin-4,top).size(room+8,viewH).clip()
        .onFileDrop(dropHandler()).onScroll(onWheel).content([&]{
        if(scroll<cards.height) folderCards(u,cards,tip,onWheel);
        for(int i=grid.rowAt(scroll); i>=0 && i<int(grid.rows.size());++i){
            const auto& row=grid.rows[i];
            float y=std::round((row.y-scroll+top)*dpi)/dpi-top;
            if(y>=viewH) break;
            if(row.header){
                const auto [title,detail]=heading(row,photos);
                string id="date."+to_string(i);
                const float h=grid.headerHeight,font=h<38?15.f:17.f;
                const float tw=std::min(room-34,measure(title,font,650)+4);
                const float dw=std::min(room-tw-34,measure(detail,13)+4);
                label(u,id+".text",title,4,y,tw,h,font,theme.ink,650);
                label(u,id+".day",detail,tw+12,y+1,dw,h,13,theme.gray);
                icon(u,id+".down","down",tw+dw+16,y+(h-14)/2,14,theme.gray);
                u.rect(id).position(4,y).size(tw+dw+30,h).color(clear).onScroll(onWheel)
                    .accessibleName(title+" "+detail+"，跳转到日期")
                    .onClick([this]{openCalendar();}).build();
                continue;
            }
            if(y+side+caption<0) continue;
            firstTile=std::min(firstTile,row.first);
            endTile=row.first+row.count;
            for(int c=0;c<row.count;c++){
                int index=row.first+c;
                const auto& p=photos[index];
                string id="thumb."+to_string(index);
                float x=std::round((margin+c*pitch)*dpi)/dpi-margin+4;
                int seconds=0;
                auto img=images.thumbnail(p,edge,&seconds);
                if(img && *img){
                    u.image(id+".image").position(x,y).size(side,side).texture(*img)
                        .fit(eui::ImageFit::Stretch).radius(radius).build();
                }else{
                    box(u,id+".loading",x,y,side,side,theme.line,radius);
                    if(img){
                        icon(u,id+".broken","image",x+side/2-10,y+side/2-10,20,theme.gray);
                        if(!prefs.showNames && side>80)
                            label(u,id+".error",p.name,x+4,y+side/2+12,side-8,24,12,theme.gray,400,Align::Center);
                    }
                }
                if(isVideo(p.name)){
                    string time=seconds?videoTime(seconds):"";
                    float tag=measure(time,12,550)+26;
                    if(time.empty() || side<tag+12){time.clear();tag=20;}
                    float tx=x+(side<60?3:6),ty=y+side-(side<60?23:26);
                    box(u,id+".tag",tx,ty,tag,20,rgb(0x0a1611,.74f),6);
                    icon(u,id+".play","play",tx+3,ty+3,14,white);
                    if(!time.empty()) label(u,id+".time",time,tx+19,ty,tag-20,20,12,white,550);
                }
                if(prefs.showNames){
                    const float size=side<80?11.f:13.f;
                    label(u,id+".name",captionFor(p.name,side-2,size),x+1,y+side,side-2,caption,size,
                          hovered==id?theme.green:theme.ink,400,Align::Center);
                    if(hovered==id && measure(p.name,size)>side-2){
                        tip={p.name,x+side/2,y+side,caption};
                    }
                }
                if(flash==p.path && now()<highlightEnd){
                    u.rect(id+".flash").position(x-1,y-1).size(side+2,side+2).radius(radius+1)
                        .border(2,theme.green).color(clear).onTimer(.2f,[]{app::requestUpdate();}).build();
                }
                float hit=std::min(36.f,side*.42f);
                const bool starred=library.isFavorite(p.path);
                if(hovered==id || starred){
                    const float size=std::min(23.f,hit*.88f),inset=(hit-size)/2;
                    artwork(u,id+".heart",thumbnailHeart(starred),x+side-size-inset,y+inset,size,
                            alpha(white,hovered==id?.96f:.84f));
                }
                u.rect(id).position(x,y).size(side,side+caption).color(clear).accessibleName(p.name).onScroll(onWheel)
                    .onFileDrop(dropHandler())
                    .onHover([this,id](bool over){hover(id,over);})
                    .onRelease([this,hit,index](auto& e,auto& b){
                        float px=float(e.x-b.x),py=float(e.y-b.y);
                        if(index>=int(library.photos().size()) || px<0||py<0||px>=b.width||py>=b.height||e.action!=eui::PointerAction::Release) return;
                        const auto& photo=library.photos()[index];
                        if(px>b.width-hit*dpi && py<hit*dpi) library.favorite(photo.path);
                        else open({photo.path,library.snapshot(),index});
                    }).build();
            }
        }
    }).build();
    if(firstTile<endTile) images.prefetch(photos,firstTile,endTile,edge,columns);
    if(timeW>0){
        float x=right-3, y=top+22;
        box(u,"axis",x,y,2,track,theme.line,1);
        int n=0;
        for(auto& tick:grid.ticks){
            auto id="tick"+to_string(n++);
            box(u,id,x-6,y+tick.y,8,1,theme.track);
            if(timeW>40) label(u,id+".t",tick.label,x-59,y+tick.y-12,47,24,12,theme.gray,400,Align::Right);
        }
        float thumb=std::min(32.f,track);
        const float start=grid.folderFraction();
        float pos=scroll<grid.leading?scroll/grid.height:start+(1-start)*float(first)/total;
        if(scroll>=maxScroll && maxScroll>0) pos=1;
        box(u,"position",x-2,y+pos*(track-thumb),6,thumb,theme.green,3);
        auto seek=[this,y,track,total,maxScroll,start](double py){
            float f=std::clamp((float(py)/dpi-y)/track,0.f,1.f);
            if(f<start){scrollTo(f*grid.height);return;}
            f=(f-start)/(1-start);
            scrollTo(f>=.995f?maxScroll:grid.yFor(std::min(total-1,int(f*total))));
        };
        u.rect("seek").position(right-timeW,top).size(timeW+14,viewH).color(clear)
            .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);}).onScroll(onWheel).build();
    } else if(maxScroll>0) {
        const float thumb=std::max(30.f,viewH*viewH/(viewH+maxScroll));
        box(u,"scrollbar",width-10,top+scroll*(viewH-thumb)/maxScroll,5,thumb,theme.track,2.5f);
        auto seek=[this,top,thumb,maxScroll](double py){
            scrollTo(std::clamp((float(py)/dpi-top-thumb/2)/(viewH-thumb),0.f,1.f)*maxScroll);
        };
        u.rect("scroll.seek").position(width-16,top).size(16,viewH).color(clear)
            .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);}).onScroll(onWheel).build();
    }
    if(!tip.text.empty()) showHint(u,tip.text,margin-4+tip.x,top+tip.y,top+tip.y+tip.h);
}
void Sprig::openCalendar(){
    datePrefix.clear();
    dateScroll=0;
    modal=Modal::Date;
}
void Sprig::calendar(Ui& u){
    float w=std::min(390.f,width-24),h=std::min(440.f,height-36),x=(width-w)/2,y=(height-h)/2;
    u.rect("date.bg").position(x,y).size(w,h).color(theme.surface).radius(16).blockPointer().build();
    auto page=[this](const string& prefix){datePrefix=prefix;dateScroll=0;};
    if(!datePrefix.empty()) button(u,"date.back","left","",x+14,y+15,34,34,[this,page]{page(datePrefix.substr(0,datePrefix.size()==7?4:0));});
    label(u,"date.title",datePrefix.empty()?"跳转到日期":datePrefix,x+(datePrefix.empty()?22:60),y+12,230,40,18,theme.ink,650);
    button(u,"date.close","close","",x+w-52,y+16,34,34,[this]{modal=Modal::None;});
    vector<Day> list;
    for(const auto& d:grid.dateIndex(library.photos())){
        if(d.day.size()!=10 || d.day.rfind(datePrefix,0)!=0) continue;
        auto key=d.day.substr(0,datePrefix.empty()?4:datePrefix.size()==4?7:10);
        if(!list.empty() && list.back().day==key) list.back().count+=d.count;
        else list.push_back({key,d.first,d.count});
    }
    dateScroll=std::clamp(dateScroll,0.f,std::max(0.f,float(list.size())*45-h+79));
    auto wheelDate=[this](const core::ScrollEvent& e){dateScroll-=wheel(e,80);};
    const auto fill=buttonFill(Soft);
    u.stack("date.list").position(x+14,y+61).size(w-28,h-77).clip().onScroll(wheelDate).content([&]{
        for(int i=int(dateScroll/45);i<int(list.size());++i){
            const auto& item=list[i]; float top=i*45-dateScroll;
            if(top>h-77) break;
            auto id="period"+to_string(i);
            u.rect(id).position(0,top).size(w-70,41).states(fill.resting,fill.hover,fill.pressed).radius(8).onScroll(wheelDate)
                .onClick([this,first=item.first]{jump=first;modal=Modal::None;}).build();
            label(u,id+"d",dateName(item.day),13,top,165,41,15);
            label(u,id+"n",to_string(item.count)+" 项",w-193,top,108,41,13,theme.gray,400,Align::Right);
            if(item.day.size()<10) button(u,id+"next","right","",w-66,top,36,41,[page,day=item.day]{page(day);},Soft);
        }
    }).build();
}
} // namespace sprig
