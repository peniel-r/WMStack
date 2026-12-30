#include "session.h"
#include "config.h"
#include "hooks.h"
#include "tomlc17.h"
#include "zones.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// ---------------------------------------------------------------------------
// Text
//
// Written by hand like state.toml, read with tomlc17 like wmstack.toml. The counts at the top are checked
// against the tables, so a file cut short by a crash or a full disk is ignored as a whole.
// ---------------------------------------------------------------------------

constexpr int TOML_ABSENT = 0; // The type tomlc17 gives a key that is not there

typedef struct {
    char  *out;
    size_t cap;
    size_t len;
    bool   full;
} Writer;

static void put(Writer *w, const char *fmt, ...) {
    if (w->full) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(w->out + w->len, w->cap - w->len, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= w->cap - w->len) {
        w->full = true;
        return;
    }
    w->len += (size_t)n;
}

static void put_utf8_string(Writer *w, const char *s) {
    put(w, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\') {
            put(w, "\\%c", *p);
        } else if (*p < 0x20 || *p == 0x7F) {
            put(w, "\\u%04X", *p);
        } else {
            put(w, "%c", *p);
        }
    }
    put(w, "\"");
}

static void put_string(Writer *w, const wchar_t *s) {
    char utf8[1024] = {};
    if (s[0] != L'\0' && WideCharToMultiByte(CP_UTF8, 0, s, -1, utf8, sizeof(utf8), nullptr, nullptr) == 0) {
        utf8[0] = '\0'; // Too long or not valid UTF-16: better empty than cut in the middle of a character
    }
    put_utf8_string(w, utf8);
}

