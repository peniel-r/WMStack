#include "hooks.h"
#include "config.h"
#include "desktops.h"
#include "motion.h"
#include "overlay.h"
#include "zones.h"

#include <string.h>

constexpr UINT      DRAG_POLL_INTERVAL_MS    = 16;
constexpr int       STALE_RELEASE_TICK_LIMIT = 15; // ~240ms fallback if MOVESIZEEND is lost
constexpr ULONG_PTR WMSTACK_SYNTHETIC_TAG    = 0x574D5354u; // 'WMST'
constexpr size_t    MAX_PENDING_SHOW         = 32;
constexpr UINT      NEW_WINDOW_DELAY_MS      = 150;
constexpr UINT      PENDING_POLL_MS          = 30;
constexpr UINT      MINIMIZE_SETTLE_MS       = 150; // Tells one minimized window from Show Desktop

typedef struct {
    BOOL          arranging;
    BOOL          dock_moving;
    BOOL          snap_sizing;
    volatile LONG active;
} SavedSnapSettings;

static SavedSnapSettings g_saved_snap = {};

static HWINEVENTHOOK g_hook_destroy    = nullptr;
static HWINEVENTHOOK g_hook_movesize   = nullptr;
static HWINEVENTHOOK g_hook_foreground = nullptr;
static HWINEVENTHOOK g_hook_cloak      = nullptr;
static HWINEVENTHOOK g_hook_show       = nullptr; // Show and hide
static HWINEVENTHOOK g_hook_minimize   = nullptr;
static HHOOK         g_hook_keyboard   = nullptr;

typedef struct {
    HWND      hwnd;
    ULONGLONG due_tick;
} PendingShowWindow;

static PendingShowWindow g_pending_show[MAX_PENDING_SHOW] = {};
static size_t            g_pending_show_count             = 0;
static UINT_PTR          g_pending_timer_id               = 0;
static UINT_PTR          g_minimize_timer_id              = 0;

static bool g_override_win_snap = true;
static UINT g_drag_modifier_vk  = VK_SHIFT;
static bool g_swallowed_vk[256] = {};

static UINT_PTR g_drag_timer_id  = 0;
static HWND     g_drag_hwnd      = nullptr;
static bool     g_is_dragging    = false;
static bool     g_saw_mouse_down = false;
static int      g_released_ticks = 0;

void hooks_disable_windows_snap(void) {
    if (InterlockedCompareExchange(&g_saved_snap.active, 1, 0) != 0) {
        return;
    }

    g_saved_snap.arranging   = TRUE;
    g_saved_snap.dock_moving = TRUE;
    g_saved_snap.snap_sizing = TRUE;

    SystemParametersInfoW(SPI_GETWINARRANGING, 0, &g_saved_snap.arranging, 0);
    SystemParametersInfoW(SPI_GETDOCKMOVING,   0, &g_saved_snap.dock_moving, 0);
    SystemParametersInfoW(SPI_GETSNAPSIZING,   0, &g_saved_snap.snap_sizing, 0);

    // fWinIni = 0 modifies live kernel session state without writing permanent registry dirt
    SystemParametersInfoW(SPI_SETWINARRANGING, FALSE, nullptr, 0);
    SystemParametersInfoW(SPI_SETDOCKMOVING,   FALSE, nullptr, 0);
    SystemParametersInfoW(SPI_SETSNAPSIZING,   FALSE, nullptr, 0);

    // Non-blocking broadcast so Explorer hides the Windows 11 top drag Snap Bar
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWINARRANGING, 0);
}

void hooks_restore_windows_snap(void) {
    if (InterlockedCompareExchange(&g_saved_snap.active, 0, 1) != 1) {
        return;
    }

    SystemParametersInfoW(SPI_SETWINARRANGING, (UINT)g_saved_snap.arranging,   nullptr, 0);
    SystemParametersInfoW(SPI_SETDOCKMOVING,   (UINT)g_saved_snap.dock_moving, nullptr, 0);
    SystemParametersInfoW(SPI_SETSNAPSIZING,   (UINT)g_saved_snap.snap_sizing, nullptr, 0);

    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWINARRANGING, 0);
}

