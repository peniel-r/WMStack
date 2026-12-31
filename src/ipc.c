#include "ipc.h"
#include "editor.h"
#include "settings.h"
#include "hooks.h"
#include "overlay.h"
#include "panel.h"
#include "zones.h"

#include <aclapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HANDLE g_ipc_thread       = nullptr;
static HANDLE g_ipc_stop_event   = nullptr;
static HANDLE g_ipc_pipe         = INVALID_HANDLE_VALUE;
static DWORD  g_ipc_main_tid     = 0;
static HANDLE g_ipc_changed_event = nullptr;
static HANDLE g_ipc_io_event      = nullptr;
static PACL   g_ipc_dacl          = nullptr; // Used by g_ipc_sd
static SECURITY_DESCRIPTOR g_ipc_sd        = {};
static volatile LONG g_ipc_has_subscribers = 0;

constexpr DWORD  READ_TIMEOUT_MS    = 2000;
constexpr DWORD  SEND_TIMEOUT_MS    = 500;
constexpr DWORD  SETTLE_MS          = 30;
constexpr DWORD  MAX_PIPE_INSTANCES = 32;
constexpr size_t MAX_SUBSCRIBERS    = 8;

static void get_pipe_name(wchar_t *out, size_t cap) {
    ipc_get_pipe_name(out, cap);
}

static IpcRequest *request_create(void) {
    IpcRequest *req = calloc(1, sizeof(*req));
    if (req == nullptr) {
        return nullptr;
    }
    req->refs       = 1;
    req->done_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (req->done_event == nullptr) {
        free(req);
        return nullptr;
    }
    return req;
}

static void request_release(IpcRequest *req) {
    if (InterlockedDecrement(&req->refs) == 0) {
        CloseHandle(req->done_event);
        free(req);
    }
}

