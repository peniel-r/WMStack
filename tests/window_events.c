// Live test of the real event path: another process minimizes, hides and maximizes its windows,
// because the hooks ignore windows of their own process.
#include "../src/config.h"
#include "../src/hooks.h"
#include "../src/overlay.h"
#include "../src/zones.h"

#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const wchar_t *CHILD_CLASS = L"WMStackEventTestChild";
constexpr UINT WM_TEST_SHOW = WM_APP + 1; // wparam: SW_* command
constexpr UINT WM_TEST_EVENT = WM_APP + 2; // wparam: WinEvent to raise
constexpr UINT WM_TEST_EDGES = WM_APP + 3; // Move edges by left/top (wparam) and right/bottom (lparam)

constexpr UINT WM_TEST_CAPTION = WM_APP + 4; // Put the title bar back, as some apps do
constexpr UINT WM_TEST_OWN_BAR = WM_APP + 5; // wparam: draw into the title bar, as browsers do

static HANDLE g_child = nullptr;

static void stop_child(void) {
    if (g_child != nullptr) {
        TerminateProcess(g_child, 0);
        CloseHandle(g_child);
        g_child = nullptr;
    }
}

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

#define WAIT_FOR(expr) do { \
    ULONGLONG deadline_ = GetTickCount64() + 3000; \
    while (!(expr)) { \
        CHECK(GetTickCount64() < deadline_ && #expr); \
        pump(); \
    } \
} while (0)

static int g_hotkeys[2] = {}; // First presses and repeats

static void pump(void) {
    MSG msg = {};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        if (msg.message == WM_WMSTACK_HOTKEY) {
            g_hotkeys[msg.lParam != 0]++;
        }
        DispatchMessageW(&msg);
    }
    MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

static void settle(DWORD ms) {
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end;) {
        pump();
    }
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_TEST_SHOW) {
        ShowWindow(hwnd, (int)wparam);
        return 0;
    }
    constexpr UINT FRAME = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    if (msg == WM_TEST_CAPTION) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_CAPTION);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, FRAME);
        return 0;
    }
    if (msg == WM_TEST_OWN_BAR) {
        SetPropW(hwnd, L"own", (HANDLE)wparam);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, FRAME);
        return 0;
    }
    if (msg == WM_NCCALCSIZE && wparam != 0 && GetPropW(hwnd, L"own") != nullptr) {
        RECT *rc  = &((NCCALCSIZE_PARAMS *)lparam)->rgrc[0];
        LONG  top = rc->top;
        DefWindowProcW(hwnd, msg, wparam, lparam);
        rc->top = top;
        return 0;
    }
    if (msg == WM_TEST_EVENT) {
        NotifyWinEvent((DWORD)wparam, hwnd, OBJID_WINDOW, CHILDID_SELF);
        return 0;
    }
    if (msg == WM_TEST_EDGES) {
        RECT rc = {};
        GetWindowRect(hwnd, &rc);
        rc.left   += (short)LOWORD(wparam);
        rc.top    += (short)HIWORD(wparam);
        rc.right  += (short)LOWORD(lparam);
        rc.bottom += (short)HIWORD(lparam);
        SetWindowPos(hwnd, nullptr, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static int child_main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc = { .lpfnWndProc = child_proc, .hInstance = GetModuleHandleW(nullptr),
                     .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1), .lpszClassName = CHILD_CLASS };
    RegisterClassW(&wc);
    const wchar_t *titles[] = { L"wmstack-event-under", L"wmstack-event-top" };
    for (size_t i = 0; i < 2; i++) {
        CreateWindowExW(0, CHILD_CLASS, titles[i], WS_OVERLAPPEDWINDOW | WS_VISIBLE, 200, 200, 500, 350,
                        nullptr, nullptr, wc.hInstance, nullptr);
    }
    UINT_PTR expiry = SetTimer(nullptr, 0, 60000, nullptr); // Never outlive a crashed parent for long
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0 &&
           !(msg.message == WM_TIMER && msg.hwnd == nullptr && msg.wParam == expiry)) {
        DispatchMessageW(&msg);
    }
    return 0;
}