void hooks_set_override_windows_snap(bool enable) {
    g_override_win_snap = enable;
    if (enable) {
        hooks_disable_windows_snap();
    } else {
        hooks_restore_windows_snap();
    }
}

bool hooks_get_override_windows_snap(void) {
    return g_override_win_snap;
}

static struct {
    BOOL          tracking;
    DWORD         delay_ms;
    volatile LONG active;
} g_saved_tracking = {};

void hooks_restore_focus_follows_mouse(void) {
    if (InterlockedCompareExchange(&g_saved_tracking.active, 0, 1) != 1) {
        return;
    }
    // Unlike the snap settings, these take the value itself in pvParam
    SystemParametersInfoW(SPI_SETACTIVEWINDOWTRACKING, 0, (PVOID)(ULONG_PTR)g_saved_tracking.tracking, 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKTIMEOUT,  0, (PVOID)(ULONG_PTR)g_saved_tracking.delay_ms, 0);
}

bool hooks_set_focus_follows_mouse(bool enable, UINT delay_ms) {
    if (!enable) {
        hooks_restore_focus_follows_mouse();
        return true;
    }

    if (g_saved_tracking.active == 0) {
        if (!SystemParametersInfoW(SPI_GETACTIVEWINDOWTRACKING, 0, &g_saved_tracking.tracking, 0) ||
            !SystemParametersInfoW(SPI_GETACTIVEWNDTRKTIMEOUT,  0, &g_saved_tracking.delay_ms, 0)) {
            return false;
        }
        InterlockedExchange(&g_saved_tracking.active, 1);
    }

    // Native active window tracking, for this session only (fWinIni = 0). It never raises windows
    // on hover, so a tiled window does not bury a floating one; the resulting foreground event
    // selects the zone.
    return SystemParametersInfoW(SPI_SETACTIVEWNDTRKTIMEOUT,  0, (PVOID)(ULONG_PTR)delay_ms, 0) &&
           SystemParametersInfoW(SPI_SETACTIVEWINDOWTRACKING, 0, (PVOID)(ULONG_PTR)TRUE, 0);
}

void hooks_set_drag_modifier(UINT vk) {
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) {
        g_drag_modifier_vk = vk;
    } else {
        g_drag_modifier_vk = VK_SHIFT;
    }
}

static inline bool is_drag_modifier_held(void) {
    return (GetAsyncKeyState((int)g_drag_modifier_vk) & 0x8000) != 0;
}

static inline bool is_any_mouse_button_down(void) {
    return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ||
           (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
}

static void suppress_start_menu_trigger(void) {
    INPUT inputs[2] = {
        {
            .type = INPUT_KEYBOARD,
            .ki   = {
                .wVk         = 0xFF,
                .dwFlags     = 0,
                .dwExtraInfo = WMSTACK_SYNTHETIC_TAG,
            },
        },
        {
            .type = INPUT_KEYBOARD,
            .ki   = {
                .wVk         = 0xFF,
                .dwFlags     = KEYEVENTF_KEYUP,
                .dwExtraInfo = WMSTACK_SYNTHETIC_TAG,
            },
        },
    };
    SendInput(2, inputs, sizeof(INPUT));
}

static HotkeyAction match_configured_keybinding(DWORD vk, UINT active_mods) {
    const WMStackConfig *cfg = config_get();

    // Respect --keep-windows-snap for bare Win+Arrow chords
    if (!g_override_win_snap && active_mods == MOD_WIN &&
        (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN)) {
        return ACTION_NONE;
    }

    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        KeyChord kc = cfg->keybindings[i];
        if (kc.bound && kc.vk == (UINT)vk && kc.modifiers == active_mods) {
            return (HotkeyAction)i;
        }
    }
    return ACTION_NONE;
}

