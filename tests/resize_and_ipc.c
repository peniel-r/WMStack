// Unit & integration tests for keyboard zone resizing, reset_layout, config resize_step, and IPC.
#include "../src/config.h"
#include "../src/desktops.h"
#include "../src/editor.h"
#include "../src/ipc.h"
#include "../src/zones.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

static bool approx_eq(double a, double b) {
    return fabs(a - b) < 1e-4;
}

static void test_config_resize_step_and_bindings(void) {
    WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    CHECK(approx_eq(cfg.resize_step, 0.05));
    CHECK(cfg.keybindings[ACTION_GROW_RIGHT].bound);
    CHECK(cfg.keybindings[ACTION_SHRINK_LEFT].bound);
    CHECK(cfg.keybindings[ACTION_RESET_LAYOUT].bound);
    CHECK(strcmp(config_action_name(ACTION_GROW_RIGHT), "grow_right") == 0);
    CHECK(strcmp(config_action_name(ACTION_SHRINK_DOWN), "shrink_down") == 0);
    CHECK(strcmp(config_action_name(ACTION_RESET_LAYOUT), "reset_layout") == 0);
    printf("PASS config resize_step and keybindings\n");
}

static void test_zone_resize_and_reset(void) {
    WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    cfg.virtual_desktops = false;
    cfg.auto_arrange     = false;
    cfg.remember_layouts = false;
    config_set_current(&cfg);

    zones_init();
    zones_apply_config(&cfg, true);

    MonitorZones *mon = zones_get_monitor_at(0);
    CHECK(mon != nullptr && mon->connected);
    HMONITOR hmon = mon->handle;

    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    CHECK(mon->zone_count == 4);
    zones_set_selected_zone(hmon, 0);

    // Outer left/top edges cannot be resized
    CHECK(!zones_resize_zone(hmon, -1, 0, true));
    CHECK(!zones_resize_zone(hmon, 0, -1, true));

    // Grow zone 0 right edge by 0.05 -> both left-column zones (0, 2) widen, right-column (1, 3) narrow
    CHECK(zones_resize_zone(hmon, 1, 0, true));
    CHECK(approx_eq(mon->zones[0].rect.w, 0.55));
    CHECK(approx_eq(mon->zones[2].rect.w, 0.55));
    CHECK(approx_eq(mon->zones[1].rect.x, 0.55));
    CHECK(approx_eq(mon->zones[1].rect.w, 0.45));
    CHECK(approx_eq(mon->zones[3].rect.x, 0.55));
    CHECK(approx_eq(mon->zones[3].rect.w, 0.45));

    // Shrink zone 0 right edge back
    CHECK(zones_resize_zone(hmon, 1, 0, false));
    CHECK(approx_eq(mon->zones[0].rect.w, 0.50));
    CHECK(approx_eq(mon->zones[1].rect.x, 0.50));

    // Clamp at minimum 0.10 width
    for (int i = 0; i < 20; i++) {
        zones_resize_zone(hmon, 1, 0, true);
    }
    CHECK(approx_eq(mon->zones[0].rect.w, 0.90));
    CHECK(approx_eq(mon->zones[1].rect.w, 0.10));
    CHECK(!zones_resize_zone(hmon, 1, 0, true));

    // Overrides survive layout cycle
    zones_set_layout(hmon, LAYOUT_SPLIT_50_50);
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    CHECK(approx_eq(mon->zones[0].rect.w, 0.90));

    // Reset restores preset
    zones_reset_layout(hmon);
    CHECK(!mon->has_overrides[LAYOUT_GRID_2X2]);
    CHECK(approx_eq(mon->zones[0].rect.w, 0.50));
    CHECK(approx_eq(mon->zones[1].rect.w, 0.50));

    // Set layout by name
    CHECK(zones_set_layout_by_name(hmon, "main_60_40"));
    CHECK(mon->layout == LAYOUT_MAIN_60_40_STACK);
    CHECK(!zones_set_layout_by_name(hmon, "does_not_exist"));

    zones_shutdown();
    printf("PASS zone resize, clamping, cycle persistence, reset_layout, and layout_by_name\n");
}

static double total_area(const Zone *zones, size_t count) {
    double area = 0.0;
    for (size_t i = 0; i < count; i++) {
        area += zones[i].w * zones[i].h;
    }
    return area;
}