static HWND find_child(const wchar_t *title) {
    HWND hwnd = nullptr;
    WAIT_FOR((hwnd = FindWindowW(CHILD_CLASS, title)) != nullptr && IsWindowVisible(hwnd));
    return hwnd;
}

static bool tiled(HWND hwnd) {
    return zones_find_window(hwnd, nullptr, nullptr, nullptr);
}

static bool border_visible(void) {
    HWND border = nullptr;
    while ((border = FindWindowExW(nullptr, border, L"WMStackSelectionBorderClass", nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(border, &pid);
        if (pid == GetCurrentProcessId()) {
            return IsWindowVisible(border) != 0;
        }
    }
    return false;
}

// Windows gives the focus only to the process that had the last input, so send a key without meaning
static bool try_focus(HWND hwnd) {
    INPUT keys[2] = { { .type = INPUT_KEYBOARD, .ki = { .wVk = 0xFF } },
                      { .type = INPUT_KEYBOARD, .ki = { .wVk = 0xFF, .dwFlags = KEYEVENTF_KEYUP } } };
    SendInput(2, keys, sizeof(INPUT));
    SetForegroundWindow(hwnd);
    return GetForegroundWindow() == hwnd;
}

static void focus(HWND hwnd) {
    HWND  fg  = GetForegroundWindow();
    DWORD tid = (fg != nullptr) ? GetWindowThreadProcessId(fg, nullptr) : 0;
    bool attached = tid != 0 && tid != GetCurrentThreadId() && AttachThreadInput(GetCurrentThreadId(), tid, TRUE);
    SetForegroundWindow(hwnd);
    if (attached) {
        AttachThreadInput(GetCurrentThreadId(), tid, FALSE);
    }
    WAIT_FOR(GetForegroundWindow() == hwnd || try_focus(hwnd));
}

static RECT frame_of(HWND hwnd) {
    RECT rc = {};
    CHECK(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))));
    return rc;
}

static bool fits_zone(HWND hwnd, HMONITOR hmon, size_t zone) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    RECT want = zones_compute_pixel_rect(mon->work_area, mon->zones[zone].rect), got = frame_of(hwnd);
    return labs(want.left - got.left) <= 1 && labs(want.top - got.top) <= 1 &&
           labs(want.right - got.right) <= 1 && labs(want.bottom - got.bottom) <= 1;
}

static bool in_zone(HWND hwnd, size_t zone) {
    size_t at = 0;
    return zones_find_window(hwnd, nullptr, &at, nullptr) && at == zone;
}

static bool above(HWND upper, HWND lower) {
    for (HWND h = GetWindow(upper, GW_HWNDNEXT); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
        if (h == lower) return true;
    }
    return false;
}

static void begin_drag(HWND hwnd) {
    PostMessageW(hwnd, WM_TEST_EVENT, EVENT_SYSTEM_MOVESIZESTART, 0);
    settle(100);
}

static void end_drag(HWND hwnd) {
    PostMessageW(hwnd, WM_TEST_EVENT, EVENT_SYSTEM_MOVESIZEEND, 0);
    settle(100);
}

static void move_edges(HWND hwnd, int left, int top, int right, int bottom) {
    PostMessageW(hwnd, WM_TEST_EDGES, MAKELONG(left, top), MAKELONG(right, bottom));
}

// Expects `a` in zone 0 and `b` in zone 1 of a 50/50 split
static void test_plain_drags(WMStackConfig *cfg, HMONITOR hmon, HWND a, HWND b) {
    WAIT_FOR(fits_zone(a, hmon, 0) && fits_zone(b, hmon, 1));
    begin_drag(a);
    move_edges(a, 220, 90, 220, 90);
    settle(60);
    CHECK(!fits_zone(a, hmon, 0));
    end_drag(a);
    WAIT_FOR(in_zone(a, 0) && fits_zone(a, hmon, 0));
    puts("PASS a tiled window dragged without the modifier snaps back");

    cfg->drag_release = DRAG_RELEASE_FLOAT;
    config_set_current(cfg);
    begin_drag(a);
    move_edges(a, 10, 5, 10, 5);
    end_drag(a);
    WAIT_FOR(in_zone(a, 0) && fits_zone(a, hmon, 0)); // Only nudged
    begin_drag(a);
    move_edges(a, 220, 90, 220, 90);
    settle(60);
    RECT dropped = frame_of(a);
    end_drag(a);
    settle(300);
    RECT now = frame_of(a);
    CHECK(!tiled(a) && zones_is_floating(a) && EqualRect(&dropped, &now));
    zones_drop_window(hmon, 0, a);
    CHECK(in_zone(a, 0) && !zones_is_floating(a));
    WAIT_FOR(fits_zone(a, hmon, 0));
    cfg->drag_release = DRAG_RELEASE_SNAP_BACK;
    config_set_current(cfg);
    puts("PASS or floats where it was dropped, until it is dropped on a zone");
}

