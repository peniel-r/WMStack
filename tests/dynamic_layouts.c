// Dynamic layouts with real windows, on a desktop of their own that is never shown. Nothing appears on
// screen and nothing takes the focus, so it can run at any time, also next to a running WMStack.
#include "../src/zones.c"

#include <stdio.h>
#include <stdlib.h>

static WMStackConfig test_config = { .auto_arrange = true, .auto_tile_new = true, .resize_step = 0.05 };
static wchar_t       temp_appdata[MAX_PATH];

const WMStackConfig *config_get(void) {
    return &test_config;
}

static int g_step = -1; // Of the random run
static int g_line = 0;  // Of the last check_all()

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d (checked in line %d), step %d: %s\n", __LINE__, g_line, g_step, #expr); \
        exit(1); \
    } \
} while (0)

static void cleanup(void) {
    zones_shutdown();
    const wchar_t *names[] = { L"\\wmstack\\hidden-windows.bin.tmp", L"\\wmstack\\hidden-windows.bin",
                               L"\\wmstack\\title-bars.bin",         L"\\wmstack\\state.toml" };
    wchar_t path[MAX_PATH + 64];
    for (size_t i = 0; i < 4; i++) {
        swprintf(path, MAX_PATH + 64, L"%ls%ls", temp_appdata, names[i]);
        DeleteFileW(path);
    }
    swprintf(path, MAX_PATH + 64, L"%ls\\wmstack", temp_appdata);
    RemoveDirectoryW(path);
    RemoveDirectoryW(temp_appdata);
}

static void isolate_files(void) {
    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp) > 0 && GetTempFileNameW(temp, L"wdl", 0, temp_appdata) != 0);
    CHECK(DeleteFileW(temp_appdata) && CreateDirectoryW(temp_appdata, nullptr));
    CHECK(SetEnvironmentVariableW(L"APPDATA", temp_appdata));
}

// Its minimum size at 100% is in the user data
static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    LONG_PTR least = GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_GETMINMAXINFO && least != 0) {
        UINT dpi = GetDpiForWindow(hwnd);
        ((MINMAXINFO *)lparam)->ptMinTrackSize = (POINT){ MulDiv(LOWORD(least), dpi, 96), MulDiv(HIWORD(least), dpi, 96) };
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static HWND create_window(WORD least_w, WORD least_h) {
    HWND hwnd = CreateWindowExW(0, L"WMStackDynamicTest", L"WMStack dynamic layout test", WS_OVERLAPPEDWINDOW,
                                100, 100, 500, 400, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, MAKELONG(least_w, least_h));
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return hwnd;
}

static HWND open_window(WORD least_w, WORD least_h) {
    HWND hwnd = create_window(least_w, least_h);
    zones_on_window_shown(hwnd);
    return hwnd;
}

static void close_window(HWND hwnd) {
    DestroyWindow(hwnd);
    zones_on_window_destroyed(hwnd);
}

static void minimize(HWND hwnd) {
    zones_activate_window(hwnd); // As a click on its button on the taskbar does
    ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    zones_process_minimized();
}

static void restore(HWND hwnd) {
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    zones_on_window_restored(hwnd);
}

static bool same(double a, double b) {
    return fabs(a - b) < 1e-6;
}

static bool zone_is(const MonitorZones *mon, HWND hwnd, double x, double y, double w, double h) {
    HMONITOR at = nullptr;
    size_t zone_idx = 0;
    if (!zones_find_window(hwnd, &at, &zone_idx, nullptr) || at != mon->handle) {
        return false;
    }
    Zone z = mon->zones[zone_idx].rect;
    if (same(z.x, x) && same(z.y, y) && same(z.w, w) && same(z.h, h)) {
        return true;
    }
    fprintf(stderr, "zone %zu of %zu is %.4f %.4f %.4f %.4f\n", zone_idx, mon->zone_count, z.x, z.y, z.w, z.h);
    return false;
}

// What has to be true after everything: the zones fill the screen, none is empty, and each window in
// front has exactly the place of its zone
static void check_monitor(const MonitorZones *mon) {
    double area = 0.0;
    for (size_t i = 0; i < mon->zone_count; i++) {
        const ZoneStack *z = &mon->zones[i];
        area += z->rect.w * z->rect.h;
        CHECK(z->count > 0 || !zones_layout_is_dynamic(mon->layout) || mon->zone_count == 1);
        CHECK(z->count == 0 || z->active_idx < z->count);
        for (size_t k = 0; k < z->count; k++) {
            HWND hwnd = z->windows[k];
            bool visible = k == z->active_idx || test_config.stack_behind;
            if ((IsWindowVisible(hwnd) != 0) != visible) {
                fprintf(stderr, "layout %d, zone %zu: window %zu of %zu, active %zu, visible %d\n", (int)mon->layout, i, k,
                        z->count, z->active_idx, IsWindowVisible(hwnd));
            }
            CHECK(IsWindow(hwnd) && (IsWindowVisible(hwnd) != 0) == visible);
            size_t found = 0;
            for (size_t m = 0; m < g_monitor_count; m++) {
                for (size_t a = 0; a < MAX_ZONES_PER_LAYOUT; a++) {
                    for (size_t b = 0; b < g_monitors[m].zones[a].count; b++) {
                        found += g_monitors[m].zones[a].windows[b] == hwnd;
                    }
                }
            }
            CHECK(found == 1);
        }
        if (z->count == 0 || !zones_layout_is_dynamic(mon->layout)) {
            continue;
        }
        HWND front = z->windows[z->active_idx];
        RECT want = zones_compute_pixel_rect(mon->work_area, z->rect), insets = measure_insets(front), now = {};
        GetWindowRect(front, &now);
        want = (RECT){ want.left - insets.left, want.top - insets.top, want.right + insets.right, want.bottom + insets.bottom };
        if (!EqualRect(&want, &now)) {
            fprintf(stderr, "zone %zu of %zu wants %ld,%ld-%ld,%ld but the window is at %ld,%ld-%ld,%ld\n", i,
                    mon->zone_count, want.left, want.top, want.right, want.bottom, now.left, now.top, now.right, now.bottom);
        }
        CHECK(EqualRect(&want, &now));
    }
    CHECK(fabs(area - 1.0) < 1e-6);
    CHECK(!zones_layout_is_dynamic(mon->layout) || !g_has_selection || g_selected_hmon != mon->handle ||
          g_selected_zone_idx < mon->zone_count); // Fixed layouts correct it when it is read
}

static void check_all(void) {
    MSG msg; // Or Windows thinks that the windows do not respond
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        DispatchMessageW(&msg);
    }
    for (size_t m = 0; m < g_monitor_count; m++) {
        if (g_monitors[m].connected) {
            check_monitor(&g_monitors[m]);
        }
    }
}

