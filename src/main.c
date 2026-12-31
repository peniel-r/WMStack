#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "desktops.h"
#include "editor.h"
#include "hooks.h"
#include "ipc.h"
#include "overlay.h"
#include "panel.h"
#include "session.h"
#include "settings.h"
#include "tray.h"
#include "zones.h"

#ifndef WMSTACK_VERSION
#define WMSTACK_VERSION "0.6.0"
#endif

static DWORD   g_main_thread_id         = 0;
static wchar_t g_explicit_cfg[MAX_PATH] = {};
static bool    g_cli_keep_win_snap      = false;
static bool    g_last_reload_failed     = false;

static HANDLE  g_watcher_thread         = nullptr;
static HANDLE  g_watcher_stop_event     = nullptr;
static wchar_t g_watcher_path[MAX_PATH] = {};
static wchar_t g_watcher_dir[MAX_PATH]  = {};
static wchar_t g_watcher_file[MAX_PATH] = {};

static void emergency_restore_all(void) {
    session_hold(); // What comes next has no workspaces; the last save stays, as after a kill
    restore_all_windows();
    hooks_restore_windows_snap();
    hooks_restore_focus_follows_mouse();
}

static void atexit_restore_handler(void) {
    emergency_restore_all();
}

static BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_LOGOFF_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            emergency_restore_all();
            if (g_main_thread_id != 0) {
                PostThreadMessageW(g_main_thread_id, WM_QUIT, 0, 0);
            }
            return TRUE;

        default:
            return FALSE;
    }
}

// Signing out or shutting down: the session is written while the workspaces are still known
static void end_session(void) {
    hooks_begin_work();
    session_finish();
    hooks_end_work();
    emergency_restore_all();
}

static LONG WINAPI unhandled_exception_filter([[maybe_unused]] EXCEPTION_POINTERS *exception_info) {
    emergency_restore_all();
    return EXCEPTION_EXECUTE_HANDLER;
}

static void unregister_all_hotkeys(void) {
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        UnregisterHotKey(nullptr, i);
    }
}

// Bare Win+Arrow is always owned by Windows Snap, so RegisterHotKey failing there is expected
// and not worth a notification. The low-level hook still handles it normally.
static bool is_reserved_win_arrow(KeyChord kc) {
    return kc.modifiers == MOD_WIN &&
           (kc.vk == VK_LEFT || kc.vk == VK_RIGHT || kc.vk == VK_UP || kc.vk == VK_DOWN);
}

// Register non-conflicting fallback hotkeys from TOML so keybindings like quit/layout
// continue working even when an elevated (UAC Admin) window has foreground focus.
// Marks the unexpected failures in `failed`.
static void register_fallback_hotkeys(const WMStackConfig *cfg, bool failed[static ACTION_COUNT]) {
    unregister_all_hotkeys();
    memset(failed, 0, ACTION_COUNT * sizeof(failed[0]));
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        KeyChord kc = cfg->keybindings[i];
        if (!kc.bound || kc.vk == 0) {
            continue;
        }
        if (RegisterHotKey(nullptr, i, kc.modifiers | MOD_NOREPEAT, kc.vk)) {
            continue;
        }
        DWORD err = GetLastError();
        wchar_t line[128] = {};
        swprintf(line, 128, L"WMStack: fallback hotkey for %hs not registered (error %lu)\n",
                 config_action_name((HotkeyAction)i), err);
        OutputDebugStringW(line);
        failed[i] = !is_reserved_win_arrow(kc);
    }
}

// Each conflict is reported once, not on every start. Returns false if there is nothing new.
static bool notify_hotkey_failures(const WMStackConfig *cfg, bool failed[static ACTION_COUNT]) {
    if (!config_keep_new_conflicts(cfg, failed)) {
        return false;
    }
    wchar_t msg[256] = {};
    size_t  used     = (size_t)swprintf(msg, 256, L"Your shortcuts work, except while an administrator window is "
                                                  L"focused. Also used by Windows or another app: ");
    const wchar_t *separator = L"";
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        if (!failed[i]) {
            continue;
        }
        int n = swprintf(msg + used, 252 - used, L"%ls%hs", separator, config_action_name((HotkeyAction)i));
        if (n < 0) {
            wcscpy(msg + used, L"\u2026"); // The rest does not fit
            break;
        }
        used     += (size_t)n;
        separator = L", ";
    }
    tray_notify(L"WMStack: some shortcuts are shared", msg, false);
    return true;
}

