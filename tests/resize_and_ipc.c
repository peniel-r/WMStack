// Unit & integration tests for keyboard zone resizing, reset_layout, config resize_step, and IPC.
#include "../src/config.h"
#include "../src/desktops.h"
#include "../src/ipc.h"
#include "../src/zones.h"

#include <math.h>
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
    HMONITOR target_hmon = zones_get_target_monitor(GetForegroundWindow());
    MonitorZones *tmon   = zones_get_monitor(target_hmon);
    CHECK(tmon != nullptr);
    zones_set_selected_zone(target_hmon, 0);

    run_ipc_roundtrip(4, "layout", "grid_2x2", 0);
    CHECK(tmon->layout == LAYOUT_GRID_2X2);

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

    ipc_shutdown();
    zones_shutdown();
    printf("PASS IPC named-pipe roundtrip\n");
}

int main(void) {
    test_config_resize_step_and_bindings();
    test_zone_resize_and_reset();
    test_ipc_pipe_roundtrip();
    printf("PASS all resize and IPC tests\n");
    return 0;
}