// Append formatted text; on truncation the position stops at the terminator, never past the buffer
static size_t json_appendf(char *dst, size_t cap, size_t pos, const char *fmt, ...) {
    if (pos + 1 >= cap) {
        return pos;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(dst + pos, cap - pos, fmt, args);
    va_end(args);
    if (n < 0) {
        return pos;
    }
    return ((size_t)n < cap - pos) ? pos + (size_t)n : cap - 1;
}

static size_t json_append_escaped(char *dst, size_t cap, size_t pos, const char *s) {
    return ipc_json_append_escaped(dst, cap, pos, s);
}

static size_t json_append_wide(char *dst, size_t cap, size_t pos, const wchar_t *ws) {
    char utf8[1024] = {}; // Room for 256 characters of any kind
    if (ws != nullptr && ws[0] != L'\0') {
        WideCharToMultiByte(CP_UTF8, 0, ws, -1, utf8, sizeof(utf8), nullptr, nullptr);
        utf8[sizeof(utf8) - 1] = '\0';
    }
    return json_append_escaped(dst, cap, pos, utf8);
}

// The text after "key": or nullptr
static const char *json_find_value(const char *json, const char *key) {
    char pattern[64] = {};
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (p == nullptr) {
        return nullptr;
    }
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') {
        return nullptr;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static bool json_extract_string(const char *json, const char *key, char *out, size_t cap) {
    if (json == nullptr || key == nullptr || out == nullptr || cap == 0) {
        return false;
    }
    out[0] = '\0';
    const char *p = json_find_value(json, key);
    if (p == nullptr || *p != '"') {
        return false;
    }
    p++;

    size_t used = 0;
    while (*p != '\0' && *p != '"') {
        char ch = *p++;
        if (ch == '\\') {
            if (*p == '\0') break;
            char esc = *p++;
            switch (esc) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                default:  ch = esc;  break;
            }
        }
        if (used + 1 < cap) {
            out[used++] = ch;
        }
    }
    out[used] = '\0';
    return (*p == '"');
}

// Window handles have 32 significant bits, also in 64-bit programs
static unsigned window_id(HWND hwnd) {
    return (unsigned)(uintptr_t)hwnd;
}

// "window": 1234, "1234" or "0x4D2". False if it is there but names no window.
static bool json_extract_window(const char *json, HWND *out) {
    const char *p = json_find_value(json, "window");
    if (p == nullptr) {
        *out = nullptr;
        return true;
    }
    p += *p == '"';
    char *end = nullptr;
    unsigned long id = strtoul(p, &end, 0);
    *out = (HWND)(LONG_PTR)(LONG)id;
    return end != p && (*end == '"' || *end == ',' || *end == '}' || *end == ' ') && IsWindow(*out);
}

static bool parse_direction(const char *arg, int *out_dx, int *out_dy) {
    if (arg == nullptr) return false;
    if (_stricmp(arg, "left") == 0)  { *out_dx = -1; *out_dy =  0; return true; }
    if (_stricmp(arg, "right") == 0) { *out_dx =  1; *out_dy =  0; return true; }
    if (_stricmp(arg, "up") == 0)    { *out_dx =  0; *out_dy = -1; return true; }
    if (_stricmp(arg, "down") == 0)  { *out_dx =  0; *out_dy =  1; return true; }
    return false;
}

static size_t append_windows(char *reply, size_t cap, size_t pos, HWND fg) {
    constexpr size_t ROOM = 6 * 1024; // For one window with the longest title, and the end
    constexpr size_t MAX_LISTED = 512;
    static WindowInfo windows[MAX_LISTED];
    size_t count = zones_list_windows(windows, MAX_LISTED);
    fg = fg != nullptr ? GetAncestor(fg, GA_ROOT) : nullptr;

    pos = json_appendf(reply, cap, pos, ",\"windows\":[");
    for (size_t i = 0; i < count && pos + ROOM < cap; i++) {
        const WindowInfo *w = &windows[i];
        wchar_t process[MAX_PATH] = {}, title[256] = {};
        DWORD   pid = 0;
        GetWindowThreadProcessId(w->hwnd, &pid);
        zones_get_process_name(w->hwnd, process, MAX_PATH);
        GetWindowTextW(w->hwnd, title, 256);
        const MonitorZones *mon = zones_get_monitor(w->hmon);
        bool shown      = mon != nullptr && w->workspace == mon->workspace;
        bool minimized  = IsIconic(w->hwnd) != 0;
        bool maximized  = IsZoomed(w->hwnd) != 0;
        bool fullscreen = w->fullscreen || (w->tiled && shown && !minimized && !maximized &&
                                            zones_window_overrides_zone(w->hwnd, mon, w->zone_idx));
        bool on_top     = (GetWindowLongPtrW(w->hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;

        pos = json_appendf(reply, cap, pos, "%s{\"id\":%u,\"pid\":%lu,\"process\":", i > 0 ? "," : "",
                           window_id(w->hwnd), pid);
        pos = json_append_wide(reply, cap, pos, process);
        pos = json_appendf(reply, cap, pos, ",\"title\":");
        pos = json_append_wide(reply, cap, pos, title);
        pos = json_appendf(reply, cap, pos, ",\"monitor\":");
        pos = json_append_wide(reply, cap, pos, mon != nullptr ? mon->device_name : L"");
        pos = json_appendf(reply, cap, pos,
                           ",\"workspace\":%zu,\"zone\":%zu,\"focused\":%s,\"hidden\":%s,\"floating\":%s,\"minimized\":%s,"
                           "\"maximized\":%s,\"fullscreen\":%s,\"always_on_top\":%s,\"title_bar_hidden\":%s}",
                           w->on_all_workspaces ? 0 : w->workspace + 1,
                           w->tiled ? w->zone_idx + 1 : 0,
                           w->hwnd == fg ? "true" : "false",
                           IsWindowVisible(w->hwnd) ? "false" : "true",
                           w->floating ? "true" : "false",
                           minimized ? "true" : "false",
                           maximized ? "true" : "false",
                           fullscreen ? "true" : "false",
                           on_top ? "true" : "false",
                           w->title_bar_hidden ? "true" : "false");
    }
    return json_appendf(reply, cap, pos, "]");
}

static void build_query_reply(char *reply, size_t cap, bool with_windows) {
    size_t pos = 0;
    HWND   fg  = GetForegroundWindow();
    bool   fg_float = (fg != nullptr && IsWindow(fg) && zones_is_floating(fg));

    HMONITOR selected_mon  = nullptr;
    size_t   selected_zone = 0;
    bool     has_selected  = zones_get_selected_zone(&selected_mon, &selected_zone, nullptr);
    HMONITOR primary_mon   = MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);

    bool fg_full = false;
    if (!fg_float && fg != nullptr && IsWindow(fg) && has_selected) {
        const MonitorZones *smon = zones_get_monitor(selected_mon);
        if (smon != nullptr && selected_zone < smon->zone_count) {
            fg_full = zones_window_overrides_zone(fg, smon, selected_zone);
        }
    }

    pos = json_appendf(reply, cap, pos, "{\"floating\":%s,\"fullscreen\":%s,\"monitors\":[",
                       fg_float ? "true" : "false", fg_full ? "true" : "false");

    size_t slot_count = zones_get_monitor_slot_count();
    bool   first_mon  = true;
    for (size_t m = 0; m < slot_count && pos + 64 < cap; m++) {
        MonitorZones *mon = zones_get_monitor_at(m);
        if (mon == nullptr || !mon->connected) {
            continue;
        }
        if (!first_mon) {
            pos = json_appendf(reply, cap, pos, ",");
        }
        first_mon = false;

        bool resized = ((int)mon->layout >= 0 && (size_t)mon->layout < MAX_LAYOUTS &&
                        mon->has_overrides[mon->layout]);

        pos = json_appendf(reply, cap, pos, "{\"device\":");
        pos = json_append_wide(reply, cap, pos, mon->device_name);
        pos = json_appendf(reply, cap, pos, ",\"primary\":%s,\"layout_id\":%d,\"resized\":%s,\"layout\":",
                           mon->handle == primary_mon ? "true" : "false",
                           (int)mon->layout,
                           resized ? "true" : "false");
        pos = json_append_wide(reply, cap, pos, zones_layout_name(mon->layout));
        pos = json_appendf(reply, cap, pos, ",\"workspace\":%zu,\"workspaces\":[", mon->workspace + 1);
        const char *separator = "";
        for (size_t i = 0; i < MAX_WORKSPACES; i++) {
            if (zones_workspace_in_use(mon, i)) {
                pos       = json_appendf(reply, cap, pos, "%s%zu", separator, i + 1);
                separator = ",";
            }
        }
        pos = json_appendf(reply, cap, pos, "],\"zones\":[");

        for (size_t z = 0; z < mon->zone_count && pos + 64 < cap; z++) {
            const ZoneStack *zs = &mon->zones[z];
            wchar_t title[256]  = {};
            size_t  active_1b   = 0;
            if (zs->count > 0) {
                size_t idx = (zs->active_idx < zs->count) ? zs->active_idx : 0;
                active_1b  = idx + 1;
                HWND hw    = zs->windows[idx];
                if (hw != nullptr && IsWindow(hw)) {
                    GetWindowTextW(hw, title, 256);
                }
            }
            if (z > 0) {
                pos = json_appendf(reply, cap, pos, ",");
            }
            pos = json_appendf(reply, cap, pos, "{\"count\":%zu,\"active_index\":%zu,\"active\":",
                               zs->count, active_1b);
            pos = json_append_wide(reply, cap, pos, title);
            pos = json_appendf(reply, cap, pos, ",\"selected\":%s}",
                               has_selected && mon->handle == selected_mon && z == selected_zone ? "true" : "false");
        }
        pos = json_appendf(reply, cap, pos, "]}");
    }

    pos = json_appendf(reply, cap, pos, "]");
    if (with_windows) {
        pos = append_windows(reply, cap, pos, fg);
    }
    json_appendf(reply, cap, pos, "}\n");
}

static size_t utf8_truncate_clean(const char *src, char *dst, size_t dst_cap, size_t max_chars) {
    if (dst_cap == 0) {
        return 0;
    }
    size_t pos   = 0;
    size_t chars = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (p != nullptr && *p != '\0' && chars < max_chars) {
        size_t clen = 1;
        if ((*p & 0x80u) == 0)         clen = 1;
        else if ((*p & 0xE0u) == 0xC0u) clen = 2;
        else if ((*p & 0xF0u) == 0xE0u) clen = 3;
        else if ((*p & 0xF8u) == 0xF0u) clen = 4;

        if (pos + clen >= dst_cap) {
            break;
        }
        for (size_t k = 0; k < clen && *p != '\0'; k++) {
            dst[pos++] = (char)*p++;
        }
        chars++;
    }
    dst[pos] = '\0';
    return pos;
}

static const char *yasb_layout_icon(LayoutId layout) {
    switch (layout) {
        case LAYOUT_SPLIT_50_50:      return "\xee\xaf\xab";     // U+EBEB
        case LAYOUT_COLUMNS_3:        return "\xee\xaf\xb7";     // U+EBF7
        case LAYOUT_MAIN_60_40_STACK: return "\xee\xaf\xae";     // U+EBEE
        case LAYOUT_GRID_2X2:         return "\xf3\xb0\x9d\x98"; // U+F0758
        case LAYOUT_UNIWINDOW:        return "\xee\xaf\xaf";     // U+EBEF
        default:                      return "\xf3\xb0\x99\xaa"; // U+F066A
    }
}

static void yasb_layout_short_name(LayoutId layout, const char *full_utf8, bool resized,
                                   char *out, size_t cap) {
    const char *base = nullptr;
    switch (layout) {
        case LAYOUT_SPLIT_50_50:      base = "50/50";      break;
        case LAYOUT_COLUMNS_3:        base = "3-Col";      break;
        case LAYOUT_MAIN_60_40_STACK: base = "60/40";      break;
        case LAYOUT_GRID_2X2:         base = "2\xc3\x97" "2"; break;
        case LAYOUT_UNIWINDOW:        base = "Uni";        break;
        case LAYOUT_MASTER_STACK:     base = "Master";     break;
        case LAYOUT_BSP:              base = "BSP";        break;
        default:                      break;
    }
    char short_buf[64] = {};
    if (base != nullptr) {
        snprintf(short_buf, sizeof(short_buf), "%s", base);
    } else {
        utf8_truncate_clean(full_utf8, short_buf, sizeof(short_buf), 10);
    }
    snprintf(out, cap, "%s%s", short_buf, resized ? "\xc2\xb7" : "");
}

static void build_yasb_offline_reply(char *reply, size_t cap) {
    ipc_build_yasb_offline_reply(reply, cap);
}

static size_t connected_monitors(MonitorZones *out[static MAX_MONITORS]) {
    size_t count = 0;
    size_t slots = zones_get_monitor_slot_count();
    for (size_t i = 0; i < slots && count < MAX_MONITORS; i++) {
        MonitorZones *m = zones_get_monitor_at(i);
        if (m != nullptr && m->connected) {
            out[count++] = m;
        }
    }
    return count;
}

// `name` is primary, secondary, a number from 1 or a device name such as \\.\DISPLAY2.
// Returns nullptr if there is no such monitor.
static MonitorZones *find_monitor(const char *name, MonitorZones *const *connected, size_t count) {
    HMONITOR primary = MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (_stricmp(name, "primary") == 0) {
        return zones_get_monitor(primary);
    }
    if (name[0] >= '1' && name[0] <= '9') {
        int idx = atoi(name);
        return (size_t)idx <= count ? connected[idx - 1] : nullptr;
    }
    bool    secondary       = _stricmp(name, "secondary") == 0;
    wchar_t device[CCHDEVICENAME] = {};
    MultiByteToWideChar(CP_UTF8, 0, name, -1, device, CCHDEVICENAME - 1);
    for (size_t i = 0; i < count; i++) {
        if (secondary ? connected[i]->handle != primary
                      : device[0] != L'\0' && _wcsicmp(connected[i]->device_name, device) == 0) {
            return connected[i];
        }
    }
    return nullptr;
}

static MonitorZones *resolve_yasb_monitor(const char *arg, HWND active,
                                          size_t *out_mon_1b, size_t *out_mon_total) {
    MonitorZones *connected[MAX_MONITORS] = {};
    size_t        conn_count              = connected_monitors(connected);
    if (out_mon_total != nullptr) {
        *out_mon_total = conn_count;
    }
    if (conn_count == 0) {
        if (out_mon_1b != nullptr) *out_mon_1b = 0;
        return nullptr;
    }

    MonitorZones *chosen = arg != nullptr ? find_monitor(arg, connected, conn_count) : nullptr;
    if (chosen == nullptr && arg != nullptr && _stricmp(arg, "secondary") == 0) {
        chosen = find_monitor("primary", connected, conn_count);
    }

    if (chosen == nullptr || !chosen->connected) {
        chosen = zones_get_monitor(zones_get_target_monitor(active));
    }
    if (chosen == nullptr || !chosen->connected) {
        chosen = connected[0];
    }

    size_t mon_1b = 1;
    for (size_t i = 0; i < conn_count; i++) {
        if (connected[i] == chosen) {
            mon_1b = i + 1;
            break;
        }
    }
    if (out_mon_1b != nullptr) {
        *out_mon_1b = mon_1b;
    }
    return chosen;
}

static void build_yasb_reply(const char *arg, char *reply, size_t cap) {
    HWND   active    = GetForegroundWindow();
    size_t mon_1b    = 0;
    size_t mon_total = 0;
    MonitorZones *mon = resolve_yasb_monitor(arg, active, &mon_1b, &mon_total);
    if (mon == nullptr) {
        build_yasb_offline_reply(reply, cap);
        return;
    }

    HMONITOR selected_mon  = nullptr;
    size_t   selected_zone = 0;
    bool     has_selected  = zones_get_selected_zone(&selected_mon, &selected_zone, nullptr);
    bool     mon_selected  = has_selected && mon->handle == selected_mon && selected_zone < mon->zone_count;

    size_t focus_zone = 0;
    if (mon_selected) {
        focus_zone = selected_zone;
    } else {
        for (size_t z = 0; z < mon->zone_count; z++) {
            if (mon->zones[z].count > 0) {
                focus_zone = z;
                break;
            }
        }
    }

    bool is_float = false;
    bool is_full  = false;
    if (active != nullptr && IsWindow(active)) {
        HMONITOR fg_mon = MonitorFromWindow(active, MONITOR_DEFAULTTONEAREST);
        if (fg_mon == mon->handle && zones_is_floating(active)) {
            is_float = true;
        } else if (mon_selected && zones_window_overrides_zone(active, mon, focus_zone)) {
            is_full = true;
        }
    }

    bool resized = ((int)mon->layout >= 0 && (size_t)mon->layout < MAX_LAYOUTS &&
                    mon->has_overrides[mon->layout]);

    char layout_utf8[128] = {};
    const wchar_t *wlayout = zones_layout_name(mon->layout);
    if (wlayout != nullptr) {
        WideCharToMultiByte(CP_UTF8, 0, wlayout, -1, layout_utf8, sizeof(layout_utf8), nullptr, nullptr);
        layout_utf8[sizeof(layout_utf8) - 1] = '\0';
    }

    char layout_short[64] = {};
    yasb_layout_short_name(mon->layout, layout_utf8, resized, layout_short, sizeof(layout_short));
    const char *layout_icon = yasb_layout_icon(mon->layout);

    char   zones_dots[128]    = {};
    size_t dots_pos           = 0;
    char   zones_compact[192] = {};
    size_t comp_pos           = 0;
    size_t total_windows      = 0;

    for (size_t z = 0; z < mon->zone_count; z++) {
        const ZoneStack *zs = &mon->zones[z];
        total_windows += zs->count;
        bool z_sel = mon_selected && z == selected_zone;

        const char *dot = "\xe2\x97\x8b"; // ○ empty
        if (z_sel && zs->count > 1)      dot = "\xe2\x97\x89"; // ◉ selected + stack
        else if (z_sel)                  dot = "\xe2\x97\x8f"; // ● selected
        else if (zs->count > 1)          dot = "\xe2\x97\x8e"; // ◎ stack
        else if (zs->count == 1)         dot = "\xe2\x80\xa2"; // • occupied

        dots_pos = json_appendf(zones_dots, sizeof(zones_dots), dots_pos, "%s%s", z > 0 ? " " : "", dot);
        if (zs->count > 1) {
            size_t a1 = (zs->active_idx < zs->count ? zs->active_idx : 0) + 1;
            comp_pos = json_appendf(zones_compact, sizeof(zones_compact), comp_pos,
                                    "%sZ%zu:%zu/%zu", z > 0 ? " " : "", z + 1, a1, zs->count);
        } else {
            comp_pos = json_appendf(zones_compact, sizeof(zones_compact), comp_pos,
                                    "%sZ%zu:%zu", z > 0 ? " " : "", z + 1, zs->count);
        }
    }

    const ZoneStack *fzs = (focus_zone < mon->zone_count) ? &mon->zones[focus_zone] : nullptr;
    size_t stack_cnt = (fzs != nullptr) ? fzs->count : 0;
    size_t stack_act = (stack_cnt > 0) ? ((fzs->active_idx < stack_cnt ? fzs->active_idx : 0) + 1) : 0;

    const char *mode_icon = "\xee\xaf\xb2"; // U+EBF2
    char stack_label[32]  = {};
    char badge[32]        = {};

    if (is_float) {
        mode_icon = "\xef\x8b\x92"; // U+F2D2
        snprintf(stack_label, sizeof(stack_label), "Float");
        snprintf(badge, sizeof(badge), "Float");
    } else if (is_full) {
        mode_icon = "\xf3\xb0\x8a\x93"; // U+F0293
        snprintf(stack_label, sizeof(stack_label), "Full");
        snprintf(badge, sizeof(badge), "Full");
    } else if (stack_cnt > 1) {
        mode_icon = "\xf3\xb0\x8c\xa8"; // U+F0328
        snprintf(stack_label, sizeof(stack_label), "%zu/%zu", stack_act, stack_cnt);
        snprintf(badge, sizeof(badge), "%zu/%zu", stack_act, stack_cnt);
    } else {
        snprintf(stack_label, sizeof(stack_label), "%zu/%zu", stack_act, stack_cnt);
        if (mon_selected) {
            snprintf(badge, sizeof(badge), "Z%zu", selected_zone + 1);
        } else {
            snprintf(badge, sizeof(badge), "M%zu", mon_1b);
        }
    }

    char tip_layout[512] = {};
    snprintf(tip_layout, sizeof(tip_layout),
             "WMStack \xc2\xb7 %s%s\n"
             "Monitor %zu/%zu \xc2\xb7 %zu zone%s \xc2\xb7 %zu tiled window%s\n"
             "Left: Layout Picker \xc2\xb7 Right: Next Layout \xc2\xb7 Middle: Reset Splits",
             layout_utf8,
             resized ? " (custom split)" : "",
             mon_1b, mon_total,
             mon->zone_count, mon->zone_count == 1 ? "" : "s",
             total_windows, total_windows == 1 ? "" : "s");

    char   tip_zones[1536] = {};
    size_t tz_pos          = 0;
    tz_pos = json_appendf(tip_zones, sizeof(tip_zones), tz_pos, "WMStack Zones \xc2\xb7 %s", layout_utf8);
    if (is_float) {
        tz_pos = json_appendf(tip_zones, sizeof(tip_zones), tz_pos, " (Focused window floating)");
    } else if (is_full) {
        tz_pos = json_appendf(tip_zones, sizeof(tip_zones), tz_pos, " (Focused window fullscreen)");
    }

    for (size_t z = 0; z < mon->zone_count; z++) {
        const ZoneStack *zs = &mon->zones[z];
        bool z_sel          = mon_selected && z == selected_zone;
        const char *prefix  = z_sel ? "\n\xe2\x96\xb8 " : "\n  ";
        if (zs->count == 0) {
            tz_pos = json_appendf(tip_zones, sizeof(tip_zones), tz_pos, "%sZone %zu: Empty", prefix, z + 1);
        } else {
            size_t idx = (zs->active_idx < zs->count) ? zs->active_idx : 0;
            wchar_t wtitle[128] = {};
            HWND hw = zs->windows[idx];
            if (hw != nullptr && IsWindow(hw)) {
                GetWindowTextW(hw, wtitle, 128);
            }
            char utitle[256] = {};
            if (wtitle[0] != L'\0') {
                WideCharToMultiByte(CP_UTF8, 0, wtitle, -1, utitle, sizeof(utitle), nullptr, nullptr);
                utitle[sizeof(utitle) - 1] = '\0';
            } else {
                snprintf(utitle, sizeof(utitle), "(untitled)");
            }
            char short_title[96] = {};
            utf8_truncate_clean(utitle, short_title, sizeof(short_title), 44);
            tz_pos = json_appendf(tip_zones, sizeof(tip_zones), tz_pos,
                                  "%sZone %zu [%zu/%zu]: %s%s",
                                  prefix, z + 1, idx + 1, zs->count,
                                  short_title, (strlen(utitle) > strlen(short_title)) ? "\xe2\x80\xa6" : "");
        }
    }
    json_appendf(tip_zones, sizeof(tip_zones), tz_pos,
                 "\nLeft: Cycle Stack \xc2\xb7 Right: Stack Picker \xc2\xb7 Middle: Toggle Float");

    size_t pos = 0;
    pos = json_appendf(reply, cap, pos,
                       "{\"online\":true,\"monitor\":%zu,\"monitor_count\":%zu,\"workspace\":%zu,\"device\":",
                       mon_1b, mon_total, mon->workspace + 1);
    pos = json_append_wide(reply, cap, pos, mon->device_name);
    pos = json_appendf(reply, cap, pos, ",\"layout\":");
    pos = json_append_escaped(reply, cap, pos, layout_utf8);
    pos = json_appendf(reply, cap, pos, ",\"layout_short\":");
    pos = json_append_escaped(reply, cap, pos, layout_short);
    pos = json_appendf(reply, cap, pos, ",\"layout_icon\":");
    pos = json_append_escaped(reply, cap, pos, layout_icon);
    pos = json_appendf(reply, cap, pos, ",\"zones_dots\":");
    pos = json_append_escaped(reply, cap, pos, zones_dots);
    pos = json_appendf(reply, cap, pos, ",\"zones_compact\":");
    pos = json_append_escaped(reply, cap, pos, zones_compact);
    pos = json_appendf(reply, cap, pos,
                       ",\"selected_zone\":%zu,\"zone_count\":%zu,"
                       "\"stack_active\":%zu,\"stack_count\":%zu,\"total_windows\":%zu,"
                       "\"mode_icon\":",
                       mon_selected ? (selected_zone + 1) : 0, mon->zone_count,
                       stack_act, stack_cnt, total_windows);
    pos = json_append_escaped(reply, cap, pos, mode_icon);
    pos = json_appendf(reply, cap, pos, ",\"stack_label\":");
    pos = json_append_escaped(reply, cap, pos, stack_label);
    pos = json_appendf(reply, cap, pos, ",\"badge\":");
    pos = json_append_escaped(reply, cap, pos, badge);
    pos = json_appendf(reply, cap, pos,
                       ",\"floating\":%s,\"fullscreen\":%s,\"resized\":%s,\"tooltip_layout\":",
                       is_float ? "true" : "false",
                       is_full ? "true" : "false",
                       resized ? "true" : "false");
    pos = json_append_escaped(reply, cap, pos, tip_layout);
    pos = json_appendf(reply, cap, pos, ",\"tooltip_zones\":");
    pos = json_append_escaped(reply, cap, pos, tip_zones);
    json_appendf(reply, cap, pos, "}\n");
}

typedef struct {
    HMONITOR hmon;
    size_t   zone;
    bool     tiled;
} Place;

static Place place_of(HWND hwnd) {
    Place p = {};
    p.tiled = zones_find_window(hwnd, &p.hmon, &p.zone, nullptr);
    return p;
}

static bool same_place(Place a, Place b) {
    return a.tiled == b.tiled && (!a.tiled || (a.hmon == b.hmon && a.zone == b.zone));
}

// Why a window is not where it was sent
static const char *not_tiled_reason(HWND hwnd) {
    return zones_is_floating(hwnd) ? "the window is floating" : "the window cannot be tiled";
}

static const char *snap_window(HWND hwnd, HMONITOR hmon, int zone, bool *moved) {
    const MonitorZones *mon = zones_get_monitor(hmon);
    if (zone < 1 || mon == nullptr || (size_t)zone > mon->zone_count) {
        return "zone out of range for current layout";
    }
    Place before = place_of(hwnd), wanted = { .hmon = mon->handle, .zone = (size_t)(zone - 1), .tiled = true };
    zones_add_window(wanted.hmon, wanted.zone, hwnd);
    Place after = place_of(hwnd);
    *moved = !same_place(before, after);
    if (after.tiled && after.hmon == wanted.hmon && zones_layout_is_dynamic(mon->layout)) {
        return nullptr; // Closing the zone it left may have changed the number
    }
    return same_place(after, wanted) ? nullptr
         : after.tiled               ? "the window could not be placed there"
                                     : not_tiled_reason(hwnd);
}

static const char *move_window(HWND hwnd, const char *direction, bool *moved) {
    int dx = 0, dy = 0;
    if (!parse_direction(direction, &dx, &dy)) {
        return "direction must be left, right, up, or down";
    }
    Place before = place_of(hwnd);
    zones_move_window_direction(hwnd, dx, dy);
    Place after = place_of(hwnd);
    *moved = !same_place(before, after);
    return after.tiled ? nullptr : not_tiled_reason(hwnd);
}

static const char *send_window(HWND hwnd, const char *monitor, bool *moved) {
    Place    place = place_of(hwnd);
    HMONITOR from  = place.tiled ? place.hmon : MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    HMONITOR to    = nullptr;
    if (monitor[0] == '\0' || _stricmp(monitor, "next") == 0) {
        to = zones_neighbor_monitor(from, 1);
    } else if (_stricmp(monitor, "prev") == 0) {
        to = zones_neighbor_monitor(from, -1);
    } else {
        MonitorZones *connected[MAX_MONITORS] = {};
        size_t        count                   = connected_monitors(connected);
        MonitorZones *mon                     = find_monitor(monitor, connected, count);
        to = mon != nullptr ? mon->handle : nullptr;
    }
    const char *error = zones_send_to_monitor(hwnd, to);
    *moved = error == nullptr && from != to;
    return error;
}

// "<workspace>", next, prev or last on the focused monitor, or "<monitor>:<workspace>"
static const char *show_workspace(char *arg, HMONITOR *hmon) {
    char *sep = strrchr(arg, ':');
    if (sep != nullptr) {
        MonitorZones *connected[MAX_MONITORS] = {};
        size_t        count                   = connected_monitors(connected);
        *sep = '\0';
        MonitorZones *chosen = find_monitor(arg, connected, count);
        if (chosen == nullptr) {
            return "unknown monitor";
        }
        *hmon = chosen->handle;
        arg   = sep + 1;
    }
    if (editor_is_open()) {
        return "the layout editor is open";
    }
    panel_close(); // It shows the workspace that is left
    const MonitorZones *mon = zones_get_monitor(*hmon);
    size_t index = _stricmp(arg, "next") == 0                   ? zones_neighbor_workspace(*hmon, 1)
                 : _stricmp(arg, "prev") == 0                   ? zones_neighbor_workspace(*hmon, -1)
                 : _stricmp(arg, "last") == 0 && mon != nullptr ? mon->last_workspace
                                                                : (size_t)atoi(arg) - 1; // 0 becomes too large
    return zones_show_workspace(*hmon, index);
}

static const char *send_to_workspace(HWND hwnd, const char *arg, bool *moved) {
    const MonitorZones *mon    = zones_get_monitor(zones_get_focused_monitor(hwnd));
    bool                before = IsWindowVisible(hwnd) != 0;
    const char *error = zones_send_to_workspace(hwnd, (size_t)atoi(arg) - 1);
    *moved = error == nullptr && mon != nullptr && before != (IsWindowVisible(hwnd) != 0);
    return error;
}

// Commands about one window, for which "window" replaces the focused one
static bool takes_window(const char *cmd) {
    static const char *const NAMES[] = {
        "snap", "move", "move_left", "move_right", "move_up", "move_down", "float", "toggle_float", "fullscreen",
        "toggle_fullscreen", "close", "close_window", "minimize", "minimize_window", "maximize", "toggle_maximize",
        "always_on_top", "toggle_always_on_top", "send_to_monitor", "send_to_next_monitor", "send_to_prev_monitor",
        "title_bar", "toggle_title_bar", "send_to_workspace",
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        if (_stricmp(cmd, NAMES[i]) == 0) {
            return true;
        }
    }
    return _strnicmp(cmd, "snap_zone_", 10) == 0 || _strnicmp(cmd, "send_to_workspace_", 18) == 0;
}

static void dispatch_request(IpcRequest *req, void (*on_reload)(void)) {
    char cmd[64]  = {};
    char arg[128] = {};
    if (!json_extract_string(req->request, "cmd", cmd, sizeof(cmd))) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"missing cmd\"}\n");
        return;
    }
    json_extract_string(req->request, "arg", arg, sizeof(arg));

    HWND chosen = nullptr;
    if (!json_extract_window(req->request, &chosen)) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"no such window\"}\n");
        return;
    }
    if (chosen != nullptr && !takes_window(cmd)) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"this command does not take a window\"}\n");
        return;
    }

    // "state" is what subscribers get. Without the windows, because their readers may have small buffers.
    bool is_query = _stricmp(cmd, "query") == 0;
    if (is_query || _stricmp(cmd, "state") == 0) {
        hooks_sync_virtual_desktop();
        build_query_reply(req->reply, sizeof(req->reply), is_query);
        return;
    }

    if (_stricmp(cmd, "yasb") == 0) {
        hooks_sync_virtual_desktop();
        build_yasb_reply(arg, req->reply, sizeof(req->reply));
        return;
    }

    if (_stricmp(cmd, "reload") == 0) {
        if (on_reload != nullptr) {
            on_reload();
        }
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        return;
    }

    if (_stricmp(cmd, "quit") == 0) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        PostQuitMessage(0);
        return;
    }

    if (!hooks_sync_virtual_desktop()) {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"virtual desktop unavailable\"}\n");
        return;
    }

    // For scripts and tests: write session.toml now, or delete it
    if (_stricmp(cmd, "session") == 0) {
        const char *error = _stricmp(arg, "save") == 0   ? (session_save_now() ? nullptr : "could not write session.toml")
                          : _stricmp(arg, "forget") == 0 ? (session_forget() ? nullptr : "could not delete session.toml")
                                                         : "session expects save or forget";
        snprintf(req->reply, sizeof(req->reply), error == nullptr ? "{\"ok\":true}\n" : "{\"ok\":false,\"error\":\"%s\"}\n",
                 error);
        return;
    }

    HWND     active = chosen != nullptr ? chosen : GetForegroundWindow();
    HMONITOR hmon   = zones_get_target_monitor(active);
    if (chosen != nullptr) {
        Place place = place_of(chosen);
        hmon = place.tiled ? place.hmon : MonitorFromWindow(chosen, MONITOR_DEFAULTTONEAREST);
    }

    bool places = false; // The reply says whether the window is somewhere else now
    bool moved  = false;
    bool ok     = true;
    const char *err = nullptr;

    if (_stricmp(cmd, "layout") == 0) {
        if (zones_set_layout_by_name(hmon, arg)) {
            overlay_update_selection_border();
            overlay_flash_layout(hmon);
        } else {
            ok  = false;
            err = "unknown layout";
        }
    } else if (_stricmp(cmd, "snap") == 0) {
        err    = snap_window(active, hmon, atoi(arg), &moved);
        ok     = err == nullptr;
        places = true;
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "cycle") == 0) {
        if (_stricmp(arg, "prev") == 0) {
            zones_cycle_active_stack(active, -1);
            overlay_update_selection_border();
        } else if (_stricmp(arg, "next") == 0) {
            zones_cycle_active_stack(active, 1);
            overlay_update_selection_border();
        } else if (_stricmp(arg, "layout") == 0) {
            zones_cycle_layout(hmon);
            overlay_update_selection_border();
            overlay_flash_layout(hmon);
        } else {
            ok  = false;
            err = "cycle expects prev, next, or layout";
        }
    } else if (_stricmp(cmd, "move") == 0 || _strnicmp(cmd, "move_", 5) == 0) {
        err    = move_window(active, cmd[4] == '_' ? cmd + 5 : arg, &moved);
        ok     = err == nullptr;
        places = true;
        overlay_update_selection_border();
    } else if (_strnicmp(cmd, "send_to_", 8) == 0) {
        err = _stricmp(cmd, "send_to_monitor") == 0      ? send_window(active, arg, &moved)
            : _stricmp(cmd, "send_to_next_monitor") == 0 ? send_window(active, "next", &moved)
            : _stricmp(cmd, "send_to_prev_monitor") == 0 ? send_window(active, "prev", &moved)
            : _stricmp(cmd, "send_to_workspace") == 0    ? send_to_workspace(active, arg, &moved)
            : _strnicmp(cmd, "send_to_workspace_", 18) == 0 ? send_to_workspace(active, cmd + 18, &moved)
                                                         : "unknown command";
        ok     = err == nullptr;
        places = true;
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "workspace") == 0 || _strnicmp(cmd, "workspace_", 10) == 0 ||
               _stricmp(cmd, "next_workspace") == 0 || _stricmp(cmd, "prev_workspace") == 0 ||
               _stricmp(cmd, "last_workspace") == 0) {
        char     *name    = cmd[9] == '\0' ? arg : cmd[9] == '_' ? cmd + 10 : cmd;
        HMONITOR  focused = zones_get_focused_monitor(active);
        if (name == cmd) {
            cmd[4] = '\0'; // next, prev or last
        }
        err = show_workspace(name, &focused);
        ok  = err == nullptr;
        overlay_show_workspace(focused);
    } else if (_stricmp(cmd, "close") == 0 || _stricmp(cmd, "close_window") == 0) {
        err = zones_close_window(active);
        ok  = err == nullptr;
    } else if (_stricmp(cmd, "minimize") == 0 || _stricmp(cmd, "minimize_window") == 0) {
        err = zones_minimize_window(active);
        ok  = err == nullptr;
    } else if (_stricmp(cmd, "maximize") == 0 || _stricmp(cmd, "toggle_maximize") == 0) {
        err = zones_toggle_maximize(active);
        ok  = err == nullptr;
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "always_on_top") == 0 || _stricmp(cmd, "toggle_always_on_top") == 0) {
        err = zones_toggle_always_on_top(active);
        ok  = err == nullptr;
    } else if (_stricmp(cmd, "title_bar") == 0 || _stricmp(cmd, "toggle_title_bar") == 0) {
        err = zones_toggle_title_bar(active);
        ok  = err == nullptr;
    } else if (_stricmp(cmd, "select") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_select_direction(dx, dy);
            overlay_show_explicit_selection();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "swap") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_swap_direction(dx, dy);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "last") == 0 || _stricmp(cmd, "last_window") == 0) {
        zones_focus_last();
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "grow") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_resize_zone(hmon, dx, dy, true);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "shrink") == 0) {
        int dx = 0, dy = 0;
        if (parse_direction(arg, &dx, &dy)) {
            zones_resize_zone(hmon, dx, dy, false);
            overlay_update_selection_border();
        } else {
            ok  = false;
            err = "direction must be left, right, up, or down";
        }
    } else if (_stricmp(cmd, "reset") == 0 || _stricmp(cmd, "reset_layout") == 0) {
        zones_reset_layout(hmon);
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "float") == 0 || _stricmp(cmd, "toggle_float") == 0) {
        zones_toggle_float(active);
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "fullscreen") == 0 || _stricmp(cmd, "toggle_fullscreen") == 0) {
        zones_toggle_fullscreen(active);
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "select_left") == 0) { zones_select_direction(-1,  0); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "select_right") == 0)  { zones_select_direction( 1,  0); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "select_up") == 0)     { zones_select_direction( 0, -1); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "select_down") == 0)   { zones_select_direction( 0,  1); overlay_show_explicit_selection(); }
    else if (_stricmp(cmd, "grow_left") == 0)     { zones_resize_zone(hmon, -1,  0, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "grow_right") == 0)    { zones_resize_zone(hmon,  1,  0, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "grow_up") == 0)       { zones_resize_zone(hmon,  0, -1, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "grow_down") == 0)     { zones_resize_zone(hmon,  0,  1, true);  overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_left") == 0)   { zones_resize_zone(hmon, -1,  0, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_right") == 0)  { zones_resize_zone(hmon,  1,  0, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_up") == 0)     { zones_resize_zone(hmon,  0, -1, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "shrink_down") == 0)   { zones_resize_zone(hmon,  0,  1, false); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "swap_left") == 0)     { zones_swap_direction(-1,  0); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "swap_right") == 0)    { zones_swap_direction( 1,  0); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "swap_up") == 0)       { zones_swap_direction( 0, -1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "swap_down") == 0)     { zones_swap_direction( 0,  1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "cycle_prev") == 0)    { zones_cycle_active_stack(active, -1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "cycle_next") == 0)    { zones_cycle_active_stack(active,  1); overlay_update_selection_border(); }
    else if (_stricmp(cmd, "cycle_layout") == 0)  { zones_cycle_layout(hmon); overlay_update_selection_border(); overlay_flash_layout(hmon); }
    else if (_strnicmp(cmd, "snap_zone_", 10) == 0 && cmd[10] >= '1' && cmd[10] <= '8' && cmd[11] == '\0') {
        err    = snap_window(active, hmon, cmd[10] - '0', &moved);
        ok     = err == nullptr;
        places = true;
        overlay_update_selection_border();
    } else if (_stricmp(cmd, "select_zone") == 0) {
        // "<zone>" on the active monitor, or "<monitor>:<zone>"
        MonitorZones *mon  = zones_get_monitor(hmon);
        const char   *zone = arg;
        char         *sep  = strrchr(arg, ':');
        if (sep != nullptr) {
            MonitorZones *connected[MAX_MONITORS] = {};
            size_t        count                   = connected_monitors(connected);
            *sep = '\0';
            zone = sep + 1;
            mon  = find_monitor(arg, connected, count);
        }
        int z = atoi(zone);
        if (mon == nullptr) {
            ok  = false;
            err = "unknown monitor";
        } else if (z >= 1 && (size_t)z <= mon->zone_count) {
            size_t zidx = (size_t)(z - 1);
            zones_set_selected_zone(mon->handle, zidx);
            const ZoneStack *zs = &mon->zones[zidx];
            if (zs->count > 0) {
                size_t aidx = (zs->active_idx < zs->count) ? zs->active_idx : 0;
                zones_activate_window(zs->windows[aidx]);
            }
            overlay_show_explicit_selection();
        } else {
            ok  = false;
            err = "zone out of range for current layout";
        }
    } else if (_stricmp(cmd, "layout_picker") == 0 || _stricmp(cmd, "pick_layout") == 0) {
        if (panel_is_open() || panel_closed_just_now()) {
            panel_close();
        } else {
            POINT cursor = {};
            GetCursorPos(&cursor);
            HMONITOR cmon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
            panel_show_layouts(cmon != nullptr ? cmon : hmon, cursor);
        }
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        return;
    } else if (_stricmp(cmd, "stack_picker") == 0 || _stricmp(cmd, "pick_stack") == 0) {
        if (panel_is_open() || panel_closed_just_now()) {
            panel_close();
        } else {
            HMONITOR smon = nullptr;
            size_t   sidx = 0;
            if ((zones_find_window(active, &smon, &sidx, nullptr) ||
                 zones_get_selected_zone(&smon, &sidx, nullptr)) &&
                panel_show_stack(smon, sidx)) {
                // Opened native stack picker
            } else {
                overlay_reveal_selection_border();
                overlay_show_stack_indicator_for_selected();
            }
        }
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        return;
    } else if (_stricmp(cmd, "settings") == 0) {
        panel_close();
        settings_toggle(hmon);
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        return;
    } else if (_stricmp(cmd, "edit_layout") == 0) {
        if (editor_is_open()) {
            editor_close();
        } else {
            panel_close();
            editor_open(hmon);
        }
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true}\n");
        return;
    } else {
        ok  = false;
        err = "unknown command";
    }

    if (ok) {
        overlay_reveal_selection_border();
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":true%s}\n",
                 !places ? "" : moved ? ",\"moved\":true" : ",\"moved\":false");
    } else {
        snprintf(req->reply, sizeof(req->reply), "{\"ok\":false,\"error\":\"%s\"}\n",
                 err != nullptr ? err : "failed");
    }
}

