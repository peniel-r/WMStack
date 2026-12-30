// Compile: zig cc -std=c23 tests/virtual_desktops.c -o virtual_desktops.exe
//          -luser32 -ldwmapi -ladvapi32
// Only the desktops API is controlled; zones and all window operations are real.
#include "../src/zones.h"
static BOOL observe_focus(HWND hwnd);
#define SetForegroundWindow observe_focus
#include "../src/zones.c"
#undef SetForegroundWindow
#include "../src/desktops.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL line %d: %s (Win32 %lu)\n", __LINE__, #expr, GetLastError()); \
        exit(1); \
    } \
} while (0)

static const GUID DESKTOP_A = {0x11111111, 0x1111, 0x1111, {1, 1, 1, 1, 1, 1, 1, 1}};
static const GUID DESKTOP_B = {0x22222222, 0x2222, 0x2222, {2, 2, 2, 2, 2, 2, 2, 2}};
static const GUID DESKTOP_C = {0x33333333, 0x3333, 0x3333, {3, 3, 3, 3, 3, 3, 3, 3}};
static const wchar_t WINDOW_CLASS[] = L"WMStack virtual desktop regression";

static WMStackConfig test_config = {};
static GUID current_desktop;
static bool current_known;
static bool initialized;
static bool observe_operations;
static size_t internal_moves;
static size_t desktop_queries;

// Stable storage also lets the real window procedure observe operation attempts.
typedef struct {
    HWND hwnd;
    GUID owner;
    bool owner_known;
    bool current_query_ok;
    bool pinned;
    bool hidden_not_current;
    bool hidden_id_unavailable;
    size_t wrong_show_hide;
    size_t wrong_place;
    size_t wrong_focus;
} TestWindow;

static TestWindow windows[16];
static size_t window_count;
static wchar_t temp_appdata[MAX_PATH];
static wchar_t *saved_appdata;
static bool appdata_changed;
static HWND previous_foreground;
static DWORD foreground_thread;
static bool input_attached;

const WMStackConfig *config_get(void) {
    return &test_config;
}

static bool same_id(const GUID *a, const GUID *b) {
    return memcmp(a, b, sizeof(*a)) == 0;
}

static TestWindow *lookup(HWND hwnd) {
    for (size_t i = 0; i < window_count; i++) {
        if (windows[i].hwnd == hwnd) {
            return &windows[i];
        }
    }
    return nullptr;
}

// Windows lets a process change the focus if it shares its input with the thread that has it. An empty
// workspace gives the focus to the desktop, so that thread changes.
static void share_input_with_foreground(void) {
    HWND  fg     = GetForegroundWindow();
    DWORD thread = fg != nullptr ? GetWindowThreadProcessId(fg, nullptr) : 0;
    if (thread == 0 || thread == foreground_thread || thread == GetCurrentThreadId()) {
        return;
    }
    if (input_attached) {
        AttachThreadInput(GetCurrentThreadId(), foreground_thread, FALSE);
    }
    foreground_thread = thread;
    input_attached    = AttachThreadInput(GetCurrentThreadId(), foreground_thread, TRUE) != 0;
}

// Observe WMStack's activation call, not Windows' automatic fallback focus when a
// real foreground HWND is hidden. Fake desktop identities cannot affect that fallback.
static BOOL observe_focus(HWND hwnd) {
    TestWindow *window = lookup(hwnd);
    if (observe_operations && window != nullptr &&
        (!current_known || !window->owner_known || !window->current_query_ok ||
         !same_id(&window->owner, &current_desktop))) {
        window->wrong_focus++;
    }
    share_input_with_foreground();
    return SetForegroundWindow(hwnd);
}

bool desktops_init(void) {
    return true;
}

void desktops_shutdown(void) {}

bool desktops_get_current_id(GUID *out) {
    desktop_queries++;
    if (!current_known) {
        return false;
    }
    *out = current_desktop;
    return true;
}

bool desktops_get_window_id(HWND hwnd, GUID *out) {
    desktop_queries++;
    TestWindow *window = lookup(hwnd);
    if (window == nullptr || !window->owner_known || !IsWindow(hwnd) ||
        (window->hidden_id_unavailable && !IsWindowVisible(hwnd))) {
        return false;
    }
    *out = window->owner;
    return true;
}

bool desktops_is_window_current(HWND hwnd) {
    desktop_queries++;
    TestWindow *window = lookup(hwnd);
    return current_known && window != nullptr && IsWindow(hwnd) &&
           window->current_query_ok &&
           !(window->hidden_not_current && !IsWindowVisible(hwnd)) &&
           (window->pinned || same_id(&window->owner, &current_desktop));
}

