// Live regression tests: the selection border must only be visible for a focused managed window
// or an explicitly selected zone, never while a floating or excluded window is focused.
#include "../src/config.h"
#include "../src/hooks.h"
#include "../src/motion.h"
#include "../src/panel.h"
#include "../src/overlay.c" // The border and overlay are checked part by part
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


static bool badge_visible(void) {
    return IsWindowVisible(find_own_window(L"WMStackStackBadgeClass")) != 0;
}

static bool border_visible(void) {
    int shown = 0;
    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        shown += IsWindowVisible(g_border_hwnds[i]) != 0;
    }
    CHECK(shown == 0 || shown == BORDER_STRIPS);
    return shown != 0;
}

static RECT border_rect(void) {
    RECT all = {};
    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        RECT rc = {}, sum = {};
        CHECK(GetWindowRect(g_border_hwnds[i], &rc));
        UnionRect(&sum, &all, &rc);
        all = sum;
    }
    return all;
}

static bool border_on_zone(HMONITOR hmon, size_t zone) {
    MonitorZones *mon = zones_get_monitor(hmon);
    RECT want = zones_compute_pixel_rect(mon->work_area, mon->zones[zone].rect);
    RECT got  = border_rect();
    return border_visible() && EqualRect(&want, &got);
}

static bool is_above(HWND upper, HWND lower) {
    for (HWND h = GetWindow(upper, GW_HWNDNEXT); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
        if (h == lower) return true;
    }
    return false;
}

static bool border_directly_above(HWND hwnd, HWND covering) {
    for (size_t i = 0; i < BORDER_STRIPS; i++) {
        if (!is_above(g_border_hwnds[i], hwnd) || (covering != nullptr && !is_above(covering, g_border_hwnds[i]))) {
            return false;
        }
    }
    return true;
}

// What is really on the screen. Something of the user's may cover part of the edge, so look along it.
static bool border_painted(void) {
    HDC  screen = GetDC(nullptr);
    RECT rc     = border_rect();
    int  hits   = 0;
    for (int i = 1; i < 16; i++) {
        hits += GetPixel(screen, rc.left + (rc.right - rc.left) * i / 16, rc.top) == g_border_drawn.rgb;
        hits += GetPixel(screen, rc.left, rc.top + (rc.bottom - rc.top) * i / 16) == g_border_drawn.rgb;
    }
    ReleaseDC(nullptr, screen);
    return hits >= 10;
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
    overlay_request_sync(); // From the foreground event, which ignores windows of this process
}

