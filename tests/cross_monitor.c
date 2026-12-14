// Compile with Zig cc -std=c23 -luser32 -ldwmapi -ladvapi32.
// Include the implementation to exercise navigation with deterministic display geometry.
#include "../src/zones.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static WMStackConfig test_config = {};

const WMStackConfig *config_get(void) {
    return &test_config;
}

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

static void reset_geometry(size_t count) {
    memset(g_monitors, 0, sizeof(g_monitors));
    g_monitor_count = count;
    init_builtin_layouts(0);
}

static void set_monitor(size_t index, RECT area, LayoutId layout) {
    MonitorZones *mon = &g_monitors[index];
    mon->handle = (HMONITOR)(uintptr_t)(index + 1);
    mon->connected = true;
    mon->monitor_area = area;
    mon->work_area = area;
    apply_layout_geometry(mon, layout);
}

static void expect_move(size_t from, size_t zone, int dx, int dy, size_t to, size_t next) {
    MonitorZones *target = &g_monitors[from];
    size_t result = find_neighbor_zone(target, zone, dx, dy, &target);
    CHECK(target == &g_monitors[to]);
    CHECK(result == next);

    zones_set_selected_zone(g_monitors[from].handle, zone);
    zones_select_direction(dx, dy);
    HMONITOR selected = nullptr;
    size_t selected_zone = 0;
    CHECK(zones_get_selected_zone(&selected, &selected_zone, nullptr));
    CHECK(selected == g_monitors[to].handle);
    CHECK(selected_zone == next);
}

static void test_geometry(void) {
    reset_geometry(2);
    set_monitor(0, (RECT){0, 0, 1920, 1080}, LAYOUT_GRID_2X2);
    set_monitor(1, (RECT){1920, 0, 4480, 1440}, LAYOUT_GRID_2X2);
    expect_move(0, 0, 1, 0, 0, 1); // Local zone before crossing.
    expect_move(0, 1, 1, 0, 1, 0);
    expect_move(0, 3, 1, 0, 1, 2); // Preserve the lower row across unequal sizes.
    expect_move(1, 0, -1, 0, 0, 1);
    expect_move(1, 2, -1, 0, 0, 3);
    puts("PASS movement and selection: horizontal crossing, unequal sizes, local priority");

    reset_geometry(3);
    set_monitor(0, (RECT){0, 0, 1920, 1080}, LAYOUT_GRID_2X2);
    set_monitor(1, (RECT){0, -1080, 1920, 0}, LAYOUT_GRID_2X2);
    set_monitor(2, (RECT){0, 1080, 1920, 2160}, LAYOUT_GRID_2X2);
    expect_move(0, 0, 0, -1, 1, 2);
    expect_move(0, 1, 0, -1, 1, 3);
    expect_move(0, 2, 0, 1, 2, 0);
    expect_move(0, 3, 0, 1, 2, 1);
    expect_move(1, 3, 0, 1, 0, 1);
    expect_move(2, 0, 0, -1, 0, 2);
    puts("PASS vertical crossing, negative coordinates, column preservation");

    reset_geometry(2);
    set_monitor(0, (RECT){-1600, -200, 0, 700}, LAYOUT_COLUMNS_3);
    set_monitor(1, (RECT){0, 0, 1920, 1080}, LAYOUT_SPLIT_50_50);
    expect_move(1, 0, -1, 0, 0, 2);
    expect_move(0, 2, 1, 0, 1, 0);
    apply_layout_geometry(&g_monitors[0], LAYOUT_UNIWINDOW);
    apply_layout_geometry(&g_monitors[1], LAYOUT_UNIWINDOW);
    expect_move(0, 0, 1, 0, 1, 0);
    expect_move(1, 0, -1, 0, 0, 0);
    puts("PASS different layouts and single-zone monitors");

    reset_geometry(4);
    set_monitor(0, (RECT){0, 0, 1000, 1000}, LAYOUT_GRID_2X2);
    set_monitor(1, (RECT){1200, 100, 2200, 1100}, LAYOUT_GRID_2X2);
    set_monitor(2, (RECT){1000, 2000, 2000, 3000}, LAYOUT_GRID_2X2);
    set_monitor(3, (RECT){4000, 0, 5000, 1000}, LAYOUT_GRID_2X2);
    expect_move(0, 3, 1, 0, 1, 2);
    g_monitors[1].connected = false;
    expect_move(0, 3, 1, 0, 3, 2);
    g_monitors[3].zone_count = 0;
    expect_move(0, 3, 1, 0, 2, 0);
    puts("PASS offset displays, gaps, nearest display, disconnected/empty displays");

    reset_geometry(1);
    set_monitor(0, (RECT){0, 0, 1920, 1080}, LAYOUT_GRID_2X2);
    expect_move(0, 3, 1, 0, 0, 0);
    expect_move(0, 2, -1, 0, 0, 1);
    expect_move(0, 1, 0, -1, 0, 2);
    expect_move(0, 3, 0, 1, 0, 0);
    apply_layout_geometry(&g_monitors[0], LAYOUT_SPLIT_50_50);
    expect_move(0, 0, 0, -1, 0, 0);
    expect_move(0, 1, 0, 1, 0, 1);
    apply_layout_geometry(&g_monitors[0], LAYOUT_UNIWINDOW);
    expect_move(0, 0, 1, 0, 0, 0);
    expect_move(0, 0, 0, -1, 0, 0);
    puts("PASS single-monitor wrap and unsplit-axis no-op");
}

static HWND create_test_window(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"WMStack cross-monitor regression",
        WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr);
    return hwnd;
}