bool desktops_move_internal_window(HWND hwnd, const GUID *id) {
    (void)hwnd;
    (void)id;
    internal_moves++;
    return false; // zones must never transfer a managed window through this API.
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    TestWindow *window = (TestWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        window = (TestWindow *)((CREATESTRUCTW *)lparam)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)window);
    }
    if (observe_operations && window != nullptr &&
        (!current_known || !window->owner_known || !window->current_query_ok ||
         !same_id(&window->owner, &current_desktop))) {
        if (message == WM_SHOWWINDOW) {
            window->wrong_show_hide++;
        } else if (message == WM_WINDOWPOSCHANGING) {
            const WINDOWPOS *pos = (const WINDOWPOS *)lparam;
            if ((pos->flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) != 0) {
                window->wrong_show_hide++;
            }
            if ((pos->flags & SWP_NOMOVE) == 0 || (pos->flags & SWP_NOSIZE) == 0) {
                window->wrong_place++;
            }
        }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void expect_no_wrong_operations(void) {
    for (size_t i = 0; i < window_count; i++) {
        CHECK(windows[i].wrong_show_hide == 0);
        CHECK(windows[i].wrong_place == 0);
        CHECK(windows[i].wrong_focus == 0);
    }
    CHECK(internal_moves == 0);
}

static void end_case(void) {
    observe_operations = false; // shutdown intentionally restores every desktop.
    if (initialized) {
        zones_shutdown();
        initialized = false;
    }
    for (size_t i = 0; i < window_count; i++) {
        if (IsWindow(windows[i].hwnd)) {
            DestroyWindow(windows[i].hwnd);
        }
    }
    window_count = 0;
}

static void cleanup(void) {
    end_case();
    if (previous_foreground != nullptr && IsWindow(previous_foreground)) {
        SetForegroundWindow(previous_foreground);
    }
    if (input_attached) {
        AttachThreadInput(GetCurrentThreadId(), foreground_thread, FALSE);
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
    CHECK(GetTempFileNameW(temp, L"wvd", 0, temp_appdata) != 0);
    CHECK(DeleteFileW(temp_appdata));
    CHECK(CreateDirectoryW(temp_appdata, nullptr));
    CHECK(wcslen(temp_appdata) + wcslen(L"\\wmstack\\hidden-windows.bin.tmp") < MAX_PATH);
    CHECK(SetEnvironmentVariableW(L"APPDATA", temp_appdata));
    appdata_changed = true;
}

static HMONITOR begin_case(void) {
    end_case();
    memset(windows, 0, sizeof(windows));
    memset(&test_config, 0, sizeof(test_config));
    strcpy(test_config.default_layout, "split_50_50");
    test_config.virtual_desktops = true;
    current_desktop = DESKTOP_A;
    current_known = true;
    internal_moves = 0;
    zones_init();
    initialized = true;
    HMONITOR hmon = MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY);
    CHECK(hmon != nullptr);
    CHECK(zones_get_monitor(hmon) != nullptr);
    observe_operations = true;
    return hmon;
}

static TestWindow *create_window(const GUID *owner) {
    CHECK(window_count < sizeof(windows) / sizeof(windows[0]));
    TestWindow *window = &windows[window_count++];
    window->owner = *owner;
    window->owner_known = true;
    window->current_query_ok = true;
    bool observing = observe_operations;
    observe_operations = false;
    window->hwnd = CreateWindowExW(0, WINDOW_CLASS, L"WMStack desktop API regression",
        WS_OVERLAPPEDWINDOW, 40, 40, 360, 240, nullptr, nullptr, GetModuleHandleW(nullptr), window);
    CHECK(window->hwnd != nullptr);
    ShowWindow(window->hwnd, SW_SHOWNOACTIVATE);
    observe_operations = observing;
    return window;
}

static void switch_to(const GUID *desktop) {
    current_desktop = *desktop;
    CHECK(zones_sync_virtual_desktop());
}

static void expect_member(TestWindow *window, HMONITOR hmon, size_t zone, size_t index) {
    HMONITOR actual_monitor = nullptr;
    size_t actual_zone = 0, actual_index = 0;
    CHECK(zones_find_window(window->hwnd, &actual_monitor, &actual_zone, &actual_index));
    CHECK(actual_monitor == hmon && actual_zone == zone && actual_index == index);
}

static void expect_selection(HMONITOR hmon, size_t zone) {
    HMONITOR actual_monitor = nullptr;
    size_t actual_zone = 0;
    CHECK(zones_get_selected_zone(&actual_monitor, &actual_zone, nullptr));
    CHECK(actual_monitor == hmon && actual_zone == zone);
}

static RECT window_rect(TestWindow *window) {
    RECT rect = {};
    CHECK(GetWindowRect(window->hwnd, &rect));
    return rect;
}

static void expect_rect(TestWindow *window, RECT expected) {
    RECT actual = window_rect(window);
    CHECK(EqualRect(&actual, &expected));
}

static void native_place(TestWindow *window, int x, int y) {
    bool observing = observe_operations;
    observe_operations = false;
    CHECK(SetWindowPos(window->hwnd, nullptr, x, y, 420, 280,
        SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW));
    observe_operations = observing;
}

static void focus_window(TestWindow *window) {
    bool observing = observe_operations;
    observe_operations = false;
    share_input_with_foreground();
    CHECK(SetForegroundWindow(window->hwnd));
    CHECK(GetForegroundWindow() == window->hwnd);
    observe_operations = observing;
}

static void set_cloak(TestWindow *window, BOOL cloak) {
    CHECK(SUCCEEDED(DwmSetWindowAttribute(window->hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak))));
    CHECK(SUCCEEDED(DwmFlush()));
    DWORD actual = 0;
    CHECK(SUCCEEDED(DwmGetWindowAttribute(window->hwnd, DWMWA_CLOAKED, &actual, sizeof(actual))));
    CHECK((actual != 0) == (cloak != FALSE));
    CHECK(IsWindow(window->hwnd));
}

static void test_isolation_and_cloak(void) {
    HMONITOR hmon = begin_case();
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    TestWindow *a0 = create_window(&DESKTOP_A);
    TestWindow *a1 = create_window(&DESKTOP_A);
    TestWindow *a2 = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, a0->hwnd);
    zones_add_window(hmon, 0, a1->hwnd);
    zones_add_window(hmon, 3, a2->hwnd);
    zones_cycle_stack(hmon, 0, 1);
    expect_member(a0, hmon, 0, 0);
    expect_member(a1, hmon, 0, 1);
    CHECK(zones_get_monitor(hmon)->zones[0].active_idx == 0);
    CHECK(IsWindowVisible(a0->hwnd) && !IsWindowVisible(a1->hwnd));
    zones_set_selected_zone(hmon, 3);
    RECT a0_rect = window_rect(a0), a1_rect = window_rect(a1), a2_rect = window_rect(a2);
    set_cloak(a0, TRUE);
    set_cloak(a1, TRUE);
    set_cloak(a2, TRUE);

    switch_to(&DESKTOP_B);
    CHECK(!zones_find_window(a0->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_get_selected_zone(nullptr, nullptr, nullptr));
    zones_set_layout(hmon, LAYOUT_COLUMNS_3);
    TestWindow *b0 = create_window(&DESKTOP_B);
    TestWindow *b1 = create_window(&DESKTOP_B);
    zones_add_window(hmon, 1, b0->hwnd);
    zones_add_window(hmon, 1, b1->hwnd);
    zones_set_selected_zone(hmon, 2);
    CHECK(zones_get_monitor(hmon)->zones[1].active_idx == 1);
    RECT b0_rect = window_rect(b0), b1_rect = window_rect(b1);
    CHECK(!IsWindowVisible(b0->hwnd) && IsWindowVisible(b1->hwnd));
    expect_rect(a0, a0_rect);
    expect_rect(a1, a1_rect);
    expect_rect(a2, a2_rect);

    switch_to(&DESKTOP_A); // Still cloaked: valid HWNDs must not be pruned.
    CHECK(zones_get_layout(hmon) == LAYOUT_GRID_2X2);
    expect_member(a0, hmon, 0, 0);
    expect_member(a1, hmon, 0, 1);
    expect_member(a2, hmon, 3, 0);
    CHECK(zones_get_monitor(hmon)->zones[0].active_idx == 0);
    expect_selection(hmon, 3);
    CHECK(zones_get_selected_window() == a2->hwnd);
    set_cloak(a0, FALSE);
    set_cloak(a1, FALSE);
    set_cloak(a2, FALSE);
    zones_cycle_stack(hmon, 0, 1);
    CHECK(!IsWindowVisible(a0->hwnd) && IsWindowVisible(a1->hwnd));
    CHECK(zones_get_selected_window() == a1->hwnd);
    expect_rect(b0, b0_rect);
    expect_rect(b1, b1_rect);
    CHECK(!IsWindowVisible(b0->hwnd) && IsWindowVisible(b1->hwnd));

    switch_to(&DESKTOP_B);
    CHECK(zones_get_layout(hmon) == LAYOUT_COLUMNS_3);
    expect_member(b0, hmon, 1, 0);
    expect_member(b1, hmon, 1, 1);
    CHECK(zones_get_monitor(hmon)->zones[1].active_idx == 1);
    expect_selection(hmon, 2);
    expect_no_wrong_operations();
    puts("PASS A->B->A layouts, stacks, active indexes, selection and cloaked HWND retention");
}

