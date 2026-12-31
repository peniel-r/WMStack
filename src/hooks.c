#include "hooks.h"
#include "config.h"
#include "desktops.h"
#include "motion.h"
#include "overlay.h"
#include "zones.h"

#include <dwmapi.h>
#include <string.h>

constexpr UINT      DRAG_POLL_INTERVAL_MS    = 16;
constexpr int       STALE_RELEASE_TICK_LIMIT = 15; // ~240ms fallback if MOVESIZEEND is lost
constexpr size_t    MAX_PENDING_SHOW         = 32;
constexpr UINT      NEW_WINDOW_DELAY_MS      = 150;
constexpr UINT      PENDING_POLL_MS          = 30;
constexpr UINT      MINIMIZE_SETTLE_MS       = 150; // Tells one minimized window from Show Desktop
constexpr int       FLOAT_DISTANCE_PX        = 48;  // At 96 DPI; a shorter drag was probably a slip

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
static HWINEVENTHOOK g_hook_location   = nullptr; // Only the thread of the focused window
static DWORD         g_location_thread = 0;

// The keyboard hook has its own thread: every keystroke in Windows waits for it, and the main
// thread may be busy placing windows of slow apps.
static HANDLE        g_kbd_thread         = nullptr;
static DWORD         g_kbd_thread_id      = 0;
static HANDLE        g_kbd_ready          = nullptr;
static bool          g_kbd_installed      = false;
static HWND          g_kbd_target         = nullptr;
static volatile LONG g_kbd_repeat_pending = 0;
static SRWLOCK       g_kbd_lock           = SRWLOCK_INIT; // Guards the two below
static KeyChord      g_kbd_bindings[ACTION_COUNT] = {};
static bool          g_kbd_override_snap  = true;

typedef struct {
    HWND      hwnd;
    ULONGLONG due_tick;
} PendingShowWindow;

static PendingShowWindow g_pending_show[MAX_PENDING_SHOW] = {};
static size_t            g_pending_show_count             = 0;
static UINT_PTR          g_pending_timer_id               = 0;
static UINT_PTR          g_minimize_timer_id              = 0;

// Waiting for another app or for the desktop service lets window events in. One that is handled halfway
// through placing a window would change the same stack, so it waits until that is done.
typedef struct {
    DWORD event;
    HWND  hwnd;
} DeferredEvent;

constexpr size_t     MAX_DEFERRED             = 128;
static DeferredEvent g_deferred[MAX_DEFERRED] = {};
static size_t        g_deferred_count         = 0;
static int           g_busy                   = 0;

static bool g_override_win_snap = true;
static UINT g_drag_modifier_vk  = VK_SHIFT;
static bool g_swallowed_vk[256] = {};

static UINT_PTR g_drag_timer_id  = 0;
static HWND     g_drag_hwnd      = nullptr;
static bool     g_is_dragging    = false;
static bool     g_saw_mouse_down = false;
static int      g_released_ticks = 0;

typedef enum { DRAG_UNDECIDED, DRAG_MOVE, DRAG_SIZE } DragKind;
static DragKind g_drag_kind  = DRAG_UNDECIDED;
static RECT     g_drag_start = {};
static unsigned g_drag_edges = 0;     // Edges the user has moved while resizing
static bool     g_drag_tiled = false; // In a zone when the drag began
static bool     g_drag_sizes_zone = false;

// The user's own setting. WMStack only ever changes the running session, never the registry.
static BOOL stored_desktop_flag(const wchar_t *name) {
    wchar_t value[8] = {};
    DWORD   size     = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", name, RRF_RT_REG_SZ, nullptr, value, &size) !=
        ERROR_SUCCESS) {
        return TRUE; // The Windows default
    }
    return value[0] != L'0';
}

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

    // All off is what a WMStack that was killed leaves behind. Saving that would keep Snap off for good.
    if (!g_saved_snap.arranging && !g_saved_snap.dock_moving && !g_saved_snap.snap_sizing) {
        g_saved_snap.arranging   = stored_desktop_flag(L"WindowArrangementActive");
        g_saved_snap.dock_moving = stored_desktop_flag(L"DockMoving");
        g_saved_snap.snap_sizing = stored_desktop_flag(L"SnapSizing");
    }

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