void ipc_dispatch_request(IpcRequest *req, void (*on_reload)(void)) {
    if (req == nullptr) {
        return;
    }
    dispatch_request(req, on_reload);
    SetEvent(req->done_event);
    request_release(req);
}

// One read or write, limited in time so that an idle client cannot block everyone else
static bool pipe_transfer(HANDLE pipe, bool write, char *buf, DWORD len, DWORD timeout_ms, DWORD *done) {
    *done = 0;
    ResetEvent(g_ipc_io_event);
    OVERLAPPED ov = { .hEvent = g_ipc_io_event };
    BOOL ok = write ? WriteFile(pipe, buf, len, nullptr, &ov) : ReadFile(pipe, buf, len, nullptr, &ov);
    if (!ok && GetLastError() != ERROR_IO_PENDING) {
        return false;
    }
    HANDLE waits[2] = { g_ipc_stop_event, g_ipc_io_event };
    if (WaitForMultipleObjects(2, waits, FALSE, timeout_ms) != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe, &ov);
    }
    return GetOverlappedResult(pipe, &ov, done, TRUE) && *done > 0;
}

static bool pipe_send(HANDLE pipe, char *text) {
    DWORD len = (DWORD)strlen(text), done = 0;
    return pipe_transfer(pipe, true, text, len, SEND_TIMEOUT_MS, &done) && done == len;
}

