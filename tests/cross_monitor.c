// Compile: zig cc -std=c23 tests/cross_monitor.c src/desktops.c -o cross_monitor.exe
//          -luser32 -ldwmapi -ladvapi32 -lole32 -luuid
// Include the implementation to exercise navigation with deterministic display geometry.
#include "../src/zones.c"
#include "../src/desktops.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static WMStackConfig test_config = {.virtual_desktops = true};
static wchar_t temp_appdata[MAX_PATH];
static wchar_t *saved_appdata;
static bool appdata_changed;
static bool desktops_initialized;
static bool zones_initialized;

const WMStackConfig *config_get(void) {
    return &test_config;
}

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

static void cleanup(void) {
    if (zones_initialized) {
        zones_shutdown();
    }
    if (desktops_initialized) {
        desktops_shutdown();
    }
    if (appdata_changed) {
        SetEnvironmentVariableW(L"APPDATA", saved_appdata);
    }
    free(saved_appdata);
    if (temp_appdata[0] != L'\0') {
        wchar_t path[MAX_PATH];
        swprintf(path, MAX_PATH, L"%ls\\wmstack\\hidden-windows.bin.tmp", temp_appdata);
        DeleteFileW(path);
        swprintf(path, MAX_PATH, L"%ls\\wmstack\\hidden-windows.bin", temp_appdata);
        DeleteFileW(path);
        swprintf(path, MAX_PATH, L"%ls\\wmstack", temp_appdata);
        RemoveDirectoryW(path);
        RemoveDirectoryW(temp_appdata);
    }
}

static void isolate_journal(void) {
    DWORD needed = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (needed != 0) {
        saved_appdata = malloc((size_t)needed * sizeof(wchar_t));
        CHECK(saved_appdata != nullptr);
        CHECK(GetEnvironmentVariableW(L"APPDATA", saved_appdata, needed) == needed - 1);
    }
    wchar_t temp[MAX_PATH];
    DWORD length = GetTempPathW(MAX_PATH, temp);
    CHECK(length > 0 && length < MAX_PATH);
    CHECK(GetTempFileNameW(temp, L"wcm", 0, temp_appdata) != 0);
    CHECK(DeleteFileW(temp_appdata));
    CHECK(CreateDirectoryW(temp_appdata, nullptr));
    CHECK(wcslen(temp_appdata) + wcslen(L"\\wmstack\\hidden-windows.bin.tmp") < MAX_PATH);
    CHECK(SetEnvironmentVariableW(L"APPDATA", temp_appdata));
    appdata_changed = true;
}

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

// Windows can number the displays differently when they come back. The monitor ID says which is which.
static void test_reconnected_slots(void) {
    reset_geometry(2);
    const wchar_t *ids[] = { L"monitor-a", L"monitor-b" }, *names[] = { L"\\\\.\\DISPLAY1", L"\\\\.\\DISPLAY2" };
    for (size_t i = 0; i < 2; i++) {
        wcscpy(g_monitors[i].monitor_id, ids[i]);
        wcscpy(g_monitors[i].device_name, names[i]);
    }
    CHECK(find_disconnected_slot(ids[1], names[0]) == &g_monitors[1]);
    CHECK(find_disconnected_slot(ids[0], names[1]) == &g_monitors[0]);
    CHECK(find_disconnected_slot(L"", names[1]) == &g_monitors[1]);
    CHECK(find_disconnected_slot(L"monitor-c", L"\\\\.\\DISPLAY3") == nullptr);
    g_monitors[1].connected = true;
    CHECK(find_disconnected_slot(ids[1], names[1]) == nullptr);
    puts("PASS a reconnected monitor is recognized by its ID before its display number");
}

static bool same_rect(RECT a, RECT b) {
    return EqualRect(&a, &b) != 0;
}

static void test_sending_geometry(void) {
    reset_geometry(3);
    for (size_t i = 0; i < 3; i++) set_monitor(i, (RECT){(LONG)i * 1000, 0, (LONG)i * 1000 + 1000, 800}, LAYOUT_SPLIT_50_50);
    HMONITOR first = g_monitors[0].handle, second = g_monitors[1].handle, third = g_monitors[2].handle;
    CHECK(zones_neighbor_monitor(first, 1) == second && zones_neighbor_monitor(third, 1) == first);
    CHECK(zones_neighbor_monitor(first, -1) == third);
    g_monitors[1].connected = false;
    CHECK(zones_neighbor_monitor(first, 1) == third && zones_neighbor_monitor(third, 1) == first);
    g_monitors[2].connected = false;
    CHECK(zones_neighbor_monitor(first, 1) == first && zones_neighbor_monitor(first, -1) == first);

    RECT small = {0, 0, 1920, 1040}, large = {1920, -500, 5760, 1580}; // 100% and 200%
    CHECK(same_rect(carry_rect((RECT){0, 0, 400, 300}, small, large, 2.0), (RECT){1920, -500, 2720, 100}));
    CHECK(same_rect(carry_rect((RECT){1520, 740, 1920, 1040}, small, large, 2.0), (RECT){4960, 980, 5760, 1580}));
    CHECK(same_rect(carry_rect((RECT){760, 370, 1160, 670}, small, large, 2.0), (RECT){3440, 240, 4240, 840}));
    CHECK(same_rect(carry_rect((RECT){-300, 0, 100, 300}, small, large, 1.0), (RECT){1920, -500, 2320, -200})); // Partly outside
    CHECK(same_rect(carry_rect((RECT){1920, -500, 5760, 1580}, large, small, 1.0), small)); // Shrunk to fit
    puts("PASS sending: monitors by number, and the same place at the other scaling");
}