// Settings that were ignored, so a typo does not go unnoticed. Returns false if there are none.
static bool notify_config_problems(const WMStackConfig *cfg) {
    if (cfg->diagnostic_count == 0) {
        return false;
    }
    wchar_t msg[256] = {};
    MultiByteToWideChar(CP_UTF8, 0, cfg->diagnostics, -1, msg, 255); // Cut off if it does not fit
    wchar_t title[64] = {};
    swprintf(title, 64, L"wmstack.toml: %zu setting%ls ignored", cfg->diagnostic_count,
             cfg->diagnostic_count == 1 ? L"" : L"s");
    tray_notify(title, msg, true);
    return true;
}

static void config_watcher_stop(void) {
    if (g_watcher_thread != nullptr) {
        if (g_watcher_stop_event != nullptr) {
            SetEvent(g_watcher_stop_event);
        }
        WaitForSingleObject(g_watcher_thread, 3000);
        CloseHandle(g_watcher_thread);
        g_watcher_thread = nullptr;
    }
    if (g_watcher_stop_event != nullptr) {
        CloseHandle(g_watcher_stop_event);
        g_watcher_stop_event = nullptr;
    }
    g_watcher_path[0] = L'\0';
    g_watcher_dir[0]  = L'\0';
    g_watcher_file[0] = L'\0';
}

static bool split_dir_and_file(const wchar_t *path, wchar_t *dir_out, size_t dir_cap,
                               wchar_t *file_out, size_t file_cap) {
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    const wchar_t *last_fwd  = wcsrchr(path, L'/');
    const wchar_t *last_back = wcsrchr(path, L'\\');
    const wchar_t *sep       = (last_fwd > last_back) ? last_fwd : last_back;

    if (sep == nullptr) {
        wcsncpy(dir_out, L".", dir_cap - 1);
        dir_out[dir_cap - 1] = L'\0';
        wcsncpy(file_out, path, file_cap - 1);
        file_out[file_cap - 1] = L'\0';
        return file_out[0] != L'\0';
    }

    size_t dir_len = (size_t)(sep - path);
    if (dir_len == 0) {
        dir_len = 1; // Root slash
    } else if (dir_len == 2 && path[1] == L':') {
        dir_len = 3; // Drive root e.g. "C:\"
    }
    if (dir_len >= dir_cap) {
        return false;
    }
    wcsncpy(dir_out, path, dir_len);
    dir_out[dir_len] = L'\0';

    wcsncpy(file_out, sep + 1, file_cap - 1);
    file_out[file_cap - 1] = L'\0';
    return file_out[0] != L'\0';
}

