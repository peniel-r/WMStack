#ifndef WMSTACK_TILES_H
#define WMSTACK_TILES_H

// The arithmetic of dynamic layouts, without windows. Their zones always come from cutting the area in
// two, and the parts again. No tree is kept: the cuts are found again from the zones, so sizes that were
// changed with the mouse or the keyboard need no extra care.
//
// `aspect` is the width of the whole area divided by its height, in pixels.

#include "zones.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

constexpr double TILE_EPS     = 1e-4;
constexpr double MIN_TILE_DIM = 0.10; // Of the area; no zone gets smaller

typedef struct {
    double w;
    double h;
} TileSize;

static inline Zone tiles_bounds(const Zone *zones, uint32_t set) {
    double x0 = 1.0, y0 = 1.0, x1 = 0.0, y1 = 0.0;
    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT; i++) {
        if ((set & (1u << i)) != 0) {
            x0 = fmin(x0, zones[i].x);
            y0 = fmin(y0, zones[i].y);
            x1 = fmax(x1, zones[i].x + zones[i].w);
            y1 = fmax(y1, zones[i].y + zones[i].h);
        }
    }
    return (Zone){ .x = x0, .y = y0, .w = x1 - x0, .h = y1 - y0 };
}

// A line that crosses no zone of the set. Of several, the one closest to the middle, because that is
// where zones are cut. `first` gets the zones before it.
static inline bool tiles_find_line(const Zone *zones, uint32_t set, bool horizontal, uint32_t *first) {
    Zone   all    = tiles_bounds(zones, set);
    double start  = horizontal ? all.x : all.y;
    double end    = start + (horizontal ? all.w : all.h);
    double best   = 2.0;
    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT; i++) {
        double line = horizontal ? zones[i].x + zones[i].w : zones[i].y + zones[i].h;
        if ((set & (1u << i)) == 0 || line > end - TILE_EPS) {
            continue;
        }
        uint32_t before  = 0;
        bool     crosses = false;
        for (size_t k = 0; k < MAX_ZONES_PER_LAYOUT; k++) {
            if ((set & (1u << k)) == 0) {
                continue;
            }
            double from = horizontal ? zones[k].x : zones[k].y;
            double to   = from + (horizontal ? zones[k].w : zones[k].h);
            crosses |= from < line - TILE_EPS && to > line + TILE_EPS;
            before  |= to <= line + TILE_EPS ? 1u << k : 0;
        }
        double off = fabs(line - (start + end) / 2.0);
        if (!crosses && off < best - TILE_EPS) {
            best   = off;
            *first = before;
        }
    }
    return best < 2.0;
}

// Zones are cut across their longer side, so that is where the last cut is looked for first
static inline bool tiles_find_cut(const Zone *zones, uint32_t set, double aspect, bool *horizontal, uint32_t *first) {
    Zone all    = tiles_bounds(zones, set);
    *horizontal = all.w * aspect >= all.h;
    if (tiles_find_line(zones, set, *horizontal, first)) {
        return true;
    }
    *horizontal = !*horizontal;
    return tiles_find_line(zones, set, *horizontal, first);
}

static inline bool tiles_is_single(uint32_t set) {
    return (set & (set - 1)) == 0;
}

static inline TileSize tiles_minimum(const Zone *zones, const TileSize *mins, uint32_t set, double aspect) {
    if (tiles_is_single(set)) {
        return mins[__builtin_ctz(set)];
    }
    bool     horizontal = false;
    uint32_t first      = 0;
    if (!tiles_find_cut(zones, set, aspect, &horizontal, &first)) {
        return (TileSize){};
    }
    TileSize a = tiles_minimum(zones, mins, first, aspect), b = tiles_minimum(zones, mins, set & ~first, aspect);
    return horizontal ? (TileSize){ a.w + b.w, fmax(a.h, b.h) } : (TileSize){ fmax(a.w, b.w), a.h + b.h };
}

