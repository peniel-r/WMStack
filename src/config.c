#include "config.h"
#include "tomlc17.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static WMStackConfig g_current_config = {};
static bool          g_config_ready   = false;

static const char *DEFAULT_TOML_TEMPLATE =
    "# WMStack Configuration\n"
    "# Saving this file applies it. With watch_config = false, use Reload Config in the tray menu.\n"
    "\n"
    "[general]\n"
    "# Default layout for monitors on startup:\n"
    "#   \"split_50_50\", \"columns_3\", \"main_60_40\", \"grid_2x2\", \"uniwindow\",\n"
    "#   \"master_stack\", \"bsp\" (these two make room for each window you open)\n"
    "#   (or the name of any custom [[layouts]] entry below)\n"
    "default_layout = \"split_50_50\"\n"
    "\n"
    "# Disable native Windows Snap (Aero Snap + Win+Arrows) while WMStack runs\n"
    "override_windows_snap = true\n"
    "\n"
    "# Keep layouts and stacks separate for each Windows Virtual Desktop\n"
    "# Set false for shared layouts/stacks; reload resets stack membership safely\n"
    "virtual_desktops = true\n"
    "\n"
    "# Automatically arrange existing visible windows on startup, layout change, or config reload\n"
    "auto_arrange = true\n"
    "\n"
    "# Automatically reload configuration when wmstack.toml is saved\n"
    "watch_config = true\n"
    "\n"
    "# Remember each monitor's layout across restarts in %APPDATA%\\wmstack\\state.toml\n"
    "remember_layouts = true\n"
    "\n"
    "# Put windows back in their zones, stacks and workspaces when WMStack starts again:\n"
    "#   \"off\", \"running\" (windows that stayed open while WMStack was stopped), or\n"
    "#   \"reopened\" (also windows that apps open again after a sign-out or restart; saves their titles)\n"
    "restore_session = \"off\"\n"
    "# Seconds to wait for reopened windows after the start, with \"reopened\"\n"
    "restore_session_wait = 120\n"
    "\n"
    "# Automatically tile newly opened windows\n"
    "auto_tile_new = true\n"
    "\n"
    "# Animate windows, the border and the zone overlay (also follows Windows' \"Animation effects\")\n"
    "animations = true\n"
    "\n"
    "# Corner radius of the border and overlay: \"auto\" matches Windows, or 0..32\n"
    "corner_radius = \"auto\"\n"
    "\n"
    "# Fallback edge padding in pixels for Uniwindow when [spacing].edge_padding is \"0px\"\n"
    "uniwindow_padding_px = 20\n"
    "\n"
    "# Normalized step (0.01..0.25) when resizing zones from the keyboard\n"
    "resize_step = 0.05\n"
    "\n"
    "# Modifier key held while dragging a window to show the zone overlay:\n"
    "#   \"shift\", \"ctrl\", or \"alt\"\n"
    "drag_modifier = \"shift\"\n"
    "\n"
    "# A tiled window dragged without that key: \"snap_back\", \"float\", or \"ignore\"\n"
    "drag_without_modifier = \"snap_back\"\n"
    "\n"
    "# Inactive windows of a stack: \"hidden\", or \"behind\" the active one, which keeps them in\n"
    "# Alt+Tab and on the taskbar\n"
    "stacked_windows = \"hidden\"\n"
    "\n"
    "# Hide the title bars of tiled windows. Apps that draw their own title bar keep it\n"
    "hide_title_bars = false\n"
    "\n"
    "# Focus the window under the mouse (and select its zone) after resting on it this long\n"
    "focus_follows_mouse = false\n"
    "focus_follows_mouse_delay_ms = 150\n"
    "\n"
    "[spacing]\n"
    "# Space between adjacent zones in pixels (has no effect on Uniwindow)\n"
    "zone_gap_px = 8\n"
    "# Space from the screen edges across layouts: pixels (\"12px\" or 12) or percentage (\"2%\")\n"
    "edge_padding = \"0px\"\n"
    "\n"
    "[selection_border]\n"
    "# Draw a crisp border around the currently selected zone\n"
    "enabled = true\n"
    "# Show the border only after a WMStack action or focus change, then fade it out\n"
    "autohide = false\n"
    "thickness_px = 2\n"
    "# Use \"accent\" for the current Windows accent color, or a hex color like \"#38BDF8\"\n"
    "color = \"accent\"\n"
    "alpha = 255\n"
    "\n"
    "[stack_indicator]\n"
    "# Show a subtle indicator when cycling a stack or stacking a new window\n"
    "enabled  = true\n"
    "# false keeps it on the selected zone; tabs can be clicked\n"
    "autohide = true\n"
    "style    = \"pill\"        # \"pill\" | \"tabs\"\n"
    "position = \"left\"        # \"left\" | \"right\" | \"top-left\" | \"top-right\" | \"bottom-left\" | \"bottom-right\"\n"
    "\n"
    "[keybindings]\n"
    "# Format: Modifier+...+Key (Win, Alt, Ctrl, Shift + key name, or \"none\" to unbind)\n"
    "move_left    = \"Win+Left\"\n"
    "move_right   = \"Win+Right\"\n"
    "move_up      = \"Win+Up\"\n"
    "move_down    = \"Win+Down\"\n"
    "select_left  = \"Win+Alt+Left\"\n"
    "select_right = \"Win+Alt+Right\"\n"
    "select_up    = \"Win+Alt+Up\"\n"
    "select_down  = \"Win+Alt+Down\"\n"
    "cycle_prev   = \"Win+PgUp\"\n"
    "cycle_next   = \"Win+PgDn\"\n"
    "cycle_layout = \"Win+Alt+L\"\n"
    "snap_zone_1  = \"Win+Alt+1\"\n"
    "snap_zone_2  = \"Win+Alt+2\"\n"
    "snap_zone_3  = \"Win+Alt+3\"\n"
    "snap_zone_4  = \"Win+Alt+4\"\n"
    "snap_zone_5  = \"Win+Alt+5\"\n"
    "snap_zone_6  = \"Win+Alt+6\"\n"
    "snap_zone_7  = \"Win+Alt+7\"\n"
    "snap_zone_8       = \"Win+Alt+8\"\n"
    "toggle_float      = \"Win+Alt+F\"\n"
    "toggle_fullscreen = \"Win+Alt+Enter\"\n"
    "grow_left         = \"Win+Alt+Shift+Left\"\n"
    "grow_right        = \"Win+Alt+Shift+Right\"\n"
    "grow_up           = \"Win+Alt+Shift+Up\"\n"
    "grow_down         = \"Win+Alt+Shift+Down\"\n"
    "shrink_left       = \"Win+Alt+Ctrl+Shift+Left\"\n"
    "shrink_right      = \"Win+Alt+Ctrl+Shift+Right\"\n"
    "shrink_up         = \"Win+Alt+Ctrl+Shift+Up\"\n"
    "shrink_down       = \"Win+Alt+Ctrl+Shift+Down\"\n"
    "reset_layout      = \"Win+Alt+R\"\n"
    "swap_left         = \"Win+Alt+Ctrl+Left\"\n"
    "swap_right        = \"Win+Alt+Ctrl+Right\"\n"
    "swap_up           = \"Win+Alt+Ctrl+Up\"\n"
    "swap_down         = \"Win+Alt+Ctrl+Down\"\n"
    "last_window       = \"Win+Alt+Backspace\"\n"
    "stack_picker      = \"Win+Alt+S\"\n"
    "edit_layout       = \"Win+Alt+E\"\n"
    "settings          = \"Win+Alt+,\"\n"
    "quit              = \"Win+Alt+Q\"\n"
    "# These have no shortcut until you choose one, e.g. \"Win+Alt+W\"\n"
    "close_window         = \"none\"\n"
    "minimize_window      = \"none\"\n"
    "toggle_maximize      = \"none\"\n"
    "toggle_always_on_top = \"none\"\n"
    "toggle_title_bar     = \"none\"\n"
    "send_to_next_monitor = \"none\"\n"
    "send_to_prev_monitor = \"none\"\n"
    "# Workspaces of the focused monitor: 1 to 9, each with its own windows and layout\n"
    "workspace_1 = \"none\"\n"
    "workspace_2 = \"none\"\n"
    "workspace_3 = \"none\"\n"
    "workspace_4 = \"none\"\n"
    "workspace_5 = \"none\"\n"
    "workspace_6 = \"none\"\n"
    "workspace_7 = \"none\"\n"
    "workspace_8 = \"none\"\n"
    "workspace_9 = \"none\"\n"
    "next_workspace = \"none\"      # The next one that has windows\n"
    "prev_workspace = \"none\"\n"
    "last_workspace = \"none\"      # Back to the one before\n"
    "# Send the focused window to a workspace without going there\n"
    "send_to_workspace_1 = \"none\"\n"
    "send_to_workspace_2 = \"none\"\n"
    "send_to_workspace_3 = \"none\"\n"
    "send_to_workspace_4 = \"none\"\n"
    "send_to_workspace_5 = \"none\"\n"
    "send_to_workspace_6 = \"none\"\n"
    "send_to_workspace_7 = \"none\"\n"
    "send_to_workspace_8 = \"none\"\n"
    "send_to_workspace_9 = \"none\"\n"
    "\n"
    "[exclusions]\n"
    "# Automatically exclude Windows dialogs, popups, tooltips, and flyouts\n"
    "exclude_dialogs = true\n"
    "# Exclude by executable filename (case-insensitive), e.g. [\"Taskmgr.exe\", \"SnippingTool.exe\"]\n"
    "processes = []\n"
    "# Exclude by Win32 window class name (case-insensitive)\n"
    "classes = []\n"
    "# Exclude by window title substring (case-insensitive), e.g. [\"Picture-in-Picture\"]\n"
    "titles = []\n"
    "\n"
    "[overlay]\n"
    "# Duration (ms) to briefly preview a layout after switching\n"
    "flash_duration_ms = 850\n"
    "# Card inset margin (96-DPI scaled px) for zero-padding layouts\n"
    "card_margin_px = 7\n"
    "# Zone preview colors (#RRGGBB, or \"accent\" for the active ones) and opacity (0..255)\n"
    "inactive_fill   = \"#141A24\"\n"
    "inactive_alpha  = 108\n"
    "inactive_border = \"#738AA8\"\n"
    "active_fill     = \"accent\"\n"
    "active_alpha    = 158\n"
    "active_border   = \"accent\"\n"
    "\n"
    "# Example custom layout (uncomment to add to the layout cycle):\n"
    "# [[layouts]]\n"
    "# name = \"Ultrawide Focus\"\n"
    "# zones = [\n"
    "#   { x = 0.0,  y = 0.0, w = 0.25, h = 1.0, padding_px = 0 },\n"
    "#   { x = 0.25, y = 0.0, w = 0.50, h = 1.0, padding_px = 0 },\n"
    "#   { x = 0.75, y = 0.0, w = 0.25, h = 1.0, padding_px = 0 },\n"
    "# ]\n"
    "\n"
    "# Example per-app placement rule:\n"
    "# [[rules]]\n"
    "# process = \"Code.exe\"      # match on process / class / title (case-insensitive)\n"
    "# zone    = 1               # 1-based zone index, optional\n"
    "# monitor = 1               # 1-based monitor index, optional\n"
    "# layout  = \"main_60_40\"    # switch that monitor to this layout first, optional\n"
    "# float   = false           # true = never tile, optional\n"
    "# hide_title_bar = true     # while tiled; overrides hide_title_bars for this app, optional\n";

