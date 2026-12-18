// Live regression tests: the selection border must only be visible for a focused managed window
// or an explicitly selected zone, never while a floating or excluded window is focused.
#include "../src/config.h"
#include "../src/overlay.h"
#include "../src/zones.h"

#include <stdio.h>
#include <stdlib.h>

static const wchar_t *MANAGED_CLASS  = L"WMStackBorderTestManaged";
static const wchar_t *EXCLUDED_CLASS = L"WMStackBorderTestExcluded";

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

// Pump messages (including the overlay's foreground sync timer) until the condition holds.
#define WAIT_FOR(expr) do { \
    ULONGLONG deadline_ = GetTickCount64() + 3000; \
    while (!(expr)) { \
        CHECK(GetTickCount64() < deadline_ && #expr); \
        pump(); \
    } \
} while (0)

static void pump(void) {
    MSG msg = {};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

static HWND find_border(void) {
    HWND hwnd = nullptr;
    while ((hwnd = FindWindowExW(nullptr, hwnd, L"WMStackSelectionBorderClass", nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) {
            return hwnd;
        }
    }
    return nullptr;
}

static bool border_visible(void) {
    return IsWindowVisible(find_border()) != 0;
}

static bool border_on_zone(HMONITOR hmon, size_t zone) {
    MonitorZones *mon = zones_get_monitor(hmon);
    RECT want = zones_compute_pixel_rect(mon->work_area, mon->zones[zone].rect);
    RECT got  = {};
    return border_visible() && GetWindowRect(find_border(), &got) && EqualRect(&want, &got);
}

static HWND create_window(const wchar_t *class_name) {
    HWND hwnd = CreateWindowExW(0, class_name, class_name, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                200, 200, 500, 350, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr);
    return hwnd;
}

static void focus(HWND hwnd) {
    HWND  fg  = GetForegroundWindow();
    DWORD tid = (fg != nullptr) ? GetWindowThreadProcessId(fg, nullptr) : 0;
    bool attached = tid != 0 && tid != GetCurrentThreadId() &&
                    AttachThreadInput(GetCurrentThreadId(), tid, TRUE);
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    if (attached) {
        AttachThreadInput(GetCurrentThreadId(), tid, FALSE);
    }
    WAIT_FOR(GetForegroundWindow() == hwnd);
}

int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    cfg.virtual_desktops = false;
    cfg.auto_arrange     = false; // Never touch the user's own windows
    cfg.remember_layouts = false;
    cfg.exclusions.class_count = 1;
    wcscpy(cfg.exclusions.classes[0], EXCLUDED_CLASS);
    config_set_current(&cfg);

    const wchar_t *classes[] = { MANAGED_CLASS, EXCLUDED_CLASS };
    for (size_t i = 0; i < 2; i++) {
        WNDCLASSEXW wc = {
            .cbSize        = sizeof(wc),
            .lpfnWndProc   = DefWindowProcW,
            .hInstance     = GetModuleHandleW(nullptr),
            .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1),
            .lpszClassName = classes[i],
        };
        CHECK(RegisterClassExW(&wc));
    }

    zones_init();
    CHECK(overlay_init(GetModuleHandleW(nullptr)));
    zones_apply_config(&cfg, true);

    HMONITOR hmon = MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY);
    zones_set_layout(hmon, LAYOUT_SPLIT_50_50);

    HWND managed  = create_window(MANAGED_CLASS);
    HWND other    = create_window(MANAGED_CLASS);
    HWND excluded = create_window(EXCLUDED_CLASS);
    CHECK(!zones_is_manageable_window(excluded));

    focus(managed);
    zones_add_window(hmon, 0, managed);
    overlay_update_selection_border();
    WAIT_FOR(border_on_zone(hmon, 0));
    puts("PASS focused managed window shows the border");

    // Any unrelated window event calls overlay_update_selection_border()
    focus(excluded);
    WAIT_FOR(!border_visible());
    overlay_update_selection_border();
    CHECK(!border_visible());
    PostMessageW(find_border(), WM_DWMCOLORIZATIONCOLORCHANGED, 0, 0);
    for (int i = 0; i < 20; i++) {
        pump();
        CHECK(!border_visible());
    }
    puts("PASS excluded window keeps the border hidden across refreshes");

    focus(managed);
    WAIT_FOR(border_on_zone(hmon, 0));
    zones_toggle_float(managed);
    overlay_update_selection_border();
    CHECK(!border_visible());
    for (int i = 0; i < 20; i++) {
        pump();
        overlay_update_selection_border();
        CHECK(!border_visible());
    }
    puts("PASS floating the focused window hides the border");

    // Explicitly selecting an empty zone still gives feedback, until something else is focused
    zones_select_direction(1, 0);
    overlay_show_explicit_selection();
    CHECK(border_on_zone(hmon, 1));
    overlay_update_selection_border();
    CHECK(border_on_zone(hmon, 1));
    focus(excluded);
    WAIT_FOR(!border_visible());
    focus(managed);
    for (int i = 0; i < 20; i++) {
        pump();
        CHECK(!border_visible());
    }
    puts("PASS explicit selection shows the border until focus changes");

    zones_toggle_float(managed);
    overlay_update_selection_border();
    WAIT_FOR(border_on_zone(hmon, 0));
    zones_toggle_float(managed);
    overlay_update_selection_border();
    CHECK(!border_visible());
    puts("PASS re-tiling restores the border and re-floating hides it");

    focus(other);
    zones_add_window(hmon, 1, other);
    overlay_update_selection_border();
    WAIT_FOR(border_on_zone(hmon, 1));
    puts("PASS border follows the next managed window");

    DestroyWindow(excluded);
    DestroyWindow(other);
    DestroyWindow(managed);
    overlay_shutdown();
    zones_shutdown();
    puts("PASS all selection border tests");
    return 0;
}