static void test_edge_drag(HMONITOR hmon, HWND a, HWND b) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    begin_drag(a);
    for (int i = 0; i < 5; i++) {
        move_edges(a, 0, 0, -30, 0);
        settle(40);
    }
    WAIT_FOR(fits_zone(b, hmon, 1)); // Follows before the mouse is released
    CHECK(mon->zones[0].rect.w < 0.499);
    end_drag(a);
    WAIT_FOR(fits_zone(a, hmon, 0) && fits_zone(b, hmon, 1));
    CHECK(mon->has_overrides[LAYOUT_SPLIT_50_50]);
    CHECK(mon->zones[0].rect.w + mon->zones[1].rect.w > 0.9999);

    double before = mon->zones[0].rect.w;
    begin_drag(a);
    move_edges(a, 0, 0, 0, -80); // The edge of the screen is not a line between zones
    end_drag(a);
    WAIT_FOR(fits_zone(a, hmon, 0));
    CHECK(mon->zones[0].rect.w == before);
    zones_reset_layout(hmon);
    WAIT_FOR(fits_zone(a, hmon, 0) && fits_zone(b, hmon, 1));
    puts("PASS dragging an edge moves the split and its neighbor");
}

static void test_swap_and_last(HMONITOR hmon, HWND a, HWND b) {
    focus(a);
    settle(100);
    focus(b);
    settle(100);
    CHECK(zones_focus_last());
    WAIT_FOR(GetForegroundWindow() == a);
    CHECK(zones_focus_last());
    WAIT_FOR(GetForegroundWindow() == b);
    puts("PASS the last window toggles between two");

    focus(a);
    settle(100);
    CHECK(!zones_swap_direction(0, -1)); // Nothing above
    CHECK(zones_swap_direction(1, 0));
    CHECK(in_zone(a, 1) && in_zone(b, 0));
    WAIT_FOR(fits_zone(a, hmon, 1) && fits_zone(b, hmon, 0));
    size_t selected = 0;
    CHECK(zones_get_selected_zone(nullptr, &selected, nullptr) && selected == 1); // Stays with the window
    CHECK(zones_swap_direction(-1, 0));
    WAIT_FOR(fits_zone(a, hmon, 0) && fits_zone(b, hmon, 1));
    puts("PASS zones swap their windows and the selection follows");
}

static void test_stack_behind(WMStackConfig *cfg, HMONITOR hmon, HWND a, HWND b) {
    zones_add_window(hmon, 0, b);
    CHECK(!IsWindowVisible(a) && IsWindowVisible(b));
    cfg->stack_behind = true;
    config_set_current(cfg);
    zones_apply_config(cfg, false); // Live reload brings the hidden window back
    WAIT_FOR(IsWindowVisible(a) && above(b, a) && fits_zone(a, hmon, 0) && fits_zone(b, hmon, 0));
    CHECK(in_zone(a, 0) && in_zone(b, 0));

    focus(b);
    CHECK(zones_cycle_stack(hmon, 0, 1));
    WAIT_FOR(above(a, b) && IsWindowVisible(b) && fits_zone(b, hmon, 0) && GetForegroundWindow() == a);
    settle(200);
    CHECK(in_zone(a, 0) && in_zone(b, 0));
    focus(b); // As from Alt+Tab or the taskbar
    settle(200);
    const ZoneStack *z = &zones_get_monitor(hmon)->zones[0];
    CHECK(z->windows[z->active_idx] == b && IsWindowVisible(a) && above(b, a));
    puts("PASS stacked windows can stay behind the active one");

    PostMessageW(a, WM_TEST_SHOW, SW_HIDE, 0); // Its app hides it; WMStack did not
    WAIT_FOR(!tiled(a));
    PostMessageW(a, WM_TEST_SHOW, SW_SHOW, 0);
    WAIT_FOR(tiled(a));

    cfg->stack_behind = false;
    config_set_current(cfg);
    zones_apply_config(cfg, false);
    CHECK(zones_find_window(b, nullptr, nullptr, nullptr));
    CHECK(IsWindowVisible(a) != IsWindowVisible(b));
    puts("PASS switching back hides them again");
}

