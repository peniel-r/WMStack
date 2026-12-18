// Live regression tests: the selection border must only be visible for a focused managed window
// or an explicitly selected zone, never while a floating or excluded window is focused.
#include "../src/config.h"
#include "../src/hooks.h"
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

static HWND find_own_window(const wchar_t *class_name) {
    HWND hwnd = nullptr;
    while ((hwnd = FindWindowExW(nullptr, hwnd, class_name, nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) {
            return hwnd;
        }
    }
    return nullptr;
}

static HWND find_border(void) {
    return find_own_window(L"WMStackSelectionBorderClass");
}

static bool badge_visible(void) {
    return IsWindowVisible(find_own_window(L"WMStackStackBadgeClass")) != 0;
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

static bool is_above(HWND upper, HWND lower) {
    for (HWND h = GetWindow(upper, GW_HWNDNEXT); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
        if (h == lower) return true;
    }
    return false;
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

static BYTE border_alpha(void) {
    BYTE  alpha = 0;
    DWORD flags = 0;
    CHECK(GetLayeredWindowAttributes(find_border(), nullptr, &alpha, &flags) && (flags & LWA_ALPHA) != 0);
    return alpha;
}

static void expect_stays_hidden(DWORD ms) {
    ULONGLONG end = GetTickCount64() + ms;
    while (GetTickCount64() < end) {
        overlay_update_selection_border(); // What unrelated window events do
        CHECK(!border_visible());
        pump();
    }
}

static void test_autohide(WMStackConfig *cfg, HMONITOR hmon, HWND managed, HWND other, HWND excluded) {
    cfg->selection_border.autohide = true;
    cfg->selection_border.alpha    = 200;
    config_set_current(cfg);
    focus(other);
    WAIT_FOR(border_on_zone(hmon, 1));
    WAIT_FOR(!border_visible());
    puts("PASS autohide reveals on a focus change");


    overlay_reveal_selection_border();
    CHECK(border_on_zone(hmon, 1));
    CHECK(border_alpha() == 200);
    WAIT_FOR(border_alpha() < 200);
    CHECK(border_visible());
    BYTE faded = border_alpha();
    overlay_update_selection_border();
    CHECK(border_alpha() == faded);
    puts("PASS autohide reveals, then fades; a refresh does not reset the fade");

    overlay_reveal_selection_border();
    CHECK(border_visible() && border_alpha() == 200);
    WAIT_FOR(!border_visible());
    expect_stays_hidden(400);
    puts("PASS autohide restarts mid-fade, then stays hidden across refreshes");

    overlay_invalidate_cache(); // Reload, display change or desktop switch without a new focus
    expect_stays_hidden(400);
    puts("PASS autohide ignores refreshes that do not change the focus");

    focus(managed);
    WAIT_FOR(border_on_zone(hmon, 0));
    WAIT_FOR(!border_visible());
    expect_stays_hidden(400);
    puts("PASS autohide reveals once per focus change");

    focus(excluded);
    overlay_reveal_selection_border();
    CHECK(!border_visible());
    focus(other); // Focus arriving while the reveal is still running
    WAIT_FOR(border_on_zone(hmon, 1));
    WAIT_FOR(!border_visible());
    puts("PASS autohide never reveals over excluded windows but survives a focus hand-off");

    overlay_reveal_selection_border();
    WAIT_FOR(border_alpha() < 200);
    cfg->selection_border.autohide = false;
    config_set_current(cfg);
    overlay_update_selection_border();
    ULONGLONG end = GetTickCount64() + 500;
    while (GetTickCount64() < end) {
        CHECK(border_visible() && border_alpha() == 200);
        pump();
    }
    puts("PASS disabling autohide mid-fade keeps the border visible");
}

// The stack indicator shares the hold/fade timers with the autohide border
static void test_stack_indicator_fade(HMONITOR hmon, HWND managed) {
    focus(managed);
    zones_add_window(hmon, 1, managed);
    CHECK(zones_get_monitor(hmon)->zones[1].count == 2);

    overlay_show_stack_indicator(hmon, 1);
    CHECK(badge_visible());
    ULONGLONG shown = GetTickCount64();
    while (GetTickCount64() - shown < 800) {
        pump();
    }
    CHECK(badge_visible());
    overlay_show_stack_indicator(hmon, 1); // Restarts the hold
    shown = GetTickCount64();
    while (GetTickCount64() - shown < 800) {
        pump();
        CHECK(badge_visible());
    }
    WAIT_FOR(!badge_visible());
    puts("PASS stack indicator holds, restarts and fades out");
}

static void test_focus_follows_mouse_setting(void) {
    BOOL  tracking = FALSE, now = FALSE;
    DWORD delay = 0, now_delay = 0;
    CHECK(SystemParametersInfoW(SPI_GETACTIVEWINDOWTRACKING, 0, &tracking, 0));
    CHECK(SystemParametersInfoW(SPI_GETACTIVEWNDTRKTIMEOUT, 0, &delay, 0));
    CHECK(atexit(hooks_restore_focus_follows_mouse) == 0);

    CHECK(hooks_set_focus_follows_mouse(true, 900));
    CHECK(hooks_set_focus_follows_mouse(true, 700)); // A reload must not overwrite the saved values
    CHECK(SystemParametersInfoW(SPI_GETACTIVEWINDOWTRACKING, 0, &now, 0) && now);
    CHECK(SystemParametersInfoW(SPI_GETACTIVEWNDTRKTIMEOUT, 0, &now_delay, 0) && now_delay == 700);

    CHECK(hooks_set_focus_follows_mouse(false, 0));
    CHECK(SystemParametersInfoW(SPI_GETACTIVEWINDOWTRACKING, 0, &now, 0) && now == tracking);
    CHECK(SystemParametersInfoW(SPI_GETACTIVEWNDTRKTIMEOUT, 0, &now_delay, 0) && now_delay == delay);
    puts("PASS focus_follows_mouse applies and restores the original Windows setting");
}

int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    test_focus_follows_mouse_setting();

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
    // Focused but not raised, as with focus_follows_mouse: windows covering it cover the border too
    SetWindowPos(excluded, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(GetForegroundWindow() == managed);
    WAIT_FOR(is_above(excluded, find_border()) && is_above(find_border(), managed));
    SetWindowPos(managed, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    WAIT_FOR(is_above(find_border(), managed) && is_above(managed, excluded));
    puts("PASS border stays directly above the focused window, below windows covering it");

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

    zones_toggle_float(managed); // Tile it again: zone 0 = managed, zone 1 = other
    CHECK(zones_find_window(managed, nullptr, nullptr, nullptr));
    test_autohide(&cfg, hmon, managed, other, excluded);
    test_stack_indicator_fade(hmon, managed);

    DestroyWindow(excluded);
    DestroyWindow(other);
    DestroyWindow(managed);
    overlay_shutdown();
    zones_shutdown();
    puts("PASS all selection border tests");
    return 0;
}