static DWORD WINAPI config_watcher_thread_proc([[maybe_unused]] LPVOID param) {
    HANDLE dir_handle = CreateFileW(
        g_watcher_dir,
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr
    );
    if (dir_handle == INVALID_HANDLE_VALUE) {
        return 0;
    }

    HANDLE io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (io_event == nullptr) {
        CloseHandle(dir_handle);
        return 0;
    }

    alignas(FILE_NOTIFY_INFORMATION) BYTE buf[4096] = {};
    size_t target_len = wcslen(g_watcher_file);

    for (;;) {
        ResetEvent(io_event);
        OVERLAPPED ov = {};
        ov.hEvent     = io_event;

        BOOL ok = ReadDirectoryChangesW(
            dir_handle,
            buf,
            sizeof(buf),
            FALSE,
            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME,
            nullptr,
            &ov,
            nullptr
        );
        if (!ok && GetLastError() != ERROR_IO_PENDING) {
            break;
        }

        HANDLE waits[2] = { g_watcher_stop_event, io_event };
        DWORD wait_res  = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wait_res != WAIT_OBJECT_0 + 1) {
            CancelIoEx(dir_handle, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(dir_handle, &ov, &dummy, TRUE);
            break;
        }

        DWORD bytes = 0;
        if (!GetOverlappedResult(dir_handle, &ov, &bytes, FALSE) || bytes == 0) {
            continue;
        }

        bool matched = false;
        const BYTE *ptr = buf;
        for (;;) {
            const FILE_NOTIFY_INFORMATION *fni = (const FILE_NOTIFY_INFORMATION *)ptr;
            size_t name_chars = fni->FileNameLength / sizeof(wchar_t);
            if (name_chars == target_len &&
                _wcsnicmp(fni->FileName, g_watcher_file, name_chars) == 0 &&
                (fni->Action == FILE_ACTION_MODIFIED ||
                 fni->Action == FILE_ACTION_ADDED ||
                 fni->Action == FILE_ACTION_RENAMED_NEW_NAME)) {
                matched = true;
                break;
            }
            if (fni->NextEntryOffset == 0) {
                break;
            }
            ptr += fni->NextEntryOffset;
        }

        if (matched) {
            HWND tray = tray_get_hwnd();
            if (tray != nullptr) {
                PostMessageW(tray, WM_WMSTACK_CONFIG_CHANGED, 0, 0);
            }
        }
    }

    CloseHandle(io_event);
    CloseHandle(dir_handle);
    return 0;
}

static void config_watcher_sync(const WMStackConfig *cfg) {
    if (cfg == nullptr || !cfg->watch_config) {
        config_watcher_stop();
        return;
    }

    const wchar_t *cfg_path = config_get_path();
    if (cfg_path == nullptr || cfg_path[0] == L'\0') {
        config_watcher_stop();
        return;
    }

    if (g_watcher_thread != nullptr && _wcsicmp(g_watcher_path, cfg_path) == 0) {
        return;
    }

    config_watcher_stop();

    if (!split_dir_and_file(cfg_path, g_watcher_dir, MAX_PATH, g_watcher_file, MAX_PATH)) {
        return;
    }
    wcsncpy(g_watcher_path, cfg_path, MAX_PATH - 1);
    g_watcher_path[MAX_PATH - 1] = L'\0';

    g_watcher_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_watcher_stop_event == nullptr) {
        config_watcher_stop();
        return;
    }

    g_watcher_thread = CreateThread(nullptr, 0, config_watcher_thread_proc, nullptr, 0, nullptr);
    if (g_watcher_thread == nullptr) {
        config_watcher_stop();
    }
}

static void reload_config_live_ex(bool from_watcher) {
    WMStackConfig next_cfg = {};
    char err_msg[256]      = {};

    if (!config_load(g_explicit_cfg[0] != L'\0' ? g_explicit_cfg : nullptr,
                     &next_cfg, err_msg, sizeof(err_msg))) {
        if (!from_watcher || !g_last_reload_failed) {
            wchar_t werr[256] = {};
            MultiByteToWideChar(CP_UTF8, 0, err_msg, -1, werr, 256);
            werr[255] = L'\0';
            tray_notify(L"WMStack Config Error", werr, true);
        }
        g_last_reload_failed = true;
        settings_config_changed(err_msg);
        return;
    }
    // The watcher also sees what Settings has just written and applied
    if (from_watcher && next_cfg.file_hash == config_get()->file_hash &&
        _wcsicmp(next_cfg.config_path, config_get_path()) == 0) {
        if (g_last_reload_failed) {
            g_last_reload_failed = false;
            settings_config_changed(nullptr);
        }
        return;
    }

    bool was_enabled = config_get()->virtual_desktops;
    if (next_cfg.virtual_desktops && !desktops_init()) {
        if (!from_watcher || !g_last_reload_failed) {
            tray_notify(L"WMStack Config Error",
                        L"Virtual desktop isolation could not be initialized. Configuration was not changed.", true);
        }
        g_last_reload_failed = true;
        settings_config_changed("virtual desktops could not be set up.");
        return;
    }

    g_last_reload_failed = false;
    panel_close(); // It may list layouts that no longer exist
    hooks_sync_virtual_desktop();
    if (was_enabled != next_cfg.virtual_desktops) {
        hooks_cancel_drag();
        overlay_hide_selection_border();
    }
    config_set_current(&next_cfg);
    config_watcher_sync(&next_cfg);
    hooks_begin_work();
    zones_apply_config(&next_cfg, false);
    hooks_end_work();
    if (!next_cfg.virtual_desktops) {
        desktops_shutdown();
    }
    hooks_set_drag_modifier(next_cfg.drag_modifier_vk);
    hooks_set_override_windows_snap(g_cli_keep_win_snap ? false : next_cfg.override_windows_snap);
    hooks_set_focus_follows_mouse(next_cfg.focus_follows_mouse, next_cfg.focus_follows_mouse_delay_ms);
    bool failed[ACTION_COUNT] = {};
    register_fallback_hotkeys(&next_cfg, failed);
    overlay_invalidate_cache();
    overlay_reveal_selection_border();
    settings_config_changed(nullptr);

    if (notify_config_problems(&next_cfg)) {
        return;
    }
    if (!notify_hotkey_failures(&next_cfg, failed) && !from_watcher) { // Saving the file is routine; the change itself is the feedback
        tray_notify(L"WMStack", L"Configuration reloaded from wmstack.toml.", false);
    }
}

