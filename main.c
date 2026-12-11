#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stddef.h>

constexpr size_t MAX_STACK  = 32;
constexpr size_t ZONE_COUNT = 2;

typedef struct {
    double x, y, w, h; // Normalized 0.0 to 1.0 coordinates
} Zone;

typedef struct {
    Zone   rect;
    HWND   windows[MAX_STACK];
    size_t count;
    size_t active_idx;
} ZoneStack;

static ZoneStack g_zones[ZONE_COUNT] = {
    { .rect = { 0.0, 0.0, 0.5, 1.0 } }, // Left zone
    { .rect = { 0.5, 0.0, 0.5, 1.0 } }  // Right zone
};

enum HotkeyId : int {
    HK_SNAP_LEFT  = 1,
    HK_SNAP_RIGHT = 2,
    HK_CYCLE_PREV = 3,
    HK_CYCLE_NEXT = 4,
    HK_QUIT       = 5
};

static bool snap_window_to_zone(HWND hwnd, Zone zone) {
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return false;
    }

    if (IsZoomed(hwnd) || IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }

    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { .cbSize = sizeof(MONITORINFO) };
    if (!GetMonitorInfoW(monitor, &mi)) {
        return false;
    }

    RECT work = mi.rcWork;
    LONG work_w = work.right - work.left;
    LONG work_h = work.bottom - work.top;

    LONG target_x = work.left + (LONG)(work_w * zone.x);
    LONG target_y = work.top  + (LONG)(work_h * zone.y);
    LONG target_w = (LONG)(work_w * zone.w);
    LONG target_h = (LONG)(work_h * zone.h);

    RECT win_rect = {};
    RECT frame_rect = {};
    if (GetWindowRect(hwnd, &win_rect) &&
        SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS,
                                        &frame_rect, sizeof(frame_rect)))) {
        LONG border_left   = frame_rect.left   - win_rect.left;
        LONG border_top    = frame_rect.top    - win_rect.top;
        LONG border_right  = win_rect.right    - frame_rect.right;
        LONG border_bottom = win_rect.bottom   - frame_rect.bottom;

        target_x -= border_left;
        target_y -= border_top;
        target_w += border_left + border_right;
        target_h += border_top  + border_bottom;
    }

    return SetWindowPos(
        hwnd, HWND_TOP,
        target_x, target_y, target_w, target_h,
        SWP_SHOWWINDOW
    ) != 0;
}

// Removes closed windows from a stack before we interact with it
static void prune_dead_windows(ZoneStack *z) {
    size_t write = 0;
    for (size_t i = 0; i < z->count; i++) {
        if (IsWindow(z->windows[i])) {
            z->windows[write++] = z->windows[i];
        } else if (i < z->active_idx && z->active_idx > 0) {
            z->active_idx--;
        }
    }
    z->count = write;
    if (z->count == 0) {
        z->active_idx = 0;
    } else if (z->active_idx >= z->count) {
        z->active_idx = z->count - 1;
    }
}

static void remove_window_from_all_zones(HWND hwnd) {
    for (size_t z_idx = 0; z_idx < ZONE_COUNT; z_idx++) {
        ZoneStack *z = &g_zones[z_idx];
        prune_dead_windows(z);

        for (size_t i = 0; i < z->count; i++) {
            if (z->windows[i] == hwnd) {
                bool was_active = (i == z->active_idx);
                for (size_t j = i; j + 1 < z->count; j++) {
                    z->windows[j] = z->windows[j + 1];
                }
                z->count--;

                if (z->count == 0) {
                    z->active_idx = 0;
                } else {
                    if (z->active_idx >= z->count) {
                        z->active_idx = z->count - 1;
                    }
                    // Reveal the next window in the old zone so it isn't left blank
                    if (was_active) {
                        ShowWindow(z->windows[z->active_idx], SW_SHOW);
                    }
                }
                return;
            }
        }
    }
}