static void put_guid(Writer *w, const GUID *g) {
    put(w, "\"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\"", (unsigned long)g->Data1, g->Data2, g->Data3,
        g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static const char *bool_text(bool b) {
    return b ? "true" : "false";
}

size_t session_format(const Session *s, char *out, size_t cap) {
    if (s == nullptr || out == nullptr || cap == 0) {
        return 0;
    }
    Writer w = { .out = out, .cap = cap };
    put(&w, "# Where WMStack's windows were, to put them back when it starts again (restore_session).\n"
            "# Written by WMStack; delete this file to forget it.\n"
            "version = %u\n"
            "monitor_count = %zu\n"
            "workspace_count = %zu\n"
            "window_count = %zu\n",
        SESSION_VERSION, s->monitor_count, s->workspace_count, s->window_count);

    for (size_t i = 0; i < s->monitor_count; i++) {
        const SessionMonitor *m = &s->monitors[i];
        put(&w, "\n[[monitors]]\n");
        if (m->has_desktop) {
            put(&w, "desktop = ");
            put_guid(&w, &m->desktop);
            put(&w, "\n");
        }
        put(&w, "id = ");
        put_string(&w, m->monitor_id);
        put(&w, "\ndevice = ");
        put_string(&w, m->device_name);
        put(&w, "\nworkspace = %zu\n", m->workspace + 1);
        if (m->selected) {
            put(&w, "selected_zone = %zu\n", m->selected_zone + 1);
        }
    }

    for (size_t i = 0; i < s->workspace_count; i++) {
        const SessionWorkspace *ws = &s->workspaces[i];
        put(&w, "\n[[workspaces]]\nmonitor = %zu\nworkspace = %zu\nlayout = ", ws->monitor + 1, ws->workspace + 1);
        put_utf8_string(&w, ws->layout);
        put(&w, "\nzone_count = %zu\nselected_zone = %zu\n", ws->zone_count, ws->selected_zone + 1);
        if (ws->focused != 0) {
            put(&w, "focused = %llu\n", (unsigned long long)ws->focused);
        }
        if (ws->has_rects) {
            put(&w, "zones = [");
            for (size_t z = 0; z < ws->zone_count && z < SESSION_MAX_ZONES; z++) {
                const SessionRect *r = &ws->rects[z];
                put(&w, "%s[%.6f, %.6f, %.6f, %.6f]", z > 0 ? ", " : "", r->x, r->y, r->w, r->h);
            }
            put(&w, "]\n");
        }
    }

    for (size_t i = 0; i < s->window_count; i++) {
        const SessionWindow *win = &s->windows[i];
        put(&w, "\n[[windows]]\nhwnd = %llu\npid = %lu\nclass = ", (unsigned long long)win->hwnd,
            (unsigned long)win->pid);
        put_string(&w, win->class_name);
        put(&w, "\nprocess = ");
        put_string(&w, win->process);
        if (win->aumid[0] != L'\0') {
            put(&w, "\naumid = ");
            put_string(&w, win->aumid);
        }
        if (win->title[0] != L'\0') {
            put(&w, "\ntitle = ");
            put_string(&w, win->title);
        }
        put(&w, "\nmonitor = %zu\nworkspace = %zu\n", win->monitor + 1, win->workspace + 1);
        if (win->zone != SESSION_NO_ZONE) {
            put(&w, "zone = %zu\nposition = %zu\nactive = %s\n", win->zone + 1, win->position + 1,
                bool_text(win->active));
        }
        if (win->floating) {
            put(&w, "floating = true\n");
        }
        if (win->detached) {
            put(&w, "detached = true\n");
        }
        if (win->has_rect) {
            put(&w, "rect = [%ld, %ld, %ld, %ld]\n", win->rect.left, win->rect.top, win->rect.right, win->rect.bottom);
        }
        if (win->title_bar != SESSION_TITLE_BAR_CONFIG) {
            put(&w, "title_bar = \"%s\"\n", win->title_bar == SESSION_TITLE_BAR_HIDDEN ? "hidden" : "shown");
        }
    }
    return w.full ? 0 : w.len;
}

static bool read_int(toml_datum_t table, const char *key, int64_t min, int64_t max, int64_t *out) {
    toml_datum_t d = toml_get(table, key);
    if (d.type != TOML_INT64 || d.u.int64 < min || d.u.int64 > max) {
        return false;
    }
    *out = d.u.int64;
    return true;
}

static bool read_index(toml_datum_t table, const char *key, size_t count, size_t *out) {
    int64_t v = 0;
    if (!read_int(table, key, 1, (int64_t)count, &v)) {
        return false;
    }
    *out = (size_t)(v - 1);
    return true;
}

static bool read_bool(toml_datum_t table, const char *key) {
    toml_datum_t d = toml_get(table, key);
    return d.type == TOML_BOOLEAN && d.u.boolean;
}

static bool read_text(toml_datum_t table, const char *key, wchar_t *out, size_t cap) {
    out[0]         = L'\0';
    toml_datum_t d = toml_get(table, key);
    if (d.type != TOML_STRING || d.u.s == nullptr) {
        return false;
    }
    if (d.u.s[0] != '\0' && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, d.u.s, -1, out, (int)cap) == 0) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

static bool read_number(toml_datum_t d, double *out) {
    if (d.type == TOML_FP64) {
        *out = d.u.fp64;
        return true;
    }
    if (d.type == TOML_INT64) {
        *out = (double)d.u.int64;
        return true;
    }
    return false;
}

static bool parse_guid(const char *s, GUID *out) {
    unsigned long d1 = 0;
    unsigned d2 = 0, d3 = 0, b[8] = {};
    int consumed = 0;
    if (s == nullptr || strlen(s) != 38 ||
        sscanf(s, "{%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}%n", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4],
               &b[5], &b[6], &b[7], &consumed) != 11 ||
        consumed != 38) {
        return false;
    }
    *out = (GUID){ .Data1 = (DWORD)d1, .Data2 = (WORD)d2, .Data3 = (WORD)d3 };
    for (size_t i = 0; i < 8; i++) {
        out->Data4[i] = (BYTE)b[i];
    }
    return true;
}

static bool parse_monitor(toml_datum_t t, SessionMonitor *m) {
    toml_datum_t desktop = toml_get(t, "desktop");
    if (desktop.type == TOML_STRING) {
        if (!parse_guid(desktop.u.s, &m->desktop)) {
            return false;
        }
        m->has_desktop = true;
    } else if (desktop.type != TOML_ABSENT) {
        return false;
    }
    read_text(t, "id", m->monitor_id, 256);
    read_text(t, "device", m->device_name, 32);
    if ((m->monitor_id[0] == L'\0' && m->device_name[0] == L'\0') ||
        !read_index(t, "workspace", CONFIG_MAX_WORKSPACES, &m->workspace)) {
        return false;
    }
    m->selected = read_index(t, "selected_zone", SESSION_MAX_ZONES, &m->selected_zone);
    return true;
}

static bool parse_workspace(toml_datum_t t, size_t monitor_count, SessionWorkspace *ws) {
    int64_t zone_count = 0;
    toml_datum_t layout = toml_get(t, "layout");
    if (!read_index(t, "monitor", monitor_count, &ws->monitor) ||
        !read_index(t, "workspace", CONFIG_MAX_WORKSPACES, &ws->workspace) || layout.type != TOML_STRING ||
        layout.u.s == nullptr || layout.u.s[0] == '\0' ||
        !read_int(t, "zone_count", 1, (int64_t)SESSION_MAX_ZONES, &zone_count)) {
        return false;
    }
    snprintf(ws->layout, sizeof(ws->layout), "%s", layout.u.s);
    ws->zone_count = (size_t)zone_count;
    if (!read_index(t, "selected_zone", SESSION_MAX_ZONES, &ws->selected_zone)) {
        ws->selected_zone = 0;
    }
    int64_t focused = 0;
    ws->focused     = read_int(t, "focused", 1, INT64_MAX, &focused) ? (uint64_t)focused : 0;

    toml_datum_t zones = toml_get(t, "zones");
    if (zones.type == TOML_ABSENT) {
        return true;
    }
    if (zones.type != TOML_ARRAY || (size_t)zones.u.arr.size != ws->zone_count) {
        return false;
    }
    for (int32_t z = 0; z < zones.u.arr.size; z++) {
        toml_datum_t r = zones.u.arr.elem[z];
        SessionRect *out = &ws->rects[z];
        if (r.type != TOML_ARRAY || r.u.arr.size != 4 || !read_number(r.u.arr.elem[0], &out->x) ||
            !read_number(r.u.arr.elem[1], &out->y) || !read_number(r.u.arr.elem[2], &out->w) ||
            !read_number(r.u.arr.elem[3], &out->h)) {
            return false;
        }
    }
    ws->has_rects = true;
    return true;
}

static bool parse_window(toml_datum_t t, size_t monitor_count, SessionWindow *win) {
    int64_t hwnd = 0, pid = 0;
    if (!read_int(t, "hwnd", 1, INT64_MAX, &hwnd) || !read_int(t, "pid", 1, UINT32_MAX, &pid) ||
        !read_text(t, "class", win->class_name, 64) || win->class_name[0] == L'\0' ||
        !read_index(t, "monitor", monitor_count, &win->monitor) ||
        !read_index(t, "workspace", CONFIG_MAX_WORKSPACES, &win->workspace)) {
        return false;
    }
    win->hwnd = (uint64_t)hwnd;
    win->pid  = (uint32_t)pid;
    read_text(t, "process", win->process, 64);
    read_text(t, "aumid", win->aumid, 128);
    read_text(t, "title", win->title, 128);

    win->zone = SESSION_NO_ZONE;
    if (toml_get(t, "zone").type != TOML_ABSENT) {
        if (!read_index(t, "zone", SESSION_MAX_ZONES, &win->zone) ||
            !read_index(t, "position", SESSION_MAX_WINDOWS, &win->position)) {
            return false;
        }
        win->active = read_bool(t, "active");
    }
    win->floating = read_bool(t, "floating");
    win->detached = read_bool(t, "detached");

    toml_datum_t rect = toml_get(t, "rect");
    if (rect.type == TOML_ARRAY) {
        LONG v[4] = {};
        for (int32_t i = 0; i < 4; i++) {
            if (rect.u.arr.size != 4 || rect.u.arr.elem[i].type != TOML_INT64 ||
                rect.u.arr.elem[i].u.int64 < INT32_MIN || rect.u.arr.elem[i].u.int64 > INT32_MAX) {
                return false;
            }
            v[i] = (LONG)rect.u.arr.elem[i].u.int64;
        }
        win->rect     = (RECT){ v[0], v[1], v[2], v[3] };
        win->has_rect = v[2] > v[0] && v[3] > v[1];
    }

    toml_datum_t bar = toml_get(t, "title_bar");
    if (bar.type == TOML_STRING) {
        win->title_bar = strcmp(bar.u.s, "hidden") == 0 ? SESSION_TITLE_BAR_HIDDEN
                       : strcmp(bar.u.s, "shown") == 0  ? SESSION_TITLE_BAR_SHOWN
                                                        : SESSION_TITLE_BAR_CONFIG;
    }
    return true;
}

static bool parse_tables(toml_datum_t root, Session *out) {
    int64_t version = 0, monitors = 0, workspaces = 0, windows = 0;
    if (!read_int(root, "version", 0, INT64_MAX, &version) || version != SESSION_VERSION ||
        !read_int(root, "monitor_count", 0, (int64_t)SESSION_MAX_MONITORS, &monitors) ||
        !read_int(root, "workspace_count", 0, (int64_t)SESSION_MAX_WORKSPACES, &workspaces) ||
        !read_int(root, "window_count", 0, (int64_t)SESSION_MAX_WINDOWS, &windows)) {
        return false;
    }
    toml_datum_t m = toml_get(root, "monitors"), w = toml_get(root, "workspaces"), n = toml_get(root, "windows");
    if ((monitors > 0 && (m.type != TOML_ARRAY || m.u.arr.size != monitors)) ||
        (workspaces > 0 && (w.type != TOML_ARRAY || w.u.arr.size != workspaces)) ||
        (windows > 0 && (n.type != TOML_ARRAY || n.u.arr.size != windows)) ||
        (monitors == 0 && m.type != TOML_ABSENT) || (workspaces == 0 && w.type != TOML_ABSENT) ||
        (windows == 0 && n.type != TOML_ABSENT)) {
        return false; // Cut short, or edited
    }
    out->monitor_count   = (size_t)monitors;
    out->workspace_count = (size_t)workspaces;
    out->window_count    = (size_t)windows;
    for (size_t i = 0; i < out->monitor_count; i++) {
        if (m.u.arr.elem[i].type != TOML_TABLE || !parse_monitor(m.u.arr.elem[i], &out->monitors[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < out->workspace_count; i++) {
        if (w.u.arr.elem[i].type != TOML_TABLE ||
            !parse_workspace(w.u.arr.elem[i], out->monitor_count, &out->workspaces[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < out->window_count; i++) {
        if (n.u.arr.elem[i].type != TOML_TABLE ||
            !parse_window(n.u.arr.elem[i], out->monitor_count, &out->windows[i])) {
            return false;
        }
    }
    return true;
}

bool session_parse(const char *text, size_t len, Session *out) {
    memset(out, 0, sizeof(*out));
    if (text == nullptr || len == 0 || len > SESSION_MAX_FILE_BYTES) {
        return false;
    }
    toml_result_t parsed = toml_parse(text, (int)len);
    bool ok = parsed.ok && parse_tables(parsed.toptab, out);
    toml_free(parsed);
    if (!ok) {
        memset(out, 0, sizeof(*out));
    }
    return ok;
}

// ---------------------------------------------------------------------------
// File
// ---------------------------------------------------------------------------

static Session  g_loaded;
static Session  g_captured;
static char     g_text[SESSION_MAX_FILE_BYTES + 1];
static uint64_t g_written     = 0; // Hash of what the file holds, so an unchanged state is not written again
static size_t   g_written_len = 0;
static UINT_PTR g_timer       = 0;
static bool     g_held        = false;
static bool     g_finished    = false;
static bool     g_saving      = false; // By the timer

bool session_path(wchar_t *out, size_t cap) {
    wchar_t appdata[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    return len > 0 && len < MAX_PATH && swprintf(out, cap, L"%ls\\wmstack\\session.toml", appdata) > 0;
}

bool session_load(void) {
    g_written_len = 0;
    if (config_get()->restore_session == RESTORE_SESSION_OFF) {
        return false;
    }
    wchar_t path[MAX_PATH] = {};
    if (!session_path(path, MAX_PATH)) {
        return false;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size = {};
    DWORD bytes = 0;
    bool  ok    = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= (LONGLONG)SESSION_MAX_FILE_BYTES &&
                  ReadFile(f, g_text, (DWORD)size.QuadPart, &bytes, nullptr) && bytes == (DWORD)size.QuadPart;
    CloseHandle(f);
    g_text[ok ? bytes : 0] = '\0';
    if (!ok || !session_parse(g_text, bytes, &g_loaded)) {
        OutputDebugStringW(L"WMStack: session.toml could not be read; windows are arranged as without it.\n");
        return false;
    }
    zones_session_offer(&g_loaded);
    return true;
}

static bool write_file(const char *text, size_t len) {
    wchar_t path[MAX_PATH] = {}, tmp[MAX_PATH + 8] = {}, dir[MAX_PATH] = {};
    if (!session_path(path, MAX_PATH) || swprintf(tmp, MAX_PATH + 8, L"%ls.tmp", path) < 0) {
        return false;
    }
    wcsncpy(dir, path, MAX_PATH - 1);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash != nullptr) {
        *slash = L'\0';
        CreateDirectoryW(dir, nullptr); // Fails harmlessly if it already exists
    }
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    bool  ok      = WriteFile(f, text, (DWORD)len, &written, nullptr) && written == (DWORD)len;
    CloseHandle(f);
    // Written through: unlike the journal, the file is also meant for after a sign-out
    if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        return false;
    }
    return true;
}

static uint64_t text_hash(const char *text, size_t len) {
    uint64_t h = 14695981039346656037ull; // FNV-1a
    for (size_t i = 0; i < len; i++) {
        h = (h ^ (unsigned char)text[i]) * 1099511628211ull;
    }
    return h;
}

static bool save(void) {
    bool titles = config_get()->restore_session == RESTORE_SESSION_REOPENED;
    if (!zones_session_capture(&g_captured, titles)) {
        return false;
    }
    size_t len = session_format(&g_captured, g_text, sizeof(g_text));
    if (len == 0) {
        return false;
    }
    uint64_t hash = text_hash(g_text, len);
    if (len == g_written_len && hash == g_written) {
        return true;
    }
    if (!write_file(g_text, len)) {
        return false;
    }
    g_written     = hash;
    g_written_len = len;
    return true;
}

static void stop_timer(void) {
    if (g_timer != 0) {
        KillTimer(nullptr, g_timer);
        g_timer = 0;
    }
}

static VOID CALLBACK save_timer_proc([[maybe_unused]] HWND hwnd, [[maybe_unused]] UINT msg, UINT_PTR timer_id,
                                     [[maybe_unused]] DWORD tick_ms) {
    if (timer_id != g_timer) {
        KillTimer(nullptr, timer_id);
        return;
    }
    if (hooks_is_busy()) {
        return; // The timer keeps running
    }
    stop_timer();
    if (!g_held && !g_finished && config_get()->restore_session != RESTORE_SESSION_OFF) {
        // Asking Windows about a window lets window events in. They must not change the stacks meanwhile.
        g_saving = true;
        hooks_begin_work();
        save();
        hooks_end_work();
        g_saving = false;
    }
}

void session_note_change(void) {
    if (g_held || g_finished || g_saving || g_timer != 0 || config_get()->restore_session == RESTORE_SESSION_OFF) {
        return;
    }
    // One timer for a burst of changes. The check once per second ends up here too, so the state is compared
    // every few seconds; the file is only written if it differs.
    g_timer = SetTimer(nullptr, 0, SESSION_SAVE_DELAY_MS, save_timer_proc);
}

bool session_save_now(void) {
    stop_timer();
    g_held = false; // Asked for, so the state as it is now
    return !g_finished && save();
}

void session_finish(void) {
    stop_timer();
    if (!g_held && !g_finished && config_get()->restore_session != RESTORE_SESSION_OFF) {
        save();
    }
    g_finished = true;
}

void session_hold(void) {
    stop_timer();
    g_held = true;
}

bool session_forget(void) {
    session_hold(); // Or quitting would write it again
    g_written_len = 0;
    wchar_t path[MAX_PATH] = {};
    return session_path(path, MAX_PATH) && (DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND);
}
