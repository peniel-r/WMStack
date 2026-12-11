#include "config.h"
#include "tomlc17.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static WMStackConfig g_current_config = {};
static bool          g_config_ready   = false;

static const char *DEFAULT_TOML_TEMPLATE =
    "# WMStack Configuration\n"
    "# Reload live from the system tray menu -> Reload Config.\n"
    "\n"
    "[general]\n"
    "# Default layout for monitors on startup:\n"
    "#   \"split_50_50\", \"columns_3\", \"main_60_40\", \"grid_2x2\", \"uniwindow\"\n"
    "#   (or the name of any custom [[layouts]] entry below)\n"
    "default_layout = \"split_50_50\"\n"
    "\n"
    "# Disable native Windows Snap (Aero Snap + Win+Arrows) while WMStack runs\n"
    "override_windows_snap = true\n"
    "\n"
    "# Outer edge padding in physical pixels for the Uniwindow layout\n"
    "uniwindow_padding_px = 20\n"
    "\n"
    "# Modifier key held while dragging a window to show the zone overlay:\n"
    "#   \"shift\", \"ctrl\", or \"alt\"\n"
    "drag_modifier = \"shift\"\n"
    "\n"
    "[overlay]\n"
    "# Duration (ms) to briefly preview a layout after switching with Win+Alt+L\n"
    "flash_duration_ms = 850\n"
    "\n"
    "# Card inset margin (96-DPI scaled px) for zero-padding layouts\n"
    "card_margin_px = 7\n"
    "\n"
    "# Zone preview colors (#RRGGBB) and opacity (0..255)\n"
    "inactive_fill   = \"#141A24\"\n"
    "inactive_alpha  = 108\n"
    "inactive_border = \"#738AA8\"\n"
    "active_fill     = \"#0C70D4\"\n"
    "active_alpha    = 158\n"
    "active_border   = \"#66D0FF\"\n"
    "\n"
    "# Example custom layout (uncomment to add to the Win+Alt+L layout cycle):\n"
    "# [[layouts]]\n"
    "# name = \"Ultrawide Focus\"\n"
    "# zones = [\n"
    "#   { x = 0.0,  y = 0.0, w = 0.25, h = 1.0, padding_px = 0 },\n"
    "#   { x = 0.25, y = 0.0, w = 0.50, h = 1.0, padding_px = 0 },\n"
    "#   { x = 0.75, y = 0.0, w = 0.25, h = 1.0, padding_px = 0 },\n"
    "# ]\n";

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

    // 1. Explicit CLI path
    if (explicit_path != nullptr && explicit_path[0] != L'\0') {
        wcsncpy(out_path, explicit_path, out_cap - 1);
        out_path[out_cap - 1] = L'\0';
        return true;
    }

    // 2. Portable config next to wmstack.exe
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

    // 3. Primary user config: %APPDATA%\wmstack\wmstack.toml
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

    // 4. Fallback: %USERPROFILE%\.config\wmstack\wmstack.toml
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

    // No existing config found; default to %APPDATA%\wmstack\wmstack.toml (or exe_dir)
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

void config_set_defaults(WMStackConfig *cfg) {
    if (cfg == nullptr) {
        return;
    }

    *cfg = (WMStackConfig){
        .default_layout         = "split_50_50",
        .override_windows_snap  = true,
        .uniwindow_padding_px   = 20,
        .drag_modifier_vk       = VK_SHIFT,
        .overlay_flash_ms       = 850,
        .overlay_card_margin_px = 7,
        .inactive_fill          = { 20, 26, 36, 108 },
        .inactive_border        = { 115, 138, 168, 185 },
        .active_fill            = { 12, 112, 212, 158 },
        .active_border          = { 102, 208, 255, 248 },
        .custom_layout_count    = 0,
    };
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

    d = toml_seek(root, "general.uniwindow_padding_px");
    if (d.type == TOML_INT64 && d.u.int64 >= 0 && d.u.int64 <= 400) {
        cfg->uniwindow_padding_px = (LONG)d.u.int64;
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

    d = toml_seek(root, "overlay.active_fill");
    if (d.type == TOML_STRING) {
        parse_hex_rgb(d.u.s, &cfg->active_fill.r, &cfg->active_fill.g, &cfg->active_fill.b);
    }

    d = toml_seek(root, "overlay.active_alpha");
    if (d.type == TOML_INT64) {
        cfg->active_fill.a = clamp_u8(d.u.int64);
    }

    d = toml_seek(root, "overlay.active_border");
    if (d.type == TOML_STRING) {
        parse_hex_rgb(d.u.s, &cfg->active_border.r, &cfg->active_border.g, &cfg->active_border.b);
    }
}

static void parse_custom_layouts(toml_datum_t root, WMStackConfig *cfg) {
    toml_datum_t layouts = toml_get(root, "layouts");
    if (layouts.type != TOML_ARRAY) {
        return;
    }

    for (int32_t i = 0; i < layouts.u.arr.size && cfg->custom_layout_count < CONFIG_MAX_CUSTOM_LAYOUTS; i++) {
        toml_datum_t entry = layouts.u.arr.elem[i];
        if (entry.type != TOML_TABLE) {
            continue;
        }

        toml_datum_t name_d  = toml_get(entry, "name");
        toml_datum_t zones_d = toml_get(entry, "zones");
        if (name_d.type != TOML_STRING || name_d.u.s == nullptr || name_d.u.s[0] == '\0') {
            continue;
        }
        if (zones_d.type != TOML_ARRAY || zones_d.u.arr.size <= 0) {
            continue;
        }

        ConfigCustomLayout layout = {};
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
                continue;
            }
            if (w <= 0.0 || h <= 0.0 || x < 0.0 || y < 0.0 || x + w > 1.001 || y + h > 1.001) {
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
        // Auto-create default wmstack.toml on first launch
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
    parse_overlay_section(parsed.toptab, &cfg);
    parse_custom_layouts(parsed.toptab, &cfg);

    toml_free(parsed);

    if (out_cfg != nullptr) {
        *out_cfg = cfg;
    }
    return true;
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