static void set_error(char *buf, size_t cap, const char *msg) {
    if (buf == nullptr || cap == 0) {
        return;
    }
    snprintf(buf, cap, "%s", (msg != nullptr) ? msg : "");
}

static bool file_exists_w(const wchar_t *path) {
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static bool ensure_parent_dir_exists(const wchar_t *file_path) {
    wchar_t dir[MAX_PATH] = {};
    wcsncpy(dir, file_path, MAX_PATH - 1);
    dir[MAX_PATH - 1] = L'\0';

    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash == nullptr) {
        slash = wcsrchr(dir, L'/');
    }
    if (slash == nullptr) {
        return true;
    }
    *slash = L'\0';

    if (dir[0] == L'\0') {
        return true;
    }
    if (CreateDirectoryW(dir, nullptr) != 0) {
        return true;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool write_default_config_file(const wchar_t *path) {
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    if (!ensure_parent_dir_exists(path)) {
        return false;
    }

    FILE *fp = _wfopen(path, L"wb");
    if (fp == nullptr) {
        return false;
    }

    size_t len     = strlen(DEFAULT_TOML_TEMPLATE);
    size_t written = fwrite(DEFAULT_TOML_TEMPLATE, 1, len, fp);
    fclose(fp);
    return written == len;
}

static bool resolve_config_path(const wchar_t *explicit_path, wchar_t *out_path, size_t out_cap) {
    if (out_path == nullptr || out_cap == 0) {
        return false;
    }
    out_path[0] = L'\0';

    if (explicit_path != nullptr && explicit_path[0] != L'\0') {
        wcsncpy(out_path, explicit_path, out_cap - 1);
        out_path[out_cap - 1] = L'\0';
        return true;
    }

    wchar_t exe_dir[MAX_PATH] = {};
    DWORD exe_len = GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    if (exe_len > 0 && exe_len < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe_dir, L'\\');
        if (slash != nullptr) {
            *slash = L'\0';
            wchar_t candidate[MAX_PATH] = {};
            if (swprintf(candidate, MAX_PATH, L"%ls\\wmstack.toml", exe_dir) > 0 &&
                file_exists_w(candidate)) {
                wcsncpy(out_path, candidate, out_cap - 1);
                out_path[out_cap - 1] = L'\0';
                return true;
            }
        }
    }

    wchar_t appdata[MAX_PATH] = {};
    DWORD appdata_len = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    wchar_t primary_path[MAX_PATH] = {};
    if (appdata_len > 0 && appdata_len < MAX_PATH) {
        if (swprintf(primary_path, MAX_PATH, L"%ls\\wmstack\\wmstack.toml", appdata) > 0 &&
            file_exists_w(primary_path)) {
            wcsncpy(out_path, primary_path, out_cap - 1);
            out_path[out_cap - 1] = L'\0';
            return true;
        }
    }

    wchar_t profile[MAX_PATH] = {};
    DWORD profile_len = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    if (profile_len > 0 && profile_len < MAX_PATH) {
        wchar_t xdg_path[MAX_PATH] = {};
        if (swprintf(xdg_path, MAX_PATH, L"%ls\\.config\\wmstack\\wmstack.toml", profile) > 0 &&
            file_exists_w(xdg_path)) {
            wcsncpy(out_path, xdg_path, out_cap - 1);
            out_path[out_cap - 1] = L'\0';
            return true;
        }
    }

    if (primary_path[0] != L'\0') {
        wcsncpy(out_path, primary_path, out_cap - 1);
        out_path[out_cap - 1] = L'\0';
        return true;
    }

    if (exe_dir[0] != L'\0') {
        swprintf(out_path, out_cap, L"%ls\\wmstack.toml", exe_dir);
        return true;
    }

    return false;
}

static bool ascii_iequals(const char *a, const char *b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool parse_hex_rgb(const char *str, uint8_t *out_r, uint8_t *out_g, uint8_t *out_b) {
    if (str == nullptr) {
        return false;
    }
    if (str[0] == '#') {
        str++;
    }
    if (strlen(str) != 6) {
        return false;
    }

    int nibbles[6] = {};
    for (size_t i = 0; i < 6; i++) {
        nibbles[i] = hex_nibble(str[i]);
        if (nibbles[i] < 0) {
            return false;
        }
    }

    *out_r = (uint8_t)((nibbles[0] << 4) | nibbles[1]);
    *out_g = (uint8_t)((nibbles[2] << 4) | nibbles[3]);
    *out_b = (uint8_t)((nibbles[4] << 4) | nibbles[5]);
    return true;
}

static bool read_toml_number(toml_datum_t datum, double *out_val) {
    if (datum.type == TOML_FP64) {
        *out_val = datum.u.fp64;
        return true;
    }
    if (datum.type == TOML_INT64) {
        *out_val = (double)datum.u.int64;
        return true;
    }
    return false;
}

static uint8_t clamp_u8(int64_t val) {
    if (val < 0) return 0;
    if (val > 255) return 255;
    return (uint8_t)val;
}

static UINT parse_vk_token(const char *tok) {
    if (tok == nullptr || tok[0] == '\0') {
        return 0;
    }

    if (tok[1] == '\0') {
        unsigned char c = (unsigned char)tok[0];
        if (c >= 'a' && c <= 'z') return (UINT)toupper(c);
        if (c >= 'A' && c <= 'Z') return (UINT)c;
        if (c >= '0' && c <= '9') return (UINT)c;
        switch (c) {
            case '[': return VK_OEM_4;
            case ']': return VK_OEM_6;
            case ';': return VK_OEM_1;
            case '\'': return VK_OEM_7;
            case ',': return VK_OEM_COMMA;
            case '.': return VK_OEM_PERIOD;
            case '/': return VK_OEM_2;
            case '\\': return VK_OEM_5;
            case '-': return VK_OEM_MINUS;
            case '=': return VK_OEM_PLUS;
            case '`': return VK_OEM_3;
            default:  return 0;
        }
    }

    if (ascii_iequals(tok, "left"))   return VK_LEFT;
    if (ascii_iequals(tok, "right"))  return VK_RIGHT;
    if (ascii_iequals(tok, "up"))     return VK_UP;
    if (ascii_iequals(tok, "down"))   return VK_DOWN;
    if (ascii_iequals(tok, "pgup") || ascii_iequals(tok, "pageup") || ascii_iequals(tok, "page_up") || ascii_iequals(tok, "prior")) {
        return VK_PRIOR;
    }
    if (ascii_iequals(tok, "pgdn") || ascii_iequals(tok, "pagedown") || ascii_iequals(tok, "page_down") || ascii_iequals(tok, "next")) {
        return VK_NEXT;
    }
    if (ascii_iequals(tok, "home"))      return VK_HOME;
    if (ascii_iequals(tok, "end"))       return VK_END;
    if (ascii_iequals(tok, "insert") || ascii_iequals(tok, "ins")) return VK_INSERT;
    if (ascii_iequals(tok, "delete") || ascii_iequals(tok, "del")) return VK_DELETE;
    if (ascii_iequals(tok, "space"))     return VK_SPACE;
    if (ascii_iequals(tok, "tab"))       return VK_TAB;
    if (ascii_iequals(tok, "enter") || ascii_iequals(tok, "return")) return VK_RETURN;
    if (ascii_iequals(tok, "esc") || ascii_iequals(tok, "escape"))   return VK_ESCAPE;
    if (ascii_iequals(tok, "backspace") || ascii_iequals(tok, "back")) return VK_BACK;

    if ((tok[0] == 'f' || tok[0] == 'F') && isdigit((unsigned char)tok[1])) {
        char *end = nullptr;
        long fnum = strtol(tok + 1, &end, 10);
        if (end != nullptr && *end == '\0' && fnum >= 1 && fnum <= 24) {
            return (UINT)(VK_F1 + (fnum - 1));
        }
    }

    return 0;
}

bool config_parse_keychord(const char *str, KeyChord *out_chord) {
    if (out_chord == nullptr) {
        return false;
    }
    *out_chord = (KeyChord){};

    if (str == nullptr) {
        return false;
    }

    while (*str != '\0' && isspace((unsigned char)*str)) {
        str++;
    }
    if (*str == '\0' || ascii_iequals(str, "none") || ascii_iequals(str, "unbound")) {
        return true; // Explicitly unbound
    }

    UINT mods = 0;
    UINT vk   = 0;

    char copy[128] = {};
    snprintf(copy, sizeof(copy), "%s", str);

    char *p = copy;
    while (*p != '\0') {
        char *plus = strchr(p, '+');
        if (plus != nullptr) {
            *plus = '\0';
        }

        // Trim whitespace around token
        while (*p != '\0' && isspace((unsigned char)*p)) {
            p++;
        }
        size_t len = strlen(p);
        while (len > 0 && isspace((unsigned char)p[len - 1])) {
            p[--len] = '\0';
        }

        if (len > 0) {
            if (ascii_iequals(p, "win") || ascii_iequals(p, "super") || ascii_iequals(p, "meta")) {
                mods |= MOD_WIN;
            } else if (ascii_iequals(p, "alt") || ascii_iequals(p, "menu")) {
                mods |= MOD_ALT;
            } else if (ascii_iequals(p, "ctrl") || ascii_iequals(p, "control")) {
                mods |= MOD_CONTROL;
            } else if (ascii_iequals(p, "shift")) {
                mods |= MOD_SHIFT;
            } else {
                UINT parsed = parse_vk_token(p);
                if (parsed == 0 || vk != 0) {
                    return false;
                }
                vk = parsed;
            }
        }

        if (plus == nullptr) {
            break;
        }
        p = plus + 1;
    }

    if (vk == 0) {
        return false;
    }

    out_chord->modifiers = mods;
    out_chord->vk        = vk;
    out_chord->bound     = true;
    return true;
}

bool config_format_keychord(KeyChord chord, char *out, size_t cap) {
    static const char *const NAMED[] = {
        "Left", "Right", "Up", "Down", "PgUp", "PgDn", "Home", "End", "Insert", "Delete", "Space", "Tab", "Enter",
        "Escape", "Backspace", "[", "]", ";", "'", ",", ".", "/", "\\", "-", "=", "`",
    };
    if (!chord.bound) {
        snprintf(out, cap, "none");
        return true;
    }
    char key[16] = {};
    if ((chord.vk >= 'A' && chord.vk <= 'Z') || (chord.vk >= '0' && chord.vk <= '9')) {
        key[0] = (char)chord.vk;
    } else if (chord.vk >= VK_F1 && chord.vk <= VK_F24) {
        snprintf(key, sizeof(key), "F%u", chord.vk - VK_F1 + 1);
    }
    for (size_t i = 0; key[0] == '\0' && i < sizeof(NAMED) / sizeof(NAMED[0]); i++) {
        if (parse_vk_token(NAMED[i]) == chord.vk) {
            snprintf(key, sizeof(key), "%s", NAMED[i]);
        }
    }
    snprintf(out, cap, "%s%s%s%s%s", chord.modifiers & MOD_WIN ? "Win+" : "", chord.modifiers & MOD_ALT ? "Alt+" : "",
             chord.modifiers & MOD_CONTROL ? "Ctrl+" : "", chord.modifiers & MOD_SHIFT ? "Shift+" : "", key);
    return key[0] != '\0';
}

void config_set_defaults(WMStackConfig *cfg) {
    if (cfg == nullptr) {
        return;
    }

    *cfg = (WMStackConfig){
        .default_layout         = "split_50_50",
        .override_windows_snap  = true,
        .virtual_desktops       = true,
        .auto_arrange           = true,
        .watch_config           = true,
        .remember_layouts       = true,
        .restore_session        = RESTORE_SESSION_OFF,
        .restore_session_wait_s = 120,
        .auto_tile_new          = true,
        .animations             = true,
        .corner_radius          = -1,
        .uniwindow_padding_px   = 20,
        .resize_step            = 0.05,
        .drag_modifier_vk       = VK_SHIFT,
        .focus_follows_mouse    = false,
        .focus_follows_mouse_delay_ms = 150,
        .overlay_flash_ms       = 850,
        .overlay_card_margin_px = 7,
        .inactive_fill          = { 20, 26, 36, 108 },
        .inactive_border        = { 115, 138, 168, 185 },
        .active_fill            = { 12, 112, 212, 158 },
        .active_border          = { 102, 208, 255, 248 },
        .active_fill_accent     = true,
        .active_border_accent   = true,
        .spacing                = {
            .zone_gap_px  = 8,
            .edge_padding = { .value = 0.0, .is_percent = false, .specified = false },
        },
        .selection_border       = {
            .enabled          = true,
            .autohide         = false,
            .thickness_px     = 2,
            .use_accent_color = true,
            .custom_color     = { 0, 120, 215, 255 },
            .alpha            = 255,
        },
        .stack_indicator        = {
            .enabled  = true,
            .autohide = true,
            .style    = STACK_STYLE_PILL,
            .position = STACK_POS_LEFT,
        },
        .exclusions             = {
            .exclude_dialogs = true,
        },
        .custom_layout_count    = 0,
    };

    cfg->keybindings[ACTION_MOVE_LEFT]    = (KeyChord){ MOD_WIN,           VK_LEFT,  true };
    cfg->keybindings[ACTION_MOVE_RIGHT]   = (KeyChord){ MOD_WIN,           VK_RIGHT, true };
    cfg->keybindings[ACTION_MOVE_UP]      = (KeyChord){ MOD_WIN,           VK_UP,    true };
    cfg->keybindings[ACTION_MOVE_DOWN]    = (KeyChord){ MOD_WIN,           VK_DOWN,  true };
    cfg->keybindings[ACTION_SELECT_LEFT]  = (KeyChord){ MOD_WIN | MOD_ALT, VK_LEFT,  true };
    cfg->keybindings[ACTION_SELECT_RIGHT] = (KeyChord){ MOD_WIN | MOD_ALT, VK_RIGHT, true };
    cfg->keybindings[ACTION_SELECT_UP]    = (KeyChord){ MOD_WIN | MOD_ALT, VK_UP,    true };
    cfg->keybindings[ACTION_SELECT_DOWN]  = (KeyChord){ MOD_WIN | MOD_ALT, VK_DOWN,  true };
    cfg->keybindings[ACTION_CYCLE_PREV]   = (KeyChord){ MOD_WIN,           VK_PRIOR, true };
    cfg->keybindings[ACTION_CYCLE_NEXT]   = (KeyChord){ MOD_WIN,           VK_NEXT,  true };
    cfg->keybindings[ACTION_CYCLE_LAYOUT] = (KeyChord){ MOD_WIN | MOD_ALT, 'L',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_1]  = (KeyChord){ MOD_WIN | MOD_ALT, '1',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_2]  = (KeyChord){ MOD_WIN | MOD_ALT, '2',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_3]  = (KeyChord){ MOD_WIN | MOD_ALT, '3',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_4]  = (KeyChord){ MOD_WIN | MOD_ALT, '4',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_5]  = (KeyChord){ MOD_WIN | MOD_ALT, '5',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_6]  = (KeyChord){ MOD_WIN | MOD_ALT, '6',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_7]  = (KeyChord){ MOD_WIN | MOD_ALT, '7',      true };
    cfg->keybindings[ACTION_SNAP_ZONE_8]       = (KeyChord){ MOD_WIN | MOD_ALT, '8',       true };
    cfg->keybindings[ACTION_TOGGLE_FLOAT]      = (KeyChord){ MOD_WIN | MOD_ALT,                          'F',       true };
    cfg->keybindings[ACTION_TOGGLE_FULLSCREEN] = (KeyChord){ MOD_WIN | MOD_ALT,                          VK_RETURN, true };
    cfg->keybindings[ACTION_GROW_LEFT]         = (KeyChord){ MOD_WIN | MOD_ALT | MOD_SHIFT,              VK_LEFT,   true };
    cfg->keybindings[ACTION_GROW_RIGHT]        = (KeyChord){ MOD_WIN | MOD_ALT | MOD_SHIFT,              VK_RIGHT,  true };
    cfg->keybindings[ACTION_GROW_UP]           = (KeyChord){ MOD_WIN | MOD_ALT | MOD_SHIFT,              VK_UP,     true };
    cfg->keybindings[ACTION_GROW_DOWN]         = (KeyChord){ MOD_WIN | MOD_ALT | MOD_SHIFT,              VK_DOWN,   true };
    cfg->keybindings[ACTION_SHRINK_LEFT]       = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL | MOD_SHIFT, VK_LEFT,  true };
    cfg->keybindings[ACTION_SHRINK_RIGHT]      = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL | MOD_SHIFT, VK_RIGHT, true };
    cfg->keybindings[ACTION_SHRINK_UP]         = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL | MOD_SHIFT, VK_UP,    true };
    cfg->keybindings[ACTION_SHRINK_DOWN]       = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL | MOD_SHIFT, VK_DOWN,  true };
    cfg->keybindings[ACTION_SWAP_LEFT]         = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL,            VK_LEFT,   true };
    cfg->keybindings[ACTION_SWAP_RIGHT]        = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL,            VK_RIGHT,  true };
    cfg->keybindings[ACTION_SWAP_UP]           = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL,            VK_UP,     true };
    cfg->keybindings[ACTION_SWAP_DOWN]         = (KeyChord){ MOD_WIN | MOD_ALT | MOD_CONTROL,            VK_DOWN,   true };
    cfg->keybindings[ACTION_LAST_WINDOW]       = (KeyChord){ MOD_WIN | MOD_ALT,                          VK_BACK,   true };
    cfg->keybindings[ACTION_STACK_PICKER]      = (KeyChord){ MOD_WIN | MOD_ALT,                          'S',       true };
    cfg->keybindings[ACTION_EDIT_LAYOUT]       = (KeyChord){ MOD_WIN | MOD_ALT,                          'E',       true };
    cfg->keybindings[ACTION_SETTINGS]          = (KeyChord){ MOD_WIN | MOD_ALT,                          VK_OEM_COMMA, true };
    cfg->keybindings[ACTION_RESET_LAYOUT]      = (KeyChord){ MOD_WIN | MOD_ALT,                          'R',       true };
    cfg->keybindings[ACTION_QUIT]              = (KeyChord){ MOD_WIN | MOD_ALT,                          'Q',       true };
}

