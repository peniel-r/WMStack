#include "tray.h"
#include "config.h"
#include "config_edit.h"
#include "editor.h"
#include "hooks.h"
#include "overlay.h"
#include "panel.h"
#include "resource.h"
#include "settings.h"
#include "zones.h"

#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static const wchar_t *TRAY_CLASS_NAME = L"WMStackTrayServiceClass";
static const wchar_t *RUN_REG_SUBKEY  = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *RUN_REG_VALUE   = L"WMStack";

constexpr UINT WM_TRAY_ICON        = WM_APP + 0x50;
constexpr UINT WM_MENU_COMMAND     = WM_APP + 0x51;
constexpr UINT WM_REFRESH_MONITORS = WM_APP + 0x52;
constexpr UINT TRAY_ICON_ID        = 1;
constexpr UINT_PTR IDT_CFG_WAIT    = 1;
constexpr UINT CFG_DEBOUNCE_MS     = 300;

enum TrayMenuId : UINT {
    IDM_HEADER               = 1000,
    IDM_TOGGLE_SNAP_OVERRIDE = 1001,
    IDM_TOGGLE_AUTOSTART     = 1002,
    IDM_OPEN_CONFIG          = 1003,
    IDM_RELOAD_CONFIG        = 1004,
    IDM_RESTORE_ALL          = 1005,
    IDM_EXIT                 = 1006,
    IDM_EDIT_LAYOUT          = 1007,
    IDM_SETTINGS             = 1008,
    IDM_LAYOUT_BASE          = 2000,
    IDM_WORKSPACE_BASE       = 2100,
};

static HWND          g_tray_hwnd           = nullptr;
static HINSTANCE     g_tray_hinst          = nullptr;
static HICON         g_tray_icon           = nullptr;
static UINT          g_msg_taskbar_created = 0;
static bool          g_icon_added          = false;
static wchar_t       g_version_wide[64]    = L"0.7.0";
static TrayCallbacks g_callbacks           = {};

static HMONITOR      g_menu_monitor        = nullptr; // Where the menu was opened
static bool          g_ignore_button_up    = false;   // Second half of a double-click

// Native menus follow the dark app theme only when asked to, through uxtheme exports that have no
// name. They exist since Windows 10 1809; without them the menu simply stays light.
bool tray_enable_dark_menus(void) {
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW *);
    typedef int(WINAPI * SetPreferredAppModeFn)(int);
    typedef void(WINAPI * FlushMenuThemesFn)(void);
    static SetPreferredAppModeFn set_mode = nullptr;
    static FlushMenuThemesFn     flush    = nullptr;
    static bool                  looked   = false;
    if (!looked) {
        looked = true;
        OSVERSIONINFOW  info = { .dwOSVersionInfoSize = sizeof(info) };
        RtlGetVersionFn get  = (RtlGetVersionFn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        HMODULE uxtheme = (get != nullptr && get(&info) == 0 && info.dwBuildNumber >= 17763)
            ? LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) : nullptr;
        if (uxtheme != nullptr) {
            set_mode = (SetPreferredAppModeFn)(void *)GetProcAddress(uxtheme, MAKEINTRESOURCEA(135));
            flush    = (FlushMenuThemesFn)(void *)GetProcAddress(uxtheme, MAKEINTRESOURCEA(136));
        }
    }
    if (set_mode == nullptr || flush == nullptr) {
        return false;
    }
    set_mode(1); // Allow dark: follow the app theme
    flush();
    return panel_system_uses_dark();
}

static HICON load_tray_icon(void) {
    // The tray shows small icons; pick the closest size from the embedded .ico.
    HICON icon = (HICON)LoadImageW(g_tray_hinst, MAKEINTRESOURCEW(IDI_WMSTACK), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                   LR_DEFAULTCOLOR);
    if (icon == nullptr) {
        icon = LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION);
    }
    return icon;
}