static bool pipe_read_line(HANDLE pipe, char *line, size_t cap) {
    ULONGLONG deadline = GetTickCount64() + READ_TIMEOUT_MS;
    size_t    total    = 0;
    while (total + 1 < cap) {
        ULONGLONG now = GetTickCount64();
        DWORD     got = 0;
        if (now >= deadline ||
            !pipe_transfer(pipe, false, line + total, (DWORD)(cap - 1 - total), (DWORD)(deadline - now), &got)) {
            return false;
        }
        char *end = memchr(line + total, '\n', got);
        total += got;
        if (end != nullptr) {
            *end = '\0';
            if (end > line && end[-1] == '\r') {
                end[-1] = '\0';
            }
            return line[0] != '\0';
        }
    }
    return false;
}

// Runs the request on the main thread. False if it did not answer in time.
static bool run_on_main_thread(IpcRequest *req) {
    // The main thread holds its own reference: it may only get to it after we give up
    InterlockedIncrement(&req->refs);
    if (!PostThreadMessageW(g_ipc_main_tid, WM_WMSTACK_IPC, (WPARAM)req, 0)) {
        request_release(req);
        return false;
    }
    HANDLE waits[2] = { g_ipc_stop_event, req->done_event };
    return WaitForMultipleObjects(2, waits, FALSE, 5000) == WAIT_OBJECT_0 + 1;
}