static void parse_general_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t d = toml_seek(root, "general.default_layout");
    if (d.type == TOML_STRING && d.u.s != nullptr && d.u.s[0] != '\0') {
        snprintf(cfg->default_layout, sizeof(cfg->default_layout), "%s", d.u.s);
    }

    d = toml_seek(root, "general.override_windows_snap");
    if (d.type == TOML_BOOLEAN) {
        cfg->override_windows_snap = d.u.boolean;
    }

    d = toml_seek(root, "general.virtual_desktops");
    if (d.type == TOML_BOOLEAN) {
        cfg->virtual_desktops = d.u.boolean;
    }

    d = toml_seek(root, "general.auto_arrange");
    if (d.type == TOML_BOOLEAN) {
        cfg->auto_arrange = d.u.boolean;
    }

    d = toml_seek(root, "general.watch_config");
    if (d.type == TOML_BOOLEAN) {
        cfg->watch_config = d.u.boolean;
    }

    d = toml_seek(root, "general.remember_layouts");
    if (d.type == TOML_BOOLEAN) {
        cfg->remember_layouts = d.u.boolean;
    }

    d = toml_seek(root, "general.restore_session");
    if (d.type == TOML_STRING && d.u.s != nullptr) {
        if (ascii_iequals(d.u.s, "off")) {
            cfg->restore_session = RESTORE_SESSION_OFF;
        } else if (ascii_iequals(d.u.s, "running")) {
            cfg->restore_session = RESTORE_SESSION_RUNNING;
        } else if (ascii_iequals(d.u.s, "reopened")) {
            cfg->restore_session = RESTORE_SESSION_REOPENED;
        }
    } else if (d.type == TOML_BOOLEAN) {
        cfg->restore_session = d.u.boolean ? RESTORE_SESSION_RUNNING : RESTORE_SESSION_OFF;
    }

    d = toml_seek(root, "general.restore_session_wait");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= CONFIG_MAX_RESTORE_WAIT_S) {
        cfg->restore_session_wait_s = (UINT)d.u.int64;
    }

    d = toml_seek(root, "general.auto_tile_new");
    if (d.type == TOML_BOOLEAN) {
        cfg->auto_tile_new = d.u.boolean;
    }

    d = toml_seek(root, "general.animations");
    if (d.type == TOML_BOOLEAN) {
        cfg->animations = d.u.boolean;
    }

    d = toml_seek(root, "general.corner_radius");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= 32) {
        cfg->corner_radius = (int)d.u.int64;
    }

    d = toml_seek(root, "general.uniwindow_padding_px");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= 400) {
        cfg->uniwindow_padding_px = (LONG)d.u.int64;
    }

    d = toml_seek(root, "general.resize_step");
    if (d.type == TOML_FP64 && d.u.fp64 >= 0.01 && d.u.fp64 <= 0.25) {
        cfg->resize_step = d.u.fp64;
    }

    d = toml_seek(root, "general.hide_title_bars");
    if (d.type == TOML_BOOLEAN) {
        cfg->hide_title_bars = d.u.boolean;
    }

    d = toml_seek(root, "general.focus_follows_mouse");
    if (d.type == TOML_BOOLEAN) {
        cfg->focus_follows_mouse = d.u.boolean;
    }

    d = toml_seek(root, "general.focus_follows_mouse_delay_ms");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= 2000) {
        cfg->focus_follows_mouse_delay_ms = (UINT)d.u.int64;
    }

    d = toml_seek(root, "general.drag_modifier");
    if (d.type == TOML_STRING && d.u.s != nullptr) {
        if (ascii_iequals(d.u.s, "shift")) {
            cfg->drag_modifier_vk = VK_SHIFT;
        } else if (ascii_iequals(d.u.s, "ctrl") || ascii_iequals(d.u.s, "control")) {
            cfg->drag_modifier_vk = VK_CONTROL;
        } else if (ascii_iequals(d.u.s, "alt") || ascii_iequals(d.u.s, "menu")) {
            cfg->drag_modifier_vk = VK_MENU;
        }
    }

    d = toml_seek(root, "general.drag_without_modifier");
    if (d.type == TOML_STRING) {
        if (ascii_iequals(d.u.s, "snap_back")) {
            cfg->drag_release = DRAG_RELEASE_SNAP_BACK;
        } else if (ascii_iequals(d.u.s, "float")) {
            cfg->drag_release = DRAG_RELEASE_FLOAT;
        } else if (ascii_iequals(d.u.s, "ignore")) {
            cfg->drag_release = DRAG_RELEASE_IGNORE;
        }
    }

    d = toml_seek(root, "general.stacked_windows");
    if (d.type == TOML_STRING) {
        cfg->stack_behind = ascii_iequals(d.u.s, "behind");
    }
}