static void test_wrong_desktop_operations(void) {
    HMONITOR hmon = begin_case();
    TestWindow *a0 = create_window(&DESKTOP_A);
    TestWindow *a1 = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, a0->hwnd);
    zones_add_window(hmon, 0, a1->hwnd);
    RECT a0_rect = window_rect(a0), a1_rect = window_rect(a1);
    switch_to(&DESKTOP_B);
    TestWindow *sentinel = create_window(&DESKTOP_B);
    CHECK(SetForegroundWindow(sentinel->hwnd));
    CHECK(GetForegroundWindow() == sentinel->hwnd);
    zones_add_window(hmon, 0, a0->hwnd);
    CHECK(!zones_snap_window(a1->hwnd, hmon, (Zone){0, 0, 1, 1, 0}));
    zones_move_window_direction(a1->hwnd, 1, 0);
    zones_on_window_foreground(a0->hwnd);
    zones_cycle_active_stack(a0->hwnd, 1);
    zones_cycle_stack(hmon, 0, 1);
    zones_select_direction(1, 0);
    zones_set_layout(hmon, LAYOUT_UNIWINDOW);
    zones_arrange_existing_windows(hmon);
    zones_refresh_monitors();
    zones_apply_config(&test_config, false);
    CHECK(!zones_is_manageable_window(a0->hwnd));
    CHECK(!zones_find_window(a1->hwnd, nullptr, nullptr, nullptr));
    CHECK(GetForegroundWindow() == sentinel->hwnd);
    expect_rect(a0, a0_rect);
    expect_rect(a1, a1_rect);
    CHECK(!IsWindowVisible(a0->hwnd) && IsWindowVisible(a1->hwnd));
    expect_no_wrong_operations();
    puts("PASS wrong-desktop add, snap, move, cycle, focus, layout, arrange and refresh are inert");
}

static void test_native_transfer(bool auto_arrange) {
    HMONITOR hmon = begin_case();
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    TestWindow *moved = create_window(&DESKTOP_A);
    zones_add_window(hmon, 3, moved->hwnd);
    switch_to(&DESKTOP_B);
    zones_set_layout(hmon, LAYOUT_UNIWINDOW);
    switch_to(&DESKTOP_A);
    test_config.auto_arrange = auto_arrange;
    moved->owner = DESKTOP_B; // Task View changes ownership, not WMStack.
    native_place(moved, 90, 120);
    RECT native_rect = window_rect(moved);
    CHECK(zones_on_window_desktop_changed(moved->hwnd));
    CHECK(!zones_find_window(moved->hwnd, nullptr, nullptr, nullptr));
    expect_rect(moved, native_rect);
    switch_to(&DESKTOP_B);
    CHECK(zones_get_layout(hmon) == LAYOUT_UNIWINDOW);
    if (auto_arrange) {
        expect_member(moved, hmon, 0, 0);
        CHECK(SUCCEEDED(DwmFlush()));
        RECT frame = {};
        CHECK(SUCCEEDED(DwmGetWindowAttribute(moved->hwnd, DWMWA_EXTENDED_FRAME_BOUNDS,
                                            &frame, sizeof(frame))));
        const MonitorZones *mon = zones_get_monitor(hmon);
        RECT target = zones_compute_pixel_rect(mon->work_area, mon->zones[0].rect);
        CHECK(labs(frame.left - target.left) <= 2 && labs(frame.top - target.top) <= 2);
        CHECK(labs(frame.right - target.right) <= 2 && labs(frame.bottom - target.bottom) <= 2);
    } else {
        CHECK(!zones_find_window(moved->hwnd, nullptr, nullptr, nullptr));
        expect_rect(moved, native_rect);
    }
    RECT destination_rect = window_rect(moved);
    switch_to(&DESKTOP_A);
    CHECK(zones_get_layout(hmon) == LAYOUT_GRID_2X2);
    CHECK(zones_get_monitor(hmon)->zones[3].count == 0);
    zones_cycle_stack(hmon, 3, 1);
    CHECK(!zones_find_window(moved->hwnd, nullptr, nullptr, nullptr));
    expect_rect(moved, destination_rect);
    CHECK(same_id(&moved->owner, &DESKTOP_B));
    expect_no_wrong_operations();
    puts(auto_arrange ? "PASS native transfer uses destination layout without moving back" :
                        "PASS native transfer stays floating without moving back");
}