#define check_all() (g_line = __LINE__, check_all())

static MonitorZones *primary(void) {
    return zones_get_monitor(MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY));
}

static MonitorZones *start(LayoutId layout) {
    zones_shutdown();
    zones_init();
    MonitorZones *mon = primary();
    CHECK(mon != nullptr);
    CHECK(zones_set_layout(mon->handle, layout) == layout);
    CHECK(mon->zone_count == 1 || !zones_layout_is_dynamic(layout));
    return mon;
}

static void close_all(HWND *windows, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (windows[i] != nullptr && IsWindow(windows[i])) {
            close_window(windows[i]);
        }
    }
}

static void test_bsp(void) {
    MonitorZones *mon = start(LAYOUT_BSP);
    HWND w[4] = {};
    for (size_t i = 0; i < 3; i++) {
        w[i] = open_window(0, 0);
        check_all();
    }
    CHECK(zone_is(mon, w[0], 0, 0, 0.5, 1) && zone_is(mon, w[1], 0.5, 0, 0.5, 0.5) && zone_is(mon, w[2], 0.5, 0.5, 0.5, 0.5));
    CHECK(zones_get_selected_window() == w[2]);
    zones_select_direction(-1, 0);
    w[3] = open_window(0, 0); // Beside the selected one
    CHECK(zone_is(mon, w[0], 0, 0, 0.5, 0.5) && zone_is(mon, w[3], 0, 0.5, 0.5, 0.5));
    close_window(w[1]);
    CHECK(zone_is(mon, w[2], 0.5, 0, 0.5, 1) && zones_get_selected_window() == w[3]);
    check_all();
    puts("PASS bsp: a new window shares the space of the selected one, a closed one gives it back");

    for (size_t i = 0; i < 4; i++) {
        if (i == 1) {
            continue;
        }
        Zone before[MAX_ZONES_PER_LAYOUT] = {}, after = {};
        for (size_t k = 0; k < mon->zone_count; k++) before[k] = mon->zones[k].rect;
        zones_resize_zone(mon->handle, 0, 1, true);
        for (size_t k = 0; k < mon->zone_count; k++) before[k] = mon->zones[k].rect;
        minimize(w[i]);
        CHECK(mon->zone_count == 2);
        check_all();
        restore(w[i]);
        CHECK(mon->zone_count == 3);
        check_all();
        for (size_t k = 0; k < 3; k++) {
            after = mon->zones[k].rect;
            CHECK(same(after.x, before[k].x) && same(after.y, before[k].y) && same(after.w, before[k].w) && same(after.h, before[k].h));
        }
        zones_toggle_float(w[i]);
        CHECK(mon->zone_count == 2 && zones_is_floating(w[i]));
        check_all();
        zones_toggle_float(w[i]);
        CHECK(mon->zone_count == 3);
        check_all();
    }
    puts("PASS bsp: a window that was minimized or floating returns to its place and size");
    close_all(w, 4);
    CHECK(mon->zone_count == 1 && mon->zones[0].count == 0 && same(mon->zones[0].rect.w, 1.0));
}