static bool parse_edge_padding_value(toml_datum_t d, ConfigEdgePadding *out) {
    if (out == nullptr) {
        return false;
    }

    if (d.type == TOML_INT64) {
        if (d.u.int64 < 0 || d.u.int64 > 500) {
            return false;
        }
        out->value      = (double)d.u.int64;
        out->is_percent = false;
        out->specified  = true;
        return true;
    }

    if (d.type == TOML_FP64) {
        if (d.u.fp64 < 0.0 || d.u.fp64 > 500.0) {
            return false;
        }
        out->value      = d.u.fp64;
        out->is_percent = false;
        out->specified  = true;
        return true;
    }

    if (d.type != TOML_STRING || d.u.s == nullptr) {
        return false;
    }

    const char *p = d.u.s;
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }
    if (*p == '\0') {
        return false;
    }

    char *end  = nullptr;
    double val = strtod(p, &end);
    if (end == p) {
        return false;
    }

    while (*end != '\0' && isspace((unsigned char)*end)) {
        end++;
    }

    if (*end == '%') {
        end++;
        while (*end != '\0' && isspace((unsigned char)*end)) {
            end++;
        }
        if (*end != '\0' || val < 0.0 || val > 45.0) {
            return false;
        }
        out->value      = val;
        out->is_percent = true;
        out->specified  = true;
        return true;
    }

    if (*end == '\0' || ascii_iequals(end, "px")) {
        if (val < 0.0 || val > 500.0) {
            return false;
        }
        out->value      = val;
        out->is_percent = false;
        out->specified  = true;
        return true;
    }

    return false;
}

static void parse_spacing_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t d = toml_seek(root, "spacing.zone_gap_px");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= 200) {
        cfg->spacing.zone_gap_px = (LONG)d.u.int64;
    }

    d = toml_seek(root, "spacing.edge_padding");
    if (d.type != TOML_UNKNOWN) {
        ConfigEdgePadding parsed = {};
        if (parse_edge_padding_value(d, &parsed)) {
            cfg->spacing.edge_padding = parsed;
        }
    }
}

static void parse_selection_border_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t d = toml_seek(root, "selection_border.enabled");
    if (d.type == TOML_BOOLEAN) {
        cfg->selection_border.enabled = d.u.boolean;
    }

    d = toml_seek(root, "selection_border.autohide");
    if (d.type == TOML_BOOLEAN) {
        cfg->selection_border.autohide = d.u.boolean;
    }

    d = toml_seek(root, "selection_border.thickness_px");
    if (d.type == TOML_INT64 && d.u.int64 >= 1 && d.u.int64 <= 16) {
        cfg->selection_border.thickness_px = (int)d.u.int64;
    }

    d = toml_seek(root, "selection_border.color");
    if (d.type == TOML_STRING && d.u.s != nullptr) {
        if (ascii_iequals(d.u.s, "accent") || ascii_iequals(d.u.s, "system")) {
            cfg->selection_border.use_accent_color = true;
        } else if (parse_hex_rgb(d.u.s,
                                 &cfg->selection_border.custom_color.r,
                                 &cfg->selection_border.custom_color.g,
                                 &cfg->selection_border.custom_color.b)) {
            cfg->selection_border.use_accent_color = false;
        }
    }

    d = toml_seek(root, "selection_border.alpha");
    if (d.type == TOML_INT64) {
        cfg->selection_border.alpha = clamp_u8(d.u.int64);
    }
}

static void parse_stack_indicator_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t d = toml_seek(root, "stack_indicator.enabled");
    if (d.type == TOML_BOOLEAN) {
        cfg->stack_indicator.enabled = d.u.boolean;
    }

    d = toml_seek(root, "stack_indicator.autohide");
    if (d.type == TOML_BOOLEAN) {
        cfg->stack_indicator.autohide = d.u.boolean;
    }

    d = toml_seek(root, "stack_indicator.style");
    if (d.type == TOML_STRING && d.u.s != nullptr) {
        if (ascii_iequals(d.u.s, "tabs")) {
            cfg->stack_indicator.style = STACK_STYLE_TABS;
        } else if (ascii_iequals(d.u.s, "pill") || ascii_iequals(d.u.s, "badge")) {
            cfg->stack_indicator.style = STACK_STYLE_PILL;
        }
    }

    d = toml_seek(root, "stack_indicator.position");
    if (d.type == TOML_STRING && d.u.s != nullptr) {
        if (ascii_iequals(d.u.s, "left")) {
            cfg->stack_indicator.position = STACK_POS_LEFT;
        } else if (ascii_iequals(d.u.s, "right")) {
            cfg->stack_indicator.position = STACK_POS_RIGHT;
        } else if (ascii_iequals(d.u.s, "top-right") || ascii_iequals(d.u.s, "top_right")) {
            cfg->stack_indicator.position = STACK_POS_TOP_RIGHT;
        } else if (ascii_iequals(d.u.s, "top-left") || ascii_iequals(d.u.s, "top_left")) {
            cfg->stack_indicator.position = STACK_POS_TOP_LEFT;
        } else if (ascii_iequals(d.u.s, "bottom-right") || ascii_iequals(d.u.s, "bottom_right")) {
            cfg->stack_indicator.position = STACK_POS_BOTTOM_RIGHT;
        } else if (ascii_iequals(d.u.s, "bottom-left") || ascii_iequals(d.u.s, "bottom_left")) {
            cfg->stack_indicator.position = STACK_POS_BOTTOM_LEFT;
        }
    }
}

static void parse_string_array_w(
    toml_datum_t arr,
    wchar_t out[][CONFIG_EXCLUSION_LEN],
    size_t *out_count
) {
    if (arr.type != TOML_ARRAY || out == nullptr || out_count == nullptr) {
        return;
    }
    *out_count = 0;

    for (int32_t i = 0; i < arr.u.arr.size && *out_count < CONFIG_MAX_EXCLUSIONS; i++) {
        toml_datum_t item = arr.u.arr.elem[i];
        if (item.type != TOML_STRING || item.u.s == nullptr || item.u.s[0] == '\0') {
            continue;
        }
        MultiByteToWideChar(
            CP_UTF8, 0, item.u.s, -1,
            out[*out_count], (int)CONFIG_EXCLUSION_LEN
        );
        out[*out_count][CONFIG_EXCLUSION_LEN - 1] = L'\0';
        (*out_count)++;
    }
}

static void parse_exclusions_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t d = toml_seek(root, "exclusions.exclude_dialogs");
    if (d.type == TOML_BOOLEAN) {
        cfg->exclusions.exclude_dialogs = d.u.boolean;
    }

    parse_string_array_w(
        toml_seek(root, "exclusions.processes"),
        cfg->exclusions.processes,
        &cfg->exclusions.process_count
    );
    parse_string_array_w(
        toml_seek(root, "exclusions.classes"),
        cfg->exclusions.classes,
        &cfg->exclusions.class_count
    );
    parse_string_array_w(
        toml_seek(root, "exclusions.titles"),
        cfg->exclusions.titles,
        &cfg->exclusions.title_count
    );
}

typedef struct {
    const char  *key;
    HotkeyAction action;
} KeybindingEntry;