static void test_full_destination(void) {
    zones_init();
    CHECK(g_monitor_count > 0);
    MonitorZones *mon = &g_monitors[0];
    apply_layout_geometry(mon, LAYOUT_SPLIT_50_50);
    HWND source = create_test_window();
    mon->zones[0].windows[0] = source;
    mon->zones[0].count = 1;
    for (size_t i = 0; i < MAX_STACK; i++) {
        mon->zones[1].windows[i] = create_test_window();
    }
    mon->zones[1].count = MAX_STACK;
    zones_move_window_direction(source, 1, 0);
    CHECK(mon->zones[0].count == 1);
    CHECK(mon->zones[0].windows[0] == source);
    CHECK(mon->zones[1].count == MAX_STACK);
    for (size_t i = 0; i < MAX_STACK; i++) {
        DestroyWindow(mon->zones[1].windows[i]);
    }
    DestroyWindow(source);
    puts("PASS full destination preserves source membership");
}

static void test_live_movement(void) {
    zones_init();
    HWND previous = GetForegroundWindow();
    HWND hwnd = create_test_window();
    HWND other = create_test_window();
    DWORD current_thread = GetCurrentThreadId();
    DWORD foreground_thread = previous != nullptr
        ? GetWindowThreadProcessId(previous, nullptr) : current_thread;
    bool attached = foreground_thread != current_thread;
    if (attached) {
        // The test runner starts in the background; share the foreground input queue
        // so Windows permits the focus changes under test without synthetic keystrokes.
        CHECK(AttachThreadInput(current_thread, foreground_thread, TRUE));
    }
    size_t crossings = 0;
    const int directions[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    for (size_t i = 0; i < g_monitor_count; i++) {
        MonitorZones *from = &g_monitors[i];
        for (size_t d = 0; d < sizeof(directions) / sizeof(directions[0]); d++) {
            int dx = directions[d][0], dy = directions[d][1];
            size_t edge = find_edge_zone(from, dx, dy);
            size_t expected_zone = 0;
            MonitorZones *to = find_neighbor_monitor(from, edge, dx, dy, &expected_zone);
            if (to == nullptr) {
                continue;
            }
            zones_add_window(from->handle, edge, hwnd);
            CHECK(GetForegroundWindow() == hwnd);
            RECT before_selection = {};
            CHECK(GetWindowRect(hwnd, &before_selection));
            zones_select_direction(dx, dy); // Cross to an empty destination.
            HMONITOR empty_selected = nullptr;
            size_t empty_zone = 0;
            CHECK(zones_get_selected_zone(&empty_selected, &empty_zone, nullptr));
            CHECK(empty_selected == to->handle && empty_zone == expected_zone);
            CHECK(GetForegroundWindow() == hwnd);
            RECT after_selection = {};
            CHECK(GetWindowRect(hwnd, &after_selection));
            CHECK(EqualRect(&before_selection, &after_selection));
            HMONITOR unchanged_monitor = nullptr;
            size_t unchanged_zone = 0;
            CHECK(zones_find_window(hwnd, &unchanged_monitor, &unchanged_zone, nullptr));
            CHECK(unchanged_monitor == from->handle && unchanged_zone == edge);

            g_has_selection = false; // Start from the managed foreground window.
            zones_select_direction(dx, dy);
            CHECK(zones_get_selected_zone(&empty_selected, &empty_zone, nullptr));
            CHECK(empty_selected == to->handle && empty_zone == expected_zone);

            zones_move_window_direction(hwnd, dx, dy);
            HMONITOR actual = nullptr;
            size_t actual_zone = 0;
            CHECK(zones_find_window(hwnd, &actual, &actual_zone, nullptr));
            CHECK(actual == to->handle && actual_zone == expected_zone);
            CHECK(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == to->handle);
            HMONITOR selected = nullptr;
            size_t selected_zone = 0;
            CHECK(zones_get_selected_zone(&selected, &selected_zone, nullptr));
            CHECK(selected == actual && selected_zone == actual_zone);

            ShowWindow(other, SW_SHOW);
            CHECK(SetForegroundWindow(other));
            CHECK(GetForegroundWindow() == other);
            zones_set_selected_zone(from->handle, edge);
            zones_select_direction(dx, dy); // Focus the populated destination.
            CHECK(zones_get_selected_zone(&selected, &selected_zone, nullptr));
            CHECK(selected == to->handle && selected_zone == expected_zone);
            CHECK(GetForegroundWindow() == hwnd);
            CHECK(zones_find_window(hwnd, &actual, &actual_zone, nullptr));
            CHECK(actual == to->handle && actual_zone == expected_zone);

            RECT expected = zones_compute_pixel_rect(to->work_area, to->zones[expected_zone].rect);
            RECT frame = {};
            CHECK(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS,
                                                &frame, sizeof(frame))));
            CHECK(labs(frame.left - expected.left) <= 2);
            CHECK(labs(frame.top - expected.top) <= 2);
            CHECK(labs(frame.right - expected.right) <= 2);
            CHECK(labs(frame.bottom - expected.bottom) <= 2);
            crossings++;
        }
    }
    DestroyWindow(other);
    DestroyWindow(hwnd);
    if (previous != nullptr) {
        SetForegroundWindow(previous);
    }
    if (attached) {
        CHECK(AttachThreadInput(current_thread, foreground_thread, FALSE));
    }
    if (crossings > 0) {
        printf("PASS live movement and selection: empty/populated destinations, foreground fallback, focus, unchanged stacks, frame placement (%zu crossings)\n", crossings);
    } else {
        puts("SKIP live cross-monitor placement: only one usable monitor");
    }
}

int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    test_geometry();
    test_full_destination();
    test_live_movement();
    puts("PASS all cross-monitor regression checks");
    return 0;
}
