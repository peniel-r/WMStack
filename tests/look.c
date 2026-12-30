// The arithmetic behind the design rules: springs, durations and readable colors. Opens no
// windows, so it can run at any time (zig build test-look).
#include "../src/config.h"
#include "../src/motion.h"
#include "../src/style.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

const WMStackConfig *config_get(void) { // For motion.c
    static WMStackConfig cfg = {};
    return &cfg;
}

static double time_to(double way, double part, double rate) {
    Spring s = {};
    spring_aim(&s, way, rate);
    for (double ms = 0.0; ms < 2000.0; ms += 1.0) {
        if (s.value >= way * part) {
            return ms;
        }
        spring_step(&s, 1.0);
    }
    return 2000.0;
}

static void test_spring(void) {
    Spring s = {}, coarse = {};
    spring_aim(&s, 1000.0, motion_rates(1000.0, 0.0, 96).x);
    coarse = s;
    double last = 0.0;
    int    ms   = 0;
    for (; !spring_settled(&s); ms++) {
        CHECK(ms < 1000);
        spring_step(&s, 1.0);
        CHECK(s.value >= last && s.value <= 1000.0);
        CHECK(s.value - last < 15.0); // No visible jump, also not where it settles
        last = s.value;
    }
    CHECK(s.value == 1000.0 && s.velocity == 0.0);
    puts("PASS a spring is smooth, never overshoots and settles exactly");

    s = coarse;
    for (int i = 0; i < 64; i++) spring_step(&s, 1.0);
    for (int i = 0; i < 4; i++) spring_step(&coarse, 16.0);
    CHECK(fabs(s.value - coarse.value) < 1e-6 && fabs(s.velocity - coarse.velocity) < 1e-6);
    puts("PASS it moves the same at any frame rate");
}

static void test_new_target(void) {
    // From every moment of a long way to targets ahead, near, and behind
    const double targets[] = { 1900.0, 700.0, 300.0, 0.0, -500.0 };
    for (int when = 5; when < 400; when += 5) {
        for (size_t t = 0; t < sizeof(targets) / sizeof(targets[0]); t++) {
            Spring s = {};
            spring_aim(&s, 1000.0, motion_rates(1000.0, 0.0, 96).x);
            for (int i = 0; i < when; i++) spring_step(&s, 1.0);
            double value = s.value, speed = s.velocity, target = targets[t];
            spring_aim(&s, target, motion_rates(target - value, 0.0, 96).x);
            CHECK(s.value == value && (s.velocity == speed || value == target));

            double side = target > value ? 1.0 : -1.0;
            int    ms   = 0;
            for (; !spring_settled(&s); ms++) {
                CHECK(ms < 1500);
                spring_step(&s, 1.0);
                CHECK((target - s.value) * side >= -1e-6); // Never past the new target
            }
            CHECK(s.value == target);
        }
    }
    puts("PASS a new target midway keeps place and speed and is never overshot");
}

static void test_durations(void) {
    double shortest = time_to(8.0, 0.99, motion_rates(8.0, 0.0, 96).x);
    double middle   = time_to(250.0, 0.99, motion_rates(250.0, 0.0, 96).x);
    double longest  = time_to(5000.0, 0.99, motion_rates(0.0, 5000.0, 96).y);
    printf("     %.0f, %.0f and %.0f ms\n", shortest, middle, longest);
    CHECK(shortest > 90.0 && shortest <= 121.0); // The last fraction of a pixel is skipped
    CHECK(fabs(middle - 200.0) <= 3.0 && fabs(longest - 400.0) <= 2.0);
    CHECK(motion_rates(500.0, 0.0, 192).x == motion_rates(250.0, 0.0, 96).x); // Same way at 200%
    puts("PASS a longer way takes longer, from 120 to 400 ms, at every scaling");

    SpringRates both = motion_rates(800.0, 600.0, 96), across = motion_rates(800.0, 0.0, 96), down = motion_rates(0.0, 600.0, 96);
    double x = time_to(800.0, 0.99, both.x), y = time_to(600.0, 0.99, both.y);
    CHECK(fabs(y / x - 0.6) < 0.02);
    CHECK(across.x == across.y && down.x == down.y);
    puts("PASS on a diagonal way the vertical axis arrives first");
}

static void test_text_colors(void) {
    CHECK(fabs(style_contrast(RGB(255, 255, 255), RGB(0, 0, 0)) - 21.0) < 0.01);
    CHECK(fabs(style_contrast(RGB(118, 118, 118), RGB(255, 255, 255)) - 4.54) < 0.01);

    COLORREF text = 0;
    CHECK(style_text_on(RGB(0, 120, 215), 255, &text) || text == 0);
    CHECK(style_text_on(RGB(255, 235, 59), 255, &text) && text == STYLE_DARK_TEXT);
    CHECK(style_text_on(RGB(20, 26, 36), 255, &text) && text == STYLE_LIGHT_TEXT);
    CHECK(!style_text_on(RGB(20, 26, 36), 108, &text)); // The default: the desktop shows through

    // Every color that is opaque has a readable text, and what is accepted can really be read
    int plates = 0;
    for (int r = 0; r < 256; r += 15) {
        for (int g = 0; g < 256; g += 15) {
            for (int b = 0; b < 256; b += 15) {
                COLORREF fill = RGB(r, g, b);
                CHECK(style_text_on(fill, 255, &text) && style_contrast(text, fill) >= STYLE_TEXT_CONTRAST);
                for (int alpha = 60; alpha < 255; alpha += 40) {
                    if (!style_text_on(fill, (BYTE)alpha, &text)) {
                        plates++;
                        continue;
                    }
                    for (int behind = 0; behind < 256; behind += 51) {
                        CHECK(style_contrast(text, style_blend(fill, (BYTE)alpha, (BYTE)behind)) >= STYLE_TEXT_CONTRAST);
                    }
                }
            }
        }
    }
    CHECK(plates > 0);
    puts("PASS text on any color can be read, whatever shows through it");
}

int main(void) {
    test_spring();
    test_new_target();
    test_durations();
    test_text_colors();
    puts("PASS all design arithmetic");
    return 0;
}