static HANDLE create_pipe_instance(bool first) {
    wchar_t pipe_name[64] = {};
    get_pipe_name(pipe_name, 64);
    SECURITY_ATTRIBUTES sa = { .nLength = sizeof(sa), .lpSecurityDescriptor = &g_ipc_sd, .bInheritHandle = FALSE };
    return CreateNamedPipeW(pipe_name,
                            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            MAX_PIPE_INSTANCES, 65536, 1024, 0, &sa);
}

// Disconnecting throws away what the client has not read yet, so wait for it, but not here
static DWORD WINAPI finish_pipe(LPVOID param) {
    HANDLE pipe = (HANDLE)param;
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return 0;
}

// Used by the pipe thread only
static HANDLE g_subscribers[MAX_SUBSCRIBERS] = {};
static size_t g_subscriber_count             = 0;
static char   g_sent_state[sizeof(((IpcRequest *)nullptr)->reply)] = {};

static void drop_subscriber(size_t i) {
    CloseHandle(g_subscribers[i]);
    g_subscribers[i] = g_subscribers[--g_subscriber_count];
    InterlockedExchange(&g_ipc_has_subscribers, g_subscriber_count > 0);
}

// Sends a line only if it differs from the last one
static void broadcast_state(const char *state) {
    if (strcmp(state, g_sent_state) == 0) {
        return;
    }
    strcpy(g_sent_state, state);
    for (size_t i = g_subscriber_count; i-- > 0;) {
        if (!pipe_send(g_subscribers[i], g_sent_state)) {
            drop_subscriber(i); // Gone, or too slow to keep up
        }
    }
}