void hooks_apply_keybindings(void) {
    AcquireSRWLockExclusive(&g_kbd_lock);
    memcpy(g_kbd_bindings, config_get()->keybindings, sizeof(g_kbd_bindings));
    g_kbd_override_snap = g_override_win_snap;
    ReleaseSRWLockExclusive(&g_kbd_lock);
}

void hooks_repeat_done(void) {
    InterlockedExchange(&g_kbd_repeat_pending, 0);
}

void hooks_set_override_windows_snap(bool enable) {
    g_override_win_snap = enable;
    hooks_apply_keybindings();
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
        // On now but off in the user's settings: left behind by a WMStack that was killed
        BYTE  mask[8] = {};
        DWORD size    = sizeof(mask);
        if (g_saved_tracking.tracking &&
            RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"UserPreferencesMask", RRF_RT_REG_BINARY,
                         nullptr, mask, &size) == ERROR_SUCCESS &&
            size > 0 && (mask[0] & 1) == 0) {
            DWORD stored = 0;
            size         = sizeof(stored);
            RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"ActiveWndTrkTimeout", RRF_RT_REG_DWORD,
                         nullptr, &stored, &size);
            g_saved_tracking.tracking = FALSE;
            g_saved_tracking.delay_ms = stored;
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

// Windows opens the Start menu only if nothing else is pressed together with the Windows key. It also
// lets a program change the focus if the last input was its own, which any shortcut may need.
static void send_harmless_key(void) {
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

bool hooks_take_focus(HWND hwnd) {
    if (SetForegroundWindow(hwnd) && GetForegroundWindow() == hwnd) {
        return true;
    }
    send_harmless_key(); // Windows allows it after input of our own
    return SetForegroundWindow(hwnd) != 0;
}

static HotkeyAction match_configured_keybinding(DWORD vk, UINT active_mods) {
    HotkeyAction found = ACTION_NONE;
    AcquireSRWLockShared(&g_kbd_lock);
    // Respect --keep-windows-snap for bare Win+Arrow chords
    if (g_kbd_override_snap || active_mods != MOD_WIN ||
        (vk != VK_LEFT && vk != VK_RIGHT && vk != VK_UP && vk != VK_DOWN)) {
        for (int i = 1; i < (int)ACTION_COUNT && found == ACTION_NONE; i++) {
            const KeyChord *kc = &g_kbd_bindings[i];
            if (kc->bound && kc->vk == (UINT)vk && kc->modifiers == active_mods) {
                found = (HotkeyAction)i;
            }
        }
    }
    ReleaseSRWLockShared(&g_kbd_lock);
    return found;
}

static bool repeats_while_held(HotkeyAction action) {
    return action >= ACTION_GROW_LEFT && action <= ACTION_SHRINK_DOWN;
}

static void *volatile g_capture_hwnd = nullptr;

void hooks_capture_shortcut(HWND hwnd) {
    InterlockedExchangePointer(&g_capture_hwnd, hwnd);
}

static bool is_modifier_key(DWORD vk) {
    return vk == VK_LWIN || vk == VK_RWIN || (vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= VK_LSHIFT && vk <= VK_RMENU);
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

            if (!is_modifier_key(vk) && !g_swallowed_vk[vk]) {
                HWND capture = InterlockedExchangePointer(&g_capture_hwnd, nullptr);
                if (capture != nullptr) {
                    g_swallowed_vk[vk] = true;
                    send_harmless_key();
                    PostMessageW(capture, WM_WMSTACK_CAPTURED, active_mods, (LPARAM)vk);
                    return 1;
                }
            }

            HotkeyAction action = match_configured_keybinding(vk, active_mods);
            if (action != ACTION_NONE) {
                if (!g_swallowed_vk[vk]) {
                    g_swallowed_vk[vk] = true;
                    send_harmless_key();
                    InterlockedExchange(&g_kbd_repeat_pending, 0);
                    PostMessageW(g_kbd_target, WM_WMSTACK_HOTKEY, (WPARAM)action, 0);
                } else if (repeats_while_held(action) && InterlockedExchange(&g_kbd_repeat_pending, 1) == 0) {
                    // One at a time, so nothing keeps moving after the key is released
                    PostMessageW(g_kbd_target, WM_WMSTACK_HOTKEY, (WPARAM)action, 1);
                }
                return 1; // Swallow key before Explorer / Windows Snap sees it
            }
        }
    }

    return CallNextHookEx(nullptr, code, wparam, lparam);
}