static void press(WORD vk, bool down) {
    INPUT in = { .type = INPUT_KEYBOARD, .ki = { .wVk = vk, .dwFlags = down ? 0 : KEYEVENTF_KEYUP } };
    CHECK(SendInput(1, &in, sizeof(in)) == 1);
}

static void test_keyboard_thread(WMStackConfig *cfg) {
    cfg->keybindings[ACTION_GROW_LEFT]  = (KeyChord){ 0, VK_F23, true };
    cfg->keybindings[ACTION_LAST_WINDOW] = (KeyChord){ 0, VK_F22, true };
    config_set_current(cfg);
    hooks_apply_keybindings();

    // No messages are pumped here: a busy main thread must not hold up the keyboard
    ULONGLONG begin = GetTickCount64();
    MSG msg = {};
    press(VK_F22, true);
    press(VK_F22, false);
    while (!PeekMessageW(&msg, overlay_get_hwnd(), WM_WMSTACK_HOTKEY, WM_WMSTACK_HOTKEY, PM_REMOVE)) {
        CHECK(GetTickCount64() - begin < 1000);
        Sleep(1);
    }
    CHECK(msg.wParam == ACTION_LAST_WINDOW && msg.lParam == 0);
    puts("PASS shortcuts are caught without help from the main thread");

    memset(g_hotkeys, 0, sizeof(g_hotkeys));
    for (int i = 0; i < 4; i++) press(VK_F22, true);
    press(VK_F22, false);
    settle(200);
    CHECK(g_hotkeys[0] == 1 && g_hotkeys[1] == 0);
    for (int i = 0; i < 4; i++) press(VK_F23, true);
    settle(200);
    CHECK(g_hotkeys[0] == 2 && g_hotkeys[1] == 1); // One repeat until it has been dealt with
    hooks_repeat_done();
    press(VK_F23, true);
    settle(100);
    CHECK(g_hotkeys[1] == 2);
    press(VK_F23, false);
    hooks_repeat_done();
    memset(cfg->keybindings, 0, sizeof(cfg->keybindings));
    config_set_current(cfg);
    hooks_apply_keybindings();
    puts("PASS only resizing repeats while the key is held, without piling up");
}