static LRESULT CALLBACK low_level_kbd_proc(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION && lparam != 0) {
        const KBDLLHOOKSTRUCT *kb = (const KBDLLHOOKSTRUCT *)lparam;
        if (kb->dwExtraInfo == WMSTACK_SYNTHETIC_TAG) {
            return CallNextHookEx(nullptr, code, wparam, lparam);
        }

        DWORD vk        = kb->vkCode;
        bool is_keydown = (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN);
        bool is_keyup   = (wparam == WM_KEYUP || wparam == WM_SYSKEYUP);

        if (is_keyup) {
            if (vk == VK_LWIN || vk == VK_RWIN) {
                bool other_win_down = (vk == VK_LWIN)
                    ? ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0)
                    : ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0);
                if (!other_win_down) {
                    memset(g_swallowed_vk, 0, sizeof(g_swallowed_vk));
                }
            } else if (vk < 256 && g_swallowed_vk[vk]) {
                g_swallowed_vk[vk] = false;
                return 1;
            }
        } else if (is_keydown && vk < 256) {
            UINT active_mods = 0;
            if ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
                (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0) {
                active_mods |= MOD_WIN;
            }
            if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0 ||
                (kb->flags & LLKHF_ALTDOWN) != 0) {
                active_mods |= MOD_ALT;
            }
            if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) {
                active_mods |= MOD_CONTROL;
            }
            if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
                active_mods |= MOD_SHIFT;
            }

            HotkeyAction action = match_configured_keybinding(vk, active_mods);
            if (action != ACTION_NONE) {
                if (!g_swallowed_vk[vk]) {
                    g_swallowed_vk[vk] = true;
                    if ((active_mods & MOD_WIN) != 0) {
                        suppress_start_menu_trigger();
                    }

                    HWND dst = overlay_get_hwnd();
                    if (dst != nullptr) {
                        PostMessageW(dst, WM_WMSTACK_HOTKEY, (WPARAM)action, 0);
                    }
                }
                return 1; // Swallow key before Explorer / Windows Snap sees it
            }
        }
    }

    return CallNextHookEx(nullptr, code, wparam, lparam);
}

void hooks_cancel_drag(void) {
    if (g_drag_timer_id != 0) {
        KillTimer(nullptr, g_drag_timer_id);
        g_drag_timer_id = 0;
    }

    overlay_hide();

    g_drag_hwnd      = nullptr;
    g_is_dragging    = false;
    g_saw_mouse_down = false;
    g_released_ticks = 0;
}

static void stop_pending_show_tracking(void) {
    if (g_pending_timer_id != 0) {
        KillTimer(nullptr, g_pending_timer_id);
        g_pending_timer_id = 0;
    }
    g_pending_show_count = 0;
}

static void remove_pending_show(HWND hwnd) {
    for (size_t i = 0; i < g_pending_show_count; i++) {
        if (g_pending_show[i].hwnd == hwnd) {
            g_pending_show[i] = g_pending_show[--g_pending_show_count];
            return;
        }
    }
}

bool hooks_sync_virtual_desktop(void) {
    if ((InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_CALLBACK)) != 0) {
        return false;
    }

    bool changed = zones_sync_virtual_desktop();
    GUID current = {};
    bool ready = !config_get()->virtual_desktops || desktops_get_current_id(&current);
    if (changed || !ready) {
        overlay_invalidate_cache();
        hooks_cancel_drag();
        stop_pending_show_tracking();
        overlay_hide_selection_border();
        overlay_hide_stack_badges();
    }
    return ready;
}