static BYTE border_alpha(void) {
    return g_border_cached_a;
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

// Expects two windows in zone 1
static void test_tabs(WMStackConfig *cfg, HMONITOR hmon, HWND in_zone_0) {
    const ZoneStack *z = &zones_get_monitor(hmon)->zones[1];
    CHECK(z->count == 2);
    cfg->stack_indicator.style = STACK_STYLE_TABS;
    config_set_current(cfg);
    focus(z->windows[z->active_idx]);
    overlay_show_stack_indicator(hmon, 1);
    CHECK(badge_visible() && g_badge_look.tab_step > 0);
    CHECK((GetWindowLongPtrW(g_badge_hwnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT) == 0);
    for (size_t i = 0; i < 2; i++) {
        size_t target = 1 - z->active_idx;
        int    x      = (int)target * g_badge_look.tab_step + g_badge_look.tab_step / 2;
        PostMessageW(g_badge_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, 5));
        WAIT_FOR(z->active_idx == target && GetForegroundWindow() == z->windows[target]);
        CHECK(!IsWindowVisible(z->windows[1 - target]));
    }
    puts("PASS clicking a tab switches to its window");

    cfg->stack_indicator.autohide = false;
    config_set_current(cfg);
    overlay_show_stack_indicator(hmon, 1);
    for (ULONGLONG end = GetTickCount64() + 1500; GetTickCount64() < end;) {
        pump();
        CHECK(badge_visible());
    }
    CHECK(is_above(g_badge_hwnd, z->windows[z->active_idx]));
    focus(in_zone_0);
    zones_set_selected_zone(hmon, 0);
    WAIT_FOR(!badge_visible()); // One window there, so nothing to show
    focus(z->windows[z->active_idx]);
    zones_set_selected_zone(hmon, 1);
    WAIT_FOR(badge_visible());

    cfg->stack_indicator.autohide = true;
    cfg->stack_indicator.style    = STACK_STYLE_PILL;
    config_set_current(cfg);
    overlay_invalidate_cache();
    WAIT_FOR(!badge_visible());
    overlay_show_stack_indicator(hmon, 1);
    CHECK((GetWindowLongPtrW(g_badge_hwnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0);
    puts("PASS a permanent indicator stays with the selected zone");
}

static void test_stack_picker(HMONITOR hmon) {
    const ZoneStack *z = &zones_get_monitor(hmon)->zones[1];
    HWND active = z->windows[z->active_idx], other = z->windows[1 - z->active_idx];
    focus(active);
    CHECK(!panel_show_stack(hmon, 0)); // A single window
    CHECK(panel_show_stack(hmon, 1) && panel_is_open());
    WAIT_FOR(GetForegroundWindow() == panel_get_hwnd());
    PostMessageW(panel_get_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    WAIT_FOR(!panel_is_open() && GetForegroundWindow() == active);

    BYTE alpha = 0;
    CHECK(panel_show_stack(hmon, 1));
    CHECK(GetLayeredWindowAttributes(panel_get_hwnd(), nullptr, &alpha, nullptr) && (alpha < 255) == motion_enabled());
    WAIT_FOR(GetLayeredWindowAttributes(panel_get_hwnd(), nullptr, &alpha, nullptr) && alpha == 255);
    panel_close();
    WAIT_FOR(GetForegroundWindow() == active);
    puts("PASS the picker fades in");

    CHECK(panel_show_stack(hmon, 1)); // Takes keys from the first frame on
    PostMessageW(panel_get_hwnd(), WM_KEYDOWN, VK_RETURN, 0); // The other one is preselected
    WAIT_FOR(!panel_is_open() && GetForegroundWindow() == other);
    CHECK(z->windows[z->active_idx] == other && !IsWindowVisible(active));

    CHECK(panel_show_stack(hmon, 1));
    CHECK(panel_handle_action(ACTION_STACK_PICKER)); // Pressing the shortcut again moves on
    focus(other);
    WAIT_FOR(!panel_is_open());
    CHECK(z->windows[z->active_idx] == other);
    puts("PASS the stack picker switches, cancels and closes when it loses the focus");

    CHECK(panel_show_layouts(hmon, (POINT){ 100, 100 }));
    PostMessageW(panel_get_hwnd(), WM_KEYDOWN, '3', 0);
    WAIT_FOR(!panel_is_open());
    CHECK(zones_get_layout(hmon) == LAYOUT_MAIN_60_40_STACK);
    zones_set_layout(hmon, LAYOUT_SPLIT_50_50);
    puts("PASS the layout picker sets the layout");
}

static void test_painting(void) {
    constexpr int W = 64, H = 48;
    static uint32_t px[W * H];
    const uint32_t fill = make_premul_argb(100, 200, 100, 50), rim = make_premul_argb(255, 10, 20, 30);
    paint_card(px, W, H, (RECT){ 0, 0, W, H }, 12, 2, fill, rim);
    CHECK(px[0] == 0 && px[W - 1] == 0 && px[(H - 1) * W] == 0 && px[H * W - 1] == 0);
    CHECK(px[W / 2] == rim && px[W + W / 2] == rim && px[2 * W + W / 2] == fill);
    CHECK(px[H / 2 * W] == rim && px[H / 2 * W + 1] == rim && px[H / 2 * W + 2] == fill);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint32_t c = px[y * W + x], a = c >> 24;
            CHECK(c == px[y * W + (W - 1 - x)] && c == px[(H - 1 - y) * W + x]);              // Symmetric
            CHECK((c & 0xFF) <= a && ((c >> 8) & 0xFF) <= a && ((c >> 16) & 0xFF) <= a); // Valid premultiplied
        }
    }

    // Any slice of a card must equal the same part of the whole: the border is drawn in slices
    static uint32_t part[W * H];
    paint_card(part, 20, 10, (RECT){ -40, -5, W - 40, H - 5 }, 12, 2, fill, rim);
    for (int y = 0; y < 10; y++) {
        for (int x = 0; x < 20; x++) {
            CHECK(part[y * 20 + x] == px[(y + 5) * W + x + 40]);
        }
    }
    paint_card(px, W, H, (RECT){ 5, 5, 6, 6 }, 12, 2, fill, rim); // Smaller than its own corners
    paint_card(px, W, H, (RECT){ 5, 5, 5, 9 }, 12, 2, fill, rim);
    puts("PASS cards have clean, symmetric rounded corners");
}

// Text of any color over any background, also outside the buffer
static void test_text_mask(void) {
    CHECK(ensure_dib_surface(120, 40));
    const uint32_t back = make_premul_argb(200, 240, 230, 90);
    HFONT   font = create_overlay_font(28, FW_BOLD, 96);
    HGDIOBJ prev = SelectObject(g_mem_dc, font);
    const COLORREF colors[] = { RGB(0, 0, 0), RGB(255, 255, 255), RGB(200, 30, 60) };
    for (size_t c = 0; c < 3; c++) {
        for (int i = 0; i < 120 * 40; i++) g_dib_pixels[i] = back;
        draw_text_over(g_mem_dc, g_dib_pixels, 120, 40, L"8", (RECT){ 20, 0, 100, 40 }, DT_CENTER | DT_SINGLELINE, colors[c]);
        draw_text_over(g_mem_dc, g_dib_pixels, 120, 40, L"8", (RECT){ -30, -20, 20, 20 }, DT_SINGLELINE, colors[c]);
        draw_text_over(g_mem_dc, g_dib_pixels, 120, 40, L"8", (RECT){ 200, 0, 300, 40 }, DT_SINGLELINE, colors[c]);
        uint32_t full = make_premul_argb(255, GetRValue(colors[c]), GetGValue(colors[c]), GetBValue(colors[c]));
        int inked = 0, plain = 0;
        for (int i = 0; i < 120 * 40; i++) {
            uint32_t px = g_dib_pixels[i], a = px >> 24;
            CHECK(a >= 199 && (px & 0xFF) <= a && ((px >> 8) & 0xFF) <= a && ((px >> 16) & 0xFF) <= a);
            inked += px == full;
            plain += px == back;
        }
        CHECK(inked > 20 && plain > 2000);
    }
    SelectObject(g_mem_dc, prev);
    DeleteObject(font);
    free_dib_surface();
    puts("PASS text of any color keeps its color and the background");
}

static RECT visible_frame(HWND hwnd) {
    RECT rc = {};
    CHECK(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc))));
    return rc;
}

