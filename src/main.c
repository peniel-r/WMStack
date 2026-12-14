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
#include "hooks.h"
#include "overlay.h"
#include "tray.h"
#include "zones.h"

#ifndef WMSTACK_VERSION
#define WMSTACK_VERSION "0.1.0"
#endif

static DWORD   g_main_thread_id         = 0;
static wchar_t g_explicit_cfg[MAX_PATH] = {};
static bool    g_cli_keep_win_snap      = false;

static void emergency_restore_all(void) {
    restore_all_windows();
    hooks_restore_windows_snap();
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
// Writes a comma-separated list of unexpected failures to `failed` (empty if none).
static void register_fallback_hotkeys(const WMStackConfig *cfg, wchar_t *failed, size_t failed_cap) {
    unregister_all_hotkeys();
    if (failed != nullptr && failed_cap > 0) {
        failed[0] = L'\0';
    }
    if (cfg == nullptr) {
        return;
    }

    size_t used      = 0;
    bool   list_full = false;
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        KeyChord kc = cfg->keybindings[i];
        if (!kc.bound || kc.vk == 0) {
            continue;
        }
        if (RegisterHotKey(nullptr, i, kc.modifiers | MOD_NOREPEAT, kc.vk)) {
            continue;
        }
        DWORD err = GetLastError();

        const char *name = config_action_name((HotkeyAction)i);
        wchar_t line[128] = {};
        swprintf(line, 128, L"WMStack: fallback hotkey for %hs not registered (error %lu)\n",
                 name, err);
        OutputDebugStringW(line);

        if (failed == nullptr || list_full || is_reserved_win_arrow(kc)) {
            continue;
        }
        int n = swprintf(failed + used, failed_cap - used, L"%ls%hs", used > 0 ? L", " : L"", name);
        if (n < 0) {
            failed[used] = L'\0'; // List full; keep what fits but keep registering
            list_full    = true;
            continue;
        }
        used += (size_t)n;
    }
}

static void notify_hotkey_failures(const wchar_t *failed) {
    if (failed == nullptr || failed[0] == L'\0') {
        return;
    }
    wchar_t msg[256] = {};
    swprintf(msg, 256,
             L"In use by Windows or another app: %ls. "
             L"These still work, except while an administrator window is focused.",
             failed);
    tray_notify(L"WMStack: some shortcuts are limited", msg, true);
}

static void reload_config_live(void) {
    WMStackConfig next_cfg = {};
    char err_msg[256]      = {};

    if (!config_load(g_explicit_cfg[0] != L'\0' ? g_explicit_cfg : nullptr,
                     &next_cfg, err_msg, sizeof(err_msg))) {
        wchar_t werr[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, err_msg, -1, werr, 256);
        werr[255] = L'\0';
        tray_notify(L"WMStack Config Error", werr, true);
        return;
    }

    bool was_enabled = config_get()->virtual_desktops;
    if (next_cfg.virtual_desktops && !desktops_init()) {
        tray_notify(L"WMStack Config Error",
                    L"Virtual desktop isolation could not be initialized. Configuration was not changed.", true);
        return;
    }

    hooks_sync_virtual_desktop();
    if (was_enabled != next_cfg.virtual_desktops) {
        hooks_cancel_drag();
        overlay_hide_selection_border();
    }
    config_set_current(&next_cfg);
    zones_apply_config(&next_cfg, false);
    if (!next_cfg.virtual_desktops) {
        desktops_shutdown();
    }
    hooks_set_drag_modifier(next_cfg.drag_modifier_vk);
    hooks_set_override_windows_snap(g_cli_keep_win_snap ? false : next_cfg.override_windows_snap);
    wchar_t failed[160] = {};
    register_fallback_hotkeys(&next_cfg, failed, 160);
    overlay_invalidate_cache();
    overlay_update_selection_border();

    if (failed[0] != L'\0') {
        notify_hotkey_failures(failed);
    } else {
        tray_notify(L"WMStack", L"Configuration reloaded from wmstack.toml.", false);
    }
}