static void test_layout_editing(void) {
    Zone   z[MAX_ZONES_PER_LAYOUT] = { { .w = 1.0, .h = 1.0 } };
    size_t n = 1;
    CHECK(!editor_remove_zone(z, &n, 0)); // The last one stays
    CHECK(editor_split_zone(z, &n, 0, false, 0.6) && n == 2);
    CHECK(approx_eq(z[0].w, 0.6) && approx_eq(z[1].x, 0.6) && approx_eq(z[1].w, 0.4));
    CHECK(editor_split_zone(z, &n, 1, true, 0.01) && n == 3); // Clamped to the smallest zone
    CHECK(approx_eq(z[1].h, 0.10) && approx_eq(z[2].y, 0.10) && approx_eq(z[2].h, 0.90));
    CHECK(!editor_split_zone(z, &n, 1, true, 0.05)); // Too small to split again
    CHECK(approx_eq(total_area(z, n), 1.0));

    bool changed[MAX_ZONES_PER_LAYOUT] = {};
    CHECK(zones_move_split(z, n, true, 0.6, -0.1, changed) && changed[0] && changed[1] && changed[2]);
    CHECK(approx_eq(z[0].w, 0.5) && approx_eq(z[1].x, 0.5) && approx_eq(z[2].w, 0.5));
    CHECK(!zones_move_split(z, n, true, 1.0, -0.1, changed)); // Screen edge
    CHECK(zones_move_split(z, n, true, 0.5, 5.0, changed) && approx_eq(z[0].w, 0.9));
    CHECK(approx_eq(total_area(z, n), 1.0));

    CHECK(editor_remove_zone(z, &n, 0) && n == 2); // Both neighbors take over
    CHECK(approx_eq(z[0].x, 0.0) && approx_eq(z[0].w, 1.0) && approx_eq(z[1].w, 1.0));
    CHECK(editor_remove_zone(z, &n, 1) && n == 1 && approx_eq(z[0].h, 1.0));

    for (size_t i = 0; i < MAX_ZONES_PER_LAYOUT + 2; i++) {
        size_t largest = 0;
        for (size_t k = 1; k < n; k++) {
            largest = z[k].w * z[k].h > z[largest].w * z[largest].h ? k : largest;
        }
        bool top_bottom = z[largest].h > z[largest].w;
        editor_split_zone(z, &n, largest, top_bottom,
                          top_bottom ? z[largest].y + z[largest].h / 2 : z[largest].x + z[largest].w / 2);
    }
    CHECK(n == MAX_ZONES_PER_LAYOUT && approx_eq(total_area(z, n), 1.0));

    // A pinwheel: no neighbor fills a whole side of the middle
    Zone   wheel[MAX_ZONES_PER_LAYOUT] = { { 0.0, 0.0, 0.7, 0.3, 0 }, { 0.7, 0.0, 0.3, 0.7, 0 }, { 0.3, 0.7, 0.7, 0.3, 0 },
                                           { 0.0, 0.3, 0.3, 0.7, 0 }, { 0.3, 0.3, 0.4, 0.4, 0 } };
    size_t five = 5;
    CHECK(!editor_remove_zone(wheel, &five, 4) && five == 5);
    puts("PASS splitting, merging and moving lines keep the layout complete");
}

static bool g_reload_called = false;
static void test_on_reload(void) {
    g_reload_called = true;
}

typedef struct {
    const char *args[4];
    int         argc;
    int         rc;
} ClientThreadArgs;

static DWORD WINAPI run_client_thread(LPVOID param) {
    ClientThreadArgs *ca = (ClientThreadArgs *)param;
    ca->rc = ipc_client_main(ca->argc, (char **)ca->args);
    return 0;
}

static void run_ipc_roundtrip(int argc, const char *a2, const char *a3, int expected_rc) {
    ClientThreadArgs ca = {
        .args = { "wmstack.exe", "msg", a2, a3 },
        .argc = argc,
        .rc   = -1,
    };
    HANDLE th = CreateThread(nullptr, 0, run_client_thread, &ca, 0, nullptr);
    CHECK(th != nullptr);

    MSG msg = {};
    DWORD start = GetTickCount();
    while (WaitForSingleObject(th, 10) == WAIT_TIMEOUT) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_WMSTACK_IPC) {
                ipc_dispatch_request((IpcRequest *)msg.wParam, test_on_reload);
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        CHECK(GetTickCount() - start < 5000);
    }
    CloseHandle(th);
    CHECK(ca.rc == expected_rc);
}