static void test_master_stack(void) {
    MonitorZones *mon = start(LAYOUT_MASTER_STACK);
    HWND w[4] = {};
    w[0] = open_window(0, 0);
    CHECK(zone_is(mon, w[0], 0, 0, 1, 1));
    for (size_t i = 1; i < 4; i++) w[i] = open_window(0, 0);
    check_all();
    CHECK(zone_is(mon, w[0], 0, 0, 0.6, 1) && zone_is(mon, w[1], 0.6, 0, 0.4, 1.0 / 3) && zone_is(mon, w[3], 0.6, 2.0 / 3, 0.4, 1.0 / 3));

    zones_set_selected_zone(mon->handle, 0);
    CHECK(zones_resize_zone(mon->handle, 1, 0, true) && zone_is(mon, w[0], 0, 0, 0.65, 1));
    close_window(w[2]);
    CHECK(zone_is(mon, w[0], 0, 0, 0.65, 1) && zone_is(mon, w[3], 0.65, 0.5, 0.35, 0.5)); // Keeps the chosen size
    minimize(w[0]);
    CHECK(zone_is(mon, w[1], 0, 0, 0.65, 1));
    restore(w[0]);
    CHECK(zone_is(mon, w[0], 0, 0, 0.65, 1) && zone_is(mon, w[1], 0.65, 0, 0.35, 0.5));
    check_all();
    zones_reset_layout(mon->handle);
    CHECK(zone_is(mon, w[0], 0, 0, 0.6, 1));
    puts("PASS master-stack: one main window, the others share the rest, and the chosen size stays");

    CHECK(zones_move_window_direction(w[3], -1, 0) == false && zone_is(mon, w[3], 0, 0, 0.6, 1) && mon->zone_count == 3);
    CHECK(zone_is(mon, w[0], 0.6, 0.5, 0.4, 0.5) && zones_get_selected_window() == w[3]);
    zones_drop_window(mon->handle, 1, w[3]); // As dragged there
    CHECK(mon->zone_count == 3 && zone_is(mon, w[3], 0.6, 0, 0.4, 0.5) && zone_is(mon, w[1], 0, 0, 0.6, 1));
    CHECK(zones_add_window(mon->handle, 0, w[3])); // Stacked on purpose
    CHECK(mon->zone_count == 2 && mon->zones[0].count == 2);
    check_all();
    zones_move_window_direction(w[3], 1, 0);
    CHECK(mon->zone_count == 3 && mon->zones[0].count == 1);
    check_all();
    puts("PASS windows trade places when moved, and can be stacked and unstacked");

    zones_float_in_place(w[3]);
    CHECK(mon->zone_count == 2);
    zones_drop_window(mon->handle, 0, w[3]);
    CHECK(mon->zone_count == 3 && !zones_is_floating(w[3]));
    check_all();
    puts("PASS a floating window that is dropped on a zone gets one of its own");
    close_all(w, 4);
}