// Stretches the zones of a set to fill `area`. Each part keeps its share, unless a window in it needs
// more. With `even`, every part gets the share of its number of zones instead.
static inline void tiles_fill(Zone *zones, const TileSize *mins, uint32_t set, Zone area, double aspect, bool even) {
    if (tiles_is_single(set)) {
        area.padding_px = zones[__builtin_ctz(set)].padding_px;
        zones[__builtin_ctz(set)] = area;
        return;
    }
    Zone     old        = tiles_bounds(zones, set);
    bool     horizontal = false;
    uint32_t first      = 0;
    if (!tiles_find_cut(zones, set, aspect, &horizontal, &first)) {
        return;
    }
    uint32_t second = set & ~first;
    Zone     part   = tiles_bounds(zones, first);
    TileSize need_a = tiles_minimum(zones, mins, first, aspect), need_b = tiles_minimum(zones, mins, second, aspect);
    double   share  = even ? (double)__builtin_popcount(first) / __builtin_popcount(set)
                           : horizontal ? part.w / old.w : part.h / old.h;
    double   size   = horizontal ? area.w : area.h;
    double   min_a  = horizontal ? need_a.w : need_a.h, min_b = horizontal ? need_b.w : need_b.h;
    double   at     = min_a + min_b <= size ? fmin(fmax(size * share, min_a), size - min_b)
                                            : size * min_a / (min_a + min_b); // Both have to do with less
    Zone a = area, b = area;
    if (horizontal) {
        a.w  = at;
        b.x += at;
        b.w -= at;
    } else {
        a.h  = at;
        b.y += at;
        b.h -= at;
    }
    tiles_fill(zones, mins, first, a, aspect, even);
    tiles_fill(zones, mins, second, b, aspect, even);
}

// Fits the zones to the windows' minimum sizes. Returns false if there is not enough room for all.
static inline bool tiles_fit(Zone *zones, const TileSize *mins, size_t count, double aspect, bool even) {
    uint32_t all  = (1u << count) - 1;
    TileSize need = tiles_minimum(zones, mins, all, aspect);
    tiles_fill(zones, mins, all, (Zone){ .w = 1.0, .h = 1.0 }, aspect, even);
    return need.w <= 1.0 + TILE_EPS && need.h <= 1.0 + TILE_EPS;
}

// Cuts a zone in two. The new part gets `share` of it and comes after or before the rest, on screen and
// in the numbering.
static inline void tiles_split(Zone *zones, size_t count, size_t index, bool horizontal, bool after, double share) {
    Zone rest = zones[index], added = rest;
    if (horizontal) {
        added.w = rest.w * share;
        rest.w -= added.w;
        (after ? &added : &rest)->x += after ? rest.w : added.w;
    } else {
        added.h = rest.h * share;
        rest.h -= added.h;
        (after ? &added : &rest)->y += after ? rest.h : added.h;
    }
    memmove(&zones[index + 1], &zones[index], (count - index) * sizeof(Zone));
    zones[index]     = after ? rest : added;
    zones[index + 1] = after ? added : rest;
}

// A zone together with what it was cut from
static inline uint32_t tiles_family(const Zone *zones, size_t count, size_t index, double aspect) {
    uint32_t set  = (1u << count) - 1;
    uint32_t self = 1u << index;
    while (!tiles_is_single(set)) {
        bool     horizontal = false;
        uint32_t first      = 0;
        if (!tiles_find_cut(zones, set, aspect, &horizontal, &first)) {
            break;
        }
        uint32_t with = (first & self) != 0 ? first : set & ~first;
        if (with == self) {
            break;
        }
        set = with;
    }
    return set;
}

// Takes a zone out. What it was cut from gets its place.
static inline void tiles_remove(Zone *zones, size_t count, size_t index, double aspect) {
    static const TileSize none[MAX_ZONES_PER_LAYOUT] = {};
    uint32_t set = tiles_family(zones, count, index, aspect), rest = set & ~(1u << index);
    if (rest != 0) {
        tiles_fill(zones, none, rest, tiles_bounds(zones, set), aspect, false);
    }
    memmove(&zones[index], &zones[index + 1], (count - index - 1) * sizeof(Zone));
}