static bool is_autostart_enabled(void) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_SUBKEY, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = RegQueryValueExW(key, RUN_REG_VALUE, nullptr, &type, nullptr, &size);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t));
}

static bool set_autostart_enabled(bool enable) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_SUBKEY, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }

    LONG rc = ERROR_SUCCESS;
    if (enable) {
        wchar_t exe_path[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            RegCloseKey(key);
            return false;
        }
        wchar_t cmd[MAX_PATH + 4] = {};
        swprintf(cmd, MAX_PATH + 4, L"\"%ls\"", exe_path);
        DWORD bytes = (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t));
        rc = RegSetValueExW(key, RUN_REG_VALUE, 0, REG_SZ, (const BYTE *)cmd, bytes);
    } else {
        rc = RegDeleteValueW(key, RUN_REG_VALUE);
        if (rc == ERROR_FILE_NOT_FOUND) {
            rc = ERROR_SUCCESS;
        }
    }

    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

static void add_tray_icon(void) {
    if (g_tray_hwnd == nullptr) {
        return;
    }

    NOTIFYICONDATAW nid = {};
    nid.cbSize           = sizeof(NOTIFYICONDATAW);
    nid.hWnd             = g_tray_hwnd;
    nid.uID              = TRAY_ICON_ID;
    nid.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_ICON;
    nid.hIcon            = g_tray_icon;
    swprintf(nid.szTip, sizeof(nid.szTip) / sizeof(nid.szTip[0]), L"WMStack v%ls", g_version_wide);

    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        g_icon_added = true;
    }
}

static void remove_tray_icon(void) {
    if (!g_icon_added || g_tray_hwnd == nullptr) {
        return;
    }

    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd   = g_tray_hwnd;
    nid.uID    = TRAY_ICON_ID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_icon_added = false;
}