static const KeybindingEntry g_keybinding_map[] = {
    { "keybindings.move_left",    ACTION_MOVE_LEFT    },
    { "keybindings.move_right",   ACTION_MOVE_RIGHT   },
    { "keybindings.move_up",      ACTION_MOVE_UP      },
    { "keybindings.move_down",    ACTION_MOVE_DOWN    },
    { "keybindings.select_left",  ACTION_SELECT_LEFT  },
    { "keybindings.select_right", ACTION_SELECT_RIGHT },
    { "keybindings.select_up",    ACTION_SELECT_UP    },
    { "keybindings.select_down",  ACTION_SELECT_DOWN  },
    { "keybindings.cycle_prev",   ACTION_CYCLE_PREV   },
    { "keybindings.cycle_next",   ACTION_CYCLE_NEXT   },
    { "keybindings.cycle_layout", ACTION_CYCLE_LAYOUT },
    { "keybindings.snap_zone_1",  ACTION_SNAP_ZONE_1  },
    { "keybindings.snap_zone_2",  ACTION_SNAP_ZONE_2  },
    { "keybindings.snap_zone_3",  ACTION_SNAP_ZONE_3  },
    { "keybindings.snap_zone_4",  ACTION_SNAP_ZONE_4  },
    { "keybindings.snap_zone_5",  ACTION_SNAP_ZONE_5  },
    { "keybindings.snap_zone_6",  ACTION_SNAP_ZONE_6  },
    { "keybindings.snap_zone_7",  ACTION_SNAP_ZONE_7  },
    { "keybindings.snap_zone_8",       ACTION_SNAP_ZONE_8       },
    { "keybindings.toggle_float",      ACTION_TOGGLE_FLOAT      },
    { "keybindings.toggle_fullscreen", ACTION_TOGGLE_FULLSCREEN },
    { "keybindings.grow_left",         ACTION_GROW_LEFT         },
    { "keybindings.grow_right",        ACTION_GROW_RIGHT        },
    { "keybindings.grow_up",           ACTION_GROW_UP           },
    { "keybindings.grow_down",         ACTION_GROW_DOWN         },
    { "keybindings.shrink_left",       ACTION_SHRINK_LEFT       },
    { "keybindings.shrink_right",      ACTION_SHRINK_RIGHT      },
    { "keybindings.shrink_up",         ACTION_SHRINK_UP         },
    { "keybindings.shrink_down",       ACTION_SHRINK_DOWN       },
    { "keybindings.reset_layout",      ACTION_RESET_LAYOUT      },
    { "keybindings.quit",              ACTION_QUIT              },
    { "keybindings.swap_left",         ACTION_SWAP_LEFT         },
    { "keybindings.swap_right",        ACTION_SWAP_RIGHT        },
    { "keybindings.swap_up",           ACTION_SWAP_UP           },
    { "keybindings.swap_down",         ACTION_SWAP_DOWN         },
    { "keybindings.last_window",       ACTION_LAST_WINDOW       },
    { "keybindings.stack_picker",      ACTION_STACK_PICKER      },
    { "keybindings.edit_layout",       ACTION_EDIT_LAYOUT       },
    { "keybindings.settings",          ACTION_SETTINGS          },
    { "keybindings.close_window",         ACTION_CLOSE_WINDOW         },
    { "keybindings.minimize_window",      ACTION_MINIMIZE_WINDOW      },
    { "keybindings.toggle_maximize",      ACTION_TOGGLE_MAXIMIZE      },
    { "keybindings.toggle_always_on_top", ACTION_TOGGLE_ALWAYS_ON_TOP },
    { "keybindings.toggle_title_bar",     ACTION_TOGGLE_TITLE_BAR     },
    { "keybindings.send_to_next_monitor", ACTION_SEND_TO_NEXT_MONITOR },
    { "keybindings.send_to_prev_monitor", ACTION_SEND_TO_PREV_MONITOR },
    { "keybindings.workspace_1",          (HotkeyAction)(ACTION_WORKSPACE_1 + 0)         },
    { "keybindings.workspace_2",          (HotkeyAction)(ACTION_WORKSPACE_1 + 1)         },
    { "keybindings.workspace_3",          (HotkeyAction)(ACTION_WORKSPACE_1 + 2)         },
    { "keybindings.workspace_4",          (HotkeyAction)(ACTION_WORKSPACE_1 + 3)         },
    { "keybindings.workspace_5",          (HotkeyAction)(ACTION_WORKSPACE_1 + 4)         },
    { "keybindings.workspace_6",          (HotkeyAction)(ACTION_WORKSPACE_1 + 5)         },
    { "keybindings.workspace_7",          (HotkeyAction)(ACTION_WORKSPACE_1 + 6)         },
    { "keybindings.workspace_8",          (HotkeyAction)(ACTION_WORKSPACE_1 + 7)         },
    { "keybindings.workspace_9",          (HotkeyAction)(ACTION_WORKSPACE_1 + 8)         },
    { "keybindings.send_to_workspace_1",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 0) },
    { "keybindings.send_to_workspace_2",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 1) },
    { "keybindings.send_to_workspace_3",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 2) },
    { "keybindings.send_to_workspace_4",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 3) },
    { "keybindings.send_to_workspace_5",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 4) },
    { "keybindings.send_to_workspace_6",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 5) },
    { "keybindings.send_to_workspace_7",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 6) },
    { "keybindings.send_to_workspace_8",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 7) },
    { "keybindings.send_to_workspace_9",  (HotkeyAction)(ACTION_SEND_TO_WORKSPACE_1 + 8) },
    { "keybindings.next_workspace",       ACTION_NEXT_WORKSPACE       },
    { "keybindings.prev_workspace",       ACTION_PREV_WORKSPACE       },
    { "keybindings.last_workspace",       ACTION_LAST_WORKSPACE       },
};

constexpr size_t KEYBINDING_MAP_COUNT = sizeof(g_keybinding_map) / sizeof(g_keybinding_map[0]);
static_assert(KEYBINDING_MAP_COUNT == ACTION_COUNT - 1, "every HotkeyAction needs a TOML key");

const char *config_action_name(HotkeyAction action) {
    for (size_t i = 0; i < KEYBINDING_MAP_COUNT; i++) {
        if (g_keybinding_map[i].action == action) {
            return g_keybinding_map[i].key + sizeof("keybindings.") - 1;
        }
    }
    return "unknown";
}

bool config_keep_new_conflicts(const WMStackConfig *cfg, bool conflicts[static ACTION_COUNT]) {
    wchar_t appdata[MAX_PATH] = {}, path[MAX_PATH] = {};
    DWORD   len  = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    HANDLE  file = INVALID_HANDLE_VALUE;
    if (len > 0 && len < MAX_PATH && swprintf(path, MAX_PATH, L"%ls\\wmstack", appdata) > 0) {
        CreateDirectoryW(path, nullptr); // Fails harmlessly if it already exists
        if (swprintf(path, MAX_PATH, L"%ls\\wmstack\\shortcut-conflicts.txt", appdata) > 0) {
            file = CreateFileW(path, GENERIC_READ | FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        }
    }

    // One line per shortcut, starting with a line break so that whole lines can be compared
    static char known[16384];
    DWORD size = 0;
    if (file == INVALID_HANDLE_VALUE || !ReadFile(file, known, sizeof(known) - 1, &size, nullptr)) {
        size = 0;
    }
    known[size] = '\0';

    bool any = false;
    for (int i = 1; i < (int)ACTION_COUNT; i++) {
        if (!conflicts[i]) {
            continue;
        }
        // With the keys, because another shortcut for the same action is news again
        char line[96] = {};
        int  n = snprintf(line, sizeof(line), "\n%s %X+%X;", config_action_name((HotkeyAction)i),
                          cfg->keybindings[i].modifiers, cfg->keybindings[i].vk);
        if (strstr(known, line) != nullptr) {
            conflicts[i] = false;
            continue;
        }
        any = true;
        DWORD written = 0;
        if (file != INVALID_HANDLE_VALUE) {
            WriteFile(file, line, (DWORD)n, &written, nullptr);
        }
    }
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    return any;
}

// Diagnostics: a typo would otherwise be ignored without a word
static void add_diagnostic(WMStackConfig *cfg, int line, const char *fmt, ...) {
    constexpr size_t MAX_SHOWN = 3;
    if (cfg->diagnostic_count++ >= MAX_SHOWN) {
        return;
    }
    size_t used = strlen(cfg->diagnostics);
    int    n    = snprintf(cfg->diagnostics + used, sizeof(cfg->diagnostics) - used, "%sline %d: ",
                           used > 0 ? "\n" : "", line);
    if (n < 0 || used + (size_t)n >= sizeof(cfg->diagnostics)) {
        return;
    }
    used += (size_t)n;
    va_list args;
    va_start(args, fmt);
    vsnprintf(cfg->diagnostics + used, sizeof(cfg->diagnostics) - used, fmt, args);
    va_end(args);
}

static void parse_keybindings_section(toml_datum_t root, WMStackConfig *cfg) {
    int line[ACTION_COUNT] = {}; // Where the file sets it; 0 if it does not
    for (size_t i = 0; i < KEYBINDING_MAP_COUNT; i++) {
        toml_datum_t d = toml_seek(root, g_keybinding_map[i].key);
        if (d.type == TOML_STRING && d.u.s != nullptr) {
            KeyChord parsed = {};
            if (config_parse_keychord(d.u.s, &parsed)) {
                cfg->keybindings[g_keybinding_map[i].action] = parsed;
                line[g_keybinding_map[i].action] = d.lineno > 0 ? d.lineno : 1;
            }
        }
    }

    for (int a = 1; a < ACTION_COUNT; a++) {
        const KeyChord *set = &cfg->keybindings[a];
        if (line[a] == 0 || !set->bound) {
            continue;
        }
        for (int b = 1; b < ACTION_COUNT; b++) {
            KeyChord *other = &cfg->keybindings[b];
            if (b == a || !other->bound || other->vk != set->vk || other->modifiers != set->modifiers) {
                continue;
            }
            if (line[b] == 0) {
                other->bound = false; // A chosen shortcut beats a default, e.g. of a newer version
            } else if (b < a) {
                add_diagnostic(cfg, line[a], "%s has the same shortcut as %s",
                               config_action_name((HotkeyAction)a), config_action_name((HotkeyAction)b));
            }
        }
    }
}

static void parse_accent_or_rgb(toml_datum_t d, ConfigColor *color, bool *use_accent) {
    if (d.type != TOML_STRING) {
        return;
    }
    if (ascii_iequals(d.u.s, "accent") || ascii_iequals(d.u.s, "system")) {
        *use_accent = true;
    } else if (parse_hex_rgb(d.u.s, &color->r, &color->g, &color->b)) {
        *use_accent = false;
    }
}

static void parse_overlay_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t d = toml_seek(root, "overlay.flash_duration_ms");
    if (d.type == TOML_INT64 && d.u.int64 >= 100 && d.u.int64 <= 5000) {
        cfg->overlay_flash_ms = (UINT)d.u.int64;
    }

    d = toml_seek(root, "overlay.card_margin_px");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= 64) {
        cfg->overlay_card_margin_px = (int)d.u.int64;
    }

    d = toml_seek(root, "overlay.inactive_fill");
    if (d.type == TOML_STRING) {
        parse_hex_rgb(d.u.s, &cfg->inactive_fill.r, &cfg->inactive_fill.g, &cfg->inactive_fill.b);
    }

    d = toml_seek(root, "overlay.inactive_alpha");
    if (d.type == TOML_INT64) {
        cfg->inactive_fill.a = clamp_u8(d.u.int64);
    }

    d = toml_seek(root, "overlay.inactive_border");
    if (d.type == TOML_STRING) {
        parse_hex_rgb(d.u.s, &cfg->inactive_border.r, &cfg->inactive_border.g, &cfg->inactive_border.b);
    }

    parse_accent_or_rgb(toml_seek(root, "overlay.active_fill"), &cfg->active_fill, &cfg->active_fill_accent);

    d = toml_seek(root, "overlay.active_alpha");
    if (d.type == TOML_INT64) {
        cfg->active_fill.a = clamp_u8(d.u.int64);
    }

    parse_accent_or_rgb(toml_seek(root, "overlay.active_border"), &cfg->active_border, &cfg->active_border_accent);
}