static void send_state_to_subscribers(void) {
    IpcRequest *req = request_create();
    if (req == nullptr) {
        return;
    }
    strcpy(req->request, "{\"cmd\":\"state\"}");
    if (run_on_main_thread(req)) {
        broadcast_state(req->reply);
    }
    request_release(req);
}

static bool add_subscriber(HANDLE pipe) {
    for (size_t i = g_subscriber_count; i-- > 0;) {
        DWORD waiting = 0;
        if (!PeekNamedPipe(g_subscribers[i], nullptr, 0, nullptr, &waiting, nullptr)) {
            drop_subscriber(i);
        }
    }
    if (g_subscriber_count >= MAX_SUBSCRIBERS) {
        char full[] = "{\"ok\":false,\"error\":\"too many subscribers\"}\n";
        pipe_send(pipe, full);
        return false;
    }
    IpcRequest *req = request_create();
    if (req == nullptr) {
        return false;
    }
    strcpy(req->request, "{\"cmd\":\"state\"}");
    bool ok = run_on_main_thread(req) && pipe_send(pipe, req->reply);
    if (ok) {
        broadcast_state(req->reply); // Or the next change would repeat this line to the new one
        g_subscribers[g_subscriber_count++] = pipe;
        InterlockedExchange(&g_ipc_has_subscribers, 1);
        SetEvent(g_ipc_changed_event); // Something may have changed in between
    }
    request_release(req);
    return ok;
}