static void test_no_room(void) {
    MonitorZones *mon = start(LAYOUT_BSP);
    LONG width = mon->work_area.right - mon->work_area.left, height = mon->work_area.bottom - mon->work_area.top;
    UINT dpi   = monitor_dpi(mon->handle);
    WORD wide = (WORD)MulDiv(width * 7 / 10, 96, dpi), tall = (WORD)MulDiv(height * 7 / 10, 96, dpi);
    HWND w[MAX_ZONES_PER_LAYOUT + 3] = {};
    w[0] = open_window(wide, tall);
    w[1] = open_window(0, 0);
    HMONITOR at = nullptr;
    size_t zone_idx = 0;
    CHECK(zones_find_window(w[0], &at, &zone_idx, nullptr) && mon->zone_count == 2 && mon->zones[zone_idx].rect.w >= 0.69);
    check_all();
    zones_set_selected_zone(mon->handle, zone_idx);
    CHECK(!zones_resize_zone(mon->handle, 1, 0, false)); // Already at its minimum
    w[2] = open_window(wide, tall); // Fits neither beside nor below the first
    check_all();
    CHECK(mon->zone_count == 2);
    close_window(w[0]);
    check_all();
    CHECK(mon->zone_count == 2 && mon->zones[0].count == 1 && mon->zones[1].count == 1);
    puts("PASS a window that does not fit waits in a stack until there is room");

    SetWindowLongPtrW(w[1], GWLP_USERDATA, MAKELONG(wide, 0));
    Sleep((DWORD)LEAST_SIZE_MS + 50);
    zones_arrange_existing_windows(nullptr);
    CHECK(mon->zone_count == 2 && same(mon->zones[0].rect.w, 1.0)); // One above the other now
    check_all();
    SetWindowLongPtrW(w[1], GWLP_USERDATA, MAKELONG(wide, tall));
    Sleep((DWORD)LEAST_SIZE_MS + 50);
    zones_arrange_existing_windows(nullptr);
    CHECK(mon->zone_count == 1 && mon->zones[0].count == 2);
    check_all();
    puts("PASS windows that need more space than before are arranged anew");
    close_all(w, 3);

    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT + 3; i++) {
        w[i] = open_window(0, 0);
        check_all();
    }
    size_t full = mon->zone_count;
    CHECK(full >= 6); // Small screens hold fewer
    for (size_t i = 0; i < 3; i++) {
        close_window(w[i]);
        check_all();
        CHECK(mon->zone_count == full || mon->zone_count >= MAX_ZONES_PER_LAYOUT - i);
    }
    puts("PASS more windows than zones: the ones waiting move up when others close");
    close_all(w, MAX_ZONES_PER_LAYOUT + 3);
}

static void test_switching(void) {
    MonitorZones *mon = start(LAYOUT_UNIWINDOW);
    HWND w[5] = {};
    for (size_t i = 0; i < 5; i++) w[i] = open_window(0, 0);
    CHECK(mon->zones[0].count == 5);
    zones_set_layout(mon->handle, LAYOUT_BSP);
    CHECK(mon->zone_count == 5);
    check_all();
    zones_set_layout(mon->handle, LAYOUT_MASTER_STACK);
    CHECK(mon->zone_count == 5);
    check_all();
    zones_set_layout(mon->handle, LAYOUT_SPLIT_50_50);
    CHECK(mon->zone_count == 2 && mon->zones[0].count + mon->zones[1].count == 5);
    check_all();
    zones_set_layout(mon->handle, LAYOUT_BSP);
    CHECK(mon->zone_count == 5);
    puts("PASS switching between fixed and dynamic layouts keeps every window");

    CHECK(zones_send_to_workspace(w[1], 1) == nullptr && zones_send_to_workspace(w[2], 1) == nullptr);
    CHECK(mon->zone_count == 3);
    check_all();
    Zone kept[3];
    for (size_t i = 0; i < 3; i++) kept[i] = mon->zones[i].rect;
    CHECK(zones_show_workspace(mon->handle, 1) == nullptr);
    zones_set_layout(mon->handle, LAYOUT_MASTER_STACK);
    CHECK(mon->zone_count == 2);
    check_all();
    CHECK(zones_show_workspace(mon->handle, 0) == nullptr && mon->layout == LAYOUT_BSP && mon->zone_count == 3);
    for (size_t i = 0; i < 3; i++) CHECK(same(kept[i].x, mon->zones[i].rect.x) && same(kept[i].w, mon->zones[i].rect.w));
    check_all();
    CHECK(zones_send_to_workspace(w[0], 1) == nullptr);
    CHECK(zones_show_workspace(mon->handle, 1) == nullptr && mon->zone_count == 3);
    check_all();
    zones_show_workspace(mon->handle, 0);
    close_window(w[2]); // While it is hidden
    zones_show_workspace(mon->handle, 1);
    CHECK(mon->zone_count == 2);
    check_all();
    puts("PASS every workspace has its own dynamic zones");
    close_all(w, 5);
}

