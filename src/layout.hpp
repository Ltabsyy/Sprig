// SPDX-License-Identifier: MIT
#pragma once

#include "library.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace sprig {

enum class Period { Day, Week, Month, Year };

struct Row {
    int first, count; // Header rows cover the entire date group.
    float y;
    bool header;
    Period period = Period::Day;
};
struct Day {
    std::string day;
    int first, count;
};
struct Tick {
    float y;
    std::string label;
};

struct GridSize {
    int columns;
    float side, gap;

    static GridSize fit(float room, int requested, float dpi) {
        // Fill the row, aligning the edges to device pixels. Spread the last
        // few spare pixels across gaps when placing individual tiles.
        const float gap = std::round(std::clamp(requested * .032f, 2.f, 8.f) * dpi) / dpi;
        const int n = std::max(1, int(std::round((room+gap)/(requested+gap))));
        const float side = std::floor((room-(n-1)*gap)*dpi/n) / dpi;
        return {n, std::max(1.f,side), gap};
    }
};

// Folder covers and photos share one scroll area, but only photos participate
// in date groups and in the viewer's next/previous order.
struct FolderGrid {
    static constexpr float gap=12, caption=36;
    int columns=1;
    float width=0, cover=0, pitch=0, height=0;

    static FolderGrid fit(float room,int tile,int count) {
        if(!count) return {};
        const float target=std::clamp(float(tile),148.f,222.f);
        const int columns=std::max(1,int(std::round((room+gap)/(target+gap))));
        const float width=(room+gap)/columns-gap;
        const float cover=std::round(width*.62f);
        const float pitch=cover+caption+gap;
        return {columns,width,cover,pitch,8+((count+columns-1)/columns)*pitch};
    }
};

// Store row boundaries, not per-image rectangles. A viewport needs one
// binary search, followed by a forward walk over only the visible rows.
struct Layout {
    float tileSize = 0, gap = 0, headerHeight = 0, captionHeight = 0;
    bool grouped = false, chronological = false;
    std::vector<Row> rows;
    std::vector<Day> days;
    std::vector<Tick> ticks;
    float height = 0, leading = 0, trackHeight = 0;

    // A continuous grid without a timeline only needs dates when the user
    // opens the calendar. Keep the index until the next layout rebuild.
    const std::vector<Day>& dateIndex(const std::vector<Photo>& photos) {
        if (!chronological || !days.empty()) return days;
        for (int i = 0; i < int(photos.size()); ++i) {
            if (days.empty() || days.back().day != photos[i].day)
                days.push_back({photos[i].day, i, 0});
            ++days.back().count;
        }
        return days;
    }

    void build(const std::vector<Photo>& photos, GridSize size, bool groupDates,
               float viewportHeight, bool captions = false, bool byDate = true,
               float timelineHeight = -1, float folderHeight = 0) {
        rows.clear();
        days.clear();
        ticks.clear();
        height = leading = folderHeight;
        const int columns = std::max(1, size.columns);
        tileSize = size.side;
        gap = size.gap;
        captionHeight = captions ? (tileSize < 80 ? 20.f : 26.f) : 0.f;
        headerHeight = tileSize < 80 ? 32.f : tileSize < 144 ? 38.f : 46.f;
        chronological = byDate;
        grouped = byDate && groupDates;
        const int total = int(photos.size());
        trackHeight = byDate ? (timelineHeight < 0 ? viewportHeight : timelineHeight) : 0;
        if (grouped || trackHeight > 0) dateIndex(photos);
        auto appendRows = [&](int first, int count) {
            while (count > 0) {
                const int n = std::min(columns, count);
                rows.push_back({first, n, height, false});
                height += tileSize + captionHeight + gap;
                count -= n;
                first += n;
            }
        };
        if (grouped) {
            // Keep the day index intact for the timeline and precise calendar
            // jumps. Only the visible grid headings use coarser time periods.
            const float pitch = std::max(1.f, tileSize + captionHeight + gap);
            const float page = std::max(1.f, (viewportHeight-headerHeight+gap)/pitch);
            const int goal = std::min(int(std::ceil(page)), std::max(3, int(std::ceil(page*.75f))));
            groupDatesByDensity(columns, goal, [&](int first, int count, Period period) {
                rows.push_back({first, count, height, true, period});
                height += headerHeight;
                appendRows(first, count);
            });
        } else {
            appendRows(0, total);
        }
        if (trackHeight > 0 && total) makeTicks(total);
    }

    float folderFraction() const { return height>0 ? leading/height : 0; }