static bool window_on_zone(HWND hwnd, HMONITOR hmon, size_t zone) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    RECT want = zones_compute_pixel_rect(mon->work_area, mon->zones[zone].rect);
    RECT got  = visible_frame(hwnd);
    return labs(want.left - got.left) <= 1 && labs(want.top - got.top) <= 1 &&
           labs(want.right - got.right) <= 1 && labs(want.bottom - got.bottom) <= 1;
}

static void test_window_motion(WMStackConfig *cfg, HMONITOR hmon, HWND hwnd) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    focus(hwnd);
    CHECK(zones_snap_window(hwnd, hmon, mon->zones[0].rect));
    WAIT_FOR(window_on_zone(hwnd, hmon, 0));
    if (!motion_enabled()) {
        puts("SKIP window motion: animation effects are turned off in Windows");
        return;
    }

    CHECK(zones_snap_window(hwnd, hmon, mon->zones[1].rect));
    CHECK(!window_on_zone(hwnd, hmon, 1));
    LONG last = visible_frame(hwnd).left;
    int  steps = 0;
    ULONGLONG begin = GetTickCount64();
    while (!window_on_zone(hwnd, hmon, 1)) {
        CHECK(GetTickCount64() - begin < 3000);
        pump();
        LONG left = visible_frame(hwnd).left;
        CHECK(left >= last);
        steps += left != last;
        last = left;
    }
    printf("     %d distinct positions in %llu ms\n", steps, GetTickCount64() - begin);
    CHECK(steps >= 4);
    puts("PASS a window glides to its zone without going backwards");

    // Turning around: it must first slow down, not stop or jump
    CHECK(zones_snap_window(hwnd, hmon, mon->zones[0].rect));
    ULONGLONG turn = GetTickCount64() + 60;
    while (GetTickCount64() < turn) pump();
    LONG   before = visible_frame(hwnd).left;
    CHECK(zones_snap_window(hwnd, hmon, mon->zones[1].rect));
    LONG   lowest = visible_frame(hwnd).left;
    CHECK(labs(lowest - before) < 200);
    turn = GetTickCount64() + 3000;
    while (!window_on_zone(hwnd, hmon, 1)) {
        CHECK(GetTickCount64() < turn);
        pump();
        LONG left = visible_frame(hwnd).left;
        lowest    = left < lowest ? left : lowest;
    }
    printf("     turned around %ld px further on\n", before - lowest);
    CHECK(lowest < before);
    puts("PASS a window that turns around keeps its speed at first");

    // Changing direction halfway must not lose track of the invisible borders
    for (int i = 0; i < 6; i++) {
        CHECK(zones_snap_window(hwnd, hmon, mon->zones[i % 2].rect));
        pump();
        pump();
    }
    CHECK(zones_snap_window(hwnd, hmon, mon->zones[0].rect));
    WAIT_FOR(window_on_zone(hwnd, hmon, 0));
    puts("PASS interrupted motion still lands exactly");

    CHECK(zones_snap_window(hwnd, hmon, mon->zones[1].rect));
    pump();
    motion_cancel(hwnd);
    for (int i = 0; i < 5; i++) pump(); // Let a position already on its way arrive
    RECT held = visible_frame(hwnd);
    for (int i = 0; i < 20; i++) pump();
    RECT now = visible_frame(hwnd);
    CHECK(EqualRect(&held, &now));
    puts("PASS a grabbed window stops moving");

    cfg->animations = false;
    config_set_current(cfg);
    CHECK(zones_snap_window(hwnd, hmon, mon->zones[0].rect) && window_on_zone(hwnd, hmon, 0));
    cfg->animations = true;
    config_set_current(cfg);
    puts("PASS animations = false places windows at once");
}