static unsigned seed = 20;

static unsigned next_random(void) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) & 0x7FFF;
}

// Bits of `variant`: gaps and padding, windows are only tiled one by one, stacked windows stay visible
static void test_random(unsigned variant, int steps) {
    test_config.auto_arrange = (variant & 2) == 0;
    test_config.stack_behind = (variant & 4) != 0;
    test_config.spacing.zone_gap_px        = (variant & 1) != 0 ? 9 : 0;
    test_config.spacing.edge_padding.value = (variant & 1) != 0 ? 14.0 : 0.0;
    MonitorZones *mon = start(LAYOUT_BSP);
    HMONITOR other = zones_neighbor_monitor(mon->handle, 1);
    zones_set_layout(other, LAYOUT_MASTER_STACK);
    HWND w[14] = {};
    const int directions[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    size_t most = 0;
    for (g_step = 0; g_step < steps; g_step++) {
        size_t i = next_random() % 14;
        MonitorZones *at = zones_get_monitor(next_random() % 2 != 0 ? mon->handle : other);
        const int *d = directions[next_random() % 4];
        if (w[i] == nullptr) {
            bool picky = next_random() % 3 == 0;
            w[i] = open_window(picky ? 200 + next_random() % 700 : 0, picky ? 150 + next_random() % 400 : 0);
        } else if (IsIconic(w[i])) {
            restore(w[i]);
        } else {
            switch (next_random() % 14) {
                case 0: case 1: close_window(w[i]); w[i] = nullptr; break;
                case 2: if (find_away(w[i]) == nullptr && IsWindowVisible(w[i])) minimize(w[i]); break;
                case 3: zones_toggle_float(w[i]); break;
                case 4: case 5: zones_move_window_direction(w[i], d[0], d[1]); break;
                case 6: zones_resize_zone(at->handle, d[0], d[1], next_random() % 2 == 0); break;
                case 7: zones_add_window(at->handle, next_random() % at->zone_count, w[i]); break;
                case 8: zones_send_to_monitor(w[i], at->handle); break;
                case 9: zones_send_to_workspace(w[i], next_random() % 3); break;
                case 10: zones_show_workspace(at->handle, next_random() % 3); break;
                case 11: if (find_away(w[i]) == nullptr && IsWindowVisible(w[i])) {
                             zones_drop_window(at->handle, next_random() % at->zone_count, w[i]);
                         }
                         break;
                case 12: if (next_random() % 4 == 0) zones_set_layout(at->handle, (LayoutId)(next_random() % LAYOUT_BUILTIN_COUNT));
                         break;
                default: next_random() % 2 != 0 ? zones_select_direction(d[0], d[1]) : zones_reset_layout(at->handle); break;
            }
        }
        check_all();
        most = mon->zone_count > most ? mon->zone_count : most;
        for (size_t k = 0; k < 14; k++) {
            if (w[k] != nullptr && !IsIconic(w[k]) && !zones_is_floating(w[k])) {
                CHECK(zones_find_window(w[k], nullptr, nullptr, nullptr) || find_away(w[k]) != nullptr);
            }
        }
    }
    printf("     variant %u: %d steps, up to %zu zones\n", variant, g_step, most);
    CHECK(most >= 5);
    g_step = -1;
    close_all(w, 14);
}

static void test_random_use(void) {
    for (unsigned variant = 0; variant < 8; variant++) {
        test_random(variant, 600);
    }
    puts("PASS random use: never a gap, an empty zone, a lost window or one in the wrong place");
}

int main(int argc, char **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t name[64];
    swprintf(name, 64, L"WMStackDynamicTest%lu", GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    CHECK(desktop != nullptr && SetThreadDesktop(desktop));
    isolate_files();
    CHECK(atexit(cleanup) == 0);
    WNDCLASSW wc = { .lpfnWndProc = window_proc, .hInstance = GetModuleHandleW(nullptr), .lpszClassName = L"WMStackDynamicTest" };
    CHECK(RegisterClassW(&wc) != 0);
    zones_apply_config(&test_config, true);
    if (argc > 2) { // <seed> <steps>: only random use, for a longer search
        seed = (unsigned)atoi(argv[1]);
        test_random(seed % 8, atoi(argv[2]));
        return 0;
    }
    test_bsp();
    test_master_stack();
    test_no_room();
    test_switching();
    test_random_use();
    puts("PASS all dynamic layout checks");
    return 0;
}