static void test_deleted_desktop_rehoming(void) {
    HMONITOR hmon = begin_case();
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    TestWindow *hidden = create_window(&DESKTOP_A);
    TestWindow *active = create_window(&DESKTOP_A);
    zones_add_window(hmon, 3, hidden->hwnd);
    zones_add_window(hmon, 3, active->hwnd);
    switch_to(&DESKTOP_B);
    zones_set_layout(hmon, LAYOUT_COLUMNS_3);
    TestWindow *resident = create_window(&DESKTOP_B);
    zones_add_window(hmon, 2, resident->hwnd);
    hidden->owner = DESKTOP_B; // Windows rehomes every window when A is deleted.
    active->owner = DESKTOP_B;
    native_place(hidden, 100, 130);
    native_place(active, 160, 170);
    RECT hidden_rect = window_rect(hidden), active_rect = window_rect(active);
    CHECK(zones_on_window_desktop_changed(hidden->hwnd));
    zones_on_window_desktop_changed(active->hwnd); // First reconciliation may detach both.
    CHECK(!zones_find_window(hidden->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_find_window(active->hwnd, nullptr, nullptr, nullptr));
    expect_member(resident, hmon, 2, 0);
    CHECK(zones_get_layout(hmon) == LAYOUT_COLUMNS_3);
    expect_rect(hidden, hidden_rect);
    expect_rect(active, active_rect);
    switch_to(&DESKTOP_C); // A no longer exists; subsequent valid switches must stay safe.
    switch_to(&DESKTOP_B);
    CHECK(!zones_find_window(hidden->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_find_window(active->hwnd, nullptr, nullptr, nullptr));
    expect_member(resident, hmon, 2, 0);
    expect_rect(hidden, hidden_rect);
    expect_rect(active, active_rect);
    expect_no_wrong_operations();
    puts("PASS desktop deletion rehomes hidden/active windows without importing the old layout");
}

static void test_unknown_desktop(void) {
    HMONITOR hmon = begin_case();
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    TestWindow *a0 = create_window(&DESKTOP_A);
    TestWindow *a1 = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, a0->hwnd);
    zones_add_window(hmon, 0, a1->hwnd);
    zones_set_selected_zone(hmon, 3);
    RECT a0_rect = window_rect(a0), a1_rect = window_rect(a1);
    HWND foreground = GetForegroundWindow();
    current_known = false;
    zones_sync_virtual_desktop();
    CHECK(zones_get_monitor(hmon) == nullptr);
    CHECK(!zones_get_selected_zone(nullptr, nullptr, nullptr));
    CHECK(zones_get_selected_window() == nullptr);
    CHECK(!zones_find_window(a1->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_is_manageable_window(a1->hwnd));
    zones_add_window(hmon, 1, a1->hwnd);
    CHECK(!zones_snap_window(a0->hwnd, hmon, (Zone){0, 0, 1, 1, 0}));
    zones_move_window_direction(a1->hwnd, 1, 0);
    zones_cycle_stack(hmon, 0, 1);
    zones_cycle_active_stack(a1->hwnd, 1);
    zones_select_direction(1, 0);
    zones_on_window_foreground(a0->hwnd);
    zones_on_window_desktop_changed(a1->hwnd);
    zones_set_layout(hmon, LAYOUT_UNIWINDOW);
    zones_arrange_existing_windows(hmon);
    zones_refresh_monitors();
    zones_apply_config(&test_config, false);
    CHECK(GetForegroundWindow() == foreground);
    expect_rect(a0, a0_rect);
    expect_rect(a1, a1_rect);
    CHECK(!IsWindowVisible(a0->hwnd) && IsWindowVisible(a1->hwnd));
    current_known = true;
    zones_sync_virtual_desktop();
    CHECK(zones_get_layout(hmon) == LAYOUT_GRID_2X2);
    expect_member(a0, hmon, 0, 0);
    expect_member(a1, hmon, 0, 1);
    CHECK(zones_get_monitor(hmon)->zones[0].active_idx == 1);
    expect_selection(hmon, 3);
    expect_no_wrong_operations();
    puts("PASS unknown current desktop fails closed and preserves snapshots for recovery");
}

static void test_same_foreground_empty_and_query_failures(void) {
    HMONITOR hmon = begin_case();
    TestWindow *pinned = create_window(&DESKTOP_C);
    pinned->pinned = true;
    TestWindow *a = create_window(&DESKTOP_A);
    zones_add_window(hmon, 1, a->hwnd);
    focus_window(pinned);
    zones_add_window(hmon, 0, pinned->hwnd);
    CHECK(!zones_find_window(pinned->hwnd, nullptr, nullptr, nullptr));
    switch_to(&DESKTOP_B);
    CHECK(GetForegroundWindow() == pinned->hwnd);
    CHECK(!zones_find_window(a->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_get_selected_zone(nullptr, nullptr, nullptr));
    zones_set_layout(hmon, LAYOUT_COLUMNS_3);
    zones_select_direction(1, 0);
    CHECK(GetForegroundWindow() == pinned->hwnd);
    CHECK(zones_get_selected_window() == nullptr);
    CHECK(!zones_sync_virtual_desktop()); // Same desktop and same foreground are not a switch.

    TestWindow *unknown_owner = create_window(&DESKTOP_B);
    unknown_owner->owner_known = false;
    TestWindow *failed_current = create_window(&DESKTOP_B);
    failed_current->current_query_ok = false;
    zones_add_window(hmon, 0, unknown_owner->hwnd);
    zones_add_window(hmon, 0, failed_current->hwnd);
    CHECK(!zones_snap_window(unknown_owner->hwnd, hmon, (Zone){0, 0, 1, 1, 0}));
    CHECK(!zones_snap_window(failed_current->hwnd, hmon, (Zone){0, 0, 1, 1, 0}));
    CHECK(!zones_find_window(unknown_owner->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_find_window(failed_current->hwnd, nullptr, nullptr, nullptr));
    switch_to(&DESKTOP_A);
    CHECK(GetForegroundWindow() == pinned->hwnd);
    expect_member(a, hmon, 1, 0);
    expect_selection(hmon, 1);
    expect_no_wrong_operations();
    puts("PASS same pinned foreground, empty desktop, owner failure and current-window query failure");
}

static void test_disabled_mode_and_live_toggles(void) {
    HMONITOR hmon = begin_case();
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    TestWindow *a_hidden = create_window(&DESKTOP_A);
    TestWindow *a_active = create_window(&DESKTOP_A);
    zones_add_window(hmon, 3, a_hidden->hwnd);
    zones_add_window(hmon, 3, a_active->hwnd);
    switch_to(&DESKTOP_B);
    TestWindow *b_hidden = create_window(&DESKTOP_B);
    TestWindow *b_active = create_window(&DESKTOP_B);
    zones_add_window(hmon, 0, b_hidden->hwnd);
    zones_add_window(hmon, 0, b_active->hwnd);
    HWND foreground = GetForegroundWindow();
    CHECK(!IsWindowVisible(a_hidden->hwnd) && !IsWindowVisible(b_hidden->hwnd));
    expect_no_wrong_operations();

    observe_operations = false; // Shared mode deliberately has no ownership isolation.
    test_config.virtual_desktops = false;
    zones_apply_config(&test_config, false);
    CHECK(IsWindowVisible(a_hidden->hwnd) && IsWindowVisible(a_active->hwnd));
    CHECK(IsWindowVisible(b_hidden->hwnd) && IsWindowVisible(b_active->hwnd));
    CHECK(GetForegroundWindow() == foreground);
    CHECK(zones_get_layout(hmon) == LAYOUT_SPLIT_50_50);
    CHECK(!zones_find_window(a_active->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_find_window(b_active->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_get_selected_zone(nullptr, nullptr, nullptr));

    size_t before_queries = desktop_queries;
    current_known = false;
    current_desktop = DESKTOP_A;
    zones_sync_virtual_desktop();
    zones_set_layout(hmon, LAYOUT_UNIWINDOW);
    zones_add_window(hmon, 0, a_hidden->hwnd);
    zones_add_window(hmon, 0, a_active->hwnd);
    CHECK(!IsWindowVisible(a_hidden->hwnd));
    current_desktop = DESKTOP_B;
    zones_sync_virtual_desktop();
    CHECK(zones_get_layout(hmon) == LAYOUT_UNIWINDOW);
    expect_member(a_hidden, hmon, 0, 0);
    expect_member(a_active, hmon, 0, 1);
    zones_cycle_stack(hmon, 0, 1);
    CHECK(IsWindowVisible(a_hidden->hwnd) && !IsWindowVisible(a_active->hwnd));
    zones_refresh_monitors();
    CHECK(desktop_queries == before_queries);

    foreground = GetForegroundWindow();
    test_config.virtual_desktops = true;
    zones_apply_config(&test_config, false); // Unknown identity must not restore unsafe management.
    CHECK(IsWindowVisible(a_hidden->hwnd) && IsWindowVisible(a_active->hwnd));
    CHECK(GetForegroundWindow() == foreground);
    CHECK(zones_get_monitor(hmon) == nullptr);
    CHECK(!zones_find_window(a_active->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_get_selected_zone(nullptr, nullptr, nullptr));
    observe_operations = true;
    current_known = true;
    zones_sync_virtual_desktop();
    CHECK(zones_get_layout(hmon) == LAYOUT_SPLIT_50_50);
    CHECK(!zones_find_window(b_active->hwnd, nullptr, nullptr, nullptr));
    switch_to(&DESKTOP_A);
    CHECK(zones_get_layout(hmon) == LAYOUT_SPLIT_50_50);
    CHECK(!zones_find_window(a_active->hwnd, nullptr, nullptr, nullptr));
    CHECK(!zones_get_selected_zone(nullptr, nullptr, nullptr));
    expect_no_wrong_operations();

    // Disabled at startup must also work without any desktop query succeeding.
    end_case();
    test_config.virtual_desktops = false;
    current_known = false;
    before_queries = desktop_queries;
    zones_init();
    initialized = true;
    CHECK(zones_get_monitor(hmon) != nullptr);
    CHECK(zones_get_layout(hmon) == LAYOUT_SPLIT_50_50);
    zones_refresh_monitors();
    zones_sync_virtual_desktop();
    CHECK(desktop_queries == before_queries);
    puts("PASS disabled startup/shared mode skips desktop queries; live toggles restore and reset state");
}

static void test_hidden_stack_cycling(void) {
    HMONITOR hmon = begin_case();
    TestWindow *first = create_window(&DESKTOP_A);
    TestWindow *second = create_window(&DESKTOP_A);
    first->hidden_not_current = second->hidden_not_current = true;
    first->hidden_id_unavailable = second->hidden_id_unavailable = true;
    zones_add_window(hmon, 0, first->hwnd);
    zones_add_window(hmon, 0, second->hwnd);
    CHECK(!IsWindowVisible(first->hwnd) && IsWindowVisible(second->hwnd));
    zones_cycle_stack(hmon, 0, 1);
    CHECK(IsWindowVisible(first->hwnd) && !IsWindowVisible(second->hwnd));
    CHECK(zones_get_selected_window() == first->hwnd);
    zones_cycle_stack(hmon, 0, -1);
    CHECK(!IsWindowVisible(first->hwnd) && IsWindowVisible(second->hwnd));
    CHECK(zones_get_selected_window() == second->hwnd);
    first->hidden_id_unavailable = false;
    first->owner = DESKTOP_B;
    zones_cycle_stack(hmon, 0, -1);
    CHECK(IsWindowVisible(second->hwnd) && !IsWindowVisible(first->hwnd));
    first->owner = DESKTOP_A;
    first->hidden_id_unavailable = true;
    zones_cycle_stack(hmon, 0, 1);
    CHECK(IsWindowVisible(first->hwnd) && !IsWindowVisible(second->hwnd));
    expect_no_wrong_operations();
    puts("PASS hidden-window desktop checks, forward/backward cycling and unavailable replacement safety");
}

static void test_shutdown_restores_all_snapshots(void) {
    HMONITOR hmon = begin_case();
    TestWindow *a_hidden = create_window(&DESKTOP_A);
    TestWindow *a_active = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, a_hidden->hwnd);
    zones_add_window(hmon, 0, a_active->hwnd);
    switch_to(&DESKTOP_B);
    TestWindow *b_hidden = create_window(&DESKTOP_B);
    TestWindow *b_active = create_window(&DESKTOP_B);
    zones_add_window(hmon, 1, b_hidden->hwnd);
    zones_add_window(hmon, 1, b_active->hwnd);
    CHECK(!IsWindowVisible(a_hidden->hwnd) && !IsWindowVisible(b_hidden->hwnd));
    HWND foreground = GetForegroundWindow();
    RECT a_rect = window_rect(a_hidden), b_rect = window_rect(b_hidden);
    expect_no_wrong_operations();
    observe_operations = false; // Explicit shutdown is the restore-all exception.
    zones_shutdown();
    initialized = false;
    CHECK(IsWindowVisible(a_hidden->hwnd) && IsWindowVisible(a_active->hwnd));
    CHECK(IsWindowVisible(b_hidden->hwnd) && IsWindowVisible(b_active->hwnd));
    CHECK(GetForegroundWindow() == foreground);
    expect_rect(a_hidden, a_rect);
    expect_rect(b_hidden, b_rect);
    wchar_t journal[MAX_PATH];
    CHECK(swprintf(journal, MAX_PATH, L"%ls\\wmstack\\hidden-windows.bin", temp_appdata) > 0);
    CHECK(GetFileAttributesW(journal) == INVALID_FILE_ATTRIBUTES);
    puts("PASS shutdown restores hidden windows from all snapshots without activation or placement");
}

static void quiet_show(TestWindow *window, int cmd) {
    bool observing = observe_operations;
    observe_operations = false; // The app or the user does this, not WMStack
    ShowWindow(window->hwnd, cmd);
    observe_operations = observing;
}

static void test_minimize_reveals_next(void) {
    HMONITOR hmon = begin_case();
    TestWindow *under = create_window(&DESKTOP_A);
    TestWindow *top   = create_window(&DESKTOP_A);
    TestWindow *other = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, under->hwnd);
    zones_add_window(hmon, 0, top->hwnd);
    zones_add_window(hmon, 1, other->hwnd);

    quiet_show(top, SW_MINIMIZE);
    CHECK(zones_process_minimized());
    CHECK(IsWindowVisible(under->hwnd) && IsIconic(top->hwnd));
    CHECK(!zones_find_window(top->hwnd, nullptr, nullptr, nullptr));

    quiet_show(top, SW_RESTORE);
    CHECK(zones_on_window_restored(top->hwnd)); // auto_tile_new is off; it still returns
    expect_member(top, hmon, 0, 1);
    CHECK(!IsWindowVisible(under->hwnd));

    // Show Desktop: everything minimizes, nothing hidden may pop up
    quiet_show(top, SW_MINIMIZE);
    quiet_show(other, SW_MINIMIZE);
    CHECK(!zones_process_minimized());
    CHECK(!zones_process_minimized());
    CHECK(!IsWindowVisible(under->hwnd));
    switch_to(&DESKTOP_B);
    switch_to(&DESKTOP_A);
    CHECK(IsIconic(top->hwnd) && IsIconic(other->hwnd));
    expect_member(top, hmon, 0, 1);
    puts("PASS minimizing reveals the next window, restoring returns it, Show Desktop stays minimized");
}

static void test_app_hides_window(void) {
    HMONITOR hmon = begin_case();
    TestWindow *under = create_window(&DESKTOP_A);
    TestWindow *top   = create_window(&DESKTOP_A);
    top->hidden_id_unavailable = true;
    zones_add_window(hmon, 0, under->hwnd);
    zones_add_window(hmon, 0, top->hwnd);
    CHECK(zones_tracks_window(under->hwnd));
    CHECK(!zones_on_window_hidden(under->hwnd)); // Hidden by WMStack itself
    CHECK(!zones_on_window_hidden(top->hwnd));   // Still visible

    quiet_show(top, SW_HIDE);
    CHECK(zones_on_window_hidden(top->hwnd));
    CHECK(!zones_tracks_window(top->hwnd) && IsWindowVisible(under->hwnd));
    switch_to(&DESKTOP_B);
    switch_to(&DESKTOP_A);
    restore_all_windows();
    CHECK(!IsWindowVisible(top->hwnd));

    quiet_show(top, SW_SHOWNOACTIVATE);
    CHECK(zones_on_window_shown(top->hwnd));
    expect_member(top, hmon, 0, 1);
    puts("PASS a window closed to the tray leaves its stack, stays closed and returns to its zone");
}

static void test_expanded_windows_survive_switch(void) {
    HMONITOR hmon = begin_case();
    TestWindow *zoomed = create_window(&DESKTOP_A);
    TestWindow *full   = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, zoomed->hwnd);
    zones_add_window(hmon, 1, full->hwnd);
    const MonitorZones *mon = zones_get_monitor(hmon);
    CHECK(!zones_window_overrides_zone(zoomed->hwnd, mon, 0));
    quiet_show(zoomed, SW_MAXIMIZE);
    zones_toggle_fullscreen(full->hwnd);
    CHECK(zones_window_overrides_zone(zoomed->hwnd, mon, 0));
    CHECK(zones_window_overrides_zone(full->hwnd, mon, 1));
    RECT full_rect = window_rect(full);
    switch_to(&DESKTOP_B);
    switch_to(&DESKTOP_A);
    CHECK(IsZoomed(zoomed->hwnd));
    expect_rect(full, full_rect);

    zones_set_layout(hmon, LAYOUT_COLUMNS_3); // Asked for by the user: everything goes to its zone
    CHECK(!IsZoomed(zoomed->hwnd));
    CHECK(!zones_window_overrides_zone(full->hwnd, zones_get_monitor(hmon), 1));
    puts("PASS maximized and fullscreen windows survive a desktop switch but not a layout change");
}

static void test_display_changes(void) {
    HMONITOR hmon = begin_case();
    TestWindow *under = create_window(&DESKTOP_A);
    TestWindow *top   = create_window(&DESKTOP_A);
    zones_add_window(hmon, 1, under->hwnd);
    zones_add_window(hmon, 1, top->hwnd);
    RECT tiled = window_rect(top);

    // A stale cached work area stands in for a taskbar that moved
    MonitorZones *mon = zones_get_monitor(hmon);
    mon->work_area.bottom -= 100;
    native_place(top, 90, 120);
    zones_on_display_changed();
    expect_rect(top, tiled);

    // Unplug: the slot no longer matches any display
    size_t slot = (size_t)(mon - g_monitors), count = g_monitor_count;
    MonitorZones before = *mon;
    mon->handle = (HMONITOR)(uintptr_t)1;
    wcscpy(mon->monitor_id, L"gone");
    wcscpy(mon->device_name, L"gone");
    zones_on_display_changed();
    CHECK(!zones_tracks_window(top->hwnd));
    CHECK(IsWindowVisible(under->hwnd) && IsWindowVisible(top->hwnd));
    zones_on_display_changed(); // Repeated notifications must not lose the parked stacks

    // Plug back in
    CHECK(g_monitor_count == count + 1);
    g_monitor_count = count;
    wcscpy(g_monitors[slot].monitor_id, before.monitor_id);
    wcscpy(g_monitors[slot].device_name, before.device_name);
    zones_on_display_changed();
    expect_member(under, hmon, 1, 0);
    expect_member(top, hmon, 1, 1);
    CHECK(!IsWindowVisible(under->hwnd) && IsWindowVisible(top->hwnd));
    expect_rect(top, tiled);
    puts("PASS work area changes re-tile; a reconnected monitor gets its stacks back");
}

static void test_arrange_applies_rules(void) {
    HMONITOR hmon = begin_case();
    TestWindow *floating = create_window(&DESKTOP_A);
    TestWindow *ruled    = create_window(&DESKTOP_A);
    SetWindowTextW(floating->hwnd, L"rule-float");
    SetWindowTextW(ruled->hwnd, L"rule-zone");
    RECT float_rect = window_rect(floating), original = window_rect(ruled);
    test_config.rule_count = 2;
    wcscpy(test_config.rules[0].title, L"rule-float");
    test_config.rules[0].has_float = test_config.rules[0].float_window = true;
    wcscpy(test_config.rules[1].title, L"rule-zone");
    test_config.rules[1].zone = 2;
    test_config.auto_arrange  = true;
    zones_arrange_existing_windows(nullptr);
    CHECK(!zones_tracks_window(floating->hwnd));
    expect_rect(floating, float_rect);
    expect_member(ruled, hmon, 1, 0);
    zones_toggle_float(ruled->hwnd);
    expect_rect(ruled, original);
    puts("PASS arranging open windows applies rules and remembers their original size");
}

static void test_journal_keeps_owners_aligned(void) {
    begin_case();
    TestWindow *dead = create_window(&DESKTOP_A);
    TestWindow *live = create_window(&DESKTOP_A);
    stack_hide(dead->hwnd);
    stack_hide(live->hwnd);
    CHECK(g_hidden_count == 2);
    g_hidden_desktops[0] = DESKTOP_B;
    DestroyWindow(dead->hwnd);
    journal_save();
    CHECK(g_hidden_count == 1 && same_id(&g_hidden_desktops[0], &DESKTOP_A));
    puts("PASS journal compaction keeps desktop owners aligned");
}

static size_t visible_count(TestWindow *const list[], size_t count) {
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        n += IsWindowVisible(list[i]->hwnd) != 0;
    }
    return n;
}

static void test_workspaces(void) {
    HMONITOR hmon = begin_case();
    MonitorZones *mon = zones_get_monitor(hmon);
    TestWindow *under = create_window(&DESKTOP_A), *top = create_window(&DESKTOP_A), *side = create_window(&DESKTOP_A);
    TestWindow *loose = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, under->hwnd);
    zones_add_window(hmon, 0, top->hwnd);
    zones_add_window(hmon, 1, side->hwnd);
    zones_add_window(hmon, 1, loose->hwnd);
    zones_toggle_float(loose->hwnd);
    CHECK(MonitorFromWindow(loose->hwnd, MONITOR_DEFAULTTONEAREST) == hmon);
    TestWindow *all[] = { under, top, side, loose };
    RECT rects[4] = {};
    for (size_t i = 0; i < 4; i++) {
        rects[i] = window_rect(all[i]);
    }
    focus_window(side);
    zones_on_window_foreground(side->hwnd);

    CHECK(zones_show_workspace(hmon, 9) != nullptr && zones_show_workspace(hmon, SIZE_MAX) != nullptr);
    CHECK(zones_show_workspace(hmon, 0) == nullptr && visible_count(all, 4) == 3);
    CHECK(zones_neighbor_workspace(hmon, 1) == 0 && zones_neighbor_workspace(hmon, -1) == 0); // Nowhere to go
    CHECK(zones_show_workspace(hmon, 3) == nullptr);
    CHECK(mon->workspace == 3 && mon->last_workspace == 0 && visible_count(all, 4) == 0);
    CHECK(zones_workspace_in_use(mon, 0) && !zones_workspace_in_use(mon, 1));
    CHECK(zones_neighbor_workspace(hmon, 1) == 0 && zones_neighbor_workspace(hmon, -1) == 0);
    CHECK(zones_shows_empty_workspace(hmon) && zones_get_target_monitor(GetShellWindow()) == hmon);
    for (size_t i = 0; i < 4; i++) {
        CHECK(hidden_is_tracked(all[i]->hwnd) && !zones_find_window(all[i]->hwnd, nullptr, nullptr, nullptr));
    }
    CHECK(zones_tracks_window(under->hwnd) && zones_tracks_window(side->hwnd));

    zones_set_layout(hmon, LAYOUT_COLUMNS_3);
    TestWindow *other = create_window(&DESKTOP_A);
    zones_add_window(hmon, 2, other->hwnd);
    CHECK(zones_show_workspace(hmon, 0) == nullptr);
    CHECK(zones_get_layout(hmon) == LAYOUT_SPLIT_50_50 && !IsWindowVisible(other->hwnd));
    expect_member(under, hmon, 0, 0);
    expect_member(top, hmon, 0, 1);
    expect_member(side, hmon, 1, 0);
    CHECK(mon->zones[0].active_idx == 1 && !IsWindowVisible(under->hwnd) && visible_count(all, 4) == 3);
    for (size_t i = 0; i < 4; i++) {
        expect_rect(all[i], rects[i]);
    }
    CHECK(GetForegroundWindow() == side->hwnd && is_window_floating(loose->hwnd) && !zones_shows_empty_workspace(hmon));
    CHECK(zones_neighbor_workspace(hmon, 1) == 3 && zones_neighbor_workspace(hmon, -1) == 3);
    CHECK(zones_show_workspace(hmon, mon->last_workspace) == nullptr && zones_get_layout(hmon) == LAYOUT_COLUMNS_3);
    expect_member(other, hmon, 2, 0);
    CHECK(IsWindowVisible(other->hwnd) && visible_count(all, 4) == 0);

    // Each virtual desktop has its own
    switch_to(&DESKTOP_B);
    CHECK(mon->workspace == 0 && !zones_workspace_in_use(mon, 3));
    switch_to(&DESKTOP_A);
    CHECK(mon->workspace == 3 && IsWindowVisible(other->hwnd) && visible_count(all, 4) == 0);
    expect_no_wrong_operations();
    restore_all_windows();
    CHECK(visible_count(all, 4) == 4 && g_away_count == 0 && g_hidden_count == 0);
    puts("PASS each workspace keeps its windows, order, layout, places and focus");
}

static void test_workspace_sending(void) {
    HMONITOR hmon = begin_case();
    MonitorZones *mon = zones_get_monitor(hmon);
    TestWindow *a = create_window(&DESKTOP_A), *b = create_window(&DESKTOP_A), *c = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, a->hwnd);
    zones_add_window(hmon, 0, b->hwnd);
    zones_add_window(hmon, 1, c->hwnd);
    HWND dialog = CreateWindowExW(0, L"STATIC", L"dialog", WS_CAPTION | WS_POPUP | WS_VISIBLE, 90, 90, 200, 100,
                                  b->hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND menu   = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 90, 90, 20, 20,
                                  b->hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(dialog != nullptr && menu != nullptr);
    focus_window(b);
    zones_on_window_foreground(b->hwnd);

    CHECK(zones_send_to_workspace(b->hwnd, 9) != nullptr && zones_send_to_workspace(b->hwnd, 0) == nullptr);
    CHECK(zones_send_to_workspace(b->hwnd, 1) == nullptr && mon->workspace == 0);
    CHECK(!IsWindowVisible(b->hwnd) && !IsWindowVisible(dialog) && IsWindowVisible(a->hwnd));
    CHECK(GetForegroundWindow() == a->hwnd);
    CHECK(zones_send_to_workspace(c->hwnd, 1) == nullptr && !IsWindowVisible(c->hwnd)); // To the other zone
    CHECK(zones_minimize_window(b->hwnd) != nullptr && IsWindow(b->hwnd));

    CHECK(zones_show_workspace(hmon, 1) == nullptr);
    expect_member(b, hmon, 0, 0);
    expect_member(c, hmon, 1, 0);
    CHECK(IsWindowVisible(b->hwnd) && IsWindowVisible(dialog) && IsWindowVisible(c->hwnd) && !IsWindowVisible(a->hwnd));
    CHECK(GetForegroundWindow() == c->hwnd); // Sent last
    CHECK(zones_show_workspace(hmon, 0) == nullptr);
    CHECK(zones_send_to_workspace(b->hwnd, 2) == nullptr && !IsWindowVisible(b->hwnd)); // From a hidden one
    CHECK(zones_send_to_workspace(b->hwnd, 0) == nullptr);
    CHECK(IsWindowVisible(b->hwnd) && IsWindowVisible(dialog) && !zones_workspace_in_use(mon, 2));
    expect_member(b, hmon, 1, 0);
    zones_on_window_destroyed(c->hwnd);
    CHECK(!zones_workspace_in_use(mon, 1));
    expect_no_wrong_operations();
    puts("PASS sending takes dialogs along, does not follow, and works for hidden windows");
}

static void test_workspace_follows_apps(void) {
    HMONITOR hmon = begin_case();
    MonitorZones *mon = zones_get_monitor(hmon);
    TestWindow *under = create_window(&DESKTOP_A), *top = create_window(&DESKTOP_A), *here = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, under->hwnd);
    zones_add_window(hmon, 0, top->hwnd);
    CHECK(zones_show_workspace(hmon, 1) == nullptr);
    zones_add_window(hmon, 0, here->hwnd);
    focus_window(here);
    zones_on_window_foreground(here->hwnd);
    zones_on_window_foreground(top->hwnd); // Late news about a window that has just been hidden
    CHECK(mon->workspace == 1);

    quiet_show(top, SW_SHOWNOACTIVATE); // By its app, in the background
    CHECK(!zones_on_window_shown(top->hwnd) && mon->workspace == 1 && !IsWindowVisible(top->hwnd));
    quiet_show(under, SW_SHOWNOACTIVATE); // To the front, for example to open a link
    focus_window(under);
    zones_on_window_foreground(under->hwnd);
    CHECK(mon->workspace == 0 && mon->zones[0].active_idx == 0 && GetForegroundWindow() == under->hwnd);
    CHECK(IsWindowVisible(under->hwnd) && !IsWindowVisible(top->hwnd) && !IsWindowVisible(here->hwnd));
    CHECK(zones_activate_window(here->hwnd) && mon->workspace == 1 && GetForegroundWindow() == here->hwnd);

    HWND dialog = CreateWindowExW(0, L"STATIC", L"dialog", WS_CAPTION | WS_POPUP | WS_VISIBLE, 90, 90, 200, 100,
                                  under->hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(dialog != nullptr && SetForegroundWindow(dialog));
    zones_on_window_foreground(dialog);
    CHECK(mon->workspace == 0 && IsWindowVisible(dialog) && IsWindowVisible(under->hwnd));

    // Moved in Task View
    here->owner = DESKTOP_B;
    CHECK(zones_on_window_desktop_changed(here->hwnd) || find_away(here->hwnd) == nullptr);
    CHECK(!zones_workspace_in_use(mon, 1));
    puts("PASS a window that its app brings to the front shows its workspace");
}

static void test_workspaces_keep_stacks_behind(void) {
    HMONITOR hmon = begin_case();
    test_config.stack_behind = true;
    TestWindow *under = create_window(&DESKTOP_A), *top = create_window(&DESKTOP_A);
    zones_add_window(hmon, 0, under->hwnd);
    zones_add_window(hmon, 0, top->hwnd);
    CHECK(IsWindowVisible(under->hwnd) && IsWindowVisible(top->hwnd));
    CHECK(zones_show_workspace(hmon, 1) == nullptr);
    CHECK(!IsWindowVisible(under->hwnd) && !IsWindowVisible(top->hwnd));
    CHECK(zones_show_workspace(hmon, 0) == nullptr);
    CHECK(IsWindowVisible(under->hwnd) && IsWindowVisible(top->hwnd));
    expect_member(top, hmon, 0, 1);
    puts("PASS stacks kept behind the front window come back whole");
}

static void test_workspaces_remember_layouts(void) {
    HMONITOR hmon = begin_case();
    test_config.remember_layouts = true;
    zones_set_layout(hmon, LAYOUT_GRID_2X2);
    CHECK(zones_show_workspace(hmon, 4) == nullptr && zones_get_layout(hmon) == LAYOUT_SPLIT_50_50);
    zones_set_layout(hmon, LAYOUT_COLUMNS_3);
    end_case();
    g_saved_layouts_loaded = false; // From the file again
    LayoutId saved       = LAYOUT_SPLIT_50_50;
    zones_init();
    initialized = true;
    CHECK(lookup_saved_layout(zones_get_monitor(hmon), 0, &saved) && saved == LAYOUT_GRID_2X2);
    CHECK(lookup_saved_layout(zones_get_monitor(hmon), 4, &saved) && saved == LAYOUT_COLUMNS_3);
    CHECK(!lookup_saved_layout(zones_get_monitor(hmon), 5, &saved));
    wchar_t path[MAX_PATH] = {};
    swprintf(path, MAX_PATH, L"%ls\\wmstack\\state.toml", temp_appdata);
    CHECK(DeleteFileW(path));
    g_saved_layout_count = 0;
    puts("PASS the layout of each workspace is remembered");
}

static void test_workspaces_and_unplugging(void) {
    HMONITOR hmon = begin_case();
    TestWindow *away = create_window(&DESKTOP_A), *shown = create_window(&DESKTOP_A);
    zones_add_window(hmon, 1, away->hwnd);
    CHECK(zones_show_workspace(hmon, 1) == nullptr);
    zones_add_window(hmon, 0, shown->hwnd);
    MonitorZones *mon = zones_get_monitor(hmon);
    size_t slot = (size_t)(mon - g_monitors), count = g_monitor_count;
    MonitorZones before = *mon;
    mon->handle = (HMONITOR)(uintptr_t)1;
    wcscpy(mon->monitor_id, L"gone");
    wcscpy(mon->device_name, L"gone");
    zones_on_display_changed();
    CHECK(IsWindowVisible(away->hwnd) && IsWindowVisible(shown->hwnd));
    zones_on_display_changed();

    CHECK(g_monitor_count == count + 1);
    g_monitor_count = count;
    wcscpy(g_monitors[slot].monitor_id, before.monitor_id);
    wcscpy(g_monitors[slot].device_name, before.device_name);
    zones_on_display_changed();
    CHECK(g_monitors[slot].workspace == 1 && !IsWindowVisible(away->hwnd) && IsWindowVisible(shown->hwnd));
    expect_member(shown, hmon, 0, 0);
    CHECK(zones_show_workspace(hmon, 0) == nullptr);
    expect_member(away, hmon, 1, 0);
    CHECK(IsWindowVisible(away->hwnd) && !IsWindowVisible(shown->hwnd));
    puts("PASS an unplugged monitor shows all its workspaces, and gets them back");
}

int main(void) {    CHECK(atexit(cleanup) == 0);
    isolate_journal();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = GetModuleHandleW(nullptr),
                     .lpszClassName = WINDOW_CLASS};
    CHECK(RegisterClassW(&cls) != 0);
    previous_foreground = GetForegroundWindow();
    foreground_thread = previous_foreground != nullptr
        ? GetWindowThreadProcessId(previous_foreground, nullptr) : GetCurrentThreadId();
    if (foreground_thread != GetCurrentThreadId()) {
        CHECK(AttachThreadInput(GetCurrentThreadId(), foreground_thread, TRUE));
        input_attached = true;
    }
    test_isolation_and_cloak();
    test_wrong_desktop_operations();
    test_native_transfer(false);
    test_native_transfer(true);
    test_deleted_desktop_rehoming();
    test_unknown_desktop();
    test_same_foreground_empty_and_query_failures();
    test_disabled_mode_and_live_toggles();
    test_hidden_stack_cycling();
    test_shutdown_restores_all_snapshots();
    test_minimize_reveals_next();
    test_app_hides_window();
    test_expanded_windows_survive_switch();
    test_display_changes();
    test_arrange_applies_rules();
    test_journal_keeps_owners_aligned();
    test_workspaces();
    test_workspace_sending();
    test_workspace_follows_apps();
    test_workspaces_keep_stacks_behind();
    test_workspaces_remember_layouts();
    test_workspaces_and_unplugging();
    puts("PASS all virtual desktop API regressions");
    return 0;
}