static const KnownKey g_known_keys[] = {
    { "general.default_layout",               KEY_TEXT,   0, 0, nullptr },
    { "general.override_windows_snap",        KEY_BOOL,   0, 0, nullptr },
    { "general.virtual_desktops",             KEY_BOOL,   0, 0, nullptr },
    { "general.auto_arrange",                 KEY_BOOL,   0, 0, nullptr },
    { "general.watch_config",                 KEY_BOOL,   0, 0, nullptr },
    { "general.remember_layouts",             KEY_BOOL,   0, 0, nullptr },
    { "general.restore_session",              KEY_SESSION, 0, 0, "off|running|reopened" },
    { "general.restore_session_wait",         KEY_INT,    0, 600, nullptr },
    { "general.auto_tile_new",                KEY_BOOL,   0, 0, nullptr },
    { "general.animations",                   KEY_BOOL,   0, 0, nullptr },
    { "general.corner_radius",                KEY_RADIUS, 0, 32, nullptr },
    { "general.uniwindow_padding_px",         KEY_INT,    0, 400, nullptr },
    { "general.resize_step",                  KEY_NUMBER, 0.01, 0.25, nullptr },
    { "general.focus_follows_mouse",          KEY_BOOL,   0, 0, nullptr },
    { "general.focus_follows_mouse_delay_ms", KEY_INT,    0, 2000, nullptr },
    { "general.drag_modifier",                KEY_CHOICE, 0, 0, "shift|ctrl|control|alt|menu" },
    { "general.drag_without_modifier",        KEY_CHOICE, 0, 0, "snap_back|float|ignore" },
    { "general.stacked_windows",              KEY_CHOICE, 0, 0, "hidden|behind" },
    { "general.hide_title_bars",              KEY_BOOL,   0, 0, nullptr },
    { "spacing.zone_gap_px",                  KEY_INT,    0, 200, nullptr },
    { "spacing.edge_padding",                 KEY_PADDING, 0, 0, nullptr },
    { "selection_border.enabled",             KEY_BOOL,   0, 0, nullptr },
    { "selection_border.autohide",            KEY_BOOL,   0, 0, nullptr },
    { "selection_border.thickness_px",        KEY_INT,    1, 16, nullptr },
    { "selection_border.color",               KEY_COLOR_OR_ACCENT, 0, 0, nullptr },
    { "selection_border.alpha",               KEY_INT,    0, 255, nullptr },
    { "stack_indicator.enabled",              KEY_BOOL,   0, 0, nullptr },
    { "stack_indicator.autohide",             KEY_BOOL,   0, 0, nullptr },
    { "stack_indicator.style",                KEY_CHOICE, 0, 0, "pill|badge|tabs" },
    { "stack_indicator.position",             KEY_CHOICE, 0, 0,
      "left|right|top-left|top-right|bottom-left|bottom-right|top_left|top_right|bottom_left|bottom_right" },
    { "exclusions.exclude_dialogs",           KEY_BOOL,   0, 0, nullptr },
    { "exclusions.processes",                 KEY_LIST,   0, 0, nullptr },
    { "exclusions.classes",                   KEY_LIST,   0, 0, nullptr },
    { "exclusions.titles",                    KEY_LIST,   0, 0, nullptr },
    { "overlay.flash_duration_ms",            KEY_INT,    100, 5000, nullptr },
    { "overlay.card_margin_px",               KEY_INT,    0, 64, nullptr },
    { "overlay.inactive_fill",                KEY_COLOR,  0, 0, nullptr },
    { "overlay.inactive_alpha",               KEY_INT,    0, 255, nullptr },
    { "overlay.inactive_border",              KEY_COLOR,  0, 0, nullptr },
    { "overlay.active_fill",                  KEY_COLOR_OR_ACCENT, 0, 0, nullptr },
    { "overlay.active_alpha",                 KEY_INT,    0, 255, nullptr },
    { "overlay.active_border",                KEY_COLOR_OR_ACCENT, 0, 0, nullptr },
};

static bool in_choices(const char *value, const char *choices) {
    char copy[256] = {};
    snprintf(copy, sizeof(copy), "%s", choices);
    for (char *p = strtok(copy, "|"); p != nullptr; p = strtok(nullptr, "|")) {
        if (ascii_iequals(value, p)) {
            return true;
        }
    }
    return false;
}

static bool usable_value(const KnownKey *key, toml_datum_t d) {
    double  number = 0.0;
    uint8_t r = 0, g = 0, b = 0;
    ConfigEdgePadding padding = {};
    switch (key->kind) {
        case KEY_BOOL:    return d.type == TOML_BOOLEAN;
        case KEY_INT:     return d.type == TOML_INT64 && (double)d.u.int64 >= key->min && (double)d.u.int64 <= key->max;
        case KEY_NUMBER:  return read_toml_number(d, &number) && number >= key->min && number <= key->max;
        case KEY_TEXT:    return d.type == TOML_STRING;
        case KEY_CHOICE:  return d.type == TOML_STRING && in_choices(d.u.s, key->choices);
        case KEY_SESSION: return d.type == TOML_BOOLEAN || (d.type == TOML_STRING && in_choices(d.u.s, key->choices));
        case KEY_COLOR:   return d.type == TOML_STRING && parse_hex_rgb(d.u.s, &r, &g, &b);
        case KEY_COLOR_OR_ACCENT:
            return d.type == TOML_STRING && (in_choices(d.u.s, "accent|system") || parse_hex_rgb(d.u.s, &r, &g, &b));
        case KEY_PADDING: return parse_edge_padding_value(d, &padding);
        case KEY_RADIUS:
            return (d.type == TOML_STRING && ascii_iequals(d.u.s, "auto")) ||
                   (d.type == TOML_INT64 && (double)d.u.int64 >= key->min && (double)d.u.int64 <= key->max);
        case KEY_LIST:
            if (d.type != TOML_ARRAY) {
                return false;
            }
            for (int32_t i = 0; i < d.u.arr.size; i++) {
                if (d.u.arr.elem[i].type != TOML_STRING) {
                    return false;
                }
            }
            return true;
    }
    return true;
}

const KnownKey *config_known_key(size_t index) {
    return index < sizeof(g_known_keys) / sizeof(g_known_keys[0]) ? &g_known_keys[index] : nullptr;
}

const KnownKey *config_find_key(const char *path) {
    for (size_t i = 0; i < sizeof(g_known_keys) / sizeof(g_known_keys[0]); i++) {
        if (strcmp(g_known_keys[i].path, path) == 0) {
            return &g_known_keys[i];
        }
    }
    return nullptr;
}

static void color_text(ConfigColor color, bool accent, char *out, size_t cap) {
    if (accent) {
        snprintf(out, cap, "accent");
    } else {
        snprintf(out, cap, "#%02X%02X%02X", color.r, color.g, color.b);
    }
}

void config_value_text(const WMStackConfig *cfg, const char *path, char *out, size_t cap) {
    static const char *const SESSIONS[]  = { "off", "running", "reopened" };
    static const char *const RELEASES[]  = { "snap_back", "float", "ignore" };
    static const char *const POSITIONS[] = { "left", "right", "top-right", "top-left", "bottom-right", "bottom-left" };
    const struct { const char *path; bool value; } bools[] = {
        { "general.override_windows_snap", cfg->override_windows_snap },
        { "general.virtual_desktops", cfg->virtual_desktops },
        { "general.auto_arrange", cfg->auto_arrange },
        { "general.watch_config", cfg->watch_config },
        { "general.remember_layouts", cfg->remember_layouts },
        { "general.auto_tile_new", cfg->auto_tile_new },
        { "general.animations", cfg->animations },
        { "general.focus_follows_mouse", cfg->focus_follows_mouse },
        { "general.hide_title_bars", cfg->hide_title_bars },
        { "selection_border.enabled", cfg->selection_border.enabled },
        { "selection_border.autohide", cfg->selection_border.autohide },
        { "stack_indicator.enabled", cfg->stack_indicator.enabled },
        { "stack_indicator.autohide", cfg->stack_indicator.autohide },
        { "exclusions.exclude_dialogs", cfg->exclusions.exclude_dialogs },
    };
    const struct { const char *path; long value; } ints[] = {
        { "general.restore_session_wait", (long)cfg->restore_session_wait_s },
        { "general.uniwindow_padding_px", cfg->uniwindow_padding_px },
        { "general.focus_follows_mouse_delay_ms", (long)cfg->focus_follows_mouse_delay_ms },
        { "spacing.zone_gap_px", cfg->spacing.zone_gap_px },
        { "selection_border.thickness_px", cfg->selection_border.thickness_px },
        { "selection_border.alpha", cfg->selection_border.alpha },
        { "overlay.flash_duration_ms", (long)cfg->overlay_flash_ms },
        { "overlay.card_margin_px", cfg->overlay_card_margin_px },
        { "overlay.inactive_alpha", cfg->inactive_fill.a },
        { "overlay.active_alpha", cfg->active_fill.a },
    };
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(bools) / sizeof(bools[0]); i++) {
        if (strcmp(bools[i].path, path) == 0) {
            snprintf(out, cap, "%s", bools[i].value ? "true" : "false");
            return;
        }
    }
    for (size_t i = 0; i < sizeof(ints) / sizeof(ints[0]); i++) {
        if (strcmp(ints[i].path, path) == 0) {
            snprintf(out, cap, "%ld", ints[i].value);
            return;
        }
    }
    if (strcmp(path, "general.default_layout") == 0) {
        snprintf(out, cap, "%s", cfg->default_layout);
    } else if (strcmp(path, "general.restore_session") == 0) {
        snprintf(out, cap, "%s", SESSIONS[cfg->restore_session]);
    } else if (strcmp(path, "general.corner_radius") == 0) {
        if (cfg->corner_radius < 0) {
            snprintf(out, cap, "auto");
        } else {
            snprintf(out, cap, "%d", cfg->corner_radius);
        }
    } else if (strcmp(path, "general.resize_step") == 0) {
        snprintf(out, cap, "%g", cfg->resize_step);
    } else if (strcmp(path, "general.drag_modifier") == 0) {
        snprintf(out, cap, "%s", cfg->drag_modifier_vk == VK_CONTROL ? "ctrl" : cfg->drag_modifier_vk == VK_MENU ? "alt" : "shift");
    } else if (strcmp(path, "general.drag_without_modifier") == 0) {
        snprintf(out, cap, "%s", RELEASES[cfg->drag_release]);
    } else if (strcmp(path, "general.stacked_windows") == 0) {
        snprintf(out, cap, "%s", cfg->stack_behind ? "behind" : "hidden");
    } else if (strcmp(path, "spacing.edge_padding") == 0) {
        snprintf(out, cap, "%g%s", cfg->spacing.edge_padding.value, cfg->spacing.edge_padding.is_percent ? "%" : "px");
    } else if (strcmp(path, "selection_border.color") == 0) {
        color_text(cfg->selection_border.custom_color, cfg->selection_border.use_accent_color, out, cap);
    } else if (strcmp(path, "stack_indicator.style") == 0) {
        snprintf(out, cap, "%s", cfg->stack_indicator.style == STACK_STYLE_TABS ? "tabs" : "pill");
    } else if (strcmp(path, "stack_indicator.position") == 0) {
        snprintf(out, cap, "%s", POSITIONS[cfg->stack_indicator.position]);
    } else if (strcmp(path, "overlay.inactive_fill") == 0) {
        color_text(cfg->inactive_fill, false, out, cap);
    } else if (strcmp(path, "overlay.inactive_border") == 0) {
        color_text(cfg->inactive_border, false, out, cap);
    } else if (strcmp(path, "overlay.active_fill") == 0) {
        color_text(cfg->active_fill, cfg->active_fill_accent, out, cap);
    } else if (strcmp(path, "overlay.active_border") == 0) {
        color_text(cfg->active_border, cfg->active_border_accent, out, cap);
    }
}