static VOID CALLBACK pending_show_timer_proc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT msg,
    [[maybe_unused]] UINT_PTR timer_id,
    [[maybe_unused]] DWORD tick_ms
) {
    if (!hooks_sync_virtual_desktop()) {
        return;
    }

    ULONGLONG now    = GetTickCount64();
    bool any_tiled   = false;
    bool any_stacked = false;

    for (size_t i = 0; i < g_pending_show_count;) {
        if (now >= g_pending_show[i].due_tick) {
            HWND target = g_pending_show[i].hwnd;
            g_pending_show[i] = g_pending_show[--g_pending_show_count];
            if (zones_on_window_shown(target)) {
                any_stacked = true;
            }
            if (zones_find_window(target, nullptr, nullptr, nullptr)) {
                any_tiled = true;
            }
        } else {
            i++;
        }
    }

    if (any_tiled) {
        overlay_reveal_selection_border();
    }
    if (any_stacked) {
        overlay_show_stack_indicator_for_selected();
    }

    if (g_pending_show_count == 0 && g_pending_timer_id != 0) {
        KillTimer(nullptr, g_pending_timer_id);
        g_pending_timer_id = 0;
    }
}

static void stop_minimize_timer(void) {
    if (g_minimize_timer_id != 0) {
        KillTimer(nullptr, g_minimize_timer_id);
        g_minimize_timer_id = 0;
    }
}

static VOID CALLBACK minimize_timer_proc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT msg,
    [[maybe_unused]] UINT_PTR timer_id,
    [[maybe_unused]] DWORD tick_ms
) {
    stop_minimize_timer();
    if (hooks_sync_virtual_desktop() && zones_process_minimized()) {
        overlay_update_selection_border();
    }
}

static void enqueue_pending_show(HWND hwnd) {
    if (hwnd == nullptr || zones_find_window(hwnd, nullptr, nullptr, nullptr)) {
        return;
    }
    if (!zones_is_manageable_window(hwnd)) {
        return;
    }

    ULONGLONG due = GetTickCount64() + NEW_WINDOW_DELAY_MS;
    for (size_t i = 0; i < g_pending_show_count; i++) {
        if (g_pending_show[i].hwnd == hwnd) {
            g_pending_show[i].due_tick = due;
            return;
        }
    }

    if (g_pending_show_count >= MAX_PENDING_SHOW) {
        return;
    }

    g_pending_show[g_pending_show_count++] = (PendingShowWindow){
        .hwnd     = hwnd,
        .due_tick = due,
    };

    if (g_pending_timer_id == 0) {
        g_pending_timer_id = SetTimer(nullptr, 0, PENDING_POLL_MS, pending_show_timer_proc);
    }
}

static void update_drag_overlay(void) {
    if (!hooks_sync_virtual_desktop()) {
        return;
    }
    if (!g_is_dragging || g_drag_hwnd == nullptr || !IsWindow(g_drag_hwnd) ||
        !zones_is_manageable_window(g_drag_hwnd)) {
        hooks_cancel_drag();
        return;
    }

    if (is_any_mouse_button_down()) {
        g_saw_mouse_down = true;
        g_released_ticks = 0;
    } else if (g_saw_mouse_down) {
        g_released_ticks++;
        if (g_released_ticks > STALE_RELEASE_TICK_LIMIT) {
            hooks_cancel_drag();
            return;
        }
    }

    if (!is_drag_modifier_held()) {
        if (overlay_is_visible()) {
            overlay_hide();
        }
        return;
    }

    POINT pt = {};
    if (!GetCursorPos(&pt)) {
        return;
    }

    HMONITOR hmon   = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    size_t zone_idx = 0;
    int hovered     = zones_hit_test(hmon, pt, &zone_idx) ? (int)zone_idx : -1;

    overlay_show_zones(hmon, hovered);
}

static VOID CALLBACK drag_timer_proc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT msg,
    [[maybe_unused]] UINT_PTR timer_id,
    [[maybe_unused]] DWORD tick_ms
) {
    update_drag_overlay();
}

