// SPDX-License-Identifier: MIT
#include "layout.hpp"
#include <cassert>
#include <initializer_list>

using namespace sprig;
namespace {
std::vector<Photo> sample(std::initializer_list<std::pair<const char*,int>> dates) {
    std::vector<Photo> result;
    for (auto [date, count] : dates)
        for (int i=0; i<count; ++i) { result.emplace_back(); result.back().day=date; }
    return result;
}

std::vector<Period> periods(const Layout& grid, int total) {
    std::vector<Period> result;
    int next=0, end=0;
    for (const auto& row : grid.rows) {
        assert(row.first==next && row.count>0);
        if (row.header) {
            assert(end==next);
            end=next+row.count;
            result.push_back(row.period);
        } else {
            assert(next+row.count<=end);
            for(int i=0;i<row.count;++i) assert(grid.yFor(next+i,false)==row.y);
            next+=row.count;
        }
    }
    assert(next==end && next==total);
    return result;
}

void scrollPositions() {
    auto photos=sample({{"2026-02-02",24},{"2026-02-01",20}});
    for(int i=0;i<int(photos.size());++i) photos[i].path="test/"+std::to_string(i)+".jpg";
    Layout grid;
    grid.build(photos,{4,92,8},true,270);
    // Include partial rows, gaps, and the start and middle of a heading.
    for(float y:{0.f,1.25f,38.f,110.75f,130.f,135.f,138.f,256.f,629.f,634.5f,638.f,661.5f,676.f}){
        auto pos=grid.positionAt(photos,y);
        assert(std::abs(grid.scrollFor(photos,pos)-y)<.001f);
    }
    auto pos=grid.positionAt(photos,grid.yFor(12,false)+23);
    assert(pos.index==12 && pos.offset==.25f);
    // Resizing can move the anchor into the middle of another row. Keep the
    // same photo visible and the same fraction of that row above the grid.
    grid.build(photos,{5,120,5},false,360,true);
    assert(grid.scrollFor(photos,pos)==grid.yFor(12,false)+36.5f);
    grid.build(photos,{4,92,8},true,270);
    assert(grid.scrollFor(photos,pos)==grid.yFor(12,false)+23);
    auto top=grid.positionAt(photos,0);
    const auto key=photos[12].pathKey();
    photos.insert(photos.begin(),5,Photo{"new.jpg","","2026-02-02"});
    grid.build(photos,{4,92,8},true,270);
    assert(grid.scrollFor(photos,top)==0);
    assert(grid.scrollFor(photos,pos)==grid.yFor(17,false)+23);
    assert(pos.index==17 && photos[17].pathKey()==key);
    photos.erase(photos.begin()+17);
    grid.build(photos,{4,92,8},true,270);
    assert(grid.scrollFor(photos,pos)==grid.yFor(17,false)+23);
    grid.build({}, {4,92,8},true,270);
    assert(grid.scrollFor({},pos)==0 && grid.positionAt({},123).index==-1);
}

void adaptiveDates() {
    using P=Period;
    Layout grid;
    // Identical viewport and zoom, four different densities. Dense groups
    // in one part of the album must not force finer headings elsewhere.
    auto photos=sample({{"2026-01-02",24},
        {"2026-01-05",6},{"2026-01-06",6},{"2026-01-07",6},{"2026-01-08",6},
        {"2026-02-02",6},{"2026-02-09",6},{"2026-02-16",6},
        {"2026-03-01",2},{"2026-06-12",2},{"2026-11-28",1}});
    auto expected=std::vector<P>{P::Day,P::Week,P::Month,P::Year};
    grid.build(photos,{4,90,10},true,638,false,true,200);
    assert(periods(grid,photos.size())==expected);
    assert(grid.days.size()==11 && grid.days[2].first==30 && grid.days[2].count==6);
    assert(grid.firstAt(grid.yFor(30,false))==28);
    assert(grid.yFor(30,false)<grid.yFor(36,false));
    for (const auto& tick : grid.ticks) assert(tick.y<=200);
    std::reverse(photos.begin(),photos.end());
    std::reverse(expected.begin(),expected.end());
    grid.build(photos,{4,90,10},true,638);
    assert(periods(grid,photos.size())==expected);

    // Same thumbnails, different actual viewport or caption heights.
    photos=sample({{"2026-03-02",9},{"2026-03-03",9}});
    grid.build(photos,{4,90,10},true,330);
    assert(periods(grid,18)==std::vector<P>({P::Day,P::Day}));
    grid.build(photos,{4,90,10},true,500);
    assert(periods(grid,18)==std::vector<P>{P::Week});
    grid.build(photos,{4,90,10},true,500,true);
    assert(periods(grid,18)==std::vector<P>({P::Day,P::Day}));
    grid.build(photos,{2,90,10},true,500);
    assert(periods(grid,18)==std::vector<P>({P::Day,P::Day}));

    // Even the smallest tiles retain dense days. Two sparse runs on either
    // side of a busy day must not be joined through it.
    photos=sample({{"2024-02-01",2},{"2024-02-14",1},{"2024-02-20",360},
                   {"2024-02-21",2},{"2024-02-29",2}});
    grid.build(photos,{20,32,2},true,590);
    assert(periods(grid,367)==std::vector<P>({P::Month,P::Day,P::Month}));

    // Monday to Sunday is a single calendar week even across New Year.
    photos=sample({{"2024-12-30",10},{"2025-01-05",10},{"2025-01-06",1}});
    grid.build(photos,{4,90,10},true,638);
    assert(periods(grid,21)==std::vector<P>({P::Week,P::Day}));
    photos=sample({{"2024-02-29",2},{"2024-03-03",2}});
    grid.build(photos,{4,90,10},true,638);
    assert(periods(grid,4)==std::vector<P>{P::Week});
    photos=sample({{"2026-01-04",1},{"2026-01-05",1},{"",1}});
    grid.build(photos,{4,90,10},true,638);
    assert(periods(grid,3)==std::vector<P>({P::Month,P::Day}));
}
}