void config_quote(const char *text, char *out, size_t cap) {
    size_t used = 0;
    out[used++] = '"';
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0' && used + 8 < cap; p++) {
        if (*p == '"' || *p == '\\') {
            out[used++] = '\\';
            out[used++] = (char)*p;
        } else if (*p < 0x20 || *p == 0x7F) {
            used += (size_t)snprintf(out + used, cap - used, "\\u%04X", *p);
        } else {
            out[used++] = (char)*p;
        }
    }
    out[used++] = '"';
    out[used]   = '\0';
}

bool config_value_toml(const char *path, const char *text, char *out, size_t cap, char *err_buf, size_t err_cap) {
    const KnownKey *key = config_find_key(path);
    if (key == nullptr || key->kind == KEY_LIST) {
        set_error(err_buf, err_cap, "This setting is not known.");
        return false;
    }
    bool raw = key->kind == KEY_BOOL || key->kind == KEY_INT || key->kind == KEY_NUMBER ||
               (key->kind == KEY_RADIUS && !ascii_iequals(text, "auto"));
    if (raw) {
        snprintf(out, cap, "%s", text);
    } else {
        config_quote(text, out, cap);
    }
    char line[512] = {};
    int  len = snprintf(line, sizeof(line), "v = %s\n", out);
    toml_result_t parsed = toml_parse(line, len < (int)sizeof(line) ? len : (int)sizeof(line) - 1);
    bool usable = parsed.ok && parsed.toptab.u.tab.size == 1 && usable_value(key, toml_get(parsed.toptab, "v"));
    toml_free(parsed);
    if (usable) {
        return true;
    }
    char message[160] = "This value is not supported.";
    if (key->kind == KEY_INT || key->kind == KEY_NUMBER) {
        snprintf(message, sizeof(message), "Enter a %snumber from %g to %g.", key->kind == KEY_INT ? "whole " : "", key->min, key->max);
    } else if (key->kind == KEY_PADDING) {
        snprintf(message, sizeof(message), "Enter pixels up to 500, such as 12px, or a percentage up to 45, such as 2%%.");
    } else if (key->kind == KEY_RADIUS) {
        snprintf(message, sizeof(message), "Enter auto, or a whole number from 0 to 32.");
    } else if (key->kind == KEY_COLOR || key->kind == KEY_COLOR_OR_ACCENT) {
        snprintf(message, sizeof(message), "Enter a color such as #38BDF8%s.", key->kind == KEY_COLOR ? "" : ", or accent");
    }
    set_error(err_buf, err_cap, message);
    return false;
}

static void check_setting(WMStackConfig *cfg, const char *path, toml_datum_t value) {
    for (size_t i = 0; i < KEYBINDING_MAP_COUNT; i++) {
        if (strcmp(g_keybinding_map[i].key, path) == 0) {
            KeyChord chord = {};
            if (value.type != TOML_STRING || !config_parse_keychord(value.u.s, &chord)) {
                add_diagnostic(cfg, value.lineno, "%s is not a valid shortcut", path);
            }
            return;
        }
    }
    for (size_t i = 0; i < sizeof(g_known_keys) / sizeof(g_known_keys[0]); i++) {
        const KnownKey *key = &g_known_keys[i];
        if (strcmp(key->path, path) != 0) {
            continue;
        }
        if (usable_value(key, value)) {
            return;
        }
        if (key->kind == KEY_BOOL) {
            add_diagnostic(cfg, value.lineno, "%s must be true or false", path);
        } else if (key->kind == KEY_INT || key->kind == KEY_NUMBER) {
            add_diagnostic(cfg, value.lineno, "%s must be a number from %g to %g", path, key->min, key->max);
        } else {
            add_diagnostic(cfg, value.lineno, "%s has a value that is not supported", path);
        }
        return;
    }
    add_diagnostic(cfg, value.lineno, "unknown setting %s", path);
}

static void check_fields(WMStackConfig *cfg, const char *what, toml_datum_t entry, const char *known) {
    for (int32_t i = 0; entry.type == TOML_TABLE && i < entry.u.tab.size; i++) {
        if (!in_choices(entry.u.tab.key[i], known)) {
            add_diagnostic(cfg, entry.u.tab.value[i].lineno, "unknown setting %s in %s", entry.u.tab.key[i], what);
        }
    }
}

static bool known_layout_name(const WMStackConfig *cfg, const char *name) {
    if (in_choices(name, "split_50_50|50/50|50/50 Split|columns_3|3-column|3_column|main_60_40|60/40|"
                         "60/40 Main + Stacked Side|grid_2x2|2x2|2x2 Grid|uniwindow|master_stack|Master-Stack|bsp")) {
        return true;
    }
    wchar_t wide[64] = {};
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 64);
    wide[63] = L'\0';
    for (size_t i = 0; i < cfg->custom_layout_count; i++) {
        if (_wcsicmp(cfg->custom_layouts[i].name, wide) == 0) {
            return true;
        }
    }
    return false;
}

static void check_config(toml_datum_t root, WMStackConfig *cfg) {
    for (int32_t i = 0; i < root.u.tab.size; i++) {
        const char  *name  = root.u.tab.key[i];
        toml_datum_t value = root.u.tab.value[i];
        if (strcmp(name, "layouts") == 0 || strcmp(name, "rules") == 0) {
            bool layouts = strcmp(name, "layouts") == 0;
            if (value.type != TOML_ARRAY) {
                add_diagnostic(cfg, value.lineno, "write [[%s]] with double brackets", name);
                continue;
            }
            for (int32_t e = 0; e < value.u.arr.size; e++) {
                toml_datum_t entry = value.u.arr.elem[e];
                check_fields(cfg, name, entry, layouts ? "name|zones" : "process|class|title|zone|monitor|layout|float|hide_title_bar");
                toml_datum_t zones = layouts ? toml_get(entry, "zones") : (toml_datum_t){};
                for (int32_t z = 0; zones.type == TOML_ARRAY && z < zones.u.arr.size; z++) {
                    check_fields(cfg, "zones", zones.u.arr.elem[z], "x|y|w|h|padding_px");
                }
                toml_datum_t layout = layouts ? (toml_datum_t){} : toml_get(entry, "layout");
                if (layout.type == TOML_STRING && !known_layout_name(cfg, layout.u.s)) {
                    add_diagnostic(cfg, layout.lineno, "there is no layout named \"%s\"", layout.u.s);
                }
            }
            continue;
        }
        if (!in_choices(name, "general|spacing|selection_border|stack_indicator|keybindings|exclusions|overlay")) {
            add_diagnostic(cfg, value.lineno, value.type == TOML_TABLE ? "unknown section [%s]" : "unknown setting %s", name);
            continue;
        }
        for (int32_t k = 0; value.type == TOML_TABLE && k < value.u.tab.size; k++) {
            char path[128] = {};
            snprintf(path, sizeof(path), "%s.%s", name, value.u.tab.key[k]);
            check_setting(cfg, path, value.u.tab.value[k]);
        }
    }

    toml_datum_t layout = toml_seek(root, "general.default_layout");
    if (layout.type == TOML_STRING && !known_layout_name(cfg, layout.u.s)) {
        add_diagnostic(cfg, layout.lineno, "there is no layout named \"%s\"", layout.u.s);
    }
}

static void parse_custom_layouts(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t layouts = toml_get(root, "layouts");
    if (layouts.type != TOML_ARRAY) {
        return;
    }

    for (int32_t i = 0; i < layouts.u.arr.size; i++) {
        toml_datum_t entry = layouts.u.arr.elem[i];
        if (cfg->custom_layout_count >= CONFIG_MAX_CUSTOM_LAYOUTS) {
            add_diagnostic(cfg, entry.lineno, "only the first %zu layouts are used", CONFIG_MAX_CUSTOM_LAYOUTS);
            break;
        }
        if (entry.type != TOML_TABLE) {
            continue;
        }

        toml_datum_t name_d  = toml_get(entry, "name");
        toml_datum_t zones_d = toml_get(entry, "zones");
        if (name_d.type != TOML_STRING || name_d.u.s == nullptr || name_d.u.s[0] == '\0') {
            add_diagnostic(cfg, entry.lineno, "this layout has no name");
            continue;
        }
        if (zones_d.type != TOML_ARRAY || zones_d.u.arr.size <= 0) {
            add_diagnostic(cfg, entry.lineno, "layout \"%s\" has no zones", name_d.u.s);
            continue;
        }

        ConfigCustomLayout layout = { .entry = i };
        MultiByteToWideChar(CP_UTF8, 0, name_d.u.s, -1, layout.name, 64);
        layout.name[63] = L'\0';

        for (int32_t z = 0; z < zones_d.u.arr.size && layout.zone_count < CONFIG_MAX_ZONES; z++) {
            toml_datum_t z_tab = zones_d.u.arr.elem[z];
            if (z_tab.type != TOML_TABLE) {
                continue;
            }

            double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
            if (!read_toml_number(toml_get(z_tab, "x"), &x) ||
                !read_toml_number(toml_get(z_tab, "y"), &y) ||
                !read_toml_number(toml_get(z_tab, "w"), &w) ||
                !read_toml_number(toml_get(z_tab, "h"), &h)) {
                add_diagnostic(cfg, z_tab.lineno, "zone %d of \"%s\" needs x, y, w and h", z + 1, name_d.u.s);
                continue;
            }
            if (w <= 0.0 || h <= 0.0 || x < 0.0 || y < 0.0 || x + w > 1.001 || y + h > 1.001) {
                add_diagnostic(cfg, z_tab.lineno, "zone %d of \"%s\" does not fit on the screen", z + 1, name_d.u.s);
                continue;
            }

            LONG pad = 0;
            toml_datum_t pad_d = toml_get(z_tab, "padding_px");
            if (pad_d.type == TOML_INT64 && pad_d.u.int64 >= 0 && pad_d.u.int64 <= 400) {
                pad = (LONG)pad_d.u.int64;
            }

            layout.zones[layout.zone_count++] = (ConfigZone){
                .x          = x,
                .y          = y,
                .w          = w,
                .h          = h,
                .padding_px = pad,
            };
        }

        if (layout.zone_count > 0) {
            cfg->custom_layouts[cfg->custom_layout_count++] = layout;
        }
    }
}

