// The arithmetic of dynamic layouts. Opens no windows, so it can run at any time (zig build test-look).
#include "../src/tiles.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

constexpr double WIDE = 1920.0 / 1080.0;

static TileSize g_least[MAX_ZONES_PER_LAYOUT];

static bool same(double a, double b) {
    return fabs(a - b) < 1e-6;
}

static bool is(Zone z, double x, double y, double w, double h) {
    return same(z.x, x) && same(z.y, y) && same(z.w, w) && same(z.h, h);
}

// The zones cover everything and none overlaps another
static bool covers(const Zone *zones, size_t count) {
    double area = 0.0;
    for (size_t i = 0; i < count; i++) {
        const Zone *a = &zones[i];
        area += a->w * a->h;
        if (a->w <= 0.0 || a->h <= 0.0 || a->x < -1e-9 || a->y < -1e-9 || a->x + a->w > 1.0 + 1e-9 ||
            a->y + a->h > 1.0 + 1e-9) {
            return false;
        }
        for (size_t k = 0; k < i; k++) {
            const Zone *b = &zones[k];
            if (a->x < b->x + b->w - 1e-9 && b->x < a->x + a->w - 1e-9 && a->y < b->y + b->h - 1e-9 &&
                b->y < a->y + a->h - 1e-9) {
                return false;
            }
        }
    }
    return fabs(area - 1.0) < 1e-6;
}

static void split(Zone *zones, size_t *count, size_t index, double aspect) {
    tiles_split(zones, *count, index, zones[index].w * aspect >= zones[index].h, true, 0.5);
    (*count)++;
}

static unsigned next_random(unsigned *seed) {
    *seed = *seed * 1103515245u + 12345u;
    return (*seed >> 16) & 0x7FFF;
}

static void test_split_and_close(void) {
    Zone   zones[MAX_ZONES_PER_LAYOUT] = { { .w = 1.0, .h = 1.0 } };
    size_t count = 1;
    split(zones, &count, 0, WIDE);
    CHECK(is(zones[0], 0, 0, 0.5, 1) && is(zones[1], 0.5, 0, 0.5, 1));
    split(zones, &count, 1, WIDE);
    CHECK(is(zones[1], 0.5, 0, 0.5, 0.5) && is(zones[2], 0.5, 0.5, 0.5, 0.5));
    split(zones, &count, 0, WIDE);
    CHECK(count == 4 && covers(zones, count)); // 2x2: both lines go all the way through
    tiles_remove(zones, count--, 3, WIDE);
    CHECK(is(zones[2], 0.5, 0, 0.5, 1)); // The one it was cut from, not the one beside it
    tiles_remove(zones, count--, 2, WIDE);
    CHECK(is(zones[0], 0, 0, 1, 0.5) && is(zones[1], 0, 0.5, 1, 0.5));
    tiles_remove(zones, count--, 0, WIDE);
    CHECK(is(zones[0], 0, 0, 1, 1));
    puts("PASS windows share the place of another one, and it gets the place back");

    unsigned seed = 7;
    for (int run = 0; run < 3000; run++) {
        double aspect = (run & 1) != 0 ? WIDE : 1.0 / WIDE;
        Zone   before[MAX_ZONES_PER_LAYOUT] = {};
        zones[0] = (Zone){ .w = 1.0, .h = 1.0 };
        count    = 1;
        size_t wanted = 1 + next_random(&seed) % (MAX_ZONES_PER_LAYOUT - 1);
        while (count < wanted) {
            split(zones, &count, next_random(&seed) % count, aspect);
        }
        memcpy(before, zones, sizeof(before));
        size_t index = next_random(&seed) % count;
        split(zones, &count, index, aspect);
        CHECK(covers(zones, count));
        tiles_remove(zones, count--, index + 1, aspect);
        for (size_t i = 0; i < count; i++) {
            CHECK(is(zones[i], before[i].x, before[i].y, before[i].w, before[i].h));
        }
        size_t left = next_random(&seed) % count, back = 0;
        if (count > 1) {
            Zone zone = zones[left], space = tiles_bounds(zones, tiles_family(zones, count, left, aspect));
            tiles_remove(zones, count, left, aspect);
            CHECK(covers(zones, count - 1));
            CHECK(tiles_put_back(zones, count - 1, zone, space, aspect, &back) && covers(zones, count));
            for (size_t i = 0; i < count; i++) {
                CHECK(is(zones[i], before[i].x, before[i].y, before[i].w, before[i].h));
            }
        }
        for (int step = 0; step < 6; step++) { // Any order, and with sizes changed in between
            size_t at = next_random(&seed) % count;
            bool   changed[MAX_ZONES_PER_LAYOUT] = {};
            tiles_move_line(zones, nullptr, count, true, zones[at].x + zones[at].w, 0.07, changed);
            tiles_move_line(zones, nullptr, count, false, zones[at].y, -0.05, changed);
            CHECK(covers(zones, count));
            if (count > 1) {
                tiles_remove(zones, count--, at, aspect);
                CHECK(covers(zones, count));
            }
        }
    }
    puts("PASS no gap and no overlap, whatever opens, closes or is resized");
}