static void test_border_glide(HMONITOR hmon, HWND managed, HWND other) {
    if (!motion_enabled()) {
        return;
    }
    focus(managed);
    WAIT_FOR(border_on_zone(hmon, 0));
    focus(other);
    int between = 0;
    ULONGLONG begin = GetTickCount64();
    while (!border_on_zone(hmon, 1)) {
        CHECK(GetTickCount64() - begin < 3000);
        CHECK(border_visible());
        between += !border_on_zone(hmon, 0);
        pump();
    }
    CHECK(between >= 3);
    puts("PASS the border glides between zones");
    focus(managed); // The next test starts with a focus change
    WAIT_FOR(border_on_zone(hmon, 0));
}

static void test_zone_overlay(HMONITOR hmon) {
    overlay_show_zones(hmon, 0);
    CHECK(overlay_is_visible() && IsWindowVisible(g_overlay_hwnd));
    WAIT_FOR(g_overlay_fade.value >= 1.0 && EqualRect(&g_highlight_glide.value, &g_highlight_glide.to));
    MonitorZones *mon = zones_get_monitor(hmon);
    RECT card = zone_card_rect(mon, 0, monitor_dpi(hmon)), got = {};
    CHECK(GetWindowRect(g_highlight_hwnd, &got) && EqualRect(&card, &got));
    CHECK(is_above(g_overlay_hwnd, g_highlight_hwnd));

    // Repainting only the changed cards must give the same picture as a full repaint
    overlay_show_zones(hmon, 1);
    size_t bytes = (size_t)g_dib_w * (size_t)g_dib_h * sizeof(uint32_t);
    void *partial = malloc(bytes);
    CHECK(partial != nullptr);
    memcpy(partial, g_dib_pixels, bytes);
    render_and_present(mon, 1);
    CHECK(memcmp(partial, g_dib_pixels, bytes) == 0);
    free(partial);
    card = zone_card_rect(mon, 1, monitor_dpi(hmon));
    WAIT_FOR(GetWindowRect(g_highlight_hwnd, &got) && EqualRect(&card, &got));
    puts("PASS the highlight follows the hovered zone");

    overlay_hide();
    CHECK(!overlay_is_visible());
    pump();
    overlay_show_zones(hmon, 0); // Back again while it fades out
    WAIT_FOR(g_overlay_fade.value >= 1.0);
    CHECK(IsWindowVisible(g_overlay_hwnd) && IsWindowVisible(g_highlight_hwnd));
    overlay_hide();
    WAIT_FOR(!IsWindowVisible(g_overlay_hwnd) && !IsWindowVisible(g_highlight_hwnd));
    puts("PASS the zone overlay fades in and out and survives interruption");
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

// After a monitor was turned on, a status bar takes a second to reserve its space again.
// Nothing here refreshes the work area that zones_init() remembers.
static void wait_for_steady_screen(void) {
    HMONITOR    hmon  = MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO last  = { .cbSize = sizeof(last) };
    GetMonitorInfoW(hmon, &last);
    ULONGLONG   since = GetTickCount64(), end = since + 15000;
    while (GetTickCount64() - since < 1500 && GetTickCount64() < end) {
        Sleep(50);
        MONITORINFO now = { .cbSize = sizeof(now) };
        hmon = MonitorFromPoint((POINT){}, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(hmon, &now);
        if (!EqualRect(&now.rcWork, &last.rcWork)) {
            last  = now;
            since = GetTickCount64();
        }
    }
}

int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wait_for_steady_screen();

    test_focus_follows_mouse_setting();
    test_painting();
    test_text_mask();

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
    WAIT_FOR(border_painted());
    SetWindowPos(managed, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    WAIT_FOR(border_directly_above(managed, nullptr) && border_painted());
    SetWindowPos(managed, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    WAIT_FOR(border_directly_above(managed, nullptr) && border_painted());
    puts("PASS focused managed window shows the border, also when it is always on top");

    // Any unrelated window event calls overlay_update_selection_border()
    // Focused but not raised, as with focus_follows_mouse: windows covering it cover the border too
    SetWindowPos(excluded, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(GetForegroundWindow() == managed);
    WAIT_FOR(border_directly_above(managed, excluded));
    SetWindowPos(managed, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    WAIT_FOR(border_directly_above(managed, nullptr) && is_above(managed, excluded));
    puts("PASS border stays directly above the focused window, below windows covering it");

    focus(excluded);
    WAIT_FOR(!border_visible());
    overlay_update_selection_border();
    CHECK(!border_visible());
    PostMessageW(g_border_hwnds[0], WM_DWMCOLORIZATIONCOLORCHANGED, 0, 0);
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
    overlay_update_selection_border();
    test_border_glide(hmon, managed, other);
    test_zone_overlay(hmon);
    test_autohide(&cfg, hmon, managed, other, excluded);
    test_stack_indicator_fade(hmon, managed);
    HWND third = create_window(MANAGED_CLASS);
    zones_add_window(hmon, 0, third);
    test_tabs(&cfg, hmon, third);
    test_stack_picker(hmon);
    DestroyWindow(third);
    zones_on_window_destroyed(third);
    test_window_motion(&cfg, hmon, zones_get_monitor(hmon)->zones[1].windows[zones_get_monitor(hmon)->zones[1].active_idx]);

    DestroyWindow(excluded);
    DestroyWindow(other);
    DestroyWindow(managed);
    overlay_shutdown();
    zones_shutdown();
    puts("PASS all selection border tests");
    return 0;
}