static void parse_rules_section(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t rules = toml_get(root, "rules");
    if (rules.type != TOML_ARRAY) {
        return;
    }

    for (int32_t i = 0; i < rules.u.arr.size && cfg->rule_count < CONFIG_MAX_RULES; i++) {
        toml_datum_t entry = rules.u.arr.elem[i];
        if (entry.type != TOML_TABLE) {
            continue;
        }

        ConfigRule rule = { .entry = i };

        toml_datum_t proc_d = toml_get(entry, "process");
        if (proc_d.type == TOML_STRING && proc_d.u.s != nullptr && proc_d.u.s[0] != '\0') {
            MultiByteToWideChar(CP_UTF8, 0, proc_d.u.s, -1, rule.process, CONFIG_EXCLUSION_LEN);
            rule.process[CONFIG_EXCLUSION_LEN - 1] = L'\0';
        }

        toml_datum_t cls_d = toml_get(entry, "class");
        if (cls_d.type == TOML_STRING && cls_d.u.s != nullptr && cls_d.u.s[0] != '\0') {
            MultiByteToWideChar(CP_UTF8, 0, cls_d.u.s, -1, rule.window_class, CONFIG_EXCLUSION_LEN);
            rule.window_class[CONFIG_EXCLUSION_LEN - 1] = L'\0';
        }

        toml_datum_t title_d = toml_get(entry, "title");
        if (title_d.type == TOML_STRING && title_d.u.s != nullptr && title_d.u.s[0] != '\0') {
            MultiByteToWideChar(CP_UTF8, 0, title_d.u.s, -1, rule.title, CONFIG_EXCLUSION_LEN);
            rule.title[CONFIG_EXCLUSION_LEN - 1] = L'\0';
        }

        if (rule.process[0] == L'\0' && rule.window_class[0] == L'\0' && rule.title[0] == L'\0') {
            add_diagnostic(cfg, entry.lineno, "this rule needs a process, class or title");
            continue;
        }

        toml_datum_t zone_d = toml_get(entry, "zone");
        if (zone_d.type == TOML_INT64 && zone_d.u.int64 >= 1 && zone_d.u.int64 <= (int64_t)CONFIG_MAX_ZONES) {
            rule.zone = (int)zone_d.u.int64;
        }

        toml_datum_t mon_d = toml_get(entry, "monitor");
        if (mon_d.type == TOML_INT64 && mon_d.u.int64 >= 1 && mon_d.u.int64 <= 16) {
            rule.monitor = (int)mon_d.u.int64;
        }

        toml_datum_t layout_d = toml_get(entry, "layout");
        if (layout_d.type == TOML_STRING && layout_d.u.s != nullptr && layout_d.u.s[0] != '\0') {
            snprintf(rule.layout, sizeof(rule.layout), "%s", layout_d.u.s);
        }

        toml_datum_t float_d = toml_get(entry, "float");
        if (float_d.type == TOML_BOOLEAN) {
            rule.float_window = float_d.u.boolean;
            rule.has_float    = true;
        }

        toml_datum_t bar_d = toml_get(entry, "hide_title_bar");
        if (bar_d.type == TOML_BOOLEAN) {
            rule.hide_title_bar     = bar_d.u.boolean;
            rule.has_hide_title_bar = true;
        }

        cfg->rules[cfg->rule_count++] = rule;
    }
}

bool config_load(const wchar_t *explicit_path, WMStackConfig *out_cfg, char *err_buf, size_t err_cap) {
    WMStackConfig cfg = {};
    config_set_defaults(&cfg);
    set_error(err_buf, err_cap, "");

    if (!resolve_config_path(explicit_path, cfg.config_path, MAX_PATH)) {
        if (out_cfg != nullptr) {
            *out_cfg = cfg;
        }
        return true;
    }

    if (!file_exists_w(cfg.config_path)) {
        if (explicit_path != nullptr && explicit_path[0] != L'\0') {
            set_error(err_buf, err_cap, "Specified config file does not exist.");
            if (out_cfg != nullptr) {
                *out_cfg = cfg;
            }
            return false;
        }
        write_default_config_file(cfg.config_path);
    }

    FILE *fp = _wfopen(cfg.config_path, L"rb");
    if (fp == nullptr) {
        set_error(err_buf, err_cap, "Could not open wmstack.toml for reading.");
        if (out_cfg != nullptr) {
            *out_cfg = cfg;
        }
        return false;
    }

    cfg.file_hash = 14695981039346656037u;
    for (int c = fgetc(fp); c != EOF; c = fgetc(fp)) {
        cfg.file_hash = (cfg.file_hash ^ (uint64_t)c) * 1099511628211u;
    }
    rewind(fp);
    toml_result_t parsed = toml_parse_file(fp);
    fclose(fp);

    if (!parsed.ok) {
        set_error(err_buf, err_cap, parsed.errmsg);
        toml_free(parsed);
        if (out_cfg != nullptr) {
            *out_cfg = cfg;
        }
        return false;
    }

    parse_general_section(parsed.toptab, &cfg);
    parse_spacing_section(parsed.toptab, &cfg);
    parse_selection_border_section(parsed.toptab, &cfg);
    parse_stack_indicator_section(parsed.toptab, &cfg);
    parse_exclusions_section(parsed.toptab, &cfg);
    parse_keybindings_section(parsed.toptab, &cfg);
    parse_overlay_section(parsed.toptab, &cfg);
    parse_custom_layouts(parsed.toptab, &cfg);
    parse_rules_section(parsed.toptab, &cfg);
    check_config(parsed.toptab, &cfg);

    toml_free(parsed);

    if (out_cfg != nullptr) {
        *out_cfg = cfg;
    }
    return true;
}

static int layout_entry_count(const char *toml, size_t len) {
    toml_result_t parsed = toml_parse(toml, (int)len);
    int count = -1;
    if (parsed.ok) {
        toml_datum_t layouts = toml_get(parsed.toptab, "layouts");
        count = (layouts.type == TOML_ARRAY) ? layouts.u.arr.size : 0;
    }
    toml_free(parsed);
    return count;
}

bool config_append_layout(ConfigCustomLayout *layout, char *err_buf, size_t err_cap) {
    const WMStackConfig *cfg = config_get();
    set_error(err_buf, err_cap, "");
    if (cfg->custom_layout_count >= CONFIG_MAX_CUSTOM_LAYOUTS) {
        set_error(err_buf, err_cap, "There is no room for another custom layout. Remove one from wmstack.toml first.");
        return false;
    }

    for (int n = 1;; n++) {
        swprintf(layout->name, 64, L"Custom %d", n);
        bool taken = false;
        for (size_t i = 0; i < cfg->custom_layout_count; i++) {
            taken |= _wcsicmp(cfg->custom_layouts[i].name, layout->name) == 0;
        }
        if (!taken) {
            break;
        }
    }

    FILE *fp = _wfopen(cfg->config_path, L"rb");
    if (fp == nullptr) {
        set_error(err_buf, err_cap, "Could not open wmstack.toml.");
        return false;
    }
    constexpr size_t MAX_FILE = 1 << 20;
    constexpr size_t MAX_ENTRY = 2048;
    char  *text = malloc(MAX_FILE + MAX_ENTRY);
    size_t len  = (text != nullptr) ? fread(text, 1, MAX_FILE, fp) : 0;
    bool complete = text != nullptr && !ferror(fp) && fgetc(fp) == EOF;
    fclose(fp);
    if (!complete) {
        free(text);
        set_error(err_buf, err_cap, "Could not read wmstack.toml.");
        return false;
    }

    text[len] = '\0';
    const char *eol = strstr(text, "\r\n") != nullptr ? "\r\n" : "\n";
    char   entry[MAX_ENTRY] = {};
    size_t used = 0;
    used += (size_t)snprintf(entry, sizeof(entry), "%s%s[[layouts]]%sname = \"%ls\"%szones = [%s",
                             len > 0 && text[len - 1] != '\n' ? eol : "", eol, eol, layout->name, eol, eol);
    for (size_t i = 0; i < layout->zone_count; i++) {
        const ConfigZone *z = &layout->zones[i];
        used += (size_t)snprintf(entry + used, sizeof(entry) - used,
                                 "  { x = %.6f, y = %.6f, w = %.6f, h = %.6f },%s", z->x, z->y, z->w, z->h, eol);
    }
    used += (size_t)snprintf(entry + used, sizeof(entry) - used, "]%s", eol);

    int before = layout_entry_count(text, len);
    memcpy(text + len, entry, used);
    bool valid = before >= 0 && layout_entry_count(text, len + used) == before + 1;
    free(text);
    if (!valid) {
        set_error(err_buf, err_cap, "wmstack.toml has an error, so the layout was not added.");
        return false;
    }

    fp = _wfopen(cfg->config_path, L"ab");
    bool written = fp != nullptr && fwrite(entry, 1, used, fp) == used;
    if (fp != nullptr && fclose(fp) != 0) {
        written = false;
    }
    if (!written) {
        set_error(err_buf, err_cap, "Could not write to wmstack.toml.");
    }
    return written;
}

const WMStackConfig *config_get(void) {
    if (!g_config_ready) {
        config_set_defaults(&g_current_config);
        g_config_ready = true;
    }
    return &g_current_config;
}

void config_set_current(const WMStackConfig *cfg) {
    if (cfg == nullptr) {
        return;
    }
    g_current_config = *cfg;
    g_config_ready   = true;
}

const wchar_t *config_get_path(void) {
    return config_get()->config_path;
}