static HANDLE open_client_pipe(void) {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    wchar_t name[64] = {};
    swprintf(name, 64, L"\\\\.\\pipe\\wmstack-%lu", session);
    for (int i = 0; i < 100; i++) {
        HANDLE pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            return pipe;
        }
        CHECK(GetLastError() == ERROR_PIPE_BUSY); // Never "not found": there is always one listening
        Sleep(10);
    }
    CHECK(!"no pipe became free");
    return INVALID_HANDLE_VALUE;
}

// Keeps the main thread responsive until the pipe has a line, or the time is up
static bool read_line(HANDLE pipe, char *line, size_t cap, DWORD timeout_ms) {
    size_t used = 0;
    for (ULONGLONG end = GetTickCount64() + timeout_ms; GetTickCount64() < end;) {
        MSG msg = {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_WMSTACK_IPC) {
                ipc_dispatch_request((IpcRequest *)msg.wParam, nullptr);
            } else {
                DispatchMessageW(&msg);
            }
        }
        DWORD waiting = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &waiting, nullptr)) {
            return false;
        }
        while (waiting-- > 0 && used + 1 < cap) {
            DWORD got = 0;
            CHECK(ReadFile(pipe, line + used, 1, &got, nullptr) && got == 1);
            if (line[used++] == '\n') {
                line[used] = '\0';
                return true;
            }
        }
        Sleep(5);
    }
    return false;
}

// Sends one line and returns the reply
static const char *ask(const char *fmt, ...) {
    static char line[65536];
    char        request[256] = {};
    va_list     args;
    va_start(args, fmt);
    vsnprintf(request, sizeof(request) - 1, fmt, args);
    va_end(args);
    strcat(request, "\n");
    HANDLE pipe    = open_client_pipe();
    DWORD  written = 0;
    CHECK(WriteFile(pipe, request, (DWORD)strlen(request), &written, nullptr));
    CHECK(read_line(pipe, line, sizeof(line), 3000));
    CloseHandle(pipe);
    return line;
}

static bool says(const char *reply, const char *text) {
    if (strstr(reply, text) == nullptr) {
        fprintf(stderr, "expected %s in %s", text, reply);
        return false;
    }
    return true;
}

// The part of the `query` reply about one window, or "" if it is not listed
static const char *entry(HWND hwnd) {
    static char text[2048];
    char        id[32] = {};
    snprintf(id, sizeof(id), "{\"id\":%u,", (unsigned)(uintptr_t)hwnd);
    const char *start = strstr(ask("{\"cmd\":\"query\"}"), id);
    const char *end   = start != nullptr ? strchr(start, '}') : nullptr;
    snprintf(text, sizeof(text), "%.*s", end != nullptr ? (int)(end - start + 1) : 0, end != nullptr ? start : "");
    return text;
}