    int rowAt(float scrollY) const {
        if (rows.empty()) return -1;
        const auto end = std::upper_bound(rows.begin(), rows.end(), scrollY,
            [](float y, const Row& row){ return y < row.y; });
        return std::max(0, int(end - rows.begin()) - 1);
    }
    int firstAt(float scrollY) const {
        int i = rowAt(scrollY);
        if (i < 0) return -1;
        // If the viewport starts in a gap, its first visible photo
        // belongs to the following row, even when a heading comes next.
        if (!rows[i].header && scrollY >= rows[i].y + tileSize + captionHeight && i + 1 < int(rows.size()))
            ++i;
        return rows[i].first;
    }
    float yFor(int index, bool includeHeading = true) const {
        const auto end = std::upper_bound(rows.begin(), rows.end(), index,
            [](int i, const Row& row){ return i < row.first; });
        if (end == rows.begin()) return 0;
        int i = int(end - rows.begin()) - 1;
        if (includeHeading && i > 0 && rows[i-1].header) --i;
        return rows[i].y;
    }
    AlbumPosition positionAt(const std::vector<Photo>& photos, float scroll) const {
        if (scroll <= 0) return {};
        if (scroll < leading) return {-1,0,scroll/leading};
        const int index = firstAt(scroll);
        if (index < 0 || index >= int(photos.size())) return {};
        const float y = yFor(index, false);
        const float extent = scroll < y ? y-yFor(index)+gap : tileSize+captionHeight;
        const float offset = std::clamp((scroll-y)/std::max(1.f,extent), -1.f, 1.f);
        return {index, photos[index].pathKey(), offset};
    }
    float scrollFor(const std::vector<Photo>& photos, AlbumPosition& position) const {
        if (position.index < 0) return std::max(0.f,position.offset)*leading;
        if (photos.empty()) return 0;
        // Most restores are a single lookup. Locate the photo again only if
        // the index changed, falling back to its old rank if it disappeared.
        int index = std::min(position.index, int(photos.size())-1);
        if (photos[index].pathKey() != position.pathKey) {
            auto found = std::find_if(photos.begin(), photos.end(), [&](const Photo& p) {
                return p.pathKey() == position.pathKey;
            });
            if (found != photos.end()) position.index = index = int(found-photos.begin());
        }
        const float y = yFor(index, false);
        const float extent = position.offset < 0 ? y-yFor(index)+gap : tileSize+captionHeight;
        return std::max(0.f, y+position.offset*extent);
    }

private:
    struct DateKey {
        int year = 0, month = 0, week = 0;
        int end = 0; // Exclusive end of a settled interval, only at its first day.

        explicit DateKey(const std::string& iso) {
            int y, m, d;
            if (iso.size() != 10 || std::sscanf(iso.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3 ||
                y < 1 || m < 1 || m > 12 || d < 1) return;
            // 0001-01-01 was a Monday. Local calendar days, independent of DST.
            constexpr int start[] = {0,31,59,90,120,151,181,212,243,273,304,334,365};
            const bool leap = y%4 == 0 && (y%100 != 0 || y%400 == 0);
            if (d > start[m]-start[m-1]+(m==2 && leap)) return;
            year = y;
            month = y*12+m;
            const int prev = y-1;
            const int ordinal = prev*365+prev/4-prev/100+prev/400+start[m-1]+(m>2 && leap)+d-1;
            week = ordinal/7;
        }
        int key(Period p) const {
            return p == Period::Week ? week : p == Period::Month ? month : year;
        }
    };

    template<class Emit>
    void groupDatesByDensity(int columns, int goal, Emit emit) const {
        // Work only on the filtered dates. A dense day always survives; a
        // dense week or month then forms a boundary for the sparser runs.
        // This makes the partition independent of scroll position and order.
        const int n = int(days.size());
        std::vector<DateKey> dates;
        dates.reserve(n);
        auto enough = [&](int photos) { return 1+(photos-1)/columns >= goal; };
        auto count = [&](int i,int j) { return days[j-1].first+days[j-1].count-days[i].first; };
        for (int i = 0; i < n; ++i) {
            auto& key = dates.emplace_back(days[i].day);
            if (!key.year || enough(days[i].count)) key.end = i+1;
        }
        for (auto unit : {Period::Week,Period::Month,Period::Year}) {
            for (int i = 0; i < n;) {
                auto& start = dates[i];
                if (start.end) { i = start.end; continue; }
                int j = i+1;
                while (j < n && !dates[j].end && dates[j].key(unit) == start.key(unit)) ++j;
                if (unit == Period::Year || enough(count(i,j))) start.end = j;
                i = j;
            }
        }
        for (int i = 0; i < n;) {
            const int j = dates[i].end;
            // A short final interval still gets the most precise fitting title.
            const auto period = j == i+1 ? Period::Day :
                dates[i].week == dates[j-1].week ? Period::Week :
                dates[i].month == dates[j-1].month ? Period::Month : Period::Year;
            emit(days[i].first, count(i,j), period);
            i = j;
        }
    }

    void makeTicks(int total) {
        // Years take precedence over months, then individual days. Positions
        // use image rank rather than calendar duration or group geometry.
        const float start = trackHeight*folderFraction();
        auto unpad = [](std::string_view s) {
            if (s.size() == 2 && s.front() == '0') s.remove_prefix(1);
            return std::string(s);
        };
        for (int tier = 0; tier < 3; ++tier) {
            std::string_view last;
            for (const auto& group : days) {
                const std::string_view date = group.day;
                if (date.size() != 10) continue;
                const bool year = date.substr(0, 4) != last.substr(0, 4);
                const bool month = date.substr(0, 7) != last.substr(0, 7);
                last = date;
                if (tier != (year ? 0 : month ? 1 : 2)) continue;
                const float y = start + float(double(trackHeight-start) * group.first / total);
                const auto next = std::lower_bound(ticks.begin(), ticks.end(), y,
                    [](const Tick& tick, float value){ return tick.y < value; });
                if ((next != ticks.end() && next->y - y < 32) ||
                    (next != ticks.begin() && y - (next-1)->y < 32)) continue;
                const auto m = unpad(date.substr(5, 2));
                ticks.insert(next, Tick{y, year ? std::string(date.substr(0, 4))
                    : month ? m + "月" : m + "." + unpad(date.substr(8, 2))});
            }
        }
    }
};

} // namespace sprig