static void handle_movesize_start(HWND hwnd) {
    if (!hooks_sync_virtual_desktop() || !zones_is_manageable_window(hwnd)) {
        return;
    }

    hooks_cancel_drag();
    motion_cancel(hwnd); // The user has taken hold of it

    // Refresh cached monitor work areas once per drag instead of on every 16ms poll
    zones_refresh_monitors();

    g_drag_hwnd      = hwnd;
    g_is_dragging    = true;
    g_saw_mouse_down = is_any_mouse_button_down();
    g_released_ticks = 0;

    g_drag_timer_id = SetTimer(nullptr, 0, DRAG_POLL_INTERVAL_MS, drag_timer_proc);
    update_drag_overlay();
}

static void handle_movesize_end(HWND hwnd) {
    bool was_dragging = g_is_dragging;
    if (!hooks_sync_virtual_desktop() || (was_dragging && !g_is_dragging)) {
        return;
    }
    HWND target       = (g_is_dragging && g_drag_hwnd != nullptr) ? g_drag_hwnd : hwnd;
    bool modifier_active = is_drag_modifier_held();

    POINT pt = {};
    bool have_cursor = GetCursorPos(&pt) != 0;

    hooks_cancel_drag();

    if (!modifier_active || !have_cursor || !zones_is_manageable_window(target)) {
        return;
    }

    HMONITOR hmon   = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    size_t zone_idx = 0;
    if (zones_hit_test(hmon, pt, &zone_idx)) {
        bool stacked = zones_add_window(hmon, zone_idx, target);
        overlay_reveal_selection_border();
        if (stacked) {
            overlay_show_stack_indicator(hmon, zone_idx);
        }
    }
}

static VOID CALLBACK win_event_proc(
    [[maybe_unused]] HWINEVENTHOOK hook,
    DWORD event,
    HWND hwnd,
    LONG id_object,
    LONG id_child,
    [[maybe_unused]] DWORD event_thread,
    [[maybe_unused]] DWORD event_time_ms
) {
    if (hwnd == nullptr || id_object != OBJID_WINDOW || id_child != CHILDID_SELF) {
        return;
    }

    // Most hide events are tooltips and menus; skip them before the desktop query
    if ((event == EVENT_OBJECT_HIDE || event == EVENT_SYSTEM_MINIMIZESTART) && !zones_tracks_window(hwnd)) {
        return;
    }

    bool ready = hooks_sync_virtual_desktop();
    switch (event) {
        case EVENT_OBJECT_HIDE:
            if (ready && zones_on_window_hidden(hwnd)) {
                overlay_update_selection_border();
            }
            break;

        case EVENT_SYSTEM_MINIMIZESTART:
            stop_minimize_timer();
            g_minimize_timer_id = SetTimer(nullptr, 0, MINIMIZE_SETTLE_MS, minimize_timer_proc);
            break;

        case EVENT_SYSTEM_MINIMIZEEND:
            if (ready) {
                bool stacked = zones_on_window_restored(hwnd);
                overlay_update_selection_border();
                if (stacked) {
                    overlay_show_stack_indicator_for_selected();
                }
            }
            break;

        case EVENT_OBJECT_DESTROY:
            if (g_is_dragging && hwnd == g_drag_hwnd) {
                hooks_cancel_drag();
            }
            remove_pending_show(hwnd);
            zones_on_window_destroyed(hwnd);
            if (ready) {
                overlay_update_selection_border();
            }
            break;

        case EVENT_OBJECT_SHOW:
            if (ready) {
                enqueue_pending_show(hwnd);
            }
            break;

        case EVENT_OBJECT_CLOAKED:
        case EVENT_OBJECT_UNCLOAKED: {
            if (g_is_dragging && hwnd == g_drag_hwnd) {
                hooks_cancel_drag();
            }
            if (event == EVENT_OBJECT_CLOAKED) {
                remove_pending_show(hwnd);
            }
            bool dt_changed = zones_on_window_desktop_changed(hwnd);
            if (dt_changed) {
                hooks_cancel_drag();
                overlay_hide_selection_border();
            } else if (ready && event == EVENT_OBJECT_UNCLOAKED) {
                enqueue_pending_show(hwnd);
            }
            if (ready) {
                overlay_update_selection_border();
            }
            break;
        }

        case EVENT_SYSTEM_MOVESIZESTART:
            handle_movesize_start(hwnd);
            break;

        case EVENT_SYSTEM_MOVESIZEEND:
            handle_movesize_end(hwnd);
            break;

        case EVENT_SYSTEM_FOREGROUND: {
            if (!ready) {
                break;
            }
            HWND root = GetAncestor(hwnd, GA_ROOT);
            if (root != nullptr) {
                hwnd = root;
            }
            zones_on_window_foreground(hwnd);
            overlay_on_focus_changed(hwnd); // Hides the border for unmanaged/floating/dialog windows
            break;
        }

        default:
            break;
    }
}