static void test_ipc_windows(HMONITOR hmon) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"ipc \"test\" window", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 500,
                                350, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND tool = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"ipc tool window", WS_POPUP | WS_VISIBLE, 100, 100, 50,
                                50, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr && tool != nullptr);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
    unsigned id = (unsigned)(uintptr_t)hwnd;
    zones_set_layout(hmon, LAYOUT_SPLIT_50_50);
    CHECK(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == hmon || zones_get_connected_monitor_count() > 1);

    const char *e = entry(hwnd);
    CHECK(says(e, "\"title\":\"ipc \\\"test\\\" window\"") && says(e, "\"process\":\"resize_and_ipc.exe\""));
    CHECK(says(e, "\"zone\":0") && says(e, "\"floating\":false") && says(e, "\"always_on_top\":false"));
    char pid[32] = {};
    snprintf(pid, sizeof(pid), "\"pid\":%lu,", GetCurrentProcessId());
    CHECK(says(e, pid));
    CHECK(entry(tool)[0] == '\0');
    CHECK(strstr(ask("{\"cmd\":\"state\"}"), "\"windows\"") == nullptr); // Brim takes at most 16 KB per change
    puts("PASS query lists app windows, but not tool windows");

    CHECK(says(ask("{\"cmd\":\"snap\",\"arg\":\"2\",\"window\":%u}", id), "{\"ok\":true,\"moved\":true}"));
    CHECK(says(entry(hwnd), "\"zone\":2"));
    CHECK(says(ask("{\"cmd\":\"snap\",\"arg\":\"2\",\"window\":\"0x%X\"}", id), "{\"ok\":true,\"moved\":false}"));
    CHECK(says(ask("{\"cmd\":\"snap\",\"arg\":\"3\",\"window\":%u}", id), "zone out of range"));
    CHECK(says(ask("{\"cmd\":\"move\",\"arg\":\"left\",\"window\":%u}", id), "\"moved\":true"));
    CHECK(says(entry(hwnd), "\"zone\":1"));
    CHECK(says(ask("{\"cmd\":\"move_up\",\"window\":%u}", id), "{\"ok\":true,\"moved\":false}")); // Nothing above
    CHECK(says(ask("{\"cmd\":\"move\",\"arg\":\"sideways\",\"window\":%u}", id), "direction must be"));
    CHECK(says(ask("{\"cmd\":\"snap\",\"arg\":\"1\",\"window\":%u}", (unsigned)(uintptr_t)tool), "cannot be tiled"));
    puts("PASS snap and move take a window and say whether it moved");

    CHECK(says(ask("{\"cmd\":\"float\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"zone\":0") && says(entry(hwnd), "\"floating\":true"));
    CHECK(says(ask("{\"cmd\":\"snap\",\"arg\":\"1\",\"window\":%u}", id), "the window is floating"));
    CHECK(says(ask("{\"cmd\":\"move\",\"arg\":\"left\",\"window\":%u}", id), "the window is floating"));
    CHECK(says(ask("{\"cmd\":\"float\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"zone\":1"));

    CHECK(says(ask("{\"cmd\":\"always_on_top\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"always_on_top\":true"));
    CHECK(says(ask("{\"cmd\":\"always_on_top\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"always_on_top\":false"));
    CHECK(says(entry(hwnd), "\"title_bar_hidden\":false"));
    CHECK(says(ask("{\"cmd\":\"title_bar\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"title_bar_hidden\":true"));
    CHECK(says(ask("{\"cmd\":\"toggle_title_bar\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"title_bar_hidden\":false"));
    CHECK(says(ask("{\"cmd\":\"send_to_monitor\",\"arg\":\"99\",\"window\":%u}", id), "unknown monitor"));
    CHECK(says(ask("{\"cmd\":\"close\",\"window\":%u}", (unsigned)(uintptr_t)tool), "no such app window"));
    CHECK(says(ask("{\"cmd\":\"close\",\"window\":%u}", (unsigned)(uintptr_t)GetShellWindow()), "no such app window"));

    CHECK(says(entry(hwnd), "\"workspace\":1") && says(ask("{\"cmd\":\"query\"}"), "\"workspace\":1,\"workspaces\":[1]"));
    CHECK(says(ask("{\"cmd\":\"send_to_workspace\",\"arg\":\"3\",\"window\":%u}", id), "{\"ok\":true,\"moved\":true}"));
    CHECK(!IsWindowVisible(hwnd) && says(entry(hwnd), "\"workspace\":3"));
    CHECK(says(ask("{\"cmd\":\"query\"}"), "\"workspace\":1,\"workspaces\":[1,3]"));
    CHECK(says(ask("{\"cmd\":\"send_to_workspace_3\",\"window\":%u}", id), "{\"ok\":true,\"moved\":false}"));
    CHECK(says(ask("{\"cmd\":\"minimize\",\"window\":%u}", id), "on another workspace"));
    CHECK(says(ask("{\"cmd\":\"send_to_workspace_1\",\"window\":%u}", id), "{\"ok\":true,\"moved\":true}"));
    CHECK(IsWindowVisible(hwnd) && says(entry(hwnd), "\"workspace\":1"));
    const char *wrong[] = { "0", "10", "-1", "x", "" };
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
        CHECK(says(ask("{\"cmd\":\"send_to_workspace\",\"arg\":\"%s\",\"window\":%u}", wrong[i], id), "from 1 to 9"));
        CHECK(says(ask("{\"cmd\":\"workspace\",\"arg\":\"%s\"}", wrong[i]), "from 1 to 9"));
    }
    CHECK(says(ask("{\"cmd\":\"workspace\",\"arg\":\"99:2\"}"), "unknown monitor"));
    CHECK(says(ask("{\"cmd\":\"workspace\",\"arg\":\"2\",\"window\":%u}", id), "does not take a window"));
    CHECK(says(ask("{\"cmd\":\"workspace\",\"arg\":\"primary:2\"}"), "\"ok\":true"));
    CHECK(says(ask("{\"cmd\":\"query\"}"), "\"workspace\":2,\"workspaces\":["));
    CHECK(says(ask("{\"cmd\":\"workspace\",\"arg\":\"primary:last\"}"), "\"ok\":true"));
    CHECK(says(entry(hwnd), "\"workspace\":1") && IsWindowVisible(hwnd));
    puts("PASS workspace commands");

    const char *bad[] = { "1", "\"\"", "\"abc\"", "\"12x\"", "-5", "null" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(says(ask("{\"cmd\":\"close\",\"window\":%s}", bad[i]), "no such window")); // Never the focused one instead
    }
    CHECK(says(ask("{\"cmd\":\"layout\",\"arg\":\"grid_2x2\",\"window\":%u}", id), "does not take a window"));
    CHECK(IsWindow(hwnd) && IsWindow(tool));
    puts("PASS other window commands, and unknown windows are refused");

    ClientThreadArgs ca = { .args = { "wmstackc.exe", "snap", "2", "--window" }, .argc = 4, .rc = -1 };
    HANDLE th = CreateThread(nullptr, 0, run_client_thread, &ca, 0, nullptr); // The number is missing
    CHECK(th != nullptr);
    while (WaitForSingleObject(th, 10) == WAIT_TIMEOUT) {
        MSG msg = {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_WMSTACK_IPC) {
                ipc_dispatch_request((IpcRequest *)msg.wParam, nullptr);
            } else {
                DispatchMessageW(&msg);
            }
        }
    }
    CloseHandle(th);
    CHECK(ca.rc == 1 && says(entry(hwnd), "\"zone\":1"));

    CHECK(says(ask("{\"cmd\":\"close\",\"window\":%u}", id), "\"ok\":true"));
    CHECK(entry(hwnd)[0] == '\0' && !IsWindow(hwnd));
    DestroyWindow(tool);
    puts("PASS the client passes the window on, and close closes it");
}

static void test_ipc_subscribers(HMONITOR hmon) {
    static char line[8192];
    HANDLE idle = open_client_pipe(); // Connects and never says anything
    run_ipc_roundtrip(3, "query", nullptr, 0);
    CloseHandle(idle);
    puts("PASS an idle client does not block the others");

    static char first[8192];
    HANDLE clients[2] = {};
    DWORD  written    = 0;
    const char *request = "{\"cmd\":\"subscribe\"}\n";
    for (size_t i = 0; i < 2; i++) {
        clients[i] = open_client_pipe();
        CHECK(WriteFile(clients[i], request, (DWORD)strlen(request), &written, nullptr));
        CHECK(read_line(clients[i], line, sizeof(line), 3000) && strstr(line, "\"monitors\"") != nullptr);
        if (i == 0) {
            strcpy(first, line);
        }
    }
    zones_set_layout(hmon, LAYOUT_UNIWINDOW); // Pending while another one joins: news once, not twice
    HANDLE late = open_client_pipe();
    CHECK(WriteFile(late, request, (DWORD)strlen(request), &written, nullptr));
    CHECK(read_line(late, line, sizeof(line), 3000) && strstr(line, "\"layout_id\":4") != nullptr);
    CHECK(read_line(clients[0], line, sizeof(line), 3000) && strstr(line, "\"layout_id\":4") != nullptr);
    strcpy(first, line);
    ipc_notify_change();
    CHECK(!read_line(late, line, sizeof(line), 300));
    CloseHandle(late);
    CHECK(read_line(clients[1], line, sizeof(line), 3000));
    ipc_notify_change();
    if (read_line(clients[0], line, sizeof(line), 300)) { // Nothing is different
        fprintf(stderr, "expected no change after\n%sbut got\n%s", first, line);
        exit(1);
    }

    zones_set_layout(hmon, LAYOUT_COLUMNS_3);
    zones_set_selected_zone(hmon, 2);
    ipc_notify_change();
    for (size_t i = 0; i < 2; i++) {
        CHECK(read_line(clients[i], line, sizeof(line), 3000));
        CHECK(strstr(line, "3-Column") != nullptr || strstr(line, "olumn") != nullptr);
        CHECK(strstr(line, "\"selected\":true") != nullptr);
    }
    CloseHandle(clients[0]);
    run_ipc_roundtrip(3, "query", nullptr, 0); // Ordinary requests still work next to subscribers
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    ipc_notify_change();
    CHECK(read_line(clients[1], line, sizeof(line), 3000)); // Survives the other one leaving
    CloseHandle(clients[1]);
    puts("PASS subscribers get the state, then every change once");
}

static void test_ipc_pipe_roundtrip(void) {
    WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    cfg.virtual_desktops = false;
    cfg.auto_arrange     = false;
    cfg.remember_layouts = false;
    config_set_current(&cfg);

    zones_init();
    zones_apply_config(&cfg, true);

    CHECK(ipc_init(GetCurrentThreadId()));

    run_ipc_roundtrip(3, "query", nullptr, 0);
    run_ipc_roundtrip(3, "yasb", nullptr, 0);
    run_ipc_roundtrip(4, "yasb", "primary", 0);
    HMONITOR target_hmon = zones_get_target_monitor(GetForegroundWindow());
    MonitorZones *tmon   = zones_get_monitor(target_hmon);
    CHECK(tmon != nullptr);
    zones_set_selected_zone(target_hmon, 0);

    run_ipc_roundtrip(4, "layout", "grid_2x2", 0);
    CHECK(tmon->layout == LAYOUT_GRID_2X2);

    run_ipc_roundtrip(4, "select_zone", "3", 0);
    size_t sel_z = 0;
    CHECK(zones_get_selected_zone(nullptr, &sel_z, nullptr) && sel_z == 2);
    run_ipc_roundtrip(4, "select_zone", "9", 1);

    // With a monitor: by keyword, number or device name
    char device[CCHDEVICENAME * 3] = {}, arg[sizeof(device) + 8] = {};
    WideCharToMultiByte(CP_UTF8, 0, tmon->device_name, -1, device, sizeof(device), nullptr, nullptr);
    snprintf(arg, sizeof(arg), "%s:2", device);
    HMONITOR sel_mon = nullptr;
    run_ipc_roundtrip(4, "select_zone", arg, 0);
    CHECK(zones_get_selected_zone(&sel_mon, &sel_z, nullptr) && sel_mon == target_hmon && sel_z == 1);
    run_ipc_roundtrip(4, "select_zone", "primary:1", 0);
    run_ipc_roundtrip(4, "select_zone", "1:1", 0);
    run_ipc_roundtrip(4, "select_zone", "primary:9", 1);
    run_ipc_roundtrip(4, "select_zone", "\\\\.\\DISPLAY999:1", 1); // Must not fall back to another monitor
    run_ipc_roundtrip(4, "select_zone", "99:1", 1);
    run_ipc_roundtrip(4, "select_zone", ":1", 1);
    zones_set_selected_zone(target_hmon, 0);

    run_ipc_roundtrip(4, "grow", "right", 0);
    CHECK(approx_eq(tmon->zones[0].rect.w, 0.55));

    run_ipc_roundtrip(3, "reset", nullptr, 0);
    CHECK(approx_eq(tmon->zones[0].rect.w, 0.50));

    run_ipc_roundtrip(3, "reload", nullptr, 0);
    CHECK(g_reload_called);

    run_ipc_roundtrip(4, "layout", "no_such_layout", 1);

    // Busy main thread: the server gives up on the request, which is then dispatched late
    ClientThreadArgs late = { .args = { "wmstack.exe", "msg", "query" }, .argc = 3, .rc = -1 };
    HANDLE th = CreateThread(nullptr, 0, run_client_thread, &late, 0, nullptr);
    CHECK(th != nullptr && WaitForSingleObject(th, 10000) == WAIT_OBJECT_0);
    CloseHandle(th);
    CHECK(late.rc == 1);
    run_ipc_roundtrip(3, "query", nullptr, 0); // Dispatches both; the late one must not answer this
    puts("PASS a request that timed out is still safe to dispatch");

    run_ipc_roundtrip(4, "swap", "sideways", 1);
    run_ipc_roundtrip(3, "last", nullptr, 0);
    test_ipc_windows(target_hmon);
    test_ipc_subscribers(target_hmon);

    ipc_shutdown();
    zones_shutdown();
    printf("PASS IPC named-pipe roundtrip\n");
}

int main(void) {
    test_config_resize_step_and_bindings();
    test_zone_resize_and_reset();
    test_layout_editing();
    test_ipc_pipe_roundtrip();
    printf("PASS all resize and IPC tests\n");
    return 0;
}