static void test_minimum_sizes(void) {
    Zone     zones[MAX_ZONES_PER_LAYOUT] = {};
    TileSize mins[MAX_ZONES_PER_LAYOUT]  = {};
    memcpy(mins, g_least, sizeof(mins));
    tiles_main_stack(zones, 4, 0.6);
    CHECK(covers(zones, 4) && is(zones[0], 0, 0, 0.6, 1) && is(zones[3], 0.6, 2.0 / 3.0, 0.4, 1.0 / 3.0));
    CHECK(tiles_fit(zones, mins, 4, WIDE, false) && is(zones[0], 0, 0, 0.6, 1));

    mins[2] = (TileSize){ 0.45, 0.5 }; // Takes width from the main window and height from both others
    CHECK(tiles_fit(zones, mins, 4, WIDE, false) && covers(zones, 4));
    CHECK(zones[2].w >= 0.45 - 1e-9 && zones[2].h >= 0.5 - 1e-9 && zones[1].h >= 0.1 && zones[3].h >= 0.1);
    mins[1].h = mins[3].h = 0.3;
    CHECK(!tiles_fit(zones, mins, 4, WIDE, false) && covers(zones, 4));

    unsigned seed = 11;
    int      fitted = 0;
    for (int run = 0; run < 3000; run++) {
        size_t count = 1;
        zones[0] = (Zone){ .w = 1.0, .h = 1.0 };
        size_t wanted = 2 + next_random(&seed) % (MAX_ZONES_PER_LAYOUT - 1);
        while (count < wanted) {
            split(zones, &count, next_random(&seed) % count, WIDE);
        }
        for (size_t i = 0; i < count; i++) {
            mins[i] = (TileSize){ 0.1 + next_random(&seed) % 25 / 100.0, 0.1 + next_random(&seed) % 25 / 100.0 };
        }
        bool fits = tiles_fit(zones, mins, count, WIDE, false);
        CHECK(covers(zones, count));
        for (size_t i = 0; fits && i < count; i++) {
            CHECK(zones[i].w >= mins[i].w - 1e-6 && zones[i].h >= mins[i].h - 1e-6);
        }
        fitted += fits;
    }
    CHECK(fitted > 300 && fitted < 2900); // Both cases were seen
    puts("PASS no window gets less than its minimum size while there is room for all");
}

static void test_moving_lines(void) {
    Zone     zones[MAX_ZONES_PER_LAYOUT]   = {};
    TileSize mins[MAX_ZONES_PER_LAYOUT]    = {};
    bool     changed[MAX_ZONES_PER_LAYOUT] = {};
    memcpy(mins, g_least, sizeof(mins));
    mins[0].w = 0.5;
    tiles_main_stack(zones, 3, 0.6);
    CHECK(tiles_move_line(zones, mins, 3, true, 0.6, -0.3, changed) && same(zones[0].w, 0.5) && same(zones[1].x, 0.5));
    CHECK(!tiles_move_line(zones, mins, 3, true, 0.5, -0.1, changed) && covers(zones, 3));
    CHECK(!tiles_move_line(zones, mins, 3, true, 1.0, -0.1, changed)); // The edge of the screen
    puts("PASS resizing stops at the minimum size of a window");

    size_t count = 1;
    zones[0] = (Zone){ .w = 1.0, .h = 1.0 };
    split(zones, &count, 0, WIDE);
    split(zones, &count, 1, WIDE);
    tiles_move_line(zones, nullptr, count, true, 0.5, 0.2, changed);
    CHECK(tiles_fit(zones, g_least, count, WIDE, true) && covers(zones, count));
    CHECK(same(zones[0].w, 1.0 / 3.0) && same(zones[1].h, 0.5));
    puts("PASS resetting gives every window the same share");
}

int main(void) {
    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT; i++) {
        g_least[i] = (TileSize){ MIN_TILE_DIM, MIN_TILE_DIM };
    }
    test_split_and_close();
    test_minimum_sizes();
    test_moving_lines();
    puts("PASS all dynamic layout arithmetic");
    return 0;
}