int main() {
    adaptiveDates();
    scrollPositions();
    sprig::Layout layout;
    assert(layout.rowAt(0) == -1 && layout.firstAt(0) == -1 && layout.yFor(0) == 0);
    std::vector<sprig::Photo> photos(9);
    for (int i = 0; i < 9; ++i)
        photos[i].day = i < 2 ? "2026-02-03" : i < 7 ? "2026-02-02" : "2026-01-01";

    layout.build(photos, {4,92,8}, false, 450);
    assert(layout.height == 300 && layout.rows.size() == 3 && layout.days.size() == 3);
    assert(layout.rows.back().first == 8 && layout.rows.back().count == 1);
    assert(layout.days[1].first == 2 && layout.days[1].count == 5);
    assert(layout.yFor(2) == 0 && layout.yFor(7) == 100 && layout.yFor(99) == 200);
    assert(layout.firstAt(-1) == 0 && layout.firstAt(91.9f) == 0);
    assert(layout.firstAt(92) == 4 && layout.firstAt(192) == 8 && layout.firstAt(300) == 8);
    assert(layout.ticks.size() == 3 && layout.ticks[0].label == "2026");
    assert(layout.ticks[1].label == "2.2" && layout.ticks[1].y == 100);
    assert(layout.ticks[2].label == "1月" && layout.ticks[2].y == 350);

    layout.build(photos, {4,92,8}, false, 450, false, true, 0);
    assert(layout.days.empty() && layout.ticks.empty());
    assert(layout.dateIndex(photos).size()==3 && layout.days[1].first==2);
    assert(layout.dateIndex(photos)[1].count==5 && layout.ticks.empty());
    layout.build(photos, {4,92,8}, true, 450, false, true, 0);
    assert(layout.days.size()==3 && layout.ticks.empty() && layout.rows.front().header);

    layout.build(photos, {4,92,8}, true, 450);
    assert(periods(layout,9)==std::vector<Period>{Period::Year});
    assert(layout.height==338 && layout.days.size()==3);
    assert(layout.firstAt(130)==4 && layout.yFor(8)==238);
    // On a one-row viewport each of these dates merits its own heading.
    layout.build(photos, {4,92,8}, true, 100, false, true, 450);
    assert(layout.height == 514 && layout.rows.size() == 7);
    assert(layout.rows[2].header && layout.rows[2].count == 5);
    assert(layout.rowAt(37) == 0 && layout.rowAt(38) == 1);
    assert(layout.firstAt(129) == 0 && layout.firstAt(130) == 2);
    assert(layout.yFor(1) == 0 && layout.yFor(2) == 138);
    assert(layout.yFor(5) == 138 && layout.yFor(6) == 276 && layout.yFor(8) == 376);
    assert(layout.firstAt(267) == 2 && layout.firstAt(268) == 6);
    assert(layout.ticks[1].y == 100 && layout.ticks[2].y == 350);

    // A more important year boundary can suppress a nearby month or day.
    photos[8].day = "2025-12-31";
    layout.build(photos, {3,32,8}, false, 135);
    assert(layout.firstAt(32) == 3 && layout.firstAt(71) == 3 && layout.firstAt(72) == 6);
    assert(layout.ticks.size() == 2 && layout.ticks[1].label == "2025");
    layout.build(photos, {0,384,8}, false, 0);
    assert(layout.yFor(8) == 392*8 && layout.ticks.empty());
    layout.build({}, {1,384,8}, true, 450);
    assert(layout.rows.empty() && layout.days.empty() && layout.ticks.empty() && !layout.height);
    for(float dpi : {1.f, 1.25f, 1.5f, 2.f}) {
        for(int width=420; width<1800; width+=23){
            const auto small=sprig::GridSize::fit(float(width),32,dpi);
            assert(small.gap<=2.5f && small.side>=29 && small.side<=34);
            auto used=small.side*small.columns+small.gap*(small.columns-1);
            assert(used<=width+.01f && (width-used)*dpi<small.columns+.01f);
        }
    }
    layout.build(photos,{3,32,2},true,135,true,false);
    assert(layout.dateIndex(photos).empty() && layout.ticks.empty() && layout.rows.size()==3);
    assert(layout.yFor(3)==54 && layout.firstAt(51)==0 && layout.firstAt(52)==3);
    layout.build(photos,{3,32,2},true,135,false,true);
    assert(layout.headerHeight==32 && layout.yFor(0,false)==32 && layout.yFor(2)==0 && layout.yFor(3)==66);

    // Virtualized folder rows are before the first date. Their height must
    // not affect photo indices, including in a directory with no local files.
    assert(sprig::FolderGrid::fit(868,198,4).columns==sprig::GridSize::fit(868,198,1.25f).columns);
    auto covers=sprig::FolderGrid::fit(460,160,10);
    assert(covers.columns==3 && covers.height==8+4*covers.pitch);
    layout.build(photos,{3,120,4},true,300,false,true,250,covers.height);
    assert(layout.yFor(0)==covers.height && layout.days.front().first==0);
    assert(layout.ticks.front().y>0 && layout.ticks.back().y<250);
    auto inside=layout.positionAt(photos,covers.height*.57f);
    assert(std::abs(layout.scrollFor(photos,inside)-covers.height*.57f)<.01f);
    auto date=layout.positionAt(photos,layout.yFor(0)+18);
    assert(std::abs(layout.scrollFor(photos,date)-covers.height-18)<.01f);
    layout.build({},{3,120,4},true,300,false,true,250,covers.height);
    assert(layout.height==covers.height && layout.rowAt(0)<0 && layout.ticks.empty());
    assert(std::abs(layout.scrollFor({},inside)-covers.height*.57f)<.01f);
    assert(sprig::FolderGrid::fit(840,320,0).height==0);
}