bool hooks_init(bool override_windows_snap, UINT drag_modifier_vk) {
    g_override_win_snap = override_windows_snap;
    hooks_set_drag_modifier(drag_modifier_vk);
    memset(g_swallowed_vk, 0, sizeof(g_swallowed_vk));

    DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;

    g_hook_destroy = SetWinEventHook(
        EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY,
        nullptr, win_event_proc, 0, 0, flags
    );

    g_hook_movesize = SetWinEventHook(
        EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND,
        nullptr, win_event_proc, 0, 0, flags
    );

    g_hook_foreground = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        nullptr, win_event_proc, 0, 0, flags
    );

    g_hook_cloak = SetWinEventHook(
        EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED,
        nullptr, win_event_proc, 0, 0, flags
    );

    g_hook_show = SetWinEventHook(
        EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE,
        nullptr, win_event_proc, 0, 0, flags
    );

    g_hook_minimize = SetWinEventHook(
        EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND,
        nullptr, win_event_proc, 0, 0, flags
    );

    g_hook_keyboard = SetWindowsHookExW(
        WH_KEYBOARD_LL,
        low_level_kbd_proc,
        GetModuleHandleW(nullptr),
        0
    );

    if (g_hook_destroy == nullptr ||
        g_hook_movesize == nullptr ||
        g_hook_foreground == nullptr ||
        g_hook_cloak == nullptr ||
        g_hook_show == nullptr ||
        g_hook_minimize == nullptr ||
        g_hook_keyboard == nullptr) {
        hooks_shutdown();
        return false;
    }

    if (g_override_win_snap) {
        hooks_disable_windows_snap();
    }

    return true;
}

void hooks_shutdown(void) {
    hooks_cancel_drag();
    stop_pending_show_tracking();
    stop_minimize_timer();
    hooks_restore_windows_snap();
    hooks_restore_focus_follows_mouse();

    if (g_hook_keyboard != nullptr) {
        UnhookWindowsHookEx(g_hook_keyboard);
        g_hook_keyboard = nullptr;
    }
    if (g_hook_show != nullptr) {
        UnhookWinEvent(g_hook_show);
        g_hook_show = nullptr;
    }
    if (g_hook_minimize != nullptr) {
        UnhookWinEvent(g_hook_minimize);
        g_hook_minimize = nullptr;
    }
    if (g_hook_destroy != nullptr) {
        UnhookWinEvent(g_hook_destroy);
        g_hook_destroy = nullptr;
    }
    if (g_hook_movesize != nullptr) {
        UnhookWinEvent(g_hook_movesize);
        g_hook_movesize = nullptr;
    }
    if (g_hook_foreground != nullptr) {
        UnhookWinEvent(g_hook_foreground);
        g_hook_foreground = nullptr;
    }
    if (g_hook_cloak != nullptr) {
        UnhookWinEvent(g_hook_cloak);
        g_hook_cloak = nullptr;
    }

    memset(g_swallowed_vk, 0, sizeof(g_swallowed_vk));
}
