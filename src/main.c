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
#include "hooks.h"
#include "overlay.h"
#include "tray.h"
#include "zones.h"

#ifndef WMSTACK_VERSION
#define WMSTACK_VERSION "0.1.0"
#endif

typedef struct {
    HotkeyId    id;
    UINT        modifiers;
    UINT        vk;
    const char *label;
} HotkeyBinding;

// Kernel-level hotkeys complement WH_KEYBOARD_LL (which intercepts Win+Arrows,
// Win+Alt+Arrows, and Win+Alt+1..4 directly before Explorer sees them).
static const HotkeyBinding g_hotkeys[] = {
    { HK_SNAP_LEFT,    MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, VK_LEFT,  "Ctrl+Win+Alt+Left"  },
    { HK_SNAP_RIGHT,   MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, VK_RIGHT, "Ctrl+Win+Alt+Right" },
    { HK_CYCLE_PREV,   MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, VK_UP,    "Ctrl+Win+Alt+Up"    },
    { HK_CYCLE_NEXT,   MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, VK_DOWN,  "Ctrl+Win+Alt+Down"  },
    { HK_CYCLE_LAYOUT, MOD_WIN | MOD_ALT | MOD_NOREPEAT,               'L',      "Win+Alt+L"          },
    { HK_SNAP_ZONE_1,  MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, '1',      "Ctrl+Win+Alt+1"     },
    { HK_SNAP_ZONE_2,  MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, '2',      "Ctrl+Win+Alt+2"     },
    { HK_SNAP_ZONE_3,  MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, '3',      "Ctrl+Win+Alt+3"     },
    { HK_SNAP_ZONE_4,  MOD_CONTROL | MOD_WIN | MOD_ALT | MOD_NOREPEAT, '4',      "Ctrl+Win+Alt+4"     },
    { HK_QUIT,         MOD_WIN | MOD_ALT | MOD_NOREPEAT,               'Q',      "Win+Alt+Q"          },
};

constexpr size_t HOTKEY_COUNT = sizeof(g_hotkeys) / sizeof(g_hotkeys[0]);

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

    config_set_current(&next_cfg);
    zones_apply_config(&next_cfg, false);
    hooks_set_drag_modifier(next_cfg.drag_modifier_vk);
    hooks_set_override_windows_snap(g_cli_keep_win_snap ? false : next_cfg.override_windows_snap);
    overlay_invalidate_cache();

    tray_notify(L"WMStack", L"Configuration reloaded from wmstack.toml.", false);
}

static void register_all_hotkeys(void) {
    for (size_t i = 0; i < HOTKEY_COUNT; i++) {
        const HotkeyBinding *hk = &g_hotkeys[i];
        RegisterHotKey(nullptr, (int)hk->id, hk->modifiers, hk->vk);
    }
}

static void unregister_all_hotkeys(void) {
    for (size_t i = 0; i < HOTKEY_COUNT; i++) {
        UnregisterHotKey(nullptr, (int)g_hotkeys[i].id);
    }
}

static void handle_hotkey(WPARAM hotkey_id) {
    HWND active = GetForegroundWindow();

    switch ((HotkeyId)hotkey_id) {
        case HK_SNAP_LEFT:
            zones_snap_relative(active, -1);
            break;

        case HK_SNAP_RIGHT:
            zones_snap_relative(active, 1);
            break;

        case HK_SNAP_ZONE_1:
        case HK_SNAP_ZONE_2:
        case HK_SNAP_ZONE_3:
        case HK_SNAP_ZONE_4: {
            size_t idx    = (size_t)((int)hotkey_id - (int)HK_SNAP_ZONE_1);
            HMONITOR hmon = zones_get_target_monitor(active);
            zones_add_window(hmon, idx, active);
            break;
        }

        case HK_CYCLE_PREV:
            zones_cycle_active_stack(active, -1);
            break;

        case HK_CYCLE_NEXT:
            zones_cycle_active_stack(active, 1);
            break;

        case HK_CYCLE_LAYOUT: {
            HMONITOR hmon = zones_get_target_monitor(active);
            zones_cycle_layout(hmon);
            overlay_flash_layout(hmon);
            break;
        }

        case HK_QUIT:
            PostQuitMessage(0);
            break;

        case HK_NONE:
        default:
            break;
    }
}

static void print_help(const WMStackConfig *cfg) {
    printf(
        "WMStack v%s (System Tray Window Manager)\n"
        "Config: %ls\n"
        "Controls:\n"
        "  Shift + Drag Window          : Show zone overlay on cursor monitor & drop to stack\n"
        "  Win+Left/Right (or +Alt)     : Snap active window to previous/next zone stack\n"
        "  Win+Up/Down    (or +Alt)     : Cycle stacked windows in active/hovered zone\n"
        "  Win+Alt+1..4 (or +Ctrl)      : Snap active window directly into Zone 1..4\n"
        "  Win+Alt+L                    : Cycle preset & custom TOML layouts & re-snap\n"
        "  Win+Alt+Q / Tray -> Exit     : Restore hidden windows + Windows Snap and quit\n"
        "Options:\n"
        "  --config <path>              : Load a specific wmstack.toml file\n"
        "  --keep-windows-snap          : Do not disable native Windows Snap / Win+Arrows\n"
        "  --version, -v                : Print version and exit\n"
        "  --help, -h                   : Print help and exit\n",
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

    g_main_thread_id = GetCurrentThreadId();

    SetUnhandledExceptionFilter(unhandled_exception_filter);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    atexit(atexit_restore_handler);

    zones_init();
    zones_apply_config(&cfg, true);

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    if (!overlay_init(hinst)) {
        if (instance_mutex != nullptr) CloseHandle(instance_mutex);
        return 1;
    }

    TrayCallbacks tray_cbs = {
        .on_reload_config     = reload_config_live,
        .on_emergency_restore = emergency_restore_all,
    };
    if (!tray_init(hinst, WMSTACK_VERSION, tray_cbs)) {
        overlay_shutdown();
        if (instance_mutex != nullptr) CloseHandle(instance_mutex);
        return 1;
    }

    bool effective_override = g_cli_keep_win_snap ? false : cfg.override_windows_snap;
    if (!hooks_init(effective_override, cfg.drag_modifier_vk)) {
        tray_shutdown();
        overlay_shutdown();
        if (instance_mutex != nullptr) CloseHandle(instance_mutex);
        return 1;
    }

    register_all_hotkeys();

    if (!cfg_ok && cfg_err[0] != '\0') {
        wchar_t werr[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, cfg_err, -1, werr, 256);
        werr[255] = L'\0';
        tray_notify(L"WMStack Config Warning (using defaults)", werr, true);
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

    unregister_all_hotkeys();
    hooks_shutdown();
    tray_shutdown();
    overlay_shutdown();
    emergency_restore_all();

    if (instance_mutex != nullptr) {
        ReleaseMutex(instance_mutex);
        CloseHandle(instance_mutex);
    }

    return 0;
}