static void add_window_to_zone(size_t zone_idx, HWND hwnd) {
    if (hwnd == nullptr || !IsWindow(hwnd) || zone_idx >= ZONE_COUNT) {
        return;
    }

    remove_window_from_all_zones(hwnd);

    ZoneStack *z = &g_zones[zone_idx];
    if (z->count >= MAX_STACK) {
        return;
    }

    // Hide the previously active window in this zone
    if (z->count > 0) {
        ShowWindow(z->windows[z->active_idx], SW_HIDE);
    }

    z->windows[z->count] = hwnd;
    z->active_idx = z->count;
    z->count++;

    snap_window_to_zone(hwnd, z->rect);
    SetForegroundWindow(hwnd);
}

static bool find_zone_of_window(HWND hwnd, size_t *out_zone_idx) {
    for (size_t z_idx = 0; z_idx < ZONE_COUNT; z_idx++) {
        ZoneStack *z = &g_zones[z_idx];
        prune_dead_windows(z);
        for (size_t i = 0; i < z->count; i++) {
            if (z->windows[i] == hwnd) {
                *out_zone_idx = z_idx;
                return true;
            }
        }
    }
    return false;
}

static void cycle_zone(size_t zone_idx, int delta) {
    ZoneStack *z = &g_zones[zone_idx];
    prune_dead_windows(z);

    if (z->count <= 1) {
        return;
    }

    // Hide current active window
    ShowWindow(z->windows[z->active_idx], SW_HIDE);

    // Advance index with wrap-around
    if (delta > 0) {
        z->active_idx = (z->active_idx + 1) % z->count;
    } else {
        z->active_idx = (z->active_idx == 0) ? (z->count - 1) : (z->active_idx - 1);
    }

    // Show and focus the new active window
    HWND next = z->windows[z->active_idx];
    ShowWindow(next, SW_SHOW);
    SetForegroundWindow(next);
}

// Crucial: unhide all tracked windows before exiting
static void restore_all_windows(void) {
    for (size_t z_idx = 0; z_idx < ZONE_COUNT; z_idx++) {
        ZoneStack *z = &g_zones[z_idx];
        for (size_t i = 0; i < z->count; i++) {
            if (IsWindow(z->windows[i])) {
                ShowWindow(z->windows[i], SW_SHOW);
            }
        }
    }
}

int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    RegisterHotKey(nullptr, HK_SNAP_LEFT,  MOD_WIN | MOD_ALT, VK_LEFT);
    RegisterHotKey(nullptr, HK_SNAP_RIGHT, MOD_WIN | MOD_ALT, VK_RIGHT);
    RegisterHotKey(nullptr, HK_CYCLE_PREV, MOD_WIN | MOD_ALT, VK_UP);
    RegisterHotKey(nullptr, HK_CYCLE_NEXT, MOD_WIN | MOD_ALT, VK_DOWN);
    RegisterHotKey(nullptr, HK_QUIT,       MOD_WIN | MOD_ALT, 'Q');

    puts("Running:");
    puts("  Win+Alt+Left/Right : Snap active window into Left/Right stack");
    puts("  Win+Alt+Up/Down    : Cycle stack in the active window's zone");
    puts("  Win+Alt+Q          : Restore all hidden windows and quit");

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY) {
            HWND active = GetForegroundWindow();
            size_t z_idx = 0;

            switch (msg.wParam) {
                case HK_SNAP_LEFT:
                    add_window_to_zone(0, active);
                    break;
                case HK_SNAP_RIGHT:
                    add_window_to_zone(1, active);
                    break;
                case HK_CYCLE_PREV:
                    if (find_zone_of_window(active, &z_idx)) {
                        cycle_zone(z_idx, -1);
                    }
                    break;
                case HK_CYCLE_NEXT:
                    if (find_zone_of_window(active, &z_idx)) {
                        cycle_zone(z_idx, 1);
                    }
                    break;
                case HK_QUIT:
                    PostQuitMessage(0);
                    break;
            }
        }
    }

    restore_all_windows();

    UnregisterHotKey(nullptr, HK_SNAP_LEFT);
    UnregisterHotKey(nullptr, HK_SNAP_RIGHT);
    UnregisterHotKey(nullptr, HK_CYCLE_PREV);
    UnregisterHotKey(nullptr, HK_CYCLE_NEXT);
    UnregisterHotKey(nullptr, HK_QUIT);
    return 0;
}