// Undoes tiles_remove(): `zone` was cut from `space`. Returns false if other zones are there now.
static inline bool tiles_put_back(Zone *zones, size_t count, Zone zone, Zone space, double aspect, size_t *index) {
    static const TileSize none[MAX_ZONES_PER_LAYOUT] = {};
    uint32_t inside = 0;
    double   area   = 0.0;
    size_t   from = count, to = 0;
    for (size_t i = 0; i < count; i++) {
        const Zone *z = &zones[i];
        if (z->x > space.x - TILE_EPS && z->y > space.y - TILE_EPS && z->x + z->w < space.x + space.w + TILE_EPS &&
            z->y + z->h < space.y + space.h + TILE_EPS) {
            inside |= 1u << i;
            area   += z->w * z->h;
            from    = i < from ? i : from;
            to      = i + 1;
        }
    }
    bool horizontal = zone.w < space.w - TILE_EPS;
    bool after      = horizontal ? zone.x > space.x + TILE_EPS : zone.y > space.y + TILE_EPS;
    Zone rest       = space;
    if (horizontal) {
        rest.w -= zone.w;
        rest.x += after ? 0.0 : zone.w;
    } else {
        rest.h -= zone.h;
        rest.y += after ? 0.0 : zone.h;
    }
    if (inside == 0 || fabs(area - space.w * space.h) > TILE_EPS || rest.w < TILE_EPS || rest.h < TILE_EPS) {
        return false;
    }
    tiles_fill(zones, none, inside, rest, aspect, false);
    *index = after ? to : from;
    memmove(&zones[*index + 1], &zones[*index], (count - *index) * sizeof(Zone));
    zones[*index] = zone;
    return true;
}

// One zone on the left, the others below each other on the right
static inline void tiles_main_stack(Zone *zones, size_t count, double share) {
    zones[0] = (Zone){ .w = count > 1 ? share : 1.0, .h = 1.0 };
    for (size_t i = 1; i < count; i++) {
        double height = 1.0 / (double)(count - 1);
        zones[i] = (Zone){ .x = share, .y = (double)(i - 1) * height, .w = 1.0 - share, .h = height };
    }
}

// Moves a line and every zone edge on it. `mins` may be nullptr. Returns false if nothing could move.
static inline bool tiles_move_line(Zone *zones, const TileSize *mins, size_t count, bool horizontal, double line,
                                   double delta, bool *changed) {
    if (line <= TILE_EPS || line >= 1.0 - TILE_EPS) {
        return false; // The edge of the screen
    }

    bool has_before = false;
    bool has_after  = false;
    for (size_t i = 0; i < count; i++) {
        double pos  = horizontal ? zones[i].x : zones[i].y;
        double size = horizontal ? zones[i].w : zones[i].h;
        double min  = mins == nullptr ? MIN_TILE_DIM : horizontal ? mins[i].w : mins[i].h;
        double room = fmax(size - min, 0.0);
        if (fabs(pos + size - line) < TILE_EPS) {
            has_before = true;
            delta      = fmax(delta, -room);
        } else if (fabs(pos - line) < TILE_EPS) {
            has_after = true;
            delta     = fmin(delta, room);
        }
    }
    if (!has_before || !has_after || fabs(delta) < 1e-5) {
        return false;
    }

    for (size_t i = 0; i < count; i++) {
        double *pos  = horizontal ? &zones[i].x : &zones[i].y;
        double *size = horizontal ? &zones[i].w : &zones[i].h;
        if (fabs(*pos + *size - line) < TILE_EPS) {
            *size += delta;
            changed[i] = true;
        } else if (fabs(*pos - line) < TILE_EPS) {
            *pos  += delta;
            *size -= delta;
            changed[i] = true;
        }
    }
    return true;
}

#endif // WMSTACK_TILES_H