// Returns true if the client subscribed, which keeps its pipe open
static bool serve_client(HANDLE pipe, bool can_subscribe) {
    IpcRequest *req = request_create();
    if (req == nullptr) {
        return false;
    }
    bool subscribed = false;
    if (pipe_read_line(pipe, req->request, sizeof(req->request))) {
        char cmd[64] = {};
        json_extract_string(req->request, "cmd", cmd, sizeof(cmd));
        if (_stricmp(cmd, "subscribe") == 0) {
            subscribed = can_subscribe && add_subscriber(pipe);
        } else if (run_on_main_thread(req)) {
            pipe_send(pipe, req->reply);
        }
    }
    request_release(req);
    return subscribed;
}

static DWORD WINAPI ipc_server_thread([[maybe_unused]] LPVOID param) {
    HANDLE connect_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (connect_ev == nullptr) {
        return 0;
    }

    bool stopping = false;
    while (!stopping) {
        ResetEvent(connect_ev);
        OVERLAPPED ov  = { .hEvent = connect_ev };
        bool connected = ConnectNamedPipe(g_ipc_pipe, &ov) != 0;
        if (!connected) {
            DWORD err = GetLastError();
            connected = err == ERROR_PIPE_CONNECTED;
            while (err == ERROR_IO_PENDING) {
                HANDLE waits[3] = { g_ipc_stop_event, connect_ev, g_ipc_changed_event };
                DWORD  wr       = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
                if (wr == WAIT_OBJECT_0 + 2) {
                    WaitForSingleObject(g_ipc_stop_event, SETTLE_MS); // Changes come in bursts
                    send_state_to_subscribers();
                    continue;
                }
                DWORD unused = 0;
                stopping = wr != WAIT_OBJECT_0 + 1;
                if (stopping) {
                    CancelIoEx(g_ipc_pipe, &ov);
                }
                connected = GetOverlappedResult(g_ipc_pipe, &ov, &unused, TRUE) != 0 && !stopping;
                break;
            }
        }
        if (stopping) {
            break;
        }
        if (!connected) {
            DisconnectNamedPipe(g_ipc_pipe); // The client left again
            stopping = WaitForSingleObject(g_ipc_stop_event, 50) == WAIT_OBJECT_0;
            continue;
        }

        // Listen again before this pipe goes away: clients must never find none at all
        HANDLE pipe = g_ipc_pipe;
        HANDLE next = create_pipe_instance(false);
        bool   kept = serve_client(pipe, next != INVALID_HANDLE_VALUE);
        if (next == INVALID_HANDLE_VALUE) {
            char  ignored = 0;
            DWORD done    = 0;
            pipe_transfer(pipe, false, &ignored, 1, 1000, &done); // Until the client has read and left
            DisconnectNamedPipe(pipe);
        } else {
            g_ipc_pipe = next;
            if (!kept && !QueueUserWorkItem(finish_pipe, pipe, WT_EXECUTELONGFUNCTION)) {
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
            }
        }
        stopping = WaitForSingleObject(g_ipc_stop_event, 0) == WAIT_OBJECT_0;
    }

    while (g_subscriber_count > 0) {
        drop_subscriber(g_subscriber_count - 1);
    }
    CloseHandle(connect_ev);
    return 0;
}