void tray_notify(const wchar_t *title, const wchar_t *message, bool is_error) {
    if (!g_icon_added || g_tray_hwnd == nullptr) {
        return;
    }

    NOTIFYICONDATAW nid = {};
    nid.cbSize      = sizeof(NOTIFYICONDATAW);
    nid.hWnd        = g_tray_hwnd;
    nid.uID         = TRAY_ICON_ID;
    nid.uFlags      = NIF_INFO;
    nid.dwInfoFlags = is_error ? NIIF_ERROR : NIIF_INFO;

    if (title != nullptr) {
        wcsncpy(nid.szInfoTitle, title, 63);
        nid.szInfoTitle[63] = L'\0';
    }
    if (message != nullptr) {
        wcsncpy(nid.szInfo, message, 255);
        nid.szInfo[255] = L'\0';
    }

    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void show_context_menu(void) {
    bool ready = hooks_sync_virtual_desktop();
    bool dark  = tray_enable_dark_menus();
    HBITMAP pictures[MAX_LAYOUTS] = {};
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    wchar_t header[96] = {};
    swprintf(header, 96, L"WMStack v%ls", g_version_wide);
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, IDM_HEADER, header);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // Layout submenu for the monitor currently under the cursor
    HMENU layout_menu = ready ? CreatePopupMenu() : nullptr;
    if (layout_menu != nullptr) {
        POINT pt = {};
        GetCursorPos(&pt);
        g_menu_monitor   = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        LayoutId current = zones_get_layout(g_menu_monitor);
        size_t count     = zones_get_layout_count();
        UINT dpi         = GetDpiForSystem();

        for (size_t i = 0; i < count && i < MAX_LAYOUTS; i++) {
            UINT flags = MF_STRING | ((LayoutId)i == current ? MF_CHECKED : MF_UNCHECKED);
            AppendMenuW(layout_menu, flags, IDM_LAYOUT_BASE + (UINT)i, zones_layout_name((LayoutId)i));
            pictures[i] = panel_create_layout_bitmap((LayoutId)i, MulDiv(28, (int)dpi, 96), MulDiv(18, (int)dpi, 96), dark);
            MENUITEMINFOW item = { .cbSize = sizeof(item), .fMask = MIIM_BITMAP, .hbmpItem = pictures[i] };
            SetMenuItemInfoW(layout_menu, IDM_LAYOUT_BASE + (UINT)i, FALSE, &item);
        }
        AppendMenuW(layout_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(layout_menu, MF_STRING, IDM_EDIT_LAYOUT, L"Edit Layout...");

        AppendMenuW(menu, MF_POPUP, (UINT_PTR)layout_menu, L"Layout (Active Monitor)");
        const MonitorZones *mon = zones_get_monitor(g_menu_monitor);
        HMENU workspace_menu    = mon != nullptr ? CreatePopupMenu() : nullptr;
        for (size_t i = 0; workspace_menu != nullptr && i < MAX_WORKSPACES; i++) {
            bool shown = i == mon->workspace;
            wchar_t label[64] = {};
            swprintf(label, 64, L"Workspace &%zu%ls", i + 1,
                     !shown && zones_workspace_in_use(mon, i) ? L" (has windows)" : L"");
            AppendMenuW(workspace_menu, MF_STRING | (shown ? MF_CHECKED : MF_UNCHECKED), IDM_WORKSPACE_BASE + (UINT)i, label);
        }
        if (workspace_menu != nullptr) {
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)workspace_menu, L"Workspace (Active Monitor)");
        }
    } else if (!ready) {
        AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, L"Layout unavailable (desktop unknown)");
    }

    UINT snap_flags = MF_STRING | (hooks_get_override_windows_snap() ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(menu, snap_flags, IDM_TOGGLE_SNAP_OVERRIDE, L"Override Windows Snap");

    UINT auto_flags = MF_STRING | (is_autostart_enabled() ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(menu, auto_flags, IDM_TOGGLE_AUTOSTART, L"Start with Windows");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    char    chord[64]  = {};
    wchar_t label[96]  = {};
    KeyChord shortcut  = config_get()->keybindings[ACTION_SETTINGS];
    config_format_keychord(shortcut, chord, sizeof(chord));
    swprintf(label, 96, shortcut.bound ? L"Settings\t%hs" : L"Settings", chord);
    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, label);
    AppendMenuW(menu, MF_STRING, IDM_OPEN_CONFIG,   L"Open Config (wmstack.toml)");
    AppendMenuW(menu, MF_STRING, IDM_RELOAD_CONFIG, L"Reload Config");
    AppendMenuW(menu, MF_STRING, IDM_RESTORE_ALL,   L"Restore All Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT,          L"Exit WMStack");

    POINT cursor = {};
    GetCursorPos(&cursor);

    // Required by Win32 shell specification so clicking outside dismisses the popup menu
    SetForegroundWindow(g_tray_hwnd);
    TrackPopupMenuEx(
        menu,
        TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON,
        cursor.x, cursor.y,
        g_tray_hwnd,
        nullptr
    );
    PostMessageW(g_tray_hwnd, WM_NULL, 0, 0);

    DestroyMenu(menu);
    for (size_t i = 0; i < MAX_LAYOUTS; i++) {
        if (pictures[i] != nullptr) {
            DeleteObject(pictures[i]);
        }
    }
}

static void handle_menu_command(UINT cmd_id) {
    bool ready = hooks_sync_virtual_desktop();
    if (cmd_id >= IDM_LAYOUT_BASE && cmd_id < IDM_LAYOUT_BASE + (UINT)MAX_LAYOUTS) {
        if (!ready) {
            return;
        }
        LayoutId selected = (LayoutId)(cmd_id - IDM_LAYOUT_BASE);
        hooks_begin_work();
        zones_set_layout(g_menu_monitor, selected);
        overlay_reveal_selection_border();
        overlay_flash_layout(g_menu_monitor);
        hooks_end_work();
        return;
    }

    if (cmd_id >= IDM_WORKSPACE_BASE && cmd_id < IDM_WORKSPACE_BASE + (UINT)MAX_WORKSPACES) {
        if (ready) {
            hooks_begin_work();
            zones_show_workspace(g_menu_monitor, cmd_id - IDM_WORKSPACE_BASE);
            overlay_show_workspace(g_menu_monitor);
            overlay_reveal_selection_border();
            hooks_end_work();
        }
        return;
    }

    switch (cmd_id) {
        case IDM_TOGGLE_SNAP_OVERRIDE: {
            // Saved, or the next reload would undo it
            bool target   = !hooks_get_override_windows_snap();
            char err[256] = {};
            if (config_edit_set("general.override_windows_snap", target ? "true" : "false", err, sizeof(err))) {
                if (g_callbacks.on_auto_reload_config != nullptr) {
                    g_callbacks.on_auto_reload_config();
                }
            } else {
                wchar_t wide[256] = {};
                MultiByteToWideChar(CP_UTF8, 0, err, -1, wide, 255);
                tray_notify(L"WMStack: changed until the next reload", wide, true);
            }
            hooks_set_override_windows_snap(target); // Also with --keep-windows-snap
            break;
        }

        case IDM_SETTINGS: {
            POINT pt = {};
            GetCursorPos(&pt);
            settings_open(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST));
            break;
        }

        case IDM_TOGGLE_AUTOSTART: {
            bool target = !is_autostart_enabled();
            if (!set_autostart_enabled(target)) {
                tray_notify(L"WMStack", L"Failed to update Windows startup registry entry.", true);
            }
            break;
        }

        case IDM_OPEN_CONFIG: {
            const wchar_t *path = config_get_path();
            if (path != nullptr && path[0] != L'\0') {
                ShellExecuteW(nullptr, L"open", path, nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
        }

        case IDM_RELOAD_CONFIG:
            if (g_callbacks.on_reload_config != nullptr) {
                g_callbacks.on_reload_config();
            }
            break;

        case IDM_RESTORE_ALL:
            session_hold(); // So the next start can still put them back
            restore_all_windows();
            tray_notify(L"WMStack", L"Restored all hidden windows.", false);
            break;

        case IDM_EDIT_LAYOUT:
            if (ready) {
                editor_open(g_menu_monitor);
            }
            break;

        case IDM_EXIT:
            PostQuitMessage(0);
            break;

        default:
            break;
    }
}

static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (g_msg_taskbar_created != 0 && msg == g_msg_taskbar_created) {
        add_tray_icon();
        return 0;
    }

    switch (msg) {
        case WM_TRAY_ICON:
            if ((InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_CALLBACK)) != 0) {
                PostMessageW(hwnd, WM_TRAY_ICON, wparam, lparam);
                return 0;
            }
            switch (LOWORD(lparam)) {
                case WM_RBUTTONUP:
                case WM_CONTEXTMENU:
                    show_context_menu();
                    return 0;

                case WM_LBUTTONUP: {
                    if (g_ignore_button_up) {
                        g_ignore_button_up = false;
                        return 0;
                    }
                    POINT pt = {};
                    // The click itself has just closed an open picker
                    if (!panel_closed_just_now() && hooks_sync_virtual_desktop() && GetCursorPos(&pt)) {
                        panel_show_layouts(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), pt);
                    }
                    return 0;
                }

                case WM_LBUTTONDBLCLK: {
                    g_ignore_button_up = true;
                    panel_close(); // Opened by the first click
                    if (!hooks_sync_virtual_desktop()) {
                        return 0;
                    }
                    POINT pt = {};
                    GetCursorPos(&pt);
                    HMONITOR hmon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
                    hooks_begin_work();
                    zones_cycle_layout(hmon);
                    overlay_reveal_selection_border();
                    overlay_flash_layout(hmon);
                    hooks_end_work();
                    return 0;
                }

                default:
                    break;
            }
            return 0;

        case WM_COMMAND:
            // TrackPopupMenu sends WM_COMMAND synchronously; COM must run after it returns.
            PostMessageW(hwnd, WM_MENU_COMMAND, wparam, 0);
            return 0;

        case WM_MENU_COMMAND:
            if ((InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_CALLBACK)) != 0) {
                PostMessageW(hwnd, WM_MENU_COMMAND, wparam, 0);
            } else {
                handle_menu_command(LOWORD(wparam));
            }
            return 0;

        case WM_DISPLAYCHANGE:
            PostMessageW(hwnd, WM_REFRESH_MONITORS, 0, 0);
            return 0;

        case WM_SETTINGCHANGE:
            // Taskbar moved/resized or auto-hide toggled: refresh cached work areas
            if (wparam == SPI_SETWORKAREA) {
                PostMessageW(hwnd, WM_REFRESH_MONITORS, 0, 0);
                return 0;
            }
            break;

        case WM_REFRESH_MONITORS:
            hooks_begin_work();
            if (hooks_sync_virtual_desktop()) {
                zones_on_display_changed();
                overlay_hide();
                overlay_invalidate_cache();
                overlay_update_selection_border();
            }
            hooks_end_work();
            return 0;

        case WM_WMSTACK_CONFIG_CHANGED:
            // Coalesce multi-step editor saves (write temp + rename) before reloading
            SetTimer(hwnd, IDT_CFG_WAIT, CFG_DEBOUNCE_MS, nullptr);
            return 0;

        case WM_TIMER:
            if (wparam == IDT_CFG_WAIT) {
                KillTimer(hwnd, IDT_CFG_WAIT);
                if (g_callbacks.on_auto_reload_config != nullptr) {
                    g_callbacks.on_auto_reload_config();
                } else if (g_callbacks.on_reload_config != nullptr) {
                    g_callbacks.on_reload_config();
                }
                return 0;
            }
            break;

        case WM_QUERYENDSESSION:
            return TRUE;

        case WM_ENDSESSION:
            if (wparam != 0 && g_callbacks.on_end_session != nullptr) {
                g_callbacks.on_end_session();
            } else if (wparam != 0 && g_callbacks.on_emergency_restore != nullptr) {
                g_callbacks.on_emergency_restore();
            }
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool tray_init(HINSTANCE hinstance, const char *version, TrayCallbacks callbacks) {
    if (g_tray_hwnd != nullptr) {
        return true;
    }

    g_tray_hinst = (hinstance != nullptr) ? hinstance : GetModuleHandleW(nullptr);
    g_callbacks  = callbacks;

    if (version != nullptr && version[0] != '\0') {
        MultiByteToWideChar(CP_UTF8, 0, version, -1, g_version_wide, 64);
        g_version_wide[63] = L'\0';
    }

    g_msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc = {
        .cbSize        = sizeof(WNDCLASSEXW),
        .lpfnWndProc   = tray_wnd_proc,
        .hInstance     = g_tray_hinst,
        .lpszClassName = TRAY_CLASS_NAME,
    };

    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    g_tray_hwnd = CreateWindowExW(
        0,
        TRAY_CLASS_NAME,
        L"WMStack Service",
        WS_OVERLAPPEDWINDOW,
        0, 0, 0, 0,
        nullptr, nullptr, g_tray_hinst, nullptr
    );
    if (g_tray_hwnd == nullptr) {
        return false;
    }
    zones_add_internal_window(g_tray_hwnd);

    g_tray_icon = load_tray_icon();

    add_tray_icon();
    return g_icon_added;
}

void tray_shutdown(void) {
    remove_tray_icon();

    if (g_tray_icon != nullptr) {
        DestroyIcon(g_tray_icon);
        g_tray_icon = nullptr;
    }
    if (g_tray_hwnd != nullptr) {
        zones_remove_internal_window(g_tray_hwnd);
        DestroyWindow(g_tray_hwnd);
        g_tray_hwnd = nullptr;
    }
    if (g_tray_hinst != nullptr) {
        UnregisterClassW(TRAY_CLASS_NAME, g_tray_hinst);
    }
}

HWND tray_get_hwnd(void) {
    return g_tray_hwnd;
}