static HWND create_test_window(void) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"WMStack cross-monitor regression",
        WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    GUID desktop = {};
    ULONGLONG deadline = GetTickCount64() + 2000;
    while (!desktops_get_window_id(hwnd, &desktop) || !desktops_is_window_current(hwnd)) {
        CHECK(GetTickCount64() < deadline);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return hwnd;
}

static void test_live_stack_cycling(void) {
    zones_init();
    HWND windows[3];
    for (size_t i = 0; i < 3; i++) windows[i] = create_test_window();
    HMONITOR hmon = MonitorFromWindow(windows[0], MONITOR_DEFAULTTONEAREST);
    for (size_t i = 0; i < 3; i++) zones_add_window(hmon, 0, windows[i]);
    size_t active = 2;
    for (int direction = -1; direction <= 1; direction += 2) {
        for (int cycle = 0; cycle < 6; cycle++) {
            active = direction > 0 ? (active + 1) % 3 : (active == 0 ? 2 : active - 1);
            zones_cycle_stack(hmon, 0, direction);
            if (zones_get_selected_window() != windows[active]) {
                MonitorZones *mon = zones_get_monitor(hmon);
                fprintf(stderr, "cycle direction=%d step=%d expected=%zu actual=%zu count=%zu hidden=%zu\n",
                    direction, cycle, active, mon->zones[0].active_idx, mon->zones[0].count, g_hidden_count);
                for (size_t i = 0; i < 3; i++) {
                    GUID id = {};
                    bool known = desktops_get_window_id(windows[i], &id);
                    fprintf(stderr, "window %zu visible=%d desktop_known=%d owner_matches=%d current=%d cached=%d\n",
                        i, IsWindowVisible(windows[i]), known,
                        known && memcmp(&id, &g_active_desktop->id, sizeof(id)) == 0,
                        desktops_is_window_current(windows[i]), hidden_on_active_desktop(windows[i]));
                }
            }
            CHECK(zones_get_selected_window() == windows[active]);
            for (size_t i = 0; i < 3; i++) CHECK((IsWindowVisible(windows[i]) != 0) == (i == active));
        }
    }
    zones_shutdown();
    for (size_t i = 0; i < 3; i++) DestroyWindow(windows[i]);
    puts("PASS real desktop API stack cycling in both directions with wrap-around (12 switches)");
}

static void test_full_destination(void) {
    zones_shutdown();
    zones_init();
    CHECK(g_monitor_count > 0);
    MonitorZones *mon = &g_monitors[0];
    apply_layout_geometry(mon, LAYOUT_SPLIT_50_50);
    HWND source = create_test_window();
    mon->zones[0].windows[0] = source;
    mon->zones[0].count = 1;
    HWND destination[MAX_STACK];
    for (size_t i = 0; i < MAX_STACK; i++) {
        destination[i] = create_test_window();
        mon->zones[1].windows[i] = destination[i];
    }
    mon->zones[1].count = MAX_STACK;
    zones_move_window_direction(source, 1, 0);
    CHECK(mon->zones[0].count == 1);
    CHECK(mon->zones[0].windows[0] == source);
    CHECK(mon->zones[1].count == MAX_STACK);
    zones_shutdown();
    for (size_t i = 0; i < MAX_STACK; i++) {
        DestroyWindow(destination[i]);
    }
    DestroyWindow(source);
    puts("PASS full destination preserves source membership");
}

static void test_live_movement(void) {
    zones_shutdown();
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
    zones_shutdown();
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
    CHECK(atexit(cleanup) == 0);
    isolate_journal();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CHECK(desktops_init());
    desktops_initialized = true;
    zones_init();
    zones_initialized = true;
    CHECK(g_monitor_count > 0);
    test_geometry();
    test_reconnected_slots();
    test_sending_geometry();
    test_live_stack_cycling();
    test_full_destination();
    test_live_movement();
    puts("PASS all cross-monitor regression checks");
    return 0;
}