static DWORD WINAPI keyboard_thread_proc([[maybe_unused]] LPVOID param) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, low_level_kbd_proc, GetModuleHandleW(nullptr), 0);
    MSG msg = {};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // Creates the queue WM_QUIT is posted to
    g_kbd_installed = hook != nullptr;
    SetEvent(g_kbd_ready);
    if (hook == nullptr) {
        return 1;
    }
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    }
    UnhookWindowsHookEx(hook);
    return 0;
}

static void stop_keyboard_thread(void) {
    if (g_kbd_thread != nullptr) {
        PostThreadMessageW(g_kbd_thread_id, WM_QUIT, 0, 0);
        WaitForSingleObject(g_kbd_thread, 2000);
        CloseHandle(g_kbd_thread);
        g_kbd_thread = nullptr;
    }
    if (g_kbd_ready != nullptr) {
        CloseHandle(g_kbd_ready);
        g_kbd_ready = nullptr;
    }
    g_kbd_installed = false;
}

static bool start_keyboard_thread(void) {
    hooks_apply_keybindings();
    g_kbd_target = overlay_get_hwnd();
    g_kbd_ready  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_kbd_ready == nullptr) {
        return false;
    }
    g_kbd_thread = CreateThread(nullptr, 0, keyboard_thread_proc, nullptr, 0, &g_kbd_thread_id);
    return g_kbd_thread != nullptr && WaitForSingleObject(g_kbd_ready, 5000) == WAIT_OBJECT_0 && g_kbd_installed;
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
    g_drag_kind      = DRAG_UNDECIDED;
}

static void stop_pending_show_tracking(void) {
    if (g_pending_timer_id != 0) {
        KillTimer(nullptr, g_pending_timer_id);
        g_pending_timer_id = 0;
    }
    g_pending_show_count = 0;
}

static void drop_pending_show(size_t i) { // Windows are tiled in the order they opened
    memmove(&g_pending_show[i], &g_pending_show[i + 1], (--g_pending_show_count - i) * sizeof(g_pending_show[0]));
}

static void remove_pending_show(HWND hwnd) {
    for (size_t i = 0; i < g_pending_show_count; i++) {
        if (g_pending_show[i].hwnd == hwnd) {
            drop_pending_show(i);
            return;
        }
    }
}

bool hooks_sync_virtual_desktop(void) {
    if ((InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_CALLBACK)) != 0) {
        return false;
    }

    // Asking Windows for the desktop of a window lets window events in. They must not change the zones
    // while they are being looked through.
    hooks_begin_work();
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
    hooks_end_work();
    return ready;
}