static void reload_config_live(void) {
    reload_config_live_ex(false);
}

static void reload_config_auto(void) {
    reload_config_live_ex(true);
}

static void on_layout_saved(HMONITOR hmon, const wchar_t *name) {
    reload_config_live_ex(true);
    char utf8[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
    hooks_begin_work();
    if (hooks_sync_virtual_desktop() && zones_set_layout_by_name(hmon, utf8)) {
        overlay_reveal_selection_border();
        overlay_flash_layout(hmon);
    }
    hooks_end_work();
}

static void show_workspace(HMONITOR hmon, size_t index) {
    zones_show_workspace(hmon, index);
    overlay_show_workspace(hmon);
}

static void handle_hotkey(WPARAM action_id) {
    if (!hooks_sync_virtual_desktop() && action_id != ACTION_QUIT) {
        return;
    }
    if (editor_is_open() && action_id != ACTION_QUIT) {
        if (action_id == ACTION_EDIT_LAYOUT) {
            editor_close();
        }
        return; // The windows below are out of sight
    }
    if (panel_handle_action((HotkeyAction)action_id)) {
        return;
    }
    panel_close();
    HWND active = GetForegroundWindow();

    switch ((HotkeyAction)action_id) {
        case ACTION_MOVE_LEFT: {
            bool stacked = zones_move_window_direction(active, -1, 0);
            overlay_update_selection_border();
            if (stacked) {
                overlay_show_stack_indicator_for_selected();
            }
            break;
        }

        case ACTION_MOVE_RIGHT: {
            bool stacked = zones_move_window_direction(active, 1, 0);
            overlay_update_selection_border();
            if (stacked) {
                overlay_show_stack_indicator_for_selected();
            }
            break;
        }

        case ACTION_MOVE_UP: {
            bool stacked = zones_move_window_direction(active, 0, -1);
            overlay_update_selection_border();
            if (stacked) {
                overlay_show_stack_indicator_for_selected();
            }
            break;
        }

        case ACTION_MOVE_DOWN: {
            bool stacked = zones_move_window_direction(active, 0, 1);
            overlay_update_selection_border();
            if (stacked) {
                overlay_show_stack_indicator_for_selected();
            }
            break;
        }

        case ACTION_SELECT_LEFT:
            zones_select_direction(-1, 0);
            overlay_show_explicit_selection();
            break;

        case ACTION_SELECT_RIGHT:
            zones_select_direction(1, 0);
            overlay_show_explicit_selection();
            break;

        case ACTION_SELECT_UP:
            zones_select_direction(0, -1);
            overlay_show_explicit_selection();
            break;

        case ACTION_SELECT_DOWN:
            zones_select_direction(0, 1);
            overlay_show_explicit_selection();
            break;

        case ACTION_CYCLE_PREV: {
            bool cycled = zones_cycle_active_stack(active, -1);
            overlay_update_selection_border();
            if (cycled) {
                overlay_show_stack_indicator_for_selected();
            }
            break;
        }

        case ACTION_CYCLE_NEXT: {
            bool cycled = zones_cycle_active_stack(active, 1);
            overlay_update_selection_border();
            if (cycled) {
                overlay_show_stack_indicator_for_selected();
            }
            break;
        }

        case ACTION_SNAP_ZONE_1:
        case ACTION_SNAP_ZONE_2:
        case ACTION_SNAP_ZONE_3:
        case ACTION_SNAP_ZONE_4:
        case ACTION_SNAP_ZONE_5:
        case ACTION_SNAP_ZONE_6:
        case ACTION_SNAP_ZONE_7:
        case ACTION_SNAP_ZONE_8: {
            size_t idx    = (size_t)((int)action_id - (int)ACTION_SNAP_ZONE_1);
            HMONITOR hmon = zones_get_target_monitor(active);
            bool stacked  = zones_add_window(hmon, idx, active);
            overlay_update_selection_border();
            if (stacked) {
                overlay_show_stack_indicator_for_selected(); // Its zone may have got another number
            }
            break;
        }

        case ACTION_CYCLE_LAYOUT: {
            HMONITOR hmon = zones_get_target_monitor(active);
            zones_cycle_layout(hmon);
            overlay_update_selection_border();
            overlay_flash_layout(hmon);
            break;
        }

        case ACTION_TOGGLE_FLOAT:
            zones_toggle_float(active);
            overlay_update_selection_border();
            break;

        case ACTION_TOGGLE_FULLSCREEN:
            zones_toggle_fullscreen(active);
            overlay_update_selection_border();
            break;

        case ACTION_GROW_LEFT:
            zones_resize_zone(zones_get_target_monitor(active), -1, 0, true);
            overlay_update_selection_border();
            break;

        case ACTION_GROW_RIGHT:
            zones_resize_zone(zones_get_target_monitor(active), 1, 0, true);
            overlay_update_selection_border();
            break;

        case ACTION_GROW_UP:
            zones_resize_zone(zones_get_target_monitor(active), 0, -1, true);
            overlay_update_selection_border();
            break;

        case ACTION_GROW_DOWN:
            zones_resize_zone(zones_get_target_monitor(active), 0, 1, true);
            overlay_update_selection_border();
            break;

        case ACTION_SHRINK_LEFT:
            zones_resize_zone(zones_get_target_monitor(active), -1, 0, false);
            overlay_update_selection_border();
            break;

        case ACTION_SHRINK_RIGHT:
            zones_resize_zone(zones_get_target_monitor(active), 1, 0, false);
            overlay_update_selection_border();
            break;

        case ACTION_SHRINK_UP:
            zones_resize_zone(zones_get_target_monitor(active), 0, -1, false);
            overlay_update_selection_border();
            break;

        case ACTION_SHRINK_DOWN:
            zones_resize_zone(zones_get_target_monitor(active), 0, 1, false);
            overlay_update_selection_border();
            break;

        case ACTION_RESET_LAYOUT:
            zones_reset_layout(zones_get_target_monitor(active));
            overlay_update_selection_border();
            break;

        case ACTION_SWAP_LEFT:
            zones_swap_direction(-1, 0);
            break;

        case ACTION_SWAP_RIGHT:
            zones_swap_direction(1, 0);
            break;

        case ACTION_SWAP_UP:
            zones_swap_direction(0, -1);
            break;

        case ACTION_SWAP_DOWN:
            zones_swap_direction(0, 1);
            break;

        case ACTION_LAST_WINDOW:
            zones_focus_last();
            break;

        case ACTION_STACK_PICKER: {
            HMONITOR hmon = nullptr;
            size_t   idx  = 0;
            if (zones_find_window(active, &hmon, &idx, nullptr) || zones_get_selected_zone(&hmon, &idx, nullptr)) {
                panel_show_stack(hmon, idx);
            }
            return;
        }

        case ACTION_EDIT_LAYOUT:
            editor_open(zones_get_target_monitor(active));
            return;

        case ACTION_SETTINGS:
            settings_toggle(zones_get_focused_monitor(active));
            return;

        case ACTION_CLOSE_WINDOW:
            zones_close_window(active);
            return;

        case ACTION_MINIMIZE_WINDOW:
            zones_minimize_window(active);
            return;

        case ACTION_TOGGLE_MAXIMIZE:
            zones_toggle_maximize(active);
            overlay_update_selection_border();
            return;

        case ACTION_TOGGLE_ALWAYS_ON_TOP:
            zones_toggle_always_on_top(active);
            break;

        case ACTION_TOGGLE_TITLE_BAR:
            zones_toggle_title_bar(active);
            break;

        case ACTION_SEND_TO_NEXT_MONITOR:
        case ACTION_SEND_TO_PREV_MONITOR: {
            HMONITOR from = nullptr;
            if (!zones_find_window(active, &from, nullptr, nullptr)) {
                from = MonitorFromWindow(active, MONITOR_DEFAULTTONEAREST);
            }
            int delta = action_id == ACTION_SEND_TO_NEXT_MONITOR ? 1 : -1;
            zones_send_to_monitor(active, zones_neighbor_monitor(from, delta));
            overlay_update_selection_border();
            break;
        }

        case ACTION_NEXT_WORKSPACE:
        case ACTION_PREV_WORKSPACE:
        case ACTION_LAST_WORKSPACE: {
            HMONITOR hmon           = zones_get_focused_monitor(active);
            const MonitorZones *mon = zones_get_monitor(hmon);
            show_workspace(hmon, action_id == ACTION_NEXT_WORKSPACE   ? zones_neighbor_workspace(hmon, 1)
                                 : action_id == ACTION_PREV_WORKSPACE ? zones_neighbor_workspace(hmon, -1)
                                 : mon != nullptr                     ? mon->last_workspace
                                                                      : 0);
            break;
        }

        case ACTION_QUIT:
            PostQuitMessage(0);
            return;

        case ACTION_NONE:
        case ACTION_COUNT:
        default:
            if (action_id >= ACTION_WORKSPACE_1 && action_id <= ACTION_WORKSPACE_9) {
                show_workspace(zones_get_focused_monitor(active), (size_t)(action_id - ACTION_WORKSPACE_1));
                break;
            }
            if (action_id >= ACTION_SEND_TO_WORKSPACE_1 && action_id <= ACTION_SEND_TO_WORKSPACE_9) {
                zones_send_to_workspace(active, (size_t)(action_id - ACTION_SEND_TO_WORKSPACE_1));
                overlay_update_selection_border();
                break;
            }
            return;
    }

    overlay_reveal_selection_border();
}

static void print_help(const WMStackConfig *cfg) {
    printf(
        "WMStack v%s (System Tray Window Manager)\n"
        "Config: %ls\n"
        "Default Controls (all configurable in [keybindings] of wmstack.toml):\n"
        "  Shift + Drag Window : Show zone overlay on cursor monitor & drop to stack\n"
        "  Win + Arrow Keys    : Move focused window between zones\n"
        "  Win + Alt + Arrows  : Select zone (2px accent border) & focus its active window\n"
        "  Win + PgUp / PgDn   : Cycle stacked windows in active/selected zone\n"
        "  Win + Alt + 1..8    : Snap focused window directly into Zone 1..8\n"
        "  Win + Alt + L       : Cycle preset & custom TOML layouts & re-snap\n"
        "  Win + Alt + F       : Toggle float for the focused window\n"
        "  Win + Alt + Enter   : Toggle fullscreen for the focused window\n"
        "  Win + Alt + Ctrl+Arrows       : Swap windows with the neighboring zone\n"
        "  Win + Alt + Backspace         : Back to the previously focused window\n"
        "  Win + Alt + S       : Choose a window of the stack\n"
        "  Win + Alt + E       : Edit the layout\n"
        "  Win + Alt + ,       : Settings\n"
        "  Win + Alt + Shift+Arrows      : Grow selected zone edge\n"
        "  Win + Alt + Ctrl+Shift+Arrows : Shrink selected zone edge\n"
        "  Win + Alt + R       : Reset zone sizes to layout preset\n"
        "  Win + Alt + Q       : Restore hidden windows + Windows Snap and quit\n"
        "Options:\n"
        "  msg <cmd> [arg]     : Send an IPC command to the running WMStack instance\n"
        "  --config <path>     : Load a specific wmstack.toml file\n"
        "  --keep-windows-snap : Do not disable native Windows Snap / Win+Arrows\n"
        "  --version, -v       : Print version and exit\n"
        "  --help,    -h       : Print help and exit\n",
        WMSTACK_VERSION,
        (cfg != nullptr && cfg->config_path[0] != L'\0') ? cfg->config_path : L"(defaults)"
    );
    fflush(stdout);
}

// Output sent to a file or another program must stay there
static bool is_redirected(DWORD std_handle) {
    HANDLE handle = GetStdHandle(std_handle);
    DWORD  type   = (handle != nullptr && handle != INVALID_HANDLE_VALUE) ? GetFileType(handle) : FILE_TYPE_UNKNOWN;
    return type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE;
}

int main(int argc, char *argv[]) {
    bool attached_console = false;
    if (GetConsoleWindow() == nullptr) {
        bool keep_out = is_redirected(STD_OUTPUT_HANDLE), keep_err = is_redirected(STD_ERROR_HANDLE);
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE *dummy = nullptr;
            if (!keep_out) freopen_s(&dummy, "CONOUT$", "w", stdout);
            if (!keep_err) freopen_s(&dummy, "CONOUT$", "w", stderr);
            attached_console = true;
        }
    }

    bool show_help    = false;
    bool show_version = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--keep-windows-snap") == 0) {
            g_cli_keep_win_snap = true;
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            MultiByteToWideChar(CP_UTF8, 0, argv[++i], -1, g_explicit_cfg, MAX_PATH);
            g_explicit_cfg[MAX_PATH - 1] = L'\0';
        } else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            show_version = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            show_help = true;
        }
    }

    if (show_version) {
        printf("wmstack %s\n", WMSTACK_VERSION);
        fflush(stdout);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "msg") == 0) {
        return ipc_client_main(argc, argv);
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WMStackConfig cfg = {};
    char cfg_err[256] = {};
    bool cfg_ok = config_load(
        g_explicit_cfg[0] != L'\0' ? g_explicit_cfg : nullptr,
        &cfg, cfg_err, sizeof(cfg_err)
    );
    config_set_current(&cfg);

    if (show_help) {
        print_help(&cfg);
        return 0;
    }

    HANDLE instance_mutex = CreateMutexW(nullptr, TRUE, L"Local\\WMStackSingleInstanceMutex");
    if (instance_mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (attached_console || GetConsoleWindow() != nullptr) {
            fputs("WMStack is already running in the system tray.\n", stderr);
        }
        CloseHandle(instance_mutex);
        return 1;
    }

    if (cfg.virtual_desktops && !desktops_init()) {
        const wchar_t *message = L"Virtual desktop isolation could not be initialized. WMStack will not manage windows.";
        OutputDebugStringW(message);
        if (attached_console || GetConsoleWindow() != nullptr) {
            fputs("WMStack: virtual desktop isolation initialization failed; refusing to manage windows.\n", stderr);
        } else {
            MessageBoxW(nullptr, message, L"WMStack Startup Error", MB_OK | MB_ICONERROR);
        }
        if (instance_mutex != nullptr) CloseHandle(instance_mutex);
        return 1;
    }

    g_main_thread_id = GetCurrentThreadId();
    int exit_code = 1;

    SetUnhandledExceptionFilter(unhandled_exception_filter);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    atexit(atexit_restore_handler);

    // Must run before auto-arrange, which only considers visible windows
    size_t recovered = zones_recover_orphaned_windows();

    zones_init();

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    if (!overlay_init(hinst)) {
        goto shutdown;
    }

    TrayCallbacks tray_cbs = {
        .on_reload_config      = reload_config_live,
        .on_auto_reload_config = reload_config_auto,
        .on_emergency_restore  = emergency_restore_all,
        .on_end_session        = end_session,
    };
    if (!tray_init(hinst, WMSTACK_VERSION, tray_cbs)) {
        goto shutdown;
    }
    editor_init(on_layout_saved);
    settings_init(reload_config_auto);
    config_watcher_sync(&cfg);

    // Apply config & auto-arrange existing windows after internal windows are registered. Windows that
    // the session knows go back to their places first.
    hooks_sync_virtual_desktop();
    session_load();
    zones_apply_config(&cfg, true);
    size_t put_back = zones_session_restored();

    bool effective_override = g_cli_keep_win_snap ? false : cfg.override_windows_snap;
    if (!hooks_init(effective_override, cfg.drag_modifier_vk)) {
        goto shutdown;
    }

    hooks_set_focus_follows_mouse(cfg.focus_follows_mouse, cfg.focus_follows_mouse_delay_ms);

    ipc_init(g_main_thread_id);

    bool hotkey_failures[ACTION_COUNT] = {};
    register_fallback_hotkeys(&cfg, hotkey_failures);

    // Ensure selection border is shown on the active monitor's selected zone
    if (hooks_sync_virtual_desktop() && !zones_get_selected_zone(nullptr, nullptr, nullptr)) {
        HMONITOR start_mon = zones_get_target_monitor(GetForegroundWindow());
        zones_set_selected_zone(start_mon, 0);
    }
    overlay_reveal_selection_border();

    if (!cfg_ok && cfg_err[0] != '\0') {
        wchar_t werr[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, cfg_err, -1, werr, 256);
        werr[255] = L'\0';
        tray_notify(L"WMStack Config Warning (using defaults)", werr, true);
    } else if (notify_config_problems(&cfg)) {
        // Shown
    } else if (recovered > 0) {
        wchar_t msg[128] = {};
        swprintf(msg, 128, L"Showed %zu window%ls left hidden when WMStack last stopped unexpectedly.",
                 recovered, recovered == 1 ? L"" : L"s");
        tray_notify(L"WMStack", msg, false);
    } else if (put_back > 0) {
        wchar_t msg[128] = {};
        swprintf(msg, 128, L"Put %zu window%ls back where %ls.", put_back, put_back == 1 ? L"" : L"s",
                 put_back == 1 ? L"it was" : L"they were");
        tray_notify(L"WMStack", msg, false);
    } else {
        notify_hotkey_failures(&cfg, hotkey_failures);
    }

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY || msg.message == WM_WMSTACK_HOTKEY) {
            hooks_begin_work();
            handle_hotkey(msg.wParam);
            hooks_end_work();
            if (msg.message == WM_WMSTACK_HOTKEY && msg.lParam != 0) {
                hooks_repeat_done();
            }
        } else if (msg.message == WM_WMSTACK_IPC) {
            hooks_begin_work();
            ipc_dispatch_request((IpcRequest *)msg.wParam, reload_config_live);
            hooks_end_work();
        } else {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    // Before anything is restored, which empties the workspaces
    hooks_begin_work();
    session_finish();
    hooks_end_work();
    exit_code = 0;

shutdown:
    ipc_shutdown();
    unregister_all_hotkeys();
    config_watcher_stop();
    settings_close();
    editor_close();
    panel_close();
    hooks_shutdown();
    tray_shutdown();
    overlay_shutdown();
    zones_shutdown();
    SetConsoleCtrlHandler(console_ctrl_handler, FALSE);
    SetUnhandledExceptionFilter(nullptr);
    g_main_thread_id = 0;
    desktops_shutdown();

    if (instance_mutex != nullptr) {
        ReleaseMutex(instance_mutex);
        CloseHandle(instance_mutex);
    }

    return exit_code;
}