static void handle_hotkey(WPARAM action_id) {
    if (!hooks_sync_virtual_desktop() && action_id != ACTION_QUIT) {
        return;
    }
    HWND active = GetForegroundWindow();

    switch ((HotkeyAction)action_id) {
        case ACTION_MOVE_LEFT:
            zones_move_window_direction(active, -1, 0);
            overlay_update_selection_border();
            break;

        case ACTION_MOVE_RIGHT:
            zones_move_window_direction(active, 1, 0);
            overlay_update_selection_border();
            break;

        case ACTION_MOVE_UP:
            zones_move_window_direction(active, 0, -1);
            overlay_update_selection_border();
            break;

        case ACTION_MOVE_DOWN:
            zones_move_window_direction(active, 0, 1);
            overlay_update_selection_border();
            break;

        case ACTION_SELECT_LEFT:
            zones_select_direction(-1, 0);
            overlay_update_selection_border();
            break;

        case ACTION_SELECT_RIGHT:
            zones_select_direction(1, 0);
            overlay_update_selection_border();
            break;

        case ACTION_SELECT_UP:
            zones_select_direction(0, -1);
            overlay_update_selection_border();
            break;

        case ACTION_SELECT_DOWN:
            zones_select_direction(0, 1);
            overlay_update_selection_border();
            break;

        case ACTION_CYCLE_PREV:
            zones_cycle_active_stack(active, -1);
            overlay_update_selection_border();
            break;

        case ACTION_CYCLE_NEXT:
            zones_cycle_active_stack(active, 1);
            overlay_update_selection_border();
            break;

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
            zones_add_window(hmon, idx, active);
            overlay_update_selection_border();
            break;
        }

        case ACTION_CYCLE_LAYOUT: {
            HMONITOR hmon = zones_get_target_monitor(active);
            zones_cycle_layout(hmon);
            overlay_update_selection_border();
            overlay_flash_layout(hmon);
            break;
        }

        case ACTION_QUIT:
            PostQuitMessage(0);
            break;

        case ACTION_NONE:
        case ACTION_COUNT:
        default:
            break;
    }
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
        "  Win + Alt + Q       : Restore hidden windows + Windows Snap and quit\n"
        "Options:\n"
        "  --config <path>     : Load a specific wmstack.toml file\n"
        "  --keep-windows-snap : Do not disable native Windows Snap / Win+Arrows\n"
        "  --version, -v       : Print version and exit\n"
        "  --help, -h          : Print help and exit\n",
        WMSTACK_VERSION,
        (cfg != nullptr && cfg->config_path[0] != L'\0') ? cfg->config_path : L"(defaults)"
    );
    fflush(stdout);
}

int main(int argc, char *argv[]) {
    bool attached_console = false;
    if (GetConsoleWindow() == nullptr) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE *dummy = nullptr;
            freopen_s(&dummy, "CONOUT$", "w", stdout);
            freopen_s(&dummy, "CONOUT$", "w", stderr);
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
        .on_reload_config     = reload_config_live,
        .on_emergency_restore = emergency_restore_all,
    };
    if (!tray_init(hinst, WMSTACK_VERSION, tray_cbs)) {
        goto shutdown;
    }

    // Apply config & auto-arrange existing windows after internal windows are registered
    hooks_sync_virtual_desktop();
    zones_apply_config(&cfg, true);

    bool effective_override = g_cli_keep_win_snap ? false : cfg.override_windows_snap;
    if (!hooks_init(effective_override, cfg.drag_modifier_vk)) {
        goto shutdown;
    }

    wchar_t hotkey_failures[160] = {};
    register_fallback_hotkeys(&cfg, hotkey_failures, 160);

    // Ensure selection border is shown on the active monitor's selected zone
    if (hooks_sync_virtual_desktop() && !zones_get_selected_zone(nullptr, nullptr, nullptr)) {
        HMONITOR start_mon = zones_get_target_monitor(GetForegroundWindow());
        zones_set_selected_zone(start_mon, 0);
    }
    overlay_update_selection_border();

    if (!cfg_ok && cfg_err[0] != '\0') {
        wchar_t werr[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, cfg_err, -1, werr, 256);
        werr[255] = L'\0';
        tray_notify(L"WMStack Config Warning (using defaults)", werr, true);
    } else if (recovered > 0) {
        wchar_t msg[128] = {};
        swprintf(msg, 128, L"Showed %zu window%ls left hidden when WMStack last stopped unexpectedly.",
                 recovered, recovered == 1 ? L"" : L"s");
        tray_notify(L"WMStack", msg, false);
    } else {
        notify_hotkey_failures(hotkey_failures);
    }

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY || msg.message == WM_WMSTACK_HOTKEY) {
            handle_hotkey(msg.wParam);
        } else {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    exit_code = 0;

shutdown:
    unregister_all_hotkeys();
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