static VOID CALLBACK pending_show_timer_proc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT msg,
    [[maybe_unused]] UINT_PTR timer_id,
    [[maybe_unused]] DWORD tick_ms
) {
    if (g_busy > 0) {
        return; // The timer keeps running
    }
    hooks_begin_work();
    if (!hooks_sync_virtual_desktop()) {
        hooks_end_work();
        return;
    }

    ULONGLONG now    = GetTickCount64();
    bool any_tiled   = false;
    bool any_stacked = false;

    for (size_t i = 0; i < g_pending_show_count;) {
        if (now >= g_pending_show[i].due_tick) {
            HWND target = g_pending_show[i].hwnd;
            drop_pending_show(i);
            if (IsIconic(target)) {
                continue; // It is tiled once it is restored
            }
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
    hooks_end_work();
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
    if (g_busy > 0) {
        return; // The timer keeps running
    }
    stop_minimize_timer();
    hooks_begin_work();
    if (hooks_sync_virtual_desktop() && zones_process_minimized()) {
        overlay_update_selection_border();
    }
    hooks_end_work();
}

static void enqueue_pending_show(HWND hwnd) {
    // Only skip what is never tiled. Whether the window can be managed is asked when it is due: right
    // after it appears, Windows does not know yet which virtual desktop it is on.
    if (hwnd == nullptr || GetAncestor(hwnd, GA_ROOT) != hwnd || !IsWindowVisible(hwnd)) {
        return;
    }
    LONG_PTR exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exstyle & WS_EX_NOACTIVATE) != 0 ||
        ((exstyle & WS_EX_TOOLWINDOW) != 0 && (exstyle & WS_EX_APPWINDOW) == 0) ||
        zones_find_window(hwnd, nullptr, nullptr, nullptr)) {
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

static bool can_be_dropped(HWND hwnd) {
    return zones_is_manageable_window(hwnd) || zones_is_floating(hwnd);
}

// Resizing keeps the opposite edge in place; anything else is a move, also when the size changes
// because the window arrives on a monitor with other scaling.
static void follow_drag(void) {
    RECT now = {};
    if (g_drag_hwnd == nullptr || !GetWindowRect(g_drag_hwnd, &now)) {
        return;
    }
    if (g_drag_kind == DRAG_UNDECIDED && !EqualRect(&now, &g_drag_start)) {
        bool resized = now.right - now.left != g_drag_start.right - g_drag_start.left ||
                       now.bottom - now.top != g_drag_start.bottom - g_drag_start.top;
        bool anchored = (now.left == g_drag_start.left || now.right == g_drag_start.right) &&
                        (now.top == g_drag_start.top || now.bottom == g_drag_start.bottom);
        g_drag_kind = (resized && anchored) ? DRAG_SIZE : DRAG_MOVE;
        if (g_drag_kind == DRAG_SIZE && g_drag_sizes_zone) {
            zones_begin_edge_drag(g_drag_hwnd);
        }
    }
    if (g_drag_kind != DRAG_SIZE || !g_drag_sizes_zone) {
        return;
    }

    if (now.left != g_drag_start.left)     g_drag_edges |= EDGE_LEFT;
    if (now.top != g_drag_start.top)       g_drag_edges |= EDGE_TOP;
    if (now.right != g_drag_start.right)   g_drag_edges |= EDGE_RIGHT;
    if (now.bottom != g_drag_start.bottom) g_drag_edges |= EDGE_BOTTOM;
    RECT frame = {};
    if (SUCCEEDED(DwmGetWindowAttribute(g_drag_hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
        zones_drag_edges(g_drag_hwnd, g_drag_edges, frame)) {
        overlay_track_selection_border();
    }
}

static void update_drag_overlay(void) {
    if (!hooks_sync_virtual_desktop()) {
        return;
    }
    if (!g_is_dragging || g_drag_hwnd == nullptr || !IsWindow(g_drag_hwnd) ||
        !can_be_dropped(g_drag_hwnd)) {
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

    follow_drag();

    if (!is_drag_modifier_held() || g_drag_kind == DRAG_SIZE) {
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
    if (g_busy > 0) {
        return; // The next one is due soon
    }
    hooks_begin_work();
    update_drag_overlay();
    hooks_end_work();
}

static void handle_movesize_start(HWND hwnd) {
    if (!hooks_sync_virtual_desktop() || !can_be_dropped(hwnd)) {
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

    HMONITOR hmon     = nullptr;
    size_t   zone_idx = 0;
    g_drag_edges      = 0;
    g_drag_tiled      = zones_find_window(hwnd, &hmon, &zone_idx, nullptr);
    g_drag_sizes_zone = g_drag_tiled && !zones_window_overrides_zone(hwnd, zones_get_monitor(hmon), zone_idx);
    GetWindowRect(hwnd, &g_drag_start);

    g_drag_timer_id = SetTimer(nullptr, 0, DRAG_POLL_INTERVAL_MS, drag_timer_proc);
    update_drag_overlay();
}

// A tiled window was dropped without the modifier key
static void handle_plain_drop(HWND hwnd, RECT start) {
    HMONITOR hmon     = nullptr;
    size_t   zone_idx = 0;
    DragRelease mode  = config_get()->drag_release;
    if (mode == DRAG_RELEASE_IGNORE || !zones_find_window(hwnd, &hmon, &zone_idx, nullptr)) {
        return;
    }
    MonitorZones *mon = zones_get_monitor(hmon);
    RECT now = {};
    if (mon == nullptr || zones_window_overrides_zone(hwnd, mon, zone_idx) || !GetWindowRect(hwnd, &now)) {
        return;
    }
    LONG dx    = now.left - start.left, dy = now.top - start.top;
    LONG limit = MulDiv(FLOAT_DISTANCE_PX, (int)GetDpiForWindow(hwnd), 96);
    if (mode == DRAG_RELEASE_FLOAT && dx * dx + dy * dy >= limit * limit) {
        zones_float_in_place(hwnd);
        overlay_update_selection_border();
    } else {
        zones_snap_window(hwnd, hmon, mon->zones[zone_idx].rect);
        overlay_reveal_selection_border();
    }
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

    if (was_dragging) {
        follow_drag(); // A quick drag can end before the first poll
    }
    DragKind kind   = was_dragging ? g_drag_kind : DRAG_MOVE;
    bool     tiled  = was_dragging && g_drag_tiled;
    bool     sized  = kind == DRAG_SIZE && g_drag_sizes_zone;
    RECT     start  = g_drag_start;
    hooks_cancel_drag();

    if (sized) {
        zones_finish_edge_drag(target);
        overlay_reveal_selection_border();
        return;
    }
    if (kind != DRAG_MOVE) {
        return; // Resized a floating window, or only clicked the title bar
    }
    if (!modifier_active) {
        if (tiled) {
            handle_plain_drop(target, start);
        }
        return;
    }
    if (!have_cursor || !can_be_dropped(target)) {
        return;
    }

    HMONITOR hmon   = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    size_t zone_idx = 0;
    if (zones_hit_test(hmon, pt, &zone_idx)) {
        bool stacked = zones_drop_window(hmon, zone_idx, target);
        overlay_reveal_selection_border();
        if (stacked) {
            overlay_show_stack_indicator_for_selected(); // Its zone may have got another number
        }
    }
}

// Maximizing, fullscreen and moving do not change the focus, so watch the focused window itself
static VOID CALLBACK location_event_proc(
    [[maybe_unused]] HWINEVENTHOOK hook,
    [[maybe_unused]] DWORD event,
    HWND hwnd,
    LONG id_object,
    [[maybe_unused]] LONG id_child,
    [[maybe_unused]] DWORD event_thread,
    [[maybe_unused]] DWORD event_time_ms
) {
    if (id_object == OBJID_WINDOW && hwnd != nullptr && hwnd == GetForegroundWindow()) {
        overlay_request_sync();
    }
}

static void watch_focused_window(HWND hwnd) {
    DWORD pid = 0;
    DWORD tid = hwnd != nullptr ? GetWindowThreadProcessId(hwnd, &pid) : 0;
    if (tid == g_location_thread) {
        return;
    }
    if (g_hook_location != nullptr) {
        UnhookWinEvent(g_hook_location);
        g_hook_location = nullptr;
    }
    g_location_thread = tid;
    if (tid != 0) {
        g_hook_location = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                          location_event_proc, pid, tid, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
}

static void handle_window_event(DWORD event, HWND hwnd) {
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
            if (GetAncestor(hwnd, GA_ROOT) == hwnd) {
                overlay_request_sync(); // It may cover the border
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
            watch_focused_window(hwnd);
            overlay_request_sync(); // Once the new stacking order has settled
            if (!ready) {
                break;
            }
            HWND now = GetForegroundWindow();
            if (now != nullptr && now != hwnd) {
                break; // Out of date: the focus has moved on, and that has its own event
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

void hooks_begin_work(void) {
    g_busy++;
}

bool hooks_is_busy(void) {
    return g_busy > 0;
}

void hooks_end_work(void) {
    // Still busy meanwhile, so what these lead to is added to the end of the list
    size_t i = 0;
    do {
        for (; g_busy == 1 && i < g_deferred_count; i++) {
            handle_window_event(g_deferred[i].event, g_deferred[i].hwnd);
        }
    } while (g_busy == 1 && zones_sync_title_bars());
    if (--g_busy == 0) {
        g_deferred_count = 0;
        session_note_change(); // Whatever moved is written to session.toml a moment later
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

    if (g_busy > 0 && g_deferred_count < MAX_DEFERRED) {
        g_deferred[g_deferred_count++] = (DeferredEvent){ event, hwnd };
        return;
    }
    hooks_begin_work();
    handle_window_event(event, hwnd);
    hooks_end_work();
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

    bool keyboard_ready = start_keyboard_thread();
    watch_focused_window(GetForegroundWindow());

    if (g_hook_destroy == nullptr ||
        g_hook_movesize == nullptr ||
        g_hook_foreground == nullptr ||
        g_hook_cloak == nullptr ||
        g_hook_show == nullptr ||
        g_hook_minimize == nullptr ||
        !keyboard_ready) {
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

    stop_keyboard_thread();
    watch_focused_window(nullptr);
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