static bool topmost(HWND hwnd) {
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

// Expects both in one stack of zone 0, `front` in front
static void test_window_commands(HMONITOR hmon, HWND front, HWND back) {
    WAIT_FOR(IsWindowVisible(front) && !IsWindowVisible(back));
    CHECK(zones_minimize_window(back) == nullptr); // Hidden in the stack
    WAIT_FOR(IsIconic(back) && IsWindowVisible(back) && !tiled(back));
    settle(900); // Appearing must not make it a new window
    CHECK(IsIconic(back) && !tiled(back) && IsWindowVisible(front) && in_zone(front, 0));
    CHECK(zones_minimize_window(back) == nullptr && strstr(zones_toggle_maximize(back), "minimized") != nullptr);
    PostMessageW(back, WM_SYSCOMMAND, SC_RESTORE, 0);
    WAIT_FOR(in_zone(back, 0) && IsWindowVisible(back) && !IsWindowVisible(front));
    CHECK(zones_minimize_window(back) == nullptr); // Now the one in front
    WAIT_FOR(IsIconic(back) && !tiled(back) && IsWindowVisible(front));
    PostMessageW(back, WM_SYSCOMMAND, SC_RESTORE, 0);
    WAIT_FOR(in_zone(back, 0) && !IsWindowVisible(front));
    puts("PASS minimizing a window, in front or hidden in its stack, and restoring it");

    WAIT_FOR(fits_zone(back, hmon, 0));
    CHECK(zones_toggle_maximize(back) == nullptr);
    WAIT_FOR(IsZoomed(back));
    CHECK(in_zone(back, 0) && zones_toggle_maximize(back) == nullptr);
    WAIT_FOR(!IsZoomed(back) && fits_zone(back, hmon, 0));
    CHECK(zones_toggle_maximize(front) == nullptr); // From behind it
    WAIT_FOR(IsZoomed(front) && IsWindowVisible(front) && !IsWindowVisible(back));
    CHECK(zones_toggle_maximize(front) == nullptr);
    WAIT_FOR(fits_zone(front, hmon, 0));
    puts("PASS maximizing and going back to the zone");

    CHECK(zones_toggle_always_on_top(front) == nullptr);
    WAIT_FOR(topmost(front));
    CHECK(zones_toggle_always_on_top(front) == nullptr);
    WAIT_FOR(!topmost(front));
    CHECK(zones_toggle_always_on_top(front) == nullptr); // Left on for the end of the test
    WAIT_FOR(topmost(front) && in_zone(front, 0));

    CHECK(zones_close_window(GetShellWindow()) != nullptr && zones_close_window(nullptr) != nullptr);
    CHECK(zones_close_window(back) == nullptr);
    WAIT_FOR(!IsWindow(back) && !tiled(back));
    CHECK(in_zone(front, 0) && IsWindowVisible(front));
    puts("PASS staying on top, and closing a hidden window");
}

static bool caption(HWND hwnd) {
    return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
}

static int bar_height(HWND hwnd) { // From the visible top to the content
    POINT at = {};
    ClientToScreen(hwnd, &at);
    return at.y - frame_of(hwnd).top;
}

static void work(void) { // As after every shortcut and command
    hooks_begin_work();
    hooks_end_work();
}

static bool fills_work_area(HWND hwnd, HMONITOR hmon) {
    RECT got = frame_of(hwnd), want = zones_get_monitor(hmon)->work_area;
    bool ok  = labs(got.left - want.left) <= 1 && labs(got.top - want.top) <= 1 && labs(got.right - want.right) <= 1 &&
               labs(got.bottom - want.bottom) <= 1;
    if (!ok) {
        fprintf(stderr, "frame %ld,%ld,%ld,%ld work area %ld,%ld,%ld,%ld\n", got.left, got.top, got.right, got.bottom,
                want.left, want.top, want.right, want.bottom);
    }
    return ok;
}

// Expects both in one stack of zone 0, `front` in front, and leaves them so
static void test_title_bars(WMStackConfig *cfg, HMONITOR hmon, HWND front, HWND back) {
    WAIT_FOR(fits_zone(front, hmon, 0));
    int before = bar_height(front);
    CHECK(caption(front) && zones_toggle_title_bar(front) == nullptr);
    CHECK(!caption(front) && (GetWindowLongPtrW(front, GWL_STYLE) & WS_THICKFRAME) != 0);
    WAIT_FOR(fits_zone(front, hmon, 0));
    printf("INFO title bar: %d pixels before, %d after\n", before, bar_height(front));
    CHECK(bar_height(front) < before / 2);
    CHECK(caption(back)); // Only this window was meant
    zones_activate_window(back);
    work();
    WAIT_FOR(!IsWindowVisible(front) && !caption(front));
    zones_activate_window(front);
    work();
    WAIT_FOR(IsWindowVisible(front) && !caption(front) && fits_zone(front, hmon, 0));
    puts("PASS hiding a title bar gives the space to the window, which still fits its zone");

    zones_float_in_place(front);
    work();
    WAIT_FOR(caption(front) && fits_zone(front, hmon, 0)); // In place
    CHECK(strstr(zones_toggle_title_bar(front), "not tiled") != nullptr);
    zones_drop_window(hmon, 0, front);
    work();
    WAIT_FOR(!caption(front) && fits_zone(front, hmon, 0));
    zones_toggle_float(front);
    work();
    WAIT_FOR(caption(front) && !tiled(front));
    settle(600);
    zones_toggle_float(front);
    work();
    WAIT_FOR(!caption(front) && fits_zone(front, hmon, 0));
    puts("PASS a floating window has its title bar, and loses it again in a zone");

    CHECK(zones_toggle_maximize(front) == nullptr);
    work();
    WAIT_FOR(IsZoomed(front) && caption(front));
    settle(400);
    CHECK(caption(front) && fills_work_area(front, hmon));
    CHECK(strstr(zones_toggle_title_bar(front), "maximized") != nullptr);
    CHECK(zones_toggle_maximize(front) == nullptr);
    work();
    WAIT_FOR(!IsZoomed(front) && !caption(front) && fits_zone(front, hmon, 0));
    focus(front);
    PostMessageW(front, WM_TEST_SHOW, SW_MAXIMIZE, 0); // On its own
    WAIT_FOR(IsZoomed(front) && caption(front));
    settle(400);
    CHECK(fills_work_area(front, hmon));
    PostMessageW(front, WM_TEST_SHOW, SW_RESTORE, 0);
    WAIT_FOR(!IsZoomed(front) && !caption(front));
    settle(400);
    CHECK(fits_zone(front, hmon, 0));
    puts("PASS a maximized window has its title bar and leaves the taskbar free");

    PostMessageW(front, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    WAIT_FOR(!tiled(front) && caption(front) && IsIconic(front));
    PostMessageW(front, WM_SYSCOMMAND, SC_RESTORE, 0);
    WAIT_FOR(tiled(front) && !caption(front) && fits_zone(front, hmon, 0) && !IsWindowVisible(back));
    CHECK(zones_toggle_title_bar(front) == nullptr && caption(front));
    WAIT_FOR(fits_zone(front, hmon, 0) && bar_height(front) == before);
    puts("PASS minimizing and restoring, and showing the title bar again");

    cfg->hide_title_bars = true;
    config_set_current(cfg);
    zones_apply_config(cfg, false);
    CHECK(caption(front)); // Chosen by hand
    zones_activate_window(back);
    work();
    WAIT_FOR(!caption(back) && fits_zone(back, hmon, 0));
    PostMessageW(back, WM_TEST_CAPTION, 0, 0);
    WAIT_FOR(caption(back));
    work();
    settle(300);
    CHECK(caption(back) && fits_zone(back, hmon, 0));
    puts("PASS hide_title_bars, and an app that puts its title bar back is left alone");

    SendMessageW(front, WM_TEST_OWN_BAR, TRUE, 0);
    zones_activate_window(front);
    CHECK(strstr(zones_toggle_title_bar(front), "draws its own") != nullptr && caption(front));
    SendMessageW(front, WM_TEST_OWN_BAR, FALSE, 0);
    CHECK(zones_toggle_title_bar(front) == nullptr && !caption(front));
    restore_all_windows();
    CHECK(caption(front));
    work();
    settle(200);
    CHECK(caption(front) && tiled(front));
    puts("PASS apps with their own title bar are left alone, and restoring everything includes title bars");

    cfg->hide_title_bars = false;
    cfg->rule_count      = 2;
    cfg->rules[0]        = (ConfigRule){ .title = L"event-top", .hide_title_bar = true, .has_hide_title_bar = true };
    cfg->rules[1]        = (ConfigRule){ .process = L"no-such-app.exe", .zone = 2 };
    config_set_current(cfg);
    zones_apply_config(cfg, false);
    work();
    WAIT_FOR(!caption(front) && fits_zone(front, hmon, 0));
    zones_float_in_place(front);
    work();
    WAIT_FOR(caption(front));
    zones_drop_window(hmon, 0, front);
    cfg->rule_count = 0;
    config_set_current(cfg);
    zones_apply_config(cfg, false);
    WAIT_FOR(caption(front) && fits_zone(front, hmon, 0));
    puts("PASS a rule hides the title bar, and removing the rule brings it back");
}

int main(int argc, char *argv[]) {
    if (argc > 1 && strcmp(argv[1], "child") == 0) {
        return child_main();
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    cfg.virtual_desktops = false;
    cfg.auto_arrange     = false; // Never touch the user's own windows
    cfg.auto_tile_new    = false;
    cfg.remember_layouts = false;
    memset(cfg.keybindings, 0, sizeof(cfg.keybindings));
    config_set_current(&cfg);

    zones_init();
    CHECK(overlay_init(GetModuleHandleW(nullptr)));
    zones_apply_config(&cfg, true);
    CHECK(atexit(stop_child) == 0);
    CHECK(atexit(restore_all_windows) == 0);
    CHECK(hooks_init(false, VK_SHIFT));

    wchar_t exe[MAX_PATH] = {}, cmd[MAX_PATH + 16] = {};
    CHECK(GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0);
    swprintf(cmd, MAX_PATH + 16, L"\"%ls\" child", exe);
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi = {};
    CHECK(CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
    CloseHandle(pi.hThread);
    g_child = pi.hProcess;

    HWND under = find_child(L"wmstack-event-under");
    HWND top   = find_child(L"wmstack-event-top");
    HMONITOR hmon = MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY);
    zones_set_layout(hmon, LAYOUT_SPLIT_50_50);
    zones_add_window(hmon, 0, under);
    zones_add_window(hmon, 0, top);
    CHECK(!IsWindowVisible(under) && IsWindowVisible(top));
    settle(300); // The hide event of WMStack's own SW_HIDE must not detach anything
    CHECK(tiled(under) && tiled(top) && !IsWindowVisible(under));
    puts("PASS WMStack's own hiding is not mistaken for the app's");

    PostMessageW(top, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    WAIT_FOR(!tiled(top) && IsWindowVisible(under));
    PostMessageW(top, WM_SYSCOMMAND, SC_RESTORE, 0);
    WAIT_FOR(tiled(top) && !IsWindowVisible(under));
    puts("PASS minimize reveals the next window and restore returns to the stack");

    PostMessageW(top, WM_TEST_SHOW, SW_HIDE, 0);
    WAIT_FOR(!tiled(top) && IsWindowVisible(under));
    PostMessageW(top, WM_TEST_SHOW, SW_SHOW, 0);
    WAIT_FOR(tiled(top) && !IsWindowVisible(under));
    puts("PASS closing to the tray reveals the next window and reopening returns to the stack");

    focus(top);
    WAIT_FOR(border_visible());
    PostMessageW(top, WM_TEST_SHOW, SW_MAXIMIZE, 0);
    WAIT_FOR(!border_visible());
    PostMessageW(top, WM_TEST_SHOW, SW_RESTORE, 0);
    WAIT_FOR(border_visible());
    zones_toggle_fullscreen(top);
    WAIT_FOR(!border_visible());
    zones_toggle_fullscreen(top);
    WAIT_FOR(border_visible());
    puts("PASS the border hides while its window is maximized or fullscreen");

    zones_add_window(hmon, 1, under);
    CHECK(IsWindowVisible(under));
    test_plain_drags(&cfg, hmon, top, under);
    test_edge_drag(hmon, top, under);
    test_swap_and_last(hmon, top, under);
    test_stack_behind(&cfg, hmon, top, under);
    test_keyboard_thread(&cfg);
    zones_add_window(hmon, 0, under);
    zones_add_window(hmon, 0, top);
    test_title_bars(&cfg, hmon, top, under);
    if (!in_zone(under, 0) || IsWindowVisible(under)) {
        zones_add_window(hmon, 0, under);
        zones_add_window(hmon, 0, top);
    }
    test_window_commands(hmon, top, under);
    CHECK(zones_toggle_title_bar(top) == nullptr && !caption(top));

    hooks_shutdown();
    overlay_shutdown();
    zones_shutdown();
    WAIT_FOR(!topmost(top) && caption(top));
    puts("PASS quitting takes windows off the top again and brings title bars back");
    puts("PASS all live window event tests");
    return 0;
}