void ipc_notify_change(void) {
    if (g_ipc_has_subscribers != 0 && g_ipc_changed_event != nullptr) {
        SetEvent(g_ipc_changed_event);
    }
}

static void close_handles(void) {
    HANDLE *events[] = { &g_ipc_stop_event, &g_ipc_changed_event, &g_ipc_io_event };
    for (size_t i = 0; i < 3; i++) {
        if (*events[i] != nullptr) {
            CloseHandle(*events[i]);
            *events[i] = nullptr;
        }
    }
    if (g_ipc_pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_ipc_pipe);
        g_ipc_pipe = INVALID_HANDLE_VALUE;
    }
    if (g_ipc_dacl != nullptr) {
        LocalFree(g_ipc_dacl);
        g_ipc_dacl = nullptr;
    }
    g_ipc_main_tid = 0;
}
bool ipc_init(DWORD main_thread_id) {
    if (main_thread_id == 0) {
        return false;
    }

    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }

    BYTE token_buf[256] = {};
    DWORD needed        = 0;
    BOOL tok_ok = GetTokenInformation(token, TokenUser, token_buf, sizeof(token_buf), &needed);
    CloseHandle(token);
    if (!tok_ok) {
        return false;
    }

    TOKEN_USER *tu = (TOKEN_USER *)token_buf;
    EXPLICIT_ACCESSW ea = {
        .grfAccessPermissions = GENERIC_READ | GENERIC_WRITE,
        .grfAccessMode        = SET_ACCESS,
        .grfInheritance       = NO_INHERITANCE,
        .Trustee              = {
            .TrusteeForm = TRUSTEE_IS_SID,
            .TrusteeType = TRUSTEE_IS_USER,
            .ptstrName   = (LPWSTR)tu->User.Sid,
        },
    };

    if (SetEntriesInAclW(1, &ea, nullptr, &g_ipc_dacl) != ERROR_SUCCESS) {
        g_ipc_dacl = nullptr;
        return false;
    }
    if (!InitializeSecurityDescriptor(&g_ipc_sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&g_ipc_sd, TRUE, g_ipc_dacl, FALSE)) {
        close_handles();
        return false;
    }

    g_ipc_main_tid      = main_thread_id;
    g_ipc_pipe          = create_pipe_instance(true);
    g_ipc_stop_event    = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_ipc_changed_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_ipc_io_event      = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_ipc_pipe != INVALID_HANDLE_VALUE && g_ipc_stop_event != nullptr && g_ipc_changed_event != nullptr &&
        g_ipc_io_event != nullptr) {
        g_ipc_thread = CreateThread(nullptr, 0, ipc_server_thread, nullptr, 0, nullptr);
    }
    if (g_ipc_thread == nullptr) {
        close_handles();
        return false;
    }
    return true;
}

void ipc_shutdown(void) {
    if (g_ipc_stop_event != nullptr) {
        SetEvent(g_ipc_stop_event);
    }
    if (g_ipc_thread != nullptr) {
        WaitForSingleObject(g_ipc_thread, 3000);
        CloseHandle(g_ipc_thread);
        g_ipc_thread = nullptr;
    }
    close_handles();
}
